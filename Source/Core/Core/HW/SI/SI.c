/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI.h"

#include <stdio.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/SI/SI_DeviceGBA.h"
#include "Core/HW/SystemTimers.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

/* The registers, from the interface's base. Each channel has the first three. */
enum
{
   SI_CHANNEL_OUT     = 0x00,
   SI_CHANNEL_IN_HI   = 0x04,
   SI_CHANNEL_IN_LO   = 0x08,
   SI_CHANNEL_SIZE    = 0x0c,
   SI_POLL            = 0x30,
   SI_COM_CSR         = 0x34,
   SI_STATUS_REG      = 0x38,
   SI_EXI_CLOCK_COUNT = 0x3c,
   SI_IO_BUFFER       = 0x80
};

#define SI_XFER_LENGTH_MASK 0x7fu

/* A status bit of every channel */
#define SI_SR_ALL(bit) ((bit) * 0x01010101u)

/* A length in the control register: [0,1,2,...,126,127] to [128,1,2,...,126,127] */
static s32 si_length_field(const serial_interface_t *si, u32 shift)
{
   return (s32)((((si->com_csr >> shift) - 1) & SI_XFER_LENGTH_MASK) + 1);
}

static u32 si_csr_channel(const serial_interface_t *si)
{
   return (si->com_csr >> SI_CSR_CHANNEL_SHIFT) & 3;
}

void si_construct(serial_interface_t *si, core_system_t *system)
{
   memset(si, 0, sizeof(*si));
   si->system = system;
}

void si_destroy(serial_interface_t *si)
{
   int i;
   for (i = 0; i < SI_MAX_CHANNELS; i++)
      si_device_free(si->channel[i].device);
}

static void si_set_no_response(serial_interface_t *si, u32 channel)
{
   si->status_reg |= SI_SR_NOREP << SI_SR_SHIFT(channel);
}

static void si_change_device_callback(core_system_t *system, u64 user_data, s64 cycles_late)
{
   /* only lets the channel's device change again */
   (void)cycles_late;
   if (user_data < SI_MAX_CHANNELS)
      core_system_serial_interface(system)->channel[user_data].has_recent_device_unplug = false;
}

static void si_update_interrupts(serial_interface_t *si)
{
   bool generate_interrupt;

   if (si->status_reg & SI_SR_ALL(SI_SR_RDST))
      si->com_csr |= SI_CSR_RDSTINT;
   else
      si->com_csr &= ~SI_CSR_RDSTINT;

   generate_interrupt =
      ((si->com_csr & SI_CSR_RDSTINT) && (si->com_csr & SI_CSR_RDSTINTMSK))
      || ((si->com_csr & SI_CSR_TCINT) && (si->com_csr & SI_CSR_TCINTMSK));

   pi_set_interrupt(core_system_processor_interface(si->system), PI_INT_CAUSE_SI,
         generate_interrupt);
}

static void si_run_buffer(serial_interface_t *si, s64 cycles_late)
{
   const u32 channel         = si_csr_channel(si);
   si_device_t *const device = si->channel[channel].device;
   const s32 request_length  = si_length_field(si, SI_CSR_OUTLNGTH_SHIFT);
   const s32 expected_length = si_length_field(si, SI_CSR_INLNGTH_SHIFT);
   s32 length;

   if (!(si->com_csr & SI_CSR_TSTART))
      return;

#if COMMON_LOG_HAS_DEBUG
   {
      const common_log_text_t text = common_bytes_to_hex_string(si->si_buffer,
            (size_t)request_length);
      common_log(SI_LOG(COMMON_LOG_LDEBUG), "Channel %u: request %s", channel, text.str);
   }
#endif
   length = si_device_run_buffer(device, si->si_buffer, request_length);
   if (length > 0 && length != expected_length)
      common_log(SI_LOG(COMMON_LOG_LWARNING),
            "Channel %u: the response to %d bytes is of %d and not the expected %d", channel,
            request_length, length, expected_length);

   /* TODO:
    * 1) Wait a reasonable amount of time for the result to be available:
    *    request is N bytes, ends with a stop bit
    *    response in M bytes, ends with a stop bit
    *    processing controller-side takes K us (investigate?)
    *    each bit takes 4us ([3us low/1us high] for a 0, [1us low/3us high] for a 1)
    *    time until response is available is at least: K + ((N*8 + 1) + (M*8 + 1)) * 4 us
    * 2) Investigate the timeout period for NOREP0 */
   if (length == 0)
   {
      ct_schedule_event(core_system_timing(si->system),
            si_device_transfer_interval(device) - cycles_late, si->event_type_transfer_pending, 0,
            CT_FROM_CPU);
      return;
   }
   si->com_csr &= ~(SI_CSR_TSTART | SI_CSR_COMERR);
   if (length < 0)
   {
      si->com_csr |= SI_CSR_COMERR;
      si_set_no_response(si, channel);
   }
   si->com_csr |= SI_CSR_TCINT;
   si_update_interrupts(si);
}

