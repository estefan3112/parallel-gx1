/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Reference: https://www.usb.org/sites/default/files/audio10.pdf */

#include "Core/IOS/USB/Emulated/LogitechMicDevice.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"
#include "Core/IOS/USB/Emulated/UsbMicrophone.h"

#define AUDIO_IN 0x84

#define DEFAULT_RATE 48000

/* The requests of the audio class. Those for the host have the upper bit. */
#define SET_CURRENT 0x01
#define SET_MINIMUM 0x02
#define SET_MAXIMUM 0x03
#define SET_RESOLUTION 0x04
#define GET_CURRENT 0x81
#define GET_MINIMUM 0x82
#define GET_MAXIMUM 0x83
#define GET_RESOLUTION 0x84

/* What they are for: a control of the microphone's feature unit, or of its endpoint */
#define FEATURE_UNIT 0x0200
#define CONTROL_MUTE 0x01
#define CONTROL_VOLUME 0x02
#define CONTROL_AUTOMATIC_GAIN 0x07
#define CONTROL_RATE 0x01

typedef struct logitech_mic
{
   usb_device_t base;
   usb_microphone_t microphone;
   uint8_t volume; /* not emulated */
   uint32_t rate;
} logitech_mic_t;

static const usb_interface_descriptor_t interfaces[] = {
   { 0x09, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00 },
   { 0x09, 0x04, 0x01, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00 },
   { 0x09, 0x04, 0x01, 0x01, 0x01, 0x01, 0x02, 0x00, 0x00 }
};

static const usb_endpoint_descriptor_t endpoints[] = {
   { 0x09, 0x05, AUDIO_IN, 0x0d, 0x0060, 0x01, 0 }
};

const usb_descriptors_t logitech_mic_device_tables = {
   { 0x12, 0x01, 0x0200, 0x00, 0x00, 0x00, 0x08, 0x046d, 0x0a03, 0x0001, 0x01, 0x02, 0x00, 0x01 },
   { 0x09, 0x02, 0x0079, 0x02, 0x01, 0x03, 0x80, 0x3c, 0 },
   interfaces, 3, endpoints, 1
};

