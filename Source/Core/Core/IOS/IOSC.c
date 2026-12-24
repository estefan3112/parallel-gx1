/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/IOSC.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <crypto/pk.h>
#include <lrc_hash.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/IOS/ES/EsFormats.h"

#define SHA1_SIZE 20
#define ECC_PUBLIC_KEY_SIZE 60
#define ECC_NUMBER_SIZE 30
#define RSA2048_KEY_SIZE 256
#define RSA_ROOT_KEY_SIZE 512
#define RSA_EXPONENT_SIZE 4

/* What signs the certificates that sign everything else, on retail consoles and on others */
static const uint8_t iosc_retail_root_key[RSA_ROOT_KEY_SIZE] =
{
   0xf8, 0x24, 0x6c, 0x58, 0xba, 0xe7, 0x50, 0x03, 0x01, 0xfb, 0xb7, 0xc2, 0xeb, 0xe0, 0x01, 0x05,
   0x71, 0xda, 0x92, 0x23, 0x78, 0xf0, 0x51, 0x4e, 0xc0, 0x03, 0x1d, 0xd0, 0xd2, 0x1e, 0xd3, 0xd0,
   0x7e, 0xfc, 0x85, 0x20, 0x69, 0xb5, 0xde, 0x9b, 0xb9, 0x51, 0xa8, 0xbc, 0x90, 0xa2, 0x44, 0x92,
   0x6d, 0x37, 0x92, 0x95, 0xae, 0x94, 0x36, 0xaa, 0xa6, 0xa3, 0x02, 0x51, 0x0c, 0x7b, 0x1d, 0xed,
   0xd5, 0xfb, 0x20, 0x86, 0x9d, 0x7f, 0x30, 0x16, 0xf6, 0xbe, 0x65, 0xd3, 0x83, 0xa1, 0x6d, 0xb3,
   0x32, 0x1b, 0x95, 0x35, 0x18, 0x90, 0xb1, 0x70, 0x02, 0x93, 0x7e, 0xe1, 0x93, 0xf5, 0x7e, 0x99,
   0xa2, 0x47, 0x4e, 0x9d, 0x38, 0x24, 0xc7, 0xae, 0xe3, 0x85, 0x41, 0xf5, 0x67, 0xe7, 0x51, 0x8c,
   0x7a, 0x0e, 0x38, 0xe7, 0xeb, 0xaf, 0x41, 0x19, 0x1b, 0xcf, 0xf1, 0x7b, 0x42, 0xa6, 0xb4, 0xed,
   0xe6, 0xce, 0x8d, 0xe7, 0x31, 0x8f, 0x7f, 0x52, 0x04, 0xb3, 0x99, 0x0e, 0x22, 0x67, 0x45, 0xaf,
   0xd4, 0x85, 0xb2, 0x44, 0x93, 0x00, 0x8b, 0x08, 0xc7, 0xf6, 0xb7, 0xe5, 0x6b, 0x02, 0xb3, 0xe8,
   0xfe, 0x0c, 0x9d, 0x85, 0x9c, 0xb8, 0xb6, 0x82, 0x23, 0xb8, 0xab, 0x27, 0xee, 0x5f, 0x65, 0x38,
   0x07, 0x8b, 0x2d, 0xb9, 0x1e, 0x2a, 0x15, 0x3e, 0x85, 0x81, 0x80, 0x72, 0xa2, 0x3b, 0x6d, 0xd9,
   0x32, 0x81, 0x05, 0x4f, 0x6f, 0xb0, 0xf6, 0xf5, 0xad, 0x28, 0x3e, 0xca, 0x0b, 0x7a, 0xf3, 0x54,
   0x55, 0xe0, 0x3d, 0xa7, 0xb6, 0x83, 0x26, 0xf3, 0xec, 0x83, 0x4a, 0xf3, 0x14, 0x04, 0x8a, 0xc6,
   0xdf, 0x20, 0xd2, 0x85, 0x08, 0x67, 0x3c, 0xab, 0x62, 0xa2, 0xc7, 0xbc, 0x13, 0x1a, 0x53, 0x3e,
   0x0b, 0x66, 0x80, 0x6b, 0x1c, 0x30, 0x66, 0x4b, 0x37, 0x23, 0x31, 0xbd, 0xc4, 0xb0, 0xca, 0xd8,
   0xd1, 0x1e, 0xe7, 0xbb, 0xd9, 0x28, 0x55, 0x48, 0xaa, 0xec, 0x1f, 0x66, 0xe8, 0x21, 0xb3, 0xc8,
   0xa0, 0x47, 0x69, 0x00, 0xc5, 0xe6, 0x88, 0xe8, 0x0c, 0xce, 0x3c, 0x61, 0xd6, 0x9c, 0xbb, 0xa1,
   0x37, 0xc6, 0x60, 0x4f, 0x7a, 0x72, 0xdd, 0x8c, 0x7b, 0x3e, 0x3d, 0x51, 0x29, 0x0d, 0xaa, 0x6a,
   0x59, 0x7b, 0x08, 0x1f, 0x9d, 0x36, 0x33, 0xa3, 0x46, 0x7a, 0x35, 0x61, 0x09, 0xac, 0xa7, 0xdd,
   0x7d, 0x2e, 0x2f, 0xb2, 0xc1, 0xae, 0xb8, 0xe2, 0x0f, 0x48, 0x92, 0xd8, 0xb9, 0xf8, 0xb4, 0x6f,
   0x4e, 0x3c, 0x11, 0xf4, 0xf4, 0x7d, 0x8b, 0x75, 0x7d, 0xfe, 0xfe, 0xa3, 0x89, 0x9c, 0x33, 0x59,
   0x5c, 0x5e, 0xfd, 0xeb, 0xcb, 0xab, 0xe8, 0x41, 0x3e, 0x3a, 0x9a, 0x80, 0x3c, 0x69, 0x35, 0x6e,
   0xb2, 0xb2, 0xad, 0x5c, 0xc4, 0xc8, 0x58, 0x45, 0x5e, 0xf5, 0xf7, 0xb3, 0x06, 0x44, 0xb4, 0x7c,
   0x64, 0x06, 0x8c, 0xdf, 0x80, 0x9f, 0x76, 0x02, 0x5a, 0x2d, 0xb4, 0x46, 0xe0, 0x3d, 0x7c, 0xf6,
   0x2f, 0x34, 0xe7, 0x02, 0x45, 0x7b, 0x02, 0xa4, 0xcf, 0x5d, 0x9d, 0xd5, 0x3c, 0xa5, 0x3a, 0x7c,
   0xa6, 0x29, 0x78, 0x8c, 0x67, 0xca, 0x08, 0xbf, 0xec, 0xca, 0x43, 0xa9, 0x57, 0xad, 0x16, 0xc9,
   0x4e, 0x1c, 0xd8, 0x75, 0xca, 0x10, 0x7d, 0xce, 0x7e, 0x01, 0x18, 0xf0, 0xdf, 0x6b, 0xfe, 0xe5,
   0x1d, 0xdb, 0xd9, 0x91, 0xc2, 0x6e, 0x60, 0xcd, 0x48, 0x58, 0xaa, 0x59, 0x2c, 0x82, 0x00, 0x75,
   0xf2, 0x9f, 0x52, 0x6c, 0x91, 0x7c, 0x6f, 0xe5, 0x40, 0x3e, 0xa7, 0xd4, 0xa5, 0x0c, 0xec, 0x3b,
   0x73, 0x84, 0xde, 0x88, 0x6e, 0x82, 0xd2, 0xeb, 0x4d, 0x4e, 0x42, 0xb5, 0xf2, 0xb1, 0x49, 0xa8,
   0x1e, 0xa7, 0xce, 0x71, 0x44, 0xdc, 0x29, 0x94, 0xcf, 0xc4, 0x4e, 0x1f, 0x91, 0xcb, 0xd4, 0x95
};
static const uint8_t iosc_devkit_root_key[RSA_ROOT_KEY_SIZE] =
{
   0xd0, 0x1f, 0xe1, 0x00, 0xd4, 0x35, 0x56, 0xb2, 0x4b, 0x56, 0xda, 0xe9, 0x71, 0xb5, 0xa5, 0xd3,
   0x84, 0xb9, 0x30, 0x03, 0xbe, 0x1b, 0xbf, 0x28, 0xa2, 0x30, 0x5b, 0x06, 0x06, 0x45, 0x46, 0x7d,
   0x5b, 0x02, 0x51, 0xd2, 0x56, 0x1a, 0x27, 0x4f, 0x9e, 0x9f, 0x9c, 0xec, 0x64, 0x61, 0x50, 0xab,
   0x3d, 0x2a, 0xe3, 0x36, 0x68, 0x66, 0xac, 0xa4, 0xba, 0xe8, 0x1a, 0xe3, 0xd7, 0x9a, 0xa6, 0xb0,
   0x4a, 0x8b, 0xcb, 0xa7, 0xe6, 0xfb, 0x64, 0x89, 0x45, 0xeb, 0xdf, 0xdb, 0x85, 0xba, 0x09, 0x1f,
   0xd7, 0xd1, 0x14, 0xb5, 0xa3, 0xa7, 0x80, 0xe3, 0xa2, 0x2e, 0x6e, 0xcd, 0x87, 0xb5, 0xa4, 0xc6,
   0xf9, 0x10, 0xe4, 0x03, 0x22, 0x08, 0x81, 0x4b, 0x0c, 0xee, 0xa1, 0xa1, 0x7d, 0xf7, 0x39, 0x69,
   0x5f, 0x61, 0x7e, 0xf6, 0x35, 0x28, 0xdb, 0x94, 0x96, 0x37, 0xa0, 0x56, 0x03, 0x7f, 0x7b, 0x32,
   0x41, 0x38, 0x95, 0xc0, 0xa8, 0xf1, 0x98, 0x2e, 0x15, 0x65, 0xe3, 0x8e, 0xed, 0xc2, 0x2e, 0x59,
   0x0e, 0xe2, 0x67, 0x7b, 0x86, 0x09, 0xf4, 0x8c, 0x2e, 0x30, 0x3f, 0xbc, 0x40, 0x5c, 0xac, 0x18,
   0x04, 0x2f, 0x82, 0x20, 0x84, 0xe4, 0x93, 0x68, 0x03, 0xda, 0x7f, 0x41, 0x34, 0x92, 0x48, 0x56,
   0x2b, 0x8e, 0xe1, 0x2f, 0x78, 0xf8, 0x03, 0x24, 0x63, 0x30, 0xbc, 0x7b, 0xe7, 0xee, 0x72, 0x4a,
   0xf4, 0x58, 0xa4, 0x72, 0xe7, 0xab, 0x46, 0xa1, 0xa7, 0xc1, 0x0c, 0x2f, 0x18, 0xfa, 0x07, 0xc3,
   0xdd, 0xd8, 0x98, 0x06, 0xa1, 0x1c, 0x9c, 0xc1, 0x30, 0xb2, 0x47, 0xa3, 0x3c, 0x8d, 0x47, 0xde,
   0x67, 0xf2, 0x9e, 0x55, 0x77, 0xb1, 0x1c, 0x43, 0x49, 0x3d, 0x5b, 0xba, 0x76, 0x34, 0xa7, 0xe4,
   0xe7, 0x15, 0x31, 0xb7, 0xdf, 0x59, 0x81, 0xfe, 0x24, 0xa1, 0x14, 0x55, 0x4c, 0xbd, 0x8f, 0x00,
   0x5c, 0xe1, 0xdb, 0x35, 0x08, 0x5c, 0xcf, 0xc7, 0x78, 0x06, 0xb6, 0xde, 0x25, 0x40, 0x68, 0xa2,
   0x6c, 0xb5, 0x49, 0x2d, 0x45, 0x80, 0x43, 0x8f, 0xe1, 0xe5, 0xa9, 0xed, 0x75, 0xc5, 0xed, 0x45,
   0x1d, 0xce, 0x78, 0x94, 0x39, 0xcc, 0xc3, 0xba, 0x28, 0xa2, 0x31, 0x2a, 0x1b, 0x87, 0x19, 0xef,
   0x0f, 0x73, 0xb7, 0x13, 0x95, 0x0c, 0x02, 0x59, 0x1a, 0x74, 0x62, 0xa6, 0x07, 0xf3, 0x7c, 0x0a,
   0xa7, 0xa1, 0x8f, 0xa9, 0x43, 0xa3, 0x6d, 0x75, 0x2a, 0x5f, 0x41, 0x92, 0xf0, 0x13, 0x61, 0x00,
   0xaa, 0x9c, 0xb4, 0x1b, 0xbe, 0x14, 0xbe, 0xb1, 0xf9, 0xfc, 0x69, 0x2f, 0xdf, 0xa0, 0x94, 0x46,
   0xde, 0x5a, 0x9d, 0xde, 0x2c, 0xa5, 0xf6, 0x8c, 0x1c, 0x0c, 0x21, 0x42, 0x92, 0x87, 0xcb, 0x2d,
   0xaa, 0xa3, 0xd2, 0x63, 0x75, 0x2f, 0x73, 0xe0, 0x9f, 0xaf, 0x44, 0x79, 0xd2, 0x81, 0x74, 0x29,
   0xf6, 0x98, 0x00, 0xaf, 0xde, 0x6b, 0x59, 0x2d, 0xc1, 0x98, 0x82, 0xbd, 0xf5, 0x81, 0xcc, 0xab,
   0xf2, 0xcb, 0x91, 0x02, 0x9e, 0xf3, 0x5c, 0x4c, 0xfd, 0xbb, 0xff, 0x49, 0xc1, 0xfa, 0x1b, 0x2f,
   0xe3, 0x1d, 0xe7, 0xa5, 0x60, 0xec, 0xb4, 0x7e, 0xbc, 0xfe, 0x32, 0x42, 0x5b, 0x95, 0x6f, 0x81,
   0xb6, 0x99, 0x17, 0x48, 0x7e, 0x3b, 0x78, 0x91, 0x51, 0xdb, 0x2e, 0x78, 0xb1, 0xfd, 0x2e, 0xbe,
   0x7e, 0x62, 0x6b, 0x3e, 0xa1, 0x65, 0xb4, 0xfb, 0x00, 0xcc, 0xb7, 0x51, 0xaf, 0x50, 0x73, 0x29,
   0xc4, 0xa3, 0x93, 0x9e, 0xa6, 0xdd, 0x9c, 0x50, 0xa0, 0xe7, 0x38, 0x6b, 0x01, 0x45, 0x79, 0x6b,
   0x41, 0xaf, 0x61, 0xf7, 0x85, 0x55, 0x94, 0x4f, 0x3b, 0xc2, 0x2d, 0xc3, 0xbd, 0x0d, 0x00, 0xf8,
   0x79, 0x8a, 0x42, 0xb1, 0xaa, 0xa0, 0x83, 0x20, 0x65, 0x9a, 0xc7, 0x39, 0x5a, 0xb4, 0xf3, 0x29
};
static const uint8_t iosc_root_exponent[RSA_EXPONENT_SIZE] = { 0x00, 0x01, 0x00, 0x01 };

