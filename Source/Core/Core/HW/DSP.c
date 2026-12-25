/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* AID / AUDIO_DMA controls pushing audio out to the SRC and then the speakers. The audio DMA
 * pushes audio through a small FIFO 32 bytes at a time, as needed.
 *
 * The SRC behind the fifo eats stereo 16-bit data at a sample rate of 32khz, that is, 4 bytes at
 * 32 khz, which is 32 bytes at 4 khz. We therefore schedule an event that runs at 4khz, that eats
 * audio from the fifo. Thus, we have homebrew audio.
 *
 * The AID interrupt is set when the fifo STARTS a transfer. It latches address and count into
 * internal registers and starts copying. This means that the interrupt handler can simply set the
 * registers to where the next buffer is, and start filling it. When the DMA is complete, it will
 * automatically relatch and fire a new interrupt.
 *
 * Then there's the DSP... what likely happens is that the fifo-latched-interrupt handler kicks off
 * the DSP, requesting it to fill up the just used buffer through the AXList (or whatever it might
 * be called in Nintendo games). */

#include "Core/HW/DSP.h"

#include <string.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"

#define DSPI_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* The registers, from the interface's base. The AR ones' names are a good guess at best. */
enum
{
   DSP_MAIL_TO_DSP_HI      = 0x5000,
   DSP_MAIL_TO_DSP_LO      = 0x5002,
   DSP_MAIL_FROM_DSP_HI    = 0x5004,
   DSP_MAIL_FROM_DSP_LO    = 0x5006,
   DSP_CONTROL             = 0x500A,
   AR_INFO                 = 0x5012,
   AR_MODE                 = 0x5016,
   AR_REFRESH              = 0x501a,
   AR_DMA_MMADDR_H         = 0x5020,
   AR_DMA_MMADDR_L         = 0x5022,
   AR_DMA_ARADDR_H         = 0x5024,
   AR_DMA_ARADDR_L         = 0x5026,
   AR_DMA_CNT_H            = 0x5028,
   AR_DMA_CNT_L            = 0x502A,
   AUDIO_DMA_START_HI      = 0x5030,
   AUDIO_DMA_START_LO      = 0x5032,
   AUDIO_DMA_CONTROL_LEN   = 0x5036,
   AUDIO_DMA_BLOCKS_LEFT   = 0x503A
};

/* What can be written of them */
#define WMASK_AR_INFO 0x007f
#define WMASK_AR_REFRESH 0x07ff
#define WMASK_AR_HI 0x03ff
#define WMASK_AR_CNT_DIR 0x8000
#define WMASK_LO_ALIGN_32BIT 0xffe0
#define WMASK_AUDIO_HI_GC 0x03ff
#define WMASK_AUDIO_HI_WII 0x1fff

#define DSPI_INTERRUPTS (DSP_INT_DSP | DSP_INT_ARAM | DSP_INT_AID)

/* What the DSP is run by for a mail */
#define DSPI_MAIL_SLICE 72

/* An audio DMA block, in bytes and in pairs of samples */
#define DSPI_AUDIO_BLOCK_SIZE 32
#define DSPI_AUDIO_BLOCK_PAIRS 8

/* DMAs see 64 MiB on both sides, over and over (verified on real HW) */
#define DSPI_ARAM_DMA_MASK 0x03ffffffu
/* In memory map 4, a write to the first of these goes to the next too */
#define DSPI_ARAM_BANK_SIZE 0x00400000u
#define DSPI_ARAM_INFO_MAP 0xf

/* savestates copy the DMA registers as they are */
typedef char dspi_audio_dma_state_size[sizeof(dspi_audio_dma_t) == 16 ? 1 : -1];
typedef char dspi_aram_dma_state_size[sizeof(dspi_aram_dma_t) == 12 ? 1 : -1];

void dspi_construct(dsp_interface_t *dspi, core_system_t *system, struct core_timing *timing,
      struct memory_manager *memory, struct processor_interface *pi, struct hsp *hsp)
{
   memset(dspi, 0, sizeof(*dspi));
   dspi->system    = system;
   dspi->timing    = timing;
   dspi->memory    = memory;
   dspi->pi        = pi;
   dspi->hsp       = hsp;
   dspi->aram.size = DSPI_ARAM_SIZE;
   dspi->aram.mask = DSPI_ARAM_MASK;
}

