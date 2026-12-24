/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The logic and the structures are largely those of Linux: btusb.c, btrtl.c and btrtl.h in
 * drivers/bluetooth */

#include "Core/IOS/USB/Bluetooth/RealtekFirmware.h"

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/HttpRequest.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/IOS/USB/Bluetooth/BluetoothAdapter.h"
#include "Core/IOS/USB/Bluetooth/hci.h"

/* The LMP subversions of chips without firmware */
#define LMP_8723A 0x1200
#define LMP_8723B 0x8723
#define LMP_8821A 0x8821
#define LMP_8761A 0x8761
#define LMP_8822B 0x8822
#define LMP_8852A 0x8852
#define LMP_8851B 0x8851
#define LMP_8922A 0x8922

#define COMMAND_DOWNLOAD 0xfc20
#define COMMAND_READ_ROM_VERSION 0xfc6d

/* A block of the download */
#define BLOCK_SIZE 252
/* In the number of the last one */
#define LAST_BLOCK 0x80

#define FIRMWARE_DIR "rtl_bt/"
/* https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git would be another */
#define FIRMWARE_URL \
   "https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/rtl_bt/"

#pragma pack(push, 1)
typedef struct patch_header
{
   char signature[8];
   uint32_t version;
   uint16_t num_patches;
} patch_header_t;

typedef struct block
{
   uint8_t index;
   uint8_t data[BLOCK_SIZE];
} block_t;

typedef struct block_result
{
   uint8_t status;
   uint8_t index;
} block_result_t;

typedef struct rom_version
{
   uint8_t status;
   uint8_t version;
} rom_version_t;
#pragma pack(pop)

/* From btusb.c, mostly */
static const struct
{
   uint16_t vid;
   uint16_t pid;
} known_adapters[] = {
   /* Realtek 8821CE Bluetooth devices */
   {0x13d3, 0x3529},
   {0x13d3, 0x3533},
   /* Realtek 8822CE Bluetooth devices */
   {0x0bda, 0xb00c},
   {0x0bda, 0xc822},
   /* Realtek 8822CU Bluetooth devices */
   {0x13d3, 0x3549},
   /* Realtek 8851BE Bluetooth devices */
   {0x0bda, 0xb850},
   {0x13d3, 0x3600},
   {0x13d3, 0x3601},
   {0x0489, 0xe112},
   /* Realtek 8851BU Bluetooth devices */
   {0x3625, 0x010b},
   {0x2001, 0x332a},
   {0x7392, 0xe611},
   {0x2c4e, 0x0128},
   /* Realtek 8852AE Bluetooth devices */
   {0x0bda, 0x2852},
   {0x0bda, 0xc852},
   {0x0bda, 0x385a},
   {0x0bda, 0x4852},
   {0x04c5, 0x165c},
   {0x04ca, 0x4006},
   {0x0cb8, 0xc549},
   /* Realtek 8852CE Bluetooth devices */
   {0x04ca, 0x4007},
   {0x04c5, 0x1675},
   {0x0cb8, 0xc558},
   {0x13d3, 0x3587},
   {0x13d3, 0x3586},
   {0x13d3, 0x3592},
   {0x13d3, 0x3612},
   {0x0489, 0xe122},
   /* Realtek 8852BE Bluetooth devices */
   {0x0cb8, 0xc559},
   {0x0bda, 0x4853},
   {0x0bda, 0x887b},
   {0x0bda, 0xb85b},
   {0x13d3, 0x3570},
   {0x13d3, 0x3571},
   {0x13d3, 0x3572},
   {0x13d3, 0x3591},
   {0x0489, 0xe123},
   {0x0489, 0xe125},
   /* Realtek 8852BT/8852BE-VT Bluetooth devices */
   {0x0bda, 0x8520},
   {0x0489, 0xe12f},
   {0x13d3, 0x3618},
   {0x13d3, 0x3619},
   /* Realtek 8922AE Bluetooth devices */
   {0x0bda, 0x8922},
   {0x0bda, 0xd922},
   {0x0bda, 0xd923},
   {0x13d3, 0x3617},
   {0x13d3, 0x3616},
   {0x0489, 0xe130},
   /* Additional Realtek 8723AE Bluetooth devices */
   {0x0930, 0x021d},
   {0x13d3, 0x3394},
   /* Additional Realtek 8723BE Bluetooth devices */
   {0x0489, 0xe085},
   {0x0489, 0xe08b},
   {0x04f2, 0xb49f},
   {0x13d3, 0x3410},
   {0x13d3, 0x3416},
   {0x13d3, 0x3459},
   {0x13d3, 0x3494},
   /* Additional Realtek 8723BU Bluetooth devices */
   {0x7392, 0xa611},
   {0x2c0a, 0x8761},
   /* Additional Realtek 8723DE Bluetooth devices */
   {0x0bda, 0xb009},
   {0x2ff8, 0xb011},
   /* Additional Realtek 8761BUV Bluetooth devices */
   {0x04bb, 0x0a15},
   {0x2c4e, 0x0115},
   {0x2357, 0x0604},
   {0x2357, 0x0607},
   {0x0b05, 0x190e},
   {0x2550, 0x8761},
   {0x0bda, 0x2550},
   {0x0bda, 0x876e},
   {0x0bda, 0x8771},
   {0x0bda, 0x877b},
   {0x0bda, 0x877c},
   {0x0bda, 0xa725},
   {0x0bda, 0xa729},
   {0x2357, 0x0604},
   {0x2550, 0x8761},
   {0x2b89, 0x3cfa},
   {0x2b89, 0x6275},
   {0x2b89, 0x8761},
   {0x2c0a, 0x8761},
   {0x2c4e, 0x0115},  /* Mercusys MA530 Adapter */
   {0x3188, 0x8771},
   {0x33f2, 0x1688},
   {0x6655, 0x8771},
   {0x7392, 0xc611},
   {0x2b89, 0x8761},
   {0x2b89, 0x6275},
   {0x37ad, 0x0600},
   /* Additional Realtek 8821AE Bluetooth devices */
   {0x0b05, 0x17dc},
   {0x13d3, 0x3414},
   {0x13d3, 0x3458},
   {0x13d3, 0x3461},
   {0x13d3, 0x3462},
   /* Additional Realtek 8822BE Bluetooth devices */
   {0x13d3, 0x3526},
   {0x0b05, 0x185c},
   /* Additional Realtek 8822CE Bluetooth devices */
   {0x04ca, 0x4005},
   {0x04c5, 0x161f},
   {0x0b05, 0x18ef},
   {0x13d3, 0x3548},
   {0x13d3, 0x3549},
   {0x13d3, 0x3553},
   {0x13d3, 0x3555},
   {0x2ff8, 0x3051},
   {0x1358, 0xc123},
   {0x0bda, 0xc123},
   {0x0cb5, 0xc547}
};

