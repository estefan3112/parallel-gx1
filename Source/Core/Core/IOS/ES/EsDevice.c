/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/ES/EsDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/PointerWrap.h"
#include "Core/Boot/BootParameters.h"
#include "Core/IOS/Uids.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/WiiNand.h"
#include "DiscIO/Enums.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define SHOP_TITLE UINT64_C(0x0001000248414241)
#define KOREAN_SHOP_TITLE UINT64_C(0x000100024841424b)
#define BC_TITLE IOS_TITLE(IOS_VERSION_BC)
#define MIOS_TITLE IOS_TITLE(IOS_VERSION_MIOS)

/* Written before IOS reloads for a title: its ID, a ticket view and its TMD. It being there means
 * that IOS has been reloaded and the title can start. */
#define LAUNCH_FILE_PATH "/sys/launch.sys"
#define LAUNCH_FILE_TMD (sizeof(uint64_t) + sizeof(es_ticket_view_t))
/* Of the largest size that has, so that there is always room for it */
#define SPACE_FILE_PATH "/sys/space.sys"
#define SPACE_FILE_SIZE (LAUNCH_FILE_TMD + ES_MAX_TMD_SIZE)

typedef struct es_device
{
   ios_device_t base;
   es_context_t contexts[ES_NUM_CONTEXTS];
   /* The first since IOS started. Titles of interest, a channel or a disc's, are always that. */
   bool first_title;
   /* The PPC's program to start with, empty for none */
   char boot_content_path[COMMON_NAND_PATH_SIZE];
} es_device_t;

static ct_event_type_t *s_event_finish_init;
static ct_event_type_t *s_event_reload_ios;
static ct_event_type_t *s_event_bootstrap_ppc;

static es_device_t *es_device_of(const ios_kernel_t *kernel)
{
   return (es_device_t*)ios_kernel_find_device(kernel, "/dev/es");
}

static uint64_t boot_ticks(uint32_t ios_version)
{
   if (ios_version < 28)
      return ST_TB_TICKS(22000000);
   /* From IOS28 on ES loads more modules when it starts, as the kernel's program has only the core
    * ones */
   if (ios_version < 57)
      return ST_TB_TICKS(33000000);
   /* These have extra ones that make them noticeably slower */
   if (ios_version <= 59)
      return ST_TB_TICKS(39000000);
   return ST_TB_TICKS(37000000);
}

static void set_active_title(es_device_t *es, const es_blob_t *tmd, const es_blob_t *ticket,
      disc_platform_t platform)
{
   ios_kernel_t *const kernel = es->base.kernel;

   es_set_active_title(&kernel->es, tmd, ticket);
   if (es->first_title)
   {
      boot_set_running_title(&kernel->es.tmd, platform);
      core_on_es_title_changed(kernel->system);
      es->first_title = false;
   }
}

/* The PPC as the title's user and group */
static bool set_ppc_user(ios_kernel_t *kernel, es_uid_map_t *uid_map, const es_blob_t *tmd)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   const uint32_t uid      = es_uid_map_get(uid_map, kernel->nand, title_id);
   if (!uid)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "Failed to get UID for title %08x%08x", (unsigned)(title_id >> 32),
            (unsigned)title_id);
      return false;
   }
   kernel->ppc_uid = uid;
   kernel->ppc_gid = es_tmd_group_id(tmd);
   return true;
}

static bool set_ppc_user_to_active_title(ios_kernel_t *kernel)
{
   es_uid_map_t uid_map;
   bool set;
   es_uid_map_load(&uid_map, &kernel->fs, NULL);
   set = set_ppc_user(kernel, &uid_map, &kernel->es.tmd);
   es_uid_map_free(&uid_map);
   return set;
}

/* Launching titles */

static bool bootstrap_ppc(es_device_t *es)
{
   const bool started = ios_kernel_bootstrap_ppc(es->base.kernel, es->boot_content_path);
   es->boot_content_path[0] = '\0';
   return started;
}

