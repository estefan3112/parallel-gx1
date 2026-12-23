// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

/* The serial interface: the four controller ports, their polling and the communication buffer.
 * The devices on the ports stay C++ (SI_Device.h); the interface is a plain struct and
 * functions on it, as everything here is to be. */

#include "Common/CommonTypes.h"
#include "Core/HW/SI/SI_Types.h"

struct pointer_wrap;

namespace Core
{
class System;
}
typedef struct ct_event_type ct_event_type_t;
typedef struct mmio_mapping mmio_mapping_t;

#define SI_MAX_CHANNELS 4
#define SI_BUFFER_SIZE 128

namespace SerialInterface
{
class ISIDevice;

enum
{
  MAX_SI_CHANNELS = SI_MAX_CHANNELS
};
}  // namespace SerialInterface

/* A channel's input register, high word */
#define SI_IN_HI_ERRLATCH (1u << 30) /* 0: no error  1: error latched, check the status */
#define SI_IN_HI_ERRSTAT (1u << 31)  /* 0: no error  1: error on last transfer */

/* The poll register */
#define SI_POLL_EN(channel) (0x80u >> (channel)) /* polling of the channel enabled */
#define SI_POLL_X_SHIFT 16 /* polls every X lines from vsync: 10 bits, at least 7 */

/* The communication control status register */
#define SI_CSR_TSTART (1u << 0) /* write: start transfer  read: transfer status */
#define SI_CSR_CHANNEL_SHIFT 1  /* 2 bits: the channel the transfer uses */
#define SI_CSR_INLNGTH_SHIFT 8  /* 7 bits */
#define SI_CSR_OUTLNGTH_SHIFT 16 /* 7 bits: output length in bytes */
#define SI_CSR_RDSTINTMSK (1u << 27) /* read status interrupt mask */
#define SI_CSR_RDSTINT (1u << 28)    /* read status interrupt */
#define SI_CSR_COMERR (1u << 29)     /* communication error */
#define SI_CSR_TCINTMSK (1u << 30)   /* transfer complete interrupt mask */
#define SI_CSR_TCINT (1u << 31)      /* transfer complete interrupt */

/* The status register: a byte per channel, channel 0's highest. Write 1 to clear the errors. */
#define SI_SR_SHIFT(channel) ((3 - (channel)) * 8)
#define SI_SR_UNRUN 0x01u /* main processor underrun */
#define SI_SR_OVRUN 0x02u /* overrun */
#define SI_SR_COLL 0x04u  /* collision */
#define SI_SR_NOREP 0x08u /* no response */
#define SI_SR_WRST 0x10u  /* buffer not copied */
#define SI_SR_RDST 0x20u  /* new data available */
#define SI_SR_WR (1u << 31) /* write 1: start copy  read 0: copy done */

typedef struct si_channel
{
  u32 out;
  u32 in_hi; /* SI_IN_HI_* */
  u32 in_lo;
  SerialInterface::ISIDevice* device; /* owned */

  bool has_recent_device_unplug;
} si_channel_t;

typedef struct serial_interface
{
  Core::System* system;

  ct_event_type_t* event_type_change_device;
  ct_event_type_t* event_type_transfer_pending;
  ct_event_type_t* event_types_device[SI_MAX_CHANNELS];

  si_channel_t channel[SI_MAX_CHANNELS];
  u32 poll;            /* SI_POLL_* */
  u32 com_csr;         /* SI_CSR_* */
  u32 status_reg;      /* SI_SR_* */
  u32 exi_clock_count; /* bit 0: the CPU cannot set the EXI clock to 32MHz */
  u8 si_buffer[SI_BUFFER_SIZE];
} serial_interface_t;

/* Made with the system; gone with it, the devices too */
void si_construct(serial_interface_t* si, Core::System* system);
void si_destroy(serial_interface_t* si);

void si_init(serial_interface_t* si);
void si_shutdown(serial_interface_t* si);
void si_do_state(serial_interface_t* si, struct pointer_wrap* p);
void si_register_mmio(serial_interface_t* si, mmio_mapping_t* mmio, u32 base);

/* A device's own event */
void si_schedule_event(serial_interface_t* si, int device_number, s64 cycles_into_future,
                       u64 userdata);
void si_remove_event(serial_interface_t* si, int device_number);

/* VideoInterface's poll: the devices changed as configured, and their input taken */
void si_update_devices(serial_interface_t* si);

/* The lines between polls */
static inline u32 si_poll_x_lines(const serial_interface_t* si)
{
  return (si->poll >> SI_POLL_X_SHIFT) & 0x3FF;
}

si_device_kind_t si_device_type(const serial_interface_t* si, int channel);
