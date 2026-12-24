/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/ConfigManager.h"
#include "Core/IOS/ES/EsCore.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/WiiNand.h"

/* The commands of /dev/es: what they take from memory and leave there */

#define ES_PID 1

/* What sending a command and its reply takes, for those whose time is known */
#define ES_IPC_OVERHEAD_TICKS (2700 * 12)

#define ES_COMMAND_IMPORT_TICKET 0x01
#define ES_COMMAND_IMPORT_TITLE 0x02
#define ES_COMMAND_IMPORT_CONTENT_BEGIN 0x03
#define ES_COMMAND_IMPORT_CONTENT_DATA 0x04
#define ES_COMMAND_IMPORT_CONTENT_END 0x05
#define ES_COMMAND_IMPORT_DONE 0x06
#define ES_COMMAND_GET_DEVICE_ID 0x07
#define ES_COMMAND_OPEN_ACTIVE_CONTENT 0x09
#define ES_COMMAND_READ_CONTENT 0x0a
#define ES_COMMAND_CLOSE_CONTENT 0x0b
#define ES_COMMAND_GET_TICKET_COUNT 0x0c
#define ES_COMMAND_GET_TICKETS 0x0d
#define ES_COMMAND_GET_TITLE_COUNT 0x0e
#define ES_COMMAND_GET_TITLES 0x0f
#define ES_COMMAND_GET_CONTENT_COUNT 0x10
#define ES_COMMAND_GET_CONTENTS 0x11
#define ES_COMMAND_GET_VIEWS 0x13
#define ES_COMMAND_GET_TMD_VIEW_SIZE 0x14
#define ES_COMMAND_GET_TMD_VIEW 0x15
#define ES_COMMAND_GET_CONSUMPTION 0x16
#define ES_COMMAND_DELETE_TITLE 0x17
#define ES_COMMAND_DELETE_TICKET 0x18
#define ES_COMMAND_DI_GET_TMD_VIEW_SIZE 0x19
#define ES_COMMAND_DI_GET_TMD_VIEW 0x1a
#define ES_COMMAND_DI_GET_TICKET_VIEW 0x1b
#define ES_COMMAND_DI_VERIFY 0x1c
#define ES_COMMAND_GET_TITLE_DIRECTORY 0x1d
#define ES_COMMAND_GET_DEVICE_CERT 0x1e
#define ES_COMMAND_GET_TITLE_ID 0x20
#define ES_COMMAND_DELETE_TITLE_CONTENTS 0x22
#define ES_COMMAND_SEEK_CONTENT 0x23
#define ES_COMMAND_OPEN_CONTENT 0x24
#define ES_COMMAND_EXPORT_TITLE 0x26
#define ES_COMMAND_EXPORT_CONTENT_BEGIN 0x27
#define ES_COMMAND_EXPORT_CONTENT_DATA 0x28
#define ES_COMMAND_EXPORT_CONTENT_END 0x29
#define ES_COMMAND_EXPORT_DONE 0x2a
#define ES_COMMAND_IMPORT_TMD 0x2b
#define ES_COMMAND_ENCRYPT 0x2c
#define ES_COMMAND_DECRYPT 0x2d
#define ES_COMMAND_GET_BOOT2_VERSION 0x2e
#define ES_COMMAND_IMPORT_CANCEL 0x2f
#define ES_COMMAND_SIGN 0x30
#define ES_COMMAND_VERIFY_SIGN 0x31
#define ES_COMMAND_GET_TMD_CONTENT_COUNT 0x32
#define ES_COMMAND_GET_TMD_CONTENTS 0x33
#define ES_COMMAND_GET_TMD_SIZE 0x34
#define ES_COMMAND_GET_TMD 0x35
#define ES_COMMAND_GET_SHARED_CONTENT_COUNT 0x36
#define ES_COMMAND_GET_SHARED_CONTENTS 0x37
#define ES_COMMAND_DELETE_SHARED_CONTENT 0x38
#define ES_COMMAND_DI_GET_TMD_SIZE 0x39
#define ES_COMMAND_DI_GET_TMD 0x3a
#define ES_COMMAND_DI_VERIFY_WITH_VIEW 0x3b
#define ES_COMMAND_SET_UP_STREAM_KEY 0x3c
#define ES_COMMAND_DELETE_STREAM_KEY 0x3d
#define ES_COMMAND_DELETE_CONTENT 0x3e
#define ES_COMMAND_GET_V0_TICKET 0x40
#define ES_COMMAND_GET_TICKET_SIZE 0x43
#define ES_COMMAND_GET_TICKET 0x44
#define ES_COMMAND_CHECK_KOREA_REGION 0x45

void es_context_do_state(es_context_t *context, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, context->uid);
   POINTER_WRAP_DO(p, context->gid);
   es_transfer_do_state(&context->transfer, p);
   pointer_wrap_do_bool(p, &context->active);
   POINTER_WRAP_DO(p, context->ipc_fd);
}

/* What requests hold */

static bool es_are_valid(const mem_buffer_t *buffers, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      if (buffers[i].size && !buffers[i].address)
         return false;
   }
   return true;
}

bool es_request_has(const es_request_t *request, uint32_t in_count, uint32_t out_count)
{
   return request->in_count == in_count && request->out_count == out_count
      && es_are_valid(request->in, in_count) && es_are_valid(request->out, out_count);
}

