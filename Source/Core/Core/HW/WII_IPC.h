/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WII_IPC_H
#define CORE_HW_WII_IPC_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct ct_event_type;
typedef struct mmio_mapping mmio_mapping_t;

/* What interrupts Starlet and, by it, the PPC */
#define WII_INT_CAUSE_TIMER 0x1u
#define WII_INT_CAUSE_NAND 0x2u
#define WII_INT_CAUSE_AES 0x4u
#define WII_INT_CAUSE_SHA1 0x8u
#define WII_INT_CAUSE_EHCI 0x10u
#define WII_INT_CAUSE_OHCI0 0x20u
#define WII_INT_CAUSE_OHCI1 0x40u
#define WII_INT_CAUSE_SD 0x80u
#define WII_INT_CAUSE_WIFI 0x100u
#define WII_INT_CAUSE_GPIO_BROADWAY 0x400u
#define WII_INT_CAUSE_GPIO_STARLET 0x800u
#define WII_INT_CAUSE_RST_BUTTON 0x40000u
#define WII_INT_CAUSE_IPC_BROADWAY 0x40000000u
#define WII_INT_CAUSE_IPC_STARLET 0x80000000u

/* The GPIOs */
#define WII_GPIO_POWER 0x1u
#define WII_GPIO_SHUTDOWN 0x2u
#define WII_GPIO_FAN 0x4u
#define WII_GPIO_DC_DC 0x8u
#define WII_GPIO_DI_SPIN 0x10u
#define WII_GPIO_SLOT_LED 0x20u
#define WII_GPIO_EJECT_BTN 0x40u
#define WII_GPIO_SLOT_IN 0x80u
#define WII_GPIO_SENSOR_BAR 0x100u
#define WII_GPIO_DO_EJECT 0x200u
#define WII_GPIO_EEP_CS 0x400u
#define WII_GPIO_EEP_CLK 0x800u
#define WII_GPIO_EEP_MOSI 0x1000u
#define WII_GPIO_EEP_MISO 0x2000u
#define WII_GPIO_AVE_SCL 0x4000u
#define WII_GPIO_AVE_SDA 0x8000u
#define WII_GPIO_DEBUG0 0x10000u
#define WII_GPIO_DEBUG1 0x20000u
#define WII_GPIO_DEBUG2 0x40000u
#define WII_GPIO_DEBUG3 0x80000u
#define WII_GPIO_DEBUG4 0x100000u
#define WII_GPIO_DEBUG5 0x200000u
#define WII_GPIO_DEBUG6 0x400000u
#define WII_GPIO_DEBUG7 0x800000u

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
  core_system_t* system;

  u32 ppc_msg;
  u32 arm_msg;
  u8 ctrl; /* WII_IPC_CTRL_* */

  u32 ppc_irq_flags;
  u32 ppc_irq_masks;
  u32 arm_irq_flags;
  u32 arm_irq_masks;

  u32 gpio_dir; /* WII_GPIO_* */
  u32 gpio_out; /* WII_GPIO_* */

  u32 resets;

  struct ct_event_type* event_type_update_interrupts;
} wii_ipc_t;

/* Made with the system */
void wii_ipc_construct(wii_ipc_t* ipc, core_system_t* system);

void wii_ipc_init(wii_ipc_t* ipc);
void wii_ipc_do_state(wii_ipc_t* ipc, struct pointer_wrap* p);
void wii_ipc_register_mmio(wii_ipc_t* ipc, mmio_mapping_t* mmio, u32 base);

/* IOS: a request taken, acked, and replied to */
void wii_ipc_clear_x1(wii_ipc_t* ipc);
void wii_ipc_generate_ack(wii_ipc_t* ipc, u32 address);
void wii_ipc_generate_reply(wii_ipc_t* ipc, u32 address);

/* Nothing acked or replied that the PPC has yet to take */
static INLINE bool wii_ipc_is_ready(const wii_ipc_t* ipc)
{
  return !(ipc->ctrl & (WII_IPC_CTRL_Y1 | WII_IPC_CTRL_Y2)) &&
         !(ipc->ppc_irq_flags & WII_INT_CAUSE_IPC_BROADWAY);
}

RETRO_END_DECLS

#endif
