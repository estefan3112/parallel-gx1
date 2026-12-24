/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Emulated/InfinityDevice.h"

#include <stdlib.h>
#include <string.h>

#include <queues/retro_deque.h>

#include "Common/Logging/LogC.h"
#include "Core/IOS/USB/Emulated/InfinityBase.h"

/* All it sends and is sent is of this size */
#define PACKET_SIZE 32

RETRO_DEQUE_DEFINE(infinity_waiting, usb_transfer_t);

typedef struct infinity_device
{
   usb_device_t base;
   /* What it has to say, or else the transfers that wait for that */
   infinity_queries_t replies;
   infinity_waiting_t waiting;
} infinity_device_t;

static const usb_interface_descriptor_t interfaces[] = {
   { 0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00 }
};

static const usb_endpoint_descriptor_t endpoints[] = {
   { 0x07, 0x05, 0x81, 0x03, PACKET_SIZE, 0x01, 0 },
   { 0x07, 0x05, 0x01, 0x03, PACKET_SIZE, 0x01, 0 }
};

const usb_descriptors_t infinity_device_tables = {
   { 0x12, 0x01, 0x0200, 0x00, 0x00, 0x00, 0x20, 0x0e6f, 0x0129, 0x0200, 0x01, 0x02, 0x03, 0x01 },
   { 0x09, 0x02, 0x0029, 0x01, 0x01, 0x00, 0x80, 0xfa, 0 },
   interfaces, 1, endpoints, 2
};

static void send_reply(const usb_transfer_t *transfer, const uint8_t *data)
{
   usb_transfer_fill(transfer, data, PACKET_SIZE);
   usb_transfer_reply_after(transfer, PACKET_SIZE, 1000);
}

/* A command is FF, the length of what follows but for the checksum, the command, a sequence number
 * its reply has as well, the command's own data, and the sum of all that. */
static void run_command(infinity_base_t *base, const uint8_t *command, uint8_t *reply)
{
   static const uint8_t activated[24] = {
      0xaa, 0x15, 0x00, 0x00, 0x0f, 0x01, 0x00, 0x03, 0x02, 0x09, 0x09, 0x43,
      0x20, 0x32, 0x62, 0x36, 0x36, 0x4b, 0x34, 0x99, 0x67, 0x31, 0x93, 0x8c
   };
   const uint8_t sequence = command[3];

   switch (command[2])
   {
      case 0x80: /* activates it; the reply could depend on the kind of base */
         memcpy(reply, activated, sizeof(activated));
         break;
      case 0x81: /* seeds its random numbers, as the game does its own */
         infinity_base_descramble_and_seed(base, command, sequence, reply);
         break;
      case 0x83: /* the next of these */
         infinity_base_next_and_scramble(base, sequence, reply);
         break;
      case 0x90: /* these set colors, flash or fade */
      case 0x92:
      case 0x93:
      case 0x95:
      case 0x96:
      case 0xb5: /* perhaps the status */
         infinity_base_blank_response(sequence, reply);
         break;
      case 0xa1:
         /* The figures there are, 2 bytes each: the place, 1 for the hexagon and 2 and 3 for the
          * players, with the order it came in, and 09 */
         infinity_base_present_figures(base, sequence, reply);
         break;
      case 0xa2:
         /* A figure's block: the order it came in, the number of the block, of 1, 4, 8 and 12, and
          * something that is 0 or 1 */
         infinity_base_query_block(base, command[4], command[5], reply, sequence);
         break;
      case 0xa3: /* the same with the 16 bytes to write, which are encrypted */
         infinity_base_write_block(base, command[4], command[5], &command[7], reply, sequence);
         break;
      case 0xb4: /* the 7 bytes that are the ID of a figure's tag */
         infinity_base_figure_identifier(base, command[4], sequence, reply);
         break;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "Unhandled Infinity Base Command: %u", (unsigned)command[2]);
         break;
   }
}

static int infinity_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   infinity_device_t *const infinity = (infinity_device_t*)device;
   infinity_base_t *const base       = core_system_infinity_base(transfer->kernel->system);
   infinity_query_t reply;
   const uint8_t *data;

   if (transfer->kind != USB_INTERRUPT_TRANSFER)
      return IPC_SUCCESS;
   data = mem_get_pointer_for_range(transfer->kernel->memory, transfer->address,
         transfer->length);
   if (transfer->length != PACKET_SIZE || !data)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Infinity Base command invalid");
      return IPC_EINVAL;
   }
   switch (data[0])
   {
      case 0x00: /* the first one */
         infinity_waiting_push_back_growing(&infinity->waiting, transfer);
         break;
      case 0xaa: /* for the reply to a command, unless a figure came or went */
      case 0xab:
         if (infinity_base_has_added_removed(base))
         {
            infinity_base_pop_added_removed(base, reply.bytes);
            send_reply(transfer, reply.bytes);
         }
         else if (!infinity_queries_empty(&infinity->replies))
         {
            send_reply(transfer, infinity_queries_front(&infinity->replies)->bytes);
            infinity_queries_pop_front(&infinity->replies);
         }
         else
         {
            infinity_waiting_push_back_growing(&infinity->waiting, transfer);
         }
         break;
      case 0xff:
         memset(&reply, 0, sizeof(reply));
         run_command(base, data, reply.bytes);
         usb_transfer_reply_after(transfer, PACKET_SIZE, 500);
         if (infinity_waiting_empty(&infinity->waiting))
         {
            infinity_queries_push_back_growing(&infinity->replies, &reply);
         }
         else
         {
            send_reply(infinity_waiting_front(&infinity->waiting), reply.bytes);
            infinity_waiting_pop_front(&infinity->waiting);
         }
         break;
      default:
         break;
   }
   return IPC_SUCCESS;
}

static void infinity_destroy(usb_device_t *device)
{
   infinity_device_t *const infinity = (infinity_device_t*)device;
   infinity_waiting_free(&infinity->waiting);
   infinity_queries_free(&infinity->replies);
   free(infinity);
}

usb_device_t *infinity_device_new(uint64_t id)
{
   static const usb_device_ops_t ops = {
      infinity_destroy, NULL, NULL, NULL, NULL, NULL, NULL, NULL, infinity_submit, NULL
   };
   infinity_device_t *const infinity = (infinity_device_t*)calloc(1, sizeof(*infinity));

   if (!infinity)
      return NULL;
   usb_device_init(&infinity->base, &ops, &infinity_device_tables, id);
   infinity_queries_init(&infinity->replies, 16);
   infinity_waiting_init(&infinity->waiting, 16);
   return &infinity->base;
}
