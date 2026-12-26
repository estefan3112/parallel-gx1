/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/WFS/WFSI.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <crypto/crypto.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/WFS/WFSSRV.h"
#include "Core/IOS/WFS/WfsArchive.h"

enum
{
   IOCTL_WFSI_IMPORT_TITLE_INIT = 0x02,
   IOCTL_WFSI_PREPARE_CONTENT = 0x03,
   IOCTL_WFSI_IMPORT_CONTENT = 0x04,
   IOCTL_WFSI_IMPORT_CONTENT_END = 0x05,
   IOCTL_WFSI_FINALIZE_TITLE_INSTALL = 0x06,
   IOCTL_WFSI_DELETE_TITLE = 0x17,
   IOCTL_WFSI_CHANGE_TITLE = 0x18,
   IOCTL_WFSI_GET_VERSION = 0x1b,
   IOCTL_WFSI_IMPORT_TITLE_CANCEL = 0x2f,
   IOCTL_WFSI_INIT = 0x81,
   IOCTL_WFSI_SET_DEVICE_NAME = 0x82,
   IOCTL_WFSI_PREPARE_PROFILE = 0x86,
   IOCTL_WFSI_IMPORT_PROFILE = 0x87,
   IOCTL_WFSI_IMPORT_PROFILE_END = 0x88,
   IOCTL_WFSI_APPLY_TITLE_PROFILE = 0x89,
   IOCTL_WFSI_GET_TMD = 0x8a,
   IOCTL_WFSI_GET_TMD_ABSOLUTE = 0x8b,
   IOCTL_WFSI_SET_FST_BUFFER = 0x8e,
   IOCTL_WFSI_NOOP = 0x8f,
   IOCTL_WFSI_LOAD_DOL = 0x90,
   IOCTL_WFSI_FINALIZE_PATCH_INSTALL = 0x91,
   IOCTL_WFSI_CHECK_HAS_SPACE = 0x95
};

/* What is installed: a title of its own, or one of two kinds of patch */
#define WFSI_NOT_A_PATCH 0u
#define WFSI_PATCH_1 1u
#define WFSI_PATCH_2 2u

/* No ticket for the title */
#define WFSI_ENOTICKET -11028

/* Room for a drive's name, which paths begin with */
#define WFSI_DEVICE_NAME_SIZE 64

/* A title and its group; both IDs are characters in paths, the title's its lower half */
typedef struct wfsi_title
{
   uint64_t id;
   uint16_t group;
   char name[5];
   char group_name[3];
} wfsi_title_t;

typedef struct wfsi_device
{
   ios_device_t base;
   char device_name[WFSI_DEVICE_NAME_SIZE];

   wfsi_title_t current;
   wfsi_title_t import;
   es_blob_t tmd; /* of the import */
   uint32_t patch_type; /* WFSI_* */
   /* From the import's start: the next profile that is applied leaves the temporary files */
   bool continue_install;

   struct aes_ctx aes;
   uint8_t iv[AES_BLOCK_SIZE];
   bool has_key;
   wfs_archive_t archive;
   char extract_path[WFS_PATH_SIZE];
} wfsi_device_t;

/* ---- Paths */

static void make_title(wfsi_title_t *title, uint64_t id, uint16_t group)
{
   title->id            = id;
   title->group         = group;
   title->name[0]       = (char)(id >> 24);
   title->name[1]       = (char)(id >> 16);
   title->name[2]       = (char)(id >> 8);
   title->name[3]       = (char)id;
   title->name[4]       = '\0';
   title->group_name[0] = (char)(group >> 8);
   title->group_name[1] = (char)group;
   title->group_name[2] = '\0';
}

/* The host's path of what is at a path of the drive, all in native: the parts fit WFS_PATH_SIZE */
static const char *drive_path(const wfsi_device_t *wfsi, wfs_native_path_t *native,
      const char *format, ...)
{
   char path[WFS_PATH_SIZE];
   const size_t length = (size_t)snprintf(path, sizeof(path), "/vol/%s/", wfsi->device_name);
   va_list args;
   va_start(args, format);
   vsnprintf(path + length, sizeof(path) - length, format, args);
   va_end(args);
   return wfs_native_path(path, native);
}

