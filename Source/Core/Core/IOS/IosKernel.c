/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/IosKernel.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Boot/Executable.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/Crypto/IosCrypto.h"
#include "Core/IOS/DI/DiDevice.h"
#include "Core/IOS/ES/EsDevice.h"
#include "Core/IOS/FS/FsDevice.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/PowerPC/PowerPCC.h"
#include "Core/WiiRoot.h"

#define SYSTEM_MENU_IOS IOS_TITLE(80)
#define MIOS IOS_TITLE(IOS_VERSION_MIOS)

/* In an IPC event's userdata, which is an address: a request, not a reply */
#define ENQUEUE_REQUEST_FLAG UINT64_C(0x100000000)

static ct_event_type_t *s_event_enqueue;
static ct_event_type_t *s_event_finish_ppc_bootstrap;
static ct_event_type_t *s_event_finish_ios_boot;

/* Devices */

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type)
{
   device->ops       = ops;
   device->kernel    = kernel;
   strlcpy(device->name, name, sizeof(device->name));
   device->type      = type;
   device->is_active = false;
}

void ios_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   pointer_wrap_do_cstring(p, device->name, sizeof(device->name));
   POINTER_WRAP_DO(p, device->type);
   pointer_wrap_do_bool(p, &device->is_active);
}

ios_reply_t ios_device_open(ios_device_t *device)
{
   device->is_active = true;
   return ios_reply(IPC_SUCCESS);
}

ios_reply_t ios_device_close(ios_device_t *device)
{
   device->is_active = false;
   return ios_reply(IPC_SUCCESS);
}

ios_reply_t ios_device_unsupported(const ios_device_t *device, uint32_t command)
{
   static const char *const names[] = {
      "Unknown", "Open", "Close", "Read", "Write", "Seek", "IOCtl", "IOCtlV"
   };
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__, "%s does not support %s()",
         device->name, names[command <= IPC_CMD_IOCTLV ? command : 0]);
   return ios_reply(IPC_EINVAL);
}

static ios_reply_t stub_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__, "%s faking IOCtl(%#x)",
         device->name, (unsigned)request->request);
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t stub_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__, "%s faking IOCtlV(%#x)",
         device->name, (unsigned)request->request);
   return ios_reply(IPC_SUCCESS);
}

ios_device_t *ios_stub_device_new(ios_kernel_t *kernel, const char *name)
{
   static const ios_device_ops_t ops = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, stub_ioctl, stub_ioctlv, NULL, false
   };
   ios_device_t *const device = (ios_device_t*)malloc(sizeof(*device));
   if (device)
      ios_device_init(device, &ops, kernel, name, IOS_DEVICE_STATIC);
   return device;
}

static void destroy_device(ios_device_t *device)
{
   if (device->ops->destroy)
      device->ops->destroy(device);
   else
      free(device);
}

static void do_device_state(ios_device_t *device, pointer_wrap_t *p)
{
   if (device->ops->do_state)
      device->ops->do_state(device, p);
   else
      ios_device_do_state(device, p);
}

/* The first static device that does not go before name, and whether it is the one of that name */
static uint32_t find_device_index(const ios_kernel_t *ios, const char *name, bool *found)
{
   uint32_t low  = 0;
   uint32_t high = ios->num_devices;

   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (strcmp(ios->devices[mid]->name, name) < 0)
         low = mid + 1;
      else
         high = mid;
   }
   *found = low < ios->num_devices && !strcmp(ios->devices[low]->name, name);
   return low;
}

ios_device_t *ios_kernel_find_device(const ios_kernel_t *ios, const char *name)
{
   bool found;
   const uint32_t index = find_device_index(ios, name, &found);
   return found ? ios->devices[index] : NULL;
}

