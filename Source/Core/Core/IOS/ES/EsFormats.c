/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/ES/EsFormats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/IOS/IOSC.h"
#include "Core/WiiNand.h"

#define ES_SHARED_MAP_PATH "/shared1/content.map"
/* The name has to be the same, to be moved over it */
#define ES_SHARED_MAP_TEMP_PATH "/tmp/content.map"
#define ES_UID_MAP_PATH "/sys/uid.sys"
#define ES_UID_ENTRY_SIZE 12

/* What is for ES and its group alone */
static const nand_fs_modes_t es_modes = { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE };

/* Titles */

bool es_title_is_type(uint64_t title_id, uint32_t type)
{
   return (uint32_t)(title_id >> 32) == type;
}

bool es_title_is_disc(uint64_t title_id)
{
   return es_title_is_type(title_id, ES_TITLE_GAME)
      || es_title_is_type(title_id, ES_TITLE_GAME_WITH_CHANNEL);
}

bool es_title_is_channel(uint64_t title_id)
{
   return title_id == WII_SYSTEM_MENU_TITLE || es_title_is_type(title_id, ES_TITLE_CHANNEL)
      || es_title_is_type(title_id, ES_TITLE_SYSTEM_CHANNEL)
      || es_title_is_type(title_id, ES_TITLE_GAME_WITH_CHANNEL)
      || es_title_is_type(title_id, ES_TITLE_HIDDEN_CHANNEL);
}

/* Blobs */

void es_blob_free(es_blob_t *blob)
{
   free(blob->bytes);
   blob->bytes = NULL;
   blob->size  = 0;
}

uint8_t *es_blob_resize(es_blob_t *blob, size_t size)
{
   uint8_t *bytes;
   if (size == blob->size)
      return blob->bytes;
   bytes = size ? (uint8_t*)realloc(blob->bytes, size) : NULL;
   if (!bytes)
   {
      es_blob_free(blob);
      return NULL;
   }
   blob->bytes = bytes;
   blob->size  = size;
   return bytes;
}

void es_blob_set(es_blob_t *blob, const uint8_t *bytes, size_t size)
{
   uint8_t *const out = es_blob_resize(blob, size);
   if (out)
      memmove(out, bytes, size);
}

void es_blob_do_state(es_blob_t *blob, pointer_wrap_t *p)
{
   uint32_t size = (uint32_t)blob->size;
   POINTER_WRAP_DO(p, size);
   if (pointer_wrap_is_read(p))
      es_blob_resize(blob, size);
   if (blob->size && blob->size == size)
      pointer_wrap_do(p, blob->bytes, size);
}

/* Signatures */

size_t es_signature_size(uint32_t type)
{
   switch (type)
   {
      case ES_SIGNATURE_RSA4096:
         return sizeof(es_signature_rsa4096_t);
      case ES_SIGNATURE_RSA2048:
         return sizeof(es_signature_rsa2048_t);
      case ES_SIGNATURE_ECC:
         return sizeof(es_signature_ecc_t);
      default:
         break;
   }
   return 0;
}

bool es_has_signature(const uint8_t *data, size_t size)
{
   size_t signature_size;
   if (size < sizeof(uint32_t))
      return false;
   signature_size = es_signature_size(es_signature_type(data));
   return signature_size && size >= signature_size;
}

uint32_t es_signature_type(const uint8_t *data)
{
   return common_read_be32(data);
}

const uint8_t *es_signature_bytes(const uint8_t *data, size_t *size)
{
   /* Right after the type, up to a fill that depends on it */
   switch (es_signature_type(data))
   {
      case ES_SIGNATURE_RSA4096:
         *size = 0x200;
         break;
      case ES_SIGNATURE_RSA2048:
         *size = 0x100;
         break;
      case ES_SIGNATURE_ECC:
         *size = 60;
         break;
      default:
         *size = 0;
         return NULL;
   }
   return data + sizeof(uint32_t);
}

