/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/WII_IPC.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/BluetoothEmu.h"
#include "Core/IOS/USB/Bluetooth/l2cap.h"

enum
{
   BASEBAND_INACTIVE = 0,
   BASEBAND_REQUEST_CONNECTION,
   BASEBAND_CONNECTED
};

/* The state of the HID channels, when it is the remote that opens them */
enum
{
   HID_INACTIVE = 0,
   HID_LINKING
};

enum
{
   CHANNEL_INACTIVE = 0,
   CHANNEL_CONFIGURING,
   CHANNEL_COMPLETE
};

/* As a real remote sends its reports */
#define UPDATES_PER_SECOND 200
/* What a real remote asks for */
#define REQUEST_MTU 185

#define BALANCE_BOARD_INDEX 4

typedef char channel_size_check[sizeof(wiimote_channel_t) == 12 ? 1 : -1];

/* The attributes of the HID service in the parts a remote answers with, by where each starts, and
 * those of the other one it has */

static const uint8_t hid_service_000[] = {
   0x00, 0x7b, 0x00, 0x76, 0x36, 0x01, 0xcc, 0x09, 0x00, 0x00, 0x0a, 0x00,
   0x01, 0x00, 0x00, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x24, 0x09,
   0x00, 0x04, 0x35, 0x0d, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x11,
   0x35, 0x03, 0x19, 0x00, 0x11, 0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10,
   0x02, 0x09, 0x00, 0x06, 0x35, 0x09, 0x09, 0x65, 0x6e, 0x09, 0x00, 0x6a,
   0x09, 0x01, 0x00, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11,
   0x24, 0x09, 0x01, 0x00, 0x09, 0x00, 0x0d, 0x35, 0x0f, 0x35, 0x0d, 0x35,
   0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x13, 0x35, 0x03, 0x19, 0x00, 0x11,
   0x09, 0x01, 0x00, 0x25, 0x13, 0x4e, 0x69, 0x6e, 0x74, 0x65, 0x6e, 0x64,
   0x6f, 0x20, 0x52, 0x56, 0x4c, 0x2d, 0x43, 0x4e, 0x54, 0x2d, 0x30, 0x31,
   0x09, 0x01, 0x02, 0x00, 0x76
};

static const uint8_t hid_service_076[] = {
   0x00, 0x7b, 0x00, 0x76, 0x01, 0x25, 0x13, 0x4e, 0x69, 0x6e, 0x74, 0x65,
   0x6e, 0x64, 0x6f, 0x20, 0x52, 0x56, 0x4c, 0x2d, 0x43, 0x4e, 0x54, 0x2d,
   0x30, 0x31, 0x09, 0x01, 0x02, 0x25, 0x08, 0x4e, 0x69, 0x6e, 0x74, 0x65,
   0x6e, 0x64, 0x6f, 0x09, 0x02, 0x00, 0x09, 0x01, 0x00, 0x09, 0x02, 0x01,
   0x09, 0x01, 0x11, 0x09, 0x02, 0x02, 0x08, 0x04, 0x09, 0x02, 0x03, 0x08,
   0x33, 0x09, 0x02, 0x04, 0x28, 0x00, 0x09, 0x02, 0x05, 0x28, 0x01, 0x09,
   0x02, 0x06, 0x35, 0xdf, 0x35, 0xdd, 0x08, 0x22, 0x25, 0xd9, 0x05, 0x01,
   0x09, 0x05, 0xa1, 0x01, 0x85, 0x10, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75,
   0x08, 0x95, 0x01, 0x06, 0x00, 0xff, 0x09, 0x01, 0x91, 0x00, 0x85, 0x11,
   0x95, 0x01, 0x09, 0x01, 0x91, 0x00, 0x85, 0x12, 0x95, 0x02, 0x09, 0x01,
   0x91, 0x00, 0x02, 0x00, 0xec
};

