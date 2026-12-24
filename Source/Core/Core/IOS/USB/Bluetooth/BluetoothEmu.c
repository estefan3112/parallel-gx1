/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Bluetooth/BluetoothEmu.h"

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RetroDeque.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/USB/Bluetooth/BTInfo.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"
#include "Core/IOS/USB/UsbTransfer.h"
#include "Core/SysConf.h"
#include "Core/WiiNand.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#define DEVICE_NAME "/dev/usb/oh1/57e/305"

/* Four Wii Remotes and the balance board */
#define NUM_REMOTES 5
#define UPDATES_PER_SECOND 200
/* Past this many a packet is dropped */
#define MAX_PACKETS 100
/* The most an event has after its header */
#define MAX_EVENT 255

/* Savestates have these two structs as they are */

/* An event for which the title gave no buffer yet */
typedef struct queued_event
{
   uint8_t data[1024]; /* with its header */
   uint32_t size;
   uint16_t handle; /* of the connection it is about, or 0; not used */
   uint16_t padding;
} queued_event_t;

/* The same for an ACL packet */
typedef struct queued_packet
{
   uint8_t data[BLUETOOTH_MAX_PACKET];
   uint8_t padding;
   uint16_t size;
   uint16_t handle;
} queued_packet_t;

typedef char event_size_check[sizeof(queued_event_t) == 1032 ? 1 : -1];
typedef char packet_size_check[sizeof(queued_packet_t) == 344 ? 1 : -1];

RETRO_DEQUE_DEFINE(event_queue, queued_event_t);
RETRO_DEQUE_DEFINE(packet_queue, queued_packet_t);

struct bluetooth_emu
{
   ios_device_t base;
   wiimote_device_t remotes[NUM_REMOTES];
   bdaddr_t bdaddr;
   uint8_t scan_enable; /* HCI_*_SCAN_ENABLE */

   /* The buffers the title gave to fill, and these or NULL when there is none */
   usb_transfer_t event_transfer;
   usb_transfer_t packet_transfer;
   usb_transfer_t *event_buffer;
   usb_transfer_t *packet_buffer;

   event_queue_t events;
   packet_queue_t packets;

   /* What is being written, between new_event and send_event and the like: its size when that goes
    * straight to the title's buffer, 0 for the queue */
   uint32_t direct_event;
   uint32_t direct_packet;
   /* For an event when the title's buffer is not in memory */
   uint8_t nowhere[sizeof(hci_event_hdr_t) + MAX_EVENT];

   uint32_t packet_counts[NUM_REMOTES]; /* from the title, that it is still to be told of */
   uint64_t last_update;
};

/* What the console's settings have of the remotes */
#define NUM_REGISTERED 10
#define BDADDR_SIZE BLUETOOTH_BDADDR_SIZE
#pragma pack(push, 1)
typedef struct known_remote
{
   uint8_t bdaddr[BDADDR_SIZE]; /* backwards */
   char name[0x40];
} known_remote_t;

typedef struct known_remotes
{
   uint8_t num_registered;
   known_remote_t registered[NUM_REGISTERED];
   known_remote_t active[NUM_REMOTES];
   known_remote_t unknown;
} known_remotes_t;
#pragma pack(pop)

/* The software has a remote by its address and by the handle of its connection. Neither changes
 * here, and both end in its slot. */
static uint16_t handle_of(const bdaddr_t bdaddr)
{
   return (uint16_t)(0x100 + bdaddr[BDADDR_SIZE - 1]);
}

static wiimote_device_t *remote_by_address(bluetooth_emu_t *device, const bdaddr_t bdaddr)
{
   const unsigned index = bdaddr[BDADDR_SIZE - 1];
   if (index < NUM_REMOTES && !memcmp(device->remotes[index].bdaddr, bdaddr, BDADDR_SIZE))
      return &device->remotes[index];
   return NULL;
}

static wiimote_device_t *remote_by_handle(bluetooth_emu_t *device, uint16_t handle)
{
   const unsigned index = handle & 0xff;
   if (index < NUM_REMOTES)
      return &device->remotes[index];
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Can't find Wii Remote by connection handle %02x", (unsigned)handle);
   return NULL;
}

ios_kernel_t *bluetooth_emu_kernel(const bluetooth_emu_t *device)
{
   return device->base.kernel;
}

/* ---- What the title is sent */

static void reply(bluetooth_emu_t *device, usb_transfer_t **buffer, int32_t value)
{
   ios_kernel_reply(device->base.kernel, &(*buffer)->request, value);
   *buffer = NULL;
}

/* The next place in the queue */
static queued_event_t *queue_event(event_queue_t *events)
{
   queued_event_t *event;
   if (event_queue_full(events) && !event_queue_reserve(events, event_queue_limit(events) * 2))
      return NULL;
   event = event_queue_at(events, event_queue_count(events));
   memset(event, 0, sizeof(*event));
   events->count++;
   return event;
}

/* Where to write an event, size bytes after its header, all of them zeroes. send_event has to
 * follow. */
