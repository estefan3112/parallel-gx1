/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_ES_ES_FORMATS_H
#define CORE_IOS_ES_ES_FORMATS_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/FS/FsCore.h"
#include "DiscIO/Enums.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* What ES, the Wii's title module, reads and writes: certificates, tickets, title metadata (TMDs)
 * and its two maps on the NAND. All of it is big endian as it lies in memory. */

#define ES_SHA1_SIZE 20

/* The first word of a signature */
#define ES_SIGNATURE_RSA4096 0x00010000u
#define ES_SIGNATURE_RSA2048 0x00010001u
#define ES_SIGNATURE_ECC 0x00010002u

/* The first word of a certificate after its signature */
#define ES_PUBLIC_KEY_RSA4096 0u
#define ES_PUBLIC_KEY_RSA2048 1u
#define ES_PUBLIC_KEY_ECC 2u

#pragma pack(push, 4)

typedef struct es_signature_rsa4096
{
   uint32_t type;
   uint8_t sig[0x200];
   uint8_t fill[0x3c];
   char issuer[0x40];
} es_signature_rsa4096_t;

typedef struct es_signature_rsa2048
{
   uint32_t type;
   uint8_t sig[0x100];
   uint8_t fill[0x3c];
   char issuer[0x40];
} es_signature_rsa2048_t;

typedef struct es_signature_ecc
{
   uint32_t type;
   uint8_t sig[60];
   uint8_t fill[0x40];
   char issuer[0x40];
} es_signature_ecc_t;

/* https://wiibrew.org/wiki/Certificate_chain */
typedef struct es_cert_header
{
   uint32_t public_key_type;
   char name[0x40];
   uint32_t id;
} es_cert_header_t;

typedef struct es_cert_rsa4096_rsa2048
{
   es_signature_rsa4096_t signature;
   es_cert_header_t header;
   uint8_t public_key[0x100];
   uint8_t exponent[0x4];
   uint8_t pad[0x34];
} es_cert_rsa4096_rsa2048_t;

typedef struct es_cert_rsa2048_rsa2048
{
   es_signature_rsa2048_t signature;
   es_cert_header_t header;
   uint8_t public_key[0x100];
   uint8_t exponent[0x4];
   uint8_t pad[0x34];
} es_cert_rsa2048_rsa2048_t;

/* A device's */
typedef struct es_cert_rsa2048_ecc
{
   es_signature_rsa2048_t signature;
   es_cert_header_t header;
   uint8_t public_key[60];
   uint8_t padding[60];
} es_cert_rsa2048_ecc_t;

/* One a device signed */
typedef struct es_cert_ecc
{
   es_signature_ecc_t signature;
   es_cert_header_t header;
   uint8_t public_key[60];
   uint8_t padding[60];
} es_cert_ecc_t;

typedef struct es_tmd_header
{
   es_signature_rsa2048_t signature;
   uint8_t tmd_version;
   uint8_t ca_crl_version;
   uint8_t signer_crl_version;
   uint8_t is_vwii; /* 1 on a vWii's, padding on others */
   uint64_t ios_id;
   uint64_t title_id;
   uint32_t title_flags;
   uint16_t group_id;
   uint16_t zero;
   uint16_t region;
   uint8_t ratings[16];
   uint8_t reserved[12];
   uint8_t ipc_mask[12];
   uint8_t reserved2[18];
   uint32_t access_rights;
   uint16_t title_version;
   uint16_t num_contents;
   uint16_t boot_index;
   uint16_t fill2;
} es_tmd_header_t;

/* After the header, one for each content */
typedef struct es_content
{
   uint32_t id;
   uint16_t index;
   uint16_t type;
   uint64_t size;
   uint8_t sha1[ES_SHA1_SIZE];
} es_content_t;

typedef struct es_time_limit
{
   uint32_t enabled;
   uint32_t seconds;
} es_time_limit_t;

typedef struct es_ticket_view
{
   uint8_t version;
   uint64_t ticket_id;
   uint32_t device_id;
   uint64_t title_id;
   uint16_t access_mask;
   uint32_t permitted_title_id;
   uint32_t permitted_title_mask;
   uint8_t title_export_allowed;
   uint8_t common_key_index;
   uint8_t unknown2[0x30];
   uint8_t content_access_permissions[0x40];
   es_time_limit_t time_limits[8];
} es_ticket_view_t;

/* Others than those with an RSA-2048 signature have never been seen, nor does IOS take them */
typedef struct es_ticket
{
   es_signature_rsa2048_t signature;
   uint8_t server_public_key[0x3c];
   uint8_t version;
   uint8_t ca_crl_version;
   uint8_t signer_crl_version;
   uint8_t title_key[0x10];
   uint64_t ticket_id;
   uint32_t device_id;
   uint64_t title_id;
   uint16_t access_mask;
   uint16_t ticket_version;
   uint32_t permitted_title_id;
   uint32_t permitted_title_mask;
   uint8_t title_export_allowed;
   uint8_t common_key_index;
   uint8_t unknown2[0x30];
   uint8_t content_access_permissions[0x40];
   es_time_limit_t time_limits[8];
} es_ticket_t;