static bool launch_ios(es_device_t *es, uint64_t title_id, bool hang_ppc)
{
   ios_kernel_t *const kernel = es->base.kernel;
   es_blob_t tmd              = {NULL, 0};
   es_blob_t ticket           = {NULL, 0};
   es_content_t content;
   char path[COMMON_NAND_PATH_SIZE];
   bool launched;

   /* For a GameCube disc the system menu launches BC. That is like boot1: it lowers the clock to a
    * GameCube's and starts boot2, which starts MIOS for that clock. BC is for nothing else, and
    * there is no boot2 here. */
   if (title_id == BC_TITLE)
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS, __FILE__, __LINE__,
            "BC: Launching MIOS...");
      title_id = MIOS_TITLE;
   }
   /* IOS fails for a title that is not installed. Only MIOS has to be here, as its program is
    * needed. */
   if (title_id != MIOS_TITLE)
      return ios_kernel_boot_ios(kernel, title_id, hang_ppc, NULL);

   es_find_tmd(&kernel->es, title_id, &tmd, NULL);
   es_find_ticket(&kernel->es, title_id, ES_ANY_TICKET_VERSION, &ticket);
   launched = es_tmd_is_valid(&tmd) && es_ticket_is_valid(&ticket)
         && es_tmd_content(&tmd, es_tmd_boot_index(&tmd), &content);
   if (launched)
   {
      /* Without a program when that is a shared content that is not there */
      const bool found = es_content_path(&kernel->es, title_id, &content, path, sizeof(path), NULL);
      launched         = ios_kernel_boot_ios(kernel, title_id, hang_ppc, found ? path : NULL);
   }
   es_blob_free(&ticket);
   es_blob_free(&tmd);
   if (!launched)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Could not launch IOS %08x%08x because it is missing from the NAND.\n"
            "The emulated software will likely hang now.", (unsigned)(title_id >> 32),
            (unsigned)title_id);
   return launched;
}

static int32_t write_launch_file(ios_kernel_t *kernel, const es_blob_t *tmd, uint64_t *ticks)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   const size_t size       = LAUNCH_FILE_TMD + tmd->size;
   uint8_t *data;
   int32_t ret;

   fs_core_delete(&kernel->fs, IOS_PID_KERNEL, IOS_PID_KERNEL, SPACE_FILE_PATH, ticks);
   /* The ticket view is left out as nothing uses it, but it takes the space, and time to write */
   data = (uint8_t*)calloc(1, size);
   if (!data)
      return ES_EIO;
   memcpy(data, &title_id, sizeof(title_id));
   memcpy(data + LAUNCH_FILE_TMD, tmd->bytes, tmd->size);
   ret = es_write_system_file(&kernel->es, LAUNCH_FILE_PATH, data, (uint32_t)size, ticks);
   free(data);
   return ret;
}

static void write_space_file(ios_kernel_t *kernel, uint64_t *ticks)
{
   uint8_t *const space = (uint8_t*)calloc(1, SPACE_FILE_SIZE);
   if (space)
      es_write_system_file(&kernel->es, SPACE_FILE_PATH, space, SPACE_FILE_SIZE, ticks);
   free(space);
}

/* IOS has been reloaded for it. The title in the launch file is not looked at. */
static bool launch_after_reload(es_device_t *es, const es_blob_t *tmd, const es_blob_t *ticket,
      uint64_t ticks)
{
   ios_kernel_t *const kernel = es->base.kernel;
   es_content_t content;

   fs_core_delete(&kernel->fs, IOS_PID_KERNEL, IOS_PID_KERNEL, LAUNCH_FILE_PATH, &ticks);
   write_space_file(kernel, &ticks);

   set_active_title(es, tmd, ticket, DISC_PLATFORM_WII_WAD);

   /* For an IOS as well, but those need not be installed */
   if (!set_ppc_user_to_active_title(kernel))
   {
      es_clear_active_title(&kernel->es);
      return false;
   }

   if (!es_tmd_content(tmd, es_tmd_boot_index(tmd), &content))
      return false;
   if (!es_content_path(&kernel->es, es_tmd_title_id(tmd), &content, es->boot_content_path,
            sizeof(es->boot_content_path), NULL))
      es->boot_content_path[0] = '\0';

   if (!core_is_running(kernel->system))
      return bootstrap_ppc(es);
   ct_remove_event(kernel->timing, s_event_bootstrap_ppc);
   ct_schedule_event(kernel->timing, (int64_t)ticks, s_event_bootstrap_ppc, 0, CT_FROM_CPU);
   return true;
}