/* A string that is not terminated when it fills its 0x40 bytes */
static void es_copy_name(const uint8_t *in, char *out)
{
   memcpy(out, in, 0x40);
   out[0x40] = '\0';
}

/* The issuer is the end of a signature, and what is signed begins there */
static size_t es_issuer_offset(const uint8_t *data)
{
   const size_t size = es_signature_size(es_signature_type(data));
   return size ? size - 0x40 : 0;
}

void es_signature_issuer(const uint8_t *data, char *out)
{
   const size_t offset = es_issuer_offset(data);
   if (offset)
      es_copy_name(data + offset, out);
   else
      out[0] = '\0';
}

void es_signed_sha1(const uint8_t *data, size_t size, uint8_t *sha1)
{
   const size_t offset = es_issuer_offset(data);
   SHA1Digest(data + offset, size - offset, sha1);
}

/* TMDs */

#define ES_TMD(tmd, member) ((tmd)->bytes + offsetof(es_tmd_header_t, member))

bool es_tmd_is_valid_size(size_t size)
{
   return size >= sizeof(es_tmd_header_t) && size <= ES_MAX_TMD_SIZE;
}

bool es_tmd_is_valid(const es_blob_t *tmd)
{
   return es_has_signature(tmd->bytes, tmd->size) && tmd->size >= sizeof(es_tmd_header_t)
      && tmd->size >= sizeof(es_tmd_header_t) + es_tmd_num_contents(tmd) * sizeof(es_content_t);
}

uint16_t es_tmd_num_contents(const es_blob_t *tmd)
{
   if (tmd->size < sizeof(es_tmd_header_t))
      return 0;
   return common_read_be16(ES_TMD(tmd, num_contents));
}

/* The header from its version up to its access rights, with the title's version and how many
 * contents there are after that */
#define ES_TMD_VIEW_HEADER_SIZE \
   (offsetof(es_tmd_header_t, access_rights) - offsetof(es_tmd_header_t, tmd_version))

size_t es_tmd_view_size(const es_blob_t *tmd)
{
   return ES_TMD_VIEW_HEADER_SIZE + 4 + es_tmd_num_contents(tmd) * ES_CONTENT_VIEW_SIZE;
}

void es_tmd_view(const es_blob_t *tmd, uint8_t *out)
{
   const unsigned num_contents = es_tmd_num_contents(tmd);
   const uint8_t *content      = tmd->bytes + sizeof(es_tmd_header_t);
   unsigned i;

   memcpy(out, ES_TMD(tmd, tmd_version), ES_TMD_VIEW_HEADER_SIZE);
   out += ES_TMD_VIEW_HEADER_SIZE;
   memcpy(out, ES_TMD(tmd, title_version), 4);
   out += 4;
   for (i = 0; i < num_contents; i++)
   {
      memcpy(out, content, ES_CONTENT_VIEW_SIZE);
      out     += ES_CONTENT_VIEW_SIZE;
      content += sizeof(es_content_t);
   }
}

uint16_t es_tmd_boot_index(const es_blob_t *tmd)
{
   return common_read_be16(ES_TMD(tmd, boot_index));
}

uint64_t es_tmd_ios_id(const es_blob_t *tmd)
{
   return common_read_be64(ES_TMD(tmd, ios_id));
}

uint64_t es_tmd_title_id(const es_blob_t *tmd)
{
   return common_read_be64(ES_TMD(tmd, title_id));
}

uint32_t es_tmd_title_flags(const es_blob_t *tmd)
{
   return common_read_be32(ES_TMD(tmd, title_flags));
}

uint16_t es_tmd_title_version(const es_blob_t *tmd)
{
   return common_read_be16(ES_TMD(tmd, title_version));
}

uint16_t es_tmd_group_id(const es_blob_t *tmd)
{
   return common_read_be16(ES_TMD(tmd, group_id));
}

