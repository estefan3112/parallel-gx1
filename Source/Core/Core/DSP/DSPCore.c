/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2004 Duddie & Tratax
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/DSPCore.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"

#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#if defined(_M_X86_64)
#include "Core/DSP/Jit/x64/DSPEmitter.h"
#endif

#define DSP_CORE_ASK(text) \
   common_msg_alert(true, COMMON_MSG_QUESTION, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, text)

typedef struct dsp_rom_hashes
{
   u32 irom; /* dsp_rom.bin */
   u32 coef; /* dsp_coef.bin */
} dsp_rom_hashes_t;

static const dsp_rom_hashes_t s_known_roms[7] = {
      /* Official Nintendo ROM */
      {0x66f334fe, 0xf3b93527},

      /* v0.1: LM1234 replacement ROM (Zelda UCode only) */
      {0x9c8f593c, 0x10000001},

      /* v0.2: delroth's improvement on LM1234 replacement ROM (Zelda and AX only,
       * IPL/Card/GBA still broken) */
      {0xd9907f71, 0xb019c2fb},

      /* v0.2.1: above with improved resampling coefficients */
      {0xd9907f71, 0xdb6880c1},

      /* v0.3: above with support for GBA ucode */
      {0x3aa4a793, 0xa4a575f5},

      /* v0.3.1: above with fix to skip bootucode_ax when running from ROM entrypoint */
      {0x128ea7a2, 0xa4a575f5},

      /* v0.4: above with fixes for invalid use of SRS instruction */
      {0xe789b5a5, 0xa4a575f5}};

/* false when the ROMs are not the ones that work, and the user would rather replace them */
static bool sdsp_verify_roms(const sdsp_t *dsp)
{
   const u32 hash_irom = common_hash_adler32((const u8*)dsp->irom, DSP_IROM_BYTE_SIZE);
   const u32 hash_coef = common_hash_adler32((const u8*)dsp->coef, DSP_COEF_BYTE_SIZE);
   int rom = -1;
   unsigned i;

   for (i = 0; i < sizeof(s_known_roms) / sizeof(s_known_roms[0]); i++)
   {
      if (hash_irom == s_known_roms[i].irom && hash_coef == s_known_roms[i].coef)
         rom = (int)i;
   }

   if (rom < 0)
      return !DSP_CORE_ASK("Your DSP ROMs have incorrect hashes.\n\n"
            "Delete the dsp_rom.bin and dsp_coef.bin files in the GC folder in the User "
            "folder to use the free DSP ROM, or replace them with good dumps from a real "
            "GameCube/Wii.\n\n"
            "Would you like to stop now to fix the problem?\n"
            "If you select \"No\", audio might be garbled.");

   if (rom >= 1 && rom <= 5)
      return !DSP_CORE_ASK("You are using an old free DSP ROM made by the Dolphin Team.\n"
            "Due to emulation accuracy improvements, this ROM no longer works correctly.\n\n"
            "Delete the dsp_rom.bin and dsp_coef.bin files in the GC folder in the User folder "
            "to use the most recent free DSP ROM, or replace them with good dumps from a real "
            "GameCube/Wii.\n\n"
            "Would you like to stop now to fix the problem?\n"
            "If you select \"No\", audio might be garbled.");

   return true;
}

static void sdsp_free_pages(sdsp_t *dsp)
{
   if (dsp->irom)
      common_free_memory_pages(dsp->irom, DSP_IROM_BYTE_SIZE);
   if (dsp->iram)
      common_free_memory_pages(dsp->iram, DSP_IRAM_BYTE_SIZE);
   if (dsp->dram)
      common_free_memory_pages(dsp->dram, DSP_DRAM_BYTE_SIZE);
   if (dsp->coef)
      common_free_memory_pages(dsp->coef, DSP_COEF_BYTE_SIZE);
   dsp->irom = NULL;
   dsp->iram = NULL;
   dsp->dram = NULL;
   dsp->coef = NULL;
}