static uint32_t es_read_u32(const es_request_t *request, int in)
{
   return mem_read_u32(request->memory, request->in[in].address);
}

static uint64_t es_read_u64(const es_request_t *request, int in)
{
   return mem_read_u64(request->memory, request->in[in].address);
}

static int32_t es_reply_u32(const es_request_t *request, uint32_t value)
{
   mem_write_u32(request->memory, value, request->out[0].address);
   return IPC_SUCCESS;
}

/* A buffer where it lies in memory; NULL for one that does not */
static uint8_t *es_lend(const es_request_t *request, const mem_buffer_t *buffer)
{
   return mem_get_pointer_for_range(request->memory, buffer->address, buffer->size);
}

/* The same, where NULL is fine for one that is empty */
static bool es_lend_any(const es_request_t *request, const mem_buffer_t *buffer, uint8_t **out)
{
   *out = buffer->size ? es_lend(request, buffer) : NULL;
   return *out || !buffer->size;
}

/* A TMD in memory as a blob, which is not to be freed; an invalid one when it is none */
static es_blob_t es_lend_tmd(const es_request_t *request, int in)
{
   es_blob_t tmd = { NULL, 0 };
   tmd.bytes     = es_lend(request, &request->in[in]);
   if (tmd.bytes)
      tmd.size = request->in[in].size;
   return tmd;
}

/* The TMD of the installed title whose ID the first buffer has; false when there is none */
static bool es_find_requested_tmd(const es_core_t *es, const es_request_t *request, es_blob_t *tmd,
      uint64_t *ticks)
{
   memset(tmd, 0, sizeof(*tmd));
   es_find_tmd(es, es_read_u64(request, 0), tmd, ticks);
   if (es_tmd_is_valid(tmd))
      return true;
   es_blob_free(tmd);
   return false;
}

/* Imports */

static int32_t es_cmd_import_ticket(es_core_t *es, const es_request_t *request)
{
   uint8_t *ticket;
   uint8_t *certs;
   if (!es_request_has(request, 3, 0) || !es_lend_any(request, &request->in[0], &ticket)
         || !es_lend_any(request, &request->in[1], &certs))
      return ES_EINVAL;
   return es_import_ticket(es, ticket, request->in[0].size, certs, request->in[1].size, true,
         true);
}

static int32_t es_cmd_import_title(es_core_t *es, es_context_t *context,
      const es_request_t *request)
{
   const uint8_t *tmd;
   uint8_t *certs;
   if (!es_request_has(request, 4, 0) || !es_tmd_is_valid_size(request->in[0].size))
      return ES_EINVAL;
   tmd = es_lend(request, &request->in[0]);
   if (!tmd || !es_lend_any(request, &request->in[1], &certs))
      return ES_EINVAL;
   return es_import_title(es, &context->transfer, tmd, request->in[0].size, certs,
         request->in[1].size, true);
}

static int32_t es_cmd_import_tmd(es_core_t *es, es_context_t *context,
      const es_request_t *request)
{
   const uint8_t *tmd;
   if (!es_request_has(request, 1, 0) || !es_tmd_is_valid_size(request->in[0].size))
      return ES_EINVAL;
   tmd = es_lend(request, &request->in[0]);
   return tmd ? es_import_tmd(es, &context->transfer, tmd, request->in[0].size) : ES_EINVAL;
}

static int32_t es_cmd_import_content_data(es_context_t *context, const es_request_t *request)
{
   uint8_t *data;
   uint8_t *out;
   if (!es_request_has(request, 2, 0) || !es_lend_any(request, &request->in[1], &data))
      return ES_EINVAL;
   out = es_import_content_data(&context->transfer, request->in[1].size);
   if (!out)
      return ES_EIO;
   if (data)
      memcpy(out, data, request->in[1].size);
   return IPC_SUCCESS;
}

/* Exports */

static int32_t es_cmd_export_title(es_core_t *es, es_context_t *context,
      const es_request_t *request)
{
   if (!es_request_has(request, 1, 1) || request->in[0].size != 8)
      return ES_EINVAL;
   return es_export_title(es, &context->transfer, es_read_u64(request, 0),
         es_lend(request, &request->out[0]), request->out[0].size);
}

static int32_t es_cmd_export_content_data(es_core_t *es, es_context_t *context,
      const es_request_t *request)
{
   mem_buffer_t padded;
   uint8_t *data;
   if (!es_request_has(request, 1, 1) || request->in[0].size != 4 || !request->out[0].size)
      return ES_EINVAL;
   /* All that is written to has to be in memory, not just what is asked for */
   padded.address = request->out[0].address;
   padded.size    = common_align_up_u32(request->out[0].size, 32);
   data           = padded.size ? es_lend(request, &padded) : NULL;
   return es_export_content_data(es, &context->transfer, es_read_u32(request, 0), data,
         request->out[0].size);
}

/* Contents to read */

