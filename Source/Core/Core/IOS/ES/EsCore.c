/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/ES/EsCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lrc_hash.h>

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/WiiNand.h"

#define ES_PID 1
#define ES_PID_PPCBOOT 15
#define ES_PID_UNKNOWN 19
#define ES_FIRST_PPC_UID 0x1000u

#define ES_CERT_STORE_PATH "/sys/cert.sys"
#define ES_TEMP_TMD_PATH "/tmp/title.tmd"

/* The halves of a title's ID, as paths and messages have them */
#define ES_ID_HIGH(title_id) ((unsigned)((title_id) >> 32))
#define ES_ID_LOW(title_id) ((unsigned)((title_id) & 0xffffffffu))

/* What is for ES and its group alone, what others can read, and what is for a title alone */
static const nand_fs_modes_t es_private = { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE };
static const nand_fs_modes_t es_public  = { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ };
static const nand_fs_modes_t es_title_data = { NAND_FS_READ_WRITE, NAND_FS_NONE, NAND_FS_NONE };

/* What went wrong with a title, which is returned */
static int32_t es_fail(const char *what, uint64_t title_id, int32_t result)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__, "%s: title %08x%08x: %d",
         what, ES_ID_HIGH(title_id), ES_ID_LOW(title_id), (int)result);
   return result;
}

/* Files of the NAND's */

/* The whole of one, which is empty after a failure */
static int32_t es_load_file(nand_fs_t *nand, const char *path, es_blob_t *out)
{
   nand_fs_file_status_t status = { 0, 0 };
   uint32_t fd;
   uint32_t size;
   nand_fs_result_t result = nand_fs_open(nand, path, NAND_FS_READ, &fd);
   bool loaded;

   if (result != NAND_FS_SUCCESS)
   {
      es_blob_free(out);
      return nand_fs_ipc_result(result);
   }
   nand_fs_get_file_status(nand, fd, &status);
   loaded = !status.size || (es_blob_resize(out, status.size)
         && nand_fs_read(nand, fd, out->bytes, status.size, &size) == NAND_FS_SUCCESS
         && size == status.size);
   nand_fs_close(nand, fd);
   if (!loaded || !status.size)
      es_blob_free(out);
   return loaded ? IPC_SUCCESS : ES_SHORT_READ;
}

static int32_t es_write_and_close(nand_fs_t *nand, uint32_t fd, const uint8_t *data, size_t size)
{
   uint32_t written;
   const nand_fs_result_t result = nand_fs_write(nand, fd, data, (uint32_t)size, &written);
   nand_fs_close(nand, fd);
   return result == NAND_FS_SUCCESS ? IPC_SUCCESS : ES_EIO;
}

/* Over what is there from its start on, in a file that is made where there is none */
static int32_t es_save_file(nand_fs_t *nand, const char *path, nand_fs_modes_t modes,
      const uint8_t *data, size_t size)
{
   uint32_t fd;
   const nand_fs_result_t result = nand_fs_create_and_open(nand, 0, 0, path, modes, &fd);
   if (result != NAND_FS_SUCCESS)
      return nand_fs_ipc_result(result);
   return es_write_and_close(nand, fd, data, size);
}

static bool es_is_directory(nand_fs_t *nand, const char *path)
{
   nand_fs_metadata_t metadata;
   return nand_fs_get_metadata(nand, 0, 0, path, &metadata) == NAND_FS_SUCCESS
      && !metadata.is_file;
}

static const char *es_file_name(const char *path)
{
   const char *const separator = strrchr(path, '/');
   return separator ? separator + 1 : path;
}

/* Whether a name is of 8 characters and then the extension */
static bool es_has_extension(const char *name, const char *extension)
{
   return strlen(name) == 12 && !strcmp(name + 8, extension);
}

/* The first 8 characters of a name, half a title's ID in hexadecimal; false for others */
static bool es_parse_id(const char *name, uint32_t *id)
{
   char text[9];
   int i;
   for (i = 0; i < 8; i++)
   {
      if (!common_char_is_xdigit(name[i]))
         return false;
      text[i] = name[i];
   }
   text[8] = '\0';
   *id     = (uint32_t)strtoul(text, NULL, 16);
   return true;
}

/* What is of an import, "/import/00010001/12345678/content", or name in it */
static void es_import_path(uint64_t title_id, const char *name, char *out)
{
   snprintf(out, COMMON_NAND_PATH_SIZE, "/import/%08x/%08x/content%s%s", ES_ID_HIGH(title_id),
         ES_ID_LOW(title_id), name ? "/" : "", name ? name : "");
}

static void es_content_name(uint32_t content_id, char *out)
{
   snprintf(out, NAND_FS_MAX_FILE_NAME_LENGTH + 1, "%08x.app", (unsigned)content_id);
}

/* Deletes path if it is empty, and then each of the directories it is in */
static void es_delete_empty_directories(nand_fs_t *nand, const char *path)
{
   char directory[COMMON_NAND_PATH_SIZE];
   snprintf(directory, sizeof(directory), "%s", path);
   for (;;)
   {
      nand_fs_list_t entries;
      char *separator;
      const nand_fs_result_t result = nand_fs_read_directory(nand, 0, 0, directory, &entries);
      const bool is_empty           = entries.count == 0;
      nand_fs_list_free(&entries);
      if (((result == NAND_FS_SUCCESS && is_empty)
               || (result != NAND_FS_SUCCESS && result != NAND_FS_NOT_FOUND))
            && nand_fs_delete(nand, 0, 0, directory) != NAND_FS_SUCCESS)
         return;
      separator = strrchr(directory, '/');
      if (!separator || separator == directory)
         return;
      *separator = '\0';
   }
}

/* Finding what is installed */

static void es_find_tmd_at(fs_core_t *fs, const char *path, es_blob_t *tmd, uint64_t *ticks)
{
   nand_fs_file_status_t status = { 0, 0 };
   const int64_t fd             = fs_core_open(fs, 0, 0, path, NAND_FS_READ, ticks);

   if (fd < 0)
   {
      es_blob_free(tmd);
      return;
   }
   fs_core_get_status(fs, (uint64_t)fd, &status, ticks);
   es_blob_resize(tmd, status.size);
   if (tmd->size && fs_core_read(fs, (uint64_t)fd, tmd->bytes, status.size, ticks)
         != (int32_t)status.size)
      es_blob_free(tmd);
   fs_core_close(fs, (uint64_t)fd, ticks);
}

void es_find_tmd(const es_core_t *es, uint64_t title_id, es_blob_t *tmd, uint64_t *ticks)
{
   char path[COMMON_NAND_PATH_SIZE];
   common_nand_tmd_file_name(title_id, path, sizeof(path));
   es_find_tmd_at(es->fs, path, tmd, ticks);
}

static void es_ticket_path(uint64_t title_id, bool is_v1, char *out)
{
   if (is_v1)
      common_nand_v1_ticket_file_name(title_id, out, COMMON_NAND_PATH_SIZE);
   else
      common_nand_ticket_file_name(title_id, out, COMMON_NAND_PATH_SIZE);
}

void es_find_ticket(const es_core_t *es, uint64_t title_id, int version, es_blob_t *ticket)
{
   char path[COMMON_NAND_PATH_SIZE];
   int32_t result;
   es_ticket_path(title_id, version == 1, path);
   result = es_load_file(es->nand, path, ticket);
   /* Any there is, then, once there is no version 0 one to open */
   if (version == ES_ANY_TICKET_VERSION && result != IPC_SUCCESS && result != ES_SHORT_READ)
   {
      es_ticket_path(title_id, true, path);
      es_load_file(es->nand, path, ticket);
   }
}

/* The titles in /title or /import, where there is a directory for each upper half of an ID with
 * one for each lower half in it, or in /ticket, where the latter are files */