void dspi_destroy(dsp_interface_t *dspi)
{
   dsp_emu_destroy(dspi->dsp_emulator);
}

void dspi_do_state(dsp_interface_t *dspi, pointer_wrap_t *p)
{
   if (!dspi->aram.wii_mode)
      pointer_wrap_do(p, dspi->aram.ptr, dspi->aram.size);
   POINTER_WRAP_DO(p, dspi->dsp_control);
   POINTER_WRAP_DO(p, dspi->audio_dma);
   POINTER_WRAP_DO(p, dspi->aram_dma);
   POINTER_WRAP_DO(p, dspi->aram_info);
   POINTER_WRAP_DO(p, dspi->aram_mode);
   POINTER_WRAP_DO(p, dspi->aram_refresh);
   POINTER_WRAP_DO(p, dspi->dsp_slice);

   dsp_emu_do_state(dspi->dsp_emulator, p);
}

/* The interrupts */

static void dspi_update_interrupts(dsp_interface_t *dspi)
{
   /* an interrupt's mask is the bit above it */
   pi_set_interrupt(dspi->pi, PI_INT_CAUSE_DSP,
         ((dspi->dsp_control >> 1) & dspi->dsp_control & DSPI_INTERRUPTS) != 0);
}

static void dspi_generate_interrupt(dsp_interface_t *dspi, u64 type)
{
   dspi->dsp_control |= (u16)(type & DSPI_INTERRUPTS);
   dspi_update_interrupts(dspi);
}

static void dspi_generate_interrupt_callback(core_system_t *system, u64 type, s64 cycles_late)
{
   (void)cycles_late;
   dspi_generate_interrupt(core_system_dsp(system), type);
}

static void dspi_complete_aram_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   dsp_interface_t *const dspi = core_system_dsp(system);
   (void)userdata;
   (void)cycles_late;
   dspi->dsp_control &= (u16)~DSPI_CR_DMA_STATE;
   dspi_generate_interrupt(dspi, DSP_INT_ARAM);
}

void dspi_generate_interrupt_from_emu(dsp_interface_t *dspi, int type, int cycles_into_future)
{
   ct_schedule_event(dspi->timing, cycles_into_future, dspi->event_type_generate_dsp_interrupt,
         (u64)type, CT_FROM_ANY);
}

/* Setup */

/* On the GameCube, ARAM is this interface's; on the Wii, it is the memory's */
static void dspi_free_aram(dsp_interface_t *dspi)
{
   if (!dspi->aram.wii_mode && dspi->aram.ptr)
      common_free_memory_pages(dspi->aram.ptr, dspi->aram.size);
   dspi->aram.ptr = NULL;
}

void dspi_reinit(dsp_interface_t *dspi, bool hle)
{
   dsp_emu_destroy(dspi->dsp_emulator);
   dspi->dsp_emulator = dsp_emu_create(dspi->system, hle);
   dspi->is_lle       = dspi->dsp_emulator->is_lle;

   dspi_free_aram(dspi);
   dspi->aram.wii_mode = core_system_is_wii();
   if (dspi->aram.wii_mode)
   {
      dspi->aram.size = dspi->memory->exram_size_real;
      dspi->aram.mask = dspi->memory->exram_mask;
      dspi->aram.ptr  = dspi->memory->exram;
   }
   else
   {
      dspi->aram.size = DSPI_ARAM_SIZE;
      dspi->aram.mask = DSPI_ARAM_MASK;
      dspi->aram.ptr  = (u8*)common_allocate_memory_pages(DSPI_ARAM_SIZE);
   }

   memset(&dspi->audio_dma, 0, sizeof(dspi->audio_dma));
   memset(&dspi->aram_dma, 0, sizeof(dspi->aram_dma));
   dspi->dsp_control  = DSPI_CR_HALT;
   dspi->aram_info    = 0;
   dspi->aram_mode    = 1;   /* ARAM Controller has init'd */
   dspi->aram_refresh = 156; /* 156MHz */
}

void dspi_init(dsp_interface_t *dspi, bool hle)
{
   dspi_reinit(dspi, hle);
   dspi->event_type_generate_dsp_interrupt = ct_register_event(dspi->timing, "DSPint",
         dspi_generate_interrupt_callback);
   dspi->event_type_complete_aram          = ct_register_event(dspi->timing, "ARAMint",
         dspi_complete_aram_callback);
}