static int32_t es_cmd_open_content(es_core_t *es, uint32_t uid, es_request_t *request)
{
   es_blob_t tmd;
   int32_t ret;
   if (!es_request_has(request, 3, 0) || request->in[0].size != 8
         || request->in[1].size != sizeof(es_ticket_view_t) || request->in[2].size != 4)
      return ES_EINVAL;
   /* TODO: check the ticket view, check permissions */
   if (!es_find_requested_tmd(es, request, &tmd, &request->ticks))
      return FS_ENOENT;
   ret = es_open_content(es, &tmd, es_read_u32(request, 2), uid, &request->ticks);
   es_blob_free(&tmd);
   return ret;
}

static int32_t es_cmd_open_active_content(es_core_t *es, uint32_t uid, es_request_t *request)
{
   es_uid_map_t map;
   uint32_t title_uid;
   if (!es_request_has(request, 1, 0) || request->in[0].size != 4 || !es->active)
      return ES_EINVAL;
   es_uid_map_load(&map, es->fs, &request->ticks);
   title_uid = es_uid_map_get(&map, es->nand, es_active_title_id(es));
   es_uid_map_free(&map);
   if (uid && uid != title_uid)
      return ES_EACCES;
   return es_open_content(es, &es->tmd, es_read_u32(request, 0), uid, &request->ticks);
}

static int32_t es_cmd_read_content(es_core_t *es, uint32_t uid, es_request_t *request)
{
   if (!es_request_has(request, 1, 1) || request->in[0].size != 4)
      return ES_EINVAL;
   return es_read_content(es, es_read_u32(request, 0), es_lend(request, &request->out[0]),
         request->out[0].size, uid, &request->ticks);
}

static int32_t es_cmd_close_content(es_core_t *es, uint32_t uid, es_request_t *request)
{
   if (!es_request_has(request, 1, 0) || request->in[0].size != 4)
      return ES_EINVAL;
   return es_close_content(es, es_read_u32(request, 0), uid, &request->ticks);
}

static int32_t es_cmd_seek_content(es_core_t *es, uint32_t uid, es_request_t *request)
{
   if (!es_request_has(request, 3, 0))
      return ES_EINVAL;
   return es_seek_content(es, es_read_u32(request, 0), es_read_u32(request, 1),
         es_read_u32(request, 2), uid, &request->ticks);
}

/* Lists of titles and contents. They are written until there is no more room. */

typedef struct es_list
{
   memory_manager_t *memory;
   uint32_t address;
   uint32_t max_count;
   uint32_t count;
} es_list_t;

static bool es_count_title(uint64_t title_id, void *context)
{
   (void)title_id;
   ++*(uint32_t*)context;
   return true;
}

static bool es_list_title(uint64_t title_id, void *context)
{
   es_list_t *const list = (es_list_t*)context;
   if (list->count >= list->max_count)
      return false;
   mem_write_u64(list->memory, title_id, list->address + 8 * list->count);
   list->count++;
   return true;
}

static int32_t es_cmd_title_count(const es_core_t *es, const es_request_t *request,
      bool with_ticket)
{
   uint32_t count = 0;
   if (!es_request_has(request, 0, 1) || request->out[0].size != 4)
      return ES_EINVAL;
   if (with_ticket)
      es_for_each_ticket(es, es_count_title, &count);
   else
      es_for_each_title(es, es_count_title, &count);
   return es_reply_u32(request, count);
}

static int32_t es_cmd_titles(const es_core_t *es, const es_request_t *request, bool with_ticket)
{
   es_list_t list;
   if (!es_request_has(request, 1, 1))
      return ES_EINVAL;
   list.memory    = request->memory;
   list.address   = request->out[0].address;
   list.max_count = es_read_u32(request, 0);
   list.count     = 0;
   if (list.max_count && with_ticket)
      es_for_each_ticket(es, es_list_title, &list);
   else if (list.max_count)
      es_for_each_title(es, es_list_title, &list);
   return IPC_SUCCESS;
}

/* How many of a TMD's contents are stored, and then their IDs */
static int32_t es_reply_content_count(const es_core_t *es, const es_request_t *request,
      const es_blob_t *tmd)
{
   if (request->out[0].size != 4 || !es_tmd_is_valid(tmd))
      return ES_EINVAL;
   return es_reply_u32(request, es_stored_content_count(es, tmd, false));
}

static int32_t es_reply_contents(const es_core_t *es, const es_request_t *request,
      const es_blob_t *tmd)
{
   const unsigned num_contents = es_tmd_num_contents(tmd);
   es_content_t content;
   uint32_t max_count;
   uint32_t count = 0;
   unsigned i;

   if (request->in[1].size != 4)
      return ES_EINVAL;
   max_count = es_read_u32(request, 1);
   if (request->out[0].size != max_count * 4)
      return ES_EINVAL;
   for (i = 0; i < num_contents && count < max_count; i++)
   {
      if (!es_tmd_content(tmd, (uint16_t)i, &content)
            || !es_is_content_stored(es, es_tmd_title_id(tmd), &content, false))
         continue;
      mem_write_u32(request->memory, content.id, request->out[0].address + 4 * count);
      count++;
   }
   return IPC_SUCCESS;
}

static int32_t es_cmd_content_count(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   int32_t ret;
   if (!es_request_has(request, 1, 1) || request->in[0].size != 8)
      return ES_EINVAL;
   if (!es_find_requested_tmd(es, request, &tmd, NULL))
      return FS_ENOENT;
   ret = es_reply_content_count(es, request, &tmd);
   es_blob_free(&tmd);
   return ret;
}

