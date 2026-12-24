// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/IOSC.h"

#include <cinttypes>
#include <cstddef>
#include <cstring>
#include <retro_miscellaneous.h>
#include <utility>

#include <cstdio>

#include <crypto/crypto.h>
#include <crypto/pk.h>

#include <lrc_hash.h>

#include "Common/Assert.h"
#include "Common/FileUtil.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/Formats.h"

namespace
{
#pragma pack(push, 1)
/*
 * Structs for keys.bin taken from:
 *
 * mini - a Free Software replacement for the Nintendo/BroadOn IOS.
 * crypto hardware support
 *
 * Copyright (C) 2008, 2009 Haxx Enterprises <bushing@gmail.com>
 * Copyright (C) 2008, 2009 Sven Peter <svenpeter@gmail.com>
 * Copyright (C) 2008, 2009 Hector Martin "marcan" <marcan@marcansoft.com>
 *
 * # This code is licensed to you under the terms of the GNU GPL, version 2;
 * # see file COPYING or http://www.gnu.org/licenses/old-licenses/gpl-2.0.txt
 */
struct BootMiiKeyDump
{
  char creator[256];
  u8 boot1_hash[20];              // 0x100
  u8 common_key[16];              // 0x114
  u32 ng_id;                      // 0x124
  union
  {
    struct
    {
      u8 ng_priv[0x1e];  // 0x128
      u8 pad1[0x12];
    };
    struct
    {
      u8 pad2[0x1c];
      u8 nand_hmac[0x14];  // 0x144
    };
  };
  u8 nand_key[16];                  // 0x158
  u8 backup_key[16];                // 0x168
  u32 unk1;                         // 0x178
  u32 unk2;                         // 0x17C
  u8 eeprom_pad[0x80];              // 0x180

  u32 ms_id;                     // 0x200
  u32 ca_id;                     // 0x204
  u32 ng_key_id;                 // 0x208
  u8 ng_sig[60];                 // 0x20c
  struct Counter
  {
    u8 boot2version;
    u8 unknown1;
    u8 unknown2;
    u8 pad;
    u32 update_tag;
    u16 checksum;
  };
  Counter counters[2];  // 0x248
  u8 fill[0x18];        // 0x25c
  u8 korean_key[16];    // 0x274
  u8 pad3[0x74];        // 0x284
  u16 prng_seed[2];     // 0x2F8
  u8 pad4[4];           // 0x2FC
  u8 crack_pad[0x100];  // 0x300
};
static_assert(sizeof(BootMiiKeyDump) == 0x400, "Wrong size");
#pragma pack(pop)
}  // end of anonymous namespace