disc_region_t es_tmd_region(const es_blob_t *tmd)
{
   const uint64_t title_id = es_tmd_title_id(tmd);
   uint16_t region;
   if (!es_title_is_channel(title_id))
      return DISC_REGION_UNKNOWN;
   if (title_id == WII_SYSTEM_MENU_TITLE)
      return disc_region_of_sys_menu(es_tmd_title_version(tmd));
   region = common_read_be16(ES_TMD(tmd, region));
   return region <= DISC_REGION_NTSC_K ? (disc_region_t)region : DISC_REGION_UNKNOWN;
}

/* The length characters at out, or the title ID when some are not letters or digits */
static void es_tmd_finish_id(const es_blob_t *tmd, char *out, int length)
{
   int i;
   for (i = 0; i < length; i++)
   {
      if (!common_char_is_alnum(out[i]))
      {
         const uint64_t title_id = es_tmd_title_id(tmd);
         snprintf(out, ES_GAME_ID_SIZE, "%08x%08x", (unsigned)(title_id >> 32),
               (unsigned)(title_id & 0xffffffffu));
         return;
      }
   }
   out[length] = '\0';
}

void es_tmd_game_id(const es_blob_t *tmd, char *out)
{
   memcpy(out, ES_TMD(tmd, title_id) + 4, 4);
   memcpy(out + 4, ES_TMD(tmd, group_id), 2);
   es_tmd_finish_id(tmd, out, 6);
}

void es_tmd_gametdb_id(const es_blob_t *tmd, char *out)
{
   memcpy(out, ES_TMD(tmd, title_id) + 4, 4);
   es_tmd_finish_id(tmd, out, 4);
}

static void es_tmd_read_content(const es_blob_t *tmd, unsigned index, es_content_t *content)
{
   const uint8_t *const in = tmd->bytes + sizeof(es_tmd_header_t) + index * sizeof(es_content_t);
   content->id    = common_read_be32(in + offsetof(es_content_t, id));
   content->index = common_read_be16(in + offsetof(es_content_t, index));
   content->type  = common_read_be16(in + offsetof(es_content_t, type));
   content->size  = common_read_be64(in + offsetof(es_content_t, size));
   memcpy(content->sha1, in + offsetof(es_content_t, sha1), sizeof(content->sha1));
}

bool es_tmd_content(const es_blob_t *tmd, uint16_t index, es_content_t *content)
{
   if (!es_tmd_is_valid(tmd) || index >= es_tmd_num_contents(tmd))
      return false;
   es_tmd_read_content(tmd, index, content);
   return true;
}

bool es_tmd_find_content(const es_blob_t *tmd, uint32_t id, es_content_t *content)
{
   const unsigned num_contents = es_tmd_is_valid(tmd) ? es_tmd_num_contents(tmd) : 0;
   unsigned i;
   for (i = 0; i < num_contents; i++)
   {
      es_tmd_read_content(tmd, i, content);
      if (content->id == id)
         return true;
   }
   return false;
}

bool es_content_is_shared(const es_content_t *content)
{
   return (content->type & 0x8000) != 0;
}

bool es_content_is_optional(const es_content_t *content)
{
   return (content->type & 0x4000) != 0;
}

bool es_content_equal(const es_content_t *a, const es_content_t *b)
{
   return a->id == b->id && a->index == b->index && a->type == b->type && a->size == b->size
      && !memcmp(a->sha1, b->sha1, sizeof(a->sha1));
}

/* Tickets */

#define ES_TICKET(ticket, member) ((ticket)->bytes + offsetof(es_ticket_t, member))

bool es_ticket_is_valid(const es_blob_t *ticket)
{
   if (!es_has_signature(ticket->bytes, ticket->size) || ticket->size < sizeof(es_ticket_t))
      return false;
   if (es_ticket_is_v1(ticket))
      return ticket->size >= sizeof(es_ticket_t) + sizeof(es_v1_ticket_header_t)
         && ticket->size == es_ticket_size(ticket);
   return ticket->size % sizeof(es_ticket_t) == 0;
}