static void es_visit_titles(nand_fs_t *nand, const char *top, bool is_tickets,
      es_title_visitor_t visit, void *context)
{
   nand_fs_list_t types;
   bool keep_going = true;
   uint32_t i;

   if (nand_fs_read_directory(nand, 0, 0, top, &types) != NAND_FS_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "%s is not a directory", top);

   for (i = 0; keep_going && i < types.count; i++)
   {
      char directory[COMMON_NAND_PATH_SIZE];
      nand_fs_list_t titles;
      uint32_t type;
      uint32_t j;

      if (!es_parse_id(types.names[i], &type) || types.names[i][8])
         continue;
      snprintf(directory, sizeof(directory), "%s/%s", top, types.names[i]);
      nand_fs_read_directory(nand, 0, 0, directory, &titles);
      for (j = 0; keep_going && j < titles.count; j++)
      {
         const char *const name = titles.names[j];
         char path[COMMON_NAND_PATH_SIZE];
         uint32_t id;

         if (!es_parse_id(name, &id)
               || (is_tickets ? !es_has_extension(name, ".tik") && !es_has_extension(name, ".tv1")
                              : name[8] != '\0'))
            continue;
         snprintf(path, sizeof(path), "%.32s/%s", directory, name);
         if (es_is_directory(nand, path) == is_tickets)
            continue;
         keep_going = visit((uint64_t)type << 32 | id, context);
      }
      nand_fs_list_free(&titles);
   }
   nand_fs_list_free(&types);
}

void es_for_each_title(const es_core_t *es, es_title_visitor_t visit, void *context)
{
   es_visit_titles(es->nand, "/title", false, visit, context);
}

void es_for_each_ticket(const es_core_t *es, es_title_visitor_t visit, void *context)
{
   es_visit_titles(es->nand, "/ticket", true, visit, context);
}

/* Contents on the NAND */

bool es_content_path(const es_core_t *es, uint64_t title_id, const es_content_t *content,
      char *out, size_t out_size, uint64_t *ticks)
{
   int length;
   if (es_content_is_shared(content))
   {
      es_shared_map_t map;
      bool found;
      es_shared_map_load(&map, es->fs, ticks);
      found = es_shared_map_path(&map, content->sha1, out, out_size);
      es_shared_map_free(&map);
      return found;
   }
   length = snprintf(out, out_size, "/title/%08x/%08x/content/%08x.app", ES_ID_HIGH(title_id),
         ES_ID_LOW(title_id), (unsigned)content->id);
   return length >= 0 && (size_t)length < out_size;
}

bool es_is_content_stored(const es_core_t *es, uint64_t title_id, const es_content_t *content,
      bool check_hash)
{
   char path[COMMON_NAND_PATH_SIZE];
   uint32_t fd;
   bool ok = true;

   if (!es_content_path(es, title_id, content, path, sizeof(path), NULL)
         || nand_fs_open(es->nand, path, NAND_FS_READ, &fd) != NAND_FS_SUCCESS)
      return false;
   if (check_hash)
   {
      /* A part at a time rather than read whole */
      struct sha1_state sha1;
      nand_fs_file_status_t status = { 0, 0 };
      uint8_t digest[ES_SHA1_SIZE];
      uint8_t part[2048];
      uint32_t left;

      sha1_stream_init(&sha1);
      nand_fs_get_file_status(es->nand, fd, &status);
      for (left = status.size; ok && left;)
      {
         const uint32_t size = left < sizeof(part) ? left : (uint32_t)sizeof(part);
         uint32_t bytes      = 0;
         ok = nand_fs_read(es->nand, fd, part, size, &bytes) == NAND_FS_SUCCESS && bytes == size;
         sha1_stream_update(&sha1, part, bytes);
         left -= size;
      }
      ok = ok && sha1_stream_final(&sha1, digest)
         && !memcmp(digest, content->sha1, sizeof(digest));
   }
   nand_fs_close(es->nand, fd);
   return ok;
}

uint32_t es_stored_content_count(const es_core_t *es, const es_blob_t *tmd, bool check_hash)
{
   es_content_t content;
   uint32_t count = 0;
   unsigned i;
   for (i = 0; es_tmd_content(tmd, (uint16_t)i, &content); i++)
   {
      if (es_is_content_stored(es, es_tmd_title_id(tmd), &content, check_hash))
         count++;
      if (i == 0xffff)
         break;
   }
   return count;
}

uint32_t es_shared_content_count(const es_core_t *es)
{
   nand_fs_list_t entries;
   uint32_t count = 0;
   uint32_t i;
   nand_fs_read_directory(es->nand, 0, 0, "/shared1", &entries);
   for (i = 0; i < entries.count; i++)
   {
      char path[COMMON_NAND_PATH_SIZE];
      snprintf(path, sizeof(path), "/shared1/%s", entries.names[i]);
      if (es_has_extension(entries.names[i], ".app") && !es_is_directory(es->nand, path))
         count++;
   }
   nand_fs_list_free(&entries);
   return count;
}

/* Titles' directories */

static uint32_t es_title_uid(const es_core_t *es, uint64_t title_id)
{
   es_uid_map_t map;
   uint32_t uid;
   es_uid_map_load(&map, es->fs, NULL);
   uid = es_uid_map_get(&map, es->nand, title_id);
   es_uid_map_free(&map);
   return uid;
}

bool es_create_title_directories(const es_core_t *es, uint64_t title_id, uint16_t gid)
{
   nand_fs_t *const nand = es->nand;
   char path[COMMON_NAND_PATH_SIZE];
   char path_slash[COMMON_NAND_PATH_SIZE + 1];
   nand_fs_metadata_t metadata;
   nand_fs_result_t created;
   nand_fs_result_t result;

   common_nand_title_content_path(title_id, path, sizeof(path));
   snprintf(path_slash, sizeof(path_slash), "%s/", path);
   created = nand_fs_create_full_path(nand, 0, 0, path_slash, 0, es_public);
   result  = nand_fs_set_metadata(nand, 0, path, 0, 0, 0, es_private);
   if (created != NAND_FS_SUCCESS || result != NAND_FS_SUCCESS)
   {
      es_fail("Failed to create the content directory", title_id, nand_fs_ipc_result(result));
      return false;
   }

   common_nand_title_data_path(title_id, path, sizeof(path));
   result = nand_fs_get_metadata(nand, 0, 0, path, &metadata);
   if (result == NAND_FS_NOT_FOUND)
      result = nand_fs_create_directory(nand, 0, 0, path, 0, es_title_data);
   else if (result == NAND_FS_SUCCESS && metadata.is_file)
      result = NAND_FS_ALREADY_EXISTS;
   if (result == NAND_FS_SUCCESS)
      result = nand_fs_set_metadata(nand, 0, path, es_title_uid(es, title_id), gid, 0,
            es_title_data);
   if (result != NAND_FS_SUCCESS)
      es_fail("Failed to create the data directory", title_id, nand_fs_ipc_result(result));
   return result == NAND_FS_SUCCESS;
}

int32_t es_install_disc_tmd(const es_core_t *es, const es_blob_t *tmd)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   nand_fs_t *const nand   = es->nand;
   es_blob_t installed     = { NULL, 0 };
   char path[COMMON_NAND_PATH_SIZE];
   nand_fs_result_t result;
   int32_t ret;
   bool is_installed;

   es_find_tmd(es, title_id, &installed, NULL);
   is_installed = es_tmd_is_valid(&installed);
   es_blob_free(&installed);
   if (is_installed)
      return IPC_SUCCESS;

   nand_fs_delete(nand, 0, 0, ES_TEMP_TMD_PATH);
   ret = es_save_file(nand, ES_TEMP_TMD_PATH, es_private, tmd->bytes, tmd->size);
   if (ret != IPC_SUCCESS)
      return es_fail("Failed to write the disc's TMD", title_id, ret);

   common_nand_tmd_file_name(title_id, path, sizeof(path));
   result = nand_fs_create_full_path(nand, 0, 0, path, 0, es_public);
   if (result == NAND_FS_SUCCESS)
   {
      char directory[COMMON_NAND_PATH_SIZE];
      common_nand_title_content_path(title_id, directory, sizeof(directory));
      nand_fs_set_metadata(nand, 0, directory, 0, 0, 0, es_private);
      result = nand_fs_rename(nand, 0, 0, ES_TEMP_TMD_PATH, path);
   }
   if (result != NAND_FS_SUCCESS)
      return es_fail("Failed to write the disc's TMD", title_id, nand_fs_ipc_result(result));
   return IPC_SUCCESS;
}