static bool sdsp_init(sdsp_t *dsp)
{
   unsigned i;

   dsp->step_counter = 0;
   dsp_host_init_accelerator(&dsp->accelerator, dsp);

   /* zeroed */
   dsp->irom = (u16*)common_allocate_memory_pages(DSP_IROM_BYTE_SIZE);
   dsp->iram = (u16*)common_allocate_memory_pages(DSP_IRAM_BYTE_SIZE);
   dsp->dram = (u16*)common_allocate_memory_pages(DSP_DRAM_BYTE_SIZE);
   dsp->coef = (u16*)common_allocate_memory_pages(DSP_COEF_BYTE_SIZE);
   if (!dsp->irom || !dsp->iram || !dsp->dram || !dsp->coef ||
         !dsp_host_load_roms(dsp->irom, dsp->coef) || !sdsp_verify_roms(dsp))
   {
      sdsp_free_pages(dsp);
      return false;
   }

   memset(&dsp->r, 0, sizeof(dsp->r));
   memset(dsp->reg_stack_ptrs, 0, sizeof(dsp->reg_stack_ptrs));
   memset(dsp->reg_stacks, 0, sizeof(dsp->reg_stacks));

   /* Fill IRAM with HALT opcodes. */
   for (i = 0; i < DSP_IRAM_SIZE; i++)
      dsp->iram[i] = 0x0021;

   /* Copied from a real console after the custom UCode has been loaded.
    * These are the indexing wrapping registers. */
   memset(dsp->r.wr, 0xff, sizeof(dsp->r.wr));

   dsp->r.sr |= SR_INT_ENABLE;
   dsp->r.sr |= SR_EXT_INT_ENABLE;

   dsp->control_reg = CR_INIT | CR_HALT;
   sdsp_init_ifx(dsp);
   /* Mostly keep IRAM write protected. We unprotect only when DMA-ing
    * in new ucodes. */
   common_write_protect_memory(dsp->iram, DSP_IRAM_BYTE_SIZE, false);
   return true;
}

void sdsp_check_external_interrupt(sdsp_t *dsp)
{
   if ((dsp->control_reg & CR_EXTERNAL_INT) == 0 || (dsp->r.sr & SR_EXT_INT_ENABLE) == 0)
      return;

   /* Signal the SPU about new mail */
   sdsp_set_exception(dsp, DSP_EXCEPTION_EXTERNAL_INTERRUPT);

   dsp->control_reg &= ~CR_EXTERNAL_INT;
}

bool sdsp_take_exception(sdsp_t *dsp)
{
   int i;

   for (i = 7; i > 0; i--)
   {
      if ((dsp->exceptions & (1U << i)) == 0)
         continue;

      /* Seems exp int are not masked by sr_int_enable */
      if ((dsp->r.sr & SR_INT_ENABLE) != 0 || i == DSP_EXCEPTION_EXTERNAL_INTERRUPT)
      {
         /* store pc and sr until RTI */
         sdsp_push_stack(dsp, DSP_STACK_CALL, dsp->pc);
         sdsp_push_stack(dsp, DSP_STACK_DATA, dsp->r.sr);

         dsp->pc = (u16)(i * 2);
         dsp->exceptions &= ~(1 << i);
         if (i == DSP_EXCEPTION_EXTERNAL_INTERRUPT)
            dsp->r.sr &= ~SR_EXT_INT_ENABLE;
         else
            dsp->r.sr &= ~SR_INT_ENABLE;
         return true;
      }
#if COMMON_LOG_HAS_DEBUG
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "Firing exception %d failed", i);
#endif
   }

   return false;
}

/* The memory map */

u16 sdsp_read_imem_other(const sdsp_t *dsp, u16 address)
{
   /* 8xxx IROM - contains code to receive code for IRAM, and a bunch of mixing loops. */
   if ((address >> 12) == 0x8)
      return dsp->irom[address & DSP_IROM_MASK];

   /* Unmapped/non-existing memory */
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
         "%04x DSP ERROR: Executing from invalid (%04x) memory", (unsigned)dsp->pc,
         (unsigned)address);
   return 0;
}

u16 sdsp_read_dmem_other(sdsp_t *dsp, u16 address)
{
   switch (address >> 12)
   {
      case 0x1: /* 1xxx COEF */
         return dsp->coef[address & DSP_COEF_MASK];

      case 0xf: /* Fxxx HW regs */
         return sdsp_read_ifx(dsp, address);

      default: /* Unmapped/non-existing memory */
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
               "%04x DSP ERROR: Read from UNKNOWN (%04x) memory", (unsigned)dsp->pc,
               (unsigned)address);
         return 0;
   }
}

