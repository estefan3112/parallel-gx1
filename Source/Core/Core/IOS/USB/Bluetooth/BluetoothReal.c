/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Bluetooth/BluetoothReal.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#ifdef __LIBUSB__
#include "Common/Network.h"
#include "Common/StringUtil.h"
#include "Common/ValueText.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/USB/Bluetooth/BluetoothAdapter.h"
#include "Core/IOS/USB/Bluetooth/hci.h"
#include "Core/IOS/USB/UsbTransfer.h"
#endif

#define DEVICE_NAME "/dev/usb/oh1/57e/305"

static void bt_real_tell(const char *text)
{
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__, "%s", text);
}

#ifdef __LIBUSB__

/* The two of the vendor's, which patch the firmware of the Wii's module */
#define COMMAND_WRITE_PATCH 0xFC4C
#define COMMAND_LAUNCH_PATCH 0xFC4F
/* How many of them can wait for a reply */
#define MAX_FAKE_REPLIES 32

#define MAX_LINK_KEYS 64
/* As many as the command to store them takes */
#define MAX_SENT_LINK_KEYS 0x0B

/* What is to be told of the red button */
enum
{
   SYNC_NONE = 0,
   SYNC_PRESSED,
   SYNC_LONG_PRESSED
};

/* As HCI_CMD_WRITE_STORED_LINK_KEY has them */
#pragma pack(push, 1)
typedef struct link_key
{
   bdaddr_t bdaddr;
   uint8_t key[HCI_KEY_SIZE];
} link_key_t;
#pragma pack(pop)

typedef struct bluetooth_real
{
   ios_device_t base;
   bluetooth_adapter_t *adapter; /* while the device is open */
   retro_atomic_int_t sync;      /* SYNC_* */

   /* The commands of the vendor's that the adapter does not have, oldest first */
   uint16_t fake_replies[MAX_FAKE_REPLIES];
   unsigned num_fake_replies;

   /* Of the paired remotes, sorted by address. The Wii has its module remember them, and some
    * adapters forget them when they are reset. */
   link_key_t link_keys[MAX_LINK_KEYS];
   unsigned num_link_keys;

   /* The buffers the title gave to fill, and these or NULL when there is none */
   usb_transfer_t event_transfer;
   usb_transfer_t packet_transfer;
   usb_transfer_t *event_buffer;
   usb_transfer_t *packet_buffer;
} bluetooth_real_t;

/* ---- The link keys */

/* Where the one of that address is, or would go */
static unsigned link_key_index(const bluetooth_real_t *device, const bdaddr_t bdaddr,
      bool *is_there)
{
   unsigned i;
   int order = -1;
   for (i = 0; i < device->num_link_keys && order < 0; i++)
   {
      order = memcmp(device->link_keys[i].bdaddr, bdaddr, sizeof(bdaddr_t));
      if (order >= 0)
         break;
   }
   *is_there = i < device->num_link_keys && order == 0;
   return i;
}

static void set_link_key(bluetooth_real_t *device, const bdaddr_t bdaddr, const uint8_t *key)
{
   bool is_there;
   const unsigned i         = link_key_index(device, bdaddr, &is_there);
   link_key_t *const target = &device->link_keys[i];

   if (!is_there)
   {
      if (device->num_link_keys == MAX_LINK_KEYS)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Too many link keys; dropping one.");
         return;
      }
      memmove(target + 1, target, (device->num_link_keys - i) * sizeof(*target));
      memcpy(target->bdaddr, bdaddr, sizeof(bdaddr_t));
      device->num_link_keys++;
   }
   memcpy(target->key, key, sizeof(target->key));
}

static void remove_link_key(bluetooth_real_t *device, const bdaddr_t bdaddr)
{
   bool is_there;
   const unsigned i = link_key_index(device, bdaddr, &is_there);
   if (is_there)
   {
      device->num_link_keys--;
      memmove(&device->link_keys[i], &device->link_keys[i + 1],
            (device->num_link_keys - i) * sizeof(device->link_keys[0]));
   }
}

