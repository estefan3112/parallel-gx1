/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Emulated/WiiSpeakDevice.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"
#include "Core/IOS/USB/Emulated/UsbMicrophone.h"

#define AUDIO_IN 0x81
#define AUDIO_OUT 0x03
#define DATA_OUT 0x02

#define DEFAULT_RATE 16000
/* The samples there is room for */
#define ROOM (32 * 500)

/* Its registers */
enum
{
   REGISTER_ON = 0x00,
   REGISTER_RATE = 0x02,
   REGISTER_GAIN = 0x04,
   REGISTER_MUTE = 0x0c,
   REGISTER_ECHO_RESET = 0x14,
   REGISTER_LEVEL = 0x38
};

/* What REGISTER_RATE is for each rate */
static const uint32_t rates[4] = { 8000, 11025, 0, DEFAULT_RATE };

/* What of REGISTER_LEVEL is asked for */
#define LEVEL_ENABLE 0x1010
#define LEVEL_SOUND_IN 0x2001
#define LEVEL_SOUND_OUT 0x2004
#define LEVEL_RECEIVED 0x200d

typedef struct wii_speak
{
   usb_device_t base;
   usb_microphone_t microphone;
   bool has_descriptor; /* it was asked for since the last reset */
   bool was_switched;   /* on or off, by the title */
   /* As in the registers, but for the gain's upper bits. The gain and the reset are not
    * emulated. */
   uint8_t rate;
   uint8_t gain;
   bool echo_reset;
} wii_speak_t;

static const usb_interface_descriptor_t interfaces[] = {
   { 0x09, 0x04, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0x00 },
   { 0x09, 0x04, 0x00, 0x01, 0x03, 0xff, 0xff, 0xff, 0x00 }
};

static const usb_endpoint_descriptor_t endpoints[] = {
   { 0x07, 0x05, AUDIO_IN, 0x01, 0x0020, 0x01, 0 },
   { 0x07, 0x05, DATA_OUT, 0x02, 0x0020, 0x00, 0 },
   { 0x07, 0x05, AUDIO_OUT, 0x01, 0x0040, 0x01, 0 }
};

const usb_descriptors_t wii_speak_device_tables = {
   { 0x12, 0x01, 0x0200, 0x00, 0x00, 0x00, 0x10, 0x057e, 0x0308, 0x0214, 0x01, 0x02, 0x00, 0x01 },
   { 0x09, 0x02, 0x0030, 0x01, 0x01, 0x00, 0x80, 0x32, 0 },
   interfaces, 2, endpoints, 3
};

static void log_register(const char *what, uint8_t number, uint16_t value)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "Wii Speak unsupported register %s (reg=%02x, arg1=%04x)", what, (unsigned)number,
         (unsigned)value);
}

/* The number of a register is in the second byte of the data, and two values follow */
static uint8_t register_of(const usb_transfer_t *transfer)
{
   return mem_read_u8(transfer->kernel->memory, transfer->address + 1) & 0xfe;
}

static void set_register(wii_speak_t *speak, const usb_transfer_t *transfer)
{
   const uint8_t number = register_of(transfer);
   const uint16_t value = mem_read_u16(transfer->kernel->memory, transfer->address + 2);
   int is_on;

   switch (number)
   {
      case REGISTER_ON:
         is_on = value != 0;
         if (is_on && !retro_atomic_load_acquire_int(&speak->microphone.is_on))
            usb_microphone_drop(&speak->microphone);
         retro_atomic_store_release_int(&speak->microphone.is_on, is_on);
         speak->was_switched = true;
         break;
      case REGISTER_RATE:
         speak->rate = value < 4 && rates[value] ? (uint8_t)value : 3;
         if (speak->rate != value)
            log_register("set", number, value);
         if (speak->base.is_attached)
            usb_microphone_open(&speak->microphone, rates[speak->rate], ROOM);
         break;
      case REGISTER_GAIN:
         /* 0, 15, 30 or 36 dB */
         log_register("set", number, value);
         speak->gain = (value & ~0x300) < 4 ? (uint8_t)(value & 3) : 3;
         break;
      case REGISTER_MUTE:
         retro_atomic_store_release_int(&speak->microphone.is_muted, value != 0);
         break;
      case REGISTER_ECHO_RESET:
         speak->echo_reset = value != 0;
         break;
      case REGISTER_LEVEL:
         if (value != LEVEL_ENABLE && value != LEVEL_SOUND_IN && value != LEVEL_SOUND_OUT
               && value != LEVEL_RECEIVED)
            log_register("set", number, value);
         break;
      default:
         log_register("set", number, value);
         break;
   }
}

