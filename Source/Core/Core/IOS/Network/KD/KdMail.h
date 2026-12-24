/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_MAIL_H
#define CORE_IOS_NETWORK_KD_KD_MAIL_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/Network/KD/KdErrors.h"

RETRO_BEGIN_DECLS

/* wc24send.ctl, the list of the mails to send, which are in the VFF wc24send.mbx */

#define KD_MAX_MAILS 127
/* How many are sent at once */
#define KD_MAX_SENT_MAILS 16
/* The first characters of it are compared alone */
#define KD_MAIL_FLAG_SIZE 40

/* The file, in big endian */
typedef struct kd_mail_header
{
   uint32_t magic;
   uint32_t version; /* 4 in Wii Menu 4.x */
   uint32_t num_mails;
   uint32_t num_entries;
   uint32_t total_size; /* of the mails */
   uint32_t file_size;
   uint32_t next_id;
   uint32_t next_offset;
   uint32_t unknown1;
   uint32_t vff_free_space;
   uint8_t unknown2[48];
   char mail_flag[KD_MAIL_FLAG_SIZE];
} kd_mail_header_t;

typedef struct kd_mail_entry
{
   uint32_t id; /* 0 when it is free */
   uint32_t flag;
   uint32_t size;
   uint32_t app_id;
   uint32_t header_length;
   uint32_t tag;
   uint32_t wii_command;
   uint32_t crc32; /* never checked */
   uint64_t from_friend_code;
   uint32_t minutes_since_1900;
   uint32_t padding1;
   uint8_t always_1;
   uint8_t num_parts;
   uint16_t app_group;
   uint32_t packed_from;
   uint32_t packed_to;
   uint32_t packed_subject;
   uint32_t packed_charset;
   uint32_t packed_transfer_encoding;
   uint32_t message_offset;
   uint32_t encoded_length; /* that of the message when it is not base64 */
   uint32_t parts[2][2];    /* the offset and the size */
   uint32_t part_sizes[2];
   uint32_t part_content_types[2];
   uint32_t message_length;
   uint32_t dwc_id;
   uint32_t always_0x80000000;
   uint32_t padding2;
} kd_mail_entry_t;

typedef struct kd_mails_file
{
   kd_mail_header_t header;
   kd_mail_entry_t entries[KD_MAX_MAILS];
} kd_mails_file_t;

typedef struct kd_mails
{
   nand_fs_t *nand;
   bool is_disabled; /* for there was no usable file when IOS started */
   kd_mails_file_t file;
} kd_mails_t;

void kd_mails_init(kd_mails_t *mails, nand_fs_t *nand);
/* False when there is no usable file */
bool kd_mails_load(kd_mails_t *mails);
void kd_mails_save(const kd_mails_t *mails);

/* The entries of those to send next, and how many */
uint32_t kd_mails_to_send(const kd_mails_t *mails, uint32_t entries[KD_MAX_SENT_MAILS]);
/* These are for an entry that is not free */
uint32_t kd_mails_id(const kd_mails_t *mails, uint32_t entry);
uint32_t kd_mails_size(const kd_mails_t *mails, uint32_t entry);
/* The mail itself, of that size */
kd_error_t kd_mails_read(const kd_mails_t *mails, uint32_t entry, void *out);
/* The mail and its entry */
kd_error_t kd_mails_delete(kd_mails_t *mails, uint32_t entry);

RETRO_END_DECLS

#endif