/* One of "address=key", the key in hexadecimal digits */
static void load_link_key(bluetooth_real_t *device, const char *text, size_t length)
{
   const char *const equals = (const char*)memchr(text, '=', length);
   uint8_t key[HCI_KEY_SIZE];
   common_mac_address_t address;
   bdaddr_t bdaddr;
   size_t address_length, i;

   if (!equals)
      return;
   address_length = (size_t)(equals - text);
   if (!common_string_to_mac_address(text, address_length, &address))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Malformed MAC address (%.*s). Skipping loading of current link key.",
            (int)address_length, text);
      return;
   }
   for (i = 0; i < sizeof(bdaddr); i++)
      bdaddr[i] = address.bytes[sizeof(bdaddr) - 1 - i];

   text    = equals + 1;
   length -= address_length + 1;
   memset(key, 0, sizeof(key));
   for (i = 0; i < length && i / 2 < sizeof(key); i += 2)
   {
      char digits[3];
      uint64_t value;
      digits[0] = text[i];
      digits[1] = i + 1 < length ? text[i + 1] : '\0';
      digits[2] = '\0';
      if (common_value_parse_unsigned(digits, 16, 0xff, &value))
         key[i / 2] = (uint8_t)value;
   }
   set_link_key(device, bdaddr, key);
}

static void load_link_keys(bluetooth_real_t *device)
{
   char *const text = config_get_string(&MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS);
   const char *piece;
   size_t piece_length;
   size_t pos = 0;

   if (!text)
      return;
   while (common_string_split_next(text, strlen(text), ',', &pos, &piece, &piece_length))
      load_link_key(device, piece, piece_length);
   free(text);
}

static void save_link_keys(const bluetooth_real_t *device)
{
   static const char digits[] = "0123456789abcdef";
   /* the address, the two digits of each byte of the key, and the '=' and ',' */
   const size_t size = sizeof(common_mac_address_text_t) + HCI_KEY_SIZE * 2 + 2;
   char *const text  = (char*)malloc(device->num_link_keys * size + 1);
   char *end         = text;
   unsigned i, j;

   if (!text)
      return;
   for (i = 0; i < device->num_link_keys; i++)
   {
      const link_key_t *const key = &device->link_keys[i];
      common_mac_address_text_t address_text;
      common_mac_address_t address;
      size_t length;

      for (j = 0; j < sizeof(key->bdaddr); j++)
         address.bytes[j] = key->bdaddr[sizeof(key->bdaddr) - 1 - j];
      address_text = common_mac_address_to_string(&address);
      length       = strlen(address_text.str);
      if (i)
         *end++ = ',';
      memcpy(end, address_text.str, length);
      end   += length;
      *end++ = '=';
      for (j = 0; j < sizeof(key->key); j++)
      {
         *end++ = digits[key->key[j] >> 4];
         *end++ = digits[key->key[j] & 0xf];
      }
   }
   *end = '\0';
   config_set_string(CONFIG_LAYER_BASE, &MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS, text);
   free(text);
}

/* The adapter's own are replaced with those that are known here */
static void send_link_keys(bluetooth_real_t *device)
{
   hci_delete_stored_link_key_cp all;
#pragma pack(push, 1)
   struct
   {
      hci_write_stored_link_key_cp header;
      link_key_t keys[MAX_SENT_LINK_KEYS];
   } stored;
#pragma pack(pop)

   memset(&all, 0, sizeof(all));
   all.delete_all = 1;
   bluetooth_adapter_send_command(device->adapter, HCI_CMD_DELETE_STORED_LINK_KEY, &all,
         sizeof(all));

   if (device->num_link_keys)
   {
      const unsigned count = device->num_link_keys < MAX_SENT_LINK_KEYS ? device->num_link_keys :
            MAX_SENT_LINK_KEYS;
      stored.header.num_keys_write = (uint8_t)count;
      memcpy(stored.keys, device->link_keys, count * sizeof(stored.keys[0]));
      bluetooth_adapter_send_command(device->adapter, HCI_CMD_WRITE_STORED_LINK_KEY, &stored,
            sizeof(stored.header) + count * sizeof(stored.keys[0]));
   }
}

/* ---- What the title is sent */

static void reply_with(bluetooth_real_t *device, usb_transfer_t **buffer, const void *data,
      size_t size)
{
   usb_transfer_fill(*buffer, data, size);
   ios_kernel_reply(device->base.kernel, &(*buffer)->request, (int32_t)size);
   *buffer = NULL;
}

/* An event of the vendor's: 8 for the red button, 9 when it was held for 10 seconds */
static void send_button_event(bluetooth_real_t *device, uint8_t event)
{
   uint8_t data[sizeof(hci_event_hdr_t) + 1];
   data[0] = HCI_EVENT_VENDOR;
   data[1] = 1;
   data[2] = event;
   reply_with(device, &device->event_buffer, data, sizeof(data));
}