void ios_kernel_add_device(ios_kernel_t *ios, ios_device_t *device)
{
   bool found;
   uint32_t index;

   if (!device)
      return;
   index = find_device_index(ios, device->name, &found);
   if (found)
      destroy_device(ios->devices[index]);
   else
   {
      const uint32_t after = ios->num_devices - index;
      if (ios->num_devices == IOS_MAX_DEVICES)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__,
               "No room for the device %s", device->name);
         destroy_device(device);
         return;
      }
      memmove(&ios->devices[index + 1], &ios->devices[index], after * sizeof(ios->devices[0]));
      memmove(&ios->device_ages[index + 1], &ios->device_ages[index],
            after * sizeof(ios->device_ages[0]));
      ios->num_devices++;
   }
   ios->devices[index]     = device;
   ios->device_ages[index] = ios->num_devices_made++;
}

ios_device_t *ios_kernel_device_of(const ios_kernel_t *ios, uint32_t fd)
{
   if (fd < IOS_MAX_DESCRIPTORS)
      return ios->descriptors[fd];
   /* Two that are always open */
   if (fd == 0x10000)
      return ios_kernel_find_device(ios, "/dev/aes");
   if (fd == 0x10001)
      return ios_kernel_find_device(ios, "/dev/sha");
   return NULL;
}

/* Points a descriptor at a device, and frees the one it had when that was its own */
static void set_descriptor(ios_kernel_t *ios, uint32_t fd, ios_device_t *device)
{
   ios_device_t *const old = ios->descriptors[fd];
   ios->descriptors[fd]    = device;
   if (old && old != device && old->type == IOS_DEVICE_OH0)
      destroy_device(old);
}

void ios_kernel_update_devices(ios_kernel_t *ios)
{
   uint32_t i;
   for (i = 0; i < ios->num_devices; i++)
   {
      ios_device_t *const device = ios->devices[i];
      if ((device->is_active || device->ops->always_update) && device->ops->update)
         device->ops->update(device);
   }
}

/* The kernel */

uint32_t ios_kernel_version(const ios_kernel_t *ios)
{
   /* The upper half is the type of title */
   return (uint32_t)ios->title_id;
}

static bool open_nand(ios_kernel_t *ios)
{
   ios->nand = nand_fs_new(common_file_user_path(D_SESSION_WIIROOT_IDX));
   if (!ios->nand)
      return false;
   fs_core_init(&ios->fs, ios->nand, ios_kernel_version(ios));
   return true;
}

ios_kernel_t *ios_kernel_new_for_nand(void)
{
   ios_kernel_t *const ios = (ios_kernel_t*)calloc(1, sizeof(*ios));

   if (!ios)
      return NULL;
   iosc_init(&ios->iosc, false);
   ios->owns_nand_root = !wii_root_is_initialized();
   if (ios->owns_nand_root)
      wii_root_init();
   if (!open_nand(ios))
   {
      ios_kernel_free(ios);
      return NULL;
   }
   es_core_init(&ios->es, ios->nand, &ios->fs, &ios->iosc);
   return ios;
}

/* The others are ios_kernel_add_devices's */
static void add_first_devices(ios_kernel_t *ios)
{
   ios_kernel_add_device(ios, ios_aes_device_new(ios));
   ios_kernel_add_device(ios, ios_sha_device_new(ios));
   ios_kernel_add_device(ios, ios_fs_device_new(ios));
   ios_kernel_add_device(ios, ios_es_device_new(ios));
}

static void free_devices(ios_kernel_t *ios)
{
   uint32_t i;

   /* None outlives a device it uses: the descriptors' own first, then the static ones newest
    * first */
   for (i = 0; i < IOS_MAX_DESCRIPTORS; i++)
      set_descriptor(ios, i, NULL);
   while (ios->num_devices)
   {
      uint32_t newest = 0;
      ios_device_t *device;

      for (i = 1; i < ios->num_devices; i++)
      {
         if (ios->device_ages[i] > ios->device_ages[newest])
            newest = i;
      }
      device = ios->devices[newest];
      ios->num_devices--;
      memmove(&ios->devices[newest], &ios->devices[newest + 1],
            (ios->num_devices - newest) * sizeof(ios->devices[0]));
      memmove(&ios->device_ages[newest], &ios->device_ages[newest + 1],
            (ios->num_devices - newest) * sizeof(ios->device_ages[0]));
      destroy_device(device);
   }
   if (ios->sockets)
      ios_sockets_free(ios->sockets);
   ios->sockets = NULL;
}