static void *new_event(bluetooth_emu_t *device, uint8_t code, uint32_t size)
{
   const uint32_t whole   = (uint32_t)sizeof(hci_event_hdr_t) + size;
   queued_event_t *queued = NULL;
   uint8_t *data          = NULL;
   hci_event_hdr_t *header;

   device->direct_event = 0;
   if (device->event_buffer && event_queue_empty(&device->events))
   {
      device->direct_event = whole;
      data = mem_get_pointer_for_range(device->base.kernel->memory,
            device->event_buffer->address, whole);
   }
   else if ((queued = queue_event(&device->events)))
   {
      queued->size = whole;
      data         = queued->data;
   }
   if (!data)
      data = device->nowhere;

   header         = (hci_event_hdr_t*)data;
   header->event  = code;
   header->length = (uint8_t)size;
   memset(header + 1, 0, size);
   return header + 1;
}

static void send_first_event(bluetooth_emu_t *device)
{
   const queued_event_t *const event = event_queue_front(&device->events);
   usb_transfer_fill(device->event_buffer, event->data, event->size);
   reply(device, &device->event_buffer, (int32_t)event->size);
   event_queue_pop_front(&device->events);
}

static void send_event(bluetooth_emu_t *device)
{
   if (device->direct_event)
      reply(device, &device->event_buffer, (int32_t)device->direct_event);
   else if (device->event_buffer && !event_queue_empty(&device->events))
      send_first_event(device);
}

/* The title's packet buffer with a header for size bytes, whose place it returns. NULL when it is
 * not in memory, which the title is told. */
static uint8_t *fill_packet_buffer(bluetooth_emu_t *device, uint16_t handle, uint32_t size)
{
   hci_acldata_hdr_t *const header = (hci_acldata_hdr_t*)mem_get_pointer_for_range(
         device->base.kernel->memory, device->packet_buffer->address, sizeof(*header) + size);
   if (!header)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "ACL endpoint buffer at %#010x is not in emulated memory",
            (unsigned)device->packet_buffer->address);
      reply(device, &device->packet_buffer, IPC_EINVAL);
      return NULL;
   }
   header->con_handle = HCI_MK_CON_HANDLE(handle, HCI_PACKET_START, HCI_POINT2POINT);
   header->length     = (uint16_t)size;
   return (uint8_t*)(header + 1);
}

/* Whether a packet can go to the title now: events go first */
static bool can_send_packet(const bluetooth_emu_t *device)
{
   return device->packet_buffer && !device->event_buffer && event_queue_empty(&device->events);
}

uint8_t *bluetooth_emu_new_packet(bluetooth_emu_t *device, const bdaddr_t source, uint32_t size)
{
   queued_packet_t *packet;

   device->direct_packet = 0;
   if (size > BLUETOOTH_MAX_PACKET)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "An ACL packet of %u bytes is dropped", (unsigned)size);
      return NULL;
   }

   if (can_send_packet(device) && packet_queue_empty(&device->packets))
   {
      device->direct_packet = (uint32_t)sizeof(hci_acldata_hdr_t) + size;
      return fill_packet_buffer(device, handle_of(source), size);
   }

   if (packet_queue_full(&device->packets))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "ACL queue size reached %d - current packet will be dropped!", MAX_PACKETS);
      return NULL;
   }
   packet = packet_queue_at(&device->packets, packet_queue_count(&device->packets));
   memset(packet, 0, sizeof(*packet));
   packet->size   = (uint16_t)size;
   packet->handle = handle_of(source);
   device->packets.count++;
   return packet->data;
}

static void send_first_packet(bluetooth_emu_t *device)
{
   const queued_packet_t *const packet = packet_queue_front(&device->packets);
   uint8_t *const data                 = fill_packet_buffer(device, packet->handle, packet->size);
   if (data)
   {
      memcpy(data, packet->data, packet->size);
      reply(device, &device->packet_buffer,
            (int32_t)(sizeof(hci_acldata_hdr_t) + packet->size));
   }
   packet_queue_pop_front(&device->packets);
}

void bluetooth_emu_send_packet(bluetooth_emu_t *device)
{
   if (device->direct_packet)
      reply(device, &device->packet_buffer, (int32_t)device->direct_packet);
   else if (can_send_packet(device))
      send_first_packet(device);
}

/* ---- The events */

/* The command is done, with what it returns, size bytes, for the caller to write */
static void *new_return(bluetooth_emu_t *device, uint16_t opcode, uint32_t size)
{
   hci_command_compl_ep *const event = (hci_command_compl_ep*)new_event(device,
         HCI_EVENT_COMMAND_COMPL, (uint32_t)sizeof(*event) + size);
   event->num_cmd_pkts = 1;
   event->opcode       = opcode;
   return event + 1;
}

/* The command is taken, and what comes of it follows in another event */
static void send_taken(bluetooth_emu_t *device, uint16_t opcode)
{
   hci_command_status_ep *const event = (hci_command_status_ep*)new_event(device,
         HCI_EVENT_COMMAND_STATUS, sizeof(*event));
   event->num_cmd_pkts = 1;
   event->opcode       = opcode;
   send_event(device);
}

