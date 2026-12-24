/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_CONFIG_H
#define CORE_IOS_NETWORK_KD_KD_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/FS/NandFs.h"

RETRO_BEGIN_DECLS

/* nwc24msg.cfg, WiiConnect24's account */

/* Where the making of the account is */
typedef enum kd_stage
{
   KD_STAGE_INITIAL,
   KD_STAGE_GENERATED,
   KD_STAGE_REGISTERED
} kd_stage_t;

enum
{
   KD_URL_ACCOUNT,
   KD_URL_CHECK,
   KD_URL_RECEIVE,
   KD_URL_DELETE,
   KD_URL_SEND,
   KD_NUM_URLS
};

#define KD_EMAIL_SIZE 0x40
#define KD_PASSWORD_SIZE 0x20
#define KD_CHECK_ID_SIZE 0x24
#define KD_URL_SIZE 0x80

/* The file, in big endian. The texts may lack a terminator. */
typedef struct kd_config_file
{
   uint32_t magic;
   uint32_t version;
   uint64_t id;
   uint32_t id_generation;
   uint32_t stage; /* kd_stage_t */
   char email[KD_EMAIL_SIZE];
   char password[KD_PASSWORD_SIZE];
   char check_id[KD_CHECK_ID_SIZE];
   char urls[KD_NUM_URLS][KD_URL_SIZE];
   uint8_t reserved[0xdc];
   uint32_t enable_booting;
   uint32_t checksum;
} kd_config_file_t;

typedef struct kd_config
{
   nand_fs_t *nand;
   kd_config_file_t file;
} kd_config_t;

/* Makes a new one where there is none */
void kd_config_load(kd_config_t *config, nand_fs_t *nand);
/* With its checksum, and to the backup as well */
void kd_config_save(kd_config_t *config);

uint64_t kd_config_id(const kd_config_t *config);
kd_stage_t kd_config_stage(const kd_config_t *config);
void kd_config_set_stage(kd_config_t *config, kd_stage_t stage);
/* An ID for the account, and how many there were before it, from 0 to 31 */
void kd_config_set_id(kd_config_t *config, uint64_t id);
uint32_t kd_config_id_generation(const kd_config_t *config);
/* What the server gave for the account */
void kd_config_set_login(kd_config_t *config, const char *password, const char *check_id);

/* A text of a file's that may lack a terminator, into out with one, cut short to fit */
void kd_copy_text(const char *text, size_t text_size, char *out, size_t out_size);

RETRO_END_DECLS

#endif
