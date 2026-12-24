/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Oh0Device.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/IOS/USB/UsbHost.h"
#include "Core/IOS/VersionInfo.h"

/* How many of each there can be */
#define MAX_ENTRIES 32

/* The requests that are replied to when a device comes or goes, by their addresses. These and the
 * opened devices are in savestates in the order of their keys. */
typedef struct insertion_hook
{
   uint16_t vid; /* the key */
   uint16_t pid;
   uint32_t address;
} insertion_hook_t;

typedef struct removal_hook
{
   uint64_t device_id; /* the key */
   uint32_t address;
} removal_hook_t;

typedef struct oh0_host
{
   usb_host_t host;
   insertion_hook_t insertion_hooks[MAX_ENTRIES];
   uint32_t num_insertion_hooks;
   removal_hook_t removal_hooks[MAX_ENTRIES];
   uint32_t num_removal_hooks;
   uint64_t opened[MAX_ENTRIES];
   uint32_t num_opened;
} oh0_host_t;

/* A device of its that a title opened */
typedef struct oh0_device
{
   ios_device_t base;
   oh0_host_t *oh0; /* there as long as this is, once it is open */
   uint16_t vid;
   uint16_t pid;
   uint64_t device_id; /* 0 when it is not open */
} oh0_device_t;

/* Hooks */

static void set_insertion_hook(oh0_host_t *oh0, uint16_t vid, uint16_t pid, uint32_t address,
      bool replaces)
{
   insertion_hook_t *const hooks = oh0->insertion_hooks;
   uint32_t i                    = 0;

   while (i < oh0->num_insertion_hooks && hooks[i].vid < vid)
      i++;
   if (i < oh0->num_insertion_hooks && hooks[i].vid == vid)
   {
      if (replaces)
         hooks[i].address = address;
      return;
   }
   if (oh0->num_insertion_hooks == MAX_ENTRIES)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Too many device insertion hooks");
      return;
   }
   memmove(&hooks[i + 1], &hooks[i], (oh0->num_insertion_hooks - i) * sizeof(hooks[0]));
   hooks[i].vid     = vid;
   hooks[i].pid     = pid;
   hooks[i].address = address;
   oh0->num_insertion_hooks++;
}

static void reply_to_insertion_hook(oh0_host_t *oh0, uint16_t vid, int32_t value)
{
   insertion_hook_t *const hooks = oh0->insertion_hooks;
   uint32_t i;

   for (i = 0; i < oh0->num_insertion_hooks; i++)
   {
      if (hooks[i].vid == vid)
      {
         const uint32_t address = hooks[i].address;
         oh0->num_insertion_hooks--;
         memmove(&hooks[i], &hooks[i + 1], (oh0->num_insertion_hooks - i) * sizeof(hooks[0]));
         ios_kernel_reply_at(oh0->host.base.kernel, address, value, CT_FROM_ANY);
         return;
      }
   }
}

static ios_reply_t set_removal_hook(oh0_host_t *oh0, uint64_t device_id, uint32_t address)
{
   removal_hook_t *const hooks = oh0->removal_hooks;
   uint32_t i                  = 0;

   while (i < oh0->num_removal_hooks && hooks[i].device_id < device_id)
      i++;
   /* A device has one */
   if ((i < oh0->num_removal_hooks && hooks[i].device_id == device_id)
         || oh0->num_removal_hooks == MAX_ENTRIES)
      return ios_reply(IPC_EEXIST);
   memmove(&hooks[i + 1], &hooks[i], (oh0->num_removal_hooks - i) * sizeof(hooks[0]));
   hooks[i].device_id = device_id;
   hooks[i].address   = address;
   oh0->num_removal_hooks++;
   return ios_reply_none();
}

static void reply_to_removal_hook(oh0_host_t *oh0, uint64_t device_id, int32_t value)
{
   removal_hook_t *const hooks = oh0->removal_hooks;
   uint32_t i;

   for (i = 0; i < oh0->num_removal_hooks; i++)
   {
      if (hooks[i].device_id == device_id)
      {
         const uint32_t address = hooks[i].address;
         oh0->num_removal_hooks--;
         memmove(&hooks[i], &hooks[i + 1], (oh0->num_removal_hooks - i) * sizeof(hooks[0]));
         ios_kernel_reply_at(oh0->host.base.kernel, address, value, CT_FROM_ANY);
         return;
      }
   }
}

