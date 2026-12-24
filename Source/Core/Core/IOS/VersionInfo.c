/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/VersionInfo.h"

#include <stddef.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/WiiNand.h"

#define PLACEHOLDER 0xdeadbeefu

#define MEM1_BASE 0x80000000u
#define MEM1_SIZE 0x01800000u
#define MEM2_BASE 0x90000000u
#define MEM2_SIZE 0x04000000u
#define MEM2_ARENA_BEGIN (MEM2_BASE + 0x800)

/* At the end of MEM2 is what IOS keeps for itself, and before that the buffer for IPC */
#define IPC_BUFFER_SIZE 0x20000u
#define IOS_RESERVED_SIZE 0x20000u

/* Where things are in memory */
#define ADDR_LEGACY_MEM_SIZE 0x28
#define ADDR_LEGACY_ARENA_LOW 0x30
#define ADDR_LEGACY_ARENA_HIGH 0x34
#define ADDR_LEGACY_MEM_SIM_SIZE 0xf0
#define ADDR_MEM1_SIZE 0x3100
#define ADDR_MEM1_SIM_SIZE 0x3104
#define ADDR_MEM1_END 0x3108
#define ADDR_MEM1_ARENA_BEGIN 0x310c
#define ADDR_MEM1_ARENA_END 0x3110
#define ADDR_MEM2_SIZE 0x3118
#define ADDR_MEM2_SIM_SIZE 0x311c
#define ADDR_MEM2_END 0x3120
#define ADDR_MEM2_ARENA_BEGIN 0x3124
#define ADDR_MEM2_ARENA_END 0x3128
#define ADDR_IPC_BUFFER_BEGIN 0x3130
#define ADDR_IPC_BUFFER_END 0x3134
#define ADDR_HOLLYWOOD_REVISION 0x3138
#define ADDR_IOS_VERSION 0x3140
#define ADDR_IOS_DATE 0x3144
#define ADDR_IOS_RESERVED_BEGIN 0x3148
#define ADDR_IOS_RESERVED_END 0x314c
#define ADDR_RAM_VENDOR 0x3158
#define ADDR_BOOT_FLAGS 0x315c /* the boot and apploader flags, and a devkit's boot program */
#define ADDR_SYSMENU_SYNC 0x3160
/* What nothing is known to use */
#define ADDR_UNUSED_1 0x3114
#define ADDR_UNUSED_2 0x312c
#define ADDR_UNUSED_3 0x313c
#define ADDR_UNUSED_4 0x3150
#define ADDR_UNUSED_5 0x3154

/* These were extracted by hand from the IOS binaries. The writes are usually in a single function
 * that mostly writes literals to where they go: in IOS9, version 1034, content id 0x00000006, the
 * one at 0xffff6884. */
typedef struct ios_version_info
{
   uint16_t number;
   uint32_t version;
   uint32_t date;
} ios_version_info_t;

static const ios_version_info_t ios_versions[] =
{
   { 4, 0x040003, 0x081006 },
   { 9, 0x09040a, 0x030110 },
   { 11, 0x0b000a, 0x102506 },
   { 12, 0x0c020e, 0x030110 },
   { 13, 0x0d0408, 0x030110 },
   { 14, 0x0e0408, 0x030110 },
   { 15, 0x0f0408, 0x030110 },
   { 17, 0x110408, 0x030110 },
   { 20, 0x14000c, 0x102506 },
   { 21, 0x15040f, 0x030110 },
   { 22, 0x16050e, 0x030110 },
   { 28, 0x1c070f, 0x030110 },
   { 30, 0x1e0a10, 0x040308 },
   { 31, 0x1f0e18, 0x030110 },
   { 33, 0x210e18, 0x030110 },
   { 34, 0x220e18, 0x030110 },
   { 35, 0x230e18, 0x030110 },
   { 36, 0x240e18, 0x030110 },
   { 37, 0x25161f, 0x030110 },
   { 38, 0x26101c, 0x030110 },
   { 40, 0x280911, 0x022308 },
   { 41, 0x290e17, 0x030110 },
   { 43, 0x2b0e17, 0x030110 },
   { 45, 0x2d0e17, 0x030110 },
   { 46, 0x2e0e17, 0x030110 },
   { 48, 0x30101c, 0x030110 },
   { 50, 0x321319, 0x101008 },
   { 51, 0x331219, 0x071108 },
   { 52, 0x34161d, 0x101008 },
   { 53, 0x35161f, 0x030110 },
   { 55, 0x37161f, 0x030110 },
   { 56, 0x38161e, 0x030110 },
   { 57, 0x39171f, 0x030110 },
   { 58, 0x3a1820, 0x030110 },
   { 59, 0x3b2421, 0x101811 },
   { 60, 0x3c181e, 0x112408 },
   { 61, 0x3d161e, 0x030110 },
   { 62, 0x3e191e, 0x022712 },
   { 70, 0x461a1f, 0x060309 },
   { 80, 0x501b20, 0x030310 },
   { IOS_VERSION_MIOS, 0x000707, 0x082209 }
};