ios_kernel_t *ios_kernel_new(core_system_t *system, uint64_t title_id)
{
   ios_kernel_t *const ios = (ios_kernel_t*)calloc(1, sizeof(*ios));

   if (!ios)
      return NULL;
   ios->system   = system;
   ios->memory   = core_system_memory(system);
   ios->timing   = core_system_timing(system);
   ios->ipc      = core_system_wii_ipc(system);
   ios->title_id = title_id;
   iosc_init(&ios->iosc, false);
   /* With room, so that requests and replies queue up without allocating */
   u32_deque_init(&ios->requests, 32);
   u32_deque_init(&ios->replies, 32);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__, "Starting IOS %08x%08x",
         (unsigned)(title_id >> 32), (unsigned)title_id);

   if (!ios_setup_memory(ios->memory, title_id, true))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__,
            "No information about this IOS -- cannot set up memory values");

   if (title_id == MIOS)
   {
      ios_load_mios(system);
      return ios;
   }

   if (!open_nand(ios))
   {
      ios_kernel_free(ios);
      return NULL;
   }
   es_core_init(&ios->es, ios->nand, &ios->fs, &ios->iosc);
   add_first_devices(ios);
   ios_es_start(ios);
   ios_kernel_add_devices(ios);
   return ios;
}

void ios_kernel_free(ios_kernel_t *ios)
{
   if (!ios)
      return;
   if (ios->timing)
      ct_remove_all_events(ios->timing, s_event_enqueue);

   free_devices(ios);
   u32_deque_free(&ios->replies);
   u32_deque_free(&ios->requests);

   es_core_free(&ios->es);
   nand_fs_free(ios->nand);
   if (ios->owns_nand_root)
      wii_root_shutdown();
   free(ios);
}

static void do_descriptor_state(ios_kernel_t *ios, uint32_t fd, pointer_wrap_t *p)
{
   const bool reading   = pointer_wrap_is_read(p);
   ios_device_t *device = ios->descriptors[fd];
   uint32_t exists      = device ? 1 : 0;
   uint32_t type        = device ? device->type : IOS_DEVICE_STATIC;

   POINTER_WRAP_DO(p, exists);
   if (!exists)
   {
      /* What was open here and is not in the state is gone */
      if (reading && pointer_wrap_is_read(p))
         set_descriptor(ios, fd, NULL);
      return;
   }
   POINTER_WRAP_DO(p, type);
   /* The state ended before that */
   if (reading && !pointer_wrap_is_read(p))
      return;

   if (!reading)
   {
      if (type == IOS_DEVICE_STATIC)
         pointer_wrap_do_cstring(p, device->name, sizeof(device->name));
      else
         do_device_state(device, p);
   }
   else if (type == IOS_DEVICE_STATIC)
   {
      char name[IOS_DEVICE_NAME_SIZE] = "";
      pointer_wrap_do_cstring(p, name, sizeof(name));
      set_descriptor(ios, fd, ios_kernel_find_device(ios, name));
   }
   else if (type == IOS_DEVICE_OH0)
   {
      device = ios_oh0_device_new(ios, NULL);
      set_descriptor(ios, fd, device);
      if (device)
         do_device_state(device, p);
   }
}