int32_t es_create_data_directory(const es_core_t *es, uint64_t title_id, uint32_t uid,
      uint16_t gid)
{
   char path[COMMON_NAND_PATH_SIZE];
   common_nand_title_data_path(title_id, path, sizeof(path));
   /* It can be there already, so only the second has to work */
   nand_fs_create_directory(es->nand, 0, 0, path, 0, es_title_data);
   return nand_fs_ipc_result(nand_fs_set_metadata(es->nand, 0, path, uid, gid, 0, es_title_data));
}

int32_t es_write_system_file(const es_core_t *es, const char *path, const uint8_t *data,
      uint32_t size, uint64_t *ticks)
{
   char temp_path[COMMON_NAND_PATH_SIZE];
   int64_t fd;
   int32_t ret;
   int32_t closed;

   snprintf(temp_path, sizeof(temp_path), "/tmp/%.12s", es_file_name(path));
   ret = nand_fs_ipc_result(fs_core_create(es->fs, 0, 0, temp_path, 0, es_private, ticks));
   if (ret == IPC_SUCCESS)
   {
      fd = fs_core_open(es->fs, 0, 0, temp_path, NAND_FS_READ_WRITE, ticks);
      if (fd < 0)
         ret = (int32_t)fd;
      else
      {
         ret    = fs_core_write(es->fs, (uint64_t)fd, data, size, ticks);
         closed = fs_core_close(es->fs, (uint64_t)fd, ticks);
         ret    = ret == (int32_t)size ? closed : ES_EIO;
      }
   }
   if (ret == IPC_SUCCESS)
      ret = nand_fs_ipc_result(fs_core_rename(es->fs, 0, 0, temp_path, path, ticks));
   if (ret != IPC_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "Failed to write %s: %d", path, (int)ret);
   return ret;
}

/* The title that runs */

void es_set_active_title(es_core_t *es, const es_blob_t *tmd, const es_blob_t *ticket)
{
   es_blob_set(&es->ticket, ticket->bytes, ticket->size);
   es_blob_set(&es->tmd, tmd->bytes, tmd->size);
   es->active = true;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "The title that runs is %08x%08x", ES_ID_HIGH(es_active_title_id(es)),
         ES_ID_LOW(es_active_title_id(es)));
}

void es_clear_active_title(es_core_t *es)
{
   es_blob_free(&es->ticket);
   es_blob_free(&es->tmd);
   es->active = false;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__, "No title runs");
}

uint64_t es_active_title_id(const es_core_t *es)
{
   return es_tmd_is_valid(&es->tmd) ? es_tmd_title_id(&es->tmd) : 0;
}

static uint32_t es_active_title_flags(const es_core_t *es)
{
   return es_tmd_is_valid(&es->tmd) ? es_tmd_title_flags(&es->tmd) : 0;
}

/* Whether the title that runs is one that a ticket, or its view, is for */
static bool es_permits_active_title(const es_core_t *es, const uint8_t *permitted_id,
      const uint8_t *permitted_mask)
{
   const uint32_t id = (uint32_t)(es_active_title_id(es) & 0xffffffffu);
   return id && (id & ~common_read_be32(permitted_mask)) == common_read_be32(permitted_id);
}

/* Open contents */

int32_t es_open_content(es_core_t *es, const es_blob_t *tmd, uint32_t index, uint32_t uid,
      uint64_t *ticks)
{
   es_content_t content;
   char path[COMMON_NAND_PATH_SIZE];
   uint64_t title_id;
   int64_t fd;
   int32_t cfd;

   if (!es_tmd_content(tmd, (uint16_t)index, &content))
      return ES_EINVAL;
   for (cfd = 0; cfd < ES_MAX_OPEN_CONTENTS && es->contents[cfd].opened; cfd++)
      ;
   if (cfd == ES_MAX_OPEN_CONTENTS)
      return FS_EFDEXHAUSTED;

   /* A shared one that is missing is still opened, by no name, as that takes time as well */
   title_id = es_tmd_title_id(tmd);
   if (!es_content_path(es, title_id, &content, path, sizeof(path), ticks))
      path[0] = '\0';
   fd = fs_core_open(es->fs, 0, 0, path, NAND_FS_READ, ticks);
   if (fd < 0)
      return (int32_t)fd;

   es->contents[cfd].opened   = true;
   es->contents[cfd].fd       = (uint64_t)fd;
   es->contents[cfd].title_id = title_id;
   es->contents[cfd].content  = content;
   es->contents[cfd].uid      = uid;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "OpenContent: title ID %08x%08x, UID %#x, content %08x (index %u) -> CFD %d",
         ES_ID_HIGH(title_id), ES_ID_LOW(title_id), (unsigned)uid, (unsigned)content.id,
         (unsigned)index, (int)cfd);
   return cfd;
}

static int32_t es_get_open_content(es_core_t *es, uint32_t cfd, uint32_t uid,
      es_content_slot_t **out)
{
   if (cfd >= ES_MAX_OPEN_CONTENTS)
      return ES_EINVAL;
   *out = &es->contents[cfd];
   if ((*out)->uid != uid)
      return ES_EACCES;
   return (*out)->opened ? IPC_SUCCESS : IPC_EINVAL;
}

int32_t es_close_content(es_core_t *es, uint32_t cfd, uint32_t uid, uint64_t *ticks)
{
   es_content_slot_t *content;
   const int32_t ret = es_get_open_content(es, cfd, uid, &content);
   if (ret == IPC_SUCCESS)
   {
      fs_core_close(es->fs, content->fd, ticks);
      memset(content, 0, sizeof(*content));
   }
   return ret;
}

int32_t es_read_content(es_core_t *es, uint32_t cfd, uint8_t *data, uint32_t size, uint32_t uid,
      uint64_t *ticks)
{
   es_content_slot_t *content;
   const int32_t ret = es_get_open_content(es, cfd, uid, &content);
   return ret == IPC_SUCCESS ? fs_core_read(es->fs, content->fd, data, size, ticks) : ret;
}

int32_t es_seek_content(es_core_t *es, uint32_t cfd, uint32_t offset, uint32_t whence,
      uint32_t uid, uint64_t *ticks)
{
   es_content_slot_t *content;
   const int32_t ret = es_get_open_content(es, cfd, uid, &content);
   return ret == IPC_SUCCESS ? fs_core_seek(es->fs, content->fd, offset, whence, ticks) : ret;
}

/* Imports on the NAND: they are put together in /import */

static bool es_begin_import(es_core_t *es, const es_blob_t *tmd)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   nand_fs_t *const nand   = es->nand;
   char import_path[COMMON_NAND_PATH_SIZE];
   char path[COMMON_NAND_PATH_SIZE + 1];
   nand_fs_metadata_t metadata;
   nand_fs_result_t result;

   if (!es_create_title_directories(es, title_id, es_tmd_group_id(tmd)))
      return false;

   es_import_path(title_id, NULL, import_path);
   snprintf(path, sizeof(path), "%s/", import_path);
   result = nand_fs_create_full_path(nand, 0, 0, path, 0, es_private);
   if (result != NAND_FS_SUCCESS)
   {
      es_fail("Failed to create the import's directory", title_id, nand_fs_ipc_result(result));
      return false;
   }

   /* The contents there are of a title that is installed move there */
   common_nand_tmd_file_name(title_id, path, sizeof(path));
   if (nand_fs_get_metadata(nand, 0, 0, path, &metadata) != NAND_FS_SUCCESS || !metadata.is_file)
      return true;
   common_nand_title_content_path(title_id, path, sizeof(path));
   result = nand_fs_rename(nand, 0, 0, path, import_path);
   if (result != NAND_FS_SUCCESS)
   {
      es_fail("Failed to move the contents to import to", title_id, nand_fs_ipc_result(result));
      return false;
   }
   es_delete_empty_directories(nand, import_path);
   return true;
}

