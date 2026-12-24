/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_ES_ES_CORE_H
#define CORE_IOS_ES_ES_CORE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/NandPaths.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/FS/FsCore.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/ReturnCodes.h"

RETRO_BEGIN_DECLS

/* ES, IOS's title module: the titles, tickets and contents on the NAND, and the title that runs.
 *
 * What returns an int32_t returns IOS's result, negative for errors. Where a function takes ticks,
 * what the file system takes is added to it when it is not NULL. A blob that is filled is for the
 * caller to free, and is one of its own already or zeroes. */

#define ES_MAX_OPEN_CONTENTS 16

typedef struct es_content_slot
{
   bool opened;
   uint64_t fd;
   uint64_t title_id;
   es_content_t content;
   uint32_t uid;
} es_content_slot_t;

/* A content that is being imported or exported */
typedef struct es_content_transfer
{
   bool valid;
   uint32_t id;
   uint8_t iv[16];
   /* What there is of one to import, encrypted; grown by doubling and kept */
   uint8_t *buffer;
   size_t size;
   size_t capacity;
} es_content_transfer_t;

/* A title that is, one content at a time */
typedef struct es_title_transfer
{
   bool valid;
   es_blob_t tmd;
   uint32_t key; /* an IOSC handle, 0 for none */
   es_content_transfer_t content;
} es_title_transfer_t;

typedef struct es_core
{
   nand_fs_t *nand; /* these three lent */
   fs_core_t *fs;
   iosc_t *iosc;

   es_content_slot_t contents[ES_MAX_OPEN_CONTENTS];

   /* The title that runs, when active */
   bool active;
   es_blob_t ticket;
   es_blob_t tmd;
} es_core_t;

/* Makes the NAND's directories and finishes the imports that were not, as ES does when it starts */
void es_core_init(es_core_t *es, nand_fs_t *nand, fs_core_t *fs, iosc_t *iosc);
/* All zeroes is let be */
void es_core_free(es_core_t *es);
void es_core_do_state(es_core_t *es, struct pointer_wrap *p);

/* The title that runs, of which copies are kept; both are valid */
void es_set_active_title(es_core_t *es, const es_blob_t *tmd, const es_blob_t *ticket);
void es_clear_active_title(es_core_t *es);
/* 0 when there is none */
uint64_t es_active_title_id(const es_core_t *es);

/* What is installed. These leave an invalid blob when there is none. */
void es_find_tmd(const es_core_t *es, uint64_t title_id, es_blob_t *tmd, uint64_t *ticks);
/* Of version 0 or 1, or ES_ANY_TICKET_VERSION */
#define ES_ANY_TICKET_VERSION -1
void es_find_ticket(const es_core_t *es, uint64_t title_id, int version, es_blob_t *ticket);

/* Calls visit for each title, which can be without a TMD, or for each that has a ticket, until it
 * returns false */
typedef bool (*es_title_visitor_t)(uint64_t title_id, void *context);
void es_for_each_title(const es_core_t *es, es_title_visitor_t visit, void *context);
void es_for_each_ticket(const es_core_t *es, es_title_visitor_t visit, void *context);

/* Where a title's content is; false for a shared one that is not on the NAND */
bool es_content_path(const es_core_t *es, uint64_t title_id, const es_content_t *content,
      char *out, size_t out_size, uint64_t *ticks);
/* Whether its file is there and, with check_hash, is what it should be */
bool es_is_content_stored(const es_core_t *es, uint64_t title_id, const es_content_t *content,
      bool check_hash);
uint32_t es_stored_content_count(const es_core_t *es, const es_blob_t *tmd, bool check_hash);
uint32_t es_shared_content_count(const es_core_t *es);

/* The directories a title has on the NAND */
bool es_create_title_directories(const es_core_t *es, uint64_t title_id, uint16_t gid);
/* What there has to be of a disc's title: its TMD, and a data directory it owns */
int32_t es_install_disc_tmd(const es_core_t *es, const es_blob_t *tmd);
int32_t es_create_data_directory(const es_core_t *es, uint64_t title_id, uint32_t uid,
      uint16_t gid);
/* A file that is written elsewhere and then moved to path */
int32_t es_write_system_file(const es_core_t *es, const char *path, const uint8_t *data,
      uint32_t size, uint64_t *ticks);

/* Contents to read, by the index in the table of those that are open, which opening one returns.
 * Only the user that opened one can use it. */
int32_t es_open_content(es_core_t *es, const es_blob_t *tmd, uint32_t index, uint32_t uid,
      uint64_t *ticks);
int32_t es_close_content(es_core_t *es, uint32_t cfd, uint32_t uid, uint64_t *ticks);
int32_t es_read_content(es_core_t *es, uint32_t cfd, uint8_t *data, uint32_t size, uint32_t uid,
      uint64_t *ticks);
int32_t es_seek_content(es_core_t *es, uint32_t cfd, uint32_t offset, uint32_t whence,
      uint32_t uid, uint64_t *ticks);

/* Imports and exports */

/* Frees what it has, but not its key */
void es_transfer_free(es_title_transfer_t *transfer);
void es_transfer_do_state(es_title_transfer_t *transfer, struct pointer_wrap *p);