static bool launch_installed_ppc_title(es_device_t *es, const es_blob_t *tmd,
      const es_blob_t *ticket, uint64_t ticks)
{
   ios_kernel_t *const kernel = es->base.kernel;
   uint64_t required_ios;

   /* IOS always reloads first, into the version that the title is for, even when that runs. Once
    * it has, the title is launched again, and the PPC starts. */
   const int64_t fd = fs_core_open(&kernel->fs, IOS_PID_KERNEL, IOS_PID_KERNEL, LAUNCH_FILE_PATH,
         NAND_FS_READ, &ticks);
   if (fd >= 0)
   {
      fs_core_close(&kernel->fs, (uint64_t)fd, &ticks);
      return launch_after_reload(es, tmd, ticket, ticks);
   }

   if (write_launch_file(kernel, tmd, &ticks) != IPC_SUCCESS)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "LaunchPPCTitle: Failed to write launch file");
      return false;
   }
   required_ios = es_tmd_ios_id(tmd);
   if (!core_is_running(kernel->system))
      return ios_es_launch_title(kernel, required_ios, true);
   ct_remove_event(kernel->timing, s_event_reload_ios);
   ct_schedule_event(kernel->timing, (int64_t)ticks, s_event_reload_ios, required_ios,
         CT_FROM_CPU);
   return true;
}

static bool launch_ppc_title(es_device_t *es, uint64_t title_id)
{
   ios_kernel_t *const kernel = es->base.kernel;
   uint64_t ticks             = 0;
   es_blob_t tmd              = {NULL, 0};
   es_blob_t ticket           = {NULL, 0};
   bool launched              = false;

   es_find_tmd(&kernel->es, title_id, &tmd, &ticks);
   es_find_ticket(&kernel->es, title_id, ES_ANY_TICKET_VERSION, &ticket);
   if (es_tmd_is_valid(&tmd) && es_ticket_is_valid(&ticket))
      launched = launch_installed_ppc_title(es, &tmd, &ticket, ticks);
   else
   {
      if (title_id == WII_SYSTEM_MENU_TITLE)
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Could not launch the Wii Menu because it is missing from the NAND.\n"
               "The emulated software will likely hang now.");
      else
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Could not launch title %08x%08x because it is missing from the NAND.\n"
               "The emulated software will likely hang now.", (unsigned)(title_id >> 32),
               (unsigned)title_id);
      /* Leaving a disc's game for the Wii Menu would hang on a black screen, as only the disc is
       * there. The frontend closes the game instead, as a Wii returns to its menu. */
      libretro_request_shutdown();
   }
   es_blob_free(&ticket);
   es_blob_free(&tmd);
   return launched;
}

bool ios_es_launch_title(ios_kernel_t *kernel, uint64_t title_id, bool hang_ppc)
{
   es_device_t *const es = es_device_of(kernel);

   if (!es)
      return false;
   es_clear_active_title(&kernel->es);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "Launching title %08x%08x...", (unsigned)(title_id >> 32), (unsigned)title_id);

   if ((title_id == SHOP_TITLE || title_id == KOREAN_SHOP_TITLE)
         && iosc_has_default_id(&kernel->iosc))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "Refusing to launch the shop channel with default device credentials");
      common_msg_alert(false, COMMON_MSG_CRITICAL, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "You cannot use the Wii Shop Channel without using your own device credentials."
            "\nPlease refer to the NAND usage guide for setup instructions: "
            "https://dolphin-emu.org/docs/guides/nand-usage-guide/");
      /* Back to the system menu, which an error would likely crash. It is there for anyone who has
       * the shop, and ES does that when it refuses a title for its rights. */
      title_id = WII_SYSTEM_MENU_TITLE;
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "Launching title %08x%08x...", (unsigned)(title_id >> 32), (unsigned)title_id);
   }

   if (es_title_is_type(title_id, ES_TITLE_SYSTEM) && title_id != WII_SYSTEM_MENU_TITLE)
      return launch_ios(es, title_id, hang_ppc);
   return launch_ppc_title(es, title_id);
}