/* The same for what is in a title's folder: sub, from the slash on */
static const char *title_path(const wfsi_device_t *wfsi, wfs_native_path_t *native,
      const wfsi_title_t *title, const char *sub)
{
   return drive_path(wfsi, native, "title/%s/%s%s", title->group_name, title->name, sub);
}

/* The folder at a path, with those above it */
static void make_dir(const wfs_native_path_t *native)
{
   common_file_create_full_path(native->path);
   common_file_create_dir(native->path);
}

/* Within the current title's folder */
static void move_in_title(const wfsi_device_t *wfsi, const char *from, const char *to,
      bool is_folder)
{
   wfs_native_path_t *const native = (wfs_native_path_t*)malloc(2 * sizeof(*native));
   if (!native)
      return;
   title_path(wfsi, &native[0], &wfsi->current, from);
   title_path(wfsi, &native[1], &wfsi->current, to);
   if (is_folder)
      common_file_move_with_overwrite(native[0].path, native[1].path);
   else
      common_file_rename(native[0].path, native[1].path);
   free(native);
}

/* ---- The import */

static void extract_file(void *user, const char *name, const uint8_t *data, size_t size)
{
   const wfsi_device_t *const wfsi = (const wfsi_device_t*)user;
   wfs_native_path_t native;
   char path[WFS_PATH_SIZE];
   const size_t length = strlcpy(path, wfsi->extract_path, sizeof(path));
   RFILE *file         = NULL;

   if (length + 1 + strlen(name) < sizeof(path))
   {
      path[length] = '/';
      strlcpy(path + length + 1, name, sizeof(path) - length - 1);
      common_file_create_full_path(wfs_native_path(path, &native));
      file = rfile_open(native.path, "wb");
   }
   if (!file || !rfile_write(file, data, size))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "Could not extract %s", name);
   rfile_close(file);
}

/* native is room for their paths */
static void delete_temporary_files(const wfsi_device_t *wfsi, uint64_t title_id,
      wfs_native_path_t *native)
{
   common_file_delete(drive_path(wfsi, native, "tmp/%016" PRIx64 ".ini", title_id));
   common_file_delete(drive_path(wfsi, native, "tmp/%016" PRIx64 ".ppcini", title_id));
}

static void cancel_title_import(wfsi_device_t *wfsi, bool continue_install)
{
   wfs_native_path_t native;
   wfsi->archive.size = 0;
   if (!continue_install)
      common_file_delete_dir_recursively(drive_path(wfsi, &native, "_install"));
   delete_temporary_files(wfsi, wfsi->import.id, &native);
}

static void cancel_patch_import(wfsi_device_t *wfsi, bool continue_install)
{
   wfs_native_path_t native;
   wfsi->archive.size = 0;
   if (!continue_install)
   {
      common_file_delete_dir_recursively(title_path(wfsi, &native, &wfsi->current, "/_patch"));
      /* the program that import_init put aside */
      if (wfsi->patch_type == WFSI_PATCH_2)
         move_in_title(wfsi, "/content/_default.dol", "/content/default.dol", false);
   }
   delete_temporary_files(wfsi, wfsi->current.id, &native);
}

