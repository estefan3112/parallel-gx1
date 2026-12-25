/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2004 Duddie & Tratax
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/DSPCore.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"

#include "Core/DSP/DSPCaptureLogger.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"

/* The top bit of a mailbox: it holds mail not yet read. */
#define DSP_MAIL_FULL 0x80000000u

void sdsp_init_ifx(sdsp_t *dsp)
{
   memset(dsp->ifx_regs, 0, sizeof(dsp->ifx_regs));

   retro_atomic_store_release_int(&dsp->mailbox[DSP_MAILBOX_CPU], 0);
   retro_atomic_store_release_int(&dsp->mailbox[DSP_MAILBOX_DSP], 0);
}

u32 sdsp_peek_mailbox(const sdsp_t *dsp, int mailbox)
{
   return (u32)retro_atomic_load_acquire_int((retro_atomic_int_t*)&dsp->mailbox[mailbox]);
}

u16 sdsp_read_mailbox_low(sdsp_t *dsp, int mailbox)
{
   const u32 value = sdsp_peek_mailbox(dsp, mailbox);
   retro_atomic_store_release_int(&dsp->mailbox[mailbox], (int)(value & ~DSP_MAIL_FULL));

#if COMMON_LOG_HAS_DEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSP_MAIL, __FILE__, __LINE__,
         "%s(RM) B:%d M:%#010x (pc=%#06x)", mailbox == DSP_MAILBOX_DSP ? "DSP" : "CPU", mailbox,
         (unsigned)sdsp_peek_mailbox(dsp, mailbox), (unsigned)dsp->pc);
#endif

   return (u16)value;
}

u16 sdsp_read_mailbox_high(sdsp_t *dsp, int mailbox)
{
   /* TODO: mask away the top bit? */
   return (u16)(sdsp_peek_mailbox(dsp, mailbox) >> 16);
}

void sdsp_write_mailbox_low(sdsp_t *dsp, int mailbox, u16 value)
{
   const u32 new_value = (sdsp_peek_mailbox(dsp, mailbox) & ~(u32)0xffff) | value;

   retro_atomic_store_release_int(&dsp->mailbox[mailbox], (int)(new_value | DSP_MAIL_FULL));

#if COMMON_LOG_HAS_DEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSP_MAIL, __FILE__, __LINE__,
         "%s(WM) B:%d M:%#010x (pc=%#06x)", mailbox == DSP_MAILBOX_DSP ? "DSP" : "CPU", mailbox,
         (unsigned)sdsp_peek_mailbox(dsp, mailbox), (unsigned)dsp->pc);
#endif
}

void sdsp_write_mailbox_high(sdsp_t *dsp, int mailbox, u16 value)
{
   const u32 new_value = (sdsp_peek_mailbox(dsp, mailbox) & 0xffff) | (u32)value << 16;

   retro_atomic_store_release_int(&dsp->mailbox[mailbox], (int)(new_value & ~DSP_MAIL_FULL));
}

/* An access to a register that does nothing here: one with a name is known not to */
static void sdsp_log_ifx(const sdsp_t *dsp, const char *access, u16 address, u16 value)
{
   const unsigned reg = address & 0xff;
   if (reg >= 0xa0 && pdlabels[reg - 0xa0].description)
   {
#if COMMON_LOG_HAS_DEBUG
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSPLLE, __FILE__, __LINE__, "%04x %s %s (%04x)",
            (unsigned)dsp->pc, access, pdlabels[reg - 0xa0].name, (unsigned)value);
#endif
      return;
   }
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__, "%04x %s %04x (%04x)",
         (unsigned)dsp->pc, access, (unsigned)address, (unsigned)value);
}

/* A DMA's bytes into or out of a DSP memory of words (a power of two) from the word at
 * dsp_addr / 2, wrapping at its end as the DSP's own accesses do (they mask the address), instead
 * of past it. */
static void sdsp_dma_in(u16 *mem, u32 words, u16 dsp_addr, u32 addr, u32 size)
{
   u32 word = (u32)(dsp_addr / 2) & (words - 1);
   while (size)
   {
      const u32 room = (words - word) * 2;
      const u32 n    = size < room ? size : room;
      dsp_host_dma_to_dsp(mem + word, addr, n);
      addr += n;
      size -= n;
      word = 0;
   }
}

static void sdsp_dma_out(const u16 *mem, u32 words, u16 dsp_addr, u32 addr, u32 size)
{
   u32 word = (u32)(dsp_addr / 2) & (words - 1);
   while (size)
   {
      const u32 room = (words - word) * 2;
      const u32 n    = size < room ? size : room;
      dsp_host_dma_from_dsp(mem + word, addr, n);
      addr += n;
      size -= n;
      word = 0;
   }
}