/* After a version 1 ticket */
typedef struct es_v1_ticket_header
{
   uint16_t version;
   uint16_t header_size;
   uint32_t v1_ticket_size;
   uint32_t section_header_table_offset;
   uint16_t number_of_section_headers;
   uint16_t section_header_size;
   uint32_t flags;
} es_v1_ticket_header_t;

#pragma pack(pop)

#define ES_MAX_TMD_SIZE 0x49e4
/* What a TMD's view has of a content: all but the hash */
#define ES_CONTENT_VIEW_SIZE 0x10

/* A TMD's flags for the title. All official ones have the first. */
#define ES_TITLE_FLAG_DEFAULT 0x01u
#define ES_TITLE_FLAG_0x4 0x04u /* unknown */
#define ES_TITLE_FLAG_DATA 0x08u /* DLC */
#define ES_TITLE_FLAG_0x10 0x10u /* unknown */
#define ES_TITLE_FLAG_WFS_MAYBE 0x20u /* on titles that use WFS, it seems */
#define ES_TITLE_FLAG_CT 0x40u /* unknown */

/* Titles, by the upper half of their IDs */
#define ES_TITLE_SYSTEM 0x00000001u
#define ES_TITLE_GAME 0x00010000u
#define ES_TITLE_CHANNEL 0x00010001u
#define ES_TITLE_SYSTEM_CHANNEL 0x00010002u
#define ES_TITLE_GAME_WITH_CHANNEL 0x00010004u
#define ES_TITLE_DLC 0x00010005u
#define ES_TITLE_HIDDEN_CHANNEL 0x00010008u

bool es_title_is_type(uint64_t title_id, uint32_t type);
bool es_title_is_disc(uint64_t title_id);
bool es_title_is_channel(uint64_t title_id);

/* Signed data on the heap; all zeroes is none */
typedef struct es_blob
{
   uint8_t *bytes;
   size_t size;
} es_blob_t;

void es_blob_free(es_blob_t *blob);
/* Room for size bytes, to be filled in place: read straight from a file or a disc. What was there
 * up to size is kept. NULL, with nothing held, when out of memory or for none. */
uint8_t *es_blob_resize(es_blob_t *blob, size_t size);
/* A copy of size bytes, which can be some of its own */
void es_blob_set(es_blob_t *blob, const uint8_t *bytes, size_t size);
void es_blob_do_state(es_blob_t *blob, struct pointer_wrap *p);

/* Signatures, each at the start of what it signs. Only the first two take any data: the others need
 * it to have a signature. */

/* The size of a whole signature of that type, 0 for others */
size_t es_signature_size(uint32_t type);
/* Whether there is a whole one; that it is right is not checked */
bool es_has_signature(const uint8_t *data, size_t size);
uint32_t es_signature_type(const uint8_t *data);
/* The signature proper, lent, and its size */
const uint8_t *es_signature_bytes(const uint8_t *data, size_t *size);
/* The certificates that lead to it, as "Root-CA00000001", into out of ES_ISSUER_SIZE */
#define ES_ISSUER_SIZE 0x41
void es_signature_issuer(const uint8_t *data, char *out);
/* The hash of what is signed, the issuer and all after it */
void es_signed_sha1(const uint8_t *data, size_t size, uint8_t *sha1);

/* TMDs. All but the first two take a valid one. */

bool es_tmd_is_valid_size(size_t size);
bool es_tmd_is_valid(const es_blob_t *tmd);
/* 0 for one too small to have it as well */
uint16_t es_tmd_num_contents(const es_blob_t *tmd);
/* Parts of it as they are, for ES */
size_t es_tmd_view_size(const es_blob_t *tmd);
void es_tmd_view(const es_blob_t *tmd, uint8_t *out);
uint16_t es_tmd_boot_index(const es_blob_t *tmd);
uint64_t es_tmd_ios_id(const es_blob_t *tmd);
uint64_t es_tmd_title_id(const es_blob_t *tmd);
uint32_t es_tmd_title_flags(const es_blob_t *tmd);
uint16_t es_tmd_title_version(const es_blob_t *tmd);
uint16_t es_tmd_group_id(const es_blob_t *tmd);
disc_region_t es_tmd_region(const es_blob_t *tmd);
/* The game ID of 6 characters, or GameTDB's of 4, into out of ES_GAME_ID_SIZE; the title ID's 16
 * digits when they would not be letters and digits */