static int32_t import_init(wfsi_device_t *wfsi, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = wfsi->base.kernel->memory;
   const uint32_t tmd_address           = mem_read_u32(memory, request->buffer_in);
   const uint32_t tmd_size              = mem_read_u32(memory, request->buffer_in + 4);
   es_blob_t ticket                     = { NULL, 0 };
   uint8_t key[16];
   uint8_t *tmd;

   wfsi->patch_type       = mem_read_u32(memory, request->buffer_in + 32);
   wfsi->continue_install = mem_read_u32(memory, request->buffer_in + 36) != 0;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "IOCTL_WFSI_IMPORT_TITLE_INIT: patch type %u, continue install: %d",
         (unsigned)wfsi->patch_type, wfsi->continue_install);

   if (wfsi->patch_type == WFSI_PATCH_2)
      move_in_title(wfsi, "/content/default.dol", "/content/_default.dol", false);

   if (!es_tmd_is_valid_size(tmd_size))
      return IPC_EINVAL;
   /* read straight from the console's memory */
   tmd = es_blob_resize(&wfsi->tmd, tmd_size);
   if (tmd)
      mem_copy_from_emu(memory, tmd, tmd_address, tmd_size);
   if (!es_tmd_is_valid(&wfsi->tmd))
      return IPC_EINVAL;

   es_find_ticket(&wfsi->base.kernel->es, es_tmd_title_id(&wfsi->tmd), ES_ANY_TICKET_VERSION,
         &ticket);
   if (!es_ticket_is_valid(&ticket))
   {
      es_blob_free(&ticket);
      return WFSI_ENOTICKET;
   }
   es_ticket_title_key(&ticket, wfsi->base.kernel->iosc.is_devkit, key);
   es_blob_free(&ticket);
   aes_init(&wfsi->aes, key, sizeof(key));
   wfsi->has_key = true;

   make_title(&wfsi->import, es_tmd_title_id(&wfsi->tmd), es_tmd_group_id(&wfsi->tmd));
   if (wfsi->patch_type == WFSI_PATCH_1)
      cancel_patch_import(wfsi, wfsi->continue_install);
   else if (wfsi->patch_type == WFSI_NOT_A_PATCH)
      cancel_title_import(wfsi, wfsi->continue_install);
   return IPC_SUCCESS;
}

static int32_t import_prepare(wfsi_device_t *wfsi, const ios_ioctl_request_t *request)
{
   const uint32_t id = mem_read_u32(wfsi->base.kernel->memory, request->buffer_in + 8);
   es_content_t content;
   if (!es_tmd_find_content(&wfsi->tmd, id, &content))
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "Import: content id %08x not found", (unsigned)id);
      return WFS_EINVAL;
   }
   /* The IV starts as the content's index */
   memset(wfsi->iv, 0, sizeof(wfsi->iv));
   wfsi->iv[0]        = (uint8_t)(content.index >> 8);
   wfsi->iv[1]        = (uint8_t)content.index;
   wfsi->archive.size = 0;
   return IPC_SUCCESS;
}

/* Data that is not in the console's memory, or that there is no key for yet, is not imported */
static int32_t import_content(wfsi_device_t *wfsi, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = wfsi->base.kernel->memory;
   const uint32_t address               = mem_read_u32(memory, request->buffer_in + 0x10);
   const uint32_t size                  = mem_read_u32(memory, request->buffer_in + 0x14);
   const uint8_t *encrypted;
   uint8_t *decrypted;

   if (size == 0)
      return IPC_SUCCESS;
   if (!wfsi->has_key)
      return WFS_EINVAL;
   encrypted = mem_get_pointer_for_range(memory, address, size);
   /* Decrypted straight onto the end of the archive; a ragged size is left zeroed */
   decrypted = encrypted ? wfs_archive_append(&wfsi->archive, size) : NULL;
   if (!decrypted)
      return WFS_EINVAL;
   if (size % AES_BLOCK_SIZE == 0)
      aes_cbc_decrypt(&wfsi->aes, wfsi->iv, encrypted, decrypted, size);
   return IPC_SUCCESS;
}

/* The folders an import goes to */
static void apply_profile(wfsi_device_t *wfsi)
{
   static const char *const folders[] = { "work", "meta", "save" };
   wfs_native_path_t native;
   unsigned i;

   if (wfsi->patch_type != WFSI_NOT_A_PATCH)
   {
      snprintf(wfsi->extract_path, sizeof(wfsi->extract_path),
            "/vol/%s/title/%s/%s/_patch/content", wfsi->device_name, wfsi->current.group_name,
            wfsi->current.name);
      wfs_native_path(wfsi->extract_path, &native);
      make_dir(&native);
      return;
   }

   if (!wfsi->continue_install)
      common_file_delete_dir_recursively(drive_path(wfsi, &native, "_install"));
   snprintf(wfsi->extract_path, sizeof(wfsi->extract_path), "/vol/%s/_install/%s/content",
         wfsi->device_name, wfsi->import.name);
   wfs_native_path(wfsi->extract_path, &native);
   make_dir(&native);
   for (i = 0; i < 3; i++)
      common_file_create_dir(
            drive_path(wfsi, &native, "_install/%s/%s", wfsi->import.name, folders[i]));
   drive_path(wfsi, &native, "title/%s", wfsi->import.group_name);
   make_dir(&native);
}