/* Of retail consoles and of others, then the Korean one of either */
static const uint8_t iosc_common_keys[3][IOSC_AES128_KEY_SIZE] =
{
   { 0xeb, 0xe4, 0x2a, 0x22, 0x5e, 0x85, 0x93, 0xe4,
     0x48, 0xd9, 0xc5, 0x45, 0x73, 0x81, 0xaa, 0xf7 },
   { 0xa1, 0x60, 0x4a, 0x6a, 0x71, 0x23, 0xb5, 0x29,
     0xae, 0x8b, 0xec, 0x32, 0xc8, 0x16, 0xfc, 0xaa },
   { 0x63, 0xb8, 0x2b, 0xb4, 0xf4, 0x61, 0x4e, 0x2e,
     0x13, 0xf2, 0xfe, 0xfb, 0xba, 0x4c, 0x9b, 0x7e }
};

const uint32_t iosc_common_key_handles[IOSC_NUM_COMMON_KEYS] =
{
   IOSC_HANDLE_COMMON_KEY, IOSC_HANDLE_NEW_COMMON_KEY
};

static const uint8_t iosc_sd_key[IOSC_AES128_KEY_SIZE] =
{
   0xab, 0x01, 0xb9, 0xd8, 0xe1, 0x62, 0x2b, 0x08,
   0xaf, 0xba, 0xd8, 0x4d, 0xbf, 0xc2, 0xa5, 0x5d
};