void ios_kernel_do_state(ios_kernel_t *ios, pointer_wrap_t *p)
{
   const uint64_t title_id = ios->title_id;
   uint32_t i;

   DO_RETRO_DEQUE(p, u32_deque, &ios->requests);
   DO_RETRO_DEQUE(p, u32_deque, &ios->replies);
   POINTER_WRAP_DO(p, ios->last_reply_time);
   pointer_wrap_do_bool(p, &ios->ipc_paused);
   POINTER_WRAP_DO(p, ios->title_id);
   POINTER_WRAP_DO(p, ios->ppc_uid);
   POINTER_WRAP_DO(p, ios->ppc_gid);

   iosc_do_state(&ios->iosc, p);
   /* MIOS has no file system */
   if (ios->title_id == MIOS)
      return;

   ios->fs.ios_version = ios_kernel_version(ios);
   /* A state of another IOS, which a title can have reloaded into, is for that one's devices */
   if (ios->title_id != title_id && pointer_wrap_is_read(p))
   {
      free_devices(ios);
      add_first_devices(ios);
      ios_kernel_add_devices(ios);
   }
   nand_fs_do_state(ios->nand, p);

   if (ios->sockets)
      ios_sockets_do_state(ios->sockets, p);
   for (i = 0; i < ios->num_devices; i++)
      do_device_state(ios->devices[i], p);
   for (i = 0; i < IOS_MAX_DESCRIPTORS; i++)
      do_descriptor_state(ios, i, p);
}

/* Requests */

static bool is_cios_device(const char *path)
{
   static const char *const paths[] = {
      "/dev/flash", "/dev/mload", "/dev/sdio/sdhc", "/dev/usb123", "/dev/usb2"
   };
   unsigned i;
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
   {
      if (!strcmp(path, paths[i]))
         return true;
   }
   return false;
}

/* The reply has the new descriptor on success */
static ios_reply_t open_device(ios_kernel_t *ios, uint32_t address)
{
   ios_open_request_t request;
   ios_device_t *device = NULL;
   ios_reply_t reply;
   uint32_t fd;

   ios_read_open_request(&request, ios->memory, address, ios->ppc_uid, ios->ppc_gid);
   for (fd = 0; fd < IOS_MAX_DESCRIPTORS; fd++)
   {
      if (!ios->descriptors[fd])
         break;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__,
         "Opening %s (mode %d, fd %d)", request.path, (int)request.flags,
         fd < IOS_MAX_DESCRIPTORS ? (int)fd : -1);
   if (fd == IOS_MAX_DESCRIPTORS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__,
            "Couldn't get a free fd, too many open files");
      return ios_reply_after(IPC_EMAX, ST_TB_TICKS(5000));
   }
   request.base.fd = fd;

   if (!strncmp(request.path, "/dev/", 5))
   {
      device = ios_kernel_find_device(ios, request.path);
      if (!device && !strncmp(request.path, "/dev/usb/oh0/", 13)
            && !(ios_version_features(ios_kernel_version(ios)) & IOS_FEATURE_NEW_USB))
         device = ios_oh0_device_new(ios, request.path);
   }
   else if (request.path[0] == '/')
      device = ios_kernel_find_device(ios, "/dev/fs");

   if (!device)
   {
      if (is_cios_device(request.path))
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__,
               "Possible anti-piracy check for cIOS device %s", request.path);
      else
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__, "Unknown device: %s",
               request.path);
      return ios_reply_after(IPC_ENOENT, ST_TB_TICKS(3700));
   }

   reply = device->ops->open ? device->ops->open(device, &request) : ios_device_open(device);
   if (reply.has_reply && reply.return_value >= IPC_SUCCESS)
   {
      set_descriptor(ios, fd, device);
      reply.return_value = (int32_t)fd;
   }
   else if (device->type == IOS_DEVICE_OH0)
      destroy_device(device);
   return reply;
}