bool es_ticket_is_v1(const es_blob_t *ticket)
{
   /* It is 0 or 1 */
   return *ES_TICKET(ticket, version) == 1;
}

uint32_t es_ticket_size(const es_blob_t *ticket)
{
   uint32_t size = sizeof(es_ticket_t);
   if (es_ticket_is_v1(ticket))
      size += common_read_be32(ticket->bytes + sizeof(es_ticket_t)
            + offsetof(es_v1_ticket_header_t, v1_ticket_size));
   return size;
}

size_t es_ticket_count(const es_blob_t *ticket)
{
   return es_ticket_is_v1(ticket) ? 1 : ticket->size / sizeof(es_ticket_t);
}

const uint8_t *es_ticket_find(const es_blob_t *ticket, uint64_t ticket_id, size_t *size)
{
   const size_t ticket_size = es_ticket_size(ticket);
   const size_t count       = es_ticket_count(ticket);
   const uint8_t *one       = ticket->bytes;
   size_t i;
   for (i = 0; i < count; i++, one += ticket_size)
   {
      if (common_read_be64(one + offsetof(es_ticket_t, ticket_id)) == ticket_id)
      {
         *size = ticket_size;
         return one;
      }
   }
   *size = 0;
   return NULL;
}

void es_ticket_delete(es_blob_t *ticket, uint64_t ticket_id)
{
   const size_t size  = es_ticket_size(ticket);
   const size_t count = es_ticket_count(ticket);
   const uint8_t *one = ticket->bytes;
   size_t kept        = 0;
   size_t i;
   for (i = 0; i < count; i++, one += size)
   {
      if (common_read_be64(one + offsetof(es_ticket_t, ticket_id)) == ticket_id)
         continue;
      if (kept != i)
         memcpy(ticket->bytes + size * kept, one, size);
      kept++;
   }
   es_blob_resize(ticket, size * kept);
}

uint32_t es_ticket_device_id(const es_blob_t *ticket)
{
   return common_read_be32(ES_TICKET(ticket, device_id));
}

uint64_t es_ticket_title_id(const es_blob_t *ticket)
{
   return common_read_be64(ES_TICKET(ticket, title_id));
}

bool es_ticket_is_devkit(const es_blob_t *ticket)
{
   char issuer[ES_ISSUER_SIZE];
   if (!es_has_signature(ticket->bytes, ticket->size))
      return false;
   es_signature_issuer(ticket->bytes, issuer);
   return !strcmp(issuer, "Root-CA00000002-XS00000006");
}

void es_ticket_title_key(const es_blob_t *ticket, bool is_devkit, uint8_t *key)
{
   struct aes_ctx ctx;
   uint8_t iv[AES_BLOCK_SIZE] = { 0 };
   const unsigned index       = *ES_TICKET(ticket, common_key_index);
   const uint8_t *common_key  = iosc_common_key(is_devkit, index);

   if (!common_key)
   {
      const uint64_t title_id = es_ticket_title_id(ticket);
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Bad common key index for title %08x%08x: %u -- using common key 0",
            (unsigned)(title_id >> 32), (unsigned)(title_id & 0xffffffffu), index);
      common_key = iosc_common_key(is_devkit, 0);
   }
   memcpy(iv, ES_TICKET(ticket, title_id), sizeof(uint64_t));
   if (!aes_init(&ctx, common_key, IOSC_AES128_KEY_SIZE))
      aes_cbc_decrypt(&ctx, iv, ES_TICKET(ticket, title_key), key, IOSC_AES128_KEY_SIZE);
}