/* The console there is without a keys.bin */
#define DEFAULT_DEVICE_ID 0x0403ac68u
#define DEFAULT_KEY_ID 0x6aab8c59u

static const uint8_t default_console_key[ECC_NUMBER_SIZE] =
{
   0x00, 0xab, 0xee, 0xc1, 0xdd, 0xb4, 0xa6, 0x16, 0x6b, 0x70, 0xfd, 0x7e, 0x56, 0x67, 0x70,
   0x57, 0x55, 0x27, 0x38, 0xa3, 0x26, 0xc5, 0x46, 0x16, 0xf7, 0x62, 0xc9, 0xed, 0x73, 0xf2
};

/* Two numbers, R and S */
static const uint8_t default_console_signature[IOSC_ECC_SIGNATURE_SIZE] =
{
   0x00, 0xd8, 0x81, 0x63, 0xb2, 0x00, 0x6b, 0x0b, 0x54, 0x82, 0x88, 0x63, 0x81, 0x1c, 0x00,
   0x71, 0x12, 0xed, 0xb7, 0xfd, 0x21, 0xab, 0x0e, 0x50, 0x0e, 0x1f, 0xbf, 0x78, 0xad, 0x37,
   0x00, 0x71, 0x8d, 0x82, 0x41, 0xee, 0x45, 0x11, 0xc7, 0x3b, 0xac, 0x08, 0xb6, 0x83, 0xdc,
   0x05, 0xb8, 0xa8, 0x90, 0x1f, 0xa8, 0x2a, 0x0e, 0x4e, 0x76, 0xef, 0x44, 0x72, 0x99, 0xf8
};