/* Moves an import to /title, without what is not in its TMD */
static bool es_finish_import(es_core_t *es, const es_blob_t *tmd)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   nand_fs_t *const nand   = es->nand;
   char import_path[COMMON_NAND_PATH_SIZE];
   char path[COMMON_NAND_PATH_SIZE];
   nand_fs_list_t entries;
   nand_fs_result_t result;
   uint32_t i;

   es_import_path(title_id, NULL, import_path);
   result = nand_fs_read_directory(nand, 0, 0, import_path, &entries);
   for (i = 0; i < entries.count; i++)
   {
      const char *const name = entries.names[i];
      es_content_t content;
      uint32_t id;
      bool expected = !strcmp(name, "title.tmd");

      if (!expected && es_has_extension(name, ".app") && es_parse_id(name, &id)
            && es_tmd_find_content(tmd, id, &content))
      {
         /* and not in upper case */
         char content_name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
         es_content_name(id, content_name);
         expected = !strcmp(name, content_name);
      }
      es_import_path(title_id, name, path);
      if (!expected || es_is_directory(nand, path))
         nand_fs_delete(nand, 0, 0, path);
   }
   nand_fs_list_free(&entries);
   if (result != NAND_FS_SUCCESS)
      return false;

   common_nand_title_content_path(title_id, path, sizeof(path));
   result = nand_fs_rename(nand, 0, 0, import_path, path);
   if (result != NAND_FS_SUCCESS)
      es_fail("Failed to move the import", title_id, nand_fs_ipc_result(result));
   return result == NAND_FS_SUCCESS;
}

/* Finishes an import that has its TMD already, and removes another */
static bool es_finish_stale_import(uint64_t title_id, void *context)
{
   es_core_t *const es = (es_core_t*)context;
   es_blob_t tmd       = { NULL, 0 };
   char path[COMMON_NAND_PATH_SIZE];

   es_import_path(title_id, "title.tmd", path);
   es_find_tmd_at(es->fs, path, &tmd, NULL);
   if (es_tmd_is_valid(&tmd))
      es_finish_import(es, &tmd);
   else
   {
      es_import_path(title_id, NULL, path);
      nand_fs_delete(es->nand, 0, 0, path);
      common_nand_import_title_path(title_id, path, sizeof(path));
      es_delete_empty_directories(es->nand, path);
      common_nand_title_path(title_id, path, sizeof(path));
      es_delete_empty_directories(es->nand, path);
   }
   es_blob_free(&tmd);
   return true;
}

/* ES as a whole */

void es_core_init(es_core_t *es, nand_fs_t *nand, fs_core_t *fs, iosc_t *iosc)
{
   memset(es, 0, sizeof(*es));
   es->nand = nand;
   es->fs   = fs;
   es->iosc = iosc;
   wii_nand_create_directories(nand);
   es_visit_titles(nand, "/import", false, es_finish_stale_import, es);
}

void es_core_free(es_core_t *es)
{
   es_blob_free(&es->ticket);
   es_blob_free(&es->tmd);
}

void es_core_do_state(es_core_t *es, pointer_wrap_t *p)
{
   int i;
   for (i = 0; i < ES_MAX_OPEN_CONTENTS; i++)
   {
      es_content_slot_t *const content = &es->contents[i];
      pointer_wrap_do_bool(p, &content->opened);
      POINTER_WRAP_DO(p, content->title_id);
      POINTER_WRAP_DO(p, content->content);
      POINTER_WRAP_DO(p, content->fd);
      POINTER_WRAP_DO(p, content->uid);
   }
   es_blob_do_state(&es->ticket, p);
   es_blob_do_state(&es->tmd, p);
   pointer_wrap_do_bool(p, &es->active);
}

/* Transfers */

static void es_content_transfer_reset(es_content_transfer_t *content)
{
   content->valid = false;
   content->id    = 0;
   content->size  = 0;
   memset(content->iv, 0, sizeof(content->iv));
}

static void es_transfer_reset(es_core_t *es, es_title_transfer_t *transfer)
{
   if (transfer->key)
      iosc_delete_object(es->iosc, transfer->key, ES_PID);
   transfer->key   = 0;
   transfer->valid = false;
   es_blob_free(&transfer->tmd);
   es_content_transfer_reset(&transfer->content);
}

void es_transfer_free(es_title_transfer_t *transfer)
{
   es_blob_free(&transfer->tmd);
   free(transfer->content.buffer);
   memset(transfer, 0, sizeof(*transfer));
}

uint8_t *es_import_content_data(es_title_transfer_t *transfer, size_t size)
{
   es_content_transfer_t *const content = &transfer->content;
   uint8_t *data;
   if (size > content->capacity - content->size)
   {
      size_t capacity = content->capacity ? content->capacity : 0x10000;
      uint8_t *grown;
      while (capacity - content->size < size)
         capacity *= 2;
      grown = (uint8_t*)realloc(content->buffer, capacity);
      if (!grown)
         return NULL;
      content->buffer   = grown;
      content->capacity = capacity;
   }
   data           = content->buffer + content->size;
   content->size += size;
   return data;
}

void es_transfer_do_state(es_title_transfer_t *transfer, pointer_wrap_t *p)
{
   es_content_transfer_t *const content = &transfer->content;
   uint32_t size                        = (uint32_t)content->size;

   pointer_wrap_do_bool(p, &transfer->valid);
   POINTER_WRAP_DO(p, transfer->key);
   es_blob_do_state(&transfer->tmd, p);
   pointer_wrap_do_bool(p, &content->valid);
   POINTER_WRAP_DO(p, content->id);
   POINTER_WRAP_DO(p, content->iv);
   POINTER_WRAP_DO(p, size);
   if (pointer_wrap_is_read(p))
   {
      content->size = 0;
      if (size && !es_import_content_data(transfer, size))
      {
         p->mode = POINTER_WRAP_MEASURE;
         return;
      }
   }
   if (size)
      pointer_wrap_do(p, content->buffer, size);
}

static void es_set_content_iv(es_content_transfer_t *content, const es_content_t *info)
{
   content->iv[0] = (uint8_t)(info->index >> 8);
   content->iv[1] = (uint8_t)(info->index & 0xff);
}

/* The key exports are encrypted with, for the title that runs. Some versions of IOS have a bug
 * that makes them use zeroes rather than the console's PRNG key. The ones it is fixed in still use
 * zeroes for the titles it had an effect on, or what those exported would be of no use. */
static int32_t es_set_up_export_key(es_core_t *es, uint32_t *key)
{
   static const uint8_t null_key[IOSC_AES128_KEY_SIZE] = { 0 };
   const uint32_t affected  = ES_TITLE_FLAG_0x10 | ES_TITLE_FLAG_DATA;
   const uint64_t title_id  = es_active_title_id(es) | 0xff; /* for all regions */
   int32_t ret;

   if ((es_active_title_flags(es) & affected) != affected
         || !(title_id == 0x00010005735841ffULL || title_id - 0x00010005735a41ffULL <= 0x700))
   {
      *key = IOSC_HANDLE_PRNG_KEY;
      return IPC_SUCCESS;
   }
   ret = iosc_create_object(es->iosc, key, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_AES128, ES_PID);
   return ret == IPC_SUCCESS ? iosc_import_secret_key(es->iosc, *key, null_key, ES_PID) : ret;
}

/* A title's key from its ticket into a new object, for the PID in owner as well when it has one */
static int32_t es_import_title_key(es_core_t *es, const uint8_t *ticket, uint32_t owner,
      uint32_t *key)
{
   const unsigned index = ticket[offsetof(es_ticket_t, common_key_index)];
   uint8_t iv[16]       = { 0 };
   uint32_t object;
   int32_t ret;

   if (index >= IOSC_NUM_COMMON_KEYS)
      return ES_INVALID_TICKET;
   ret = iosc_create_object(es->iosc, &object, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_AES128,
         ES_PID);
   if (ret != IPC_SUCCESS)
      return ret;
   memcpy(iv, ticket + offsetof(es_ticket_t, title_id), sizeof(uint64_t));
   ret = iosc_import_encrypted_key(es->iosc, object, iosc_common_key_handles[index], iv,
         ticket + offsetof(es_ticket_t, title_key), ES_PID);
   if (ret == IPC_SUCCESS && owner)
      ret = iosc_set_owner(es->iosc, object, owner, ES_PID);
   if (ret == IPC_SUCCESS)
      *key = object;
   else
      iosc_delete_object(es->iosc, object, ES_PID);
   return ret;
}