void es_ticket_unpersonalise(es_blob_t *ticket, const iosc_t *iosc)
{
   uint8_t iv[AES_BLOCK_SIZE] = { 0 };
   memcpy(iv, ES_TICKET(ticket, ticket_id), sizeof(uint64_t));
   iosc_decrypt_shared(iosc, ES_TICKET(ticket, server_public_key), iv,
         ES_TICKET(ticket, title_key));
}

void es_ticket_get_view(const uint8_t *tickets, uint32_t index, uint8_t *out)
{
   /* The version, then the ticket from its ID on */
   const uint8_t *const ticket = tickets + sizeof(es_ticket_t) * index;
   out[0] = tickets[offsetof(es_ticket_t, version)];
   memset(out + 1, 0, 3);
   memcpy(out + 4, ticket + offsetof(es_ticket_t, ticket_id), sizeof(es_ticket_view_t) - 4);
}

/* Certificates */

size_t es_cert_size(const uint8_t *data, size_t size)
{
   uint32_t type;
   uint32_t key_type;
   size_t signature_size;
   size_t cert_size = 0;

   if (!es_has_signature(data, size))
      return 0;
   type           = es_signature_type(data);
   signature_size = es_signature_size(type);
   if (size < signature_size + sizeof(uint32_t))
      return 0;
   key_type = common_read_be32(data + signature_size);

   if (type == ES_SIGNATURE_RSA4096 && key_type == ES_PUBLIC_KEY_RSA2048)
      cert_size = sizeof(es_cert_rsa4096_rsa2048_t);
   else if (type == ES_SIGNATURE_RSA2048 && key_type == ES_PUBLIC_KEY_RSA2048)
      cert_size = sizeof(es_cert_rsa2048_rsa2048_t);
   else if (type == ES_SIGNATURE_RSA2048 && key_type == ES_PUBLIC_KEY_ECC)
      cert_size = sizeof(es_cert_rsa2048_ecc_t);
   else if (type == ES_SIGNATURE_ECC && key_type == ES_PUBLIC_KEY_ECC)
      cert_size = sizeof(es_cert_ecc_t);
   return size >= cert_size ? cert_size : 0;
}

static const uint8_t *es_cert_header(const uint8_t *cert)
{
   return cert + es_signature_size(es_signature_type(cert));
}

uint32_t es_cert_id(const uint8_t *cert)
{
   return common_read_be32(es_cert_header(cert) + offsetof(es_cert_header_t, id));
}

uint32_t es_cert_public_key_type(const uint8_t *cert)
{
   return common_read_be32(es_cert_header(cert));
}

const uint8_t *es_cert_public_key(const uint8_t *cert, size_t *size)
{
   *size = es_cert_public_key_type(cert) == ES_PUBLIC_KEY_RSA2048 ? 0x100 + 4 : 60;
   return es_cert_header(cert) + sizeof(es_cert_header_t);
}

void es_cert_name(const uint8_t *cert, char *out)
{
   es_copy_name(es_cert_header(cert) + offsetof(es_cert_header_t, name), out);
}

bool es_cert_chain_read(const uint8_t *chain, size_t size, size_t offset, size_t *cert_size,
      char *name)
{
   if (offset >= size)
      return false;
   *cert_size = es_cert_size(chain + offset, size - offset);
   if (!*cert_size)
      return false;
   es_cert_name(chain + offset, name);
   return true;
}

bool es_cert_chain_find(const uint8_t *chain, size_t size, const char *name, size_t *offset)
{
   char cert_name[ES_CERT_NAME_SIZE];
   size_t cert_size;
   size_t at;
   for (at = 0; es_cert_chain_read(chain, size, at, &cert_size, cert_name); at += cert_size)
   {
      if (!strcmp(cert_name, name))
      {
         *offset = at;
         return true;
      }
   }
   return false;
}

/* The shared contents */