static void get_register(wii_speak_t *speak, const usb_transfer_t *transfer)
{
   memory_manager_t *const memory = transfer->kernel->memory;
   const uint8_t number           = register_of(transfer);
   uint16_t value                 = 0;

   switch (number)
   {
      case REGISTER_ON:
         value = retro_atomic_load_acquire_int(&speak->microphone.is_on) != 0;
         break;
      case REGISTER_RATE:
         value = speak->rate;
         break;
      case REGISTER_GAIN:
         value = 0x300 | speak->gain;
         break;
      case REGISTER_MUTE:
         value = retro_atomic_load_acquire_int(&speak->microphone.is_muted) != 0;
         break;
      case REGISTER_ECHO_RESET:
         value = speak->echo_reset;
         break;
      case REGISTER_LEVEL:
         /* The second value is for the first */
         value = mem_read_u16(memory, transfer->address + 2);
         if (value == LEVEL_ENABLE)
            mem_write_u16(memory, 1, transfer->address + 4);
         else if (value == LEVEL_SOUND_OUT) /* 0x39b0 would be 6 dB */
            mem_write_u16(memory, usb_microphone_loudness(&speak->microphone),
                  transfer->address + 4);
         else if (value != LEVEL_SOUND_IN && value != LEVEL_RECEIVED)
            log_register("get", number, value);
         return;
      default:
         log_register("get", number, mem_read_u16(memory, transfer->address + 2));
         return;
   }
   mem_write_u16(memory, value, transfer->address + 2);
}

static int submit_control(wii_speak_t *speak, const usb_transfer_t *transfer)
{
   uint8_t value = 1;

   switch (usb_transfer_request(transfer))
   {
      case USB_REQUEST(USB_TO_HOST, USB_STANDARD, USB_FOR_INTERFACE, USB_GET_INTERFACE):
         usb_transfer_fill(transfer, &value, sizeof(value));
         usb_transfer_reply_after(transfer, 1, 100);
         return IPC_SUCCESS;
      case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_INTERFACE, USB_SET_INTERFACE):
         return usb_device_select_interface(&speak->base, transfer);
      case USB_REQUEST(USB_TO_DEVICE, USB_VENDOR, USB_FOR_INTERFACE, 0):
         speak->has_descriptor = false;
         break;
      case USB_REQUEST(USB_TO_HOST, USB_VENDOR, USB_FOR_INTERFACE, USB_GET_DESCRIPTOR):
         value                 = speak->has_descriptor;
         speak->has_descriptor = true;
         usb_transfer_fill(transfer, &value, sizeof(value));
         break;
      case USB_REQUEST(USB_TO_DEVICE, USB_VENDOR, USB_FOR_INTERFACE, 1):
         set_register(speak, transfer);
         break;
      case USB_REQUEST(USB_TO_HOST, USB_VENDOR, USB_FOR_INTERFACE, 2):
         get_register(speak, transfer);
         break;
      default:
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
               "Wii Speak: unknown command %04x", (unsigned)usb_transfer_request(transfer));
         break;
   }
   usb_transfer_reply(transfer, IPC_SUCCESS);
   return IPC_SUCCESS;
}

static int wii_speak_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   wii_speak_t *const speak = (wii_speak_t*)device;

   if (transfer->kind == USB_CONTROL_TRANSFER)
      return submit_control(speak, transfer);
   if (transfer->kind != USB_ISOCHRONOUS_TRANSFER)
   {
      usb_transfer_reply(transfer, IPC_SUCCESS);
      return IPC_SUCCESS;
   }
   if (transfer->endpoint == AUDIO_IN)
   {
      /* A state does not have the registers. A title that listens without having switched this one
       * on is that of a state, and did so before it was saved. */
      if (!speak->was_switched)
      {
         speak->was_switched = true;
         retro_atomic_store_release_int(&speak->microphone.is_on, 1);
      }
      if (!usb_microphone_transfer(&speak->microphone, transfer))
         return IPC_EINVAL;
   }
   else if (!mem_get_pointer_for_range(transfer->kernel->memory, transfer->address,
                  transfer->length))
   {
      return IPC_EINVAL;
   }
   else if (transfer->endpoint != AUDIO_OUT) /* TODO: what it plays */
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Wii Speak unsupported isochronous transfer (endpoint=%02x)",
            (unsigned)transfer->endpoint);
   }
   /* A frame of USB 2.0 at full speed takes 1 ms. Monster Hunter 3 and the Wii Speak Channel ask
    * for 128 samples at a time, 0x100 bytes; from a real one 125 transfers a second with 8 packets
    * of 0x10 bytes were seen. When this is too slow what is shown for the sound is not there, and
    * when it is too fast the sound has gaps. */
   usb_transfer_reply_after(transfer, IPC_SUCCESS, 2000);
   return IPC_SUCCESS;
}

static bool wii_speak_attach(usb_device_t *device)
{
   usb_microphone_open(&((wii_speak_t*)device)->microphone, DEFAULT_RATE, ROOM);
   return true;
}

static void wii_speak_destroy(usb_device_t *device)
{
   wii_speak_t *const speak = (wii_speak_t*)device;
   usb_microphone_free(&speak->microphone);
   free(speak);
}

usb_device_t *wii_speak_device_new(uint64_t id)
{
   static const usb_device_ops_t ops = {
      wii_speak_destroy, NULL, NULL, NULL, NULL, wii_speak_attach, NULL, NULL, wii_speak_submit,
      NULL
   };
   wii_speak_t *const speak = (wii_speak_t*)calloc(1, sizeof(*speak));

   if (!speak)
      return NULL;
   usb_device_init(&speak->base, &ops, &wii_speak_device_tables, id);
   speak->rate                        = 3;
   speak->microphone.volume           = &MAIN_WII_SPEAK_VOLUME_MODIFIER;
   speak->microphone.is_muted_by_user = &MAIN_WII_SPEAK_MUTED;
   speak->microphone.is_big_endian    = true;
   return &speak->base;
}