/* All of it as it is in USB */
static const uint8_t full_descriptor[121] = {
   /* Configuration 1 */
   0x09,       /* bLength */
   0x02,       /* bDescriptorType */
   0x79, 0x00, /* wTotalLength */
   0x02,       /* bNumInterfaces */
   0x01,       /* bConfigurationValue */
   0x03,       /* iConfiguration */
   0x80,       /* bmAttributes */
   0x3c,       /* bMaxPower */

   /* Interface 0, Alternate Setting 0, Audio Control */
   0x09, /* bLength */
   0x04, /* bDescriptorType */
   0x00, /* bInterfaceNumber */
   0x00, /* bAlternateSetting */
   0x00, /* bNumEndpoints */
   0x01, /* bInterfaceClass */
   0x01, /* bInterfaceSubClass */
   0x00, /* bInterfaceProtocol */
   0x00, /* iInterface */

   /* Audio Control Interface */
   0x09,       /* bLength */
   0x24,       /* bDescriptorType */
   0x01,       /* bDescriptorSubtype */
   0x00, 0x01, /* bcdADC */
   0x27, 0x00, /* wTotalLength */
   0x01,       /* bInCollection */
   0x01,       /* baInterfaceNr */

   /* Audio Input Terminal */
   0x0c,       /* bLength */
   0x24,       /* bDescriptorType */
   0x02,       /* bDescriptorSubtype */
   0x0d,       /* bTerminalID */
   0x01, 0x02, /* wTerminalType */
   0x00,       /* bAssocTerminal */
   0x01,       /* bNrChannels */
   0x00, 0x00, /* wChannelConfig */
   0x00,       /* iChannelNames */
   0x00,       /* iTerminal */

   /* Audio Feature Unit */
   0x09, /* bLength */
   0x24, /* bDescriptorType */
   0x06, /* bDescriptorSubtype */
   0x02, /* bUnitID */
   0x0d, /* bSourceID */
   0x01, /* bControlSize */
   0x03, /* bmaControls(0) */
   0x00, /* bmaControls(1) */
   0x00, /* iFeature */

   /* Audio Output Terminal */
   0x09,       /* bLength */
   0x24,       /* bDescriptorType */
   0x03,       /* bDescriptorSubtype */
   0x0a,       /* bTerminalID */
   0x01, 0x01, /* wTerminalType */
   0x00,       /* bAssocTerminal */
   0x02,       /* bSourceID */
   0x00,       /* iTerminal */

   /* Interface 1, Alternate Setting 0, Audio Streaming - Zero Bandwith */
   0x09, /* bLength */
   0x04, /* bDescriptorType */
   0x01, /* bInterfaceNumber */
   0x00, /* bAlternateSetting */
   0x00, /* bNumEndpoints */
   0x01, /* bInterfaceClass */
   0x02, /* bInterfaceSubClass */
   0x00, /* bInterfaceProtocol */
   0x00, /* iInterface */

   /* Interface 1, Alternate Setting 1, Audio Streaming - 1 channel */
   0x09, /* bLength */
   0x04, /* bDescriptorType */
   0x01, /* bInterfaceNumber */
   0x01, /* bAlternateSetting */
   0x01, /* bNumEndpoints */
   0x01, /* bInterfaceClass */
   0x02, /* bInterfaceSubClass */
   0x00, /* bInterfaceProtocol */
   0x00, /* iInterface */

   /* Audio Streaming Interface */
   0x07,       /* bLength */
   0x24,       /* bDescriptorType */
   0x01,       /* bDescriptorSubtype */
   0x0a,       /* bTerminalLink */
   0x00,       /* bDelay */
   0x01, 0x00, /* wFormatTag */

   /* Audio Type I Format */
   0x17,             /* bLength */
   0x24,             /* bDescriptorType */
   0x02,             /* bDescriptorSubtype */
   0x01,             /* bFormatType */
   0x01,             /* bNrChannels */
   0x02,             /* bSubFrameSize */
   0x10,             /* bBitResolution */
   0x05,             /* bSamFreqType */
   0x40, 0x1f, 0x00, /* tSamFreq 1 */
   0x11, 0x2b, 0x00, /* tSamFreq 2 */
   0x22, 0x56, 0x00, /* tSamFreq 3 */
   0x44, 0xac, 0x00, /* tSamFreq 4 */
   0x80, 0xbb, 0x00, /* tSamFreq 5 */

   /* Endpoint - Standard Descriptor */
   0x09,       /* bLength */
   0x05,       /* bDescriptorType */
   0x84,       /* bEndpointAddress */
   0x0d,       /* bmAttributes */
   0x60, 0x00, /* wMaxPacketSize */
   0x01,       /* bInterval */
   0x00,       /* bRefresh */
   0x00,       /* bSynchAddress */

   /* Endpoint - Audio Streaming */
   0x07,      /* bLength */
   0x25,      /* bDescriptorType */
   0x01,      /* bDescriptor */
   0x01,      /* bmAttributes */
   0x02,      /* bLockDelayUnits */
   0x01, 0x00 /* wLockDelay */
};

static uint32_t room_for(uint32_t rate)
{
   return 32 * rate / 250;
}

/* The controls, by the reply: how much data there is, or IPC_STALL */

/* The volume has the sound's step in decibels of 1/256, from -127.996 to 8 */
static uint16_t volume_to_usb(uint8_t volume)
{
   return (uint16_t)((volume * 0x8800 + 127) / 255 + 0x8000);
}

static uint8_t volume_from_usb(uint16_t value)
{
   const uint32_t volume = ((uint16_t)(value - 0x8000) * 255u + 0x4400) / 0x8800;
   return volume > 255 ? 255 : (uint8_t)volume;
}