static int32_t es_cmd_contents(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   int32_t ret;
   if (!es_request_has(request, 2, 1) || request->in[0].size != 8)
      return ES_EINVAL;
   if (!es_find_requested_tmd(es, request, &tmd, NULL))
      return FS_ENOENT;
   ret = es_reply_contents(es, request, &tmd);
   es_blob_free(&tmd);
   return ret;
}

static int32_t es_cmd_tmd_content_count(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   if (!es_request_has(request, 1, 1))
      return ES_EINVAL;
   tmd = es_lend_tmd(request, 0);
   return es_reply_content_count(es, request, &tmd);
}

static int32_t es_cmd_tmd_contents(es_core_t *es, const es_request_t *request)
{
   es_blob_t certs = { NULL, 0 };
   es_blob_t tmd;
   int32_t ret;
   if (!es_request_has(request, 2, 1))
      return ES_EINVAL;
   tmd = es_lend_tmd(request, 0);
   if (!es_tmd_is_valid(&tmd))
      return ES_EINVAL;
   ret = es_read_cert_store(es, &certs);
   if (ret == IPC_SUCCESS)
      ret = es_verify(es, ES_SIGNED_TMD, tmd.bytes, tmd.size, certs.bytes, certs.size, true, NULL);
   es_blob_free(&certs);
   return ret == IPC_SUCCESS ? es_reply_contents(es, request, &tmd) : ret;
}

static int32_t es_cmd_shared_contents(const es_core_t *es, const es_request_t *request)
{
   es_shared_map_t map;
   uint32_t max_count;
   uint32_t i;
   if (!es_request_has(request, 1, 1) || request->in[0].size != 4)
      return ES_EINVAL;
   max_count = es_read_u32(request, 0);
   if (request->out[0].size != ES_SHA1_SIZE * max_count)
      return ES_EINVAL;
   if (!max_count)
      return IPC_SUCCESS;
   es_shared_map_load(&map, es->fs, NULL);
   for (i = 0; i < map.count && i < max_count; i++)
      mem_copy_to_emu(request->memory, request->out[0].address + ES_SHA1_SIZE * i,
            map.entries[i].sha1, ES_SHA1_SIZE);
   es_shared_map_free(&map);
   return IPC_SUCCESS;
}

/* TMDs and their views */

static int32_t es_cmd_tmd_size(const es_core_t *es, const es_request_t *request, bool of_view)
{
   es_blob_t tmd;
   size_t size;
   if (!es_request_has(request, 1, 1))
      return ES_EINVAL;
   if (!es_find_requested_tmd(es, request, &tmd, NULL))
      return FS_ENOENT;
   size = of_view ? es_tmd_view_size(&tmd) : tmd.size;
   es_blob_free(&tmd);
   return es_reply_u32(request, (uint32_t)size);
}

static int32_t es_cmd_tmd(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   int32_t ret = ES_EINVAL;
   if (!es_request_has(request, 2, 1))
      return ES_EINVAL;
   if (!es_find_requested_tmd(es, request, &tmd, NULL))
      return FS_ENOENT;
   if (tmd.size == request->out[0].size)
   {
      mem_copy_to_emu(request->memory, request->out[0].address, tmd.bytes, tmd.size);
      ret = IPC_SUCCESS;
   }
   es_blob_free(&tmd);
   return ret;
}

/* Makes the view where it goes in memory */
static int32_t es_reply_tmd_view(const es_request_t *request, const es_blob_t *tmd)
{
   mem_buffer_t buffer = request->out[0];
   uint8_t *view;
   if (es_tmd_view_size(tmd) > buffer.size)
      return ES_EINVAL;
   buffer.size = (uint32_t)es_tmd_view_size(tmd);
   view        = es_lend(request, &buffer);
   if (!view)
      return ES_EINVAL;
   es_tmd_view(tmd, view);
   return IPC_SUCCESS;
}

static int32_t es_cmd_tmd_view(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   int32_t ret;
   if (!es_request_has(request, 2, 1) || request->in[0].size != 8 || request->in[1].size != 4
         || es_read_u32(request, 1) != request->out[0].size)
      return ES_EINVAL;
   if (!es_find_requested_tmd(es, request, &tmd, NULL))
      return FS_ENOENT;
   ret = es_reply_tmd_view(request, &tmd);
   es_blob_free(&tmd);
   return ret;
}

/* The TMD in the request, or that of the title that runs where the request has none; lent, and
 * invalid when there is neither */
static es_blob_t es_get_di_tmd(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd = { NULL, 0 };
   if (request->in[0].size >= 4 * 1024 * 1024)
      return tmd;
   if (request->in[0].size)
      return es_lend_tmd(request, 0);
   return es->active ? es->tmd : tmd;
}

static int32_t es_cmd_di_tmd_view_size(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   if (!es_request_has(request, 1, 1) || request->out[0].size != 4)
      return ES_EINVAL;
   tmd = es_get_di_tmd(es, request);
   if (!es_tmd_is_valid(&tmd))
      return ES_EINVAL;
   return es_reply_u32(request, (uint32_t)es_tmd_view_size(&tmd));
}