/* A ticket that is or can be for this console alone is decrypted for it */
int32_t es_import_ticket(es_core_t *es, const uint8_t *ticket, size_t ticket_size,
      const uint8_t *certs, size_t certs_size, bool can_be_personalised, bool verify);
/* An import of what was exported, for the title that runs, or of a title as it is sold */
int32_t es_import_tmd(es_core_t *es, es_title_transfer_t *transfer, const uint8_t *tmd,
      size_t tmd_size);
int32_t es_import_title(es_core_t *es, es_title_transfer_t *transfer, const uint8_t *tmd,
      size_t tmd_size, const uint8_t *certs, size_t certs_size, bool verify);
int32_t es_import_content_begin(es_title_transfer_t *transfer, uint64_t title_id,
      uint32_t content_id);
/* Where the content's next size bytes go; NULL when out of memory */
uint8_t *es_import_content_data(es_title_transfer_t *transfer, size_t size);
int32_t es_import_content_end(es_core_t *es, es_title_transfer_t *transfer);
int32_t es_import_done(es_core_t *es, es_title_transfer_t *transfer);
int32_t es_import_cancel(es_core_t *es, es_title_transfer_t *transfer);

/* tmd_size has to be the TMD's */
int32_t es_export_title(es_core_t *es, es_title_transfer_t *transfer, uint64_t title_id,
      uint8_t *tmd, size_t tmd_size);
/* Returns what es_open_content does */
int32_t es_export_content_begin(es_core_t *es, es_title_transfer_t *transfer, uint64_t title_id,
      uint32_t content_id);
/* data has room for size rounded up to a multiple of 32; NULL ends the export */
int32_t es_export_content_data(es_core_t *es, es_title_transfer_t *transfer, uint32_t cfd,
      uint8_t *data, uint32_t size);
int32_t es_export_content_end(es_core_t *es, es_title_transfer_t *transfer, uint32_t cfd);
int32_t es_export_done(es_core_t *es, es_title_transfer_t *transfer);

int32_t es_delete_title(es_core_t *es, uint64_t title_id);
int32_t es_delete_title_contents(es_core_t *es, uint64_t title_id);
int32_t es_delete_content(es_core_t *es, uint64_t title_id, uint32_t content_id);
int32_t es_delete_shared_content(es_core_t *es, const uint8_t *sha1);
int32_t es_delete_ticket(es_core_t *es, const uint8_t *ticket_view);

/* Signatures */

typedef enum es_signed_type
{
   ES_SIGNED_TMD,
   ES_SIGNED_TICKET,
   ES_SIGNED_DEVICE
} es_signed_type_t;

/* The certificates that ES has gathered, on the heap as one chain */
int32_t es_read_cert_store(const es_core_t *es, es_blob_t *store);
/* Whether data is signed by who can sign its type, with the certificates in a chain, which are
 * then added to ES's own when store is set. Where issuer is not NULL it gets an IOSC handle of the
 * signer's key on success, for the caller to delete. */
int32_t es_verify(es_core_t *es, es_signed_type_t type, const uint8_t *data, size_t size,
      const uint8_t *certs, size_t certs_size, bool store, uint32_t *issuer);
/* Whether a title on some console signed data */
int32_t es_verify_sign(es_core_t *es, const uint8_t *data, size_t size,
      const uint8_t *signature, const uint8_t *certs, size_t certs_size);

/* The ticket a view is of, into *size bytes when the title that runs may have it; its size into
 * *size when ticket is NULL */
int32_t es_ticket_from_view(const es_core_t *es, const uint8_t *view, int version,
      uint8_t *ticket, uint32_t *size);
/* An IOSC handle of a title's key, for the user */
int32_t es_set_up_stream_key(es_core_t *es, uint32_t uid, const uint8_t *view,
      const es_blob_t *tmd, uint32_t *handle);

/* The commands of /dev/es */

#define ES_NUM_CONTEXTS 3

/* Who has it open */
typedef struct es_context
{
   uint16_t gid;
   uint32_t uid;
   es_title_transfer_t transfer;
   bool active;
   int32_t ipc_fd;
} es_context_t;

void es_context_do_state(es_context_t *context, struct pointer_wrap *p);

typedef struct es_request
{
   memory_manager_t *memory;
   uint32_t command;
   const mem_buffer_t *in;
   uint32_t in_count;
   const mem_buffer_t *out;
   uint32_t out_count;
   uint64_t ticks; /* how long it takes, changed where that is known */
} es_request_t;

/* Those that are not for the kernel, which has to do the ones that launch titles and set a user */
#define ES_COMMAND_LAUNCH 0x08
#define ES_COMMAND_GET_VIEW_COUNT 0x12
#define ES_COMMAND_SET_UID 0x21
#define ES_COMMAND_LAUNCH_BC 0x25

/* Whether it has that many buffers, each empty or somewhere in memory */
bool es_request_has(const es_request_t *request, uint32_t in_count, uint32_t out_count);
int32_t es_core_ioctlv(es_core_t *es, es_context_t *context, es_request_t *request);

RETRO_END_DECLS

#endif