static const uint8_t hid_service_0ec[] = {
   0x00, 0x7b, 0x00, 0x76, 0x85, 0x13, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00,
   0x85, 0x14, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00, 0x85, 0x15, 0x95, 0x01,
   0x09, 0x01, 0x91, 0x00, 0x85, 0x16, 0x95, 0x15, 0x09, 0x01, 0x91, 0x00,
   0x85, 0x17, 0x95, 0x06, 0x09, 0x01, 0x91, 0x00, 0x85, 0x18, 0x95, 0x15,
   0x09, 0x01, 0x91, 0x00, 0x85, 0x19, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00,
   0x85, 0x1a, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00, 0x85, 0x20, 0x95, 0x06,
   0x09, 0x01, 0x81, 0x00, 0x85, 0x21, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00,
   0x85, 0x22, 0x95, 0x04, 0x09, 0x01, 0x81, 0x00, 0x85, 0x30, 0x95, 0x02,
   0x09, 0x01, 0x81, 0x00, 0x85, 0x31, 0x95, 0x05, 0x09, 0x01, 0x81, 0x00,
   0x85, 0x32, 0x95, 0x0a, 0x09, 0x01, 0x81, 0x00, 0x85, 0x33, 0x95, 0x11,
   0x09, 0x01, 0x02, 0x01, 0x62
};

static const uint8_t hid_service_162[] = {
   0x00, 0x70, 0x00, 0x6d, 0x81, 0x00, 0x85, 0x34, 0x95, 0x15, 0x09, 0x01,
   0x81, 0x00, 0x85, 0x35, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x36,
   0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x37, 0x95, 0x15, 0x09, 0x01,
   0x81, 0x00, 0x85, 0x3d, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x3e,
   0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x3f, 0x95, 0x15, 0x09, 0x01,
   0x81, 0x00, 0xc0, 0x09, 0x02, 0x07, 0x35, 0x08, 0x35, 0x06, 0x09, 0x04,
   0x09, 0x09, 0x01, 0x00, 0x09, 0x02, 0x08, 0x28, 0x00, 0x09, 0x02, 0x09,
   0x28, 0x01, 0x09, 0x02, 0x0a, 0x28, 0x01, 0x09, 0x02, 0x0b, 0x09, 0x01,
   0x00, 0x09, 0x02, 0x0c, 0x09, 0x0c, 0x80, 0x09, 0x02, 0x0d, 0x28, 0x00,
   0x09, 0x02, 0x0e, 0x28, 0x00, 0x00
};

static const uint8_t other_service[] = {
   0x00, 0x60, 0x00, 0x5d, 0x36, 0x00, 0x5a, 0x09, 0x00, 0x00, 0x0a, 0x00,
   0x01, 0x00, 0x01, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x12, 0x00, 0x09,
   0x00, 0x04, 0x35, 0x0d, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x01,
   0x35, 0x03, 0x19, 0x00, 0x01, 0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10,
   0x02, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x12, 0x00, 0x09,
   0x01, 0x00, 0x09, 0x02, 0x00, 0x09, 0x01, 0x00, 0x09, 0x02, 0x01, 0x09,
   0x05, 0x7e, 0x09, 0x02, 0x02, 0x09, 0x03, 0x06, 0x09, 0x02, 0x03, 0x09,
   0x06, 0x00, 0x09, 0x02, 0x04, 0x28, 0x01, 0x09, 0x02, 0x05, 0x09, 0x00,
   0x02, 0x00
};

static ios_kernel_t *kernel_of(const wiimote_device_t *device)
{
   return bluetooth_emu_kernel(device->host);
}

static bool is_connected(const wiimote_device_t *device)
{
   return device->baseband == BASEBAND_CONNECTED;
}

bool wiimote_device_is_connectable(const wiimote_device_t *device)
{
   return !is_connected(device) && device->source;
}

static void set_baseband(wiimote_device_t *device, int32_t baseband)
{
   const bool was_connected = is_connected(device);
   hid_source_t *const source = device->source;

   /* so that a button that is held does not connect it at once */
   device->request_delay = UPDATES_PER_SECOND;
   device->baseband      = baseband;

   if (source && is_connected(device) && !was_connected)
      source->ops->linked(source);
   else if (source && !is_connected(device) && was_connected)
      source->ops->unlinked(source);
}

static void reset(wiimote_device_t *device)
{
   set_baseband(device, BASEBAND_INACTIVE);
   device->hid          = HID_INACTIVE;
   device->num_channels = 0;
}

/* What the user is told of, in the log */
static void wiimote_device_tell(const wiimote_device_t *device, const char *what)
{
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__, "Wii Remote %u %s",
         device->index + 1, what);
}

static void connect_it(wiimote_device_t *device)
{
   if (device->baseband != BASEBAND_INACTIVE)
      return;
   set_baseband(device, BASEBAND_REQUEST_CONNECTION);
   wiimote_device_tell(device, "connected");
}

