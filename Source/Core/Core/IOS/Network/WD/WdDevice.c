/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/WD/WdDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/RetroDeque.h"
#include "Common/Swap.h"
#include "Core/IOS/Network/MacAddress.h"

enum
{
   WD_INVALID = 0x1000,
   WD_GET_MODE,
   WD_SET_LINKSTATE,
   WD_GET_LINKSTATE,
   WD_SET_CONFIG,
   WD_GET_CONFIG,
   WD_CHANGE_BEACON,
   WD_DISASSOC,
   WD_MP_SEND_FRAME,
   WD_SEND_FRAME,
   WD_SCAN,
   WD_MEASURE_CHANNEL,
   WD_CALL_WL,
   WD_GET_LASTERROR,
   WD_GET_INFO,
   WD_CHANGE_GAMEINFO,
   WD_CHANGE_VTSF,
   WD_RECV_FRAME = 0x8000,
   WD_RECV_NOTIFICATION
};

/* What it replies */
#define WD_INVALID_FD ((int32_t)0x80008000)
#define WD_ILLEGAL_PARAMETER ((int32_t)0x80008001)
#define WD_UNAVAILABLE_COMMAND ((int32_t)0x80008002)

/* What it is opened for. 2 and 4 to 6 are not known to be used by games, the Mii Channel or the
 * system menu. */
enum
{
   MODE_NONE,
   /* Games broadcast DS programs or communicate with a DS */
   MODE_DS_COMMUNICATIONS,
   MODE_2,
   /* The system menu looks for an access point with AOSS, a feature like WPS:
    * https://en.wikipedia.org/wiki/AOSS */
   MODE_AOSS_SCAN,
   MODE_4,
   MODE_5,
   MODE_6
};

/* What the driver does */
enum
{
   STATUS_IDLE,
   STATUS_AOSS_SCAN,
   STATUS_DS_SCAN
};

/* The channels there are, a bit each, and those a DS can use */
#define CHANNELS 0x7ffeu
#define DS_CHANNELS 0x3ffeu

/* As titles have it from WD_GET_INFO. In savestates, as is all else in the device. */
typedef struct wd_info
{
   common_mac_address_t mac;
   common_be16_t channels;
   common_be16_t ds_channels;
   char country[4];
   uint8_t channel;
   bool is_initialised;
   char version[0x80];
} wd_info_t;

/* A network WD_SCAN found, after how many there are, all in big endian */
typedef struct wd_network
{
   uint16_t size;
   uint16_t rssi;
   uint8_t bssid[6];
   uint16_t ssid_length;
   char ssid[32];
   uint16_t capabilities;
   uint16_t basic_rates;
   uint16_t supported_rates;
   uint16_t beacon_period;
   uint16_t dtim_period;
   uint16_t channel;
   uint16_t cf_period;
   uint16_t cf_max_duration;
   uint16_t elements_length;
   uint16_t elements[1];
} wd_network_t;

typedef char wd_info_size_check[sizeof(wd_info_t) == 0x90 ? 1 : -1];
typedef char wd_network_size_check[sizeof(wd_network_t) == 0x40 ? 1 : -1];

typedef struct wd_device
{
   ios_device_t base;
   int32_t owner_fd; /* the descriptor that has it, -1 for none */
   uint32_t mode;    /* MODE_* */
   uint32_t buffer_flags;
   uint32_t status; /* STATUS_* */
   uint32_t target_status;
   uint16_t ds_channels;
   wd_info_t info;
   /* Requests for what is received, which nothing ever is: they wait until it is closed */
   u32_deque_t frame_requests;
   u32_deque_t notification_requests;
   bool ends_requests;
} wd_device_t;

static uint32_t status_for_mode(uint32_t mode)
{
   if (mode == MODE_DS_COMMUNICATIONS)
      return STATUS_DS_SCAN;
   if (mode == MODE_AOSS_SCAN)
      return STATUS_AOSS_SCAN;
   return STATUS_IDLE;
}

static bool has_mode(const wd_device_t *wd)
{
   return wd->mode >= MODE_DS_COMMUNICATIONS && wd->mode <= MODE_6;
}