static bool is_opened(const oh0_host_t *oh0, uint64_t device_id)
{
   uint32_t i;
   for (i = 0; i < oh0->num_opened; i++)
   {
      if (oh0->opened[i] == device_id)
         return true;
   }
   return false;
}

static void set_opened(oh0_host_t *oh0, uint64_t device_id)
{
   uint32_t i = 0;
   while (i < oh0->num_opened && oh0->opened[i] < device_id)
      i++;
   if (oh0->num_opened == MAX_ENTRIES)
      return;
   memmove(&oh0->opened[i + 1], &oh0->opened[i], (oh0->num_opened - i) * sizeof(oh0->opened[0]));
   oh0->opened[i] = device_id;
   oh0->num_opened++;
}

static void set_closed(oh0_host_t *oh0, uint64_t device_id)
{
   uint32_t i;
   for (i = 0; i < oh0->num_opened; i++)
   {
      if (oh0->opened[i] == device_id)
      {
         oh0->num_opened--;
         memmove(&oh0->opened[i], &oh0->opened[i + 1],
               (oh0->num_opened - i) * sizeof(oh0->opened[0]));
         return;
      }
   }
}

static void oh0_inserted(usb_host_t *host, usb_device_t *device)
{
   reply_to_insertion_hook((oh0_host_t*)host, device->descriptor.vid, IPC_SUCCESS);
}

static void oh0_removed(usb_host_t *host, usb_device_t *device)
{
   oh0_host_t *const oh0 = (oh0_host_t*)host;
   reply_to_removal_hook(oh0, device->id, IPC_SUCCESS);
   /* Rock Band 3 now and then does not find a microphone that is back without this, which was not
    * tested on hardware */
   set_closed(oh0, device->id);
}

static void oh0_loaded(usb_host_t *host)
{
   oh0_host_t *const oh0 = (oh0_host_t*)host;
   uint32_t i            = 0;

   while (i < oh0->num_removal_hooks)
   {
      const uint64_t id = oh0->removal_hooks[i].device_id;
      if (usb_device_list_find(&host->devices, id))
         i++;
      else
         reply_to_removal_hook(oh0, id, IPC_SUCCESS);
   }
   i = 0;
   while (i < oh0->num_opened)
   {
      if (usb_device_list_find(&host->devices, oh0->opened[i]))
         i++;
      else
         set_closed(oh0, oh0->opened[i]);
   }
}

/* The requests of /dev/usb/oh0 */

static bool has_model(const oh0_host_t *oh0, uint16_t vid, uint16_t pid)
{
   const usb_device_list_t *const list = &oh0->host.devices;
   uint32_t i;
   for (i = 0; i < list->count; i++)
   {
      if (list->devices[i]->descriptor.vid == vid && list->devices[i]->descriptor.pid == pid)
         return true;
   }
   return false;
}

static ios_reply_t oh0_open(ios_device_t *device, const ios_open_request_t *request)
{
   if (ios_version_features(ios_kernel_version(device->kernel)) & IOS_FEATURE_NEW_USB)
      return ios_reply(IPC_EACCES);
   return usb_host_open(device, request);
}

static ios_reply_t oh0_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   oh0_host_t *const oh0          = (oh0_host_t*)device;
   memory_manager_t *const memory = device->kernel->memory;

   ios_ioctl_log(request, device->name, COMMON_LOG_IOS_USB, COMMON_LOG_LINFO);
   switch (request->request)
   {
      case USB_V0_GET_RH_DESCRIPTOR:
         if (!request->buffer_out || request->buffer_out_size != 4)
            break;
         /* Always this on hardware */
         mem_write_u32(memory, 0x02000302, request->buffer_out);
         ios_ioctl_dump(request, memory, device->name, COMMON_LOG_IOS_USB, COMMON_LOG_LWARNING);
         return ios_reply(IPC_SUCCESS);
      case USB_V0_CANCEL_INSERTION_HOOK:
         if (!request->buffer_in || request->buffer_in_size != 4)
            break;
         /* The ID insert_hook_with_id gave, which on IOS is random and here the model */
         reply_to_insertion_hook(oh0, mem_read_u16(memory, request->buffer_in), USB_ECANCELED);
         return ios_reply(IPC_SUCCESS);
      default:
         break;
   }
   return ios_reply(IPC_EINVAL);
}