/* Room for one more after count of size bytes each; false when out of memory */
static bool es_grow(void **entries, uint32_t count, uint32_t *capacity, size_t size)
{
   uint32_t new_capacity;
   void *grown;
   if (count < *capacity)
      return true;
   new_capacity = *capacity ? *capacity * 2 : 16;
   grown        = realloc(*entries, new_capacity * size);
   if (!grown)
      return false;
   *entries  = grown;
   *capacity = new_capacity;
   return true;
}

static bool es_shared_map_append(es_shared_map_t *map, const es_shared_content_t *entry)
{
   void *entries = map->entries;
   if (!es_grow(&entries, map->count, &map->capacity, sizeof(*entry)))
      return false;
   map->entries               = (es_shared_content_t*)entries;
   map->entries[map->count++] = *entry;
   map->next_id++;
   return true;
}

void es_shared_map_load(es_shared_map_t *map, fs_core_t *fs, uint64_t *ticks)
{
   const int64_t fd = fs_core_open(fs, 0, 0, ES_SHARED_MAP_PATH, NAND_FS_READ, ticks);
   es_shared_content_t entry;

   memset(map, 0, sizeof(*map));
   if (fd < 0)
      return;
   while (fs_core_read(fs, (uint64_t)fd, &entry, sizeof(entry), ticks) == (int32_t)sizeof(entry)
         && es_shared_map_append(map, &entry))
      ;
   fs_core_close(fs, (uint64_t)fd, ticks);
}

void es_shared_map_free(es_shared_map_t *map)
{
   free(map->entries);
   memset(map, 0, sizeof(*map));
}

static const es_shared_content_t *es_shared_map_find(const es_shared_map_t *map,
      const uint8_t *sha1)
{
   uint32_t i;
   for (i = 0; i < map->count; i++)
   {
      if (!memcmp(map->entries[i].sha1, sha1, ES_SHA1_SIZE))
         return &map->entries[i];
   }
   return NULL;
}

bool es_shared_map_path(const es_shared_map_t *map, const uint8_t *sha1, char *out,
      size_t out_size)
{
   const es_shared_content_t *const entry = es_shared_map_find(map, sha1);
   int length;
   if (!entry)
      return false;
   length = snprintf(out, out_size, "/shared1/%.8s.app", (const char*)entry->id);
   return length >= 0 && (size_t)length < out_size;
}

static bool es_shared_map_save(const es_shared_map_t *map, nand_fs_t *nand)
{
   nand_fs_result_t result = NAND_FS_SUCCESS;
   uint32_t size;
   uint32_t fd;

   if (nand_fs_create_and_open(nand, 0, 0, ES_SHARED_MAP_TEMP_PATH, es_modes, &fd)
         != NAND_FS_SUCCESS)
      return false;
   if (map->count)
      result = nand_fs_write(nand, fd, map->entries,
            (uint32_t)(map->count * sizeof(*map->entries)), &size);
   nand_fs_close(nand, fd);
   return result == NAND_FS_SUCCESS && nand_fs_rename(nand, 0, 0, ES_SHARED_MAP_TEMP_PATH,
         ES_SHARED_MAP_PATH) == NAND_FS_SUCCESS;
}

bool es_shared_map_add(es_shared_map_t *map, nand_fs_t *nand, const uint8_t *sha1, char *out,
      size_t out_size)
{
   if (!es_shared_map_find(map, sha1))
   {
      es_shared_content_t entry;
      char id[sizeof(entry.id) + 1];

      snprintf(id, sizeof(id), "%08x", (unsigned)map->next_id);
      memcpy(entry.id, id, sizeof(entry.id));
      memcpy(entry.sha1, sha1, sizeof(entry.sha1));
      if (!es_shared_map_append(map, &entry))
         return false;
      es_shared_map_save(map, nand);
   }
   return es_shared_map_path(map, sha1, out, out_size);
}