static int32_t es_cmd_di_tmd_view(const es_core_t *es, const es_request_t *request)
{
   es_blob_t tmd;
   if (!es_request_has(request, 2, 1) || request->in[1].size != 4
         || es_read_u32(request, 1) != request->out[0].size)
      return ES_EINVAL;
   tmd = es_get_di_tmd(es, request);
   return es_tmd_is_valid(&tmd) ? es_reply_tmd_view(request, &tmd) : ES_EINVAL;
}

static int32_t es_cmd_di_tmd_size(const es_core_t *es, const es_request_t *request)
{
   if (!es_request_has(request, 0, 1) || request->out[0].size != 4 || !es->active)
      return ES_EINVAL;
   return es_reply_u32(request, (uint32_t)es->tmd.size);
}

static int32_t es_cmd_di_tmd(const es_core_t *es, const es_request_t *request)
{
   if (!es_request_has(request, 1, 1) || request->in[0].size != 4
         || es_read_u32(request, 0) != request->out[0].size || !es->active
         || es->tmd.size > request->out[0].size)
      return ES_EINVAL;
   mem_copy_to_emu(request->memory, request->out[0].address, es->tmd.bytes, es->tmd.size);
   return IPC_SUCCESS;
}

/* Tickets and their views */

/* HACK: disc titles that are booted without the system menu do not need the IOS they want to be
 * installed, as that would take a disc update. For those that ask for its ticket to reload it, as
 * Gecko does, it has to look like it is there. */
static bool es_fakes_ios_ticket(const es_core_t *es, uint64_t title_id)
{
   return es_title_is_type(title_id, ES_TITLE_SYSTEM) && title_id != WII_SYSTEM_MENU_TITLE
      && g_core_config.disc_booted_from_game_list && es->active
      && es_title_is_disc(es_active_title_id(es));
}

/* The views go to views, for as many as there is room for; NULL to have them counted */
static uint32_t es_get_ticket_views(const es_core_t *es, uint64_t title_id, uint8_t *views,
      uint32_t max_views)
{
   es_blob_t ticket = { NULL, 0 };
   uint32_t count   = 0;
   uint32_t i;

   if (!ios_title_is_emulated(title_id))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
            "IOS title %08x%08x is not emulated", (unsigned)(title_id >> 32),
            (unsigned)(title_id & 0xffffffffu));
      return 0;
   }
   es_find_ticket(es, title_id, ES_ANY_TICKET_VERSION, &ticket);
   if (es_ticket_is_valid(&ticket))
   {
      count = (uint32_t)es_ticket_count(&ticket);
      for (i = 0; views && i < count && i < max_views; i++)
         es_ticket_get_view(ticket.bytes, i, views + i * sizeof(es_ticket_view_t));
   }
   es_blob_free(&ticket);
   return count;
}

static int32_t es_cmd_view_count(const es_core_t *es, const es_request_t *request)
{
   uint64_t title_id;
   uint32_t count;
   if (!es_request_has(request, 1, 1))
      return ES_EINVAL;
   title_id = es_read_u64(request, 0);
   count    = es_get_ticket_views(es, title_id, NULL, 0);
   if (ios_title_is_emulated(title_id) && es_fakes_ios_ticket(es, title_id))
      count = 1;
   return es_reply_u32(request, count);
}

static int32_t es_cmd_views(const es_core_t *es, const es_request_t *request)
{
   uint64_t title_id;
   uint32_t max_views;
   uint8_t *views = NULL;
   size_t room;
   if (!es_request_has(request, 2, 1))
      return ES_EINVAL;
   title_id  = es_read_u64(request, 0);
   max_views = es_read_u32(request, 1);
   /* The software gives no size it has to keep to, so it is what is left of memory */
   if (max_views)
      views = mem_get_pointer_and_size(request->memory, request->out[0].address, &room);
   if (views && max_views > room / sizeof(es_ticket_view_t))
      max_views = (uint32_t)(room / sizeof(es_ticket_view_t));
   if (!es_get_ticket_views(es, title_id, views, max_views) && ios_title_is_emulated(title_id)
         && es_fakes_ios_ticket(es, title_id))
      mem_memset(request->memory, request->out[0].address, 0, sizeof(es_ticket_view_t));
   return IPC_SUCCESS;
}

static int32_t es_cmd_di_ticket_view(const es_core_t *es, const es_request_t *request)
{
   const uint8_t *ticket = NULL;
   uint8_t *view;
   if (!es_request_has(request, 1, 1) || request->out[0].size != sizeof(es_ticket_view_t))
      return ES_EINVAL;
   if (request->in[0].size == sizeof(es_ticket_t))
      ticket = es_lend(request, &request->in[0]);
   else if (!request->in[0].size && es->active)
      ticket = es->ticket.bytes;
   view = es_lend(request, &request->out[0]);
   if (!ticket || !view)
      return ES_EINVAL;
   es_ticket_get_view(ticket, 0, view);
   return IPC_SUCCESS;
}

static int32_t es_cmd_v0_ticket(const es_core_t *es, const es_request_t *request)
{
   const uint8_t *view;
   uint8_t *ticket;
   uint32_t size = sizeof(es_ticket_t);
   if (!es_request_has(request, 1, 1) || request->in[0].size != sizeof(es_ticket_view_t)
         || request->out[0].size != size)
      return ES_EINVAL;
   view   = es_lend(request, &request->in[0]);
   ticket = es_lend(request, &request->out[0]);
   return view && ticket ? es_ticket_from_view(es, view, 0, ticket, &size) : ES_EINVAL;
}

