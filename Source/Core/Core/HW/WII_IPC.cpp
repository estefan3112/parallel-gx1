// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WII_IPC.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/IOS/IOS.h"
#include "Core/System.h"

// This is the intercommunication between ARM and PPC. Currently only PPC actually uses it, because
// of the IOS HLE
// How IOS uses IPC:
// X1 Execute command: a new pointer is available in HW_IPC_PPCCTRL
// X2 Reload (a new IOS is being loaded, old one doesn't need to reply anymore)
// Y1 Command executed and reply available in HW_IPC_ARMMSG
// Y2 Command acknowledge
// m_ppc_msg is a pointer to 0x40byte command structure
// m_arm_msg is, similarly, starlet's response buffer*

using IOS::GPIO;
using IOS::INT_CAUSE_IPC_BROADWAY;
using IOS::INT_CAUSE_IPC_STARLET;

/* the registers, from the IPC's base */
enum
{
  IPC_PPCMSG = 0x00,
  IPC_PPCCTRL = 0x04,
  IPC_ARMMSG = 0x08,
  IPC_ARMCTRL = 0x0c,

  PPCSPEED = 0x18,
  VISOLID = 0x24,

  PPC_IRQFLAG = 0x30,
  PPC_IRQMASK = 0x34,
  ARM_IRQFLAG = 0x38,
  ARM_IRQMASK = 0x3c,

  AHBPROT = 0x64,

  GPIOB_OUT = 0xc0,
  GPIOB_DIR = 0xc4,
  GPIOB_IN = 0xc8,

  GPIO_OUT = 0xe0,
  GPIO_DIR = 0xe4,
  GPIO_IN = 0xe8,

  HW_RESETS = 0x194,

  UNK_180 = 0x180,
  UNK_1CC = 0x1cc,
  UNK_1D0 = 0x1d0,
};

// Indicates which pins are accessible by broadway.  Writable by starlet only.
/* the GPIOs Broadway owns */
#define WII_IPC_GPIO_OWNER                                                                         \
  ((u32)GPIO::SLOT_LED | (u32)GPIO::SLOT_IN | (u32)GPIO::SENSOR_BAR | (u32)GPIO::DO_EJECT |      \
   (u32)GPIO::AVE_SCL | (u32)GPIO::AVE_SDA)

/* The control register as the PPC reads it */
static u32 wii_ipc_ctrl_ppc(const wii_ipc_t* ipc)
{
  const u32 c = ipc->ctrl;
  return ((c & WII_IPC_CTRL_IY2) ? 1u << 5 : 0) | ((c & WII_IPC_CTRL_IY1) ? 1u << 4 : 0) |
         ((c & WII_IPC_CTRL_X2) ? 1u << 3 : 0) | ((c & WII_IPC_CTRL_Y1) ? 1u << 2 : 0) |
         ((c & WII_IPC_CTRL_Y2) ? 1u << 1 : 0) | ((c & WII_IPC_CTRL_X1) ? 1u : 0);
}

/* @bit of @ctrl set to @on */
static u8 wii_ipc_ctrl_bit(u8 ctrl, u32 bit, bool on)
{
  return (u8)(on ? (ctrl | bit) : (ctrl & ~bit));
}

/* The PPC writes it: X1 and X2 set, Y1 and Y2 written 1 cleared, IY1 and IY2 set */
static void wii_ipc_ctrl_ppc_write(wii_ipc_t* ipc, u32 v)
{
  u8 c = ipc->ctrl;
  c = wii_ipc_ctrl_bit(c, WII_IPC_CTRL_X1, (v & 1) != 0);
  c = wii_ipc_ctrl_bit(c, WII_IPC_CTRL_X2, ((v >> 3) & 1) != 0);
  if ((v >> 2) & 1)
    c &= (u8)~WII_IPC_CTRL_Y1;
  if ((v >> 1) & 1)
    c &= (u8)~WII_IPC_CTRL_Y2;
  c = wii_ipc_ctrl_bit(c, WII_IPC_CTRL_IY1, ((v >> 4) & 1) != 0);
  c = wii_ipc_ctrl_bit(c, WII_IPC_CTRL_IY2, ((v >> 5) & 1) != 0);
  ipc->ctrl = c;
}

void wii_ipc_construct(wii_ipc_t* ipc, Core::System* system)
{
  ipc->system = system;
  ipc->ppc_msg = 0;
  ipc->arm_msg = 0;
  ipc->ctrl = 0;
  ipc->ppc_irq_flags = 0;
  ipc->ppc_irq_masks = 0;
  ipc->arm_irq_flags = 0;
  ipc->arm_irq_masks = 0;
  ipc->gpio_dir = 0;
  ipc->gpio_out = 0;
  ipc->resets = 0;
  ipc->event_type_update_interrupts = NULL;
}