static void finalize_patch(const wfsi_device_t *wfsi)
{
   move_in_title(wfsi, "/_patch", "", true);
}

static void install_title(const wfsi_device_t *wfsi)
{
   wfs_native_path_t *const native = (wfs_native_path_t*)malloc(2 * sizeof(*native));
   if (native)
      common_file_rename(drive_path(wfsi, &native[0], "_install/%s", wfsi->import.name),
            title_path(wfsi, &native[1], &wfsi->import, ""));
   free(native);
}

static int32_t finalize_title(wfsi_device_t *wfsi)
{
   const bool is_patch             = wfsi->patch_type != WFSI_NOT_A_PATCH;
   const wfsi_title_t *const title = is_patch ? &wfsi->current : &wfsi->import;
   wfs_native_path_t native;

   if (wfsi->patch_type > WFSI_PATCH_2)
      return WFS_EINVAL;
   if (wfsi->patch_type == WFSI_PATCH_2)
   {
      /* The program that was put aside goes to the patch, whose files then go over the title's */
      common_file_delete(title_path(wfsi, &native, title, "/content/default.dol"));
      common_file_create_dir(title_path(wfsi, &native, title, "/_patch"));
      common_file_create_dir(title_path(wfsi, &native, title, "/_patch/content"));
      move_in_title(wfsi, "/content/_default.dol", "/_patch/content/default.dol", false);
      finalize_patch(wfsi);
   }
   if (is_patch)
      common_file_delete_dir_recursively(title_path(wfsi, &native, title, "/_patch"));
   else
      install_title(wfsi);

   drive_path(wfsi, &native, "title/%s/%s/meta/%016" PRIx64 ".tmd", title->group_name,
         title->name, wfsi->import.id);
   filestream_write_file(native.path, wfsi->tmd.bytes, (int64_t)wfsi->tmd.size);
   return IPC_SUCCESS;
}

static int32_t cancel_import(wfsi_device_t *wfsi, bool continue_install)
{
   int32_t result = IPC_SUCCESS;
   if (wfsi->patch_type == WFSI_NOT_A_PATCH)
      cancel_title_import(wfsi, continue_install);
   else if (wfsi->patch_type <= WFSI_PATCH_2)
      cancel_patch_import(wfsi, continue_install);
   else
      result = WFS_EINVAL;
   es_blob_free(&wfsi->tmd);
   return result;
}

/* ---- The current title */

static int32_t wfsi_init(wfsi_device_t *wfsi)
{
   const es_core_t *const es = &wfsi->base.kernel->es;
   es_blob_t tmd             = { NULL, 0 };
   bool is_installed;
   if (!es->active)
      return IPC_EINVAL;
   es_find_tmd(es, es_active_title_id(es), &tmd, NULL);
   is_installed = es_tmd_is_valid(&tmd);
   if (is_installed)
      make_title(&wfsi->current, es_tmd_title_id(&tmd), es_tmd_group_id(&tmd));
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFSI_INIT: The title is not installed.");
   es_blob_free(&tmd);
   return is_installed ? IPC_SUCCESS : IPC_EINVAL;
}

static int32_t change_title(wfsi_device_t *wfsi, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = wfsi->base.kernel->memory;
   ios_device_t *const wfssrv = ios_kernel_find_device(wfsi->base.kernel, "/dev/usb/wfssrv");
   char home[WFS_PATH_SIZE];

   /* TODO: Handle permissions */
   make_title(&wfsi->current, mem_read_u64(memory, request->buffer_in),
         mem_read_u16(memory, request->buffer_in + 0x1C));
   if (!wfssrv)
      return -3;
   snprintf(home, sizeof(home), "/vol/%s/title/%s/%s/", wfsi->device_name,
         wfsi->current.group_name, wfsi->current.name);
   ios_wfssrv_set_home(wfssrv, home);
   return IPC_SUCCESS;
}