/* That the oldest command the adapter does not have is done */
static void send_fake_reply(bluetooth_real_t *device)
{
#pragma pack(push, 1)
   struct
   {
      hci_event_hdr_t header;
      hci_command_compl_ep complete;
   } event;
#pragma pack(pop)

   event.header.event          = HCI_EVENT_COMMAND_COMPL;
   event.header.length         = sizeof(event.complete);
   event.complete.num_cmd_pkts = 1;
   event.complete.opcode       = device->fake_replies[0];
   device->num_fake_replies--;
   memmove(device->fake_replies, device->fake_replies + 1,
         device->num_fake_replies * sizeof(device->fake_replies[0]));
   reply_with(device, &device->event_buffer, &event, sizeof(event));
}

/* The adapter's buffers as the Wii's module has them, which the software's stack is made for */
static void change_buffer_size(uint8_t *data)
{
   hci_read_buffer_size_rp result;

   memcpy(&result, data, sizeof(result));
   if (result.status)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "HCI_CMD_READ_BUFFER_SIZE status: 0x%02x.", (unsigned)result.status);
      result.status       = 0;
      result.num_acl_pkts = BLUETOOTH_NUM_PACKETS;
   }
   else if (result.num_acl_pkts > BLUETOOTH_NUM_PACKETS)
      result.num_acl_pkts = BLUETOOTH_NUM_PACKETS;
   else if (result.num_acl_pkts < BLUETOOTH_NUM_PACKETS)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "The adapter holds %u ACL packets, fewer than the Wii's",
            (unsigned)result.num_acl_pkts);
   result.max_acl_size = BLUETOOTH_MAX_PACKET;
   result.max_sco_size = BLUETOOTH_MAX_SCO_PACKET;
   result.num_sco_pkts = BLUETOOTH_NUM_SCO_PACKETS;
   memcpy(data, &result, sizeof(result));
}

/* Some adapters give a connection only the best they can, with less than 200 reports a second and
 * lost ones */
static void ask_for_service(bluetooth_real_t *device, uint16_t handle)
{
   hci_qos_setup_cp service;
   service.con_handle      = handle;
   service.flags           = 0;
   service.service_type    = HCI_SERVICE_TYPE_GUARANTEED;
   service.token_rate      = 0xffffffff;
   service.peak_bandwidth  = 0xffffffff;
   service.latency         = 10000;
   service.delay_variation = 0xffffffff;
   bluetooth_adapter_send_command(device->adapter, HCI_CMD_QOS_SETUP, &service, sizeof(service));
}

/* An event the title is about to have */
static void look_at_event(bluetooth_real_t *device, uint8_t *event, size_t size)
{
   uint8_t *const data    = event + sizeof(hci_event_hdr_t);
   const size_t data_size = size < sizeof(hci_event_hdr_t) ? 0 : size - sizeof(hci_event_hdr_t);

   if (event[0] == HCI_EVENT_LINK_KEY_NOTIFICATION
         && data_size >= sizeof(hci_link_key_notification_ep))
   {
      const hci_link_key_notification_ep *const pairing =
            (const hci_link_key_notification_ep*)data;
      set_link_key(device, pairing->bdaddr, pairing->key);
   }
   if (bluetooth_adapter_is_wii(device->adapter))
      return;

   if (event[0] == HCI_EVENT_COMMAND_COMPL
         && data_size >= sizeof(hci_command_compl_ep) + sizeof(hci_read_buffer_size_rp)
         && ((const hci_command_compl_ep*)data)->opcode == HCI_CMD_READ_BUFFER_SIZE)
      change_buffer_size(data + sizeof(hci_command_compl_ep));
   else if (event[0] == HCI_EVENT_CON_COMPL && data_size >= sizeof(hci_con_compl_ep))
      ask_for_service(device, ((const hci_con_compl_ep*)data)->con_handle);
   else if (event[0] == HCI_EVENT_QOS_SETUP_COMPL && size > 6
         && event[6] != HCI_SERVICE_TYPE_GUARANTEED)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "The adapter gives service type %u", (unsigned)event[6]);
}

static void fill_event_buffer(bluetooth_real_t *device)
{
   int sync;

   if (!device->event_buffer)
      return;

   sync = retro_atomic_exchange_int(&device->sync, SYNC_NONE);
   if (sync == SYNC_PRESSED)
   {
      bt_real_tell("Scanning for Wii Remotes");
      send_button_event(device, 0x08);
   }
   else if (sync == SYNC_LONG_PRESSED)
   {
      bt_real_tell("Reset saved Wii Remote pairings");
      send_button_event(device, 0x09);
   }
   else if (device->num_fake_replies)
      send_fake_reply(device);
   else if (device->adapter)
   {
      size_t size;
      uint8_t *const event = bluetooth_adapter_lend_event(device->adapter, &size);
      if (event)
      {
         look_at_event(device, event, size);
         reply_with(device, &device->event_buffer, event, size);
         bluetooth_adapter_release_event(device->adapter);
      }
   }
}