static const ios_version_info_t *ios_find_version(uint32_t version)
{
   size_t i;
   for (i = 0; i < ARRAY_SIZE(ios_versions); i++)
   {
      if (ios_versions[i].number == version)
         return &ios_versions[i];
   }
   return NULL;
}

uint32_t ios_version_features(uint32_t version)
{
   uint32_t features = IOS_FEATURE_SDIO | IOS_FEATURE_SO | IOS_FEATURE_ETHERNET;

   /* IOS4 is a tiny one that was presumably used during manufacturing. It lacks most of the
    * network. */
   if (version != 4)
      features |= IOS_FEATURE_KD | IOS_FEATURE_SSL | IOS_FEATURE_NCD | IOS_FEATURE_WIFI;

   if (version == 48 || (version >= 56 && version <= 62) || version == 70 || version == 80)
      features |= IOS_FEATURE_SDV2;

   if (version >= 57 && version <= 59)
      features |= IOS_FEATURE_NEW_USB;
   if (version == 58 || version == 59)
      features |= IOS_FEATURE_EHCI;
   if (version == 59)
      features |= IOS_FEATURE_WFS;

   /* The new USB modules replace USB_KBD, which none before IOS30 has, and USB_HIDv4. It seems no
    * version has both of those.
    * TODO: find out which versions have which. For now it is both. */
   if (!(features & IOS_FEATURE_NEW_USB))
   {
      features |= IOS_FEATURE_USB_HIDV4;
      if (version >= 30)
         features |= IOS_FEATURE_USB_KBD;
   }
   return features;
}

bool ios_title_is_emulated(uint64_t title_id)
{
   const uint32_t version = (uint32_t)(title_id & 0xffffffffu);
   return !es_title_is_type(title_id, ES_TITLE_SYSTEM) || title_id == WII_SYSTEM_MENU_TITLE
      || version == IOS_VERSION_BC || ios_find_version(version);
}

/* What a PPC title finds for each kind of memory, by where they end for it */

static void ios_write_mem1(memory_manager_t *memory, uint32_t size)
{
   mem_write_u32(memory, size, ADDR_MEM1_SIZE);
   mem_write_u32(memory, size, ADDR_MEM1_SIM_SIZE);
   mem_write_u32(memory, MEM1_BASE + size, ADDR_MEM1_END);
   mem_write_u32(memory, 0, ADDR_MEM1_ARENA_BEGIN);
   mem_write_u32(memory, MEM1_BASE + size, ADDR_MEM1_ARENA_END);
   mem_write_u32(memory, size, ADDR_LEGACY_MEM_SIZE);
   mem_write_u32(memory, 0, ADDR_LEGACY_ARENA_LOW);
   mem_write_u32(memory, MEM1_BASE + size, ADDR_LEGACY_ARENA_HIGH);
   mem_write_u32(memory, size, ADDR_LEGACY_MEM_SIM_SIZE);
}

static void ios_write_mem2(memory_manager_t *memory, uint32_t size, uint32_t end,
      uint32_t ipc_buffer_size, uint32_t reserved_begin, uint32_t reserved_end)
{
   mem_write_u32(memory, size, ADDR_MEM2_SIZE);
   mem_write_u32(memory, size, ADDR_MEM2_SIM_SIZE);
   mem_write_u32(memory, end, ADDR_MEM2_END);
   mem_write_u32(memory, MEM2_ARENA_BEGIN, ADDR_MEM2_ARENA_BEGIN);
   mem_write_u32(memory, end - ipc_buffer_size, ADDR_MEM2_ARENA_END);
   mem_write_u32(memory, end - ipc_buffer_size, ADDR_IPC_BUFFER_BEGIN);
   mem_write_u32(memory, end, ADDR_IPC_BUFFER_END);
   mem_write_u32(memory, reserved_begin, ADDR_IOS_RESERVED_BEGIN);
   mem_write_u32(memory, reserved_end, ADDR_IOS_RESERVED_END);
}