/* The TMD of a title's part, read straight into the console's memory where the request has a place
 * for it, and its size */
static int32_t get_tmd(const wfsi_device_t *wfsi, const ios_ioctl_request_t *request,
      const wfsi_title_t *title)
{
   memory_manager_t *const memory = wfsi->base.kernel->memory;
   const uint64_t subtitle_id     = mem_read_u64(memory, request->buffer_in);
   const uint32_t address         = mem_read_u32(memory, request->buffer_in + 24);
   int32_t result                 = IPC_SUCCESS;
   uint32_t size                  = 0;
   wfs_native_path_t native;
   RFILE *file;

   drive_path(wfsi, &native, "title/%s/%s/meta/%016" PRIx64 ".tmd", title->group_name,
         title->name, subtitle_id);
   file = rfile_open(native.path, "rb");
   if (!file)
      result = WFS_ENOENT;
   else
   {
      size = (uint32_t)rfile_size(file);
      if (address)
      {
         uint8_t *const tmd = mem_get_pointer_for_range(memory, address, size);
         if (!tmd || !rfile_read(file, tmd, size))
            result = WFS_EINVAL;
      }
      rfile_close(file);
   }
   mem_write_u32(memory, size, request->buffer_out);
   return result;
}

/* The same for a program of the title's, as much as there is room for */
static int32_t load_dol(const wfsi_device_t *wfsi, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = wfsi->base.kernel->memory;
   const uint32_t room            = mem_read_u32(memory, request->buffer_in + 0x14);
   const uint32_t address         = mem_read_u32(memory, request->buffer_in + 0x18);
   const uint16_t extension       = mem_read_u16(memory, request->buffer_in + 0x1e);
   wfs_native_path_t native;
   char name[32] = "/content/default.dol";
   uint32_t size;
   RFILE *file;

   if (extension != 0)
      snprintf(name, sizeof(name), "/content/extension%u.dol", (unsigned)extension);
   file = rfile_open(title_path(wfsi, &native, &wfsi->current, name), "rb");
   if (!file)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFSI_LOAD_DOL: no such file or directory: %s", name);
      return WFS_ENOENT;
   }
   size = (uint32_t)rfile_size(file);
   if (address == 0)
      /* the size there has to be room for, in the input */
      mem_write_u32(memory, size, request->buffer_in + 0x14);
   else
   {
      uint8_t *const dol = mem_get_pointer_for_range(memory, address, room);
      if (!dol)
      {
         rfile_close(file);
         return WFS_EINVAL;
      }
      filestream_read(file, dol, room);
   }
   rfile_close(file);
   mem_write_u32(memory, size, request->buffer_out);
   return IPC_SUCCESS;
}

/* ---- The device */

