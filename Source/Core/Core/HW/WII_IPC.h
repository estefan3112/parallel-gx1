// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"

struct pointer_wrap;
namespace Core
{
class System;
}
typedef struct ct_event_type ct_event_type_t;
typedef struct mmio_mapping mmio_mapping_t;

namespace IOS
{
enum StarletInterruptCause
{
  INT_CAUSE_TIMER = 0x1,
  INT_CAUSE_NAND = 0x2,
  INT_CAUSE_AES = 0x4,
  INT_CAUSE_SHA1 = 0x8,
  INT_CAUSE_EHCI = 0x10,
  INT_CAUSE_OHCI0 = 0x20,
  INT_CAUSE_OHCI1 = 0x40,
  INT_CAUSE_SD = 0x80,
  INT_CAUSE_WIFI = 0x100,

  INT_CAUSE_GPIO_BROADWAY = 0x400,
  INT_CAUSE_GPIO_STARLET = 0x800,

  INT_CAUSE_RST_BUTTON = 0x40000,

  INT_CAUSE_IPC_BROADWAY = 0x40000000,
  INT_CAUSE_IPC_STARLET = 0x80000000
};

enum class GPIO : u32
{
  POWER = 0x1,
  SHUTDOWN = 0x2,
  FAN = 0x4,
  DC_DC = 0x8,
  DI_SPIN = 0x10,
  SLOT_LED = 0x20,
  EJECT_BTN = 0x40,
  SLOT_IN = 0x80,
  SENSOR_BAR = 0x100,
  DO_EJECT = 0x200,
  EEP_CS = 0x400,
  EEP_CLK = 0x800,
  EEP_MOSI = 0x1000,
  EEP_MISO = 0x2000,
  AVE_SCL = 0x4000,
  AVE_SDA = 0x8000,
  DEBUG0 = 0x10000,
  DEBUG1 = 0x20000,
  DEBUG2 = 0x40000,
  DEBUG3 = 0x80000,
  DEBUG4 = 0x100000,
  DEBUG5 = 0x200000,
  DEBUG6 = 0x400000,
  DEBUG7 = 0x800000,
};

}  // namespace IOS

/* The PPC's side of the IPC with Starlet: the mailboxes and their control, the interrupts and
 * the GPIOs. A plain struct and functions on it, as everything here is to be. */

/* The control register as kept and saved: a bit each */
#define WII_IPC_CTRL_X1 0x01u
#define WII_IPC_CTRL_X2 0x02u
#define WII_IPC_CTRL_Y1 0x04u
#define WII_IPC_CTRL_Y2 0x08u
#define WII_IPC_CTRL_IX1 0x10u
#define WII_IPC_CTRL_IX2 0x20u
#define WII_IPC_CTRL_IY1 0x40u
#define WII_IPC_CTRL_IY2 0x80u

typedef struct wii_ipc
{
  Core::System* system;

  u32 ppc_msg;
  u32 arm_msg;
  u8 ctrl; /* WII_IPC_CTRL_* */

  u32 ppc_irq_flags;
  u32 ppc_irq_masks;
  u32 arm_irq_flags;
  u32 arm_irq_masks;

  u32 gpio_dir; /* IOS::GPIO */
  u32 gpio_out; /* IOS::GPIO */

  u32 resets;

  ct_event_type_t* event_type_update_interrupts;
} wii_ipc_t;

/* Made with the system */
void wii_ipc_construct(wii_ipc_t* ipc, Core::System* system);

void wii_ipc_init(wii_ipc_t* ipc);
void wii_ipc_do_state(wii_ipc_t* ipc, struct pointer_wrap* p);
void wii_ipc_register_mmio(wii_ipc_t* ipc, mmio_mapping_t* mmio, u32 base);

/* IOS: a request taken, acked, and replied to */
void wii_ipc_clear_x1(wii_ipc_t* ipc);
void wii_ipc_generate_ack(wii_ipc_t* ipc, u32 address);
void wii_ipc_generate_reply(wii_ipc_t* ipc, u32 address);

/* Nothing acked or replied that the PPC has yet to take */
static inline bool wii_ipc_is_ready(const wii_ipc_t* ipc)
{
  return !(ipc->ctrl & (WII_IPC_CTRL_Y1 | WII_IPC_CTRL_Y2)) &&
         !(ipc->ppc_irq_flags & IOS::INT_CAUSE_IPC_BROADWAY);
}