static void si_transfer_pending_callback(core_system_t *system, u64 user_data, s64 cycles_late)
{
   (void)user_data;
   si_run_buffer(core_system_serial_interface(system), cycles_late);
}

/* The new device made, then the old one gone */
static void si_set_device(serial_interface_t *si, si_device_kind_t type, int channel)
{
   si_device_t *const device = si_device_new(si->system, type, channel);
   si_device_free(si->channel[channel].device);
   si->channel[channel].device = device;
}

void si_do_state(serial_interface_t *si, struct pointer_wrap *p)
{
   int i;
   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      si_channel_t *const channel = &si->channel[i];
      si_device_kind_t type       = channel->device->type;
      POINTER_WRAP_DO(p, channel->in_hi);
      POINTER_WRAP_DO(p, channel->in_lo);
      POINTER_WRAP_DO(p, channel->out);
      pointer_wrap_do_bool(p, &channel->has_recent_device_unplug);
      POINTER_WRAP_DO(p, type);
      if (type != channel->device->type)
         si_set_device(si, type, i);
      si_device_do_state(channel->device, p);
   }

   POINTER_WRAP_DO(p, si->poll);
   POINTER_WRAP_DO(p, si->com_csr);
   POINTER_WRAP_DO(p, si->status_reg);
   POINTER_WRAP_DO(p, si->exi_clock_count);
   POINTER_WRAP_DO(p, si->si_buffer);
}

/* Each channel's device's own event */
#define SI_CHANNEL_EVENT(n) \
   static void si_channel_event_##n(core_system_t *system, u64 user_data, s64 cycles_late) \
   { \
      (void)cycles_late; \
      si_device_on_event(core_system_serial_interface(system)->channel[n].device, user_data); \
   }
SI_CHANNEL_EVENT(0)
SI_CHANNEL_EVENT(1)
SI_CHANNEL_EVENT(2)
SI_CHANNEL_EVENT(3)

static void si_register_events(serial_interface_t *si)
{
   static const ct_callback_t channel_events[SI_MAX_CHANNELS] = {
      si_channel_event_0, si_channel_event_1, si_channel_event_2, si_channel_event_3
   };
   core_timing_t *const timing = core_system_timing(si->system);
   u32 i;

   si->event_type_change_device    = ct_register_event(timing, "ChangeSIDevice",
         si_change_device_callback);
   si->event_type_transfer_pending = ct_register_event(timing, "SITransferPending",
         si_transfer_pending_callback);
   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      char name[32];
      snprintf(name, sizeof(name), "SIEventChannel%u", i);
      si->event_types_device[i] = ct_register_event(timing, name, channel_events[i]);
   }
}

void si_schedule_event(serial_interface_t *si, int device_number, s64 cycles_into_future,
      u64 userdata)
{
   ct_schedule_event(core_system_timing(si->system), cycles_into_future,
         si->event_types_device[device_number], userdata, CT_FROM_CPU);
}

void si_remove_event(serial_interface_t *si, int device_number)
{
   ct_remove_event(core_system_timing(si->system), si->event_types_device[device_number]);
}