static ios_reply_t close_device(ios_kernel_t *ios, ios_device_t *device, uint32_t fd)
{
   const ios_reply_t reply =
         device->ops->close ? device->ops->close(device, fd) : ios_device_close(device);
   /* After that, as it can be the descriptor's own */
   if (fd < IOS_MAX_DESCRIPTORS)
      set_descriptor(ios, fd, NULL);
   return reply;
}

/* Apart from the others, which do not need its stack */
static ios_reply_t handle_ioctlv(ios_kernel_t *ios, ios_device_t *device, uint32_t address)
{
   ios_ioctlv_request_t request;
   ios_read_ioctlv_request(&request, ios->memory, address);
   return device->ops->ioctlv(device, &request);
}

static ios_reply_t handle_request(ios_kernel_t *ios, const ios_request_t *request)
{
   const ios_device_ops_t *ops;
   ios_device_t *device;

   if (request->command < IPC_CMD_OPEN || request->command > IPC_CMD_IOCTLV)
      return ios_reply_after(IPC_EINVAL, ST_TB_TICKS(978));
   if (request->command == IPC_CMD_OPEN)
      return open_device(ios, request->address);

   device = ios_kernel_device_of(ios, request->fd);
   if (!device)
      return ios_reply_after(IPC_EINVAL, ST_TB_TICKS(550));
   ops = device->ops;

   switch (request->command)
   {
      case IPC_CMD_CLOSE:
         return close_device(ios, device, request->fd);
      case IPC_CMD_READ:
      case IPC_CMD_WRITE:
         if (request->command == IPC_CMD_READ ? ops->read != NULL : ops->write != NULL)
         {
            ios_transfer_request_t transfer;
            ios_read_transfer_request(&transfer, ios->memory, request->address);
            return request->command == IPC_CMD_READ ? ops->read(device, &transfer)
                                                    : ops->write(device, &transfer);
         }
         break;
      case IPC_CMD_SEEK:
         if (ops->seek)
         {
            ios_seek_request_t seek;
            ios_read_seek_request(&seek, ios->memory, request->address);
            return ops->seek(device, &seek);
         }
         break;
      case IPC_CMD_IOCTL:
         if (ops->ioctl)
         {
            const ios_ioctl_request_t ioctl = ios_ioctl_request_at(ios->memory, request->address);
            return ops->ioctl(device, &ioctl);
         }
         break;
      case IPC_CMD_IOCTLV:
         if (ops->ioctlv)
            return handle_ioctlv(ios, device, request->address);
         break;
   }
   return ios_device_unsupported(device, request->command);
}

static void execute_request(ios_kernel_t *ios, uint32_t address)
{
   const ios_request_t request = ios_request_at(ios->memory, address);
   ios_reply_t reply           = handle_request(ios, &request);
   uint64_t now;
   int64_t until_last_reply;

   if (!reply.has_reply)
      return;

   /* Replies happen in order */
   now              = ct_ticks(ios->timing);
   until_last_reply = (int64_t)(ios->last_reply_time - now);
   if (until_last_reply > 0)
      reply.reply_delay_ticks += (uint64_t)until_last_reply;
   ios->last_reply_time = now + reply.reply_delay_ticks;
   ios_kernel_reply_in(ios, &request, reply.return_value, (int64_t)reply.reply_delay_ticks,
         CT_FROM_CPU);
}

void ios_kernel_request(ios_kernel_t *ios, uint32_t address)
{
   /* On hardware, IOS takes between 5 and 10 us to acknowledge one: 456 time base ticks on one
    * console, 658 on another */
   ct_schedule_event(ios->timing, ST_TB_TICKS(500), s_event_enqueue,
         address | ENQUEUE_REQUEST_FLAG, CT_FROM_CPU);
}

