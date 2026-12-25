/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2004 Duddie & Tratax
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_DSP_CORE_H
#define CORE_DSP_DSP_CORE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/PcapFile.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct dsp_emitter;

/* The DSP at the instruction level: its state, and the interpreter or the recompiler that runs
 * it. The LLE (HW/DSPLLE/DSPLLE.h) drives it. */

enum
{
   DSP_IRAM_BYTE_SIZE = 0x2000,
   DSP_IRAM_SIZE = 0x1000,
   DSP_IRAM_MASK = 0x0fff
};

enum
{
   DSP_IROM_BYTE_SIZE = 0x2000,
   DSP_IROM_SIZE = 0x1000,
   DSP_IROM_MASK = 0x0fff
};

enum
{
   DSP_DRAM_BYTE_SIZE = 0x2000,
   DSP_DRAM_SIZE = 0x1000,
   DSP_DRAM_MASK = 0x0fff
};

enum
{
   DSP_COEF_BYTE_SIZE = 0x1000,
   DSP_COEF_SIZE = 0x800,
   DSP_COEF_MASK = 0x7ff
};

enum
{
   DSP_RESET_VECTOR = 0x8000
};

enum
{
   DSP_STACK_DEPTH = 0x20,
   DSP_STACK_MASK = 0x1f
};

enum
{
   DSP_CR_IMEM = 2,
   DSP_CR_DMEM = 0,
   DSP_CR_TO_CPU = 1,
   DSP_CR_FROM_CPU = 0
};

/* Register table taken from libasnd */
enum
{
   /* Address registers */
   DSP_REG_AR0 = 0x00,
   DSP_REG_AR1 = 0x01,
   DSP_REG_AR2 = 0x02,
   DSP_REG_AR3 = 0x03,

   /* Indexing registers (actually, mostly used as increments) */
   DSP_REG_IX0 = 0x04,
   DSP_REG_IX1 = 0x05,
   DSP_REG_IX2 = 0x06,
   DSP_REG_IX3 = 0x07,

   /* Address wrapping registers. should be initialized to 0xFFFF if not used. */
   DSP_REG_WR0 = 0x08,
   DSP_REG_WR1 = 0x09,
   DSP_REG_WR2 = 0x0a,
   DSP_REG_WR3 = 0x0b,

   /* Stacks */
   DSP_REG_ST0 = 0x0c,
   DSP_REG_ST1 = 0x0d,
   DSP_REG_ST2 = 0x0e,
   DSP_REG_ST3 = 0x0f,

   /* Seems to be the top 8 bits of LRS/SRS. */
   DSP_REG_CR = 0x12,
   DSP_REG_SR = 0x13,

   /* Product */
   DSP_REG_PRODL = 0x14,
   DSP_REG_PRODM = 0x15,
   DSP_REG_PRODH = 0x16,
   DSP_REG_PRODM2 = 0x17,

   DSP_REG_AXL0 = 0x18,
   DSP_REG_AXL1 = 0x19,
   DSP_REG_AXH0 = 0x1a,
   DSP_REG_AXH1 = 0x1b,

   /* Accumulator (global) */
   DSP_REG_ACL0 = 0x1c, /* Low accumulator */
   DSP_REG_ACL1 = 0x1d,
   DSP_REG_ACM0 = 0x1e, /* Mid accumulator */
   DSP_REG_ACM1 = 0x1f,
   DSP_REG_ACH0 = 0x10, /* Sign extended 8 bit register 0 */
   DSP_REG_ACH1 = 0x11  /* Sign extended 8 bit register 1 */
};

enum
{
   /* Magic values used by DSPTables.h
    * These do not correspond to real registers like above, but instead combined versions of the
    * registers. */
   DSP_REG_ACC0_FULL = 0x20,
   DSP_REG_ACC1_FULL = 0x21,
   DSP_REG_AX0_FULL = 0x22,
   DSP_REG_AX1_FULL = 0x23
};

/* Hardware registers address */
enum
{
   DSP_COEF_A1_0 = 0xa0,

   DSP_DSCR = 0xc9,  /* DSP DMA Control Reg */
   DSP_DSPA = 0xcd,  /* DSP DMA Address (DSP) */
   DSP_DSBL = 0xcb,  /* DSP DMA Block Length */
   DSP_DSMAH = 0xce, /* DSP DMA Address High (External) */
   DSP_DSMAL = 0xcf, /* DSP DMA Address Low (External) */