void dspi_shutdown(dsp_interface_t *dspi)
{
   dspi_free_aram(dspi);
   dsp_emu_shutdown(dspi->dsp_emulator);
   dsp_emu_destroy(dspi->dsp_emulator);
   dspi->dsp_emulator = NULL;
}

/* The DSP's time */

void dspi_update_dsp_slice(dsp_interface_t *dspi, int cycles)
{
   if (!dspi->is_lle)
   {
      dsp_emu_update(dspi->dsp_emulator, cycles);
      return;
   }
   /* the rest of the slice before, if any, and the new budget */
   dsp_emu_update(dspi->dsp_emulator, dspi->dsp_slice);
   dspi->dsp_slice  = dspi->dsp_slice % 6 + cycles;
}

/* In LLE, the DSP is run up to the mail the CPU reads */
static void dspi_catch_up_for_mail(dsp_interface_t *dspi)
{
   if (dspi->dsp_slice > DSPI_MAIL_SLICE && dspi->is_lle)
   {
      dsp_emu_update(dspi->dsp_emulator, DSPI_MAIL_SLICE);
      dspi->dsp_slice -= DSPI_MAIL_SLICE;
   }
}

/* Audio DMA */

void dspi_update_audio_dma(dsp_interface_t *dspi)
{
   static const s16 silence[DSPI_AUDIO_BLOCK_PAIRS * 2];
   dspi_audio_dma_t *const dma = &dspi->audio_dma;
   const s16 *samples;

   if (!(dma->control & DSPI_AUDIO_DMA_ENABLE))
   {
      field_audio_push_dma(silence, DSPI_AUDIO_BLOCK_PAIRS);
      return;
   }

   /* from where it is in emulated memory; a block that is not there plays as silence */
   samples = (const s16*)mem_get_pointer_for_range(dspi->memory, dma->current_source_address,
         DSPI_AUDIO_BLOCK_SIZE);
   field_audio_push_dma(samples ? samples : silence, DSPI_AUDIO_BLOCK_PAIRS);

   if (dma->remaining_blocks_count)
   {
      dma->remaining_blocks_count--;
      dma->current_source_address += DSPI_AUDIO_BLOCK_SIZE;
   }
   if (!dma->remaining_blocks_count)
   {
      dma->current_source_address = dma->source_address;
      dma->remaining_blocks_count = dma->control & DSPI_AUDIO_DMA_BLOCKS;
      dspi_generate_interrupt(dspi, DSP_INT_AID);
   }
}

/* ARAM */

/* Between ARAM and the main memory, each run that is in one piece on both sides in one copy. What
 * is not in the main memory is written nowhere, and reads as 0. */
static void dspi_transfer_aram(dsp_interface_t *dspi, u32 bytes, bool is_to_mram)
{
   const dspi_aram_t *const aram = &dspi->aram;
   const bool has_mirror         = !is_to_mram && (dspi->aram_info & DSPI_ARAM_INFO_MAP) == 4;
   u32 ar_addr                   = dspi->aram_dma.ar_addr;
   u32 mm_addr                   = dspi->aram_dma.mm_addr;
   size_t available              = 0;
   u8 *mram                      = bytes ? mem_get_pointer_and_size(dspi->memory, mm_addr,
         &available) : NULL;

   while (bytes)
   {
      const u32 offset = ar_addr & aram->mask;
      u8 *mirror       = NULL;
      u32 run          = bytes;
      if (run > aram->mask + 1 - offset)
         run = aram->mask + 1 - offset;
      if (has_mirror && ar_addr < DSPI_ARAM_BANK_SIZE)
      {
         if (run > DSPI_ARAM_BANK_SIZE - ar_addr)
            run = DSPI_ARAM_BANK_SIZE - ar_addr;
         mirror = aram->ptr + ((ar_addr + DSPI_ARAM_BANK_SIZE) & aram->mask);
      }
      if (mram && run > available)
         run = (u32)available;

      if (is_to_mram)
      {
         if (mram)
            memcpy(mram, aram->ptr + offset, run);
      }
      else if (mram)
      {
         memcpy(aram->ptr + offset, mram, run);
         if (mirror)
            memcpy(mirror, mram, run);
      }
      else
      {
         memset(aram->ptr + offset, 0, run);
         if (mirror)
            memset(mirror, 0, run);
      }

      bytes   -= run;
      ar_addr += run;
      mm_addr += run;
      if (mram)
      {
         mram      += run;
         available -= run;
         /* past its end, which raises an alert, there is no more of it */
         if (!available && bytes)
            mram = mem_get_pointer_and_size(dspi->memory, mm_addr, &available);
      }
   }
}