void ios_kernel_reply_in(ios_kernel_t *ios, const ios_request_t *request, int32_t value,
      int64_t cycles, ct_from_t from)
{
   mem_write_u32(ios->memory, (uint32_t)value, request->address + 4);
   /* IOS has the command in place of the descriptor, and its own in place of that */
   mem_write_u32(ios->memory, request->command, request->address + 8);
   mem_write_u32(ios->memory, IPC_REPLY, request->address);
   ct_schedule_event(ios->timing, cycles, s_event_enqueue, request->address, from);
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   ios_kernel_reply_in(ios, request, value, 0, CT_FROM_CPU);
}

void ios_kernel_reply_at(ios_kernel_t *ios, uint32_t address, int32_t value, ct_from_t from)
{
   const ios_request_t request = ios_request_at(ios->memory, address);
   ios_kernel_reply_in(ios, &request, value, 0, from);
}

void ios_kernel_update_ipc(ios_kernel_t *ios)
{
   if (ios->ipc_paused || !wii_ipc_is_ready(ios->ipc))
      return;

   if (!u32_deque_empty(&ios->requests))
   {
      const uint32_t request = *u32_deque_front(&ios->requests);
      wii_ipc_clear_x1(ios->ipc);
      wii_ipc_generate_ack(ios->ipc, request);
      u32_deque_pop_front(&ios->requests);
      execute_request(ios, request);
   }
   else if (!u32_deque_empty(&ios->replies))
   {
      const uint32_t reply = *u32_deque_front(&ios->replies);
      wii_ipc_generate_reply(ios->ipc, reply);
#if COMMON_LOG_HAS_DEBUG
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_IOS, __FILE__, __LINE__,
            "<<-- Reply to IPC Request @ %#010x", (unsigned)reply);
#endif
      u32_deque_pop_front(&ios->replies);
   }
}

static void ipc_event(core_system_t *system, uint64_t userdata, int64_t cycles_late)
{
   ios_kernel_t *const ios = core_system_ios(system);
   const uint32_t address  = (uint32_t)userdata;

   (void)cycles_late;
   if (!ios)
      return;
   if (userdata & ENQUEUE_REQUEST_FLAG)
      u32_deque_push_back_growing(&ios->requests, &address);
   else
      u32_deque_push_back_growing(&ios->replies, &address);
   ios_kernel_update_ipc(ios);
}

void ios_kernel_init_ipc(ios_kernel_t *ios)
{
   if (core_is_uninitialized(ios->system))
      return;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__, "IPC initialised.");
   wii_ipc_generate_ack(ios->ipc, 0);
}

/* Boots */

/* Starlet holds the PPC in reset, by its HRESET, until it has a program. Here it runs in a loop
 * with its state reset, on an instruction it cannot see, as none of its code runs. */
static void hang_ppc_until_released(ios_kernel_t *ios)
{
   power_pc_t *const ppc = core_system_ppc(ios->system);

   mem_write_u32(ios->memory, 0x48000000, 0); /* b 0x0 */
   ppc_reset(ppc);
   ppc_set_pc(ppc, 0);
}

bool ios_kernel_bootstrap_ppc(ios_kernel_t *ios, const char *path)
{
   /* Most of the time goes on reading from the NAND, and only that is known */
   uint64_t ticks = 0;
   size_t size    = 0;
   bool loaded    = false;
   uint8_t *const data = fs_core_read_file(&ios->fs, path, 0, &size, &ticks);
   executable_t dol;

   if (executable_open_memory(&dol, EXECUTABLE_DOL, data, size)
         && ios_setup_memory(ios->memory, ios->title_id, false))
   {
      hang_ppc_until_released(ios);
      if (dol.is_ancast)
         common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__,
               "BootstrapPPC: Loading ancast image");
      loaded = executable_load(&dol, ios->memory, false);
   }
   if (loaded)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__, "BootstrapPPC: %s", path);
      ct_schedule_event(ios->timing, (int64_t)ticks, s_event_finish_ppc_bootstrap, dol.is_ancast,
            CT_FROM_CPU);
   }
   executable_close(&dol);
   free(data);
   return loaded;
}