/* Status 8 is a connection timeout, for a remote that does not take it */
static void send_connected(bluetooth_emu_t *device, const bdaddr_t bdaddr, bool is_connected)
{
   hci_con_compl_ep *const event = (hci_con_compl_ep*)new_event(device, HCI_EVENT_CON_COMPL,
         sizeof(*event));
   event->status          = is_connected ? 0x00 : 0x08;
   event->con_handle      = handle_of(bdaddr);
   memcpy(event->bdaddr, bdaddr, BDADDR_SIZE);
   event->link_type       = HCI_LINK_ACL;
   event->encryption_mode = HCI_ENCRYPTION_MODE_NONE;
   send_event(device);
}

static void send_disconnected(bluetooth_emu_t *device, uint16_t handle, uint8_t reason)
{
   if (remote_by_handle(device, handle))
   {
      hci_discon_compl_ep *const event = (hci_discon_compl_ep*)new_event(device,
            HCI_EVENT_DISCON_COMPL, sizeof(*event));
      event->con_handle = handle;
      event->reason     = reason;
      send_event(device);
   }
}

bool bluetooth_emu_request_connection(bluetooth_emu_t *device,
      const struct wiimote_device *remote)
{
   hci_con_req_ep *event;

   if (!(device->scan_enable & HCI_PAGE_SCAN_ENABLE))
      return false;
   event = (hci_con_req_ep*)new_event(device, HCI_EVENT_CON_REQ, sizeof(*event));
   memcpy(event->bdaddr, remote->bdaddr, BDADDR_SIZE);
   memcpy(event->uclass, remote->uclass, HCI_CLASS_SIZE);
   event->link_type = HCI_LINK_ACL;
   send_event(device);
   return true;
}

void bluetooth_emu_drop_connection(bluetooth_emu_t *device, const struct wiimote_device *remote)
{
   /* 0x13: the user ended the connection */
   send_disconnected(device, handle_of(remote->bdaddr), 0x13);
}

/* How many of the title's packets went out on each connection since it was last told */
static void send_packet_counts(bluetooth_emu_t *device)
{
   hci_num_compl_pkts_ep *event;
   hci_num_compl_pkts_info *info;
   uint32_t total = 0;
   unsigned i;

   for (i = 0; i < NUM_REMOTES; i++)
      total += device->packet_counts[i];
   if (!total)
      return;

   event = (hci_num_compl_pkts_ep*)new_event(device, HCI_EVENT_NUM_COMPL_PKTS,
         sizeof(*event) + NUM_REMOTES * sizeof(*info));
   info  = (hci_num_compl_pkts_info*)(event + 1);
   event->num_con_handles = NUM_REMOTES;
   for (i = 0; i < NUM_REMOTES; i++)
   {
      info[i].con_handle       = handle_of(device->remotes[i].bdaddr);
      info[i].compl_pkts       = (uint16_t)device->packet_counts[i];
      device->packet_counts[i] = 0;
   }
   send_event(device);
}

/* ---- The commands. Each is given its parameters, in emulated memory, where an event can be
 * written over them: those that are used after the first event are copied. */

typedef struct command
{
   uint16_t opcode;
   uint8_t size; /* of its parameters */
   /* NULL for those that need nothing but a reply that says so */
   void (*run)(bluetooth_emu_t *device, uint16_t opcode, const void *params);
   const char *name;
} command_t;

/* Only the first remote that can be found: the Wii has its users press 1+2 in the order they are to
 * play in, and if all of them answered they could end up in the wrong slots. More inquiries take
 * the others in order. */
static void run_inquiry(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const wiimote_device_t *remote = NULL;
   uint8_t *complete;
   unsigned i;

   (void)params;
   send_taken(device, opcode);

   for (i = 0; i < NUM_REMOTES && !remote; i++)
   {
      if (wiimote_device_is_connectable(&device->remotes[i]))
         remote = &device->remotes[i];
   }
   if (remote)
   {
      hci_inquiry_response *response;
      hci_inquiry_result_ep *const event = (hci_inquiry_result_ep*)new_event(device,
            HCI_EVENT_INQUIRY_RESULT, sizeof(*event) + sizeof(*response));
      response = (hci_inquiry_response*)(event + 1);
      event->num_responses         = 1;
      memcpy(response->bdaddr, remote->bdaddr, BDADDR_SIZE);
      response->page_scan_rep_mode = HCI_SCAN_REP_MODE1;
      memcpy(response->uclass, remote->uclass, HCI_CLASS_SIZE);
      response->clock_offset       = 0x3818;
      send_event(device);
   }

   /* the status, and how many responses there were */
   complete    = (uint8_t*)new_event(device, HCI_EVENT_INQUIRY_COMPL, 2);
   complete[1] = remote ? 1 : 0;
   send_event(device);
}

static void run_create_connection(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   wiimote_device_t *remote;
   bdaddr_t bdaddr;

   memcpy(bdaddr, ((const hci_create_con_cp*)params)->bdaddr, BDADDR_SIZE);
   send_taken(device, opcode);
   remote = remote_by_address(device, bdaddr);
   send_connected(device, bdaddr, remote && wiimote_device_connect(remote));
}