namespace IOS::HLE
{
constexpr u8 ROOT_PUBLIC_KEY[512] = {
    0xF8, 0x24, 0x6C, 0x58, 0xBA, 0xE7, 0x50, 0x03, 0x01, 0xFB, 0xB7, 0xC2, 0xEB, 0xE0, 0x01, 0x05,
    0x71, 0xDA, 0x92, 0x23, 0x78, 0xF0, 0x51, 0x4E, 0xC0, 0x03, 0x1D, 0xD0, 0xD2, 0x1E, 0xD3, 0xD0,
    0x7E, 0xFC, 0x85, 0x20, 0x69, 0xB5, 0xDE, 0x9B, 0xB9, 0x51, 0xA8, 0xBC, 0x90, 0xA2, 0x44, 0x92,
    0x6D, 0x37, 0x92, 0x95, 0xAE, 0x94, 0x36, 0xAA, 0xA6, 0xA3, 0x02, 0x51, 0x0C, 0x7B, 0x1D, 0xED,
    0xD5, 0xFB, 0x20, 0x86, 0x9D, 0x7F, 0x30, 0x16, 0xF6, 0xBE, 0x65, 0xD3, 0x83, 0xA1, 0x6D, 0xB3,
    0x32, 0x1B, 0x95, 0x35, 0x18, 0x90, 0xB1, 0x70, 0x02, 0x93, 0x7E, 0xE1, 0x93, 0xF5, 0x7E, 0x99,
    0xA2, 0x47, 0x4E, 0x9D, 0x38, 0x24, 0xC7, 0xAE, 0xE3, 0x85, 0x41, 0xF5, 0x67, 0xE7, 0x51, 0x8C,
    0x7A, 0x0E, 0x38, 0xE7, 0xEB, 0xAF, 0x41, 0x19, 0x1B, 0xCF, 0xF1, 0x7B, 0x42, 0xA6, 0xB4, 0xED,
    0xE6, 0xCE, 0x8D, 0xE7, 0x31, 0x8F, 0x7F, 0x52, 0x04, 0xB3, 0x99, 0x0E, 0x22, 0x67, 0x45, 0xAF,
    0xD4, 0x85, 0xB2, 0x44, 0x93, 0x00, 0x8B, 0x08, 0xC7, 0xF6, 0xB7, 0xE5, 0x6B, 0x02, 0xB3, 0xE8,
    0xFE, 0x0C, 0x9D, 0x85, 0x9C, 0xB8, 0xB6, 0x82, 0x23, 0xB8, 0xAB, 0x27, 0xEE, 0x5F, 0x65, 0x38,
    0x07, 0x8B, 0x2D, 0xB9, 0x1E, 0x2A, 0x15, 0x3E, 0x85, 0x81, 0x80, 0x72, 0xA2, 0x3B, 0x6D, 0xD9,
    0x32, 0x81, 0x05, 0x4F, 0x6F, 0xB0, 0xF6, 0xF5, 0xAD, 0x28, 0x3E, 0xCA, 0x0B, 0x7A, 0xF3, 0x54,
    0x55, 0xE0, 0x3D, 0xA7, 0xB6, 0x83, 0x26, 0xF3, 0xEC, 0x83, 0x4A, 0xF3, 0x14, 0x04, 0x8A, 0xC6,
    0xDF, 0x20, 0xD2, 0x85, 0x08, 0x67, 0x3C, 0xAB, 0x62, 0xA2, 0xC7, 0xBC, 0x13, 0x1A, 0x53, 0x3E,
    0x0B, 0x66, 0x80, 0x6B, 0x1C, 0x30, 0x66, 0x4B, 0x37, 0x23, 0x31, 0xBD, 0xC4, 0xB0, 0xCA, 0xD8,
    0xD1, 0x1E, 0xE7, 0xBB, 0xD9, 0x28, 0x55, 0x48, 0xAA, 0xEC, 0x1F, 0x66, 0xE8, 0x21, 0xB3, 0xC8,
    0xA0, 0x47, 0x69, 0x00, 0xC5, 0xE6, 0x88, 0xE8, 0x0C, 0xCE, 0x3C, 0x61, 0xD6, 0x9C, 0xBB, 0xA1,
    0x37, 0xC6, 0x60, 0x4F, 0x7A, 0x72, 0xDD, 0x8C, 0x7B, 0x3E, 0x3D, 0x51, 0x29, 0x0D, 0xAA, 0x6A,
    0x59, 0x7B, 0x08, 0x1F, 0x9D, 0x36, 0x33, 0xA3, 0x46, 0x7A, 0x35, 0x61, 0x09, 0xAC, 0xA7, 0xDD,
    0x7D, 0x2E, 0x2F, 0xB2, 0xC1, 0xAE, 0xB8, 0xE2, 0x0F, 0x48, 0x92, 0xD8, 0xB9, 0xF8, 0xB4, 0x6F,
    0x4E, 0x3C, 0x11, 0xF4, 0xF4, 0x7D, 0x8B, 0x75, 0x7D, 0xFE, 0xFE, 0xA3, 0x89, 0x9C, 0x33, 0x59,
    0x5C, 0x5E, 0xFD, 0xEB, 0xCB, 0xAB, 0xE8, 0x41, 0x3E, 0x3A, 0x9A, 0x80, 0x3C, 0x69, 0x35, 0x6E,
    0xB2, 0xB2, 0xAD, 0x5C, 0xC4, 0xC8, 0x58, 0x45, 0x5E, 0xF5, 0xF7, 0xB3, 0x06, 0x44, 0xB4, 0x7C,
    0x64, 0x06, 0x8C, 0xDF, 0x80, 0x9F, 0x76, 0x02, 0x5A, 0x2D, 0xB4, 0x46, 0xE0, 0x3D, 0x7C, 0xF6,
    0x2F, 0x34, 0xE7, 0x02, 0x45, 0x7B, 0x02, 0xA4, 0xCF, 0x5D, 0x9D, 0xD5, 0x3C, 0xA5, 0x3A, 0x7C,
    0xA6, 0x29, 0x78, 0x8C, 0x67, 0xCA, 0x08, 0xBF, 0xEC, 0xCA, 0x43, 0xA9, 0x57, 0xAD, 0x16, 0xC9,
    0x4E, 0x1C, 0xD8, 0x75, 0xCA, 0x10, 0x7D, 0xCE, 0x7E, 0x01, 0x18, 0xF0, 0xDF, 0x6B, 0xFE, 0xE5,
    0x1D, 0xDB, 0xD9, 0x91, 0xC2, 0x6E, 0x60, 0xCD, 0x48, 0x58, 0xAA, 0x59, 0x2C, 0x82, 0x00, 0x75,
    0xF2, 0x9F, 0x52, 0x6C, 0x91, 0x7C, 0x6F, 0xE5, 0x40, 0x3E, 0xA7, 0xD4, 0xA5, 0x0C, 0xEC, 0x3B,
    0x73, 0x84, 0xDE, 0x88, 0x6E, 0x82, 0xD2, 0xEB, 0x4D, 0x4E, 0x42, 0xB5, 0xF2, 0xB1, 0x49, 0xA8,
    0x1E, 0xA7, 0xCE, 0x71, 0x44, 0xDC, 0x29, 0x94, 0xCF, 0xC4, 0x4E, 0x1F, 0x91, 0xCB, 0xD4, 0x95};

constexpr u8 ROOT_PUBLIC_KEY_DEV[512] = {
    0xD0, 0x1F, 0xE1, 0x00, 0xD4, 0x35, 0x56, 0xB2, 0x4B, 0x56, 0xDA, 0xE9, 0x71, 0xB5, 0xA5, 0xD3,
    0x84, 0xB9, 0x30, 0x03, 0xBE, 0x1B, 0xBF, 0x28, 0xA2, 0x30, 0x5B, 0x06, 0x06, 0x45, 0x46, 0x7D,
    0x5B, 0x02, 0x51, 0xD2, 0x56, 0x1A, 0x27, 0x4F, 0x9E, 0x9F, 0x9C, 0xEC, 0x64, 0x61, 0x50, 0xAB,
    0x3D, 0x2A, 0xE3, 0x36, 0x68, 0x66, 0xAC, 0xA4, 0xBA, 0xE8, 0x1A, 0xE3, 0xD7, 0x9A, 0xA6, 0xB0,
    0x4A, 0x8B, 0xCB, 0xA7, 0xE6, 0xFB, 0x64, 0x89, 0x45, 0xEB, 0xDF, 0xDB, 0x85, 0xBA, 0x09, 0x1F,
    0xD7, 0xD1, 0x14, 0xB5, 0xA3, 0xA7, 0x80, 0xE3, 0xA2, 0x2E, 0x6E, 0xCD, 0x87, 0xB5, 0xA4, 0xC6,
    0xF9, 0x10, 0xE4, 0x03, 0x22, 0x08, 0x81, 0x4B, 0x0C, 0xEE, 0xA1, 0xA1, 0x7D, 0xF7, 0x39, 0x69,
    0x5F, 0x61, 0x7E, 0xF6, 0x35, 0x28, 0xDB, 0x94, 0x96, 0x37, 0xA0, 0x56, 0x03, 0x7F, 0x7B, 0x32,
    0x41, 0x38, 0x95, 0xC0, 0xA8, 0xF1, 0x98, 0x2E, 0x15, 0x65, 0xE3, 0x8E, 0xED, 0xC2, 0x2E, 0x59,
    0x0E, 0xE2, 0x67, 0x7B, 0x86, 0x09, 0xF4, 0x8C, 0x2E, 0x30, 0x3F, 0xBC, 0x40, 0x5C, 0xAC, 0x18,
    0x04, 0x2F, 0x82, 0x20, 0x84, 0xE4, 0x93, 0x68, 0x03, 0xDA, 0x7F, 0x41, 0x34, 0x92, 0x48, 0x56,
    0x2B, 0x8E, 0xE1, 0x2F, 0x78, 0xF8, 0x03, 0x24, 0x63, 0x30, 0xBC, 0x7B, 0xE7, 0xEE, 0x72, 0x4A,
    0xF4, 0x58, 0xA4, 0x72, 0xE7, 0xAB, 0x46, 0xA1, 0xA7, 0xC1, 0x0C, 0x2F, 0x18, 0xFA, 0x07, 0xC3,
    0xDD, 0xD8, 0x98, 0x06, 0xA1, 0x1C, 0x9C, 0xC1, 0x30, 0xB2, 0x47, 0xA3, 0x3C, 0x8D, 0x47, 0xDE,
    0x67, 0xF2, 0x9E, 0x55, 0x77, 0xB1, 0x1C, 0x43, 0x49, 0x3D, 0x5B, 0xBA, 0x76, 0x34, 0xA7, 0xE4,
    0xE7, 0x15, 0x31, 0xB7, 0xDF, 0x59, 0x81, 0xFE, 0x24, 0xA1, 0x14, 0x55, 0x4C, 0xBD, 0x8F, 0x00,
    0x5C, 0xE1, 0xDB, 0x35, 0x08, 0x5C, 0xCF, 0xC7, 0x78, 0x06, 0xB6, 0xDE, 0x25, 0x40, 0x68, 0xA2,
    0x6C, 0xB5, 0x49, 0x2D, 0x45, 0x80, 0x43, 0x8F, 0xE1, 0xE5, 0xA9, 0xED, 0x75, 0xC5, 0xED, 0x45,
    0x1D, 0xCE, 0x78, 0x94, 0x39, 0xCC, 0xC3, 0xBA, 0x28, 0xA2, 0x31, 0x2A, 0x1B, 0x87, 0x19, 0xEF,
    0x0F, 0x73, 0xB7, 0x13, 0x95, 0x0C, 0x02, 0x59, 0x1A, 0x74, 0x62, 0xA6, 0x07, 0xF3, 0x7C, 0x0A,
    0xA7, 0xA1, 0x8F, 0xA9, 0x43, 0xA3, 0x6D, 0x75, 0x2A, 0x5F, 0x41, 0x92, 0xF0, 0x13, 0x61, 0x00,
    0xAA, 0x9C, 0xB4, 0x1B, 0xBE, 0x14, 0xBE, 0xB1, 0xF9, 0xFC, 0x69, 0x2F, 0xDF, 0xA0, 0x94, 0x46,
    0xDE, 0x5A, 0x9D, 0xDE, 0x2C, 0xA5, 0xF6, 0x8C, 0x1C, 0x0C, 0x21, 0x42, 0x92, 0x87, 0xCB, 0x2D,
    0xAA, 0xA3, 0xD2, 0x63, 0x75, 0x2F, 0x73, 0xE0, 0x9F, 0xAF, 0x44, 0x79, 0xD2, 0x81, 0x74, 0x29,
    0xF6, 0x98, 0x00, 0xAF, 0xDE, 0x6B, 0x59, 0x2D, 0xC1, 0x98, 0x82, 0xBD, 0xF5, 0x81, 0xCC, 0xAB,
    0xF2, 0xCB, 0x91, 0x02, 0x9E, 0xF3, 0x5C, 0x4C, 0xFD, 0xBB, 0xFF, 0x49, 0xC1, 0xFA, 0x1B, 0x2F,
    0xE3, 0x1D, 0xE7, 0xA5, 0x60, 0xEC, 0xB4, 0x7E, 0xBC, 0xFE, 0x32, 0x42, 0x5B, 0x95, 0x6F, 0x81,
    0xB6, 0x99, 0x17, 0x48, 0x7E, 0x3B, 0x78, 0x91, 0x51, 0xDB, 0x2E, 0x78, 0xB1, 0xFD, 0x2E, 0xBE,
    0x7E, 0x62, 0x6B, 0x3E, 0xA1, 0x65, 0xB4, 0xFB, 0x00, 0xCC, 0xB7, 0x51, 0xAF, 0x50, 0x73, 0x29,
    0xC4, 0xA3, 0x93, 0x9E, 0xA6, 0xDD, 0x9C, 0x50, 0xA0, 0xE7, 0x38, 0x6B, 0x01, 0x45, 0x79, 0x6B,
    0x41, 0xAF, 0x61, 0xF7, 0x85, 0x55, 0x94, 0x4F, 0x3B, 0xC2, 0x2D, 0xC3, 0xBD, 0x0D, 0x00, 0xF8,
    0x79, 0x8A, 0x42, 0xB1, 0xAA, 0xA0, 0x83, 0x20, 0x65, 0x9A, 0xC7, 0x39, 0x5A, 0xB4, 0xF3, 0x29};

constexpr u32 DEFAULT_DEVICE_ID = 0x0403AC68;
constexpr u32 DEFAULT_KEY_ID = 0x6AAB8C59;

constexpr u8 DEFAULT_PRIVATE_KEY[30] = {
    0x00, 0xAB, 0xEE, 0xC1, 0xDD, 0xB4, 0xA6, 0x16, 0x6B, 0x70, 0xFD, 0x7E, 0x56, 0x67, 0x70,
    0x57, 0x55, 0x27, 0x38, 0xA3, 0x26, 0xC5, 0x46, 0x16, 0xF7, 0x62, 0xC9, 0xED, 0x73, 0xF2,
};

// clang-format off
constexpr u8 DEFAULT_SIGNATURE[60] = {
    // R
    0x00, 0xD8, 0x81, 0x63, 0xB2, 0x00, 0x6B, 0x0B, 0x54, 0x82, 0x88, 0x63, 0x81, 0x1C, 0x00, 0x71,
    0x12, 0xED, 0xB7, 0xFD, 0x21, 0xAB, 0x0E, 0x50, 0x0E, 0x1F, 0xBF, 0x78, 0xAD, 0x37,
    // S
    0x00, 0x71, 0x8D, 0x82, 0x41, 0xEE, 0x45, 0x11, 0xC7, 0x3B, 0xAC, 0x08, 0xB6, 0x83, 0xDC, 0x05,
    0xB8, 0xA8, 0x90, 0x1F, 0xA8, 0x2A, 0x0E, 0x4E, 0x76, 0xEF, 0x44, 0x72, 0x99, 0xF8,
};
// clang-format on

static size_t GetSizeForType(IOSC::ObjectType type, IOSC::ObjectSubType subtype)
{
  switch (type)
  {
  case IOSC::TYPE_SECRET_KEY:
    switch (subtype)
    {
    case IOSC::ObjectSubType::AES128:
      return 16;
    case IOSC::ObjectSubType::MAC:
      return 20;
    case IOSC::ObjectSubType::ECC233:
      return 30;
    default:
      return 0;
    }
  case IOSC::TYPE_PUBLIC_KEY:
    switch (subtype)
    {
    case IOSC::ObjectSubType::RSA2048:
      return 256;
    case IOSC::ObjectSubType::RSA4096:
      return 512;
    case IOSC::ObjectSubType::ECC233:
      return 60;
    default:
      return 0;
    }
  default:
    // data objects have no fixed size
    return 0;
  }
}

IOSC::IOSC(ConsoleType console_type) : m_console_type(console_type)
{
  LoadDefaultEntries();
  LoadEntries();
}

IOSC::~IOSC() = default;

ReturnCode IOSC::CreateObject(Handle* handle, ObjectType type, ObjectSubType subtype, u32 pid)
{
  auto iterator = FindFreeEntry();
  if (iterator == (m_key_entries + ARRAY_SIZE(m_key_entries)))
    return IOSC_FAIL_ALLOC;

  iterator->in_use = true;
  iterator->type = type;
  iterator->subtype = subtype;
  iterator->owner_mask = 1 << pid;

  *handle = GetHandleFromIterator(iterator);
  return IPC_SUCCESS;
}

ReturnCode IOSC::DeleteObject(Handle handle, u32 pid)
{
  if (IsDefaultHandle(handle) || !HasOwnership(handle, pid))
    return IOSC_EACCES;

  KeyEntry* entry = FindEntry(handle);
  if (!entry)
    return IOSC_EINVAL;
  entry->in_use = false;
  entry->data_size = 0;
  return IPC_SUCCESS;
}

constexpr size_t AES128_KEY_SIZE = 0x10;
ReturnCode IOSC::ImportSecretKey(Handle dest_handle, Handle decrypt_handle, u8* iv,
                                 const u8* encrypted_key, u32 pid)
{
  u8 decrypted_key[AES128_KEY_SIZE];
  const ReturnCode ret =
      Decrypt(decrypt_handle, iv, encrypted_key, AES128_KEY_SIZE, decrypted_key, pid);
  if (ret != IPC_SUCCESS)
    return ret;

  return ImportSecretKey(dest_handle, decrypted_key, pid);
}

ReturnCode IOSC::ImportSecretKey(Handle dest_handle, const u8* decrypted_key, u32 pid)
{
  if (!HasOwnership(dest_handle, pid) || IsDefaultHandle(dest_handle))
    return IOSC_EACCES;

  KeyEntry* dest_entry = FindEntry(dest_handle);
  if (!dest_entry)
    return IOSC_EINVAL;

  // TODO: allow other secret key subtypes
  if (dest_entry->type != TYPE_SECRET_KEY || dest_entry->subtype != ObjectSubType::AES128)
    return IOSC_INVALID_OBJTYPE;

  dest_entry->SetData(decrypted_key, AES128_KEY_SIZE);
  return IPC_SUCCESS;
}

ReturnCode IOSC::ImportPublicKey(Handle dest_handle, const u8* public_key,
                                 const u8* public_key_exponent, u32 pid)
{
  if (!HasOwnership(dest_handle, pid) || IsDefaultHandle(dest_handle))
    return IOSC_EACCES;

  KeyEntry* dest_entry = FindEntry(dest_handle);
  if (!dest_entry)
    return IOSC_EINVAL;

  if (dest_entry->type != TYPE_PUBLIC_KEY)
    return IOSC_INVALID_OBJTYPE;

  const size_t size = GetSizeForType(dest_entry->type, dest_entry->subtype);
  if (size == 0)
    return IOSC_INVALID_OBJTYPE;

  dest_entry->SetData(public_key, size);

  if (dest_entry->subtype == ObjectSubType::RSA2048 ||
      dest_entry->subtype == ObjectSubType::RSA4096)
  {
    ASSERT(public_key_exponent);
    std::memcpy(&dest_entry->misc_data, public_key_exponent, 4);
  }
  return IPC_SUCCESS;
}

ReturnCode IOSC::ComputeSharedKey(Handle dest_handle, Handle private_handle, Handle public_handle,
                                  u32 pid)
{
  if (!HasOwnership(dest_handle, pid) || !HasOwnership(private_handle, pid) ||
      !HasOwnership(public_handle, pid) || IsDefaultHandle(dest_handle))
  {
    return IOSC_EACCES;
  }

  KeyEntry* dest_entry = FindEntry(dest_handle);
  const KeyEntry* private_entry = FindEntry(private_handle);
  const KeyEntry* public_entry = FindEntry(public_handle);
  if (!dest_entry || !private_entry || !public_entry)
    return IOSC_EINVAL;
  if (dest_entry->type != TYPE_SECRET_KEY || dest_entry->subtype != ObjectSubType::AES128 ||
      private_entry->type != TYPE_SECRET_KEY || private_entry->subtype != ObjectSubType::ECC233 ||
      public_entry->type != TYPE_PUBLIC_KEY || public_entry->subtype != ObjectSubType::ECC233)
  {
    return IOSC_INVALID_OBJTYPE;
  }

  // Calculate the ECC shared secret: its X coordinate, all zero if the keys do not make one. The
  // public key is the point without its uncompressed-point prefix.
  u8 point[B233_POINT_SIZE];
  u8 shared_secret[30];
  point[0] = 0x04;
  std::memcpy(point + 1, public_entry->data, B233_POINT_SIZE - 1);
  if (b233_ecdh(private_entry->data, point, shared_secret) != 0)
    std::memset(shared_secret, 0, sizeof(shared_secret));

  u8 sha1[20];
  SHA1Digest(shared_secret, sizeof(shared_secret), sha1);

  dest_entry->SetData(sha1, AES128_KEY_SIZE);
  return IPC_SUCCESS;
}

ReturnCode IOSC::DecryptEncrypt(bool encrypt, Handle key_handle, u8* iv, const u8* input,
                                size_t size, u8* output, u32 pid) const
{
  if (!HasOwnership(key_handle, pid))
    return IOSC_EACCES;

  const KeyEntry* entry = FindEntry(key_handle);
  if (!entry)
    return IOSC_EINVAL;
  if (entry->type != TYPE_SECRET_KEY || entry->subtype != ObjectSubType::AES128)
    return IOSC_INVALID_OBJTYPE;

  if (entry->data_size != AES128_KEY_SIZE)
    return IOSC_FAIL_INTERNAL;

  // whole blocks only: a ragged size leaves output and iv as they were
  struct aes_ctx ctx;
  if (aes_init(&ctx, entry->data, 16) || size % AES_BLOCK_SIZE)
    return IPC_SUCCESS;
  if (encrypt)
    aes_cbc_encrypt(&ctx, iv, input, output, size);
  else
    aes_cbc_decrypt(&ctx, iv, input, output, size);
  return IPC_SUCCESS;
}

ReturnCode IOSC::Encrypt(Handle key_handle, u8* iv, const u8* input, size_t size, u8* output,
                         u32 pid) const
{
  return DecryptEncrypt(true, key_handle, iv, input, size, output, pid);
}

ReturnCode IOSC::Decrypt(Handle key_handle, u8* iv, const u8* input, size_t size, u8* output,
                         u32 pid) const
{
  return DecryptEncrypt(false, key_handle, iv, input, size, output, pid);
}

// The working storage for one public-key operation, emulation thread only.
static struct
{
  bn_word n[BN_MAX_WORDS];
  bn_word sig[BN_MAX_WORDS];
  bn_word r2[BN_MAX_WORDS];
  bn_word out[BN_MAX_WORDS];
  bn_word work[3 * BN_MAX_WORDS + BN_MONT_TMP_WORDS(BN_MAX_WORDS)];
} s_rsa;

// out = sig^e mod n, all big endian and n_size long; n_size is 0x100 or 0x200.
static bool RSAPublic(const u8* n, size_t n_size, const u8* e, const u8* sig, u8* out)
{
  const unsigned k = static_cast<unsigned>(n_size / BN_WORD_BYTES);
  bn_word exponent[1];
  bn_from_be(s_rsa.n, k, n, n_size);
  bn_from_be(s_rsa.sig, k, sig, n_size);
  bn_from_be(exponent, 1, e, 4);
  if (!(s_rsa.n[0] & 1) || bn_cmp(s_rsa.sig, s_rsa.n, k) >= 0)
    return false;
  const bn_word n0 = bn_mont_n0(s_rsa.n);
  bn_mont_r2(s_rsa.r2, s_rsa.n, k);
  bn_mod_exp(s_rsa.out, s_rsa.sig, exponent, 1, s_rsa.n, s_rsa.r2, n0, k, s_rsa.work);
  bn_to_be(out, n_size, s_rsa.out, k);
  return true;
}

ReturnCode IOSC::VerifyPublicKeySign(const u8* sha1, Handle signer_handle, const u8* signature,
                                     size_t signature_size, u32 pid) const
{
  if (!HasOwnership(signer_handle, pid))
    return IOSC_EACCES;

  const KeyEntry* entry = FindEntry(signer_handle, SearchMode::IncludeRootKey);
  if (!entry)
    return IOSC_EINVAL;

  // TODO: add support for keypair entries.
  if (entry->type != TYPE_PUBLIC_KEY)
    return IOSC_INVALID_OBJTYPE;

  switch (entry->subtype)
  {
  case ObjectSubType::RSA2048:
  case ObjectSubType::RSA4096:
  {
    const size_t expected_key_size = entry->subtype == ObjectSubType::RSA2048 ? 0x100 : 0x200;
    ASSERT(entry->data_size == expected_key_size);
    ASSERT(signature_size == expected_key_size);

    const u8* const exponent = reinterpret_cast<const u8*>(&entry->misc_data);
    int ret = rsa_pkcs1_verify(entry->data, entry->data_size, exponent, 4, RSA_HASH_SHA1, sha1, 20,
                               signature, signature_size);
    if (ret != 0 && m_console_type == ConsoleType::RVT)
    {
      // Some dev signatures do not have proper PKCS#1 padding. Just powmod and check it ends with
      // digest.
      u8 result[0x200];
      if (RSAPublic(entry->data, entry->data_size, exponent, signature, result) &&
          memcmp(&result[signature_size - 20], sha1, 20) == 0)
      {
        ret = 0;
      }
    }

    if (ret != 0)
    {
      WARN_LOG(IOS, "VerifyPublicKeySign: RSA verification failed (error %d)", ret);
      return IOSC_FAIL_CHECKVALUE;
    }

    return IPC_SUCCESS;
  }
  case ObjectSubType::ECC233:
  {
    ASSERT(entry->data_size == sizeof(es_cert_ecc_t::public_key));

    u8 point[B233_POINT_SIZE];
    point[0] = 0x04;
    std::memcpy(point + 1, entry->data, B233_POINT_SIZE - 1);
    const bool ok = b233_ecdsa_verify(point, sha1, 20, signature, signature + 30) == 0;
    return ok ? IPC_SUCCESS : IOSC_FAIL_CHECKVALUE;
  }
  default:
    return IOSC_INVALID_OBJTYPE;
  }
}

ReturnCode IOSC::ImportCertificate(const u8* cert, Handle signer_handle, Handle dest_handle,
                                   u32 pid)
{
  if (!HasOwnership(signer_handle, pid) || !HasOwnership(dest_handle, pid))
    return IOSC_EACCES;

  const KeyEntry* signer_entry = FindEntry(signer_handle, SearchMode::IncludeRootKey);
  const KeyEntry* dest_entry = FindEntry(dest_handle, SearchMode::IncludeRootKey);
  if (!signer_entry || !dest_entry)
    return IOSC_EINVAL;

  if (signer_entry->type != TYPE_PUBLIC_KEY || dest_entry->type != TYPE_PUBLIC_KEY)
    return IOSC_INVALID_OBJTYPE;

  size_t signature_size;
  const u8* const signature = es_signature_bytes(cert, &signature_size);
  u8 cert_sha1[20];
  es_signed_sha1(cert, es_cert_size(cert, SIZE_MAX), cert_sha1);
  if (VerifyPublicKeySign(cert_sha1, signer_handle, signature, signature_size, pid) != IPC_SUCCESS)
  {
    return IOSC_FAIL_CHECKVALUE;
  }

  size_t public_key_size;
  const u8* const public_key = es_cert_public_key(cert, &public_key_size);
  const bool is_rsa = es_cert_public_key_type(cert) == ES_PUBLIC_KEY_RSA2048;
  // The key has to be of the kind there is room for
  if (dest_entry->subtype != (is_rsa ? ObjectSubType::RSA2048 : ObjectSubType::ECC233))
    return IOSC_INVALID_FORMAT;
  const u8* exponent = is_rsa ? (public_key + public_key_size - 4) : nullptr;
  return ImportPublicKey(dest_handle, public_key, exponent, pid);
}

ReturnCode IOSC::GetOwnership(Handle handle, u32* owner) const
{
  const KeyEntry* entry = FindEntry(handle);
  if (entry && entry->in_use)
  {
    *owner = entry->owner_mask;
    return IPC_SUCCESS;
  }
  return IOSC_EINVAL;
}

ReturnCode IOSC::SetOwnership(Handle handle, u32 new_owner, u32 pid)
{
  if (!HasOwnership(handle, pid))
    return IOSC_EACCES;

  KeyEntry* entry = FindEntry(handle);
  if (!entry)
    return IOSC_EINVAL;

  const u32 mask_with_current_pid = 1 << pid;
  const u32 mask = entry->owner_mask | mask_with_current_pid;
  if (mask != mask_with_current_pid)
    return IOSC_EACCES;
  entry->owner_mask = (new_owner & ~7) | mask;
  return IPC_SUCCESS;
}

bool IOSC::IsUsingDefaultId() const
{
  return GetDeviceId() == DEFAULT_DEVICE_ID;
}

u32 IOSC::GetDeviceId() const
{
  return m_key_entries[HANDLE_CONSOLE_ID].misc_data;
}

// Based off of twintig http://git.infradead.org/?p=users/segher/wii.git
// Copyright 2007,2008  Segher Boessenkool  <segher@kernel.crashing.org>
// Licensed under the terms of the GNU GPL, version 2
// http://www.gnu.org/licenses/old-licenses/gpl-2.0.txt
static es_cert_ecc_t MakeBlankEccCert(const std::string& issuer, const std::string& name,
                                      const u8* private_key, u32 key_id)
{
  es_cert_ecc_t cert{};
  cert.signature.type = common_swap32(ES_SIGNATURE_ECC);
  issuer.copy(cert.signature.issuer, sizeof(cert.signature.issuer) - 1);
  cert.header.public_key_type = common_swap32(ES_PUBLIC_KEY_ECC);
  name.copy(cert.header.name, sizeof(cert.header.name) - 1);
  cert.header.id = common_swap32(key_id);
  u8 point[B233_POINT_SIZE];
  if (b233_keygen(private_key, point) == 0)
    std::memcpy(cert.public_key, point + 1, sizeof(cert.public_key));
  return cert;
}

es_cert_ecc_t IOSC::GetDeviceCertificate() const
{
  char name[64];
  char issuer[64];
  snprintf(name, sizeof(name), "NG%08x", GetDeviceId());
  snprintf(issuer, sizeof(issuer), "Root-CA%08x-MS%08x", m_ca_id, m_ms_id);
  auto cert =
      MakeBlankEccCert(issuer, name, m_key_entries[HANDLE_CONSOLE_KEY].data, m_console_key_id);
  std::memcpy(cert.signature.sig, m_console_signature, sizeof(cert.signature.sig));
  return cert;
}

void IOSC::Sign(u8* sig_out, u8* ap_cert_out, u64 title_id, const u8* data, u32 data_size) const
{
  u8 ap_priv[30]{};

  ap_priv[0x1d] = 1;
  // setup random ap_priv here if desired
  // get_rand_bytes(ap_priv, 0x1e);
  // ap_priv[0] &= 1;

  char signer[64];
  char name[64];
  snprintf(signer, sizeof(signer), "Root-CA%08x-MS%08x-NG%08x", m_ca_id, m_ms_id, GetDeviceId());
  snprintf(name, sizeof(name), "AP%016" PRIx64, (u64)title_id);
  es_cert_ecc_t cert = MakeBlankEccCert(signer, name, ap_priv, 0);
  // Sign the AP cert.
  const size_t skip = offsetof(es_cert_ecc_t, signature.issuer);
  u8 ap_cert_digest[20];
  SHA1Digest(reinterpret_cast<const u8*>(&cert) + skip, sizeof(cert) - skip, ap_cert_digest);
  if (b233_ecdsa_sign(m_key_entries[HANDLE_CONSOLE_KEY].data, ap_cert_digest,
                      sizeof(ap_cert_digest), cert.signature.sig, cert.signature.sig + 30) != 0)
  {
    std::memset(cert.signature.sig, 0, sizeof(cert.signature.sig));
  }
  std::memcpy(ap_cert_out, &cert, sizeof(cert));

  // Sign the data.
  u8 data_digest[20];
  SHA1Digest(data, data_size, data_digest);
  // a signature that cannot be made is all zero
  if (b233_ecdsa_sign(ap_priv, data_digest, sizeof(data_digest), sig_out, sig_out + 30) != 0)
  {
    std::memset(sig_out, 0, 60);
  }
}

void IOSC::LoadDefaultEntries()
{
  // NOTE: IOS on real hardware supplies defaulted values if common key is not blown in OTP.
  // In some cases, the default values used differ between retail and dev builds of IOS.
  // Dolphin does not use the same "default" values as IOS does, as we do not emulate unblown
  // scenario.

  m_key_entries[HANDLE_CONSOLE_KEY] =
      KeyEntry(TYPE_SECRET_KEY, ObjectSubType::ECC233, DEFAULT_PRIVATE_KEY,
               sizeof(DEFAULT_PRIVATE_KEY), 0, 3);
  std::memcpy(m_console_signature, DEFAULT_SIGNATURE, sizeof(m_console_signature));
  m_console_key_id = DEFAULT_KEY_ID;
  m_key_entries[HANDLE_CONSOLE_ID] =
      KeyEntry(TYPE_DATA, ObjectSubType::Data, nullptr, 0, DEFAULT_DEVICE_ID, 0xFFFFFFF);
  m_key_entries[HANDLE_FS_KEY] =
      KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128, nullptr, AES128_KEY_SIZE, 0, 5);
  m_key_entries[HANDLE_FS_MAC] = KeyEntry(TYPE_SECRET_KEY, ObjectSubType::MAC, nullptr, 20, 0, 5);