static ios_reply_t wd_open(ios_device_t *device, const ios_open_request_t *request)
{
   wd_device_t *const wd = (wd_device_t*)device;

   if (wd->owner_fd < 0)
   {
      const uint32_t mode = (uint32_t)request->flags & 0xffff;

      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Opening with flags=%08x", (unsigned)request->flags);
      /* TODO: the others */
      if (mode != MODE_DS_COMMUNICATIONS && mode != MODE_AOSS_SCAN)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "Unsupported WD operating mode: %u", (unsigned)mode);
         return ios_reply(WD_UNAVAILABLE_COMMAND);
      }
      if (wd->target_status == STATUS_IDLE)
      {
         wd->mode         = mode;
         wd->owner_fd     = (int32_t)request->base.fd;
         wd->buffer_flags = (uint32_t)request->flags & 0x7fff0000;
      }
   }
   return ios_device_open(device);
}

static ios_reply_t wd_close(ios_device_t *device, uint32_t fd)
{
   wd_device_t *const wd = (wd_device_t*)device;

   if (wd->owner_fd < 0 || fd != (uint32_t)wd->owner_fd)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Invalid close attempt.");
      return ios_reply(WD_INVALID_FD);
   }
   wd->target_status = STATUS_IDLE;
   wd->status        = STATUS_IDLE;
   wd->owner_fd      = -1;
   wd->ends_requests = true;
   return ios_device_close(device);
}

static void end_requests(wd_device_t *wd, u32_deque_t *requests)
{
   while (!u32_deque_empty(requests))
   {
      /* TODO: 0 is in place of the size of what is received, when it was opened again */
      ios_kernel_reply_at(wd->base.kernel, *u32_deque_front(requests),
            wd->owner_fd < 0 ? WD_INVALID_FD : 0, CT_FROM_CPU);
      u32_deque_pop_front(requests);
   }
}

static void wd_update(ios_device_t *device)
{
   wd_device_t *const wd = (wd_device_t*)device;

   if (wd->ends_requests)
   {
      wd->ends_requests = false;
      end_requests(wd, &wd->notification_requests);
      end_requests(wd, &wd->frame_requests);
   }
   /* TODO: The driver scans, and what it does when it stops looking for an access point */
   if (wd->status != wd->target_status && wd->status != STATUS_AOSS_SCAN)
      wd->status = wd->status == STATUS_IDLE ? wd->target_status : STATUS_IDLE;
}

static int32_t set_link_state(wd_device_t *wd, uint32_t state)
{
   uint32_t target;

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "WD_SetLinkState called (state=%u, mode=%u)", (unsigned)state, (unsigned)wd->mode);
   if (state > 1)
      return WD_ILLEGAL_PARAMETER;
   if (!has_mode(wd))
      return WD_UNAVAILABLE_COMMAND;
   target = state ? status_for_mode(wd->mode) : STATUS_IDLE;
   if (state && wd->status != target && common_be16_get(wd->info.channels) == 0)
      return WD_UNAVAILABLE_COMMAND;
   wd->target_status = target;
   return IPC_SUCCESS;
}

static int32_t disassociate(const wd_device_t *wd, uint32_t address)
{
   common_mac_address_t mac;
   common_mac_address_text_t text;

   mem_copy_from_emu(wd->base.kernel->memory, mac.bytes, address, sizeof(mac.bytes));
   text = common_mac_address_to_string(&mac);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "WD_Disassociate: MAC %s, mode %u, status %u", text.str, (unsigned)wd->mode,
         (unsigned)wd->status);
   if ((wd->mode != MODE_DS_COMMUNICATIONS && wd->mode != MODE_5 && wd->mode != MODE_6)
         || wd->status != status_for_mode(wd->mode))
      return WD_UNAVAILABLE_COMMAND;
   /* TODO: Check the address and only return this if it is unknown. */
   return WD_ILLEGAL_PARAMETER;
}

static int32_t scan(const wd_device_t *wd, uint32_t address)
{
   static const char ssid[] = "dolphin-emu";
   uint8_t *const out       = mem_get_pointer_for_range(wd->base.kernel->memory, address,
         sizeof(uint16_t) + sizeof(wd_network_t));
   const uint16_t count     = common_swap16(1);
   wd_network_t network;
   uint8_t i;

   if (!out)
      return IPC_EINVAL;
   memset(&network, 0, sizeof(network));
   network.size = common_swap16(sizeof(network));
   network.rssi = 0xffff;
   for (i = 0; i < sizeof(network.bssid); i++)
      network.bssid[i] = i;
   network.ssid_length = common_swap16(sizeof(ssid) - 1);
   memcpy(network.ssid, ssid, sizeof(ssid));
   network.channel = common_swap16(2);
   memcpy(out, &count, sizeof(count));
   memcpy(out + sizeof(count), &network, sizeof(network));
   return IPC_SUCCESS;
}