static void run_accept_connection(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const uint8_t role = ((const hci_accept_con_cp*)params)->role;
   wiimote_device_t *remote;
   bdaddr_t bdaddr;
   bool is_accepted;

   memcpy(bdaddr, ((const hci_accept_con_cp*)params)->bdaddr, BDADDR_SIZE);
   send_taken(device, opcode);
   remote      = remote_by_address(device, bdaddr);
   is_accepted = remote && wiimote_device_accept(remote);
   if (is_accepted && role == HCI_ROLE_MASTER)
   {
      hci_role_change_ep *const event = (hci_role_change_ep*)new_event(device,
            HCI_EVENT_ROLE_CHANGE, sizeof(*event));
      memcpy(event->bdaddr, bdaddr, BDADDR_SIZE);
      event->role = HCI_ROLE_MASTER;
      send_event(device);
   }
   send_connected(device, bdaddr, is_accepted);
}

static void run_disconnect(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const hci_discon_cp disconnect = *(const hci_discon_cp*)params;
   wiimote_device_t *remote;

   send_taken(device, opcode);
   send_disconnected(device, disconnect.con_handle, disconnect.reason);
   remote = remote_by_handle(device, disconnect.con_handle);
   if (remote)
      wiimote_device_disconnect(remote);
}

/* HCI_CMD_LINK_KEY_REP and HCI_CMD_LINK_KEY_NEG_REP, which begin with the address and return it */
static void run_link_key_reply(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   hci_link_key_rep_rp *event;
   bdaddr_t bdaddr;

   memcpy(bdaddr, params, BDADDR_SIZE);
   event = (hci_link_key_rep_rp*)new_return(device, opcode, sizeof(*event));
   memcpy(event->bdaddr, bdaddr, BDADDR_SIZE);
   send_event(device);
}

static void run_change_packet_type(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const hci_change_con_pkt_type_cp change = *(const hci_change_con_pkt_type_cp*)params;

   send_taken(device, opcode);
   if (remote_by_handle(device, change.con_handle))
   {
      hci_con_pkt_type_changed_ep *const event = (hci_con_pkt_type_changed_ep*)new_event(device,
            HCI_EVENT_CON_PKT_TYPE_CHANGED, sizeof(*event));
      event->con_handle = change.con_handle;
      event->pkt_type   = change.pkt_type;
      send_event(device);
   }
}

static void run_authenticate(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const uint16_t handle = ((const hci_auth_req_cp*)params)->con_handle;

   send_taken(device, opcode);
   if (remote_by_handle(device, handle))
   {
      hci_auth_compl_ep *const event = (hci_auth_compl_ep*)new_event(device,
            HCI_EVENT_AUTH_COMPL, sizeof(*event));
      event->con_handle = handle;
      send_event(device);
   }
}

static void run_get_name(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const wiimote_device_t *remote;
   bdaddr_t bdaddr;

   memcpy(bdaddr, ((const hci_remote_name_req_cp*)params)->bdaddr, BDADDR_SIZE);
   send_taken(device, opcode);
   remote = remote_by_address(device, bdaddr);
   if (remote)
   {
      hci_remote_name_req_compl_ep *const event = (hci_remote_name_req_compl_ep*)new_event(device,
            HCI_EVENT_REMOTE_NAME_REQ_COMPL, sizeof(*event));
      memcpy(event->bdaddr, bdaddr, BDADDR_SIZE);
      memcpy(event->name, remote->name, strlen(remote->name));
      send_event(device);
   }
}

static void run_get_features(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const uint16_t handle = ((const hci_read_remote_features_cp*)params)->con_handle;
   const wiimote_device_t *remote;

   send_taken(device, opcode);
   remote = remote_by_handle(device, handle);
   if (remote)
   {
      hci_read_remote_features_compl_ep *const event = (hci_read_remote_features_compl_ep*)
            new_event(device, HCI_EVENT_READ_REMOTE_FEATURES_COMPL, sizeof(*event));
      event->con_handle = handle;
      memcpy(event->features, remote->features, HCI_FEATURES_SIZE);
      send_event(device);
   }
}

static void run_get_version(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const uint16_t handle = ((const hci_read_remote_ver_info_cp*)params)->con_handle;
   const wiimote_device_t *remote;

   send_taken(device, opcode);
   remote = remote_by_handle(device, handle);
   if (remote)
   {
      hci_read_remote_ver_info_compl_ep *const event = (hci_read_remote_ver_info_compl_ep*)
            new_event(device, HCI_EVENT_READ_REMOTE_VER_INFO_COMPL, sizeof(*event));
      event->con_handle     = handle;
      event->lmp_version    = remote->lmp_version;
      event->manufacturer   = 0x000F; /* Broadcom */
      event->lmp_subversion = remote->lmp_subversion;
      send_event(device);
   }
}

static void run_get_clock_offset(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const uint16_t handle = ((const hci_read_clock_offset_cp*)params)->con_handle;

   send_taken(device, opcode);
   if (remote_by_handle(device, handle))
   {
      hci_read_clock_offset_compl_ep *const event = (hci_read_clock_offset_compl_ep*)
            new_event(device, HCI_EVENT_READ_CLOCK_OFFSET_COMPL, sizeof(*event));
      event->con_handle   = handle;
      event->clock_offset = 0x3818;
      send_event(device);
   }
}