static ios_reply_t get_device_list(oh0_host_t *oh0, const ios_ioctlv_request_t *request)
{
   memory_manager_t *const memory      = oh0->host.base.kernel->memory;
   const usb_device_list_t *const list = &oh0->host.devices;
   uint8_t count                       = 0;
   uint8_t device_class;
   uint8_t room;
   uint32_t i;

   if (!ios_ioctlv_has(request, 2, 2))
      return ios_reply(IPC_EINVAL);
   room = mem_read_u8(memory, request->in_vectors[0].address);
   if (request->io_vectors[1].size != room * 8u)
      return ios_reply(IPC_EINVAL);
   device_class = mem_read_u8(memory, request->in_vectors[1].address);
   for (i = 0; i < list->count && count < room; i++)
   {
      const usb_device_t *const device = list->devices[i];
      const uint32_t entry             = request->io_vectors[1].address + 8 * count;
      if (!usb_device_has_class(device, device_class))
         continue;
      mem_write_u32(memory, 0, entry);
      mem_write_u16(memory, device->descriptor.vid, entry + 4);
      mem_write_u16(memory, device->descriptor.pid, entry + 6);
      count++;
   }
   mem_write_u8(memory, count, request->io_vectors[0].address);
   return ios_reply(IPC_SUCCESS);
}

/* TODO: Whether IOS has more than one hook at a time */
static ios_reply_t insertion_hook(oh0_host_t *oh0, const ios_ioctlv_request_t *request)
{
   memory_manager_t *const memory = oh0->host.base.kernel->memory;
   const bool has_id              = request->request == USB_V0_INSERTION_HOOK_WITH_ID;
   uint16_t vid;
   uint16_t pid;

   if (!ios_ioctlv_has(request, has_id ? 3 : 2, has_id ? 1 : 0))
      return ios_reply(IPC_EINVAL);
   vid = mem_read_u16(memory, request->in_vectors[0].address);
   pid = mem_read_u16(memory, request->in_vectors[1].address);
   /* One with an ID can be for new devices alone */
   if (!(has_id && mem_read_u8(memory, request->in_vectors[2].address) == 1)
         && has_model(oh0, vid, pid))
      return ios_reply(IPC_SUCCESS);
   set_insertion_hook(oh0, vid, pid, request->base.address, !has_id);
   if (has_id)
      mem_write_u32(memory, (uint32_t)vid << 16 | pid, request->io_vectors[0].address);
   return ios_reply_none();
}

static ios_reply_t unimplemented(const oh0_host_t *oh0, const ios_ioctlv_request_t *request,
      uint32_t num_in, uint32_t num_io, ios_reply_t reply)
{
   if (!ios_ioctlv_has(request, num_in, num_io))
      return ios_reply(IPC_EINVAL);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "%s - Unimplemented ioctlv %u", oh0->host.base.name, (unsigned)request->request);
   ios_ioctlv_dump(request, oh0->host.base.kernel->memory, oh0->host.base.name,
         COMMON_LOG_IOS_USB, COMMON_LOG_LERROR);
   return reply;
}

static ios_reply_t oh0_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   oh0_host_t *const oh0 = (oh0_host_t*)device;

   switch (request->request)
   {
      case USB_V0_GET_DEVICE_LIST:
         return get_device_list(oh0, request);
      case USB_V0_GET_RH_PORT_STATUS:
         return unimplemented(oh0, request, 1, 1, ios_reply(IPC_SUCCESS));
      case USB_V0_SET_RH_PORT_STATUS:
         return unimplemented(oh0, request, 2, 0, ios_reply(IPC_SUCCESS));
      case USB_V0_CLASS_CHANGE_HOOK:
         return unimplemented(oh0, request, 1, 0, ios_reply_none());
      case USB_V0_INSERTION_HOOK:
      case USB_V0_INSERTION_HOOK_WITH_ID:
         return insertion_hook(oh0, request);
      default:
         return ios_reply(IPC_EINVAL);
   }
}