static int32_t es_verify_blob(es_core_t *es, es_signed_type_t type, const es_blob_t *blob,
      const uint8_t *certs, size_t certs_size, bool store)
{
   return es_verify(es, type, blob->bytes, blob->size, certs, certs_size, store, NULL);
}

/* The same with the certificates that ES has */
static int32_t es_verify_with_store(es_core_t *es, es_signed_type_t type, const es_blob_t *blob,
      bool store)
{
   es_blob_t certs = { NULL, 0 };
   int32_t ret     = es_read_cert_store(es, &certs);
   if (ret == IPC_SUCCESS)
      ret = es_verify_blob(es, type, blob, certs.bytes, certs.size, store);
   es_blob_free(&certs);
   return ret;
}

int32_t es_import_ticket(es_core_t *es, const uint8_t *ticket, size_t ticket_size,
      const uint8_t *certs, size_t certs_size, bool can_be_personalised, bool verify)
{
   es_blob_t own = { NULL, 0 };
   es_blob_t lent;
   const es_blob_t *blob = &lent;
   uint32_t device_id;
   int32_t ret = IPC_SUCCESS;

   lent.bytes = (uint8_t*)ticket;
   lent.size  = ticket_size;
   if (!es_ticket_is_valid(&lent))
      return ES_EINVAL;

   device_id = es_ticket_device_id(&lent);
   if (can_be_personalised && device_id)
   {
      if (device_id != iosc_device_id(es->iosc))
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
               "Device ID mismatch: ticket %08x, device %08x", (unsigned)device_id,
               (unsigned)iosc_device_id(es->iosc));
         return ES_DEVICE_ID_MISMATCH;
      }
      es_blob_set(&own, ticket, ticket_size);
      if (!own.size)
         return ES_ENOMEM;
      es_ticket_unpersonalise(&own, es->iosc);
      blob = &own;
   }

   if (verify)
      ret = es_verify_blob(es, ES_SIGNED_TICKET, blob, certs, certs_size, true);
   if (ret == IPC_SUCCESS)
   {
      char path[COMMON_NAND_PATH_SIZE];
      es_ticket_path(es_ticket_title_id(blob), es_ticket_is_v1(blob), path);
      nand_fs_create_full_path(es->nand, 0, 0, path, 0, es_private);
      ret = es_save_file(es->nand, path, es_private, blob->bytes, blob->size);
   }
   es_blob_free(&own);
   return ret;
}

int32_t es_import_tmd(es_core_t *es, es_title_transfer_t *transfer, const uint8_t *tmd,
      size_t tmd_size)
{
   int32_t ret;

   /* IOS writes the TMD to /tmp/title.tmd, and not to /import or /title, it seems. So all there is
    * to do here is to keep it. */
   es_transfer_reset(es, transfer);
   es_blob_set(&transfer->tmd, tmd, tmd_size);
   if (!es_tmd_is_valid(&transfer->tmd))
      return ES_EINVAL;

   ret = es_verify_with_store(es, ES_SIGNED_TMD, &transfer->tmd, true);
   if (ret == IPC_SUCCESS && !es_begin_import(es, &transfer->tmd))
      ret = ES_EIO;
   if (ret == IPC_SUCCESS)
      ret = es_set_up_export_key(es, &transfer->key);
   if (ret != IPC_SUCCESS)
      return es_fail("ImportTmd", es_tmd_title_id(&transfer->tmd), ret);
   transfer->valid = true;
   return IPC_SUCCESS;
}

int32_t es_import_title(es_core_t *es, es_title_transfer_t *transfer, const uint8_t *tmd,
      size_t tmd_size, const uint8_t *certs, size_t certs_size, bool verify)
{
   es_blob_t ticket = { NULL, 0 };
   uint64_t title_id;
   int32_t ret = IPC_SUCCESS;

   es_transfer_reset(es, transfer);
   es_blob_set(&transfer->tmd, tmd, tmd_size);
   if (!es_tmd_is_valid(&transfer->tmd))
      return ES_EINVAL;

   title_id = es_tmd_title_id(&transfer->tmd);
   es_finish_stale_import(title_id, es);

   if (verify)
      ret = es_verify_blob(es, ES_SIGNED_TMD, &transfer->tmd, certs, certs_size, true);
   if (ret == IPC_SUCCESS)
   {
      es_find_ticket(es, title_id, ES_ANY_TICKET_VERSION, &ticket);
      if (!es_ticket_is_valid(&ticket))
         ret = ES_NO_TICKET;
   }
   if (ret == IPC_SUCCESS && verify)
      ret = es_verify_with_store(es, ES_SIGNED_TICKET, &ticket, false);
   if (ret == IPC_SUCCESS)
      ret = es_import_title_key(es, ticket.bytes, 0, &transfer->key);
   es_blob_free(&ticket);
   if (ret == IPC_SUCCESS && !es_begin_import(es, &transfer->tmd))
      ret = ES_EIO;
   if (ret != IPC_SUCCESS)
      return es_fail("ImportTitleInit", title_id, ret);
   transfer->valid = true;
   return IPC_SUCCESS;
}

int32_t es_import_content_begin(es_title_transfer_t *transfer, uint64_t title_id,
      uint32_t content_id)
{
   es_content_t info;

   if (transfer->content.valid)
      return es_fail("ImportContentBegin: another content is not finished yet", title_id,
            ES_EINVAL);
   es_content_transfer_reset(&transfer->content);
   transfer->content.id = content_id;
   if (!transfer->valid || title_id != es_tmd_title_id(&transfer->tmd)
         || !es_tmd_find_content(&transfer->tmd, content_id, &info))
      return es_fail("ImportContentBegin", title_id, ES_EINVAL);
   es_set_content_iv(&transfer->content, &info);
   transfer->content.valid = true;
   /* This is a descriptor, for what more there is to do with the content. No installer is known
    * to import more than one at a time, so there is just this one. */
   return 0;
}

int32_t es_import_content_end(es_core_t *es, es_title_transfer_t *transfer)
{
   es_content_transfer_t *const content = &transfer->content;
   char path[COMMON_NAND_PATH_SIZE];
   char temp_path[COMMON_NAND_PATH_SIZE];
   uint8_t digest[ES_SHA1_SIZE];
   es_content_t info;
   nand_fs_result_t result;
   uint64_t title_id;
   int32_t ret;

   if (!transfer->valid || !content->valid
         || !es_tmd_find_content(&transfer->tmd, content->id, &info))
      return ES_EINVAL;
   title_id = es_tmd_title_id(&transfer->tmd);

   ret = iosc_decrypt(es->iosc, transfer->key, content->iv, content->buffer, content->size,
         content->buffer, ES_PID);
   if (ret != IPC_SUCCESS)
      return ret;
   /* There can be more than the content, but not less */
   if (content->size < info.size)
      return es_fail("ImportContentEnd: a content is too small", title_id, ES_HASH_MISMATCH);
   SHA1Digest(content->buffer, (size_t)info.size, digest);
   if (memcmp(digest, info.sha1, sizeof(digest)))
      return es_fail("ImportContentEnd: a content has another hash", title_id, ES_HASH_MISMATCH);

   if (es_content_is_shared(&info))
   {
      es_shared_map_t map;
      bool added;
      es_shared_map_load(&map, es->fs, NULL);
      added = es_shared_map_add(&map, es->nand, info.sha1, path, sizeof(path));
      es_shared_map_free(&map);
      if (!added)
         return es_fail("ImportContentEnd: failed to add a shared content", title_id, ES_EIO);
   }
   else
   {
      char name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
      es_content_name(content->id, name);
      es_import_path(title_id, name, path);
   }

   snprintf(temp_path, sizeof(temp_path), "/tmp/%.12s", es_file_name(path));
   if (es_save_file(es->nand, temp_path, es_private, content->buffer, (size_t)info.size)
         != IPC_SUCCESS)
      return es_fail("ImportContentEnd: failed to write a content", title_id, ES_EIO);
   result = nand_fs_rename(es->nand, 0, 0, temp_path, path);
   if (result != NAND_FS_SUCCESS)
   {
      nand_fs_delete(es->nand, 0, 0, temp_path);
      return es_fail("ImportContentEnd: failed to move a content", title_id,
            nand_fs_ipc_result(result));
   }
   es_content_transfer_reset(content);
   return IPC_SUCCESS;
}