static void run_sniff_mode(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const hci_sniff_mode_cp sniff = *(const hci_sniff_mode_cp*)params;

   send_taken(device, opcode);
   if (remote_by_handle(device, sniff.con_handle))
   {
      hci_mode_change_ep *const event = (hci_mode_change_ep*)new_event(device,
            HCI_EVENT_MODE_CHANGE, sizeof(*event));
      event->con_handle = sniff.con_handle;
      event->unit_mode  = 0x02; /* sniff mode */
      event->interval   = sniff.max_interval;
      send_event(device);
   }
}

static void run_write_link_policy(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   (void)params;
   send_taken(device, opcode);
}

static void run_read_link_keys(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   const bool is_all  = ((const hci_read_stored_link_key_cp*)params)->read_all == 1;
   const unsigned num = is_all ? NUM_REMOTES : 0;
   hci_read_stored_link_key_rp *result;
   hci_return_link_keys_ep *event;
   hci_link_key_rep_cp *keys;
   unsigned i;

   if (!is_all)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "The link key of one device is asked for, not of all");

   event = (hci_return_link_keys_ep*)new_event(device, HCI_EVENT_RETURN_LINK_KEYS,
         (uint32_t)(sizeof(*event) + num * sizeof(*keys)));
   keys  = (hci_link_key_rep_cp*)(event + 1);
   event->num_keys = (uint8_t)num;
   for (i = 0; i < num; i++)
   {
      memcpy(keys[i].bdaddr, device->remotes[i].bdaddr, BDADDR_SIZE);
      memcpy(keys[i].key, device->remotes[i].link_key, HCI_KEY_SIZE);
   }
   send_event(device);

   result = (hci_read_stored_link_key_rp*)new_return(device, opcode, sizeof(*result));
   result->max_num_keys  = 255;
   result->num_keys_read = (uint16_t)num;
   send_event(device);
}

static void run_delete_link_key(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   if (!remote_by_address(device, ((const hci_delete_stored_link_key_cp*)params)->bdaddr))
      return;
   new_return(device, opcode, sizeof(hci_delete_stored_link_key_rp));
   send_event(device);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "The title deletes a link key. The security for linking has probably failed, which could "
         "be a problem with loading the SYSCONF.");
}

static void run_write_scan_enable(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   device->scan_enable = ((const hci_write_scan_enable_cp*)params)->scan_enable;
   new_return(device, opcode, sizeof(hci_write_scan_enable_rp));
   send_event(device);
}

static void run_write_supervision_timeout(bluetooth_emu_t *device, uint16_t opcode,
      const void *params)
{
   const uint16_t handle = ((const hci_write_link_supervision_timeout_cp*)params)->con_handle;
   hci_write_link_supervision_timeout_rp *const result =
         (hci_write_link_supervision_timeout_rp*)new_return(device, opcode, sizeof(*result));
   result->con_handle = handle;
   send_event(device);
}

static void run_read_version(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   hci_read_local_ver_rp *const result = (hci_read_local_ver_rp*)new_return(device, opcode,
         sizeof(*result));
   (void)params;
   result->hci_version    = HCI_SPEC_V20;
   result->hci_revision   = 0x40a7;
   result->lmp_version    = HCI_SPEC_V20;
   result->manufacturer   = 0x000F; /* Broadcom */
   result->lmp_subversion = 0x430e;
   send_event(device);
}

static void run_read_features(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   static const uint8_t features[HCI_FEATURES_SIZE] = {0xFF, 0xFF, 0x8D, 0xFE,
      0x9B, 0xF9, 0x00, 0x80};
   hci_read_local_features_rp *const result = (hci_read_local_features_rp*)new_return(device,
         opcode, sizeof(*result));
   (void)params;
   memcpy(result->features, features, sizeof(features));
   send_event(device);
}

static void run_read_buffer_size(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   hci_read_buffer_size_rp *const result = (hci_read_buffer_size_rp*)new_return(device, opcode,
         sizeof(*result));
   (void)params;
   result->max_acl_size = BLUETOOTH_MAX_PACKET;
   result->max_sco_size = BLUETOOTH_MAX_SCO_PACKET;
   result->num_acl_pkts = BLUETOOTH_NUM_PACKETS;
   result->num_sco_pkts = BLUETOOTH_NUM_SCO_PACKETS;
   send_event(device);
}

static void run_read_address(bluetooth_emu_t *device, uint16_t opcode, const void *params)
{
   hci_read_bdaddr_rp *const result = (hci_read_bdaddr_rp*)new_return(device, opcode,
         sizeof(*result));
   (void)params;
   memcpy(result->bdaddr, device->bdaddr, BDADDR_SIZE);
   send_event(device);
}

/* A filter is only ever set for what an inquiry finds, and a module need not have that. A reset
 * should end the connections, which this one does not. The inquiry mode is one with the signal's
 * strength, which this one's results do not have. The last two, of the vendor's, patch the module's
 * firmware. */