  switch (m_console_type)
  {
  case ConsoleType::Retail:
  {
    static const u8 common_key[] = {0xeb, 0xe4, 0x2a, 0x22, 0x5e, 0x85, 0x93, 0xe4,
                                    0x48, 0xd9, 0xc5, 0x45, 0x73, 0x81, 0xaa, 0xf7};
    m_key_entries[HANDLE_COMMON_KEY] =
        KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128, common_key, sizeof(common_key), 0, 3);
    m_root_key_entry = KeyEntry(TYPE_PUBLIC_KEY, ObjectSubType::RSA4096, ROOT_PUBLIC_KEY,
                                sizeof(ROOT_PUBLIC_KEY), common_swap32(0x00010001), 0);
    // Retail keyblob are issued by CA00000001. Default to 1 even though IOSC actually defaults
    // to 2.
    m_ms_id = 2;
    m_ca_id = 1;
    break;
  }
  case ConsoleType::RVT:
  {
    static const u8 common_key[] = {0xa1, 0x60, 0x4a, 0x6a, 0x71, 0x23, 0xb5, 0x29,
                                    0xae, 0x8b, 0xec, 0x32, 0xc8, 0x16, 0xfc, 0xaa};
    m_key_entries[HANDLE_COMMON_KEY] =
        KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128, common_key, sizeof(common_key), 0, 3);
    m_root_key_entry = KeyEntry(TYPE_PUBLIC_KEY, ObjectSubType::RSA4096, ROOT_PUBLIC_KEY_DEV,
                                sizeof(ROOT_PUBLIC_KEY_DEV), common_swap32(0x00010001), 0);
    m_ms_id = 3;
    m_ca_id = 2;
    break;
  }
  }

  m_key_entries[HANDLE_PRNG_KEY] =
      KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128, nullptr, AES128_KEY_SIZE, 0, 3);

  static const u8 sd_key[] = {0xab, 0x01, 0xb9, 0xd8, 0xe1, 0x62, 0x2b, 0x08,
                              0xaf, 0xba, 0xd8, 0x4d, 0xbf, 0xc2, 0xa5, 0x5d};
  m_key_entries[HANDLE_SD_KEY] =
      KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128, sd_key, sizeof(sd_key), 0, 3);

  m_key_entries[HANDLE_BOOT2_VERSION] =
      KeyEntry(TYPE_DATA, ObjectSubType::Version, nullptr, 0, 0, 3);
  m_key_entries[HANDLE_UNKNOWN_8] = KeyEntry(TYPE_DATA, ObjectSubType::Version, nullptr, 0, 0, 3);
  m_key_entries[HANDLE_UNKNOWN_9] = KeyEntry(TYPE_DATA, ObjectSubType::Version, nullptr, 0, 0, 3);
  m_key_entries[HANDLE_FS_VERSION] = KeyEntry(TYPE_DATA, ObjectSubType::Version, nullptr, 0, 0, 3);

  static const u8 new_common_key[] = {0x63, 0xb8, 0x2b, 0xb4, 0xf4, 0x61, 0x4e, 0x2e,
                                      0x13, 0xf2, 0xfe, 0xfb, 0xba, 0x4c, 0x9b, 0x7e};
  m_key_entries[HANDLE_NEW_COMMON_KEY] = KeyEntry(TYPE_SECRET_KEY, ObjectSubType::AES128,
                                                  new_common_key, sizeof(new_common_key), 0, 3);
}

