/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_COMMAND_PROCESSOR_H
#define VIDEOCOMMON_COMMAND_PROCESSOR_H

/* The command processor: the FIFO's registers, which the CPU thread and the GPU side share,
 * its MMIO and its interrupt. A plain struct and functions on it, as everything here is to
 * be. */

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct mmio_mapping;
struct ct_event_type;

/* The FIFO registers the CPU and GPU threads share: u32 values in atomic words. */
static INLINE u32 cp_load_reg(const retro_atomic_int_t* reg)
{
  return (u32)retro_atomic_load_relaxed_int(reg);
}

static INLINE void cp_store_reg(retro_atomic_int_t* reg, u32 value)
{
  retro_atomic_store_relaxed_int(reg, (int)value);
}

/* Of what tells the GPU's thread that there is more for it: whatever was written before is there
 * for a thread that loads this. RAM the distance covers, and the registers behind the switch
 * that turns reads on. */
static INLINE u32 cp_load_reg_acquire(const retro_atomic_int_t* reg)
{
  return (u32)retro_atomic_load_acquire_int(reg);
}

static INLINE void cp_store_reg_release(retro_atomic_int_t* reg, u32 value)
{
  retro_atomic_store_release_int(reg, (int)value);
}

typedef struct cp_fifo
{
  retro_atomic_int_t CPBase;
  retro_atomic_int_t CPEnd;
  retro_atomic_int_t CPHiWatermark;
  retro_atomic_int_t CPLoWatermark;
  retro_atomic_int_t CPReadWriteDistance;
  retro_atomic_int_t CPWritePointer;
  retro_atomic_int_t CPReadPointer;
  retro_atomic_int_t CPBreakpoint;
  retro_atomic_int_t SafeCPReadPointer;

  retro_atomic_int_t bFF_GPLinkEnable;
  retro_atomic_int_t bFF_GPReadEnable;
  retro_atomic_int_t bFF_BPEnable;
  retro_atomic_int_t bFF_BPInt;
  retro_atomic_int_t bFF_Breakpoint;

  retro_atomic_int_t bFF_LoWatermarkInt;
  retro_atomic_int_t bFF_HiWatermarkInt;

  retro_atomic_int_t bFF_LoWatermark;
  retro_atomic_int_t bFF_HiWatermark;
} cp_fifo_t;

/* Internal hardware addresses */
enum
{
  CP_STATUS_REGISTER = 0x00,
  CP_CTRL_REGISTER = 0x02,
  CP_CLEAR_REGISTER = 0x04,
  CP_PERF_SELECT = 0x06,
  CP_UNK_0A_REGISTER = 0x0A,
  CP_FIFO_BASE_LO = 0x20,
  CP_FIFO_BASE_HI = 0x22,
  CP_FIFO_END_LO = 0x24,
  CP_FIFO_END_HI = 0x26,
  CP_FIFO_HI_WATERMARK_LO = 0x28,
  CP_FIFO_HI_WATERMARK_HI = 0x2a,
  CP_FIFO_LO_WATERMARK_LO = 0x2c,
  CP_FIFO_LO_WATERMARK_HI = 0x2e,
  CP_FIFO_RW_DISTANCE_LO = 0x30,
  CP_FIFO_RW_DISTANCE_HI = 0x32,
  CP_FIFO_WRITE_POINTER_LO = 0x34,
  CP_FIFO_WRITE_POINTER_HI = 0x36,
  CP_FIFO_READ_POINTER_LO = 0x38,
  CP_FIFO_READ_POINTER_HI = 0x3A,
  CP_FIFO_BP_LO = 0x3C,
  CP_FIFO_BP_HI = 0x3E,
  CP_XF_RASBUSY_L = 0x40,
  CP_XF_RASBUSY_H = 0x42,
  CP_XF_CLKS_L = 0x44,
  CP_XF_CLKS_H = 0x46,
  CP_XF_WAIT_IN_L = 0x48,
  CP_XF_WAIT_IN_H = 0x4a,
  CP_XF_WAIT_OUT_L = 0x4c,
  CP_XF_WAIT_OUT_H = 0x4e,
  CP_VCACHE_METRIC_CHECK_L = 0x50,
  CP_VCACHE_METRIC_CHECK_H = 0x52,
  CP_VCACHE_METRIC_MISS_L = 0x54,
  CP_VCACHE_METRIC_MISS_H = 0x56,
  CP_VCACHE_METRIC_STALL_L = 0x58,
  CP_VCACHE_METRIC_STALL_H = 0x5A,
  CP_CLKS_PER_VTX_IN_L = 0x60,
  CP_CLKS_PER_VTX_IN_H = 0x62,
  CP_CLKS_PER_VTX_OUT = 0x64
};