void wii_ipc_do_state(wii_ipc_t* ipc, pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, ipc->ppc_msg);
  POINTER_WRAP_DO(p, ipc->arm_msg);
  POINTER_WRAP_DO(p, ipc->ctrl);
  POINTER_WRAP_DO(p, ipc->ppc_irq_flags);
  POINTER_WRAP_DO(p, ipc->ppc_irq_masks);
  POINTER_WRAP_DO(p, ipc->arm_irq_flags);
  POINTER_WRAP_DO(p, ipc->arm_irq_masks);
  POINTER_WRAP_DO(p, ipc->gpio_dir);
  POINTER_WRAP_DO(p, ipc->gpio_out);
  POINTER_WRAP_DO(p, ipc->resets);
}

static void wii_ipc_init_state(wii_ipc_t* ipc)
{
  ipc->ctrl = 0;
  ipc->ppc_msg = 0;
  ipc->arm_msg = 0;

  ipc->ppc_irq_flags = 0;
  ipc->ppc_irq_masks = 0;
  ipc->arm_irq_flags = 0;
  ipc->arm_irq_masks = 0;

  // The only inputs are POWER, EJECT_BTN, SLOT_IN, and EEP_MISO; Broadway only has access to
  // SLOT_IN
  ipc->gpio_dir = (u32)GPIO::POWER | (u32)GPIO::SHUTDOWN | (u32)GPIO::FAN | (u32)GPIO::DC_DC |
                  (u32)GPIO::DI_SPIN | (u32)GPIO::SLOT_LED | (u32)GPIO::SENSOR_BAR |
                  (u32)GPIO::DO_EJECT | (u32)GPIO::EEP_CS | (u32)GPIO::EEP_CLK |
                  (u32)GPIO::EEP_MOSI | (u32)GPIO::AVE_SCL | (u32)GPIO::AVE_SDA |
                  (u32)GPIO::DEBUG0 | (u32)GPIO::DEBUG1 | (u32)GPIO::DEBUG2 | (u32)GPIO::DEBUG3 |
                  (u32)GPIO::DEBUG4 | (u32)GPIO::DEBUG5 | (u32)GPIO::DEBUG6 | (u32)GPIO::DEBUG7;
  ipc->gpio_out = 0;

  // A cleared bit indicates the device is reset/off, so set everything to 1 (this may not exactly
  // match hardware)
  ipc->resets = 0xffffffff;

  ipc->ppc_irq_masks |= INT_CAUSE_IPC_BROADWAY;
}

static void wii_ipc_update_interrupts(wii_ipc_t* ipc)
{
  const u32 c = ipc->ctrl;
  if (((c & WII_IPC_CTRL_Y1) && (c & WII_IPC_CTRL_IY1)) ||
      ((c & WII_IPC_CTRL_Y2) && (c & WII_IPC_CTRL_IY2)))
  {
    ipc->ppc_irq_flags |= INT_CAUSE_IPC_BROADWAY;
  }

  if (((c & WII_IPC_CTRL_X1) && (c & WII_IPC_CTRL_IX1)) ||
      ((c & WII_IPC_CTRL_X2) && (c & WII_IPC_CTRL_IX2)))
  {
    ipc->ppc_irq_flags |= INT_CAUSE_IPC_STARLET;
  }

  // Generate interrupt on PI if any of the devices behind starlet have an interrupt and mask is set
  pi_set_interrupt(&ipc->system->GetProcessorInterface(), PI_INT_CAUSE_WII_IPC,
                   (ipc->ppc_irq_flags & ipc->ppc_irq_masks) != 0);
}

static void wii_ipc_update_interrupts_callback(Core::System& system, u64 userdata,
                                               s64 cycles_late)
{
  wii_ipc_update_interrupts(&system.GetWiiIPC());
}

void wii_ipc_init(wii_ipc_t* ipc)
{
  wii_ipc_init_state(ipc);
  ipc->event_type_update_interrupts = ct_register_event(
      &ipc->system->GetCoreTiming(), "IPCInterrupt", wii_ipc_update_interrupts_callback);
}

/* IOS's state changed: it looks at the queues, and the interrupts are looked at next */
static void wii_ipc_updated(Core::System& system, wii_ipc_t* ipc)
{
  system.GetIOS()->UpdateIPC();
  ct_schedule_event(&system.GetCoreTiming(), 0, ipc->event_type_update_interrupts, 0, CT_FROM_CPU);
}

static u32 wii_ipc_ppc_ctrl_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return wii_ipc_ctrl_ppc(&system->GetWiiIPC());
}