void IOSC::LoadEntries()
{
  RFILE* const file =
      rfile_open((std::string(common_file_user_path(D_WIIROOT_IDX)) + "keys.bin").c_str(), "rb");
  if (!file)
  {
    WARN_LOG(IOS, "keys.bin could not be found. Default values will be used.");
    return;
  }

  BootMiiKeyDump dump;
  const bool read = rfile_read(file, &dump, sizeof(dump));
  rfile_close(file);
  if (!read)
  {
    ERROR_LOG(IOS, "Failed to read from keys.bin.");
    return;
  }

  m_key_entries[HANDLE_CONSOLE_KEY].SetData(dump.ng_priv, sizeof(dump.ng_priv));
  std::memcpy(m_console_signature, dump.ng_sig, sizeof(m_console_signature));
  m_ms_id = common_swap32(dump.ms_id);
  m_ca_id = common_swap32(dump.ca_id);
  m_console_key_id = common_swap32(dump.ng_key_id);
  m_key_entries[HANDLE_CONSOLE_ID].misc_data = common_swap32(dump.ng_id);
  m_key_entries[HANDLE_FS_KEY].SetData(dump.nand_key, sizeof(dump.nand_key));
  m_key_entries[HANDLE_FS_MAC].SetData(dump.nand_hmac, sizeof(dump.nand_hmac));
  m_key_entries[HANDLE_PRNG_KEY].SetData(dump.backup_key, sizeof(dump.backup_key));
  m_key_entries[HANDLE_BOOT2_VERSION].misc_data = dump.counters[0].boot2version;
}