int32_t ios_es_verify_disc(ios_kernel_t *kernel, const es_blob_t *tmd, const es_blob_t *ticket)
{
   uint64_t title_id;
   int32_t ret;

   es_clear_active_title(&kernel->es);
   if (!es_tmd_is_valid(tmd) || !es_ticket_is_valid(ticket))
      return ES_EINVAL;
   title_id = es_tmd_title_id(tmd);
   if (title_id != es_ticket_title_id(ticket))
      return ES_EINVAL;

   set_active_title(es_device_of(kernel), tmd, ticket, DISC_PLATFORM_WII_DISC);

   /* The signatures are not checked, for the sake of games that were changed */
   ret = es_install_disc_tmd(&kernel->es, tmd);
   if (ret != IPC_SUCCESS)
      return ret;
   if (!set_ppc_user_to_active_title(kernel))
      return ES_SHORT_READ;
   return es_create_data_directory(&kernel->es, title_id, kernel->ppc_uid, kernel->ppc_gid);
}

/* The title in the launch file, for which IOS was reloaded; false when there is none */
static bool read_launch_file(nand_fs_t *nand, uint64_t *title_id)
{
   uint32_t size = 0;
   uint32_t fd;
   bool read;

   if (nand_fs_open(nand, LAUNCH_FILE_PATH, NAND_FS_READ, &fd) != NAND_FS_SUCCESS)
      return false;
   read = nand_fs_read(nand, fd, title_id, sizeof(*title_id), &size) == NAND_FS_SUCCESS
         && size == sizeof(*title_id);
   nand_fs_close(nand, fd);
   return read;
}

/* ES is up, after which the PPC can use IOS */
static void finish_init(ios_kernel_t *kernel)
{
   uint64_t title_id;

   if (!es_device_of(kernel))
      return;
   ios_kernel_init_ipc(kernel);
   if (read_launch_file(kernel->nand, &title_id))
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS, __FILE__, __LINE__,
            "Re-launching title %08x%08x after IOS reload.", (unsigned)(title_id >> 32),
            (unsigned)title_id);
      ios_es_launch_title(kernel, title_id, false);
   }
}

static void finish_init_event(core_system_t *system, uint64_t userdata, int64_t cycles_late)
{
   (void)userdata;
   (void)cycles_late;
   finish_init(core_system_ios(system));
}

static void reload_ios_event(core_system_t *system, uint64_t title_id, int64_t cycles_late)
{
   (void)cycles_late;
   ios_es_launch_title(core_system_ios(system), title_id, true);
}

static void bootstrap_ppc_event(core_system_t *system, uint64_t userdata, int64_t cycles_late)
{
   es_device_t *const es = es_device_of(core_system_ios(system));

   (void)userdata;
   (void)cycles_late;
   if (es)
      bootstrap_ppc(es);
}

void ios_es_register_events(core_timing_t *timing)
{
   s_event_finish_init   = ct_register_event(timing, "IOS-ESFinishInit", finish_init_event);
   s_event_reload_ios    =
         ct_register_event(timing, "IOS-ESReloadIOSForPPCLaunch", reload_ios_event);
   s_event_bootstrap_ppc =
         ct_register_event(timing, "IOS-ESBootstrapPPCForLaunch", bootstrap_ppc_event);
}

void ios_es_start(ios_kernel_t *kernel)
{
   if (!core_is_running(kernel->system))
   {
      finish_init(kernel);
      return;
   }
   ct_remove_event(kernel->timing, s_event_finish_init);
   ct_schedule_event(kernel->timing, (int64_t)boot_ticks(ios_kernel_version(kernel)),
         s_event_finish_init, 0, CT_FROM_CPU);
}

/* The device */

static es_context_t *find_context(es_device_t *es, uint32_t fd)
{
   unsigned i;
   for (i = 0; i < ES_NUM_CONTEXTS; i++)
   {
      if (es->contexts[i].active && es->contexts[i].ipc_fd == (int32_t)fd)
         return &es->contexts[i];
   }
   return NULL;
}