   DSP_FORMAT = 0xd1, /* Sample format */
   DSP_ACUNK = 0xd2,  /* Set to 3 on my dumps */
   DSP_ACDRAW = 0xd3, /* Raw accelerator accesses */
   DSP_ACSAH = 0xd4,  /* Start of loop */
   DSP_ACSAL = 0xd5,
   DSP_ACEAH = 0xd6, /* End of sample (and loop) */
   DSP_ACEAL = 0xd7,
   DSP_ACCAH = 0xd8, /* Current playback position */
   DSP_ACCAL = 0xd9,
   DSP_PRED_SCALE = 0xda, /* ADPCM predictor and scale */
   DSP_YN1 = 0xdb,
   DSP_YN2 = 0xdc,
   DSP_ACDSAMP = 0xdd, /* Accelerator sample reads, processed differently depending on FORMAT */
   DSP_GAIN = 0xde,
   DSP_ACIN = 0xdf, /* Feeds PCM samples written here */

   DSP_AMDM = 0xef, /* ARAM DMA Request Mask 0: DMA with ARAM unmasked 1: masked */

   DSP_DIRQ = 0xfb, /* DSP Irq Rest */
   DSP_DMBH = 0xfc, /* DSP Mailbox H */
   DSP_DMBL = 0xfd, /* DSP Mailbox L */
   DSP_CMBH = 0xfe, /* CPU Mailbox H */
   DSP_CMBL = 0xff  /* CPU Mailbox L */
};

/* The stacks, each with its top in a register (DSP_REG_ST0 on) */
enum
{
   DSP_STACK_CALL = 0,
   DSP_STACK_DATA,
   DSP_STACK_LOOP_ADDRESS,
   DSP_STACK_LOOP_COUNTER
};

/* cr (Not g_dsp.r[CR]) bits
 * See HW/DSP.c. */
enum
{
   CR_RESET = 0x0001,
   CR_EXTERNAL_INT = 0x0002,
   CR_HALT = 0x0004,
   CR_INIT_CODE = 0x0400,
   CR_INIT = 0x0800
};

/* SR bits */
enum
{
   SR_CARRY = 0x0001,
   SR_OVERFLOW = 0x0002,
   SR_ARITH_ZERO = 0x0004,
   SR_SIGN = 0x0008,
   SR_OVER_S32 = 0x0010, /* Set when there was mod/tst/cmp on accu and result is over s32 */
   SR_TOP2BITS = 0x0020, /* If the upper (ac?.m/ax?.h) 2 bits are equal */
   SR_LOGIC_ZERO = 0x0040,
   /* Set at the same time as 0x2 (under same conditions) - but not cleared the same */
   SR_OVERFLOW_STICKY = 0x0080,
   SR_100 = 0x0100, /* Unknown, always reads back as 0 */
   /* Not 100% sure but duddie says so. This should replace the hack, if so. */
   SR_INT_ENABLE = 0x0200,
   SR_400 = 0x0400,            /* Unknown */
   SR_EXT_INT_ENABLE = 0x0800, /* Appears in zelda - seems to disable external interrupts */
   SR_1000 = 0x1000,           /* Unknown */
   SR_MUL_MODIFY = 0x2000,     /* 1 = normal. 0 = x2 (M0, M2) (Free mul by 2) */
   /* 0 = "16", 1 = "40" (SET16, SET40). Controls sign extension when loading mid accums and data
    * saturation for stores from mid accums. */
   SR_40_MODE_BIT = 0x4000,
   /* 0 = normal. 1 = unsigned (CLR15, SET15). If set, treats ax?.l as unsigned (MULX family
    * only). */
   SR_MUL_UNSIGNED = 0x8000,

   /* This should be the bits affected by CMP. Does not include logic zero. */
   SR_CMP_MASK = 0x3f
};

/* The exceptions, each with its vector at twice its number */
enum
{
   DSP_EXCEPTION_STACK_OVERFLOW = 1,                   /* 0x0002 stack under/over flow */
   DSP_EXCEPTION_2 = 2,                                /* 0x0004 */
   DSP_EXCEPTION_ACCELERATOR_RAW_READ_OVERFLOW = 3,    /* 0x0006 */
   DSP_EXCEPTION_ACCELERATOR_RAW_WRITE_OVERFLOW = 4,   /* 0x0008 */
   DSP_EXCEPTION_ACCELERATOR_SAMPLE_READ_OVERFLOW = 5, /* 0x000a */
   DSP_EXCEPTION_6 = 6,                                /* 0x000c */
   DSP_EXCEPTION_EXTERNAL_INTERRUPT = 7                /* 0x000e external int (message from CPU) */
};