static void fill_packet_buffer(bluetooth_real_t *device)
{
   if (device->packet_buffer && device->adapter)
   {
      size_t size;
      const uint8_t *const packet = bluetooth_adapter_lend_packet(device->adapter, &size);
      if (packet)
      {
         reply_with(device, &device->packet_buffer, packet, size);
         bluetooth_adapter_release_packet(device->adapter);
      }
   }
}

/* ---- What it sends */

static void send_control(bluetooth_real_t *device, const usb_transfer_t *transfer)
{
   const uint8_t *const data = transfer->length < sizeof(hci_cmd_hdr_t) ? NULL :
         mem_get_pointer_for_range(device->base.kernel->memory, transfer->address,
               transfer->length);
   uint16_t opcode;

   if (!data || !device->adapter)
      return;
   opcode = ((const hci_cmd_hdr_t*)data)->opcode;

   if ((opcode == COMMAND_WRITE_PATCH || opcode == COMMAND_LAUNCH_PATCH)
         && !bluetooth_adapter_is_wii(device->adapter))
   {
      if (device->num_fake_replies < MAX_FAKE_REPLIES)
         device->fake_replies[device->num_fake_replies++] = opcode;
      else
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Too many vendor commands awaiting a reply");
      return;
   }

   if (opcode == HCI_CMD_DELETE_STORED_LINK_KEY
         && transfer->length >= sizeof(hci_cmd_hdr_t) + sizeof(hci_delete_stored_link_key_cp))
   {
      const hci_delete_stored_link_key_cp *const which =
            (const hci_delete_stored_link_key_cp*)(data + sizeof(hci_cmd_hdr_t));
      if (which->delete_all)
         device->num_link_keys = 0;
      else
         remove_link_key(device, which->bdaddr);
   }

   bluetooth_adapter_send_control(device->adapter, transfer->request_type,
         transfer->request_code, transfer->value, transfer->index, data, transfer->length);

   /* Some adapters forget their link keys with this, and the host's system or another program could
    * have had the adapter with others */
   if (opcode == HCI_CMD_RESET)
      send_link_keys(device);
}

/* ---- The device */

static ios_reply_t bluetooth_open(ios_device_t *base, const ios_open_request_t *request)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   (void)request;
   bluetooth_adapter_close(device->adapter);
   device->adapter = bluetooth_adapter_open(base->kernel->system);
   return ios_device_open(base);
}

static ios_reply_t bluetooth_close(ios_device_t *base, uint32_t fd)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   (void)fd;
   device->event_buffer     = NULL;
   device->packet_buffer    = NULL;
   device->num_fake_replies = 0;
   if (device->adapter)
      bluetooth_adapter_send_command(device->adapter, HCI_CMD_RESET, NULL, 0);
   bluetooth_adapter_close(device->adapter);
   device->adapter = NULL;
   return ios_device_close(base);
}

static ios_reply_t bluetooth_ioctlv(ios_device_t *base, const ios_ioctlv_request_t *request)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   usb_transfer_t transfer;

   switch (request->request)
   {
      case USB_V0_CONTROL:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         send_control(device, &transfer);
         return ios_reply((int32_t)transfer.length);

      case USB_V0_BULK:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         if (transfer.endpoint == BLUETOOTH_PACKETS_IN)
         {
            device->packet_transfer = transfer;
            device->packet_buffer   = &device->packet_transfer;
            fill_packet_buffer(device);
            return ios_reply_none();
         }
         if (device->adapter)
         {
            const uint8_t *const data = mem_get_pointer_for_range(base->kernel->memory,
                  transfer.address, transfer.length);
            if (data)
               bluetooth_adapter_send_packet(device->adapter, transfer.endpoint, data,
                     transfer.length);
         }
         break;

      case USB_V0_INTERRUPT:
         usb_transfer_init_v0(&transfer, base->kernel, request);
         if (transfer.endpoint == BLUETOOTH_EVENTS_IN)
         {
            device->event_transfer = transfer;
            device->event_buffer   = &device->event_transfer;
            fill_event_buffer(device);
            return ios_reply_none();
         }
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "USB_V0_INTERRUPT: Unknown endpoint: 0x%02x", (unsigned)transfer.endpoint);
         break;

      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "IOCtlV: Unknown request: 0x%08x", (unsigned)request->request);
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static void bluetooth_update(ios_device_t *base)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   fill_event_buffer(device);
   fill_packet_buffer(device);
}