static int32_t es_cmd_ticket_size(const es_core_t *es, const es_request_t *request)
{
   const uint8_t *view;
   uint32_t size = 0;
   int32_t ret   = ES_EINVAL;
   if (!es_request_has(request, 1, 1) || request->in[0].size != sizeof(es_ticket_view_t)
         || request->out[0].size != 4)
      return ES_EINVAL;
   view = es_lend(request, &request->in[0]);
   if (view)
      ret = es_ticket_from_view(es, view, ES_ANY_TICKET_VERSION, NULL, &size);
   es_reply_u32(request, size);
   return ret;
}

static int32_t es_cmd_ticket(const es_core_t *es, const es_request_t *request)
{
   const uint8_t *view;
   uint8_t *ticket;
   uint32_t size;
   if (!es_request_has(request, 2, 1) || request->in[0].size != sizeof(es_ticket_view_t)
         || request->in[1].size != 4)
      return ES_EINVAL;
   size   = es_read_u32(request, 1);
   view   = es_lend(request, &request->in[0]);
   ticket = es_lend(request, &request->out[0]);
   if (size != request->out[0].size || !view || !ticket)
      return ES_EINVAL;
   return es_ticket_from_view(es, view, ES_ANY_TICKET_VERSION, ticket, &size);
}

/* Deleting */

static int32_t es_cmd_delete_ticket(es_core_t *es, const es_request_t *request)
{
   const uint8_t *view;
   if (!es_request_has(request, 1, 0) || request->in[0].size != sizeof(es_ticket_view_t))
      return ES_EINVAL;
   view = es_lend(request, &request->in[0]);
   return view ? es_delete_ticket(es, view) : ES_EINVAL;
}

static int32_t es_cmd_delete_shared_content(es_core_t *es, const es_request_t *request)
{
   uint8_t sha1[ES_SHA1_SIZE];
   if (!es_request_has(request, 1, 0) || request->in[0].size != sizeof(sha1))
      return ES_EINVAL;
   mem_copy_from_emu(request->memory, sha1, request->in[0].address, sizeof(sha1));
   return es_delete_shared_content(es, sha1);
}

/* Keys and signatures */

static int32_t es_cmd_crypt(es_core_t *es, const es_request_t *request, bool encrypt)
{
   uint8_t *in;
   uint8_t *out;
   uint8_t *iv;
   uint32_t size;
   uint32_t key;
   mem_buffer_t buffer;
   if (!es_request_has(request, 3, 2))
      return ES_EINVAL;
   /* TODO: check whether the title that runs is allowed to use the key */
   key            = es_read_u32(request, 0);
   size           = request->in[2].size;
   buffer.address = request->out[0].address;
   buffer.size    = 16;
   iv             = es_lend(request, &buffer);
   buffer.address = request->out[1].address;
   buffer.size    = size;
   if (!iv || !es_lend_any(request, &request->in[2], &in) || !es_lend_any(request, &buffer, &out))
      return ES_EINVAL;
   return encrypt ? iosc_encrypt(es->iosc, key, iv, in, size, out, ES_PID)
                  : iosc_decrypt(es->iosc, key, iv, in, size, out, ES_PID);
}

static int32_t es_cmd_device_cert(const es_core_t *es, const es_request_t *request)
{
   uint8_t cert[sizeof(es_cert_ecc_t)];
   if (!es_request_has(request, 0, 1) || request->out[0].size != sizeof(cert))
      return ES_EINVAL;
   iosc_device_certificate(es->iosc, cert);
   mem_copy_to_emu(request->memory, request->out[0].address, cert, sizeof(cert));
   return IPC_SUCCESS;
}

static int32_t es_cmd_sign(const es_core_t *es, const es_request_t *request)
{
   mem_buffer_t buffer;
   uint8_t *data;
   uint8_t *signature;
   uint8_t *cert;
   if (!es_request_has(request, 1, 2) || !es->active)
      return ES_EINVAL;
   buffer.address = request->out[0].address;
   buffer.size    = IOSC_ECC_SIGNATURE_SIZE;
   signature      = es_lend(request, &buffer);
   buffer.address = request->out[1].address;
   buffer.size    = sizeof(es_cert_ecc_t);
   cert           = es_lend(request, &buffer);
   if (!signature || !cert || !es_lend_any(request, &request->in[0], &data))
      return ES_EINVAL;
   iosc_sign(es->iosc, signature, cert, es_active_title_id(es), data, request->in[0].size);
   return IPC_SUCCESS;
}

static int32_t es_cmd_verify_sign(es_core_t *es, const es_request_t *request)
{
   const uint8_t *signature;
   uint8_t *data;
   uint8_t *certs;
   if (!es_request_has(request, 3, 0) || request->in[1].size != IOSC_ECC_SIGNATURE_SIZE)
      return ES_EINVAL;
   signature = es_lend(request, &request->in[1]);
   if (!signature || !es_lend_any(request, &request->in[0], &data)
         || !es_lend_any(request, &request->in[2], &certs))
      return ES_EINVAL;
   return es_verify_sign(es, data, request->in[0].size, signature, certs, request->in[2].size);
}