/* Where things are in keys.bin. The layout is from mini, a free software replacement for the
 * Nintendo/BroadOn IOS:
 *
 * Copyright (C) 2008, 2009 Haxx Enterprises <bushing@gmail.com>
 * Copyright (C) 2008, 2009 Sven Peter <svenpeter@gmail.com>
 * Copyright (C) 2008, 2009 Hector Martin "marcan" <marcan@marcansoft.com>
 *
 * # This code is licensed to you under the terms of the GNU GPL, version 2;
 * # see file COPYING or http://www.gnu.org/licenses/old-licenses/gpl-2.0.txt */
#define KEYS_BIN_SIZE 0x400
#define KEYS_BIN_CONSOLE_ID 0x124
#define KEYS_BIN_CONSOLE_KEY 0x128
#define KEYS_BIN_FS_MAC 0x144
#define KEYS_BIN_FS_KEY 0x158
#define KEYS_BIN_PRNG_KEY 0x168
#define KEYS_BIN_MS_ID 0x200
#define KEYS_BIN_CA_ID 0x204
#define KEYS_BIN_CONSOLE_KEY_ID 0x208
#define KEYS_BIN_CONSOLE_SIGNATURE 0x20c
#define KEYS_BIN_BOOT2_VERSION 0x248

/* size bytes, zeroes when data is NULL */
static void iosc_set_data(iosc_object_t *object, const uint8_t *data, uint32_t size)
{
   if (data)
      memcpy(object->data, data, size);
   else
      memset(object->data, 0, size);
   object->data_size = size;
}

static void iosc_load_keys(iosc_t *iosc)
{
   static const char name[]    = "keys.bin";
   const char *const directory = common_file_user_path(D_WIIROOT_IDX);
   const size_t length         = strlen(directory);
   char *const path            = (char*)malloc(length + sizeof(name));
   uint8_t keys[KEYS_BIN_SIZE];
   bool loaded;

   if (!path)
      return;
   memcpy(path, directory, length);
   memcpy(path + length, name, sizeof(name));
   loaded = rfile_read_first(path, keys, sizeof(keys));
   free(path);
   if (!loaded)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__,
            "keys.bin could not be read. Default values will be used.");
      return;
   }

   iosc_set_data(&iosc->objects[IOSC_HANDLE_CONSOLE_KEY], keys + KEYS_BIN_CONSOLE_KEY,
         ECC_NUMBER_SIZE);
   iosc_set_data(&iosc->objects[IOSC_HANDLE_FS_KEY], keys + KEYS_BIN_FS_KEY,
         IOSC_AES128_KEY_SIZE);
   iosc_set_data(&iosc->objects[IOSC_HANDLE_FS_MAC], keys + KEYS_BIN_FS_MAC, SHA1_SIZE);
   iosc_set_data(&iosc->objects[IOSC_HANDLE_PRNG_KEY], keys + KEYS_BIN_PRNG_KEY,
         IOSC_AES128_KEY_SIZE);
   iosc->objects[IOSC_HANDLE_CONSOLE_ID].misc_data =
         common_read_be32(keys + KEYS_BIN_CONSOLE_ID);
   iosc->objects[IOSC_HANDLE_BOOT2_VERSION].misc_data = keys[KEYS_BIN_BOOT2_VERSION];
   memcpy(iosc->console_signature, keys + KEYS_BIN_CONSOLE_SIGNATURE,
         sizeof(iosc->console_signature));
   iosc->ms_id          = common_read_be32(keys + KEYS_BIN_MS_ID);
   iosc->ca_id          = common_read_be32(keys + KEYS_BIN_CA_ID);
   iosc->console_key_id = common_read_be32(keys + KEYS_BIN_CONSOLE_KEY_ID);
}

