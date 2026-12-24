/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdConfig.h"

#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/IOS/Uids.h"

#define CONFIG_PATH "/" WII_WC24CONF_DIR "/nwc24msg.cfg"
#define BACKUP_PATH "/" WII_WC24CONF_DIR "/nwc24msg.cbk"

#define CONFIG_MAGIC 0x57634366u /* WcCf */
#define CONFIG_VERSION 8u

#define MAX_ID_GENERATION 0x1fu

typedef char kd_config_size_check[sizeof(kd_config_file_t) == 0x400 ? 1 : -1];

static uint32_t checksum_of(const kd_config_file_t *file)
{
   const uint8_t *const bytes = (const uint8_t*)file;
   uint32_t sum               = 0;
   size_t i;
   for (i = 0; i < offsetof(kd_config_file_t, checksum); i += 4)
      sum += common_read_be32(bytes + i);
   return sum;
}

static void write_to(const kd_config_t *config, const char *path)
{
   if (!nand_fs_write_file(config->nand, IOS_PID_KD, IOS_PID_KD, path, &config->file,
            sizeof(config->file)))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "Failed to open or write WC24 config file at %s", path);
}

static void reset(kd_config_t *config)
{
   static const char *const urls[KD_NUM_URLS] = {
      "https://amw.wc24.wii.com/cgi-bin/account.cgi", "http://rcw.wc24.wii.com/cgi-bin/check.cgi",
      "http://mtw.wc24.wii.com/cgi-bin/receive.cgi",  "http://mtw.wc24.wii.com/cgi-bin/delete.cgi",
      "http://mtw.wc24.wii.com/cgi-bin/send.cgi"
   };
   kd_config_file_t *const file = &config->file;
   int i;

   nand_fs_delete(config->nand, IOS_PID_KD, IOS_PID_KD, CONFIG_PATH);
   memset(file, 0, sizeof(*file));
   file->magic   = common_swap32(CONFIG_MAGIC);
   file->version = common_swap32(CONFIG_VERSION);
   strcpy(file->email, "@wii.com");
   for (i = 0; i < KD_NUM_URLS; i++)
      strcpy(file->urls[i], urls[i]);
   file->checksum = common_swap32(checksum_of(file));
   write_to(config, CONFIG_PATH);
}

void kd_config_load(kd_config_t *config, nand_fs_t *nand)
{
   const kd_config_file_t *const file = &config->file;

   config->nand = nand;
   if (!nand_fs_read_file(nand, CONFIG_PATH, &config->file, sizeof(config->file)))
      reset(config);
   else if (common_swap32(file->magic) != CONFIG_MAGIC
         || common_swap32(file->checksum) != checksum_of(file)
         || common_swap32(file->id_generation) > MAX_ID_GENERATION
         || common_swap32(file->version) != CONFIG_VERSION)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "There is an error in the config for WC24: magic %08x, version %u, checksum %08x",
            (unsigned)common_swap32(file->magic), (unsigned)common_swap32(file->version),
            (unsigned)common_swap32(file->checksum));
}

void kd_config_save(kd_config_t *config)
{
   config->file.checksum = common_swap32(checksum_of(&config->file));
   write_to(config, CONFIG_PATH);
   write_to(config, BACKUP_PATH);
}

uint64_t kd_config_id(const kd_config_t *config)
{
   return common_swap64(config->file.id);
}

kd_stage_t kd_config_stage(const kd_config_t *config)
{
   return (kd_stage_t)common_swap32(config->file.stage);
}

void kd_config_set_stage(kd_config_t *config, kd_stage_t stage)
{
   config->file.stage = common_swap32((uint32_t)stage);
}

uint32_t kd_config_id_generation(const kd_config_t *config)
{
   return common_swap32(config->file.id_generation);
}

void kd_config_set_id(kd_config_t *config, uint64_t id)
{
   config->file.id = common_swap64(id);
   config->file.id_generation =
         common_swap32((kd_config_id_generation(config) + 1) & MAX_ID_GENERATION);
}

static void set_text(char *field, size_t size, const char *text)
{
   memset(field, 0, size);
   kd_copy_text(text, strlen(text), field, size);
}

void kd_config_set_login(kd_config_t *config, const char *password, const char *check_id)
{
   set_text(config->file.password, sizeof(config->file.password), password);
   set_text(config->file.check_id, sizeof(config->file.check_id), check_id);
}

void kd_copy_text(const char *text, size_t text_size, char *out, size_t out_size)
{
   size_t i;
   for (i = 0; i < text_size && i < out_size - 1 && text[i]; i++)
      out[i] = text[i];
   out[i] = '\0';
}