void sdsp_write_dmem_other(sdsp_t *dsp, u16 address, u16 value)
{
   if ((address >> 12) == 0xf) /* Fxxx HW regs */
      sdsp_write_ifx(dsp, address, value);
   else /* Unmapped/non-existing memory */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "%04x DSP ERROR: Write to UNKNOWN (%04x) memory", (unsigned)dsp->pc,
            (unsigned)address);
}

void sdsp_skip(sdsp_t *dsp)
{
   dsp->pc += dsp_opcode(sdsp_read_imem(dsp, dsp->pc))->size;
}

static void sdsp_do_state(sdsp_t *dsp, pointer_wrap_t *p)
{
   unsigned i;

   POINTER_WRAP_DO(p, dsp->r);
   POINTER_WRAP_DO(p, dsp->pc);
   POINTER_WRAP_DO(p, dsp->control_reg);
   POINTER_WRAP_DO(p, dsp->control_reg_init_code_clear_time);
   POINTER_WRAP_DO(p, dsp->reg_stack_ptrs);
   POINTER_WRAP_DO(p, dsp->exceptions);
   pointer_wrap_do_atomic_int(p, &dsp->external_interrupt_waiting);
   POINTER_WRAP_DO(p, dsp->reg_stacks);

   POINTER_WRAP_DO(p, dsp->step_counter);
   POINTER_WRAP_DO(p, dsp->ifx_regs);
   dsp_accel_do_state(&dsp->accelerator, p);
   pointer_wrap_do_atomic_int(p, &dsp->mailbox[DSP_MAILBOX_CPU]);
   pointer_wrap_do_atomic_int(p, &dsp->mailbox[DSP_MAILBOX_DSP]);
   common_unwrite_protect_memory(dsp->iram, DSP_IRAM_BYTE_SIZE, false);
   pointer_wrap_do(p, dsp->iram, DSP_IRAM_BYTE_SIZE);
   common_write_protect_memory(dsp->iram, DSP_IRAM_BYTE_SIZE, false);
   if (pointer_wrap_is_read(p))
   {
      /* the recompiled code indexes the stacks with them */
      for (i = 0; i < 4; i++)
         dsp->reg_stack_ptrs[i] &= DSP_STACK_MASK;
      /* TODO: This uses the wrong endianness (producing bad disassembly)
       * and a bogus byte count (producing bad hashes) */
      dsp_host_code_loaded(dsp->core, (const u8*)dsp->iram, DSP_IRAM_BYTE_SIZE);
   }
   pointer_wrap_do(p, dsp->dram, DSP_DRAM_BYTE_SIZE);
}

dsp_core_t *dsp_core_new(void)
{
   dsp_core_t *core = (dsp_core_t*)calloc(1, sizeof(*core));
   if (!core)
      return NULL;
   core->dsp.core = core;
   retro_atomic_int_init(&core->dsp.external_interrupt_waiting, 0);
   retro_atomic_int_init(&core->dsp.mailbox[DSP_MAILBOX_CPU], 0);
   retro_atomic_int_init(&core->dsp.mailbox[DSP_MAILBOX_DSP], 0);
   dspint_init(&core->interpreter, &core->dsp);
   return core;
}

void dsp_core_delete(dsp_core_t *core)
{
   if (!core)
      return;
   dsp_core_shutdown(core);
   free(core);
}

bool dsp_core_initialize(dsp_core_t *core, bool jit, const char *capture_path)
{
   /* what the analysis of its code looks up */
   dsp_init_opcodes();

   if (!sdsp_init(&core->dsp))
      return false;

#if defined(_M_X86_64)
   /* the interpreter runs it where there is no memory for the recompiler */
   if (jit)
      core->jit = dspjit_new(core);
#else
   (void)jit;
#endif

   if (capture_path)
      common_pcap_open(&core->capture, capture_path, COMMON_PCAP_LINK_USER);

   core->running = true;
   return true;
}

void dsp_core_shutdown(dsp_core_t *core)
{
   if (!core->running)
      return;

   core->running = false;

#if defined(_M_X86_64)
   dspjit_delete(core->jit);
#endif
   core->jit = NULL;
   sdsp_free_pages(&core->dsp);
   common_pcap_close(&core->capture);
}