static void iosc_set_object(iosc_t *iosc, uint32_t handle, uint8_t type, uint8_t subtype,
      const uint8_t *data, uint32_t size, uint32_t owner_mask)
{
   iosc_object_t *const object = &iosc->objects[handle];
   object->in_use     = true;
   object->type       = type;
   object->subtype    = subtype;
   object->owner_mask = owner_mask;
   iosc_set_data(object, data, size);
}

void iosc_init(iosc_t *iosc, bool is_devkit)
{
   uint32_t handle;

   memset(iosc, 0, sizeof(*iosc));
   iosc->is_devkit = is_devkit;

   /* What a console without a common key in its OTP memory has is not emulated: IOS then has
    * defaults of its own, which are not these and differ between its retail and development
    * builds. */
   iosc_set_object(iosc, IOSC_HANDLE_CONSOLE_KEY, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_ECC233,
         default_console_key, sizeof(default_console_key), 3);
   iosc_set_object(iosc, IOSC_HANDLE_CONSOLE_ID, IOSC_TYPE_DATA, IOSC_SUBTYPE_DATA, NULL, 0,
         0xfffffff);
   iosc->objects[IOSC_HANDLE_CONSOLE_ID].misc_data = DEFAULT_DEVICE_ID;
   iosc_set_object(iosc, IOSC_HANDLE_FS_KEY, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_AES128, NULL,
         IOSC_AES128_KEY_SIZE, 5);
   iosc_set_object(iosc, IOSC_HANDLE_FS_MAC, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_MAC, NULL,
         SHA1_SIZE, 5);
   iosc_set_object(iosc, IOSC_HANDLE_PRNG_KEY, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_AES128, NULL,
         IOSC_AES128_KEY_SIZE, 3);
   iosc_set_object(iosc, IOSC_HANDLE_SD_KEY, IOSC_TYPE_SECRET_KEY, IOSC_SUBTYPE_AES128,
         iosc_sd_key, sizeof(iosc_sd_key), 3);
   for (handle = 0; handle < IOSC_NUM_COMMON_KEYS; handle++)
      iosc_set_object(iosc, iosc_common_key_handles[handle], IOSC_TYPE_SECRET_KEY,
            IOSC_SUBTYPE_AES128, iosc_common_key(is_devkit, handle), IOSC_AES128_KEY_SIZE, 3);
   for (handle = IOSC_HANDLE_BOOT2_VERSION; handle <= IOSC_HANDLE_FS_VERSION; handle++)
      iosc_set_object(iosc, handle, IOSC_TYPE_DATA, IOSC_SUBTYPE_VERSION, NULL, 0, 3);
   memcpy(iosc->console_signature, default_console_signature, sizeof(iosc->console_signature));
   iosc->console_key_id = DEFAULT_KEY_ID;
   /* CA00000001 is who issues retail consoles' keys, though IOSC itself has 2 by default */
   iosc->ms_id = is_devkit ? 3 : 2;
   iosc->ca_id = is_devkit ? 2 : 1;

   iosc_load_keys(iosc);
}

void iosc_do_state(iosc_t *iosc, pointer_wrap_t *p)
{
   int i;
   for (i = 0; i < IOSC_MAX_OBJECTS; i++)
   {
      iosc_object_t *const object = &iosc->objects[i];
      uint32_t size               = object->data_size;
      pointer_wrap_do_bool(p, &object->in_use);
      POINTER_WRAP_DO(p, object->type);
      POINTER_WRAP_DO(p, object->subtype);
      POINTER_WRAP_DO(p, size);
      if (size > sizeof(object->data))
      {
         p->mode = POINTER_WRAP_MEASURE;
         size    = 0;
      }
      object->data_size = size;
      if (size)
         pointer_wrap_do(p, object->data, size);
      POINTER_WRAP_DO(p, object->misc_data);
      POINTER_WRAP_DO(p, object->owner_mask);
   }
   POINTER_WRAP_DO(p, iosc->console_signature);
   POINTER_WRAP_DO(p, iosc->ms_id);
   POINTER_WRAP_DO(p, iosc->ca_id);
   POINTER_WRAP_DO(p, iosc->console_key_id);
}

const uint8_t *iosc_common_key(bool is_devkit, unsigned index)
{
   if (index >= IOSC_NUM_COMMON_KEYS)
      return NULL;
   return iosc_common_keys[index ? 2 : is_devkit ? 1 : 0];
}

/* The object, when the process owns it; the root key is none */
static ios_return_code_t iosc_find(const iosc_t *iosc, uint32_t handle, uint32_t pid,
      const iosc_object_t **object)
{
   if (handle == IOSC_HANDLE_ROOT_KEY)
      return IOSC_EINVAL;
   if (handle >= IOSC_MAX_OBJECTS || !iosc->objects[handle].in_use
         || !(iosc->objects[handle].owner_mask & (1u << pid)))
      return IOSC_EACCES;
   *object = &iosc->objects[handle];
   return IPC_SUCCESS;
}

/* The same for one to change, which the ones there always are cannot be */
static ios_return_code_t iosc_find_writable(iosc_t *iosc, uint32_t handle, uint32_t pid,
      iosc_object_t **object)
{
   const iosc_object_t *found;
   if (handle <= IOSC_HANDLE_NEW_COMMON_KEY || iosc_find(iosc, handle, pid, &found) != IPC_SUCCESS)
      return IOSC_EACCES;
   *object = &iosc->objects[handle];
   return IPC_SUCCESS;
}