static int32_t get_feature(const logitech_mic_t *mic, const usb_transfer_t *transfer)
{
   memory_manager_t *const memory = transfer->kernel->memory;
   const uint8_t control          = (uint8_t)(transfer->value >> 8);
   const uint8_t channel          = (uint8_t)transfer->value;
   uint16_t value;

   if (transfer->index != FEATURE_UNIT)
      return IPC_STALL;
   if (control == CONTROL_MUTE && transfer->request_code == GET_CURRENT)
   {
      mem_write_u8(memory, retro_atomic_load_acquire_int(
                         (retro_atomic_int_t*)&mic->microphone.is_muted) != 0,
            transfer->address);
      return 1;
   }
   if (control != CONTROL_VOLUME || channel > 1)
      return IPC_STALL;
   switch (transfer->request_code)
   {
      case GET_CURRENT:
         value = volume_to_usb(mic->volume);
         break;
      case GET_MINIMUM:
         value = 0x8001;
         break;
      case GET_MAXIMUM:
         value = 0x0800;
         break;
      default:
         value = 0x0088;
         break;
   }
   mem_write_u16(memory, value, transfer->address);
   return 2;
}

static int32_t set_feature(logitech_mic_t *mic, const usb_transfer_t *transfer)
{
   const memory_manager_t *const memory = transfer->kernel->memory;
   const uint8_t channel                = (uint8_t)transfer->value;

   if (transfer->index != FEATURE_UNIT || transfer->request_code != SET_CURRENT)
      return IPC_STALL;
   switch (transfer->value >> 8)
   {
      case CONTROL_MUTE:
         retro_atomic_store_release_int(&mic->microphone.is_muted,
               mem_read_u8(memory, transfer->address) & 1);
         return 0;
      case CONTROL_VOLUME:
         if (channel > 1)
            return IPC_STALL;
         /* TODO: What Lego Rock Band has here for its sensitivity is not known */
         mic->volume = volume_from_usb(mem_read_u16(memory, transfer->address));
         return 0;
      case CONTROL_AUTOMATIC_GAIN:
         return 0;
      default:
         return IPC_STALL;
   }
}

static int32_t control_endpoint(logitech_mic_t *mic, const usb_transfer_t *transfer)
{
   memory_manager_t *const memory = transfer->kernel->memory;
   const uint32_t address         = transfer->address;
   uint32_t rate;

   if (transfer->index != AUDIO_IN || transfer->value >> 8 != CONTROL_RATE)
      return IPC_STALL;
   if (transfer->request_code == GET_CURRENT)
   {
      mem_write_u8(memory, (uint8_t)mic->rate, address + 2);
      mem_write_u8(memory, (uint8_t)(mic->rate >> 8), address + 1);
      mem_write_u8(memory, (uint8_t)(mic->rate >> 16), address);
      return 3;
   }
   if (transfer->request_code != SET_CURRENT)
      return IPC_STALL;
   if ((uint8_t)transfer->value != 0)
      return 0;
   rate = mem_read_u8(memory, address) | (uint32_t)mem_read_u8(memory, address + 1) << 8
         | (uint32_t)mem_read_u8(memory, address + 2) << 16;
   if (rate != mic->rate)
   {
      mic->rate = rate;
      if (mic->base.is_attached)
         usb_microphone_open(&mic->microphone, rate, room_for(rate));
   }
   return 0;
}