/* FIFO status register */
typedef union cp_status_reg
{
  struct
  {
    u16 OverflowHiWatermark : 1;
    u16 UnderflowLoWatermark : 1;
    u16 ReadIdle : 1;
    u16 CommandIdle : 1;
    u16 Breakpoint : 1;
    u16 : 11;
  };
  u16 Hex;
} cp_status_reg_t;

/* FIFO control register */
typedef union cp_ctrl_reg
{
  struct
  {
    u16 GPReadEnable : 1;
    u16 BPEnable : 1;
    u16 FifoOverflowIntEnable : 1;
    u16 FifoUnderflowIntEnable : 1;
    u16 GPLinkEnable : 1;
    u16 BPInt : 1;
    u16 : 10;
  };
  u16 Hex;
} cp_ctrl_reg_t;

/* FIFO clear register */
typedef union cp_clear_reg
{
  struct
  {
    u16 ClearFifoOverflow : 1;
    u16 ClearFifoUnderflow : 1;
    /* set by GXClearGPMetric */
    u16 ClearMetrics : 1;
    u16 : 13;
  };
  u16 Hex;
} cp_clear_reg_t;

/* The CP's physical addresses ignore some of the upper bits, which depend on the platform: seen
 * by setting its MMIO registers to 0xffffffff and reading them back. */
static INLINE u32 cp_physical_address_mask(bool is_wii)
{
  return is_wii ? 0x1fffffff : 0x03ffffff;
}

struct core_timing;
struct fifo_manager;
struct processor_interface;

typedef struct command_processor
{
  core_system_t* system;
  struct fifo_manager* gpu;
  struct processor_interface* pi;
  struct core_timing* timing;

  /* shared by the GPU side and the CPU thread: only the FIFO and the CP use it */
  cp_fifo_t fifo;
  /* cp_ctrl_reg.GPReadEnable for the GPU's side, which cannot look at the register: off before
   * bFF_GPReadEnable, which the GPU still catches up under */
  retro_atomic_int_t is_reading_asked;

  struct ct_event_type* event_type_update_interrupts;

  /* STATE_TO_SAVE */
  cp_status_reg_t cp_status_reg;
  cp_ctrl_reg_t cp_ctrl_reg;
  cp_clear_reg_t cp_clear_reg;
  u16 perf_select;
  u16 unk_0a_reg;

  retro_atomic_int_t interrupt_set;
  retro_atomic_int_t interrupt_waiting;

  bool is_fifo_error_seen;
} command_processor_t;

/* Made with the system, and what it goes through, before Init */
void cp_construct(command_processor_t* cp, core_system_t* system, struct fifo_manager* gpu,
                  struct processor_interface* pi, struct core_timing* timing);

void cp_init(command_processor_t* cp);
void cp_do_state(command_processor_t* cp, struct pointer_wrap* p);

void cp_register_mmio(command_processor_t* cp, struct mmio_mapping* mmio, u32 base);

void cp_set_status_from_gpu(command_processor_t* cp);
void cp_set_status_from_cpu(command_processor_t* cp);
void cp_gather_pipe_bursted(command_processor_t* cp);
void cp_update_interrupts(command_processor_t* cp, bool set);

static INLINE bool cp_is_interrupt_waiting(const command_processor_t* cp)
{
  return retro_atomic_load_seq_cst_int(&cp->interrupt_waiting) != 0;
}

void cp_set_control_register(command_processor_t* cp);
void cp_set_status_register(command_processor_t* cp);
void cp_reset_fifo(command_processor_t* cp);

void cp_handle_unknown_opcode(command_processor_t* cp, u8 cmd_byte, const u8* buffer,
                              bool preprocess);

RETRO_END_DECLS

#endif