/* A real remote may close its channels first, but not doing so breaks nothing */
static void disconnect_it(wiimote_device_t *device)
{
   if (!is_connected(device))
      return;
   reset(device);
   bluetooth_emu_drop_connection(device->host, device);
   wiimote_device_tell(device, "disconnected");
}

void wiimote_device_init(wiimote_device_t *device, struct bluetooth_emu *host,
      const bdaddr_t bdaddr)
{
   static const uint8_t uclass[HCI_CLASS_SIZE]      = {0x00, 0x04, 0x48};
   static const uint8_t features[HCI_FEATURES_SIZE] = {0xBC, 0x02, 0x04, 0x38,
      0x08, 0x00, 0x00, 0x00};
   hid_source_t *source;

   memset(device, 0, sizeof(*device));
   device->host  = host;
   device->index = bdaddr[BLUETOOTH_BDADDR_SIZE - 1];
   memcpy(device->bdaddr, bdaddr, sizeof(device->bdaddr));
   memcpy(device->uclass, uclass, sizeof(device->uclass));
   memcpy(device->features, features, sizeof(device->features));
   memset(device->link_key, 0xa0 + (int)device->index, sizeof(device->link_key));
   strcpy(device->name, device->index == BALANCE_BOARD_INDEX ? "Nintendo RVL-WBC-01" :
         "Nintendo RVL-CNT-01");
   device->lmp_version    = 0x2;
   device->lmp_subversion = 0x229;

   source = wiimote_hid_source(device->index);
   if (source)
   {
      source->ops->set_index(source, (uint8_t)device->index);
      /* it is there from the start, which nobody needs to be told */
      set_baseband(device, BASEBAND_REQUEST_CONNECTION);
      wiimote_device_set_source(device, source);
   }
}

void wiimote_device_set_source(wiimote_device_t *device, struct hid_source *source)
{
   if (!source)
      return;
   if (device->source)
      disconnect_it(device);
   device->source = source;
   source->target = device;
   connect_it(device);
}

/* ---- The channels */

static wiimote_channel_t *find_channel(wiimote_device_t *device, uint16_t cid)
{
   uint32_t i;
   for (i = 0; i < device->num_channels; i++)
   {
      if (device->channels[i].cid == cid)
         return &device->channels[i].channel;
   }
   return NULL;
}

static wiimote_channel_t *find_channel_for(wiimote_device_t *device, uint16_t psm)
{
   uint32_t i;
   for (i = 0; i < device->num_channels; i++)
   {
      if (device->channels[i].channel.psm == psm)
         return &device->channels[i].channel;
   }
   return NULL;
}

/* The one with that ID, opened when it is not there; NULL past the most there can be, which only a
 * broken title has */
static wiimote_channel_t *get_channel(wiimote_device_t *device, uint16_t cid)
{
   wiimote_channel_entry_t *entry;
   uint32_t i;

   for (i = 0; i < device->num_channels && device->channels[i].cid <= cid; i++)
   {
      if (device->channels[i].cid == cid)
         return &device->channels[i].channel;
   }

   if (device->num_channels == WIIMOTE_MAX_CHANNELS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "L2CAP: too many channels, dropping channel %u", (unsigned)cid);
      return NULL;
   }

   entry = &device->channels[i];
   memmove(entry + 1, entry, (device->num_channels - i) * sizeof(*entry));
   memset(entry, 0, sizeof(*entry));
   entry->cid                = cid;
   entry->channel.psm        = L2CAP_PSM_ANY;
   entry->channel.remote_cid = L2CAP_NULL_CID;
   device->num_channels++;
   return &entry->channel;
}

static void close_channel(wiimote_device_t *device, uint16_t cid)
{
   uint32_t i;
   for (i = 0; i < device->num_channels; i++)
   {
      if (device->channels[i].cid == cid)
      {
         wiimote_channel_entry_t *const entry = &device->channels[i];
         device->num_channels--;
         memmove(entry, entry + 1, (device->num_channels - i) * sizeof(*entry));
         return;
      }
   }
}

/* Those up to 0x3F are reserved */
static uint16_t new_channel_id(wiimote_device_t *device)
{
   uint16_t cid = 0x40;
   while (find_channel(device, cid))
      cid++;
   return cid;
}

static bool is_channel_complete(const wiimote_channel_t *channel)
{
   return channel->remote_cid != L2CAP_NULL_CID && channel->remote_mtu != 0
      && channel->state == CHANNEL_COMPLETE;
}