/* Whether all contents of an import that are not optional are there */
static bool es_import_is_complete(const es_core_t *es, const es_blob_t *tmd)
{
   const unsigned count = es_tmd_num_contents(tmd);
   es_shared_map_t map;
   es_content_t content;
   bool complete = true;
   unsigned i;

   es_shared_map_load(&map, es->fs, NULL);
   for (i = 0; complete && i < count; i++)
   {
      char path[COMMON_NAND_PATH_SIZE];
      if (!es_tmd_content(tmd, (uint16_t)i, &content) || es_content_is_optional(&content))
         continue;
      if (es_content_is_shared(&content))
         complete = es_shared_map_path(&map, content.sha1, path, sizeof(path));
      else
      {
         nand_fs_metadata_t metadata;
         char name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
         es_content_name(content.id, name);
         es_import_path(es_tmd_title_id(tmd), name, path);
         complete = nand_fs_get_metadata(es->nand, 0, 0, path, &metadata) == NAND_FS_SUCCESS;
      }
   }
   es_shared_map_free(&map);
   return complete;
}

int32_t es_import_done(es_core_t *es, es_title_transfer_t *transfer)
{
   char path[COMMON_NAND_PATH_SIZE];
   uint64_t title_id;

   if (!transfer->valid || transfer->content.valid)
      return ES_EINVAL;

   title_id = es_tmd_title_id(&transfer->tmd);
   if (title_id - 0x100000001ULL <= 0x100 && !es_import_is_complete(es, &transfer->tmd))
      return es_fail("ImportTitleDone: some contents are missing", title_id, ES_EINVAL);

   es_import_path(title_id, "title.tmd", path);
   if (es_save_file(es->nand, ES_TEMP_TMD_PATH, es_private, transfer->tmd.bytes,
            transfer->tmd.size) != IPC_SUCCESS
         || nand_fs_rename(es->nand, 0, 0, ES_TEMP_TMD_PATH, path) != NAND_FS_SUCCESS
         || !es_finish_import(es, &transfer->tmd))
      return es_fail("ImportTitleDone", title_id, ES_EIO);

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "ImportTitleDone: title %08x%08x", ES_ID_HIGH(title_id), ES_ID_LOW(title_id));
   es_transfer_reset(es, transfer);
   return IPC_SUCCESS;
}

int32_t es_import_cancel(es_core_t *es, es_title_transfer_t *transfer)
{
   /* There can be a TMD without an import that is valid */
   if (!transfer->tmd.size || transfer->content.valid)
      return ES_EINVAL;
   if (transfer->valid)
      es_finish_stale_import(es_tmd_title_id(&transfer->tmd), es);
   es_transfer_reset(es, transfer);
   return IPC_SUCCESS;
}

int32_t es_export_title(es_core_t *es, es_title_transfer_t *transfer, uint64_t title_id,
      uint8_t *tmd, size_t tmd_size)
{
   es_blob_t installed = { NULL, 0 };
   int32_t ret;

   /* Only one title at a time */
   if (transfer->valid)
      return ES_EINVAL;
   es_find_tmd(es, title_id, &installed, NULL);
   if (!es_tmd_is_valid(&installed))
   {
      es_blob_free(&installed);
      return FS_ENOENT;
   }
   es_transfer_reset(es, transfer);
   transfer->tmd = installed;

   ret = es_set_up_export_key(es, &transfer->key);
   if (ret != IPC_SUCCESS)
      return ret;
   if (!tmd || tmd_size != transfer->tmd.size)
      return ES_EINVAL;
   memcpy(tmd, transfer->tmd.bytes, tmd_size);
   transfer->valid = true;
   return IPC_SUCCESS;
}

int32_t es_export_content_begin(es_core_t *es, es_title_transfer_t *transfer, uint64_t title_id,
      uint32_t content_id)
{
   es_content_t info;
   int32_t ret;

   es_content_transfer_reset(&transfer->content);
   if (!transfer->valid || es_tmd_title_id(&transfer->tmd) != title_id
         || !es_tmd_find_content(&transfer->tmd, content_id, &info))
      return es_fail("ExportContentBegin", title_id, ES_EINVAL);

   ret = es_open_content(es, &transfer->tmd, info.index, 0, NULL);
   if (ret < 0)
   {
      es_transfer_reset(es, transfer);
      return ret;
   }
   transfer->content.id    = content_id;
   transfer->content.valid = true;
   es_set_content_iv(&transfer->content, &info);
   return ret;
}

int32_t es_export_content_data(es_core_t *es, es_title_transfer_t *transfer, uint32_t cfd,
      uint8_t *data, uint32_t size)
{
   /* It is encrypted where it is read to. IOS rounds the size up to 32 bytes, and more than AES
    * wants is as well; what was not read is zeroes. */
   const uint32_t padded_size = common_align_up_u32(size, 32);
   const bool valid           = transfer->valid && transfer->content.valid && data && size;
   const int32_t read_size    = valid ? es_read_content(es, cfd, data, size, 0, NULL) : ES_EINVAL;

   if (read_size < 0)
   {
      es_close_content(es, cfd, 0, NULL);
      es_transfer_reset(es, transfer);
      return valid ? ES_SHORT_READ : ES_EINVAL;
   }
   memset(data + read_size, 0, padded_size - (uint32_t)read_size);
   return iosc_encrypt(es->iosc, transfer->key, transfer->content.iv, data, padded_size, data,
         ES_PID);
}

int32_t es_export_content_end(es_core_t *es, es_title_transfer_t *transfer, uint32_t cfd)
{
   if (!transfer->valid || !transfer->content.valid)
      return ES_EINVAL;
   return es_close_content(es, cfd, 0, NULL);
}

int32_t es_export_done(es_core_t *es, es_title_transfer_t *transfer)
{
   es_transfer_reset(es, transfer);
   return IPC_SUCCESS;
}

/* Deleting */

/* System titles up to 00000001-00000101 stay */
static bool es_can_delete(uint64_t title_id)
{
   return !es_title_is_type(title_id, ES_TITLE_SYSTEM) || ES_ID_LOW(title_id) > 0x101;
}

int32_t es_delete_title(es_core_t *es, uint64_t title_id)
{
   char path[COMMON_NAND_PATH_SIZE];
   if (!es_can_delete(title_id))
      return ES_EINVAL;
   common_nand_title_path(title_id, path, sizeof(path));
   return nand_fs_ipc_result(nand_fs_delete(es->nand, 0, 0, path));
}

int32_t es_delete_title_contents(es_core_t *es, uint64_t title_id)
{
   char path[COMMON_NAND_PATH_SIZE];
   nand_fs_list_t files;
   nand_fs_result_t result;
   uint32_t i;

   if (!es_can_delete(title_id))
      return ES_EINVAL;
   common_nand_title_content_path(title_id, path, sizeof(path));
   result = nand_fs_read_directory(es->nand, 0, 0, path, &files);
   for (i = 0; i < files.count; i++)
   {
      if (!es_has_extension(files.names[i], ".app"))
         continue;
      common_nand_title_content_file_path(title_id, files.names[i], path, sizeof(path));
      nand_fs_delete(es->nand, 0, 0, path);
   }
   nand_fs_list_free(&files);
   return nand_fs_ipc_result(result);
}