IOSC::KeyEntry::KeyEntry() = default;

IOSC::KeyEntry::KeyEntry(ObjectType type_, ObjectSubType subtype_, const u8* data_, size_t size_,
                         u32 misc_data_, u32 owner_mask_)
    : in_use(true), type(type_), subtype(subtype_), misc_data(misc_data_), owner_mask(owner_mask_)
{
  SetData(data_, size_);
}

void IOSC::KeyEntry::SetData(const u8* bytes, size_t size)
{
  if (size > sizeof(data))
    size = sizeof(data);
  if (bytes)
    std::memcpy(data, bytes, size);
  else
    std::memset(data, 0, size);
  data_size = static_cast<u32>(size);
}

IOSC::KeyEntry* IOSC::FindFreeEntry()
{
  auto it = m_key_entries;
  for (; it != (m_key_entries + ARRAY_SIZE(m_key_entries)); ++it)
  {
    if (!it->in_use)
      break;
  }
  return it;
}

IOSC::KeyEntry* IOSC::FindEntry(Handle handle)
{
  return handle < ARRAY_SIZE(m_key_entries) ? &m_key_entries[handle] : nullptr;
}
const IOSC::KeyEntry* IOSC::FindEntry(Handle handle, SearchMode mode) const
{
  if (mode == SearchMode::IncludeRootKey && handle == HANDLE_ROOT_KEY)
    return &m_root_key_entry;
  return handle < ARRAY_SIZE(m_key_entries) ? &m_key_entries[handle] : nullptr;
}