/* Past ARAM's end is the high speed port. False where it is not the main memory's. */
static bool dspi_transfer_hsp(dsp_interface_t *dspi, u32 bytes, bool is_to_mram)
{
   u8 *const mram = mem_get_pointer_for_range(dspi->memory, dspi->aram_dma.mm_addr, bytes);
   u32 done;
   if (!mram)
      return false;
   for (done = 0; done < bytes; done += HSP_TRANSFER_SIZE)
   {
      if (is_to_mram)
         hsp_read(dspi->hsp, dspi->aram_dma.ar_addr + done, mram + done);
      else
         hsp_write(dspi->hsp, dspi->aram_dma.ar_addr + done, mram + done);
   }
   return true;
}

static void dspi_do_aram_dma(dsp_interface_t *dspi)
{
   dspi_aram_dma_t *const dma = &dspi->aram_dma;
   const bool is_to_mram      = (dma->cnt & DSPI_ARAM_CNT_DIR) != 0;
   const u32 bytes            = dma->cnt & DSPI_ARAM_CNT_COUNT;
   bool is_done               = true;

   dspi->dsp_control |= DSPI_CR_DMA_STATE;
   /* the transfer rate has been measured on real hw */
   ct_schedule_event(dspi->timing, (s64)(bytes / 32) * 246, dspi->event_type_complete_aram, 0,
         CT_FROM_CPU);

#if COMMON_LOG_HAS_DEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSPINTERFACE, __FILE__, __LINE__,
         "DMA %08x bytes %s ARAM %08x, %s MRAM %08x", (unsigned)bytes, is_to_mram ? "from" : "to",
         (unsigned)dma->ar_addr, is_to_mram ? "to" : "from", (unsigned)dma->mm_addr);
#endif

   dma->ar_addr &= DSPI_ARAM_DMA_MASK;
   dma->mm_addr &= DSPI_ARAM_DMA_MASK;
   if (dma->ar_addr < dspi->aram.size)
      dspi_transfer_aram(dspi, bytes, is_to_mram);
   else
      is_done = !dspi->aram.wii_mode && dspi_transfer_hsp(dspi, bytes, is_to_mram);

   if (is_done)
   {
      dma->ar_addr += bytes;
      dma->mm_addr += bytes;
      dma->cnt     &= DSPI_ARAM_CNT_DIR;
   }
}

u8 dspi_read_aram(const dsp_interface_t *dspi, u32 address)
{
   if (dspi->aram.wii_mode && !(address & 0x10000000))
      return mem_read_u8(dspi->memory, address & dspi->memory->ram_mask);
   return dspi->aram.ptr[address & dspi->aram.mask];
}

void dspi_write_aram(dsp_interface_t *dspi, u8 value, u32 address)
{
   /* TODO: verify this on Wii */
   dspi->aram.ptr[address & dspi->aram.mask] = value;
}

/* The registers. @ctx is the interface. */

static u16 dspi_mail_to_dsp_hi_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   dsp_interface_t *const dspi = (dsp_interface_t*)ctx;
   (void)system;
   (void)addr;
   dspi_catch_up_for_mail(dspi);
   return dsp_emu_read_mailbox_high(dspi->dsp_emulator, true);
}

static void dspi_mail_to_dsp_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   (void)addr;
   dsp_emu_write_mailbox_high(((dsp_interface_t*)ctx)->dsp_emulator, true, val);
}

static u16 dspi_mail_to_dsp_lo_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)system;
   (void)addr;
   return dsp_emu_read_mailbox_low(((dsp_interface_t*)ctx)->dsp_emulator, true);
}

static void dspi_mail_to_dsp_lo_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   (void)addr;
   dsp_emu_write_mailbox_low(((dsp_interface_t*)ctx)->dsp_emulator, true, val);
}

static u16 dspi_mail_from_dsp_hi_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   dsp_interface_t *const dspi = (dsp_interface_t*)ctx;
   (void)system;
   (void)addr;
   dspi_catch_up_for_mail(dspi);
   return dsp_emu_read_mailbox_high(dspi->dsp_emulator, false);
}