int32_t es_delete_content(es_core_t *es, uint64_t title_id, uint32_t content_id)
{
   char name[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
   char path[COMMON_NAND_PATH_SIZE];
   es_blob_t tmd = { NULL, 0 };
   es_content_t content;
   int32_t ret;

   if (!es_can_delete(title_id))
      return ES_EINVAL;
   es_find_tmd(es, title_id, &tmd, NULL);
   if (!es_tmd_is_valid(&tmd))
      ret = FS_ENOENT;
   else
      ret = es_tmd_find_content(&tmd, content_id, &content) ? IPC_SUCCESS : ES_EINVAL;
   es_blob_free(&tmd);
   if (ret != IPC_SUCCESS)
      return ret;
   es_content_name(content_id, name);
   common_nand_title_content_file_path(title_id, name, path, sizeof(path));
   return nand_fs_ipc_result(nand_fs_delete(es->nand, 0, 0, path));
}

typedef struct es_content_use
{
   const es_core_t *es;
   const uint8_t *sha1;
   bool is_used;
} es_content_use_t;

/* Goes on until a system title that has the content, or that cannot be told of */
static bool es_find_content_use(uint64_t title_id, void *context)
{
   es_content_use_t *const use = (es_content_use_t*)context;
   es_blob_t tmd               = { NULL, 0 };
   es_content_t content;
   unsigned count;
   unsigned i;

   if (!es_title_is_type(title_id, ES_TITLE_SYSTEM))
      return true;
   es_find_tmd(use->es, title_id, &tmd, NULL);
   use->is_used = !es_tmd_is_valid(&tmd);
   count        = es_tmd_num_contents(&tmd);
   for (i = 0; !use->is_used && i < count; i++)
      use->is_used = es_tmd_content(&tmd, (uint16_t)i, &content)
         && !memcmp(content.sha1, use->sha1, sizeof(content.sha1));
   es_blob_free(&tmd);
   return !use->is_used;
}

int32_t es_delete_shared_content(es_core_t *es, const uint8_t *sha1)
{
   char path[COMMON_NAND_PATH_SIZE];
   es_shared_map_t map;
   int32_t ret = ES_EINVAL;

   es_shared_map_load(&map, es->fs, NULL);
   if (es_shared_map_path(&map, sha1, path, sizeof(path)))
   {
      /* What a system title has cannot be deleted */
      es_content_use_t use;
      use.es      = es;
      use.sha1    = sha1;
      use.is_used = false;
      es_for_each_title(es, es_find_content_use, &use);
      if (!use.is_used)
      {
         ret = nand_fs_ipc_result(nand_fs_delete(es->nand, 0, 0, path));
         if (ret == IPC_SUCCESS && !es_shared_map_remove(&map, es->nand, sha1))
            ret = ES_EIO;
      }
   }
   es_shared_map_free(&map);
   return ret;
}

int32_t es_delete_ticket(es_core_t *es, const uint8_t *ticket_view)
{
   const uint64_t title_id = common_read_be64(ticket_view + offsetof(es_ticket_view_t, title_id));
   es_blob_t ticket        = { NULL, 0 };
   char path[COMMON_NAND_PATH_SIZE];
   nand_fs_list_t entries;
   nand_fs_result_t result;
   int32_t ret = IPC_SUCCESS;

   if (!es_can_delete(title_id))
      return ES_EINVAL;
   es_find_ticket(es, title_id, ES_ANY_TICKET_VERSION, &ticket);
   if (!es_ticket_is_valid(&ticket))
   {
      es_blob_free(&ticket);
      return FS_ENOENT;
   }

   es_ticket_path(title_id, es_ticket_is_v1(&ticket), path);
   es_ticket_delete(&ticket, common_read_be64(ticket_view + offsetof(es_ticket_view_t, ticket_id)));
   if (ticket.size)
   {
      uint32_t fd;
      ret = nand_fs_open(es->nand, path, NAND_FS_READ_WRITE, &fd) == NAND_FS_SUCCESS
         ? es_write_and_close(es->nand, fd, ticket.bytes, ticket.size) : ES_EIO;
   }
   else
      nand_fs_delete(es->nand, 0, 0, path);
   es_blob_free(&ticket);
   if (ret != IPC_SUCCESS)
      return ret;

   /* The directory it was in, when that is empty now */
   snprintf(path, sizeof(path), "/ticket/%08x", ES_ID_HIGH(title_id));
   result = nand_fs_read_directory(es->nand, 0, 0, path, &entries);
   if (result == NAND_FS_SUCCESS && !entries.count)
      nand_fs_delete(es->nand, 0, 0, path);
   nand_fs_list_free(&entries);
   return IPC_SUCCESS;
}

/* Signatures */

int32_t es_read_cert_store(const es_core_t *es, es_blob_t *store)
{
   return es_load_file(es->nand, ES_CERT_STORE_PATH, store);
}

/* Adds the certificate at offset in a chain to those that ES has, when it is new */
static int32_t es_store_cert(es_core_t *es, const uint8_t *certs, size_t certs_size, size_t offset)
{
   const uint8_t *const cert = certs + offset;
   es_blob_t store           = { NULL, 0 };
   char name[ES_CERT_NAME_SIZE];
   size_t found;
   uint32_t new_offset;
   uint32_t fd;
   int32_t ret = ES_EIO;

   es_cert_name(cert, name);
   if (es_read_cert_store(es, &store) == IPC_SUCCESS
         && es_cert_chain_find(store.bytes, store.size, name, &found))
      ret = IPC_SUCCESS;
   es_blob_free(&store);
   if (ret == IPC_SUCCESS)
      return ret;

   if (nand_fs_create_and_open(es->nand, 0, 0, ES_CERT_STORE_PATH, es_public, &fd)
         == NAND_FS_SUCCESS)
   {
      if (nand_fs_seek(es->nand, fd, 0, NAND_FS_SEEK_END, &new_offset) == NAND_FS_SUCCESS)
         ret = es_write_and_close(es->nand, fd, cert, es_cert_size(cert, certs_size - offset));
      else
         nand_fs_close(es->nand, fd);
   }
   if (ret != IPC_SUCCESS)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "Failed to store the certificate %s", name);
   return ret;
}

int32_t es_verify(es_core_t *es, es_signed_type_t type, const uint8_t *data, size_t size,
      const uint8_t *certs, size_t certs_size, bool store, uint32_t *issuer)
{
   /* What the names of those that can sign each type begin with */
   static const char prefixes[3][3] = { "CP", "XS", "MS" };
   iosc_t *const iosc               = es->iosc;
   char issuers[ES_ISSUER_SIZE];
   char *names[3];
   uint8_t sha1[ES_SHA1_SIZE];
   const uint8_t *signature;
   size_t signature_size;
   size_t issuer_offset;
   size_t ca_offset;
   uint32_t ca_key;
   uint32_t issuer_key;
   int32_t ret;

   if (!es_has_signature(data, size))
      return ES_EINVAL;
   /* "Root-CA00000001-XS00000003": it is signed by the last, that by the CA, and that by the root
    * key, which has no certificate */
   es_signature_issuer(data, issuers);
   if (common_string_split_in_place(issuers, strlen(issuers), '-', names, 3) != 3)
      return ES_EINVAL;
   if (!es_cert_chain_find(certs, certs_size, names[2], &issuer_offset)
         || !es_cert_chain_find(certs, certs_size, names[1], &ca_offset))
      return ES_UNKNOWN_ISSUER;
   if (strncmp(names[2], prefixes[type], 2))
      return ES_EINVAL;

   ret = iosc_create_object(iosc, &ca_key, IOSC_TYPE_PUBLIC_KEY, IOSC_SUBTYPE_RSA2048, ES_PID);
   if (ret != IPC_SUCCESS)
      return ret;
   ret = iosc_import_certificate(iosc, certs + ca_offset, IOSC_HANDLE_ROOT_KEY, ca_key, ES_PID);
   if (ret == IPC_SUCCESS)
      ret = iosc_create_object(iosc, &issuer_key, IOSC_TYPE_PUBLIC_KEY,
            type == ES_SIGNED_DEVICE ? IOSC_SUBTYPE_ECC233 : IOSC_SUBTYPE_RSA2048, ES_PID);
   if (ret == IPC_SUCCESS)
   {
      ret = iosc_import_certificate(iosc, certs + issuer_offset, ca_key, issuer_key, ES_PID);
      if (ret == IPC_SUCCESS)
      {
         signature = es_signature_bytes(data, &signature_size);
         es_signed_sha1(data, size, sha1);
         ret = iosc_verify(iosc, sha1, issuer_key, signature, signature_size, ES_PID);
      }
      if (ret == IPC_SUCCESS && issuer)
         *issuer = issuer_key;
      else
         iosc_delete_object(iosc, issuer_key, ES_PID);
   }
   iosc_delete_object(iosc, ca_key, ES_PID);
   if (ret != IPC_SUCCESS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "A signature is not valid: %d", (int)ret);
      return ret;
   }

   if (!store)
      return IPC_SUCCESS;
   es_store_cert(es, certs, certs_size, issuer_offset);
   return es_store_cert(es, certs, certs_size, ca_offset);
}