static void wii_ipc_ppc_ctrl_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  wii_ipc_ctrl_ppc_write(ipc, val);
  // The IPC interrupt is triggered when IY1/IY2 is set and
  // Y1/Y2 is written to -- even when this results in clearing the bit.
  if (((val >> 2 & 1) && (ipc->ctrl & WII_IPC_CTRL_IY1)) ||
      ((val >> 1 & 1) && (ipc->ctrl & WII_IPC_CTRL_IY2)))
    ipc->ppc_irq_flags |= INT_CAUSE_IPC_BROADWAY;
  if (ipc->ctrl & WII_IPC_CTRL_X1)
    system->GetIOS()->EnqueueIPCRequest(ipc->ppc_msg);
  wii_ipc_updated(*system, ipc);
}

static void wii_ipc_ppc_irq_flag_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->ppc_irq_flags &= ~val;
  wii_ipc_updated(*system, ipc);
}

static void wii_ipc_ppc_irq_mask_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->ppc_irq_masks = val;
  if (ipc->ppc_irq_masks & INT_CAUSE_IPC_BROADWAY)  // wtf?
  {
    INFO_LOG(WII_IPC, "Resetting ...");
    wii_ipc_init_state(ipc);
  }
  wii_ipc_updated(*system, ipc);
}

/* @gpio_out written: an eject asked for is done */
static void wii_ipc_gpio_out_written(Core::System& system, const wii_ipc_t* ipc)
{
  if (ipc->gpio_out & (u32)GPIO::DO_EJECT)
  {
    INFO_LOG(WII_IPC, "Ejecting disc due to GPIO write");
    dvdi_eject_disc(&system.GetDVDInterface(), DVD::EjectCause::Software);
  }
  // SENSOR_BAR is checked by WiimoteEmu::CameraLogic
  // TODO: AVE, SLOT_LED
}

static void wii_ipc_gpiob_out_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->gpio_out = (val & WII_IPC_GPIO_OWNER) | (ipc->gpio_out & ~WII_IPC_GPIO_OWNER);
  wii_ipc_gpio_out_written(*system, ipc);
}

static void wii_ipc_gpiob_dir_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->gpio_dir = (val & WII_IPC_GPIO_OWNER) | (ipc->gpio_dir & ~WII_IPC_GPIO_OWNER);
}

static u32 wii_ipc_gpio_in_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return dvdi_is_disc_inside(&system->GetDVDInterface()) ? (u32)GPIO::SLOT_IN : 0;
}

static void wii_ipc_gpio_out_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->gpio_out = (ipc->gpio_out & WII_IPC_GPIO_OWNER) | (val & ~WII_IPC_GPIO_OWNER);
  wii_ipc_gpio_out_written(*system, ipc);
}

static void wii_ipc_gpio_dir_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  ipc->gpio_dir = (ipc->gpio_dir & WII_IPC_GPIO_OWNER) | (val & ~WII_IPC_GPIO_OWNER);
}

static void wii_ipc_resets_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  // A reset occurs when the corresponding bit is cleared
  wii_ipc_t* const ipc = &system->GetWiiIPC();
  const bool di_reset_triggered = (ipc->resets & 0x400) && !(val & 0x400);
  ipc->resets = val;
  if (di_reset_triggered)
  {
    // The GPIO *disables* spinning up the drive
    const bool spinup = !(ipc->gpio_out & (u32)GPIO::DI_SPIN);
    INFO_LOG(WII_IPC, "Resetting DI %s spinup", spinup ? "with" : "without");
    dvdi_reset_drive(&system->GetDVDInterface(), spinup);
  }
}