/* TODO: These should eat clock cycles. */
static void sdsp_do_dma(sdsp_t *dsp)
{
   const u32 addr     = (u32)dsp->ifx_regs[DSP_DSMAH] << 16 | dsp->ifx_regs[DSP_DSMAL];
   const u16 ctl      = dsp->ifx_regs[DSP_DSCR];
   const u16 dsp_addr = (u16)(dsp->ifx_regs[DSP_DSPA] * 2);
   const u16 len      = dsp->ifx_regs[DSP_DSBL];
   const u16 *mem     = dsp->dram;

   /* larger than any DSP memory: a broken microcode's, skipped (it used to end the process) */
   if (len > 0x4000)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "DMA ERROR: PC: %04x, Control: %04x, Address: %08x, DSP Address: %04x, "
            "Size: %04x, skipped",
            (unsigned)dsp->pc, (unsigned)ctl, (unsigned)addr, (unsigned)dsp_addr, (unsigned)len);
      return;
   }
#if COMMON_LOG_HAS_DEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
         "DMA pc: %04x, Control: %04x, Address: %08x, DSP Address: %04x, Size: %04x",
         (unsigned)dsp->pc, (unsigned)ctl, (unsigned)addr, (unsigned)dsp_addr, (unsigned)len);
#endif

   switch (ctl & 0x3)
   {
      case DSP_CR_DMEM | DSP_CR_TO_CPU:
         sdsp_dma_out(dsp->dram, DSP_DRAM_SIZE, dsp_addr, addr, len);
         break;

      case DSP_CR_DMEM | DSP_CR_FROM_CPU:
         sdsp_dma_in(dsp->dram, DSP_DRAM_SIZE, dsp_addr, addr, len);
         break;

      case DSP_CR_IMEM | DSP_CR_TO_CPU:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
               "*** idma_out IRAM_DSP (%#06x) -> RAM (%#010x) : size (%#010x)",
               (unsigned)(dsp_addr / 2), (unsigned)addr, (unsigned)len);
         return;

      default: /* DSP_CR_IMEM | DSP_CR_FROM_CPU */
         mem = dsp->iram;
         common_unwrite_protect_memory(dsp->iram, DSP_IRAM_BYTE_SIZE, false);
         sdsp_dma_in(dsp->iram, DSP_IRAM_SIZE, dsp_addr, addr, len);
         common_write_protect_memory(dsp->iram, DSP_IRAM_BYTE_SIZE, false);

         dsp_host_code_loaded_from(dsp->core, addr, len);
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
               "*** Copy new UCode from %#010x to %#06x (crc: %#08x)", (unsigned)addr,
               (unsigned)dsp_addr, (unsigned)dsp->iram_crc);
         break;
   }

   /* the capture has the bytes from the DSP memory, unless they wrapped; both are 0x2000 bytes */
   if (dsp->core->capture.fp && (u32)dsp_addr + len <= DSP_DRAM_BYTE_SIZE)
      dsp_capture_dma(&dsp->core->capture, ctl, addr, dsp_addr, len, (const u8*)mem + dsp_addr);
}