int32_t es_verify_sign(es_core_t *es, const uint8_t *data, size_t size,
      const uint8_t *signature, const uint8_t *certs, size_t certs_size)
{
   iosc_t *const iosc = es->iosc;
   char title_name[ES_CERT_NAME_SIZE] = "";
   char name[ES_CERT_NAME_SIZE];
   char issuers[ES_ISSUER_SIZE];
   uint8_t sha1[ES_SHA1_SIZE];
   const uint8_t *title;
   const uint8_t *device;
   const uint8_t *title_signature;
   const char *device_name;
   size_t title_offset = 0;
   size_t device_offset;
   size_t cert_size;
   size_t offset;
   uint32_t issuer_key;
   uint32_t key;
   int32_t ret;

   /* The title's certificate is an AP one, the first by name when there are more */
   for (offset = 0; es_cert_chain_read(certs, certs_size, offset, &cert_size, name);
         offset += cert_size)
   {
      if (!strncmp(name, "AP", 2) && name[2] && (!title_name[0] || strcmp(name, title_name) < 0))
      {
         title_offset = offset;
         memcpy(title_name, name, sizeof(title_name));
      }
   }
   if (!offset)
      return ES_EINVAL;
   if (!title_name[0])
      return ES_UNKNOWN_ISSUER;
   title = certs + title_offset;

   /* The device's signed it, and is the last of its issuers */
   es_signature_issuer(title, issuers);
   device_name = strrchr(issuers, '-');
   if (device_name && !device_name[1])
   {
      /* nothing after a separator at the end is no issuer */
      issuers[device_name - issuers] = '\0';
      device_name                    = strrchr(issuers, '-');
   }
   if (!device_name || !es_cert_chain_find(certs, certs_size, device_name + 1, &device_offset))
      return ES_UNKNOWN_ISSUER;
   device = certs + device_offset;

   ret = es_verify(es, ES_SIGNED_DEVICE, device, es_cert_size(device, certs_size - device_offset),
         certs, certs_size, false, &issuer_key);
   if (ret != IPC_SUCCESS)
      return ret;
   ret = iosc_create_object(iosc, &key, IOSC_TYPE_PUBLIC_KEY, IOSC_SUBTYPE_ECC233, ES_PID);
   if (ret == IPC_SUCCESS)
   {
      ret = iosc_import_certificate(iosc, device, issuer_key, key, ES_PID);
      if (ret == IPC_SUCCESS)
      {
         size_t title_signature_size;
         title_signature = es_signature_bytes(title, &title_signature_size);
         es_signed_sha1(title, es_cert_size(title, certs_size - title_offset), sha1);
         ret = iosc_verify(iosc, sha1, key, title_signature, title_signature_size, ES_PID);
      }
      if (ret == IPC_SUCCESS)
      {
         size_t key_size;
         iosc_import_public_key(iosc, key, es_cert_public_key(title, &key_size), NULL, ES_PID);
         SHA1Digest(data, size, sha1);
         ret = iosc_verify(iosc, sha1, key, signature, IOSC_ECC_SIGNATURE_SIZE, ES_PID);
      }
      iosc_delete_object(iosc, key, ES_PID);
   }
   iosc_delete_object(iosc, issuer_key, ES_PID);
   return ret;
}

/* Tickets for titles */

int32_t es_ticket_from_view(const es_core_t *es, const uint8_t *view, int version,
      uint8_t *ticket, uint32_t *size)
{
   const uint64_t title_id  = common_read_be64(view + offsetof(es_ticket_view_t, title_id));
   const uint64_t ticket_id = common_read_be64(view + offsetof(es_ticket_view_t, ticket_id));
   es_blob_t installed      = { NULL, 0 };
   const uint8_t *found     = NULL;
   size_t found_size        = 0;
   int32_t ret              = IPC_SUCCESS;

   if (version == ES_ANY_TICKET_VERSION)
      version = view[offsetof(es_ticket_view_t, version)];
   es_find_ticket(es, title_id, version, &installed);
   if (es_ticket_is_valid(&installed))
      found = ticket ? es_ticket_find(&installed, ticket_id, &found_size) : installed.bytes;

   if (!found)
      ret = ES_NO_TICKET;
   else if (!ticket)
      *size = es_ticket_size(&installed);
   else if (!es->active)
      ret = ES_EINVAL;
   /* This is IOS's check. What the 5 is for is not known. */
   else if (!es_permits_active_title(es, found + offsetof(es_ticket_t, permitted_title_id),
                  found + offsetof(es_ticket_t, permitted_title_mask))
         || (found[offsetof(es_ticket_t, title_export_allowed)] & 0xf) != 5)
      ret = ES_EACCES;
   else if (found_size > *size)
      ret = ES_EINVAL;
   else
      memcpy(ticket, found, found_size);
   es_blob_free(&installed);
   return ret;
}

/* Who gets a stream key for a title, as IOS checks it. Other than that these are what it checks,
 * little is known of the flags. */
static int32_t es_check_stream_key(const es_core_t *es, uint32_t uid, const uint8_t *view,
      const es_blob_t *tmd)
{
   const uint32_t flags          = es_tmd_title_flags(tmd);
   const bool is_wfs             = (flags & ES_TITLE_FLAG_WFS_MAYBE) != 0;
   const uint8_t *permitted_id   = view + offsetof(es_ticket_view_t, permitted_title_id);
   const uint8_t *permitted_mask = view + offsetof(es_ticket_view_t, permitted_title_mask);

   if (is_wfs == ((flags & ES_TITLE_FLAG_0x4) != 0))
      return ES_EINVAL;
   /* Only the PPC and the process of the WFS modules can have one, and only those for WFS titles */
   if (uid != ES_PID_UNKNOWN && (uid < ES_FIRST_PPC_UID || is_wfs))
      return ES_EINVAL;
   if (common_read_be64(view + offsetof(es_ticket_view_t, title_id)) != es_tmd_title_id(tmd))
      return ES_EINVAL;
   if ((uid == ES_PID_UNKNOWN
            && (~common_read_be32(permitted_mask) & 0x13) != common_read_be32(permitted_id))
         || !es->active || !es_permits_active_title(es, permitted_id, permitted_mask))
      return ES_EACCES;
   return IPC_SUCCESS;
}

int32_t es_set_up_stream_key(es_core_t *es, uint32_t uid, const uint8_t *view,
      const es_blob_t *tmd, uint32_t *handle)
{
   const uint64_t ticket_id = common_read_be64(view + offsetof(es_ticket_view_t, ticket_id));
   es_blob_t installed      = { NULL, 0 };
   const uint8_t *ticket    = NULL;
   size_t ticket_size;
   int32_t ret = es_check_stream_key(es, uid, view, tmd);

   if (ret != IPC_SUCCESS)
      return ret;
   es_find_ticket(es, es_tmd_title_id(tmd), ES_ANY_TICKET_VERSION, &installed);
   if (!es_ticket_is_valid(&installed))
      ret = FS_ENOENT;
   else
   {
      ticket = es_ticket_find(&installed, ticket_id, &ticket_size);
      if (!ticket)
         ret = ES_NO_TICKET;
   }
   if (ret == IPC_SUCCESS)
      ret = es_verify_with_store(es, ES_SIGNED_TMD, tmd, true);
   if (ret == IPC_SUCCESS)
      ret = es_verify_with_store(es, ES_SIGNED_TICKET, &installed, true);
   if (ret == IPC_SUCCESS)
      ret = es_import_title_key(es, ticket,
            1u << (uid >= ES_FIRST_PPC_UID ? ES_PID_PPCBOOT : uid), handle);
   es_blob_free(&installed);
   return ret;
}