static const command_t commands[] = {
   {HCI_CMD_INQUIRY, 0, run_inquiry, "Inquiry"},
   {HCI_CMD_INQUIRY_CANCEL, 0, NULL, "Inquiry Cancel"},
   {HCI_CMD_CREATE_CON, sizeof(hci_create_con_cp), run_create_connection, "Create Connection"},
   {HCI_CMD_DISCONNECT, sizeof(hci_discon_cp), run_disconnect, "Disconnect"},
   {HCI_CMD_ACCEPT_CON, sizeof(hci_accept_con_cp), run_accept_connection, "Accept Connection"},
   {HCI_CMD_LINK_KEY_REP, BDADDR_SIZE, run_link_key_reply, "Link Key Request Reply"},
   {HCI_CMD_LINK_KEY_NEG_REP, BDADDR_SIZE, run_link_key_reply,
      "Link Key Request Negative Reply"},
   {HCI_CMD_CHANGE_CON_PACKET_TYPE, sizeof(hci_change_con_pkt_type_cp), run_change_packet_type,
      "Change Connection Packet Type"},
   {HCI_CMD_AUTH_REQ, sizeof(hci_auth_req_cp), run_authenticate, "Authentication Requested"},
   {HCI_CMD_REMOTE_NAME_REQ, sizeof(hci_remote_name_req_cp), run_get_name,
      "Remote Name Request"},
   {HCI_CMD_READ_REMOTE_FEATURES, sizeof(hci_read_remote_features_cp), run_get_features,
      "Read Remote Supported Features"},
   {HCI_CMD_READ_REMOTE_VER_INFO, sizeof(hci_read_remote_ver_info_cp), run_get_version,
      "Read Remote Version Information"},
   {HCI_CMD_READ_CLOCK_OFFSET, sizeof(hci_read_clock_offset_cp), run_get_clock_offset,
      "Read Clock Offset"},
   {HCI_CMD_SNIFF_MODE, sizeof(hci_sniff_mode_cp), run_sniff_mode, "Sniff Mode"},
   {HCI_CMD_WRITE_LINK_POLICY_SETTINGS, 0, run_write_link_policy, "Write Link Policy Settings"},
   {HCI_CMD_RESET, 0, NULL, "Reset"},
   {HCI_CMD_SET_EVENT_FILTER, 0, NULL, "Set Event Filter"},
   {HCI_CMD_WRITE_PIN_TYPE, 0, NULL, "Write PIN Type"},
   {HCI_CMD_READ_STORED_LINK_KEY, sizeof(hci_read_stored_link_key_cp), run_read_link_keys,
      "Read Stored Link Key"},
   {HCI_CMD_DELETE_STORED_LINK_KEY, sizeof(hci_delete_stored_link_key_cp), run_delete_link_key,
      "Delete Stored Link Key"},
   {HCI_CMD_WRITE_LOCAL_NAME, 0, NULL, "Write Local Name"},
   {HCI_CMD_WRITE_PAGE_TIMEOUT, 0, NULL, "Write Page Timeout"},
   {HCI_CMD_WRITE_SCAN_ENABLE, sizeof(hci_write_scan_enable_cp), run_write_scan_enable,
      "Write Scan Enable"},
   {HCI_CMD_WRITE_UNIT_CLASS, 0, NULL, "Write Class of Device"},
   {HCI_CMD_HOST_BUFFER_SIZE, 0, NULL, "Host Buffer Size"},
   {HCI_CMD_WRITE_LINK_SUPERVISION_TIMEOUT, sizeof(hci_write_link_supervision_timeout_cp),
      run_write_supervision_timeout, "Write Link Supervision Timeout"},
   {HCI_CMD_WRITE_INQUIRY_SCAN_TYPE, 0, NULL, "Write Inquiry Scan Type"},
   {HCI_CMD_WRITE_INQUIRY_MODE, 0, NULL, "Write Inquiry Mode"},
   {HCI_CMD_WRITE_PAGE_SCAN_TYPE, 0, NULL, "Write Page Scan Type"},
   {HCI_CMD_READ_LOCAL_VER, 0, run_read_version, "Read Local Version Information"},
   {HCI_CMD_READ_LOCAL_FEATURES, 0, run_read_features, "Read Local Supported Features"},
   {HCI_CMD_READ_BUFFER_SIZE, 0, run_read_buffer_size, "Read Buffer Size"},
   {HCI_CMD_READ_BDADDR, 0, run_read_address, "Read BD_ADDR"},
   {0xFC4C, 0, NULL, "Write Patch"},
   {0xFC4F, 0, NULL, "Launch Patch"}
};