void si_init(serial_interface_t *si)
{
   int i;
   si_register_events(si);

   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      si_channel_t *const channel       = &si->channel[i];
      channel->out                      = 0;
      channel->in_hi                    = 0;
      channel->in_lo                    = 0;
      channel->has_recent_device_unplug = false;
      si_set_device(si, (si_device_kind_t)config_get_int(&MAIN_SI_DEVICE[i]), i);
   }

   si->poll            = 492u << SI_POLL_X_SHIFT;
   si->com_csr         = 0;
   si->status_reg      = 0;
   /* Supposedly the clock lock is set on reset, but logs from real Wii don't look like it is */
   si->exi_clock_count = 0;
   memset(si->si_buffer, 0, sizeof(si->si_buffer));
}

void si_shutdown(serial_interface_t *si)
{
   int i;
   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      si_device_free(si->channel[i].device);
      si->channel[i].device = NULL;
   }
   si_gba_shutdown_connections();
}

/* The registers. A handler's context is where in the buffer or which channel it is for. */

static u32 si_buffer_read32(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)addr;
   return common_read_be32(core_system_serial_interface(system)->si_buffer + ctx);
}

static void si_buffer_write32(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   (void)addr;
   val = common_swap32(val);
   memcpy(core_system_serial_interface(system)->si_buffer + ctx, &val, sizeof(val));
}

static u16 si_buffer_read16(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)addr;
   return common_read_be16(core_system_serial_interface(system)->si_buffer + ctx);
}

static void si_buffer_write16(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)addr;
   common_write_be16(core_system_serial_interface(system)->si_buffer + ctx, val);
}

/* A channel's input read: its new data taken */
static const si_channel_t *si_take_input(core_system_t *system, uintptr_t channel)
{
   serial_interface_t *const si = core_system_serial_interface(system);
   si->status_reg &= ~(SI_SR_RDST << SI_SR_SHIFT(channel));
   si_update_interrupts(si);
   return &si->channel[channel];
}

static u32 si_in_hi_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)addr;
   return si_take_input(system, ctx)->in_hi;
}

static u32 si_in_lo_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   (void)addr;
   return si_take_input(system, ctx)->in_lo;
}

static void si_com_csr_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   /* what a write sets: the channel, the lengths and the interrupt masks */
   const u32 written = 3u << SI_CSR_CHANNEL_SHIFT | SI_XFER_LENGTH_MASK << SI_CSR_INLNGTH_SHIFT
      | SI_XFER_LENGTH_MASK << SI_CSR_OUTLNGTH_SHIFT | SI_CSR_RDSTINTMSK | SI_CSR_TCINTMSK;
   serial_interface_t *const si = core_system_serial_interface(system);
   (void)ctx;
   (void)addr;

   si->com_csr = (si->com_csr & ~written) | (val & written);

   /* the interrupts written 1 cleared */
   si->com_csr &= ~(val & (SI_CSR_RDSTINT | SI_CSR_TCINT));

   /* be careful: run si-buffer after updating the INT flags */
   if (val & SI_CSR_TSTART)
   {
      if (si->com_csr & SI_CSR_TSTART)
         ct_remove_event(core_system_timing(system), si->event_type_transfer_pending);
      si->com_csr |= SI_CSR_TSTART;
      si_run_buffer(si, 0);
   }

   if (!(si->com_csr & SI_CSR_TSTART))
      si_update_interrupts(si);
}

static void si_status_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   serial_interface_t *const si = core_system_serial_interface(system);
   u32 i;
   (void)ctx;
   (void)addr;

   /* the errors written 1 cleared */
   si->status_reg &= ~(val & SI_SR_ALL(SI_SR_UNRUN | SI_SR_OVRUN | SI_SR_COLL | SI_SR_NOREP));

   /* the commands sent to the devices */
   if (val & SI_SR_WR)
   {
      for (i = 0; i < SI_MAX_CHANNELS; i++)
         si_device_send_command(si->channel[i].device, si->channel[i].out,
               (si->poll & SI_POLL_EN(i)) != 0);
      si->status_reg &= ~(SI_SR_WR | SI_SR_ALL(SI_SR_WRST));
   }
}

/* A register that is only read and written */
static void si_register_direct(struct mmio_mapping *mmio, u32 address, u32 *reg)
{
   mmio_register32(mmio, address, mmio_direct_read32(reg, 0xffffffff),
         mmio_direct_write32(reg, 0xffffffff));
}