void wii_ipc_register_mmio(wii_ipc_t* ipc, mmio_mapping_t* mmio, u32 base)
{
  mmio_register32(mmio, base | IPC_PPCMSG, mmio_invalid_read32(),
                  mmio_direct_write32(&ipc->ppc_msg, 0xFFFFFFFF));

  mmio_register32(mmio, base | IPC_PPCCTRL, mmio_complex_read32(wii_ipc_ppc_ctrl_read, 0),
                  mmio_complex_write32(wii_ipc_ppc_ctrl_write, 0));

  mmio_register32(mmio, base | IPC_ARMMSG, mmio_direct_read32(&ipc->arm_msg, 0xFFFFFFFF),
                  mmio_invalid_write32());

  mmio_register32(mmio, base | PPC_IRQFLAG, mmio_invalid_read32(),
                  mmio_complex_write32(wii_ipc_ppc_irq_flag_write, 0));

  mmio_register32(mmio, base | PPC_IRQMASK, mmio_invalid_read32(),
                  mmio_complex_write32(wii_ipc_ppc_irq_mask_write, 0));

  // Dolphin currently does not emulate any hardware access restrictions.
  mmio_register32(mmio, base | AHBPROT, mmio_constant32(0xFFFFFFFF), mmio_invalid_write32());

  mmio_register32(mmio, base | GPIOB_OUT, mmio_direct_read32(&ipc->gpio_out, 0xFFFFFFFF),
                  mmio_complex_write32(wii_ipc_gpiob_out_write, 0));
  mmio_register32(mmio, base | GPIOB_DIR, mmio_direct_read32(&ipc->gpio_dir, 0xFFFFFFFF),
                  mmio_complex_write32(wii_ipc_gpiob_dir_write, 0));
  mmio_register32(mmio, base | GPIOB_IN, mmio_complex_read32(wii_ipc_gpio_in_read, 0),
                  mmio_nop32());
  // Starlet GPIO registers, not normally accessible by PPC (but they can be depending on how
  // AHBPROT is set up).  We just always allow access, since some homebrew uses them.

  // Note from WiiBrew: When switching owners, copying of the data is not necessary. For example, if
  // pin 0 has certain configuration in the HW_GPIO registers, and that bit is then set in the
  // HW_GPIO_OWNER register, those settings will immediately be visible in the HW_GPIOB registers.
  // There is only one set of data registers, and the HW_GPIO_OWNER register just controls the
  // access that the HW_GPIOB registers have to that data.
  // Also: The HW_GPIO registers always have read access to all pins, but any writes (changes) must
  // go through the HW_GPIOB registers if the corresponding bit is set in the HW_GPIO_OWNER
  // register.
  mmio_register32(mmio, base | GPIO_OUT, mmio_direct_read32(&ipc->gpio_out, 0xFFFFFFFF),
                  mmio_complex_write32(wii_ipc_gpio_out_write, 0));
  mmio_register32(mmio, base | GPIO_DIR, mmio_direct_read32(&ipc->gpio_dir, 0xFFFFFFFF),
                  mmio_complex_write32(wii_ipc_gpio_dir_write, 0));
  mmio_register32(mmio, base | GPIO_IN, mmio_complex_read32(wii_ipc_gpio_in_read, 0), mmio_nop32());

  mmio_register32(mmio, base | HW_RESETS, mmio_direct_read32(&ipc->resets, 0xFFFFFFFF),
                  mmio_complex_write32(wii_ipc_resets_write, 0));

  // Register some stubbed/unknown MMIOs required to make Wii games work.
  mmio_register32(mmio, base | PPCSPEED, mmio_invalid_read32(), mmio_nop32());
  mmio_register32(mmio, base | VISOLID, mmio_invalid_read32(), mmio_nop32());
  mmio_register32(mmio, base | UNK_180, mmio_constant32(0), mmio_nop32());
  mmio_register32(mmio, base | UNK_1CC, mmio_constant32(0), mmio_nop32());
  mmio_register32(mmio, base | UNK_1D0, mmio_constant32(0), mmio_nop32());
}

void wii_ipc_clear_x1(wii_ipc_t* ipc)
{
  ipc->ctrl &= (u8)~WII_IPC_CTRL_X1;
}

void wii_ipc_generate_ack(wii_ipc_t* ipc, u32 address)
{
  ipc->ctrl |= WII_IPC_CTRL_Y2;
  DEBUG_LOG(WII_IPC, "GenerateAck: %08x | %08x [R:%u A:%u E:%u]", ipc->ppc_msg, address,
            (ipc->ctrl & WII_IPC_CTRL_Y1) ? 1u : 0u, (ipc->ctrl & WII_IPC_CTRL_Y2) ? 1u : 0u,
            (ipc->ctrl & WII_IPC_CTRL_X1) ? 1u : 0u);
  // Based on a hardware test, the IPC interrupt takes approximately 100 TB ticks to fire
  // after Y2 is seen in the control register.
  ct_schedule_event(&ipc->system->GetCoreTiming(), ST_TB_TICKS(100),
                    ipc->event_type_update_interrupts, 0, CT_FROM_CPU);
}

void wii_ipc_generate_reply(wii_ipc_t* ipc, u32 address)
{
  ipc->arm_msg = address;
  ipc->ctrl |= WII_IPC_CTRL_Y1;
  DEBUG_LOG(WII_IPC, "GenerateReply: %08x | %08x [R:%u A:%u E:%u]", ipc->ppc_msg, address,
            (ipc->ctrl & WII_IPC_CTRL_Y1) ? 1u : 0u, (ipc->ctrl & WII_IPC_CTRL_Y2) ? 1u : 0u,
            (ipc->ctrl & WII_IPC_CTRL_X1) ? 1u : 0u);
  // Based on a hardware test, the IPC interrupt takes approximately 100 TB ticks to fire
  // after Y1 is seen in the control register.
  ct_schedule_event(&ipc->system->GetCoreTiming(), ST_TB_TICKS(100),
                    ipc->event_type_update_interrupts, 0, CT_FROM_CPU);
}