/* A buffer of the title's as the address of its request, 0 for none */
static void do_buffer(bluetooth_real_t *device, struct pointer_wrap *p, usb_transfer_t *transfer,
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
   static bool has_warned         = false;
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   bool is_passed_through         = true;

   pointer_wrap_do_bool(p, &is_passed_through);
   if (!is_passed_through && pointer_wrap_is_read(p))
   {
      bt_real_tell("State needs Bluetooth passthrough to be disabled. Aborting load.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }

   ios_device_do_state(base, p);
   do_buffer(device, p, &device->event_transfer, &device->event_buffer);
   do_buffer(device, p, &device->packet_transfer, &device->packet_buffer);

   if (pointer_wrap_is_read(p))
   {
      /* one that was not open here is now */
      if (base->is_active && !device->adapter)
         device->adapter = bluetooth_adapter_open(base->kernel->system);
      bt_real_tell("If the savestate does not load correctly, disconnect all Wii Remotes and "
            "reload it.");
   }
   else if (p->mode == POINTER_WRAP_WRITE && !has_warned)
   {
      bt_real_tell("Savestates may not work with Bluetooth passthrough in all cases. They will "
            "only work if no remote is connected when restoring the state, or no remote is "
            "disconnected after saving.");
      has_warned = true;
   }
}

static void bluetooth_destroy(ios_device_t *base)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)base;
   save_link_keys(device);
   bluetooth_adapter_close(device->adapter);
   free(device);
}

static const ios_device_ops_t bluetooth_ops = {
   bluetooth_destroy,
   bluetooth_do_state,
   bluetooth_open,
   bluetooth_close,
   NULL, /* read */
   NULL, /* write */
   NULL, /* seek */
   NULL, /* ioctl */
   bluetooth_ioctlv,
   bluetooth_update,
   false
};

ios_device_t *ios_bluetooth_real_device_new(ios_kernel_t *kernel)
{
   bluetooth_real_t *const device = (bluetooth_real_t*)calloc(1, sizeof(*device));
   if (!device)
      return NULL;
   ios_device_init(&device->base, &bluetooth_ops, kernel, DEVICE_NAME, IOS_DEVICE_STATIC);
   retro_atomic_int_init(&device->sync, SYNC_NONE);
   load_link_keys(device);
   return &device->base;
}

void bluetooth_real_press_sync(ios_kernel_t *ios, bool is_long)
{
   ios_device_t *const base = ios ? ios_kernel_find_device(ios, DEVICE_NAME) : NULL;
   if (base && base->ops == &bluetooth_ops)
      retro_atomic_store_release_int(&((bluetooth_real_t*)base)->sync,
            is_long ? SYNC_LONG_PRESSED : SYNC_PRESSED);
}

#else

static ios_reply_t bluetooth_open(ios_device_t *base, const ios_open_request_t *request)
{
   (void)base;
   (void)request;
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Bluetooth passthrough mode is enabled, but Dolphin was built without libusb."
         " Passthrough mode cannot be used.");
   return ios_reply(IPC_ENOENT);
}

static void bluetooth_do_state(ios_device_t *base, struct pointer_wrap *p)
{
   (void)base;
   bt_real_tell("There is no Bluetooth passthrough here. Aborting load.");
   p->mode = POINTER_WRAP_VERIFY;
}

static const ios_device_ops_t bluetooth_ops = {
   NULL, /* destroy */
   bluetooth_do_state,
   bluetooth_open,
   NULL, /* close */
   NULL, /* read */
   NULL, /* write */
   NULL, /* seek */
   NULL, /* ioctl */
   NULL, /* ioctlv */
   NULL, /* update */
   false
};

ios_device_t *ios_bluetooth_real_device_new(ios_kernel_t *kernel)
{
   ios_device_t *const device = (ios_device_t*)calloc(1, sizeof(*device));
   if (device)
      ios_device_init(device, &bluetooth_ops, kernel, DEVICE_NAME, IOS_DEVICE_STATIC);
   return device;
}

void bluetooth_real_press_sync(ios_kernel_t *ios, bool is_long)
{
   (void)ios;
   (void)is_long;
}

#endif