static ios_reply_t wd_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   wd_device_t *const wd            = (wd_device_t*)device;
   memory_manager_t *const memory   = device->kernel->memory;
   const mem_buffer_t *const vector = ios_any_vector(request, 0);
   const uint32_t address           = vector ? vector->address : 0;

   switch (request->request)
   {
      case WD_INVALID:
         return ios_reply(WD_UNAVAILABLE_COMMAND);
      case WD_GET_MODE:
         return ios_reply((int32_t)wd->mode);
      case WD_SET_LINKSTATE:
         return ios_reply(address ? set_link_state(wd, mem_read_u32(memory, address))
                                  : WD_ILLEGAL_PARAMETER);
      case WD_GET_LINKSTATE:
         /* Not the state, but whether it is the one asked for */
         return ios_reply(!has_mode(wd) ? WD_UNAVAILABLE_COMMAND
                                        : wd->status == status_for_mode(wd->mode));
      case WD_DISASSOC:
         return ios_reply(address ? disassociate(wd, address) : WD_ILLEGAL_PARAMETER);
      case WD_SCAN:
         /* TODO: The other vector has what to look for */
         return ios_reply(scan(wd, ios_io_vector(request, 0)->address));
      case WD_GET_INFO:
         if (!address)
            return ios_reply(WD_ILLEGAL_PARAMETER);
         mem_copy_to_emu(memory, address, &wd->info, sizeof(wd->info));
         break;
      case WD_RECV_FRAME:
         u32_deque_push_back_growing(&wd->frame_requests, &request->base.address);
         return ios_reply_none();
      case WD_RECV_NOTIFICATION:
         u32_deque_push_back_growing(&wd->notification_requests, &request->base.address);
         return ios_reply_none();
      default:
         ios_ioctlv_dump(request, memory, device->name, COMMON_LOG_IOS_NET, COMMON_LOG_LWARNING);
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static void wd_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   wd_device_t *const wd = (wd_device_t*)device;

   ios_device_do_state(device, p);
   POINTER_WRAP_DO(p, wd->owner_fd);
   POINTER_WRAP_DO(p, wd->mode);
   POINTER_WRAP_DO(p, wd->buffer_flags);
   POINTER_WRAP_DO(p, wd->status);
   POINTER_WRAP_DO(p, wd->target_status);
   POINTER_WRAP_DO(p, wd->ds_channels);
   POINTER_WRAP_DO(p, wd->info);
   DO_RETRO_DEQUE(p, u32_deque, &wd->frame_requests);
   DO_RETRO_DEQUE(p, u32_deque, &wd->notification_requests);
}

static void wd_destroy(ios_device_t *device)
{
   wd_device_t *const wd = (wd_device_t*)device;
   u32_deque_free(&wd->notification_requests);
   u32_deque_free(&wd->frame_requests);
   free(wd);
}

ios_device_t *ios_wd_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      wd_destroy, wd_do_state, wd_open, wd_close, NULL, NULL, NULL, NULL, wd_ioctlv, wd_update,
      true
   };
   wd_device_t *const wd = (wd_device_t*)calloc(1, sizeof(*wd));

   if (!wd)
      return NULL;
   ios_device_init(&wd->base, &ops, kernel, "/dev/net/wd/command", IOS_DEVICE_STATIC);
   u32_deque_init(&wd->frame_requests, 8);
   u32_deque_init(&wd->notification_requests, 8);
   wd->owner_fd    = -1;
   wd->ds_channels = DS_CHANNELS; /* TODO: use the MPCH setting in setting.txt */

   /* TODO: The version, which titles see */
   wd->info.mac      = ios_mac_address();
   wd->info.channels = common_be16_make(0xfffe);
   /* TODO: WD's logic for these is more complicated */
   wd->info.ds_channels = common_be16_make((uint16_t)(0xfffe & wd->ds_channels & DS_CHANNELS));
   /* WD takes the first there is of every third channel after the last one, which was 0 */
   wd->info.channel = 3;
   /* Terminated, as WD logs it */
   memcpy(wd->info.country, "US", 3);
   wd->info.is_initialised = true;
   return &wd->base;
}