enum
{
   DSP_MAILBOX_CPU = 0,
   DSP_MAILBOX_DSP = 1
};

typedef struct dsp_regs
{
   u16 ar[4];
   u16 ix[4];
   u16 wr[4];
   u16 st[4];
   u16 cr;
   u16 sr;

   union
   {
      u64 val;
      struct
      {
         u16 l;
         u16 m;
         u16 h;
         u16 m2; /* if this gets in the way, drop it. */
      } part;
   } prod;

   union
   {
      u32 val;
      struct
      {
         u16 l;
         u16 h;
      } part;
   } ax[2];

   union
   {
      u64 val;
      struct
      {
         u16 l;
         u16 m;
         u32 h; /* 32 bits so that val is fully sign-extended (only 8 bits are actually used) */
      } part;
   } ac[2];
} dsp_regs_t;

/* All the state of the DSP. The recompiled code reads it through a register, by offset. */
typedef struct sdsp
{
   dsp_regs_t r;
   u16 pc;

   /* This is NOT the same as r.cr.
    * This register is shared with the main emulation, see DSP.c
    * The engine has control over 0x0C07 of this reg.
    * Bits are defined in a struct in DSP.c. */
   u16 control_reg;
   u64 control_reg_init_code_clear_time;

   u8 reg_stack_ptrs[4];
   u8 exceptions; /* pending, a bit each */
   /* Nonzero when the CPU raised an interrupt; the DSP JIT reads it as a 32-bit word. */
   retro_atomic_int_t external_interrupt_waiting;
   bool reset_dspjit_codespace;

   /* DSP hardware stacks. They're mapped to a bunch of registers, such that writes
    * to them push and reads pop.
    * Let's make stack depth 32 for now, which is way more than what's needed.
    * The real DSP has different depths for the different stacks, but it would
    * be strange if any ucode relied on stack overflows since on the DSP, when
    * the stack overflows, you're screwed. */
   u16 reg_stacks[4][DSP_STACK_DEPTH];

   u16 *iram;
   u16 *dram;
   u16 *irom;
   u16 *coef;

   /* For debugging. */
   u32 iram_crc;
   u64 step_counter;

   /* Accelerator / DMA / other hardware registers. Not GPRs. */
   u16 ifx_regs[256];

   dsp_accelerator_t accelerator;
   retro_atomic_int_t mailbox[2]; /* u32 values, by DSP_MAILBOX_* */
   struct dsp_core *core;         /* the one it is in */
   dsp_analyzer_t analyzer;
} sdsp_t;

typedef struct dsp_core
{
   sdsp_t dsp; /* first */
   bool running;
   dsp_interpreter_t interpreter;
   struct dsp_emitter *jit; /* the x64 recompiler, when asked for and there is one */
   common_pcap_t capture;   /* of internal data transfers, open when one was asked for */
} dsp_core_t;

/* ---- The core, as the LLE has it ---- */

/* NULL when out of memory; made stopped */
dsp_core_t *dsp_core_new(void);
void dsp_core_delete(dsp_core_t *core);

/* Starts it with the ROMs the host loads (dsp_host_load_roms); false when they could not be, or
 * the user would rather replace them. With jit, by the recompiler where there is one.
 * capture_path is where internal data transfers are captured, as PCAP; NULL, they are not. */
bool dsp_core_initialize(dsp_core_t *core, bool jit, const char *capture_path);
void dsp_core_shutdown(dsp_core_t *core);
/* As if the reset exception vector had been taken */
void dsp_core_reset(dsp_core_t *core);
/* The instruction memory changed: what was recompiled from it is stale */
void dsp_core_clear_iram(dsp_core_t *core);
bool dsp_core_is_jit_created(const dsp_core_t *core);
void dsp_core_do_state(dsp_core_t *core, struct pointer_wrap *p);

/* By the JIT if made, else the interpreter */
int dsp_core_run_cycles(dsp_core_t *core, int cycles);
/* By the interpreter, as the DSP thread does */
int dsp_core_run_cycles_thread(dsp_core_t *core, int cycles);

void dsp_core_set_external_interrupt(dsp_core_t *core, bool val);
void dsp_core_check_external_interrupt(dsp_core_t *core);
bool dsp_core_check_exceptions(dsp_core_t *core);