void sdsp_write_ifx(sdsp_t *dsp, u16 address, u16 value)
{
   dsp_accelerator_t *acc = &dsp->accelerator;

   if (dsp->core->capture.fp)
      dsp_capture_ifx_access(&dsp->core->capture, false, address, value);

   switch (address & 0xff)
   {
      case DSP_DIRQ:
         if ((value & 1) != 0)
            dsp_host_interrupt_request();
         /* The homebrew libasnd uCode frequently writes 0 to DIRQ with a comment
          * saying "clear the interrupt" - we don't need to log in this case. */
         else if (value != 0)
            common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
                  "Unknown Interrupt Request pc=%#06x (%#06x)", (unsigned)dsp->pc,
                  (unsigned)value);
         break;

      case DSP_DMBH:
         sdsp_write_mailbox_high(dsp, DSP_MAILBOX_DSP, value);
         break;
      case DSP_DMBL:
         sdsp_write_mailbox_low(dsp, DSP_MAILBOX_DSP, value);
         break;
      case DSP_CMBH:
         sdsp_write_mailbox_high(dsp, DSP_MAILBOX_CPU, value);
         break;
      case DSP_CMBL:
         sdsp_write_mailbox_low(dsp, DSP_MAILBOX_CPU, value);
         break;

      case DSP_DSBL:
         dsp->ifx_regs[DSP_DSBL] = value;
         dsp->ifx_regs[DSP_DSCR] |= 4; /* Doesn't really matter since we do DMA instantly */
         if (!dsp->ifx_regs[DSP_AMDM])
            sdsp_do_dma(dsp);
         else
            common_log(COMMON_LOG_LNOTICE, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
                  "Masked DMA skipped");
         dsp->ifx_regs[DSP_DSCR] &= ~4;
         dsp->ifx_regs[DSP_DSBL] = 0;
         break;

      case DSP_DSPA:
      case DSP_DSMAH:
      case DSP_DSMAL:
      case DSP_DSCR:
         dsp->ifx_regs[address & 0xff] = value;
         break;

      case DSP_ACSAH:
         dsp_accel_set_start_address(acc, (u32)value << 16 | (acc->start_address & 0xffff));
         break;
      case DSP_ACSAL:
         dsp_accel_set_start_address(acc, (acc->start_address & 0xffff0000) | value);
         break;
      case DSP_ACEAH:
         dsp_accel_set_end_address(acc, (u32)value << 16 | (acc->end_address & 0xffff));
         break;
      case DSP_ACEAL:
         dsp_accel_set_end_address(acc, (acc->end_address & 0xffff0000) | value);
         break;
      case DSP_ACCAH:
         dsp_accel_set_current_address(acc, (u32)value << 16 | (acc->current_address & 0xffff));
         break;
      case DSP_ACCAL:
         dsp_accel_set_current_address(acc, (acc->current_address & 0xffff0000) | value);
         break;
      case DSP_FORMAT:
         acc->sample_format = value;
         break;
      case DSP_GAIN:
         acc->gain = (s16)value;
         break;
      case DSP_YN1:
         acc->yn1 = (s16)value;
         break;
      case DSP_YN2:
         dsp_accel_set_yn2(acc, (s16)value);
         break;
      case DSP_PRED_SCALE:
         dsp_accel_set_pred_scale(acc, value);
         break;
      case DSP_ACDRAW: /* Raw accelerator write */
         dsp_accel_write_raw(acc, value);
         break;
      case DSP_ACIN:
         acc->input = value;
         break;

      default:
         sdsp_log_ifx(dsp, "MW", address, value);
         dsp->ifx_regs[address & 0xff] = value;
         break;
   }
}

static u16 sdsp_read_ifx_reg(sdsp_t *dsp, u16 address)
{
   dsp_accelerator_t *acc = &dsp->accelerator;

   switch (address & 0xff)
   {
      case DSP_DMBH:
         return sdsp_read_mailbox_high(dsp, DSP_MAILBOX_DSP);
      case DSP_DMBL:
         return sdsp_read_mailbox_low(dsp, DSP_MAILBOX_DSP);
      case DSP_CMBH:
         return sdsp_read_mailbox_high(dsp, DSP_MAILBOX_CPU);
      case DSP_CMBL:
         return sdsp_read_mailbox_low(dsp, DSP_MAILBOX_CPU);

      case DSP_DSCR:
         return dsp->ifx_regs[DSP_DSCR];

      case DSP_ACSAH:
         return (u16)(acc->start_address >> 16);
      case DSP_ACSAL:
         return (u16)acc->start_address;
      case DSP_ACEAH:
         return (u16)(acc->end_address >> 16);
      case DSP_ACEAL:
         return (u16)acc->end_address;
      case DSP_ACCAH:
         return (u16)(acc->current_address >> 16);
      case DSP_ACCAL:
         return (u16)acc->current_address;
      case DSP_FORMAT:
         return acc->sample_format;
      case DSP_GAIN:
         return (u16)acc->gain;
      case DSP_YN1:
         return (u16)acc->yn1;
      case DSP_YN2:
         return (u16)acc->yn2;
      case DSP_PRED_SCALE:
         return acc->pred_scale;
      case DSP_ACDSAMP: /* Processed sample accelerator read */
         return dsp_accel_read_sample(acc, (const s16*)&dsp->ifx_regs[DSP_COEF_A1_0]);
      case DSP_ACDRAW: /* Raw accelerator read */
         return dsp_accel_read_raw(acc);
      case DSP_ACIN:
         return acc->input;

      default:
         sdsp_log_ifx(dsp, "MR", address, dsp->ifx_regs[address & 0xff]);
         return dsp->ifx_regs[address & 0xff];
   }
}

u16 sdsp_read_ifx(sdsp_t *dsp, u16 address)
{
   const u16 value = sdsp_read_ifx_reg(dsp, address);
   if (dsp->core->capture.fp)
      dsp_capture_ifx_access(&dsp->core->capture, true, address, value);
   return value;
}