void wiimote_device_do_state(wiimote_device_t *device, struct pointer_wrap *p)
{
   uint32_t name_length = (uint32_t)strlen(device->name);
   uint32_t count       = device->num_channels;
   uint32_t i;

   POINTER_WRAP_DO(p, device->baseband);
   POINTER_WRAP_DO(p, device->hid);
   POINTER_WRAP_DO(p, device->bdaddr);
   POINTER_WRAP_DO(p, device->uclass);
   POINTER_WRAP_DO(p, device->features);
   POINTER_WRAP_DO(p, device->lmp_version);
   POINTER_WRAP_DO(p, device->lmp_subversion);
   POINTER_WRAP_DO(p, device->link_key);

   POINTER_WRAP_DO(p, name_length);
   if (name_length >= sizeof(device->name))
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, device->name, name_length);
   device->name[name_length] = '\0';

   POINTER_WRAP_DO(p, count);
   if (pointer_wrap_is_read(p))
      device->num_channels = 0;
   for (i = 0; i < count; i++)
   {
      if (pointer_wrap_is_read(p))
      {
         wiimote_channel_t *channel;
         wiimote_channel_t loaded;
         uint16_t cid = 0;
         POINTER_WRAP_DO(p, cid);
         POINTER_WRAP_DO(p, loaded);
         if (!pointer_wrap_is_read(p))
            return;
         channel = get_channel(device, cid);
         if (channel)
            *channel = loaded;
      }
      else if (i < device->num_channels)
      {
         POINTER_WRAP_DO(p, device->channels[i].cid);
         POINTER_WRAP_DO(p, device->channels[i].channel);
      }
   }
   POINTER_WRAP_DO(p, device->request_delay);
}

/* ---- What it sends */

/* The start of a packet on a channel with room for size bytes after its header; NULL when it is
 * dropped, else bluetooth_emu_send_packet follows */
static uint8_t *new_packet(wiimote_device_t *device, uint16_t cid, uint32_t size)
{
   uint8_t *const packet = bluetooth_emu_new_packet(device->host, device->bdaddr,
         (uint32_t)sizeof(l2cap_hdr_t) + size);
   if (packet)
   {
      l2cap_hdr_t *const header = (l2cap_hdr_t*)packet;
      header->length = (uint16_t)size;
      header->dcid   = cid;
      return packet + sizeof(*header);
   }
   return NULL;
}

/* The same for a signaling command and its size bytes */
static uint8_t *new_command(wiimote_device_t *device, uint8_t ident, uint8_t code, uint32_t size)
{
   uint8_t *const packet = new_packet(device, L2CAP_SIGNAL_CID,
         (uint32_t)sizeof(l2cap_cmd_hdr_t) + size);
   if (packet)
   {
      l2cap_cmd_hdr_t *const command = (l2cap_cmd_hdr_t*)packet;
      command->code   = code;
      command->ident  = ident;
      command->length = (uint16_t)size;
      return packet + sizeof(*command);
   }
   return NULL;
}

static void send_connection_request(wiimote_device_t *device, uint16_t psm)
{
   const uint16_t cid               = new_channel_id(device);
   wiimote_channel_t *const channel = get_channel(device, cid);
   l2cap_con_req_cp *request;

   if (!channel)
      return;
   channel->psm = psm;
   request      = (l2cap_con_req_cp*)new_command(device, L2CAP_CONNECT_REQ, L2CAP_CONNECT_REQ,
         sizeof(*request));
   if (request)
   {
      request->psm  = psm;
      request->scid = cid;
      bluetooth_emu_send_packet(device->host);
   }
}

static void send_configuration_request(wiimote_device_t *device, uint16_t cid)
{
   uint8_t *const data = new_command(device, L2CAP_CONFIG_REQ, L2CAP_CONFIG_REQ,
         sizeof(l2cap_cfg_req_cp) + sizeof(l2cap_cfg_opt_t) + L2CAP_OPT_MTU_SIZE);
   if (data)
   {
      l2cap_cfg_req_cp *const request = (l2cap_cfg_req_cp*)data;
      l2cap_cfg_opt_t *const option   = (l2cap_cfg_opt_t*)(request + 1);
      request->dcid                          = cid;
      request->flags                         = 0;
      option->type                           = L2CAP_OPT_MTU;
      option->length                         = L2CAP_OPT_MTU_SIZE;
      ((l2cap_cfg_opt_val_t*)(option + 1))->mtu = REQUEST_MTU;
      bluetooth_emu_send_packet(device->host);
   }
}

