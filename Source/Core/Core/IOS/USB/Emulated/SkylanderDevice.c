/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* References:
 * https://marijnkneppers.dev/posts
 * https://github.com/tresni/PoweredPortals/wiki/USB-Protocols
 * https://pastebin.com/EqtTRzeF */

#include "Core/IOS/USB/Emulated/SkylanderDevice.h"

#include <stdlib.h>
#include <string.h>

#include <queues/retro_deque.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/Logging/LogC.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderPortal.h"

/* What the portal says in an interrupt transfer */
#define REPLY_SIZE 32
/* What is longer is sound for its speaker, up to this */
#define SOUND_SIZE 64

typedef struct skylander_reply
{
   uint8_t bytes[64];
} skylander_reply_t;

RETRO_DEQUE_DEFINE(skylander_replies, skylander_reply_t);

typedef struct skylander_device
{
   usb_device_t base;
   /* The replies to commands, for the next interrupt transfers. Those get the status when there is
    * none. */
   skylander_replies_t replies;
} skylander_device_t;

static const usb_interface_descriptor_t interfaces[] = {
   { 0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00 }
};

static const usb_endpoint_descriptor_t endpoints[] = {
   { 0x07, 0x05, 0x81, 0x03, 0x40, 0x01, 0 },
   { 0x07, 0x05, 0x02, 0x03, 0x40, 0x01, 0 }
};

const usb_descriptors_t skylander_device_tables = {
   { 0x12, 0x01, 0x0200, 0x00, 0x00, 0x00, 0x40, 0x1430, 0x0150, 0x0100, 0x01, 0x02, 0x00, 0x01 },
   { 0x09, 0x02, 0x0029, 0x01, 0x01, 0x00, 0x80, 0xfa, 0 },
   interfaces, 1, endpoints, 2
};

/* A command is a letter and what it needs, and the reply that goes into an interrupt transfer
 * starts with the letter too. False when it is not of the length it has. */
static bool run_command(sky_portal_t *portal, const uint8_t *command, uint32_t length,
      uint8_t *reply, bool *has_reply)
{
   uint32_t expected = 0;

   *has_reply = false;
   switch (command[0])
   {
      case 'A': /* on or off */
         /* Those with a wire reply with ff 77. The wireless ones have 0 for the 77, and what looks
          * like the battery for the ff. */
         if (length != 2)
            return false;
         reply[0]   = 'A';
         reply[1]   = command[1];
         reply[2]   = 0xff;
         reply[3]   = 0x77;
         *has_reply = true;
         sky_portal_activate(portal);
         return true;
      case 'C': /* the color of all of it, which later portals do not have */
         if (length != 4)
            return false;
         sky_portal_set_leds(portal, 1, command[1], command[2], command[3]);
         return true;
      case 'J': /* a side's, 0 for the right and 2 for the left, and the milliseconds to it */
         if (length != 7)
            return false;
         reply[0]   = 'J';
         *has_reply = true;
         sky_portal_set_leds(portal, command[1], command[2], command[3], command[4]);
         return true;
      case 'L': /* a side's as sound plays, or 1 for the trap's, which is white alone */
         if (length != 5)
            return false;
         sky_portal_set_leds(portal, command[1] == 2 ? 4 : command[1], command[2], command[3],
               command[4]);
         return true;
      case 'M': /* the version of its sound, here of the wired portal of Trap Team */
         if (length != 2)
            return false;
         reply[0]   = 'M';
         reply[1]   = command[1];
         reply[3]   = 0x19;
         *has_reply = true;
         return true;
      case 'Q':
         /* A figure's block: 0x10 and its number, and that of the block, of 64. The reply has the
          * 16 bytes after these, or 1 for the figure when that fails. */
         if (length != 3)
            return false;
         sky_portal_query_block(portal, command[1] & 0xf, command[2], reply);
         *has_reply = true;
         return true;
      case 'R': /* whether it is ready, with 4 bytes that are for the kind of portal */
         if (length != 2)
            return false;
         reply[0]   = 'R';
         reply[1]   = 0x02;
         reply[2]   = 0x1b;
         *has_reply = true;
         return true;
      case 'S': /* the status, which it says anyway (sky_portal_get_status) */
         expected = 1;
         break;
      case 'V':
         expected = 4;
         break;
      case 'W': /* as Q with the 16 bytes to write. The reply has 0 for the figure. */
         if (length != 19)
            return false;
         sky_portal_write_block(portal, command[1] & 0xf, command[2], &command[3], reply);
         *has_reply = true;
         return true;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "Unhandled Skylander Portal Query: %u", (unsigned)command[0]);
         return false;
   }
   return length == expected;
}