static void run_command(bluetooth_emu_t *device, const usb_transfer_t *transfer)
{
   const memory_manager_t *const memory = device->base.kernel->memory;
   const hci_cmd_hdr_t *const header    = (const hci_cmd_hdr_t*)mem_get_pointer_for_range(memory,
         transfer->address, sizeof(*header));
   const command_t *command             = NULL;
   uint16_t opcode;
   unsigned i;

   if (!header)
      return;
   opcode = header->opcode;
   for (i = 0; i < ARRAY_SIZE(commands) && !command; i++)
   {
      if (commands[i].opcode == opcode)
         command = &commands[i];
   }

   common_log(command ? COMMON_LOG_LINFO : COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__,
         __LINE__, "HCI command %#06x, %u bytes: %s", (unsigned)opcode, (unsigned)header->length,
         command ? command->name : "not known, and said to be done");

   if (!command)
      new_return(device, opcode, 0);
   else if (!command->run)
      new_return(device, opcode, sizeof(hci_status_rp));
   else
   {
      if (mem_get_pointer_for_range(memory, transfer->address, sizeof(*header) + command->size))
         command->run(device, opcode, header + 1);
      return;
   }
   send_event(device);
}

/* A packet from the title */
static void receive_packet(bluetooth_emu_t *device, const usb_transfer_t *transfer)
{
   const memory_manager_t *const memory  = device->base.kernel->memory;
   const hci_acldata_hdr_t *const header = (const hci_acldata_hdr_t*)mem_get_pointer_for_range(
         memory, transfer->address, sizeof(*header));
   const uint8_t *const data             = !header ? NULL : mem_get_pointer_for_range(memory,
         transfer->address + (uint32_t)sizeof(*header), header->length);
   wiimote_device_t *remote;

   if (!data)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "ACL packet at %#010x is not in emulated memory", (unsigned)transfer->address);
      return;
   }
   remote = remote_by_handle(device, HCI_CON_HANDLE(header->con_handle));
   if (remote)
   {
      device->packet_counts[remote->index]++;
      wiimote_device_receive(remote, data, header->length);
   }
}

/* ---- The device */