uint8_t *wiimote_device_new_report(wiimote_device_t *device, uint8_t header, uint32_t size)
{
   const wiimote_channel_t *channel;
   uint8_t *packet;

   if (!device)
      return NULL;
   channel = find_channel_for(device, L2CAP_PSM_HID_INTR);
   if (!channel)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "An input report without a channel for it");
      return NULL;
   }
   packet = new_packet(device, channel->remote_cid, 1 + size);
   if (!packet)
      return NULL;
   packet[0] = header;
   return packet + 1;
}

void wiimote_device_send_report(wiimote_device_t *device)
{
   bluetooth_emu_send_packet(device->host);
}

void wiimote_device_report(wiimote_device_t *device, uint8_t header, const uint8_t *data,
      uint32_t size)
{
   uint8_t *const report = wiimote_device_new_report(device, header, size);
   if (report)
   {
      memcpy(report, data, size);
      wiimote_device_send_report(device);
   }
}

/* ---- What it is told */

static void receive_connection_request(wiimote_device_t *device, uint8_t ident,
      const l2cap_con_req_cp *request)
{
   const uint16_t psm        = request->psm;
   const uint16_t remote_cid = request->scid;
   uint16_t cid              = L2CAP_NULL_CID;
   uint16_t result           = L2CAP_NO_RESOURCES;
   l2cap_con_rsp_cp *response;

   if (find_channel_for(device, psm))
   {
      /* a real remote refuses that as well */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Multiple channels with same PSM (%u) are not allowed.", (unsigned)psm);
   }
   else
   {
      const uint16_t new_cid           = new_channel_id(device);
      wiimote_channel_t *const channel = get_channel(device, new_cid);

      if (psm != L2CAP_PSM_SDP && psm != L2CAP_PSM_HID_CNTL && psm != L2CAP_PSM_HID_INTR)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "L2CAP connection with unknown psm (%#x)", (unsigned)psm);
      if (channel)
      {
         channel->psm        = psm;
         channel->remote_cid = remote_cid;
         cid                 = new_cid;
         result              = L2CAP_SUCCESS;
      }
   }

   response = (l2cap_con_rsp_cp*)new_command(device, ident, L2CAP_CONNECT_RSP, sizeof(*response));
   if (response)
   {
      response->dcid   = cid;
      response->scid   = remote_cid;
      response->result = result;
      response->status = L2CAP_NO_INFO;
      bluetooth_emu_send_packet(device->host);
   }
}

static void receive_connection_response(wiimote_device_t *device, const l2cap_con_rsp_cp *response)
{
   wiimote_channel_t *const channel = get_channel(device, response->scid);
   if (channel)
      channel->remote_cid = response->dcid;
}

static void receive_configuration_request(wiimote_device_t *device, uint8_t ident,
      const uint8_t *data, uint32_t size)
{
   const l2cap_cfg_req_cp *const request = (const l2cap_cfg_req_cp*)data;
   wiimote_channel_t *const channel      = get_channel(device, request->dcid);
   const uint8_t *const options          = data + sizeof(*request);
   const uint32_t options_size           = size - (uint32_t)sizeof(*request);
   uint16_t remote_mtu                   = L2CAP_MTU_DEFAULT;
   uint32_t used                         = 0;
   uint8_t *reply;

   if (!channel)
      return;

   /* the MTU is all that matters of them: no packet is dropped here for being late */
   while (options_size - used >= sizeof(l2cap_cfg_opt_t))
   {
      const l2cap_cfg_opt_t *const option = (const l2cap_cfg_opt_t*)(options + used);
      const uint32_t option_size          = (uint32_t)sizeof(*option) + option->length;
      if (option_size > options_size - used)
         break;
      if (option->type == L2CAP_OPT_MTU && option->length >= L2CAP_OPT_MTU_SIZE)
         remote_mtu = ((const l2cap_cfg_opt_val_t*)(option + 1))->mtu;
      used += option_size;
   }

   /* all of them are agreed to */
   reply = new_command(device, ident, L2CAP_CONFIG_RSP, sizeof(l2cap_cfg_rsp_cp) + used);
   if (reply)
   {
      l2cap_cfg_rsp_cp *const response = (l2cap_cfg_rsp_cp*)reply;
      response->scid   = channel->remote_cid;
      response->flags  = 0;
      response->result = L2CAP_SUCCESS;
      memmove(response + 1, options, used);
      bluetooth_emu_send_packet(device->host);
   }
   channel->remote_mtu = remote_mtu;
}