typedef struct chip
{
   uint16_t lmp_subversion;
   uint16_t hci_revision;
   uint8_t hci_version;
   const char *name;
} chip_t;

/* From btrtl.c */
static const chip_t chips[] = {
   {LMP_8723A, 0xb, 0x6, "8723a"},
   {LMP_8723B, 0xb, 0x6, "8723b"},
   {LMP_8723B, 0xd, 0x8, "8723d"},
   {LMP_8761A, 0xa, 0x6, "8761a"},
   {LMP_8761A, 0xb, 0xa, "8761bu"},
   {LMP_8821A, 0xa, 0x6, "8821a"},
   {LMP_8821A, 0xc, 0x8, "8821c"},
   {LMP_8822B, 0xc, 0xa, "8822cu"},
   {LMP_8822B, 0xb, 0x7, "8822b"},
   {LMP_8851B, 0xb, 0xc, "8851bu"},
   {LMP_8852A, 0xa, 0xb, "8852au"},
   {LMP_8852A, 0xb, 0xb, "8852bu"},
   {LMP_8852A, 0xc, 0xc, "8852cu"},
   {LMP_8852A, 0x87, 0xc, "8852btu"},
   {LMP_8922A, 0xa, 0xc, "8922au"}
};

/* The project a firmware says it is for, and the chips that is */
static const struct
{
   uint16_t lmp_subversion;
   uint8_t id;
} projects[] = {
   {LMP_8723B, 1}, {LMP_8821A, 2}, {LMP_8761A, 3}, {LMP_8822B, 8}, {LMP_8723B, 9},
   {LMP_8821A, 10}, {LMP_8822B, 13}, {LMP_8761A, 14}, {LMP_8852A, 18}, {LMP_8852A, 20},
   {LMP_8852A, 25}, {LMP_8851B, 36}, {LMP_8922A, 44}, {LMP_8852A, 47}
};

static void log_error(const char *what)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Realtek firmware: %s", what);
}

bool realtek_is_known_adapter(uint16_t vid, uint16_t pid)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(known_adapters); i++)
   {
      if (known_adapters[i].vid == vid && known_adapters[i].pid == pid)
         return true;
   }
   return false;
}

bool realtek_is_adapter(uint16_t vid, uint16_t pid)
{
   return vid == 0x0bda || realtek_is_known_adapter(vid, pid);
}

/* ---- What is in a firmware file */

static uint16_t read_u16(const uint8_t *data)
{
   return (uint16_t)(data[0] | data[1] << 8);
}