static ios_reply_t bluetooth_ioctlv(ios_device_t *base, const ios_ioctlv_request_t *request)
{
   bluetooth_emu_t *const device = (bluetooth_emu_t*)base;
   usb_transfer_t transfer;

   switch (request->request)
   {
      case USB_V0_CONTROL:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         run_command(device, &transfer);
         ios_kernel_reply(base->kernel, &transfer.request, (int32_t)transfer.length);
         return ios_reply_none();

      case USB_V0_BULK:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         if (transfer.endpoint == BLUETOOTH_PACKETS_IN)
         {
            device->packet_transfer = transfer;
            device->packet_buffer   = &device->packet_transfer;
            return ios_reply_none();
         }
         if (transfer.endpoint == BLUETOOTH_PACKETS_OUT)
            receive_packet(device, &transfer);
         break;

      case USB_V0_INTERRUPT:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         if (transfer.endpoint == BLUETOOTH_EVENTS_IN)
         {
            device->event_transfer = transfer;
            device->event_buffer   = &device->event_transfer;
            return ios_reply_none();
         }
         break;

      default:
         ios_ioctlv_dump_unknown(request, base->kernel->memory, base->name,
               COMMON_LOG_IOS_WIIMOTE, COMMON_LOG_LERROR);
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t bluetooth_close(ios_device_t *base, uint32_t fd)
{
   bluetooth_emu_t *const device = (bluetooth_emu_t*)base;
   (void)fd;
   device->scan_enable   = 0;
   device->last_update   = 0;
   memset(device->packet_counts, 0, sizeof(device->packet_counts));
   device->event_buffer  = NULL;
   device->packet_buffer = NULL;
   return ios_device_close(base);
}

static void bluetooth_update(ios_device_t *base)
{
   bluetooth_emu_t *const device     = (bluetooth_emu_t*)base;
   const ios_kernel_t *const kernel  = base->kernel;
   const uint64_t now                = ct_ticks(kernel->timing);
   const uint64_t interval           = st_ticks_per_second(core_system_timers(kernel->system))
         / UPDATES_PER_SECOND;
   unsigned i;

   if (device->event_buffer && !event_queue_empty(&device->events))
      send_first_event(device);
   if (device->packet_buffer && !packet_queue_empty(&device->packets)
         && event_queue_empty(&device->events))
      send_first_packet(device);

   for (i = 0; i < NUM_REMOTES; i++)
      wiimote_device_update(&device->remotes[i]);

   if (now - device->last_update > interval)
   {
      wiimote_update_t updates[NUM_REMOTES];

      ciface_update_input();
      for (i = 0; i < NUM_REMOTES; i++)
         updates[i] = wiimote_device_prepare_input(&device->remotes[i]);
      for (i = 0; i < NUM_REMOTES; i++)
         wiimote_device_update_input(&device->remotes[i], updates[i]);
      device->last_update = now;
   }

   send_packet_counts(device);
}

/* A buffer of the title's as the address of its request, 0 for none */
static void do_buffer(bluetooth_emu_t *device, struct pointer_wrap *p, usb_transfer_t *transfer,
      usb_transfer_t **buffer)
{
   uint32_t address = *buffer ? (*buffer)->request.address : 0;
   POINTER_WRAP_DO(p, address);
   if (!pointer_wrap_is_read(p))
      return;
   *buffer = NULL;
   if (address)
   {
      ios_ioctlv_request_t request;
      ios_read_ioctlv_request(&request, device->base.kernel->memory, address);
      usb_transfer_init_v0(transfer, device->base.kernel, &request);
      *buffer = transfer;
   }
}

static void bluetooth_do_state(ios_device_t *base, struct pointer_wrap *p)
{
   bluetooth_emu_t *const device = (bluetooth_emu_t*)base;
   bool is_passed_through        = false;
   size_t i;

   pointer_wrap_do_bool(p, &is_passed_through);
   if (is_passed_through && pointer_wrap_is_read(p))
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "State needs Bluetooth passthrough to be enabled. Aborting load.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }

   ios_device_do_state(base, p);
   POINTER_WRAP_DO(p, device->bdaddr);
   do_buffer(device, p, &device->event_transfer, &device->event_buffer);
   do_buffer(device, p, &device->packet_transfer, &device->packet_buffer);
   POINTER_WRAP_DO(p, device->last_update);
   POINTER_WRAP_DO(p, device->packet_counts);
   POINTER_WRAP_DO(p, device->scan_enable);
   DO_RETRO_DEQUE(p, event_queue, &device->events);
   DO_RETRO_DEQUE(p, packet_queue, &device->packets);
   for (i = 0; i < event_queue_count(&device->events); i++)
   {
      queued_event_t *const event = event_queue_at(&device->events, i);
      event->size = MIN(event->size, (uint32_t)sizeof(event->data));
   }
   for (i = 0; i < packet_queue_count(&device->packets); i++)
   {
      queued_packet_t *const packet = packet_queue_at(&device->packets, i);
      packet->size = MIN(packet->size, BLUETOOTH_MAX_PACKET);
   }

   for (i = 0; i < NUM_REMOTES; i++)
      wiimote_device_do_state(&device->remotes[i], p);
}

static void bluetooth_destroy(ios_device_t *base)
{
   bluetooth_emu_t *const device = (bluetooth_emu_t*)base;
   event_queue_free(&device->events);
   packet_queue_free(&device->packets);
   free(device);
}

static const ios_device_ops_t bluetooth_ops = {
   bluetooth_destroy,
   bluetooth_do_state,
   NULL, /* open */
   bluetooth_close,
   NULL, /* read */
   NULL, /* write */
   NULL, /* seek */
   NULL, /* ioctl */
   bluetooth_ioctlv,
   bluetooth_update,
   false
};

/* Writes the remotes into the console's settings, where titles have them and their order from. A
 * backup is made of those that were there. */
static void register_remotes(const bluetooth_emu_t *device)
{
   nand_fs_t *const nand = device->base.kernel->nand;
   sysconf_entry_t *section;
   sysconf_t conf;
   bool is_saved = false;

   wii_nand_load_sysconf(nand, &conf);
   bt_info_back_up(&conf);

   section = sysconf_find_or_add(&conf, "BT.DINF", SYSCONF_ENTRY_BIG_ARRAY);
   if (section && sysconf_entry_resize(section, sizeof(known_remotes_t)))
   {
      known_remotes_t *const known = (known_remotes_t*)section->bytes;
      unsigned i, j;

      memset(known, 0, sizeof(*known));
      known->num_registered = NUM_REMOTES;
      for (i = 0; i < NUM_REMOTES; i++)
      {
         const wiimote_device_t *const remote = &device->remotes[i];
         for (j = 0; j < BDADDR_SIZE; j++)
            known->active[i].bdaddr[j] = remote->bdaddr[BDADDR_SIZE - 1 - j];
         memcpy(known->active[i].name, remote->name, strlen(remote->name));
         known->registered[i] = known->active[i];
      }
      is_saved = wii_nand_save_sysconf(nand, &conf);
   }
   if (!is_saved)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Failed to write BT.DINF to SYSCONF");
   sysconf_free(&conf);
}

ios_device_t *ios_bluetooth_emu_device_new(ios_kernel_t *kernel)
{
   static const bdaddr_t module = {0x11, 0x02, 0x19, 0x79, 0x00, 0xff};
   bluetooth_emu_t *const device = (bluetooth_emu_t*)calloc(1, sizeof(*device));
   uint8_t i;

   if (!device)
      return NULL;
   ios_device_init(&device->base, &bluetooth_ops, kernel, DEVICE_NAME, IOS_DEVICE_STATIC);
   memcpy(device->bdaddr, module, BDADDR_SIZE);
   if (!event_queue_init(&device->events, 16) || !packet_queue_init(&device->packets, MAX_PACKETS))
   {
      bluetooth_destroy(&device->base);
      return NULL;
   }
   for (i = 0; i < NUM_REMOTES; i++)
   {
      bdaddr_t bdaddr;
      memcpy(bdaddr, module, BDADDR_SIZE);
      bdaddr[BDADDR_SIZE - 1] = i;
      wiimote_device_init(&device->remotes[i], device, bdaddr);
   }
   register_remotes(device);
   return &device->base;
}

void bluetooth_emu_set_source(ios_kernel_t *ios, unsigned index, struct hid_source *source)
{
   ios_device_t *const base = ios ? ios_kernel_find_device(ios, DEVICE_NAME) : NULL;
   if (base && base->ops == &bluetooth_ops)
      wiimote_device_set_source(&((bluetooth_emu_t*)base)->remotes[index], source);
}