static void receive_configuration_response(wiimote_device_t *device,
      const l2cap_cfg_rsp_cp *response)
{
   wiimote_channel_t *const channel = get_channel(device, response->scid);
   if (channel)
      channel->state = CHANNEL_COMPLETE;
}

static void receive_disconnection_request(wiimote_device_t *device, uint8_t ident,
      const l2cap_discon_req_cp *request)
{
   const l2cap_discon_req_cp ids = *request;
   l2cap_discon_rsp_cp *response;

   close_channel(device, ids.dcid);
   response = (l2cap_discon_rsp_cp*)new_command(device, ident, L2CAP_DISCONNECT_RSP,
         sizeof(*response));
   if (response)
   {
      *response = ids;
      bluetooth_emu_send_packet(device->host);
   }
}

static void receive_commands(wiimote_device_t *device, const uint8_t *data, uint32_t size)
{
   while (size >= sizeof(l2cap_cmd_hdr_t))
   {
      const l2cap_cmd_hdr_t header = *(const l2cap_cmd_hdr_t*)data;
      uint32_t least               = 0;

      data += sizeof(header);
      size -= (uint32_t)sizeof(header);

      switch (header.code)
      {
         case L2CAP_CONNECT_REQ:
            least = sizeof(l2cap_con_req_cp);
            break;
         case L2CAP_CONNECT_RSP:
            least = sizeof(l2cap_con_rsp_cp);
            break;
         case L2CAP_CONFIG_REQ:
            least = sizeof(l2cap_cfg_req_cp);
            break;
         case L2CAP_CONFIG_RSP:
            least = sizeof(l2cap_cfg_rsp_cp);
            break;
         case L2CAP_DISCONNECT_REQ:
            least = sizeof(l2cap_discon_req_cp);
            break;
      }
      if (header.length < least || header.length > size)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "A signaling command (%#04x) of a wrong size", (unsigned)header.code);
         return;
      }

      switch (header.code)
      {
         case L2CAP_COMMAND_REJ:
            common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
                  "The title rejected a signaling command. "
                  "Try to replace your SYSCONF file with a new copy.");
            break;
         case L2CAP_CONNECT_REQ:
            receive_connection_request(device, header.ident, (const l2cap_con_req_cp*)data);
            break;
         case L2CAP_CONNECT_RSP:
            receive_connection_response(device, (const l2cap_con_rsp_cp*)data);
            break;
         case L2CAP_CONFIG_REQ:
            receive_configuration_request(device, header.ident, data, header.length);
            break;
         case L2CAP_CONFIG_RSP:
            receive_configuration_response(device, (const l2cap_cfg_rsp_cp*)data);
            break;
         case L2CAP_DISCONNECT_REQ:
            receive_disconnection_request(device, header.ident,
                  (const l2cap_discon_req_cp*)data);
            break;
         default:
            common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
                  "Unknown signaling command (%#04x)", (unsigned)header.code);
            return;
      }

      data += header.length;
      size -= header.length;
   }
}

/* ---- Service discovery, in big endian */

#define SDP_SERVICE_SEARCH_REQUEST 0x02
#define SDP_SERVICE_SEARCH_RESPONSE 0x03
#define SDP_SERVICE_ATTRIBUTE_REQUEST 0x04
#define SDP_SERVICE_ATTRIBUTE_RESPONSE 0x05
#define SDP_UINT32 0x0A
/* The services there are */
#define SDP_HID_SERVICE 0x10000
#define SDP_OTHER_SERVICE 0x10001

/* Whatever is looked for, the HID service is what there is */
static void answer_service_search(wiimote_device_t *device, uint16_t cid, const uint8_t *data)
{
   static const uint8_t found[] = {
      0x00, 0x09,             /* the size of the rest */
      0x00, 0x01,             /* records in all */
      0x00, 0x01,             /* and of them here */
      0x00, 0x01, 0x00, 0x00, /* SDP_HID_SERVICE */
      0x00                    /* nothing follows */
   };
   uint8_t id[2];
   uint8_t *packet;

   memcpy(id, data + 1, sizeof(id));
   packet = new_packet(device, cid, 3 + sizeof(found));
   if (packet)
   {
      packet[0] = SDP_SERVICE_SEARCH_RESPONSE;
      memcpy(packet + 1, id, sizeof(id));
      memcpy(packet + 3, found, sizeof(found));
      bluetooth_emu_send_packet(device->host);
   }
}