void dsp_core_reset(dsp_core_t *core)
{
   sdsp_t *dsp = &core->dsp;
   dsp->pc = DSP_RESET_VECTOR;
   memset(dsp->r.wr, 0xff, sizeof(dsp->r.wr));
   dsp_analyzer_analyze(&dsp->analyzer, dsp->iram, dsp->irom, dsp->pc);
}

void dsp_core_clear_iram(dsp_core_t *core)
{
#if defined(_M_X86_64)
   if (core->jit)
      dspjit_clear_iram(core->jit);
#else
   (void)core;
#endif
}

bool dsp_core_is_jit_created(const dsp_core_t *core)
{
   return core->jit != NULL;
}

void dsp_core_do_state(dsp_core_t *core, pointer_wrap_t *p)
{
   sdsp_do_state(&core->dsp, p);

#if defined(_M_X86_64)
   if (core->jit)
      dspjit_do_state(core->jit, p);
#endif
}

int dsp_core_run_cycles(dsp_core_t *core, int cycles)
{
   sdsp_t *dsp = &core->dsp;

   /* One raised while the DSP had it masked waits until the DSP takes it. */
   if ((dsp->control_reg & (CR_EXTERNAL_INT | CR_HALT)) == CR_EXTERNAL_INT)
   {
      sdsp_check_external_interrupt(dsp);
      sdsp_check_exceptions(dsp);
   }

#if defined(_M_X86_64)
   if (core->jit)
      return dspjit_run_cycles(core->jit, (u16)cycles);
#endif

   if (core->running && cycles > 0)
      return dspint_run_cycles(&core->interpreter, cycles);
   return cycles;
}

int dsp_core_run_cycles_thread(dsp_core_t *core, int cycles)
{
   return dspint_run_cycles_thread(&core->interpreter, cycles);
}

void dsp_core_set_external_interrupt(dsp_core_t *core, bool val)
{
   retro_atomic_store_release_int(&core->dsp.external_interrupt_waiting, val ? 1 : 0);
}

void dsp_core_check_external_interrupt(dsp_core_t *core)
{
   sdsp_check_external_interrupt(&core->dsp);
}

bool dsp_core_check_exceptions(dsp_core_t *core)
{
   return sdsp_check_exceptions(&core->dsp);
}

u32 dsp_core_peek_mailbox(const dsp_core_t *core, bool cpu_mailbox)
{
   return sdsp_peek_mailbox(&core->dsp, cpu_mailbox ? DSP_MAILBOX_CPU : DSP_MAILBOX_DSP);
}

u16 dsp_core_read_mailbox_high(dsp_core_t *core, bool cpu_mailbox)
{
   return sdsp_read_mailbox_high(&core->dsp, cpu_mailbox ? DSP_MAILBOX_CPU : DSP_MAILBOX_DSP);
}

u16 dsp_core_read_mailbox_low(dsp_core_t *core, bool cpu_mailbox)
{
   return sdsp_read_mailbox_low(&core->dsp, cpu_mailbox ? DSP_MAILBOX_CPU : DSP_MAILBOX_DSP);
}

void dsp_core_write_mailbox_high(dsp_core_t *core, bool cpu_mailbox, u16 value)
{
   sdsp_write_mailbox_high(
         &core->dsp, cpu_mailbox ? DSP_MAILBOX_CPU : DSP_MAILBOX_DSP, value);
}

void dsp_core_write_mailbox_low(dsp_core_t *core, bool cpu_mailbox, u16 value)
{
   sdsp_write_mailbox_low(&core->dsp, cpu_mailbox ? DSP_MAILBOX_CPU : DSP_MAILBOX_DSP, value);
}

u16 dsp_core_read_control_register(dsp_core_t *core)
{
   return dspint_read_control_register(&core->interpreter);
}

void dsp_core_write_control_register(dsp_core_t *core, u16 value)
{
   dspint_write_control_register(&core->interpreter, value);
}

/* The accelerator's (DSPAccelerator.h) */
void dsp_accel_do_state(dsp_accelerator_t *acc, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, acc->start_address);
   POINTER_WRAP_DO(p, acc->end_address);
   POINTER_WRAP_DO(p, acc->current_address);
   POINTER_WRAP_DO(p, acc->sample_format);
   POINTER_WRAP_DO(p, acc->yn1);
   POINTER_WRAP_DO(p, acc->yn2);
   POINTER_WRAP_DO(p, acc->pred_scale);
   pointer_wrap_do_bool(p, &acc->reads_stopped);
}