ios_return_code_t iosc_create_object(iosc_t *iosc, uint32_t *handle, uint8_t type,
      uint8_t subtype, uint32_t pid)
{
   uint32_t i;
   for (i = 0; i < IOSC_MAX_OBJECTS; i++)
   {
      iosc_object_t *const object = &iosc->objects[i];
      if (object->in_use)
         continue;
      object->in_use     = true;
      object->type       = type;
      object->subtype    = subtype;
      object->owner_mask = 1u << pid;
      *handle            = i;
      return IPC_SUCCESS;
   }
   return IOSC_FAIL_ALLOC;
}

ios_return_code_t iosc_delete_object(iosc_t *iosc, uint32_t handle, uint32_t pid)
{
   iosc_object_t *object;
   const ios_return_code_t ret = iosc_find_writable(iosc, handle, pid, &object);
   if (ret == IPC_SUCCESS)
   {
      object->in_use    = false;
      object->data_size = 0;
   }
   return ret;
}

ios_return_code_t iosc_set_owner(iosc_t *iosc, uint32_t handle, uint32_t owner, uint32_t pid)
{
   const iosc_object_t *object;
   const uint32_t own          = 1u << pid;
   const ios_return_code_t ret = iosc_find(iosc, handle, pid, &object);
   if (ret != IPC_SUCCESS)
      return ret;
   /* Only what nobody else owns yet */
   if (object->owner_mask != own)
      return IOSC_EACCES;
   iosc->objects[handle].owner_mask = (owner & ~7u) | own;
   return IPC_SUCCESS;
}

ios_return_code_t iosc_import_secret_key(iosc_t *iosc, uint32_t handle, const uint8_t *key,
      uint32_t pid)
{
   iosc_object_t *object;
   const ios_return_code_t ret = iosc_find_writable(iosc, handle, pid, &object);
   if (ret != IPC_SUCCESS)
      return ret;
   /* TODO: allow other secret key subtypes */
   if (object->type != IOSC_TYPE_SECRET_KEY || object->subtype != IOSC_SUBTYPE_AES128)
      return IOSC_INVALID_OBJTYPE;
   iosc_set_data(object, key, IOSC_AES128_KEY_SIZE);
   return IPC_SUCCESS;
}

ios_return_code_t iosc_import_encrypted_key(iosc_t *iosc, uint32_t handle,
      uint32_t decrypt_handle, uint8_t *iv, const uint8_t *encrypted_key, uint32_t pid)
{
   uint8_t key[IOSC_AES128_KEY_SIZE];
   const ios_return_code_t ret =
         iosc_decrypt(iosc, decrypt_handle, iv, encrypted_key, sizeof(key), key, pid);
   return ret == IPC_SUCCESS ? iosc_import_secret_key(iosc, handle, key, pid) : ret;
}

ios_return_code_t iosc_import_public_key(iosc_t *iosc, uint32_t handle, const uint8_t *key,
      const uint8_t *exponent, uint32_t pid)
{
   iosc_object_t *object;
   const ios_return_code_t ret = iosc_find_writable(iosc, handle, pid, &object);
   if (ret != IPC_SUCCESS)
      return ret;
   if (object->type != IOSC_TYPE_PUBLIC_KEY)
      return IOSC_INVALID_OBJTYPE;
   if (object->subtype == IOSC_SUBTYPE_RSA2048)
   {
      iosc_set_data(object, key, RSA2048_KEY_SIZE);
      memcpy(&object->misc_data, exponent, RSA_EXPONENT_SIZE);
   }
   else if (object->subtype == IOSC_SUBTYPE_ECC233)
      iosc_set_data(object, key, ECC_PUBLIC_KEY_SIZE);
   else
      return IOSC_INVALID_OBJTYPE;
   return IPC_SUCCESS;
}

ios_return_code_t iosc_import_certificate(iosc_t *iosc, const uint8_t *cert, uint32_t signer,
      uint32_t handle, uint32_t pid)
{
   iosc_object_t *object;
   uint8_t sha1[SHA1_SIZE];
   const size_t cert_size = es_cert_size(cert, (size_t)-1);
   size_t signature_size;
   size_t key_size;
   const uint8_t *signature;
   const uint8_t *key;
   uint8_t subtype;
   ios_return_code_t ret = iosc_find_writable(iosc, handle, pid, &object);

   if (ret != IPC_SUCCESS)
      return ret;
   if (object->type != IOSC_TYPE_PUBLIC_KEY)
      return IOSC_INVALID_OBJTYPE;

   if (!cert_size)
      return IOSC_INVALID_FORMAT;
   signature = es_signature_bytes(cert, &signature_size);
   es_signed_sha1(cert, cert_size, sha1);
   ret = iosc_verify(iosc, sha1, signer, signature, signature_size, pid);
   if (ret != IPC_SUCCESS)
      return ret;

   /* The key has to be of the kind there is room for */
   subtype = es_cert_public_key_type(cert) == ES_PUBLIC_KEY_RSA2048 ? IOSC_SUBTYPE_RSA2048
                                                                    : IOSC_SUBTYPE_ECC233;
   if (object->subtype != subtype)
      return IOSC_INVALID_FORMAT;
   key = es_cert_public_key(cert, &key_size);
   return iosc_import_public_key(iosc, handle, key, key + key_size - RSA_EXPONENT_SIZE, pid);
}