/* The mailboxes: the CPU's, or the DSP's */
u32 dsp_core_peek_mailbox(const dsp_core_t *core, bool cpu_mailbox);
u16 dsp_core_read_mailbox_high(dsp_core_t *core, bool cpu_mailbox);
u16 dsp_core_read_mailbox_low(dsp_core_t *core, bool cpu_mailbox);
void dsp_core_write_mailbox_high(dsp_core_t *core, bool cpu_mailbox, u16 value);
void dsp_core_write_mailbox_low(dsp_core_t *core, bool cpu_mailbox, u16 value);

/* The control register, as the CPU sees it */
u16 dsp_core_read_control_register(dsp_core_t *core);
void dsp_core_write_control_register(dsp_core_t *core, u16 value);

/* ---- The state, for the interpreter, the recompiler and the accelerator ---- */

/* Raises an exception, a DSP_EXCEPTION_* */
static INLINE void sdsp_set_exception(sdsp_t *dsp, int exception)
{
   dsp->exceptions |= 1 << exception;
}

/* Takes a pending exception, the highest first, if one can be; false when none was */
bool sdsp_take_exception(sdsp_t *dsp);
static INLINE bool sdsp_check_exceptions(sdsp_t *dsp)
{
   return dsp->exceptions != 0 && sdsp_take_exception(dsp);
}

/* Raises the CPU's interrupt if it is waiting and not masked */
void sdsp_check_external_interrupt(sdsp_t *dsp);

/* The hardware registers (DSPHWInterface.c) */
void sdsp_init_ifx(sdsp_t *dsp);
void sdsp_write_ifx(sdsp_t *dsp, u16 address, u16 value);
u16 sdsp_read_ifx(sdsp_t *dsp, u16 address);

u32 sdsp_peek_mailbox(const sdsp_t *dsp, int mailbox);
u16 sdsp_read_mailbox_low(sdsp_t *dsp, int mailbox);
u16 sdsp_read_mailbox_high(sdsp_t *dsp, int mailbox);
void sdsp_write_mailbox_low(sdsp_t *dsp, int mailbox, u16 value);
void sdsp_write_mailbox_high(sdsp_t *dsp, int mailbox, u16 value);

/* What is not in RAM: the ROM, the hardware registers, and what is mapped to nothing */
u16 sdsp_read_imem_other(const sdsp_t *dsp, u16 address);
u16 sdsp_read_dmem_other(sdsp_t *dsp, u16 address);
void sdsp_write_dmem_other(sdsp_t *dsp, u16 address, u16 value);

static INLINE u16 sdsp_read_imem(const sdsp_t *dsp, u16 address)
{
   if (address < DSP_IRAM_SIZE)
      return dsp->iram[address];
   return sdsp_read_imem_other(dsp, address);
}

static INLINE u16 sdsp_read_dmem(sdsp_t *dsp, u16 address)
{
   if (address < DSP_DRAM_SIZE)
      return dsp->dram[address];
   return sdsp_read_dmem_other(dsp, address);
}

static INLINE void sdsp_write_dmem(sdsp_t *dsp, u16 address, u16 value)
{
   if (address < DSP_DRAM_SIZE)
      dsp->dram[address] = value;
   else
      sdsp_write_dmem_other(dsp, address, value);
}

/* The word at the PC, which moves past it */
static INLINE u16 sdsp_fetch(sdsp_t *dsp)
{
   return sdsp_read_imem(dsp, dsp->pc++);
}

/* The PC moves past the instruction it is at */
void sdsp_skip(sdsp_t *dsp);

/* The stacks, DSP_STACK_*, are outside the DSP RAM, in dedicated hardware. */
static INLINE void sdsp_push_stack(sdsp_t *dsp, int stack, u16 val)
{
   const unsigned top = (dsp->reg_stack_ptrs[stack] + 1u) & DSP_STACK_MASK;
   dsp->reg_stack_ptrs[stack] = (u8)top;
   dsp->reg_stacks[stack][top] = dsp->r.st[stack];
   dsp->r.st[stack] = val;
}

static INLINE u16 sdsp_pop_stack(sdsp_t *dsp, int stack)
{
   const unsigned top = dsp->reg_stack_ptrs[stack] & DSP_STACK_MASK;
   const u16 val = dsp->r.st[stack];
   dsp->r.st[stack] = dsp->reg_stacks[stack][top];
   dsp->reg_stack_ptrs[stack] = (u8)((top - 1u) & DSP_STACK_MASK);
   return val;
}

RETRO_END_DECLS

#endif