bool ios_setup_memory(memory_manager_t *memory, uint64_t title_id, bool reload)
{
   const ios_version_info_t *const info = ios_find_version((uint32_t)(title_id & 0xffff));
   uint32_t mem2_end;
   bool is_mios;

   if (!info)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__,
            "Unknown IOS version: %08x%08x", (unsigned)(title_id >> 32),
            (unsigned)(title_id & 0xffffffffu));
      return false;
   }
   is_mios  = info->number == IOS_VERSION_MIOS;
   mem2_end = info->number < 28 ? 0x93400000u : info->number == 28 ? 0x93800000u : 0x93600000u;

   if (!reload)
   {
      /* Constants, such as the game's ID and the type of console, and the rest of this */
      mem_memset(memory, 0, 0, 0x3fff);

      ios_write_mem1(memory, MEM1_SIZE);
      mem_write_u32(memory, 0x00000011, ADDR_HOLLYWOOD_REVISION);
      mem_write_u32(memory, info->date, ADDR_IOS_DATE);
      mem_write_u32(memory, is_mios ? 0xcafebabeu : 0x0000ff01u, ADDR_RAM_VENDOR);
      mem_write_u32(memory, PLACEHOLDER, ADDR_BOOT_FLAGS);
      mem_write_u32(memory, is_mios ? PLACEHOLDER : 0, ADDR_SYSMENU_SYNC);
      mem_write_u32(memory, PLACEHOLDER, ADDR_UNUSED_1);
      mem_write_u32(memory, PLACEHOLDER, ADDR_UNUSED_2);
      mem_write_u32(memory, PLACEHOLDER, ADDR_UNUSED_3);
      mem_write_u32(memory, PLACEHOLDER, ADDR_UNUSED_4);
      mem_write_u32(memory, PLACEHOLDER, ADDR_UNUSED_5);
   }

   mem_write_u32(memory, info->version, ADDR_IOS_VERSION);

   /* On a console, those before IOS28 all have the same range for MEM2, so they do not write it as
    * they boot but inherit it. Newer ones write that range before they load another IOS, which
    * either changes it, from IOS28 on, or inherits it. The range that comes of it is written here
    * directly. */
   if (info->number < 28 || is_mios)
      ios_write_mem2(memory, MEM2_SIZE, mem2_end, IPC_BUFFER_SIZE, PLACEHOLDER, PLACEHOLDER);
   else
      ios_write_mem2(memory, MEM2_SIZE, mem2_end, IPC_BUFFER_SIZE, mem2_end,
            mem2_end + IOS_RESERVED_SIZE);

   ios_override_memory_sizes(memory, reload);
   return true;
}

void ios_override_memory_sizes(memory_manager_t *memory, bool reload)
{
   uint32_t mem2_size;
   uint32_t mem2_end;
   uint32_t ipc_buffer_size;
   uint32_t reserved_size;

   if (!config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE)
         && core_config_simulated_memory_size() <= MEM1_SIZE)
      return;

   /* Once a game's apploader has set MEM1's, they are let be */
   if (!reload)
      ios_write_mem1(memory, mem_mem1_size_real(memory));

   mem2_size       = mem_mem2_size_real(memory);
   ipc_buffer_size = mem_read_u32(memory, ADDR_IPC_BUFFER_END)
      - mem_read_u32(memory, ADDR_IPC_BUFFER_BEGIN);
   reserved_size   = mem_read_u32(memory, ADDR_IOS_RESERVED_END)
      - mem_read_u32(memory, ADDR_IOS_RESERVED_BEGIN);
   mem2_end        = MEM2_BASE + mem2_size - reserved_size;
   ios_write_mem2(memory, mem2_size, mem2_end, ipc_buffer_size, mem2_end, MEM2_BASE + mem2_size);
}
