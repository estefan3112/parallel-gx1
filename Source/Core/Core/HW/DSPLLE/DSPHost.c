/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/DSPHost.h"

#include <stdio.h>

#include <compat/strl.h>

#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"

#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPDisassembler.h"
#include "Core/HW/DSPInterface.h"
#include "Core/HW/DSPLLE/DSPLLE.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/SystemTimers.h"
#include "Core/SystemC.h"

#define DSP_HOST_PATH_SIZE 2048

/* The DSP core's host (DSP/DSPHost.h) */

/* A ROM of big endian words, the user's or the one that comes with the core, swapped from the
 * file straight into rom */
static bool dsp_host_load_rom(u16 *rom, const char *name, u32 size)
{
   char path[DSP_HOST_PATH_SIZE];
   rfile_loan_t loan;
   bool ok;
   u32 i;

   strlcpy(path, common_file_user_path(D_GCUSER_IDX), sizeof(path));
   strlcat(path, name, sizeof(path));
   if (!common_file_exists(path))
   {
      strlcpy(path, common_file_sys_directory(), sizeof(path));
      strlcat(path, GC_SYS_DIR DIR_SEP, sizeof(path));
      strlcat(path, name, sizeof(path));
   }

   if (!rfile_loan_begin(&loan, path))
      return false;

   ok = loan.size == size;
   if (ok)
   {
      for (i = 0; i < size / 2; i++)
         rom[i] = (u16)(loan.data[i * 2] << 8 | loan.data[i * 2 + 1]);
   }
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "%s has a wrong size (%lu, expected %lu)", path, (unsigned long)loan.size,
            (unsigned long)size);
   rfile_loan_end(&loan);
   return ok;
}

bool dsp_host_load_roms(u16 *irom, u16 *coef)
{
   return dsp_host_load_rom(irom, DSP_IROM, DSP_IROM_BYTE_SIZE) &&
         dsp_host_load_rom(coef, DSP_COEF, DSP_COEF_BYTE_SIZE);
}

void dsp_host_init_accelerator(dsp_accelerator_t *acc, struct sdsp *dsp)
{
   dsp_accel_init(acc, core_system_dsp(core_system_instance()), DSP_ACCEL_LLE, dsp);
}

void dsp_host_dma_to_dsp(u16 *dst, u32 addr, u32 size)
{
   mem_copy_from_emu_swapped16(core_system_memory(core_system_instance()), dst, addr, size);
}

void dsp_host_dma_from_dsp(const u16 *src, u32 addr, u32 size)
{
   mem_copy_to_emu_swapped16(core_system_memory(core_system_instance()), addr, src, size);
}

bool dsp_host_on_thread(void)
{
   return config_get_bool(&MAIN_DSP_THREAD);
}

void dsp_host_interrupt_request(void)
{
   /* Fire an interrupt on the PPC ASAP. */
   dspi_generate_interrupt_from_emu(core_system_dsp(core_system_instance()), DSP_INT_DSP, 0);
}

u64 dsp_host_time_base(void)
{
   return st_fake_time_base(core_system_timers(core_system_instance()));
}

void dsp_host_check_again(int cycles)
{
   ct_force_exception_check(core_system_timing(core_system_instance()), cycles);
}

void dsp_host_code_loaded(dsp_core_t *core, const u8 *code, size_t size)
{
   sdsp_t *dsp = &core->dsp;

   dsp->iram_crc = common_hash_ector(code, size);

   if (config_get_bool(&MAIN_DUMP_UCODE))
      dsp_dump_code(code, size, dsp->iram_crc);

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_DSPLLE, __FILE__, __LINE__, "g_dsp.iram_crc: %08x",
         (unsigned)dsp->iram_crc);

   dsp_core_clear_iram(core);
   dsp_analyzer_analyze(&dsp->analyzer, dsp->iram, dsp->irom, dsp->pc);
}

void dsp_host_code_loaded_from(dsp_core_t *core, u32 addr, size_t size)
{
   const u8 *code =
         mem_get_pointer_for_range(core_system_memory(core_system_instance()), addr, size);
   if (code)
   {
      dsp_host_code_loaded(core, code, size);
      return;
   }

   /* It is not in the emulated memory and has no hash, but the DSP's changed all the same. */
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
         "DSP code at %#010x is not in emulated memory", (unsigned)addr);
   dsp_core_clear_iram(core);
   dsp_analyzer_analyze(&core->dsp.analyzer, core->dsp.iram, core->dsp.irom, core->dsp.pc);
}

/* The LLE's host (HW/DSPLLE/DSPLLE.h) */

bool dsp_lle_host_initialize_core(dsp_core_t *core)
{
   char capture[DSP_HOST_PATH_SIZE];
   const bool captured = config_get_bool(&MAIN_DSP_CAPTURE_LOG);

   if (captured)
   {
      strlcpy(capture, common_file_user_path(D_DUMPDSP_IDX), sizeof(capture));
      strlcat(capture, "dsp.pcap", sizeof(capture));
   }

   return dsp_core_initialize(core, config_get_bool(&MAIN_DSP_JIT), captured ? capture : NULL);
}

void dsp_lle_host_disable_dsp_thread(void)
{
   config_set_bool(config_base_or_current(&MAIN_DSP_THREAD.at), &MAIN_DSP_THREAD, false);
}

void dsp_lle_do_state(dsp_lle_t *lle, pointer_wrap_t *p)
{
   bool is_hle = false;
   s32 cycle_count;

   pointer_wrap_do_bool(p, &is_hle);
   if (is_hle && pointer_wrap_is_read(p))
   {
      core_display_message("State is incompatible with current DSP engine. Aborting load state.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }
   dsp_core_do_state(dsp_lle_core(lle), p);
   cycle_count = dsp_lle_cycle_count(lle);
   POINTER_WRAP_DO(p, cycle_count);
   if (pointer_wrap_is_read(p))
      dsp_lle_set_cycle_count(lle, cycle_count);
}