/* A count of entries; false when the state cannot have that many */
static bool do_count(pointer_wrap_t *p, uint32_t *count)
{
   uint32_t value = *count;
   POINTER_WRAP_DO(p, value);
   if (value > MAX_ENTRIES)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return false;
   }
   *count = value;
   return true;
}

static void oh0_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   oh0_host_t *const oh0 = (oh0_host_t*)device;
   uint32_t i;

   if (pointer_wrap_is_read(p) && oh0->host.devices.count != 0)
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "It is suggested to unplug and replug all connected USB devices. If USB does not work "
            "properly, an emulation reset may be needed.");
   if (!do_count(p, &oh0->num_insertion_hooks))
      return;
   for (i = 0; i < oh0->num_insertion_hooks; i++)
   {
      POINTER_WRAP_DO(p, oh0->insertion_hooks[i].vid);
      POINTER_WRAP_DO(p, oh0->insertion_hooks[i].pid);
      POINTER_WRAP_DO(p, oh0->insertion_hooks[i].address);
   }
   if (!do_count(p, &oh0->num_removal_hooks))
      return;
   for (i = 0; i < oh0->num_removal_hooks; i++)
   {
      POINTER_WRAP_DO(p, oh0->removal_hooks[i].device_id);
      POINTER_WRAP_DO(p, oh0->removal_hooks[i].address);
   }
   if (!do_count(p, &oh0->num_opened))
      return;
   for (i = 0; i < oh0->num_opened; i++)
      POINTER_WRAP_DO(p, oh0->opened[i]);
   usb_host_do_state(&oh0->host, p);
}

static void oh0_destroy(ios_device_t *device)
{
   oh0_host_t *const oh0 = (oh0_host_t*)device;
   usb_host_deinit(&oh0->host);
   free(oh0);
}

ios_device_t *ios_oh0_host_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      oh0_destroy, oh0_do_state, oh0_open, NULL, NULL, NULL, NULL, oh0_ioctl, oh0_ioctlv,
      usb_host_update, true
   };
   static const usb_host_ops_t host_ops = { NULL, oh0_inserted, oh0_removed, NULL, oh0_loaded };
   oh0_host_t *const oh0                = (oh0_host_t*)calloc(1, sizeof(*oh0));

   if (!oh0)
      return NULL;
   usb_host_init(&oh0->host, &ops, &host_ops, kernel, "/dev/usb/oh0");
   return &oh0->host.base;
}

/* The devices on it */

static oh0_host_t *find_oh0(const oh0_device_t *opened)
{
   return (oh0_host_t*)ios_kernel_find_device(opened->base.kernel, "/dev/usb/oh0");
}

static ios_reply_t oh0_device_open(ios_device_t *device, const ios_open_request_t *request)
{
   oh0_device_t *const opened = (oh0_device_t*)device;
   int32_t result             = IPC_ENOENT;
   const usb_device_list_t *list;
   uint32_t i;

   (void)request;
   if (opened->vid == 0 && opened->pid == 0)
      return ios_reply(IPC_ENOENT);
   opened->oh0       = find_oh0(opened);
   opened->device_id = 0;
   list              = &opened->oh0->host.devices;
   for (i = 0; i < list->count; i++)
   {
      usb_device_t *const found = list->devices[i];
      if (found->descriptor.vid != opened->vid || found->descriptor.pid != opened->pid)
         continue;
      /* A device can be opened once */
      result = IPC_EEXIST;
      if (is_opened(opened->oh0, found->id) || !usb_device_attach(found))
         continue;
      set_opened(opened->oh0, found->id);
      opened->device_id = found->id;
      return ios_reply(IPC_SUCCESS);
   }
   return ios_reply(result);
}

static ios_reply_t oh0_device_close(ios_device_t *device, uint32_t fd)
{
   const oh0_device_t *const opened = (const oh0_device_t*)device;
   (void)fd;
   reply_to_removal_hook(opened->oh0, opened->device_id, IPC_ENOENT);
   set_closed(opened->oh0, opened->device_id);
   return ios_device_close(device);
}