#define ES_GAME_ID_SIZE 17
void es_tmd_game_id(const es_blob_t *tmd, char *out);
void es_tmd_gametdb_id(const es_blob_t *tmd, char *out);
/* In the host's byte order; false when there is none */
bool es_tmd_content(const es_blob_t *tmd, uint16_t index, es_content_t *content);
bool es_tmd_find_content(const es_blob_t *tmd, uint32_t id, es_content_t *content);

bool es_content_is_shared(const es_content_t *content);
bool es_content_is_optional(const es_content_t *content);
bool es_content_equal(const es_content_t *a, const es_content_t *b);

/* Tickets, of which a file can have several, though most have one. All but the first take a valid
 * one, and tell of the first ticket where they are of one. */

bool es_ticket_is_valid(const es_blob_t *ticket);
bool es_ticket_is_v1(const es_blob_t *ticket);
uint32_t es_ticket_size(const es_blob_t *ticket);
size_t es_ticket_count(const es_blob_t *ticket);
/* The ticket with that ID, lent; NULL and 0 when there is none */
const uint8_t *es_ticket_find(const es_blob_t *ticket, uint64_t ticket_id, size_t *size);
void es_ticket_delete(es_blob_t *ticket, uint64_t ticket_id);
uint32_t es_ticket_device_id(const es_blob_t *ticket);
uint64_t es_ticket_title_id(const es_blob_t *ticket);
/* Whether a development console's certificate issued it */
bool es_ticket_is_devkit(const es_blob_t *ticket);
/* The decrypted title key, of 16 bytes, by the common keys of a console of either kind */
void es_ticket_title_key(const es_blob_t *ticket, bool is_devkit, uint8_t *key);
/* Decrypts, in place, the title key of a ticket that was made for one console, which iosc is of */
struct iosc;
void es_ticket_unpersonalise(es_blob_t *ticket, const struct iosc *iosc);
/* The view of the index-th ticket in tickets as it is, for ES, into out of an es_ticket_view_t's
 * size */
void es_ticket_get_view(const uint8_t *tickets, uint32_t index, uint8_t *out);

/* Certificates */

/* The size of the one at the start of data, which can go on past it; 0 when it is none */
size_t es_cert_size(const uint8_t *data, size_t size);
/* These of a whole one */
uint32_t es_cert_id(const uint8_t *cert);
uint32_t es_cert_public_key_type(const uint8_t *cert);
/* The key, lent, and its size, with an RSA key's exponent, 4 bytes, after it */
const uint8_t *es_cert_public_key(const uint8_t *cert, size_t *size);
/* "XS00000003" and the like, into out of ES_CERT_NAME_SIZE */
#define ES_CERT_NAME_SIZE 0x41
void es_cert_name(const uint8_t *cert, char *out);
/* The one at offset in a chain: its size, and its name into name; false at the end of the chain or
 * for an invalid one, where a walk stops */
bool es_cert_chain_read(const uint8_t *chain, size_t size, size_t offset, size_t *cert_size,
      char *name);
/* The offset of the first of that name; false when there is none */
bool es_cert_chain_find(const uint8_t *chain, size_t size, const char *name, size_t *offset);

/* The contents that titles share, by their hashes: /shared1/content.map */

typedef struct es_shared_content
{
   uint8_t id[8]; /* the file's name, in hexadecimal */
   uint8_t sha1[ES_SHA1_SIZE];
} es_shared_content_t;

typedef struct es_shared_map
{
   es_shared_content_t *entries;
   uint32_t count;
   uint32_t capacity;
   uint32_t next_id;
} es_shared_map_t;

void es_shared_map_load(es_shared_map_t *map, fs_core_t *fs, uint64_t *ticks);
void es_shared_map_free(es_shared_map_t *map);
/* The path of the content with that hash into out; false when there is none or it does not fit */
bool es_shared_map_path(const es_shared_map_t *map, const uint8_t *sha1, char *out,
      size_t out_size);
/* The same, for one that is added when it is new */
bool es_shared_map_add(es_shared_map_t *map, nand_fs_t *nand, const uint8_t *sha1, char *out,
      size_t out_size);
bool es_shared_map_remove(es_shared_map_t *map, nand_fs_t *nand, const uint8_t *sha1);

/* The users titles run as: /sys/uid.sys */

typedef struct es_uid
{
   uint32_t uid;
   uint64_t title_id;
} es_uid_t;

typedef struct es_uid_map
{
   es_uid_t *entries; /* by uid */
   uint32_t count;
   uint32_t capacity;
} es_uid_map_t;

/* One without any gets the system menu's */
void es_uid_map_load(es_uid_map_t *map, fs_core_t *fs, uint64_t *ticks);
void es_uid_map_free(es_uid_map_t *map);
/* The title's, which is added when it is new; 0 on failure */
uint32_t es_uid_map_get(es_uid_map_t *map, nand_fs_t *nand, uint64_t title_id);

RETRO_END_DECLS

#endif