static int submit_control(logitech_mic_t *mic, const usb_transfer_t *transfer)
{
   int32_t result = IPC_STALL;

   switch (usb_transfer_request(transfer))
   {
      case USB_REQUEST(USB_TO_HOST, USB_STANDARD, USB_FOR_DEVICE, USB_GET_DESCRIPTOR):
         /* Games ask for the start, which has the size, and then for all of it */
         usb_transfer_fill(transfer, full_descriptor,
               transfer->length < sizeof(full_descriptor) ? transfer->length
                                                          : sizeof(full_descriptor));
         result = IPC_SUCCESS;
         break;
      case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_INTERFACE, USB_SET_INTERFACE):
         return usb_device_select_interface(&mic->base, transfer);
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, GET_CURRENT):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, GET_MINIMUM):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, GET_MAXIMUM):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, GET_RESOLUTION):
         result = get_feature(mic, transfer);
         break;
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, SET_CURRENT):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, SET_MINIMUM):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, SET_MAXIMUM):
      case USB_REQUEST(USB_TO_HOST, USB_CLASS, USB_FOR_INTERFACE, SET_RESOLUTION):
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_INTERFACE, SET_CURRENT):
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_INTERFACE, SET_MINIMUM):
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_INTERFACE, SET_MAXIMUM):
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_INTERFACE, SET_RESOLUTION):
         result = set_feature(mic, transfer);
         break;
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_ENDPOINT, GET_CURRENT):
      case USB_REQUEST(USB_TO_DEVICE, USB_CLASS, USB_FOR_ENDPOINT, SET_CURRENT):
         result = control_endpoint(mic, transfer);
         break;
      default:
         break;
   }
   if (result == IPC_STALL)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Logitech Mic: unknown control request=%04x index=%04x value=%04x",
            (unsigned)usb_transfer_request(transfer), (unsigned)transfer->index,
            (unsigned)transfer->value);
   usb_transfer_reply(transfer, result);
   return IPC_SUCCESS;
}

static int logitech_mic_submit(usb_device_t *device, const usb_transfer_t *transfer)
{
   logitech_mic_t *const mic = (logitech_mic_t*)device;

   if (transfer->kind == USB_CONTROL_TRANSFER)
      return submit_control(mic, transfer);
   if (transfer->kind != USB_ISOCHRONOUS_TRANSFER)
   {
      usb_transfer_reply(transfer, IPC_SUCCESS);
      return IPC_SUCCESS;
   }
   if (transfer->endpoint == AUDIO_IN)
   {
      if (!usb_microphone_transfer(&mic->microphone, transfer))
         return IPC_EINVAL;
   }
   else if (!mem_get_pointer_for_range(transfer->kernel->memory, transfer->address,
                  transfer->length))
   {
      return IPC_EINVAL;
   }
   usb_transfer_reply_after(transfer, (int32_t)transfer->length, 1000);
   return IPC_SUCCESS;
}

/* Only the second interface has any, and that when it is on */
static const usb_endpoint_descriptor_t *logitech_mic_endpoint(const usb_device_t *device,
      uint32_t config, uint8_t interface_number, uint8_t alt_setting, uint32_t index)
{
   (void)device;
   (void)config;
   return interface_number == 1 && alt_setting == 1 && index == 0 ? endpoints : NULL;
}

static uint8_t logitech_mic_num_alt_settings(const usb_device_t *device, uint8_t interface_number)
{
   (void)device;
   return interface_number == 1 ? 2 : 0;
}

static bool logitech_mic_attach(usb_device_t *device)
{
   usb_microphone_open(&((logitech_mic_t*)device)->microphone, DEFAULT_RATE,
         room_for(DEFAULT_RATE));
   return true;
}

static void logitech_mic_destroy(usb_device_t *device)
{
   logitech_mic_t *const mic = (logitech_mic_t*)device;
   usb_microphone_free(&mic->microphone);
   free(mic);
}

usb_device_t *logitech_mic_device_new(uint64_t id)
{
   static const usb_device_ops_t ops = {
      logitech_mic_destroy, NULL, NULL, logitech_mic_endpoint, logitech_mic_num_alt_settings,
      logitech_mic_attach, NULL, NULL, logitech_mic_submit, NULL
   };
   logitech_mic_t *const mic = (logitech_mic_t*)calloc(1, sizeof(*mic));
   const uint8_t number      = (uint8_t)((uint8_t)id - 1);

   if (!mic)
      return NULL;
   usb_device_init(&mic->base, &ops, &logitech_mic_device_tables, id);
   mic->rate                        = DEFAULT_RATE;
   mic->microphone.volume           = &MAIN_LOGITECH_MIC_VOLUME_MODIFIER[number];
   mic->microphone.is_muted_by_user = &MAIN_LOGITECH_MIC_MUTED[number];
   retro_atomic_int_init(&mic->microphone.is_on, 1);
   return &mic->base;
}