/* What there is to encrypt or decrypt with; IOSC_FAIL_INTERNAL for one no key was imported into */
static ios_return_code_t iosc_find_aes_key(const iosc_t *iosc, uint32_t handle, uint32_t pid,
      struct aes_ctx *ctx)
{
   const iosc_object_t *object;
   const ios_return_code_t ret = iosc_find(iosc, handle, pid, &object);
   if (ret != IPC_SUCCESS)
      return ret;
   if (object->type != IOSC_TYPE_SECRET_KEY || object->subtype != IOSC_SUBTYPE_AES128)
      return IOSC_INVALID_OBJTYPE;
   if (object->data_size != IOSC_AES128_KEY_SIZE
         || aes_init(ctx, object->data, IOSC_AES128_KEY_SIZE))
      return IOSC_FAIL_INTERNAL;
   return IPC_SUCCESS;
}

ios_return_code_t iosc_encrypt(const iosc_t *iosc, uint32_t handle, uint8_t *iv,
      const uint8_t *in, size_t size, uint8_t *out, uint32_t pid)
{
   struct aes_ctx ctx;
   const ios_return_code_t ret = iosc_find_aes_key(iosc, handle, pid, &ctx);
   if (ret == IPC_SUCCESS && size % AES_BLOCK_SIZE == 0)
      aes_cbc_encrypt(&ctx, iv, in, out, size);
   return ret;
}

ios_return_code_t iosc_decrypt(const iosc_t *iosc, uint32_t handle, uint8_t *iv,
      const uint8_t *in, size_t size, uint8_t *out, uint32_t pid)
{
   struct aes_ctx ctx;
   const ios_return_code_t ret = iosc_find_aes_key(iosc, handle, pid, &ctx);
   if (ret == IPC_SUCCESS && size % AES_BLOCK_SIZE == 0)
      aes_cbc_decrypt(&ctx, iv, in, out, size);
   return ret;
}

/* As the crypto functions take a public key: with a prefix for a point that is not compressed */
static void iosc_make_point(uint8_t *point, const uint8_t *public_key)
{
   point[0] = 0x04;
   memcpy(point + 1, public_key, ECC_PUBLIC_KEY_SIZE);
}

void iosc_decrypt_shared(const iosc_t *iosc, const uint8_t *public_key, uint8_t *iv,
      uint8_t *key)
{
   struct aes_ctx ctx;
   uint8_t point[B233_POINT_SIZE];
   uint8_t secret[ECC_NUMBER_SIZE];
   uint8_t sha1[SHA1_SIZE];

   /* The key is the hash of the X coordinate the two keys make, or of zeroes if they make none */
   iosc_make_point(point, public_key);
   if (b233_ecdh(iosc->objects[IOSC_HANDLE_CONSOLE_KEY].data, point, secret) != 0)
      memset(secret, 0, sizeof(secret));
   SHA1Digest(secret, sizeof(secret), sha1);
   if (!aes_init(&ctx, sha1, IOSC_AES128_KEY_SIZE))
      aes_cbc_decrypt(&ctx, iv, key, key, IOSC_AES128_KEY_SIZE);
}

/* Some signatures made for development consoles do not have the padding PKCS#1 wants. For those
 * it will do that they end with the hash. */
static bool iosc_ends_with_hash(const uint8_t *key, size_t size, const uint8_t *exponent,
      const uint8_t *signature, const uint8_t *sha1)
{
   /* Too large for the stack; only the emulation thread gets here */
   static bn_word n[BN_MAX_WORDS];
   static bn_word in[BN_MAX_WORDS];
   static bn_word r2[BN_MAX_WORDS];
   static bn_word out[BN_MAX_WORDS];
   static bn_word work[3 * BN_MAX_WORDS + BN_MONT_TMP_WORDS(BN_MAX_WORDS)];
   uint8_t result[RSA_ROOT_KEY_SIZE];
   bn_word e[1];
   const unsigned k = (unsigned)(size / BN_WORD_BYTES);

   bn_from_be(n, k, key, size);
   bn_from_be(in, k, signature, size);
   bn_from_be(e, 1, exponent, RSA_EXPONENT_SIZE);
   if (!(n[0] & 1) || bn_cmp(in, n, k) >= 0)
      return false;
   bn_mont_r2(r2, n, k);
   bn_mod_exp(out, in, e, 1, n, r2, bn_mont_n0(n), k, work);
   bn_to_be(result, size, out, k);
   return !memcmp(result + size - SHA1_SIZE, sha1, SHA1_SIZE);
}

static ios_return_code_t iosc_verify_rsa(const iosc_t *iosc, const uint8_t *key, size_t size,
      const uint8_t *exponent, const uint8_t *sha1, const uint8_t *signature,
      size_t signature_size)
{
   if (signature_size == size
         && (!rsa_pkcs1_verify(key, size, exponent, RSA_EXPONENT_SIZE, RSA_HASH_SHA1, sha1,
                  SHA1_SIZE, signature, signature_size)
             || (iosc->is_devkit && iosc_ends_with_hash(key, size, exponent, signature, sha1))))
      return IPC_SUCCESS;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS, __FILE__, __LINE__,
         "An RSA signature is not the signer's");
   return IOSC_FAIL_CHECKVALUE;
}