static int32_t es_cmd_set_up_stream_key(es_core_t *es, uint32_t uid, const es_request_t *request)
{
   const uint8_t *view;
   uint32_t key = 0;
   int32_t ret  = ES_EINVAL;
   es_blob_t tmd;
   if (!es_request_has(request, 2, 1) || request->in[0].size != sizeof(es_ticket_view_t)
         || !es_tmd_is_valid_size(request->in[1].size) || request->out[0].size != 4)
      return ES_EINVAL;
   tmd = es_lend_tmd(request, 1);
   if (!es_tmd_is_valid(&tmd))
      return ES_EINVAL;
   view = es_lend(request, &request->in[0]);
   if (view)
      ret = es_set_up_stream_key(es, uid, view, &tmd, &key);
   es_reply_u32(request, key);
   return ret;
}

int32_t es_core_ioctlv(es_core_t *es, es_context_t *context, es_request_t *request)
{
   es_title_transfer_t *const transfer = &context->transfer;

   switch (request->command)
   {
      case ES_COMMAND_IMPORT_TICKET:
         return es_cmd_import_ticket(es, request);
      case ES_COMMAND_IMPORT_TITLE:
         return es_cmd_import_title(es, context, request);
      case ES_COMMAND_IMPORT_TMD:
         return es_cmd_import_tmd(es, context, request);
      case ES_COMMAND_IMPORT_CONTENT_BEGIN:
         return !es_request_has(request, 2, 0) ? ES_EINVAL
            : es_import_content_begin(transfer, es_read_u64(request, 0), es_read_u32(request, 1));
      case ES_COMMAND_IMPORT_CONTENT_DATA:
         return es_cmd_import_content_data(context, request);
      case ES_COMMAND_IMPORT_CONTENT_END:
         return !es_request_has(request, 1, 0) ? ES_EINVAL : es_import_content_end(es, transfer);
      case ES_COMMAND_IMPORT_DONE:
         return !es_request_has(request, 0, 0) ? ES_EINVAL : es_import_done(es, transfer);
      case ES_COMMAND_IMPORT_CANCEL:
         return !es_request_has(request, 0, 0) ? ES_EINVAL : es_import_cancel(es, transfer);

      case ES_COMMAND_EXPORT_TITLE:
         return es_cmd_export_title(es, context, request);
      case ES_COMMAND_EXPORT_CONTENT_BEGIN:
         return !es_request_has(request, 2, 0) || request->in[0].size != 8
               || request->in[1].size != 4 ? ES_EINVAL
            : es_export_content_begin(es, transfer, es_read_u64(request, 0),
                  es_read_u32(request, 1));
      case ES_COMMAND_EXPORT_CONTENT_DATA:
         return es_cmd_export_content_data(es, context, request);
      case ES_COMMAND_EXPORT_CONTENT_END:
         return !es_request_has(request, 1, 0) || request->in[0].size != 4 ? ES_EINVAL
            : es_export_content_end(es, transfer, es_read_u32(request, 0));
      case ES_COMMAND_EXPORT_DONE:
         return es_export_done(es, transfer);

      case ES_COMMAND_OPEN_CONTENT:
         request->ticks = ES_IPC_OVERHEAD_TICKS;
         return es_cmd_open_content(es, context->uid, request);
      case ES_COMMAND_OPEN_ACTIVE_CONTENT:
         request->ticks = ES_IPC_OVERHEAD_TICKS;
         return es_cmd_open_active_content(es, context->uid, request);
      case ES_COMMAND_READ_CONTENT:
         request->ticks = ES_IPC_OVERHEAD_TICKS;
         return es_cmd_read_content(es, context->uid, request);
      case ES_COMMAND_CLOSE_CONTENT:
         request->ticks = ES_IPC_OVERHEAD_TICKS;
         return es_cmd_close_content(es, context->uid, request);
      case ES_COMMAND_SEEK_CONTENT:
         request->ticks = ES_IPC_OVERHEAD_TICKS;
         return es_cmd_seek_content(es, context->uid, request);

      case ES_COMMAND_GET_TITLE_COUNT:
         return es_cmd_title_count(es, request, false);
      case ES_COMMAND_GET_TITLES:
         return es_cmd_titles(es, request, false);
      case ES_COMMAND_GET_TICKET_COUNT:
         return es_cmd_title_count(es, request, true);
      case ES_COMMAND_GET_TICKETS:
         return es_cmd_titles(es, request, true);
      case ES_COMMAND_GET_CONTENT_COUNT:
         return es_cmd_content_count(es, request);
      case ES_COMMAND_GET_CONTENTS:
         return es_cmd_contents(es, request);
      case ES_COMMAND_GET_TMD_CONTENT_COUNT:
         return es_cmd_tmd_content_count(es, request);
      case ES_COMMAND_GET_TMD_CONTENTS:
         return es_cmd_tmd_contents(es, request);
      case ES_COMMAND_GET_SHARED_CONTENT_COUNT:
         return !es_request_has(request, 0, 1) || request->out[0].size != 4 ? ES_EINVAL
            : es_reply_u32(request, es_shared_content_count(es));
      case ES_COMMAND_GET_SHARED_CONTENTS:
         return es_cmd_shared_contents(es, request);

      case ES_COMMAND_GET_TMD_SIZE:
         return es_cmd_tmd_size(es, request, false);
      case ES_COMMAND_GET_TMD:
         return es_cmd_tmd(es, request);
      case ES_COMMAND_GET_TMD_VIEW_SIZE:
         return es_cmd_tmd_size(es, request, true);
      case ES_COMMAND_GET_TMD_VIEW:
         return es_cmd_tmd_view(es, request);
      case ES_COMMAND_DI_GET_TMD_VIEW_SIZE:
         return es_cmd_di_tmd_view_size(es, request);
      case ES_COMMAND_DI_GET_TMD_VIEW:
         return es_cmd_di_tmd_view(es, request);
      case ES_COMMAND_DI_GET_TMD_SIZE:
         return es_cmd_di_tmd_size(es, request);
      case ES_COMMAND_DI_GET_TMD:
         return es_cmd_di_tmd(es, request);

      case ES_COMMAND_GET_VIEW_COUNT:
         return es_cmd_view_count(es, request);
      case ES_COMMAND_GET_VIEWS:
         return es_cmd_views(es, request);
      case ES_COMMAND_DI_GET_TICKET_VIEW:
         return es_cmd_di_ticket_view(es, request);
      case ES_COMMAND_GET_V0_TICKET:
         return es_cmd_v0_ticket(es, request);
      case ES_COMMAND_GET_TICKET_SIZE:
         return es_cmd_ticket_size(es, request);
      case ES_COMMAND_GET_TICKET:
         return es_cmd_ticket(es, request);

      case ES_COMMAND_DELETE_TITLE:
         return !es_request_has(request, 1, 0) || request->in[0].size != 8 ? ES_EINVAL
            : es_delete_title(es, es_read_u64(request, 0));
      case ES_COMMAND_DELETE_TITLE_CONTENTS:
         return !es_request_has(request, 1, 0) || request->in[0].size != 8 ? ES_EINVAL
            : es_delete_title_contents(es, es_read_u64(request, 0));
      case ES_COMMAND_DELETE_CONTENT:
         return !es_request_has(request, 2, 0) || request->in[0].size != 8
               || request->in[1].size != 4 ? ES_EINVAL
            : es_delete_content(es, es_read_u64(request, 0), es_read_u32(request, 1));
      case ES_COMMAND_DELETE_TICKET:
         return es_cmd_delete_ticket(es, request);
      case ES_COMMAND_DELETE_SHARED_CONTENT:
         return es_cmd_delete_shared_content(es, request);

      case ES_COMMAND_GET_DEVICE_ID:
         return !es_request_has(request, 0, 1) || request->out[0].size != 4 ? ES_EINVAL
            : es_reply_u32(request, iosc_device_id(es->iosc));
      case ES_COMMAND_GET_DEVICE_CERT:
         return es_cmd_device_cert(es, request);
      case ES_COMMAND_ENCRYPT:
         return es_cmd_crypt(es, request, true);
      case ES_COMMAND_DECRYPT:
         return es_cmd_crypt(es, request, false);
      case ES_COMMAND_SIGN:
         return es_cmd_sign(es, request);
      case ES_COMMAND_VERIFY_SIGN:
         return es_cmd_verify_sign(es, request);
      case ES_COMMAND_SET_UP_STREAM_KEY:
         return es_cmd_set_up_stream_key(es, context->uid, request);
      case ES_COMMAND_DELETE_STREAM_KEY:
         return !es_request_has(request, 1, 0) || request->in[0].size != 4 ? ES_EINVAL
            : (int32_t)iosc_delete_object(es->iosc, es_read_u32(request, 0), ES_PID);

      case ES_COMMAND_GET_TITLE_ID:
         if (!es_request_has(request, 0, 1) || !es->active)
            return ES_EINVAL;
         mem_write_u64(request->memory, es_active_title_id(es), request->out[0].address);
         return IPC_SUCCESS;
      case ES_COMMAND_GET_TITLE_DIRECTORY:
      {
         char path[COMMON_NAND_PATH_SIZE];
         if (!es_request_has(request, 1, 1))
            return ES_EINVAL;
         common_nand_title_data_path(es_read_u64(request, 0), path, sizeof(path));
         mem_copy_to_emu(request->memory, request->out[0].address, path, strlen(path));
         return IPC_SUCCESS;
      }
      case ES_COMMAND_GET_CONSUMPTION:
         if (!es_request_has(request, 1, 2))
            return ES_EINVAL;
         /* This is at least what crediar's ES module does */
         mem_write_u32(request->memory, 0, request->out[1].address);
         return IPC_SUCCESS;
      case ES_COMMAND_GET_BOOT2_VERSION:
         /* As of 26/02/2012, this was the latest BootMii version */
         return !es_request_has(request, 0, 1) ? ES_EINVAL : es_reply_u32(request, 4);

      /* What only ES itself can use, and what the system menu checks a console's region with: it
       * has an error 003 when there are Korean keys */
      case ES_COMMAND_DI_VERIFY:
      case ES_COMMAND_DI_VERIFY_WITH_VIEW:
      case ES_COMMAND_CHECK_KOREA_REGION:
         return ES_EINVAL;
      default:
         break;
   }
   return IPC_EINVAL;
}