static void alert_unknown(const char *what, uint32_t value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Wii Remote service discovery: unknown %s %x", what, (unsigned)value);
}

/* The part of a service's attributes that starts where the last one ended; which of them are asked
 * for makes no difference */
static void answer_attributes(wiimote_device_t *device, uint16_t cid, const uint8_t *data,
      uint32_t size)
{
   static const struct
   {
      const uint8_t *data;
      uint32_t size;
      uint32_t service;
      uint32_t start;
   } parts[] = {
      {hid_service_000, sizeof(hid_service_000), SDP_HID_SERVICE, 0x000},
      {hid_service_076, sizeof(hid_service_076), SDP_HID_SERVICE, 0x076},
      {hid_service_0ec, sizeof(hid_service_0ec), SDP_HID_SERVICE, 0x0ec},
      {hid_service_162, sizeof(hid_service_162), SDP_HID_SERVICE, 0x162},
      {other_service, sizeof(other_service), SDP_OTHER_SERVICE, 0x000}
   };
   uint32_t offset     = 11; /* of the list of attributes, after the most bytes there can be */
   uint32_t start      = 0;
   uint32_t service;
   uint32_t i;
   uint8_t id[2];

   if (size < offset + 6)
   {
      alert_unknown("request of size", size);
      return;
   }
   memcpy(id, data + 1, sizeof(id));
   service = common_read_be32(data + 5);
   /* a sequence of a range of them, or a single one */
   offset += data[offset + 2] == SDP_UINT32 ? 7 : 5;

   if (offset + 3 <= size && data[offset] == 0x02)
      start = common_read_be16(data + offset + 1);
   else if (offset >= size || data[offset] != 0x00)
      alert_unknown("continuation", offset < size ? data[offset] : 0);

   for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
   {
      if (parts[i].service == service && parts[i].start == start)
      {
         uint8_t *const packet = new_packet(device, cid, 3 + parts[i].size);
         if (packet)
         {
            packet[0] = SDP_SERVICE_ATTRIBUTE_RESPONSE;
            memcpy(packet + 1, id, sizeof(id));
            memcpy(packet + 3, parts[i].data, parts[i].size);
            bluetooth_emu_send_packet(device->host);
         }
         return;
      }
   }
   alert_unknown("service or continuation of", service);
}

static void receive_service_request(wiimote_device_t *device, uint16_t cid, const uint8_t *data,
      uint32_t size)
{
   if (size >= 3 && data[0] == SDP_SERVICE_SEARCH_REQUEST)
      answer_service_search(device, cid, data);
   else if (size >= 3 && data[0] == SDP_SERVICE_ATTRIBUTE_REQUEST)
      answer_attributes(device, cid, data, size);
   else
      alert_unknown("command", size ? data[0] : 0);
}

/* A report to the remote, on either of its HID channels */
static void receive_report(wiimote_device_t *device, const wiimote_channel_t *channel,
      const uint8_t *data, uint32_t size)
{
   hid_source_t *const source = device->source;
   const uint8_t header       = size ? data[0] : 0;

   if (channel->psm == L2CAP_PSM_HID_CNTL && header == HID_HEADER(HID_TYPE_SET_REPORT,
            HID_PARAM_OUTPUT))
   {
      /* Only the first remotes take reports on this channel. No commercial title uses it but some
       * homebrew does. Whether the reply is on this one or the other is not known. */
      uint8_t *const packet = new_packet(device, channel->remote_cid, 1);
      if (packet)
      {
         packet[0] = HID_HEADER(HID_TYPE_HANDSHAKE, HID_HANDSHAKE_SUCCESS);
         bluetooth_emu_send_packet(device->host);
      }
   }
   else if (channel->psm != L2CAP_PSM_HID_INTR || header != HID_HEADER(HID_TYPE_DATA,
            HID_PARAM_OUTPUT))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Unknown HID header (%#x) on PSM %#x", (unsigned)header, (unsigned)channel->psm);
      return;
   }

   if (source)
      source->ops->output(source, data + 1, size - 1);
}

