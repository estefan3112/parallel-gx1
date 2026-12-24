// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>

#include "Common/CommonTypes.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/Network/KD/NWC24Config.h"

typedef struct nand_fs nand_fs_t;

namespace IOS::HLE
{
namespace NWC24
{
constexpr u16 SECTOR_SIZE = 512;
constexpr u16 VF_LITTLE_ENDIAN = 0xFFFE;
constexpr u16 VF_BIG_ENDIAN = 0xFEFF;
ErrorCode WriteToVFF(const char* path, const char* filename, nand_fs_t* fs, const u8* data,
                     size_t size);
// Reads exactly size bytes of the file into out.
ErrorCode ReadFromVFF(const char* path, const char* filename, nand_fs_t* fs, u8* out, size_t size);
ErrorCode DeleteFileFromVFF(const char* path, const char* filename, nand_fs_t* fs);

#pragma pack(push, 1)
struct VFFHeader final
{
  u8 magic[4];
  u16 endianness;
  u16 unknown_marker;
  u32 volume_size;
  u16 cluster_size;
  u16 empty;
  u16 unknown;
  u8 padding[14];
};
static_assert(sizeof(VFFHeader) == 32);
#pragma pack(pop)
}  // namespace NWC24
}  // namespace IOS::HLE