static ios_reply_t oh0_device_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   const oh0_device_t *const opened = (const oh0_device_t*)device;

   if (!usb_device_list_find(&opened->oh0->host.devices, opened->device_id))
      return ios_reply(IPC_ENOENT);
   switch (request->request)
   {
      case USB_V0_REMOVAL_HOOK:
         return set_removal_hook(opened->oh0, opened->device_id, request->base.address);
      case USB_V0_SUSPEND_DEVICE:
      case USB_V0_RESUME_DEVICE:
         /* libusb has no power management */
         return ios_reply(IPC_SUCCESS);
      case USB_V0_RESET_DEVICE:
         reply_to_removal_hook(opened->oh0, opened->device_id, IPC_SUCCESS);
         return ios_reply(IPC_SUCCESS);
      default:
         return ios_reply(IPC_EINVAL);
   }
}

/* Whether the buffer of a transfer is of the size it is said to have. Isochronous ones are not
 * checked for that. */
static bool is_transfer_valid(const memory_manager_t *memory, const ios_ioctlv_request_t *request)
{
   const mem_buffer_t *const in = request->in_vectors;
   const uint32_t size          = request->io_vectors[0].size;

   switch (request->request)
   {
      case USB_V0_CONTROL:
         return ios_ioctlv_has(request, 6, 1)
               && common_swap16(mem_read_u16(memory, in[4].address)) == size;
      case USB_V0_ISOCHRONOUS:
         return ios_ioctlv_has(request, 3, 2);
      case USB_V0_LONG_BULK:
         return ios_ioctlv_has(request, 2, 1) && mem_read_u32(memory, in[1].address) == size;
      default:
         return ios_ioctlv_has(request, 2, 1) && mem_read_u16(memory, in[1].address) == size;
   }
}

static ios_reply_t oh0_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   const oh0_device_t *const opened = (const oh0_device_t*)device;
   usb_device_t *const found =
         usb_device_list_find(&opened->oh0->host.devices, opened->device_id);
   usb_transfer_t transfer;

   if (!found)
      return ios_reply(IPC_ENOENT);
   switch (request->request)
   {
      case USB_V0_CONTROL:
      case USB_V0_BULK:
      case USB_V0_LONG_BULK:
      case USB_V0_INTERRUPT:
      case USB_V0_ISOCHRONOUS:
         if (!is_transfer_valid(device->kernel->memory, request))
            break;
         usb_transfer_init_v0(&transfer, device->kernel, request);
         /* It is the first time after a state is loaded */
         if (!usb_device_attach(found))
            return ios_reply(IPC_ENOENT);
         return usb_host_submit(found, &transfer);
      case USB_V0_UNKNOWN_32:
         ios_ioctlv_dump_unknown(request, device->kernel->memory, "/dev/usb/oh0",
               COMMON_LOG_IOS_USB, COMMON_LOG_LERROR);
         return ios_reply(IPC_SUCCESS);
      default:
         break;
   }
   return ios_reply(IPC_EINVAL);
}

static void oh0_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   oh0_device_t *const opened = (oh0_device_t*)device;
   opened->oh0                = find_oh0(opened);
   ios_device_do_state(device, p);
   POINTER_WRAP_DO(p, opened->vid);
   POINTER_WRAP_DO(p, opened->pid);
   POINTER_WRAP_DO(p, opened->device_id);
}

/* From the path, /dev/usb/oh0/VID/PID, where that is what it is */
static void parse_model(const char *path, uint16_t *vid, uint16_t *pid)
{
   const char *parts[5];
   int count = 0;

   while (*path)
   {
      if (*path == '/')
      {
         path++;
         continue;
      }
      if (count == 5)
         return;
      parts[count++] = path;
      while (*path && *path != '/')
         path++;
   }
   if (count != 5)
      return;
   *vid = (uint16_t)strtoul(parts[3], NULL, 16);
   *pid = (uint16_t)strtoul(parts[4], NULL, 16);
}

ios_device_t *ios_oh0_device_new(ios_kernel_t *kernel, const char *path)
{
   static const ios_device_ops_t ops = {
      NULL, oh0_device_do_state, oh0_device_open, oh0_device_close, NULL, NULL, NULL,
      oh0_device_ioctl, oh0_device_ioctlv, NULL, false
   };
   oh0_device_t *const opened = (oh0_device_t*)calloc(1, sizeof(*opened));

   if (!opened)
      return NULL;
   ios_device_init(&opened->base, &ops, kernel, path ? path : "", IOS_DEVICE_OH0);
   if (path)
      parse_model(path, &opened->vid, &opened->pid);
   return &opened->base;
}