ios_return_code_t iosc_verify(const iosc_t *iosc, const uint8_t *sha1, uint32_t signer,
      const uint8_t *signature, size_t signature_size, uint32_t pid)
{
   const iosc_object_t *object;
   ios_return_code_t ret;

   if (signer == IOSC_HANDLE_ROOT_KEY)
      return iosc_verify_rsa(iosc, iosc->is_devkit ? iosc_devkit_root_key : iosc_retail_root_key,
            RSA_ROOT_KEY_SIZE, iosc_root_exponent, sha1, signature, signature_size);

   ret = iosc_find(iosc, signer, pid, &object);
   if (ret != IPC_SUCCESS)
      return ret;
   /* TODO: add support for keypair entries */
   if (object->type != IOSC_TYPE_PUBLIC_KEY)
      return IOSC_INVALID_OBJTYPE;
   /* Without a key yet it can have signed nothing */
   if (object->subtype == IOSC_SUBTYPE_RSA2048)
      return object->data_size != RSA2048_KEY_SIZE ? IOSC_FAIL_CHECKVALUE
         : iosc_verify_rsa(iosc, object->data, object->data_size,
               (const uint8_t*)&object->misc_data, sha1, signature, signature_size);
   if (object->subtype == IOSC_SUBTYPE_ECC233)
   {
      uint8_t point[B233_POINT_SIZE];
      if (object->data_size != ECC_PUBLIC_KEY_SIZE || signature_size != IOSC_ECC_SIGNATURE_SIZE)
         return IOSC_FAIL_CHECKVALUE;
      iosc_make_point(point, object->data);
      return b233_ecdsa_verify(point, sha1, SHA1_SIZE, signature, signature + ECC_NUMBER_SIZE)
         ? IOSC_FAIL_CHECKVALUE : IPC_SUCCESS;
   }
   return IOSC_INVALID_OBJTYPE;
}

uint32_t iosc_device_id(const iosc_t *iosc)
{
   return iosc->objects[IOSC_HANDLE_CONSOLE_ID].misc_data;
}

bool iosc_has_default_id(const iosc_t *iosc)
{
   return iosc_device_id(iosc) == DEFAULT_DEVICE_ID;
}

/* A signature that cannot be made is all zeroes */
static void iosc_make_signature(const uint8_t *private_key, const uint8_t *data, size_t size,
      uint8_t *signature)
{
   uint8_t sha1[SHA1_SIZE];
   SHA1Digest(data, size, sha1);
   if (b233_ecdsa_sign(private_key, sha1, sizeof(sha1), signature, signature + ECC_NUMBER_SIZE))
      memset(signature, 0, IOSC_ECC_SIGNATURE_SIZE);
}

/* A certificate of a private key's public one, still without a signature.
 *
 * Based off of twintig http://git.infradead.org/?p=users/segher/wii.git
 * Copyright 2007,2008  Segher Boessenkool  <segher@kernel.crashing.org>
 * Licensed under the terms of the GNU GPL, version 2
 * http://www.gnu.org/licenses/old-licenses/gpl-2.0.txt */
static void iosc_make_cert(es_cert_ecc_t *cert, const uint8_t *private_key, uint32_t key_id)
{
   uint8_t point[B233_POINT_SIZE];
   memset(cert, 0, sizeof(*cert));
   cert->signature.type         = common_swap32(ES_SIGNATURE_ECC);
   cert->header.public_key_type = common_swap32(ES_PUBLIC_KEY_ECC);
   cert->header.id              = common_swap32(key_id);
   if (!b233_keygen(private_key, point))
      memcpy(cert->public_key, point + 1, sizeof(cert->public_key));
}

void iosc_device_certificate(const iosc_t *iosc, uint8_t *cert)
{
   es_cert_ecc_t made;
   iosc_make_cert(&made, iosc->objects[IOSC_HANDLE_CONSOLE_KEY].data, iosc->console_key_id);
   snprintf(made.header.name, sizeof(made.header.name), "NG%08x",
         (unsigned)iosc_device_id(iosc));
   snprintf(made.signature.issuer, sizeof(made.signature.issuer), "Root-CA%08x-MS%08x",
         (unsigned)iosc->ca_id, (unsigned)iosc->ms_id);
   memcpy(made.signature.sig, iosc->console_signature, sizeof(made.signature.sig));
   memcpy(cert, &made, sizeof(made));
}

void iosc_sign(const iosc_t *iosc, uint8_t *signature, uint8_t *cert, uint64_t title_id,
      const uint8_t *data, size_t size)
{
   /* It should be random, but it is this for the sake of determinism */
   static const uint8_t title_key[ECC_NUMBER_SIZE] =
   {
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1
   };
   const size_t issuer = offsetof(es_cert_ecc_t, signature) + offsetof(es_signature_ecc_t, issuer);
   es_cert_ecc_t made;

   iosc_make_cert(&made, title_key, 0);
   snprintf(made.header.name, sizeof(made.header.name), "AP%08x%08x",
         (unsigned)(title_id >> 32), (unsigned)(title_id & 0xffffffffu));
   snprintf(made.signature.issuer, sizeof(made.signature.issuer), "Root-CA%08x-MS%08x-NG%08x",
         (unsigned)iosc->ca_id, (unsigned)iosc->ms_id, (unsigned)iosc_device_id(iosc));
   iosc_make_signature(iosc->objects[IOSC_HANDLE_CONSOLE_KEY].data,
         (const uint8_t*)&made + issuer, sizeof(made) - issuer, made.signature.sig);
   memcpy(cert, &made, sizeof(made));

   iosc_make_signature(title_key, data, size, signature);
}