void wiimote_device_receive(wiimote_device_t *device, const uint8_t *data, uint32_t size)
{
   const wiimote_channel_t *channel;
   l2cap_hdr_t header;

   if (size < sizeof(header))
      return;
   header = *(const l2cap_hdr_t*)data;
   data  += sizeof(header);
   size  -= (uint32_t)sizeof(header);
   if (header.length != size)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Faulty packet. It is dropped.");
      return;
   }

   if (header.dcid == L2CAP_SIGNAL_CID)
   {
      receive_commands(device, data, size);
      return;
   }

   channel = find_channel(device, header.dcid);
   if (!channel)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "L2CAP: a packet to unknown channel %u", (unsigned)header.dcid);
      return;
   }

   switch (channel->psm)
   {
      case L2CAP_PSM_SDP:
         receive_service_request(device, header.dcid, data, size);
         break;
      case L2CAP_PSM_HID_CNTL:
      case L2CAP_PSM_HID_INTR:
         receive_report(device, channel, data, size);
         break;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Channel %#x has unknown PSM %x", (unsigned)header.dcid, (unsigned)channel->psm);
         break;
   }
}

/* ---- Its connection */

bool wiimote_device_connect(wiimote_device_t *device)
{
   if (!wiimote_device_is_connectable(device))
      return false;
   wiimote_device_tell(device, "connected from emulated software");
   set_baseband(device, BASEBAND_CONNECTED);
   return true;
}

bool wiimote_device_accept(wiimote_device_t *device)
{
   if (!wiimote_device_is_connectable(device))
      return false;
   set_baseband(device, BASEBAND_CONNECTED);
   /* it is the one that wanted to connect, and so the one that opens the channels */
   device->hid = HID_LINKING;
   return true;
}

/* The reason that comes with it is always 0x13, that the user ended the connection */
void wiimote_device_disconnect(wiimote_device_t *device)
{
   wiimote_device_tell(device, "disconnected by emulated software");
   reset(device);
}

/* Whether the channel is ready, which is opened when it is not there */
static bool link_channel(wiimote_device_t *device, uint16_t psm)
{
   const wiimote_channel_t *const channel = find_channel_for(device, psm);
   if (channel)
      return is_channel_complete(channel);
   send_connection_request(device, psm);
   return false;
}

void wiimote_device_update(wiimote_device_t *device)
{
   uint32_t i;

   if (device->baseband == BASEBAND_REQUEST_CONNECTION
         && bluetooth_emu_request_connection(device->host, device))
      set_baseband(device, BASEBAND_INACTIVE);

   if (!is_connected(device))
      return;

   for (i = 0; i < device->num_channels; i++)
   {
      wiimote_channel_t *const channel = &device->channels[i].channel;
      if (channel->remote_cid != L2CAP_NULL_CID && channel->state == CHANNEL_INACTIVE)
      {
         channel->state = CHANNEL_CONFIGURING;
         send_configuration_request(device, channel->remote_cid);
      }
   }

   /* the control channel comes before the other */
   if (device->hid == HID_LINKING && link_channel(device, L2CAP_PSM_HID_CNTL)
         && link_channel(device, L2CAP_PSM_HID_INTR))
      device->hid = HID_INACTIVE;
}

wiimote_update_t wiimote_device_prepare_input(wiimote_device_t *device)
{
   hid_source_t *const source = device->source;
   const wiimote_channel_t *channel;

   if (device->request_delay)
      device->request_delay--;

   if (!source)
      return WIIMOTE_UPDATE_NONE;

   if (device->baseband == BASEBAND_INACTIVE)
      return !device->request_delay && source->ops->is_button_held(source) ?
            WIIMOTE_UPDATE_CONNECT : WIIMOTE_UPDATE_NONE;

   channel = find_channel_for(device, L2CAP_PSM_HID_INTR);
   if (!channel || !is_channel_complete(channel))
      return WIIMOTE_UPDATE_NONE;
   source->ops->prepare(source, (kernel_of(device)->ipc->gpio_out & WII_GPIO_SENSOR_BAR) != 0);
   return WIIMOTE_UPDATE_REPORT;
}

void wiimote_device_update_input(wiimote_device_t *device, wiimote_update_t update)
{
   if (update == WIIMOTE_UPDATE_CONNECT)
      connect_it(device);
   else if (update == WIIMOTE_UPDATE_REPORT)
      device->source->ops->update(device->source);
}