static u16 dspi_mail_from_dsp_lo_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)system;
   (void)addr;
   return dsp_emu_read_mailbox_low(((dsp_interface_t*)ctx)->dsp_emulator, false);
}

static u16 dspi_control_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   const dsp_interface_t *const dspi = (const dsp_interface_t*)ctx;
   (void)system;
   (void)addr;
   return (u16)((dspi->dsp_control & ~DSPI_CR_EMULATOR)
         | (dsp_emu_read_control_register(dspi->dsp_emulator) & DSPI_CR_EMULATOR));
}

static void dspi_control_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   /* what a write sets: the DSP's flags, the interrupt masks and the padding */
   const u32 written = DSPI_CR_EMULATOR | DSPI_CR_AID_MASK | DSPI_CR_ARAM_MASK | DSPI_CR_DSP_MASK
      | DSPI_CR_PAD;
   dsp_interface_t *const dspi = (dsp_interface_t*)ctx;
   const u32 value = (val & ~DSPI_CR_EMULATOR)
      | (dsp_emu_write_control_register(dspi->dsp_emulator, val) & DSPI_CR_EMULATOR);
   (void)system;
   (void)addr;

   /* Not really sure if this is correct, but it works... Kind of a hack because DSPI_CR_EMULATOR
    * should make this bit only viewable to DSP emulator */
   if (val & DSPI_CR_RESET)
      dspi->audio_dma.control = 0;

   /* and the interrupts written 1 are cleared */
   dspi->dsp_control = (u16)(((dspi->dsp_control & ~written) | (value & written))
         & ~(value & DSPI_INTERRUPTS));

   if (dspi->dsp_control & DSPI_CR_PAD)
      common_msg_alert(DSPI_ALERT, "DSPInterface (w) DSP state (CC00500A) gets a value with junk "
            "in the padding %08x", (unsigned)val);

   dspi_update_interrupts(dspi);
}

/* The count's low half starts the DMA */
static void dspi_aram_dma_cnt_lo_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   dsp_interface_t *const dspi = (dsp_interface_t*)ctx;
   (void)system;
   (void)addr;
   dspi->aram_dma.cnt = (dspi->aram_dma.cnt & 0xFFFF0000) | (val & WMASK_LO_ALIGN_32BIT);
   dspi_do_aram_dma(dspi);
}

static void dspi_audio_dma_start_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   (void)addr;
   *mmio_high_part(&((dsp_interface_t*)ctx)->audio_dma.source_address) =
      (u16)(val & (core_system_is_wii() ? WMASK_AUDIO_HI_WII : WMASK_AUDIO_HI_GC));
}

static void dspi_audio_dma_control_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   dsp_interface_t *const dspi = (dsp_interface_t*)ctx;
   dspi_audio_dma_t *const dma = &dspi->audio_dma;
   const bool was_enabled      = (dma->control & DSPI_AUDIO_DMA_ENABLE) != 0;
   (void)system;
   (void)addr;
   dma->control = val;

   /* Only load new values if we're not already doing a DMA transfer, otherwise just let the new
    * values be autoloaded in when the current transfer ends. */
   if (was_enabled || !(val & DSPI_AUDIO_DMA_ENABLE))
      return;
   dma->current_source_address = dma->source_address;
   dma->remaining_blocks_count = val & DSPI_AUDIO_DMA_BLOCKS;

   common_log(COMMON_LOG_LINFO, COMMON_LOG_AUDIO_INTERFACE, __FILE__, __LINE__,
         "Audio DMA configured: %u blocks from %#010x", (unsigned)dma->remaining_blocks_count,
         (unsigned)dma->source_address);

   /* TODO: need hardware tests for the timing of this interrupt.
    * Sky Crawlers crashes at boot if this is scheduled less than 87 cycles in the future.
    * Other Namco games crash too, see issue 9509. For now we will just push it to 200 cycles */
   ct_schedule_event(dspi->timing, 200, dspi->event_type_generate_dsp_interrupt, DSP_INT_AID,
         CT_FROM_CPU);
}

/* remaining_blocks_count is zero-based. DreamMix World Fighters will hang if it never reaches
 * zero. */
static u16 dspi_audio_dma_blocks_left_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   const u16 count = ((const dsp_interface_t*)ctx)->audio_dma.remaining_blocks_count;
   (void)system;
   (void)addr;
   return count ? (u16)(count - 1) : 0;
}