bool es_shared_map_remove(es_shared_map_t *map, nand_fs_t *nand, const uint8_t *sha1)
{
   uint32_t kept = 0;
   uint32_t i;
   for (i = 0; i < map->count; i++)
   {
      if (memcmp(map->entries[i].sha1, sha1, ES_SHA1_SIZE))
         map->entries[kept++] = map->entries[i];
   }
   map->count = kept;
   return es_shared_map_save(map, nand);
}

/* The users */

static void es_uid_map_insert(es_uid_map_t *map, uint32_t uid, uint64_t title_id)
{
   void *entries = map->entries;
   uint32_t at   = map->count;

   while (at && map->entries[at - 1].uid > uid)
      at--;
   /* one seen again keeps its first title */
   if ((at && map->entries[at - 1].uid == uid)
         || !es_grow(&entries, map->count, &map->capacity, sizeof(*map->entries)))
      return;
   map->entries = (es_uid_t*)entries;
   memmove(map->entries + at + 1, map->entries + at, (map->count - at) * sizeof(*map->entries));
   map->entries[at].uid      = uid;
   map->entries[at].title_id = title_id;
   map->count++;
}

void es_uid_map_load(es_uid_map_t *map, fs_core_t *fs, uint64_t *ticks)
{
   const int64_t fd = fs_core_open(fs, 0, 0, ES_UID_MAP_PATH, NAND_FS_READ, ticks);

   memset(map, 0, sizeof(*map));
   if (fd >= 0)
   {
      uint64_t title_id = 0;
      uint32_t uid      = 0;
      /* Up to the end or an empty entry. The title and the user are read as ES does, one after the
       * other, which the timing goes by. */
      while (fs_core_read(fs, (uint64_t)fd, &title_id, sizeof(title_id), ticks)
               == (int32_t)sizeof(title_id)
            && fs_core_read(fs, (uint64_t)fd, &uid, sizeof(uid), ticks) == (int32_t)sizeof(uid)
            && (uid || title_id))
         es_uid_map_insert(map, common_swap32(uid), common_swap64(title_id));
      fs_core_close(fs, (uint64_t)fd, ticks);
   }
   if (!map->count)
      es_uid_map_get(map, fs->nand, WII_SYSTEM_MENU_TITLE);
}

void es_uid_map_free(es_uid_map_t *map)
{
   free(map->entries);
   memset(map, 0, sizeof(*map));
}

uint32_t es_uid_map_get(es_uid_map_t *map, nand_fs_t *nand, uint64_t title_id)
{
   uint8_t entry[ES_UID_ENTRY_SIZE];
   uint64_t swapped_title_id;
   uint32_t swapped_uid;
   uint32_t new_offset;
   uint32_t size;
   uint32_t uid;
   uint32_t fd;
   uint32_t i;
   nand_fs_result_t result;

   for (i = 0; i < map->count; i++)
   {
      if (map->entries[i].title_id == title_id && map->entries[i].uid)
         return map->entries[i].uid;
   }

   uid = map->count ? map->entries[map->count - 1].uid + 1 : WII_SYSTEM_MENU_UID;
   es_uid_map_insert(map, uid, title_id);

   swapped_title_id = common_swap64(title_id);
   swapped_uid      = common_swap32(uid);
   memcpy(entry, &swapped_title_id, sizeof(swapped_title_id));
   memcpy(entry + sizeof(swapped_title_id), &swapped_uid, sizeof(swapped_uid));
   result = nand_fs_create_and_open(nand, 0, 0, ES_UID_MAP_PATH, es_modes, &fd);
   if (result == NAND_FS_SUCCESS)
   {
      result = nand_fs_seek(nand, fd, 0, NAND_FS_SEEK_END, &new_offset);
      if (result == NAND_FS_SUCCESS)
         result = nand_fs_write(nand, fd, entry, sizeof(entry), &size);
      nand_fs_close(nand, fd);
   }
   if (result == NAND_FS_SUCCESS)
      return uid;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
         "Failed to write to " ES_UID_MAP_PATH);
   return 0;
}