static int submit_control(skylander_device_t *skylander, const usb_transfer_t *transfer)
{
   uint8_t echo[SOUND_SIZE] = { 0 };
   uint32_t length          = 0;

   if (transfer->request_type
         != (USB_TO_DEVICE << 7 | USB_CLASS << 5 | USB_FOR_INTERFACE))
      return IPC_EINVAL;
   if (transfer->request_code == 0x09)
   {
      const uint8_t *const command = mem_get_pointer_for_range(transfer->kernel->memory,
            transfer->address, transfer->length);
      skylander_reply_t reply;
      bool has_reply;

      if (!transfer->length || !command)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "Skylander command invalid");
         return IPC_EINVAL;
      }
      memset(&reply, 0, sizeof(reply));
      if (!run_command(core_system_skylander_portal(transfer->kernel->system), command,
               transfer->length, reply.bytes, &has_reply))
         return IPC_EINVAL;
      if (has_reply)
         skylander_replies_push_back_growing(&skylander->replies, &reply);
      length = transfer->length;
      memcpy(echo, command, length);
      if (command[0] == 'R')
         echo[1] = 0;
   }
   else if (transfer->request_code != 0x0a && transfer->request_code != 0x0b)
   {
      /* Those get and set the interface */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Unhandled Request %u", (unsigned)transfer->request_code);
      return IPC_EINVAL;
   }
   /* The length counts the 8 bytes a control transfer has before its data */
   usb_transfer_fill(transfer, echo, length + 8);
   usb_transfer_reply_after(transfer, (int32_t)(length + 8), 100);
   return IPC_SUCCESS;
}

static int submit_interrupt(skylander_device_t *skylander, const usb_transfer_t *transfer)
{
   const uint8_t *const data = mem_get_pointer_for_range(transfer->kernel->memory,
         transfer->address, transfer->length);
   skylander_replies_t *const replies = &skylander->replies;

   if (!transfer->length || !data)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Skylander command invalid");
      return IPC_EINVAL;
   }
   if (transfer->length > REPLY_SIZE && transfer->length <= SOUND_SIZE)
   {
      /* Little endian samples of one channel, mixed in where the output is now */
      field_audio_mix_mono_le(FIELD_AUDIO_PORTAL, data, transfer->length / 2);
      usb_transfer_reply_after(transfer, (int32_t)transfer->length, 0);
      return IPC_SUCCESS;
   }
   if (!skylander_replies_empty(replies))
   {
      usb_transfer_fill(transfer, skylander_replies_front(replies)->bytes, REPLY_SIZE);
      skylander_replies_pop_front(replies);
      /* It takes about this long */
      usb_transfer_reply_after(transfer, REPLY_SIZE, 22000);
   }
   else
   {
      uint8_t status[64] = { 0 };
      sky_portal_get_status(core_system_skylander_portal(transfer->kernel->system), status);
      usb_transfer_fill(transfer, status, REPLY_SIZE);
      usb_transfer_reply_after(transfer, REPLY_SIZE, 2000);
   }
   return IPC_SUCCESS;
}

static int skylander_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   skylander_device_t *const skylander = (skylander_device_t*)device;
   if (transfer->kind == USB_CONTROL_TRANSFER)
      return submit_control(skylander, transfer);
   if (transfer->kind == USB_INTERRUPT_TRANSFER)
      return submit_interrupt(skylander, transfer);
   return IPC_SUCCESS;
}

static void skylander_destroy(usb_device_t *device)
{
   skylander_device_t *const skylander = (skylander_device_t*)device;
   skylander_replies_free(&skylander->replies);
   free(skylander);
}

usb_device_t *skylander_device_new(uint64_t id)
{
   static const usb_device_ops_t ops = {
      skylander_destroy, NULL, NULL, NULL, NULL, NULL, NULL, NULL, skylander_submit, NULL
   };
   skylander_device_t *const skylander = (skylander_device_t*)calloc(1, sizeof(*skylander));

   if (!skylander)
      return NULL;
   usb_device_init(&skylander->base, &ops, &skylander_device_tables, id);
   skylander_replies_init(&skylander->replies, 16);
   return &skylander->base;
}