static ios_reply_t wfsi_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   wfsi_device_t *const wfsi      = (wfsi_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   int32_t result                 = IPC_SUCCESS;

   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_IOS_WFS, __FILE__, __LINE__, "WFSI ioctl %#x",
         (unsigned)request->request);
   switch (request->request)
   {
      case IOCTL_WFSI_IMPORT_TITLE_INIT:
         result = import_init(wfsi, request);
         break;

      case IOCTL_WFSI_PREPARE_PROFILE:
         snprintf(wfsi->extract_path, sizeof(wfsi->extract_path), "/vol/%s/tmp/",
               wfsi->device_name);
         result = import_prepare(wfsi, request);
         break;

      case IOCTL_WFSI_PREPARE_CONTENT:
         result = import_prepare(wfsi, request);
         break;

      case IOCTL_WFSI_IMPORT_PROFILE:
      case IOCTL_WFSI_IMPORT_CONTENT:
         result = import_content(wfsi, request);
         break;

      case IOCTL_WFSI_IMPORT_PROFILE_END:
      case IOCTL_WFSI_IMPORT_CONTENT_END:
         wfs_archive_extract(&wfsi->archive, extract_file, wfsi);
         /* it can be large */
         wfs_archive_free(&wfsi->archive);
         break;

      case IOCTL_WFSI_FINALIZE_TITLE_INSTALL:
         result = finalize_title(wfsi);
         break;

      case IOCTL_WFSI_FINALIZE_PATCH_INSTALL:
         if (wfsi->patch_type != WFSI_NOT_A_PATCH)
            finalize_patch(wfsi);
         break;

      case IOCTL_WFSI_DELETE_TITLE:
         /* Bytes 0-4: ??, 4-8: game id, 1c-1e: title id? */
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
               "IOCTL_WFSI_DELETE_TITLE: unimplemented");
         break;

      case IOCTL_WFSI_CHANGE_TITLE:
         result = change_title(wfsi, request);
         break;

      case IOCTL_WFSI_GET_VERSION:
         mem_write_u32(memory, 0x20, request->buffer_out);
         break;

      case IOCTL_WFSI_IMPORT_TITLE_CANCEL:
         result = cancel_import(wfsi, mem_read_u32(memory, request->buffer_in) != 0);
         break;

      case IOCTL_WFSI_INIT:
         result = wfsi_init(wfsi);
         break;

      case IOCTL_WFSI_SET_DEVICE_NAME:
         if (!wfs_guest_string(memory, request->buffer_in, 0, wfsi->device_name,
                  sizeof(wfsi->device_name)))
            result = WFS_EINVAL;
         break;

      case IOCTL_WFSI_APPLY_TITLE_PROFILE:
         apply_profile(wfsi);
         break;

      case IOCTL_WFSI_GET_TMD:
         result = get_tmd(wfsi, request, &wfsi->current);
         break;

      case IOCTL_WFSI_GET_TMD_ABSOLUTE:
      {
         wfsi_title_t title;
         make_title(&title, mem_read_u32(memory, request->buffer_in + 32),
               mem_read_u16(memory, request->buffer_in + 36));
         result = get_tmd(wfsi, request, &title);
         break;
      }

      case IOCTL_WFSI_SET_FST_BUFFER:
      case IOCTL_WFSI_NOOP:
         break;

      case IOCTL_WFSI_LOAD_DOL:
         result = load_dol(wfsi, request);
         break;

      case IOCTL_WFSI_CHECK_HAS_SPACE:
         /* TODO(wfs): implement this properly. 1 is returned if there is free space, 0 otherwise.
          *
          * WFSI builds a path depending on the import state
          *   /vol/VOLUME_ID/title/GROUP_ID/GAME_ID
          *   /vol/VOLUME_ID/_install/GAME_ID
          * then removes everything after the last path separator ('/')
          * it then calls WFSISrvGetFreeBlkNum (ioctl 0x5a, aliased to 0x5b) with that path.
          * If the ioctl fails, WFSI returns 0.
          * If the ioctl succeeds, WFSI returns 0 or 1 depending on the three u32s in the input
          * buffer and the three u32s returned by WFSSRV (TODO: figure out what it does) */
         result = 1;
         break;

      default:
         /* TODO(wfs): Should be returning an error. However until we have everything properly
          * stubbed it's easier to simulate the methods succeeding. */
         ios_ioctl_dump_unknown(request, memory, device->name, COMMON_LOG_IOS_WFS,
               COMMON_LOG_LWARNING);
         mem_memset(memory, request->buffer_out, 0, request->buffer_out_size);
         break;
   }
   return ios_reply(result);
}

static void wfsi_destroy(ios_device_t *device)
{
   wfsi_device_t *const wfsi = (wfsi_device_t*)device;
   es_blob_free(&wfsi->tmd);
   wfs_archive_free(&wfsi->archive);
   free(wfsi);
}

ios_device_t *ios_wfsi_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      wfsi_destroy, NULL, NULL, NULL, NULL, NULL, NULL, wfsi_ioctl, NULL, NULL, false
   };
   wfsi_device_t *const wfsi = (wfsi_device_t*)calloc(1, sizeof(*wfsi));
   if (!wfsi)
      return NULL;
   ios_device_init(&wfsi->base, &ops, kernel, "/dev/wfsi", IOS_DEVICE_STATIC);
   return &wfsi->base;
}