IOSC::Handle IOSC::GetHandleFromIterator(const KeyEntry* iterator) const
{
  ASSERT(iterator != (m_key_entries + ARRAY_SIZE(m_key_entries)));
  return static_cast<Handle>(iterator - m_key_entries);
}

bool IOSC::HasOwnership(Handle handle, u32 pid) const
{
  u32 owner_mask;
  return handle == HANDLE_ROOT_KEY ||
         (GetOwnership(handle, &owner_mask) == IPC_SUCCESS && ((1 << pid) & owner_mask) != 0);
}

bool IOSC::IsDefaultHandle(Handle handle) const
{
  constexpr Handle last_default_handle = HANDLE_NEW_COMMON_KEY;
  return handle <= last_default_handle || handle == HANDLE_ROOT_KEY;
}

void IOSC::DoState(pointer_wrap_t* p)
{
  for (auto& entry : m_key_entries)
    entry.DoState(p);
  POINTER_WRAP_DO(p, m_console_signature);
  POINTER_WRAP_DO(p, m_ms_id);
  POINTER_WRAP_DO(p, m_ca_id);
  POINTER_WRAP_DO(p, m_console_key_id);
}

void IOSC::KeyEntry::DoState(pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &in_use);
  POINTER_WRAP_DO(p, type);
  POINTER_WRAP_DO(p, subtype);
  // Same layout as the std::vector this replaced: the byte count, then the bytes.
  u32 size = data_size;
  POINTER_WRAP_DO(p, size);
  if (size > sizeof(data))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  data_size = size;
  if (size)
    pointer_wrap_do(p, data, size);
  POINTER_WRAP_DO(p, misc_data);
  POINTER_WRAP_DO(p, owner_mask);
}
}  // namespace IOS::HLE
