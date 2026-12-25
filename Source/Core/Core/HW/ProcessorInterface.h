/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_PROCESSOR_INTERFACE_H
#define CORE_HW_PROCESSOR_INTERFACE_H

/* The processor interface: the interrupts of the other parts as the CPU sees them, and where
 * the CPU's gather pipe writes into the FIFO. A plain struct and functions on it, as everything
 * here is to be. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct ct_event_type;
struct mmio_mapping;
struct pointer_wrap;

/* Interrupt causes */
#define PI_INT_CAUSE_PI 0x1          /* YAGCD says: GP runtime error */
#define PI_INT_CAUSE_RSW 0x2         /* reset switch */
#define PI_INT_CAUSE_DI 0x4          /* DVD */
#define PI_INT_CAUSE_SI 0x8          /* serial interface */
#define PI_INT_CAUSE_EXI 0x10        /* expansion interface */
#define PI_INT_CAUSE_AI 0x20         /* audio interface streaming */
#define PI_INT_CAUSE_DSP 0x40        /* DSP interface */
#define PI_INT_CAUSE_MEMORY 0x80     /* memory interface */
#define PI_INT_CAUSE_VI 0x100        /* video interface */
#define PI_INT_CAUSE_PE_TOKEN 0x200  /* GP token */
#define PI_INT_CAUSE_PE_FINISH 0x400 /* GP finished */
#define PI_INT_CAUSE_CP 0x800        /* command FIFO */
#define PI_INT_CAUSE_DEBUG 0x1000    /* debugger (devkit) */
#define PI_INT_CAUSE_HSP 0x2000      /* high speed port (SDRAM controller) */
#define PI_INT_CAUSE_WII_IPC 0x4000  /* Wii IPC */
/* the reset button's state, 1 unpressed and 0 pressed: a state, not maskable */
#define PI_INT_CAUSE_RST_BUTTON 0x10000

/* Register addresses */
enum
{
  PI_INTERRUPT_CAUSE = 0x00,
  PI_INTERRUPT_MASK = 0x04,
  PI_FIFO_BASE = 0x0C,
  PI_FIFO_END = 0x10,
  PI_FIFO_WPTR = 0x14,
  PI_FIFO_RESET = 0x18, /* used by GXAbortFrame */
  PI_ERROR_CAUSE = 0x1C,
  PI_ERROR_ADDRESS = 0x20,
  PI_RESET_CODE = 0x24,
  PI_UNKNOWN = 0x28,
  PI_FLIPPER_REV = 0x2C,
  /* BS1 writes 0x0245248A to it: the strength of the signal on the bus. 0 kills the bus and
   * Flipper stops responding; more than the default can reduce the noise in the Game Boy
   * Player. */
  PI_FLIPPER_BUS_STRENGTH = 0x30
};

typedef struct processor_interface
{
  core_system_t* system;
  u32* exceptions; /* the CPU's, EXCEPTION_* */

  u32 interrupt_cause;
  u32 interrupt_mask;

  /* where the CPU's FIFO accesses go */
  u32 fifo_cpu_base;
  u32 fifo_cpu_end;
  u32 fifo_cpu_write_pointer;

  u32 error_cause;
  u32 error_address;
  u32 unknown;
  u32 flipper_bus_strength;
  u32 reset_code;

  /* reset button presses and releases, and telling IOS of them */
  struct ct_event_type* event_type_toggle_reset_button;
  struct ct_event_type* event_type_ios_notify_reset_button;
  struct ct_event_type* event_type_ios_notify_power_button;
} processor_interface_t;

/* Made with the system, before Init */
void pi_construct(processor_interface_t* pi, core_system_t* system, u32* exceptions);

void pi_init(processor_interface_t* pi);
void pi_do_state(processor_interface_t* pi, struct pointer_wrap* p);

void pi_register_mmio(processor_interface_t* pi, struct mmio_mapping* mmio, u32 base);

/* The CPU thread */
void pi_set_interrupt(processor_interface_t* pi, u32 cause_mask, bool set);

/* Any thread: the reset button pressed and released, the power button pressed */
void pi_reset_button_tap(processor_interface_t* pi);
void pi_power_button_tap(processor_interface_t* pi);

RETRO_END_DECLS

#endif