static void finish_ppc_bootstrap(core_system_t *system, uint64_t is_ancast, int64_t cycles_late)
{
   (void)cycles_late;
   mem_write_u32(core_system_memory(system), 0, 0);
   /* An ancast image starts where the Espresso has decrypted it to, which its loader did. Others
    * start with address translation off, by the PPC's bootstub; the rest of the CPU's state does
    * not matter much as the code there sets all of it. */
   ppc_set_pc(core_system_ppc(system), is_ancast == 1 ? EXECUTABLE_ANCAST_ENTRY : 0x3400);
   core_on_title_directly_booted(system);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS, __FILE__, __LINE__, "Bootstrapping done.");
}

/* Loads what goes in MEM1 of an ARM boot program: a header, then the ELF that the PPC side loads */
static bool load_arm_program(memory_manager_t *memory, const uint8_t *data, size_t size)
{
   executable_t elf;
   uint64_t elf_offset;
   uint32_t elf_size;
   bool loaded;

   /* The header is at least that: its own size, the offset past it and the size of the ELF */
   if (!data || size < 0x10)
      return false;
   elf_offset = (uint64_t)common_read_be32(data) + common_read_be32(data + 0x4);
   elf_size   = common_read_be32(data + 0x8);
   if (size < elf_offset + elf_size)
      return false;

   loaded = executable_open_memory(&elf, EXECUTABLE_ELF, data + elf_offset, elf_size)
         && executable_load(&elf, memory, true);
   executable_close(&elf);
   return loaded;
}

static void switch_ios(core_system_t *system, uint64_t title_id)
{
   /* The one that runs is shut down before there is another */
   core_system_set_ios(system, NULL);
   core_system_set_ios(system, ios_kernel_new(system, title_id));
}

static void finish_ios_boot(core_system_t *system, uint64_t title_id, int64_t cycles_late)
{
   (void)cycles_late;
   switch_ios(system, title_id);
}

bool ios_kernel_boot_ios(ios_kernel_t *ios, uint64_t title_id, bool hang_ppc, const char *path)
{
   /* The PPC's requests wait from here on, for good when this fails */
   ios->ipc_paused = true;

   if (path)
   {
      size_t size         = 0;
      uint8_t *const data = fs_core_read_file(&ios->fs, path, 0xB00000, &size, NULL);
      const bool loaded   = load_arm_program(ios->memory, data, size);
      free(data);
      if (!loaded)
         return false;
   }

   if (hang_ppc)
      hang_ppc_until_released(ios);

   if (core_is_running(ios->system))
   {
      /* The older ones are in one piece, which takes longer to load */
      const bool monolithic = ios_kernel_version(ios) < 28;
      ct_schedule_event(ios->timing, ST_TB_TICKS(monolithic ? 16000000 : 2600000),
            s_event_finish_ios_boot, title_id, CT_FROM_CPU);
   }
   else
      switch_ios(ios->system, title_id);
   return true;
}

void ios_init(core_system_t *system)
{
   core_timing_t *const timing  = core_system_timing(system);

   s_event_enqueue              = ct_register_event(timing, "IPCEvent", ipc_event);
   ios_es_register_events(timing);
   ios_di_register_events(timing);
   s_event_finish_ppc_bootstrap =
         ct_register_event(timing, "IOSFinishPPCBootstrap", finish_ppc_bootstrap);
   s_event_finish_ios_boot      = ct_register_event(timing, "IOSFinishIOSBoot", finish_ios_boot);

   /* As boot2 starts the system menu's IOS, and that the system menu, which has software find what
    * an IOS tells it in memory: discs, which are started here without it, need that */
   core_system_set_ios(system, ios_kernel_new(system, SYSTEM_MENU_IOS));
   ios_setup_memory(core_system_memory(system), SYSTEM_MENU_IOS, false);
}

void ios_shutdown(core_system_t *system)
{
   core_system_set_ios(system, NULL);
}