static ios_reply_t es_device_open(ios_device_t *device, const ios_open_request_t *request)
{
   es_device_t *const es = (es_device_t*)device;
   unsigned i;

   for (i = 0; i < ES_NUM_CONTEXTS; i++)
   {
      es_context_t *const context = &es->contexts[i];
      if (context->active)
         continue;
      context->active = true;
      context->uid    = request->uid;
      context->gid    = request->gid;
      context->ipc_fd = (int32_t)request->base.fd;
      return ios_device_open(device);
   }
   return ios_reply(ES_FD_EXHAUSTED);
}

static ios_reply_t es_device_close(ios_device_t *device, uint32_t fd)
{
   es_context_t *const context = find_context((es_device_t*)device, fd);
   if (!context)
      return ios_reply(ES_EINVAL);
   context->active = false;
   context->ipc_fd = -1;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__, "ES: Close");
   return ios_device_close(device);
}

/* Whether the user can change it: the system menu, or in IOS62 the Wii U Transfer Tool, the Wii
 * System Transfer and what the latter is in wagoncompat */
static int32_t check_can_set_uid(const ios_kernel_t *kernel, es_uid_map_t *uid_map, uint32_t uid)
{
   const uint32_t menu_uid = es_uid_map_get(uid_map, kernel->nand, WII_SYSTEM_MENU_TITLE);
   if (!menu_uid)
      return ES_SHORT_READ;
   if (uid == menu_uid)
      return IPC_SUCCESS;
   if (ios_kernel_version(kernel) == 62)
   {
      const uint64_t title_id = es_active_title_id(&kernel->es) | 0xff;
      if (title_id == UINT64_C(0x00010001484353ff) || title_id == UINT64_C(0x00010001484354ff)
            || title_id == UINT64_C(0x0001000848435aff))
         return IPC_SUCCESS;
   }
   return ES_EINVAL;
}

static ios_reply_t set_uid(ios_kernel_t *kernel, uint32_t uid, const es_request_t *request)
{
   /* Only what it takes to find the TMD: the usual time is not enough to do that, and too much to
    * emulate at full speed */
   uint64_t ticks = 0;
   es_blob_t tmd  = {NULL, 0};
   es_uid_map_t uid_map;
   uint64_t title_id;
   int32_t ret;

   if (!es_request_has(request, 1, 0) || request->in[0].size != 8)
      return ios_reply(ES_EINVAL);
   title_id = mem_read_u64(request->memory, request->in[0].address);

   es_uid_map_load(&uid_map, &kernel->fs, NULL);
   ret = check_can_set_uid(kernel, &uid_map, uid);
   if (ret < 0)
   {
      es_uid_map_free(&uid_map);
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "SetUID: Permission check failed with error %d", (int)ret);
      return ios_reply(ret);
   }

   es_find_tmd(&kernel->es, title_id, &tmd, &ticks);
   if (!es_tmd_is_valid(&tmd))
      ret = FS_ENOENT;
   else if (!set_ppc_user(kernel, &uid_map, &tmd))
      ret = ES_SHORT_READ;
   es_blob_free(&tmd);
   es_uid_map_free(&uid_map);
   return ios_reply_after(ret, ticks);
}

/* IOS replies when a launch fails, and otherwise only acknowledges the request, as the next IOS
 * does when it starts. This device and its kernel can be gone after it. */
static ios_reply_t launch_reply(bool launched)
{
   return launched ? ios_reply_none() : ios_reply(FS_ENOENT);
}

static ios_reply_t launch(ios_kernel_t *kernel, const es_request_t *request)
{
   uint64_t title_id;

   if (!es_request_has(request, 2, 0))
      return ios_reply(ES_EINVAL);
   title_id = mem_read_u64(request->memory, request->in[0].address);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "IOCTL_ES_LAUNCH %08x%08x", (unsigned)(title_id >> 32), (unsigned)title_id);
   /* An IOS can be installed that is not emulated */
   if (!ios_title_is_emulated(title_id))
      return ios_reply(FS_ENOENT);
   return launch_reply(ios_es_launch_title(kernel, title_id, false));
}

