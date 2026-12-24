/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/UsbTransfer.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

/* These are not in the byte order all else is in */
static uint16_t read_le16(const memory_manager_t *memory, uint32_t address)
{
   return common_swap16(mem_read_u16(memory, address));
}

void usb_transfer_init_v0(usb_transfer_t *transfer, ios_kernel_t *kernel,
      const ios_ioctlv_request_t *request)
{
   const memory_manager_t *const memory = kernel->memory;
   const mem_buffer_t *const in         = request->in_vectors;

   memset(transfer, 0, sizeof(*transfer));
   transfer->kernel  = kernel;
   transfer->request = request->base;
   transfer->address = request->io_vectors[0].address;
   if (request->request == USB_V0_CONTROL)
   {
      transfer->kind         = USB_CONTROL_TRANSFER;
      transfer->request_type = mem_read_u8(memory, in[0].address);
      transfer->request_code = mem_read_u8(memory, in[1].address);
      transfer->value        = read_le16(memory, in[2].address);
      transfer->index        = read_le16(memory, in[3].address);
      transfer->length       = read_le16(memory, in[4].address);
      return;
   }
   transfer->endpoint = mem_read_u8(memory, in[0].address);
   if (request->request == USB_V0_LONG_BULK)
      transfer->length = mem_read_u32(memory, in[1].address);
   else
      transfer->length = mem_read_u16(memory, in[1].address);
   transfer->kind = request->request == USB_V0_INTERRUPT ? USB_INTERRUPT_TRANSFER
                                                         : USB_BULK_TRANSFER;
   if (request->request == USB_V0_ISOCHRONOUS)
   {
      transfer->kind         = USB_ISOCHRONOUS_TRANSFER;
      transfer->num_packets  = mem_read_u8(memory, in[2].address);
      transfer->packet_sizes = request->io_vectors[0].address;
      transfer->address      = request->io_vectors[1].address;
   }
}

uint16_t usb_transfer_request(const usb_transfer_t *transfer)
{
   return (uint16_t)(transfer->request_type << 8 | transfer->request_code);
}

uint16_t usb_transfer_packet_size(const usb_transfer_t *transfer, uint32_t packet)
{
   return mem_read_u16(transfer->kernel->memory, transfer->packet_sizes + packet * 2);
}

void usb_transfer_set_packet_size(const usb_transfer_t *transfer, uint32_t packet, uint16_t size)
{
   mem_write_u16(transfer->kernel->memory, size, transfer->packet_sizes + packet * 2);
}

uint16_t usb_transfer_fill_packets(const usb_transfer_t *transfer, uint16_t size)
{
   uint32_t i;
   for (i = 0; i < transfer->num_packets; i++)
   {
      const uint16_t room = usb_transfer_packet_size(transfer, i);
      const uint16_t used = size < room ? size : room;
      usb_transfer_set_packet_size(transfer, i, used);
      size = (uint16_t)(size - used);
   }
   return size;
}

void usb_transfer_fill(const usb_transfer_t *transfer, const void *data, size_t size)
{
   mem_copy_to_emu(transfer->kernel->memory, transfer->address, data, size);
}

void usb_transfer_reply(const usb_transfer_t *transfer, int32_t value)
{
   ios_kernel_reply(transfer->kernel, &transfer->request, value);
}

void usb_transfer_reply_after(const usb_transfer_t *transfer, int32_t value, uint32_t us)
{
   const uint64_t second = st_ticks_per_second(core_system_timers(transfer->kernel->system));
   ios_kernel_reply_in(transfer->kernel, &transfer->request, value,
         (int64_t)(second * us / 1000000), CT_FROM_ANY);
}

/* The string's descriptor is not looked at, only that it ends */
static void make_printable(const usb_transfer_t *transfer)
{
   char *const text = (char*)mem_get_pointer_for_range(transfer->kernel->memory, transfer->address,
         transfer->length);
   uint32_t i;

   for (i = 0; text && i < transfer->length && text[i]; i++)
   {
      if (!common_char_is_printable(text[i]))
         text[i] = '?';
   }
}

void usb_transfer_complete(const usb_transfer_t *transfer, int32_t value)
{
   if (transfer->is_string)
      make_printable(transfer);
   ios_kernel_reply_in(transfer->kernel, &transfer->request, value, 0, CT_FROM_NON_CPU);
}