void si_register_mmio(serial_interface_t *si, struct mmio_mapping *mmio, u32 base)
{
   const u32 buffer_base = base | SI_IO_BUFFER;
   u32 i;

   for (i = 0; i < SI_BUFFER_SIZE; i += 4)
      mmio_register32(mmio, buffer_base + i, mmio_complex_read32(si_buffer_read32, i),
            mmio_complex_write32(si_buffer_write32, i));
   for (i = 0; i < SI_BUFFER_SIZE; i += 2)
      mmio_register16(mmio, buffer_base + i, mmio_complex_read16(si_buffer_read16, i),
            mmio_complex_write16(si_buffer_write16, i));

   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      si_channel_t *const channel = &si->channel[i];
      const u32 channel_base      = base + SI_CHANNEL_SIZE * i;
      si_register_direct(mmio, channel_base + SI_CHANNEL_OUT, &channel->out);
      mmio_register32(mmio, channel_base + SI_CHANNEL_IN_HI,
            mmio_complex_read32(si_in_hi_read, i),
            mmio_direct_write32(&channel->in_hi, 0xffffffff));
      mmio_register32(mmio, channel_base + SI_CHANNEL_IN_LO,
            mmio_complex_read32(si_in_lo_read, i),
            mmio_direct_write32(&channel->in_lo, 0xffffffff));
   }

   si_register_direct(mmio, base | SI_POLL, &si->poll);
   mmio_register32(mmio, base | SI_COM_CSR, mmio_direct_read32(&si->com_csr, 0xffffffff),
         mmio_complex_write32(si_com_csr_write, 0));
   mmio_register32(mmio, base | SI_STATUS_REG, mmio_direct_read32(&si->status_reg, 0xffffffff),
         mmio_complex_write32(si_status_write, 0));
   si_register_direct(mmio, base | SI_EXI_CLOCK_COUNT, &si->exi_clock_count);
}

static void si_change_device(serial_interface_t *si, si_device_kind_t type, int channel_number)
{
   si_channel_t *const channel = &si->channel[channel_number];
   if (channel->has_recent_device_unplug)
      return;

   /* Detach the current device before switching to the new one. */
   if (si_device_type(si, channel_number) != SIDEVICE_NONE)
      type = SIDEVICE_NONE;

   /* TODO: Resetting this state may not be necessary or accurate. */
   channel->out   = 0;
   channel->in_hi = 0;
   channel->in_lo = 0;
   si_set_device(si, type, channel_number);

   if (type == SIDEVICE_NONE)
   {
      /* Prevent additional device changes on this channel for one second. */
      channel->has_recent_device_unplug = true;
      ct_schedule_event(core_system_timing(si->system),
            st_ticks_per_second(core_system_timers(si->system)), si->event_type_change_device,
            (u64)channel_number, CT_FROM_CPU);
   }
}

void si_update_devices(serial_interface_t *si)
{
   int i;

   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      const si_device_kind_t type = (si_device_kind_t)config_get_int(&MAIN_SI_DEVICE[i]);
      if (type != si_device_type(si, i))
         si_change_device(si, type, i);
   }

   /* Update inputs at the rate of SI. Typically 120hz but is variable */
   ciface_update_input();

   /* Update channels and set the status bit if there's new data */
   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      si_channel_t *const channel = &si->channel[i];
      /* ERRLATCH bit is maintained. */
      u32 errlatch = channel->in_hi & SI_IN_HI_ERRLATCH;
      const si_data_response_t response = si_device_get_data(channel->device, &channel->in_hi,
            &channel->in_lo);
      if (response == SI_DATA_SUCCESS)
         si->status_reg |= SI_SR_RDST << SI_SR_SHIFT(i);
      else
      {
         if (response == SI_DATA_NO_RESPONSE)
            si_set_no_response(si, (u32)i);
         errlatch        = SI_IN_HI_ERRLATCH;
         channel->in_hi |= SI_IN_HI_ERRSTAT;
      }
      channel->in_hi = (channel->in_hi & ~SI_IN_HI_ERRLATCH) | errlatch;
   }

   si_update_interrupts(si);
}

si_device_kind_t si_device_type(const serial_interface_t *si, int channel)
{
   if (channel < 0 || channel >= SI_MAX_CHANNELS || !si->channel[channel].device)
      return SIDEVICE_NONE;
   return si->channel[channel].device->type;
}