static ios_reply_t launch_bc(ios_kernel_t *kernel, const es_request_t *request)
{
   /* IOS refuses it at a GameCube's clock, which is what MIOS has */
   if (!es_request_has(request, 0, 0) || ios_kernel_version(kernel) == IOS_VERSION_MIOS)
      return ios_reply(ES_EINVAL);
   return launch_reply(ios_es_launch_title(kernel, BC_TITLE, false));
}

/* Whether a game found no ticket for the Wii Menu, as only the disc is there. One that goes back
 * to it (HOME menu, OSReturnToMenu) asks for that first and hangs on a black screen without. */
static bool is_return_to_missing_menu(const es_request_t *request, int32_t result)
{
   return request->command == ES_COMMAND_GET_VIEW_COUNT && result == IPC_SUCCESS
         && mem_read_u64(request->memory, request->in[0].address) == WII_SYSTEM_MENU_TITLE
         && !mem_read_u32(request->memory, request->out[0].address);
}

static ios_reply_t es_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   ios_kernel_t *const kernel  = device->kernel;
   es_context_t *const context = find_context((es_device_t*)device, request->base.fd);
   ios_reply_t reply           = ios_reply(IPC_SUCCESS);
   es_request_t es_request;

   if (!context)
      return ios_reply(ES_EINVAL);
   es_request.memory    = kernel->memory;
   es_request.command   = request->request;
   es_request.in        = request->in_vectors;
   es_request.in_count  = request->num_in;
   es_request.out       = request->io_vectors;
   es_request.out_count = request->num_io;
   es_request.ticks     = reply.reply_delay_ticks;

   switch (request->request)
   {
      case ES_COMMAND_LAUNCH:
         return launch(kernel, &es_request);
      case ES_COMMAND_LAUNCH_BC:
         return launch_bc(kernel, &es_request);
      case ES_COMMAND_SET_UID:
         return set_uid(kernel, context->uid, &es_request);
      case 0x41:
      case 0x42:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "IOS-ES: Unimplemented ioctlv %#x (%u in vectors, %u io vectors)",
               (unsigned)request->request, (unsigned)request->num_in, (unsigned)request->num_io);
         ios_ioctlv_dump_unknown(request, kernel->memory, device->name, COMMON_LOG_IOS_ES,
               COMMON_LOG_LERROR);
         return ios_reply(IPC_EINVAL);
   }

   reply.return_value      = es_core_ioctlv(&kernel->es, context, &es_request);
   reply.reply_delay_ticks = es_request.ticks;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__, "Command %#x: Result %d",
         (unsigned)request->request, (int)reply.return_value);
   if (is_return_to_missing_menu(&es_request, reply.return_value))
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "The Wii Menu is not installed; asking the frontend to close the game");
      libretro_request_shutdown();
   }
   return reply;
}

static void es_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   es_device_t *const es = (es_device_t*)device;
   uint32_t length;
   unsigned i;

   ios_device_do_state(device, p);
   es_core_do_state(&device->kernel->es, p);
   for (i = 0; i < ES_NUM_CONTEXTS; i++)
      es_context_do_state(&es->contexts[i], p);

   length = (uint32_t)strlen(es->boot_content_path);
   POINTER_WRAP_DO(p, length);
   if (length >= sizeof(es->boot_content_path))
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, es->boot_content_path, length);
   es->boot_content_path[length] = '\0';
}

static void es_device_destroy(ios_device_t *device)
{
   es_device_t *const es = (es_device_t*)device;
   unsigned i;
   for (i = 0; i < ES_NUM_CONTEXTS; i++)
      es_transfer_free(&es->contexts[i].transfer);
   free(es);
}

ios_device_t *ios_es_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      es_device_destroy, es_device_do_state, es_device_open, es_device_close, NULL, NULL, NULL,
      NULL, es_device_ioctlv, NULL, false
   };
   es_device_t *const es = (es_device_t*)calloc(1, sizeof(*es));
   unsigned i;

   if (!es)
      return NULL;
   ios_device_init(&es->base, &ops, kernel, "/dev/es", IOS_DEVICE_STATIC);
   for (i = 0; i < ES_NUM_CONTEXTS; i++)
      es->contexts[i].ipc_fd = -1;
   es->first_title = true;
   return &es->base;
}