static uint32_t read_u32(const uint8_t *data)
{
   return data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

/* The project's number, from the instructions at the end of the file, which are read backwards; -1
 * when there is none */
static int find_project(const uint8_t *file, size_t size)
{
   static const uint8_t signature[4] = {0x51, 0x04, 0xfd, 0x77};
   size_t at;

   if (size < sizeof(patch_header_t) + sizeof(signature)
         || memcmp(file + size - sizeof(signature), signature, sizeof(signature)))
   {
      log_error("bad extension section signature");
      return -1;
   }
   at = size - sizeof(signature);
   while (at >= sizeof(patch_header_t) + 3)
   {
      const uint8_t opcode = file[at - 1];
      const uint8_t length = file[at - 2];

      if (opcode == 0xff || !length) /* the end, or broken */
         return -1;
      if (opcode == 0 && length == 1)
         return file[at - 3];
      if (at < (size_t)3 + length)
         return -1;
      at -= 3 + length;
   }
   return -1;
}

/* What the chip is to be loaded with, on the heap, from a firmware file and what follows it; NULL
 * when it is not in there */
static uint8_t *find_patch(const uint8_t *file, size_t size, const char *config,
      size_t config_size, uint16_t lmp_subversion, uint8_t rom_version, size_t *patch_size)
{
   patch_header_t header;
   const uint8_t *ids;
   int project;
   unsigned i;

   if (size < sizeof(header))
   {
      log_error("undersized file");
      return NULL;
   }
   memcpy(&header, file, sizeof(header));
   if (memcmp(header.signature, "Realtech", sizeof(header.signature)))
   {
      log_error(memcmp(header.signature, "RTBTCore", sizeof(header.signature)) ?
            "bad signature" : "version 2 of the format is not known. Please report the device.");
      return NULL;
   }

   project = find_project(file, size);
   for (i = 0; i < ARRAY_SIZE(projects) && projects[i].id != project; i++)
   {
   }
   if (i == ARRAY_SIZE(projects) || projects[i].lmp_subversion != lmp_subversion)
   {
      log_error("it is for another chip");
      return NULL;
   }

   /* the ROM version of each patch plus one, then their sizes, then where they are */
   if (size < sizeof(header) + (size_t)header.num_patches * 8)
   {
      log_error("undersized file");
      return NULL;
   }
   ids = file + sizeof(header);
   for (i = 0; i < header.num_patches; i++)
   {
      if (read_u16(ids + i * 2) == rom_version + 1)
      {
         const uint16_t length = read_u16(ids + header.num_patches * 2 + i * 2);
         const uint32_t offset = read_u32(ids + header.num_patches * 4 + i * 4);
         uint8_t *patch;

         if (length < sizeof(header.version) || offset > size || length > size - offset)
         {
            log_error("undersized file");
            return NULL;
         }
         patch = (uint8_t*)malloc(length + config_size);
         if (!patch)
            return NULL;
         memcpy(patch, file + offset, length);
         /* the version goes over the end of it */
         memcpy(patch + length - sizeof(header.version), &header.version,
               sizeof(header.version));
         if (config_size)
            memcpy(patch + length, config, config_size);
         *patch_size = length + config_size;
         return patch;
      }
   }
   log_error("there is no patch for this ROM version");
   return NULL;
}

/* ---- The files */

/* The three in a row, on the heap; NULL when out of memory */
static char *join(const char *a, const char *b, const char *c)
{
   const size_t a_length = strlen(a);
   const size_t b_length = strlen(b);
   const size_t c_size   = strlen(c) + 1;
   char *const text      = (char*)malloc(a_length + b_length + c_size);
   if (text)
   {
      memcpy(text, a, a_length);
      memcpy(text + a_length, b, b_length);
      memcpy(text + a_length + b_length, c, c_size);
   }
   return text;
}

/* Into the file at path */
static bool download(common_http_request_t *request, const char *path, const char *name)
{
   char *const url      = join(FIRMWARE_URL, name, "");
   const bool is_loaded = url && common_http_request_get(request, url);

   if (is_loaded)
      common_file_write_string(path, (const char*)request->body, request->body_size);
   else if (request->last_response_code != 404)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "HTTP GET %s\n\nError: %d", url ? url : name, (int)request->last_response_code);
   else
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "File %s was not found on the server.\n\nThis might be normal.\n\n"
            "Not all devices expect this file.", name);
   free(url);
   return is_loaded;
}

static void offer_download(const char *chip, const char *firmware_path,
      const char *firmware_name, const char *config_path, const char *config_name)
{
   common_http_request_t request;

   if (!common_msg_alert(true, COMMON_MSG_QUESTION, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Bluetooth passthrough requires missing firmware: rtl%s\n\n"
         "Automatically download from gitlab.com now?", chip))
      return;
   common_file_create_full_path(firmware_path);
   common_http_request_init(&request, 3000);
   request.follow_redirects = true;
   if (download(&request, firmware_path, firmware_name))
      download(&request, config_path, config_name);
   common_http_request_free(&request);
}