/* A register that is only memory */
static void dspi_register_direct(mmio_mapping_t *mmio, u32 addr, u16 *reg, u32 mask)
{
   mmio_register16(mmio, addr, mmio_direct_read16(reg, 0xFFFFFFFF),
         mmio_direct_write16(reg, mask));
}

void dspi_register_mmio(dsp_interface_t *dspi, mmio_mapping_t *mmio, u32 base)
{
   const uintptr_t ctx        = (uintptr_t)dspi;
   dspi_aram_dma_t *const dma = &dspi->aram_dma;
   u32 *const audio_source    = &dspi->audio_dma.source_address;
   u32 i;

   mmio_register16(mmio, base | DSP_MAIL_TO_DSP_HI,
         mmio_complex_read16(dspi_mail_to_dsp_hi_read, ctx),
         mmio_complex_write16(dspi_mail_to_dsp_hi_write, ctx));
   mmio_register16(mmio, base | DSP_MAIL_TO_DSP_LO,
         mmio_complex_read16(dspi_mail_to_dsp_lo_read, ctx),
         mmio_complex_write16(dspi_mail_to_dsp_lo_write, ctx));
   mmio_register16(mmio, base | DSP_MAIL_FROM_DSP_HI,
         mmio_complex_read16(dspi_mail_from_dsp_hi_read, ctx), mmio_invalid_write16());
   mmio_register16(mmio, base | DSP_MAIL_FROM_DSP_LO,
         mmio_complex_read16(dspi_mail_from_dsp_lo_read, ctx), mmio_invalid_write16());
   mmio_register16(mmio, base | DSP_CONTROL, mmio_complex_read16(dspi_control_read, ctx),
         mmio_complex_write16(dspi_control_write, ctx));

   dspi_register_direct(mmio, base | AR_INFO, &dspi->aram_info, WMASK_AR_INFO);
   mmio_register16(mmio, base | AR_MODE, mmio_direct_read16(&dspi->aram_mode, 0xFFFFFFFF),
         mmio_invalid_write16());
   dspi_register_direct(mmio, base | AR_REFRESH, &dspi->aram_refresh, WMASK_AR_REFRESH);
   dspi_register_direct(mmio, base | AR_DMA_MMADDR_H, mmio_high_part(&dma->mm_addr), WMASK_AR_HI);
   dspi_register_direct(mmio, base | AR_DMA_MMADDR_L, mmio_low_part(&dma->mm_addr),
         WMASK_LO_ALIGN_32BIT);
   dspi_register_direct(mmio, base | AR_DMA_ARADDR_H, mmio_high_part(&dma->ar_addr), WMASK_AR_HI);
   dspi_register_direct(mmio, base | AR_DMA_ARADDR_L, mmio_low_part(&dma->ar_addr),
         WMASK_LO_ALIGN_32BIT);
   dspi_register_direct(mmio, base | AR_DMA_CNT_H, mmio_high_part(&dma->cnt),
         WMASK_AR_HI | WMASK_AR_CNT_DIR);
   mmio_register16(mmio, base | AR_DMA_CNT_L,
         mmio_direct_read16(mmio_low_part(&dma->cnt), 0xFFFFFFFF),
         mmio_complex_write16(dspi_aram_dma_cnt_lo_write, ctx));

   mmio_register16(mmio, base | AUDIO_DMA_START_HI,
         mmio_direct_read16(mmio_high_part(audio_source), 0xFFFFFFFF),
         mmio_complex_write16(dspi_audio_dma_start_hi_write, ctx));
   dspi_register_direct(mmio, base | AUDIO_DMA_START_LO, mmio_low_part(audio_source),
         WMASK_LO_ALIGN_32BIT);
   mmio_register16(mmio, base | AUDIO_DMA_CONTROL_LEN,
         mmio_direct_read16(&dspi->audio_dma.control, 0xFFFFFFFF),
         mmio_complex_write16(dspi_audio_dma_control_write, ctx));
   mmio_register16(mmio, base | AUDIO_DMA_BLOCKS_LEFT,
         mmio_complex_read16(dspi_audio_dma_blocks_left_read, ctx), mmio_invalid_write16());

   /* 32-bit accesses are made of two 16-bit ones */
   for (i = 0; i < 0x1000; i += 4)
      mmio_register32(mmio, base | i, mmio_read_to_smaller32(mmio, base | i, base | (i + 2)),
            mmio_write_to_smaller32(mmio, base | i, base | (i + 2)));
}