/* ---- The loading */

static bool load(struct bluetooth_adapter *adapter, const uint8_t *data, size_t size)
{
   block_t block;
   size_t offset = 0;

   if (!size)
   {
      log_error("it is empty");
      return false;
   }
   block.index = 0;
   while (offset < size)
   {
      const size_t length = MIN(size - offset, BLOCK_SIZE);
      const bool is_last  = offset + length == size;
      block_result_t result;

      memcpy(block.data, data + offset, length);
      if (is_last)
         block.index |= LAST_BLOCK;
      if (!bluetooth_adapter_run_command(adapter, COMMAND_DOWNLOAD, &block,
               sizeof(block.index) + length, &result, sizeof(result)))
         return false;
      if (result.status)
      {
         log_error("the adapter refused a part of it");
         return false;
      }
      /* the numbers go on at 1 */
      if (++block.index == LAST_BLOCK)
         block.index = 1;
      offset += length;
   }
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
         "Loading firmware complete");
   return true;
}

static bool load_file(struct bluetooth_adapter *adapter, const chip_t *chip,
      const char *firmware_path, const char *config_path)
{
   rom_version_t rom;
   char *file         = NULL;
   char *config       = NULL;
   uint8_t *patch     = NULL;
   size_t size        = 0;
   size_t config_size = 0;
   size_t patch_size  = 0;
   bool is_loaded     = false;

   if (!common_file_read_string(firmware_path, &file, &size))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Bluetooth passthrough failed to read firmware file from:\n%s\n\n"
            "Refer to https://wiki.dolphin-emu.org/index.php?title=Bluetooth_Passthrough "
            "for instructions.", firmware_path);
      return false;
   }

   if (chip->lmp_subversion == LMP_8723A)
   {
      /* an old one, whose file is the patch itself */
      if (size >= 8 && !memcmp(file, "Realtech", 8))
         log_error("unexpected signature");
      else
         is_loaded = load(adapter, (const uint8_t*)file, size);
   }
   else if (bluetooth_adapter_run_command(adapter, COMMAND_READ_ROM_VERSION, NULL, 0, &rom,
            sizeof(rom)))
   {
      if (rom.status)
         log_error("the adapter does not tell its ROM version");
      else
      {
         /* Only some of them need the second file. It is loaded when it is there. */
         if (!common_file_read_string(config_path, &config, &config_size))
            config_size = 0;
         patch     = find_patch((const uint8_t*)file, size, config, config_size,
               chip->lmp_subversion, rom.version, &patch_size);
         is_loaded = patch && load(adapter, patch, patch_size);
      }
   }

   free(patch);
   free(config);
   free(file);
   return is_loaded;
}

bool realtek_load_firmware(struct bluetooth_adapter *adapter)
{
   hci_read_local_ver_rp version;
   const chip_t *chip = NULL;
   char *names[2]     = {NULL, NULL};
   char *paths[2]     = {NULL, NULL};
   char *dir;
   bool is_loaded     = false;
   unsigned i;

   if (!bluetooth_adapter_run_command(adapter, HCI_CMD_READ_LOCAL_VER, NULL, 0, &version,
            sizeof(version)))
      return false;
   if (version.status)
   {
      log_error("the adapter does not tell its version");
      return false;
   }
   for (i = 0; i < ARRAY_SIZE(chips) && !chip; i++)
   {
      if (chips[i].lmp_subversion == version.lmp_subversion
            && chips[i].hci_revision == version.hci_revision
            && chips[i].hci_version == version.hci_version)
         chip = &chips[i];
   }
   /* one that has its firmware has another subversion */
   if (!chip)
      return true;

   dir      = join(common_file_user_path(D_FIRMWARE_IDX), FIRMWARE_DIR, "");
   names[0] = join("rtl", chip->name, "_fw.bin");
   names[1] = join("rtl", chip->name, "_config.bin");
   for (i = 0; i < 2 && dir; i++)
      paths[i] = names[i] ? join(dir, names[i], "") : NULL;
   if (paths[0] && paths[1])
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Loading firmware: rtl%s", chip->name);
      if (!common_file_exists(paths[0]))
         offer_download(chip->name, paths[0], names[0], paths[1], names[1]);
      is_loaded = load_file(adapter, chip, paths[0], paths[1]);
   }
   for (i = 0; i < 2; i++)
   {
      free(names[i]);
      free(paths[i]);
   }
   free(dir);
   return is_loaded;
}
