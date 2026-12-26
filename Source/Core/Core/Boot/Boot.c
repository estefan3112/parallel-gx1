/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/Boot.h"

#include <stdlib.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/VideoInterface.h"
#include "Core/IOS/ES/EsDevice.h"
#include "Core/IOS/IosKernel.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

static bool boot_alert(const char *text)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, "%s",
         text);
   return false;
}

static void boot_log(const char *what, const char *path)
{
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_BOOT, __FILE__, __LINE__, "%s: %s", what, path);
}

/* ---- The GameCube's IPL */

/* CRC32 hashes of the IPL file, obtained from Redump */
typedef struct known_ipl
{
   u32 hash;
   bool is_pal;
} known_ipl_t;

#define IPL_TRIFORCE 0xD1883221u /* Triforce Arcade IPL (DEV Revision 1.0) */

static const known_ipl_t s_known_ipls[] = {
      {0x6DAC1F2A, false}, /* DOL-001(USA) / DOL-001(JPN) / DOT-001 / SL-GC10 (NTSC 1.0) */
      {0xD5E6FEEA, false}, /* DOL-001(USA) / DOL-001(JPN) / DOT-001 (NTSC 1.1) */
      {0xD235E3F9, false}, /* DOL-001(USA) / DOL-001(JPN) (NTSC 1.2) */
      {0x86573808, false}, /* DOL-101(USA) / DOL-101(JPN) (NTSC 1.2) */
      {0x667D0B64, false}, /* DOL-002(BRA) (MPAL 1.1) */
      {0x4F319F43, true},  /* DOL-001(EUR) / DOT-001P (PAL 1.0) */
      {0xAD1B7F16, true},  /* DOL-101(EUR) (PAL 1.2) */
      {IPL_TRIFORCE, false}};

/* 2MiB is the size of the official IPLs */
#define IPL_MAX_SIZE     (2 * 1024 * 1024)
/* Of what BS1 and BS2 are in, which is scrambled */
#define IPL_CODE_OFFSET  0x100
#define IPL_CODE_SIZE    0x1AFE00
#define IPL_BS1_SIZE     0x700
#define IPL_BS2_OFFSET   0x820

/* The file's bytes, for the caller to free */
static u8 *read_ipl(const char *path, size_t *size)
{
   RFILE *const file = rfile_open(path, "rb");
   u8 *data;
   if (!file)
      return NULL;
   *size = rfile_size(file) < IPL_MAX_SIZE ? (size_t)rfile_size(file) : IPL_MAX_SIZE;
   data  = (u8*)malloc(*size ? *size : 1);
   if (data && !rfile_read(file, data, *size))
   {
      free(data);
      data = NULL;
   }
   rfile_close(file);
   return data;
}

static void check_ipl(u32 hash)
{
   const disc_region_t region = g_core_config.region;
   size_t i;
   for (i = 0; i < COUNT_OF(s_known_ipls); i++)
   {
      if (s_known_ipls[i].hash != hash)
         continue;
      if (s_known_ipls[i].is_pal != (region == DISC_REGION_PAL))
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "%s IPL found in %s directory. The disc might not be recognized",
               s_known_ipls[i].is_pal ? "PAL" : "NTSC", main_region_directory(region, false));
      return;
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "The IPL file is not a known good dump. (CRC32: %x)", (unsigned)hash);
}

static void copy_ipl(memory_manager_t *memory, u32 address, const u8 *data, size_t data_size,
      size_t offset, size_t size)
{
   if (data_size > offset)
      mem_copy_to_emu(memory, address, data + offset,
            data_size - offset < size ? data_size - offset : size);
}

/* This does *some* of what BS1 does: loading IPL(BS2) and jumping to it.
 * It does not initialize the hardware or anything else like BS1 does. */
static bool load_bs2(core_system_t *system, const char *path)
{
   ppc_state_t *const ppc_state   = &core_system_ppc(system)->ppc_state;
   memory_manager_t *const memory = core_system_memory(system);
   size_t size;
   u8 *const data = read_ipl(path, &size);
   u32 hash;

   if (!data)
      return false;
   hash = common_crc32_compute(data, size);
   check_ipl(hash);
   if (size > IPL_CODE_OFFSET)
      exi_ipl_descramble(data + IPL_CODE_OFFSET,
            size - IPL_CODE_OFFSET < IPL_CODE_SIZE ? (u32)(size - IPL_CODE_OFFSET)
                                                   : IPL_CODE_SIZE);

   /* TODO: Execution is supposed to start at 0xFFF00000, not 0x81200000;
    * copying the initial boot code to 0x81200000 is a hack.
    * For now, HLE the first few instructions and start at 0x81200150
    * to work around this. */
   copy_ipl(memory, 0x01200000, data, size, IPL_CODE_OFFSET, IPL_BS1_SIZE);
   copy_ipl(memory, 0x01300000, data, size, IPL_BS2_OFFSET, IPL_CODE_SIZE);
   free(data);

   ppc_state->gpr[3] = 0xfff0001f;
   ppc_state->gpr[4] = 0x00002030;
   ppc_state->gpr[5] = 0x0000009c;

   ppc_state->msr.FP = 1;
   ppc_state->msr.DR = 1;
   ppc_state->msr.IR = 1;

   ppc_state->spr[SPR_HID0]   = 0x0011c464;
   ppc_state->spr[SPR_IBAT3U] = 0xfff0001f;
   ppc_state->spr[SPR_IBAT3L] = 0xfff00001;
   ppc_state->spr[SPR_DBAT3U] = 0xfff0001f;
   ppc_state->spr[SPR_DBAT3L] = 0xfff00001;
   boot_setup_bat(system, false);

   if (hash == IPL_TRIFORCE)
   {
      hle_patch(system, 0x813048B8, "OSReport");
      hle_patch(system, 0x8130095C, "OSReport"); /* Apploader */
      am_mediaboard_map_firmware(true);
   }

   ppc_state->pc = 0x81200150;
   ppc_msr_updated(core_system_ppc(system));
   return true;
}

/* ---- What runs, for the settings */

void boot_set_running_partition(const disc_volume_t *disc, uint64_t partition)
{
   char game_id[ES_GAME_ID_SIZE];
   char gametdb_id[ES_GAME_ID_SIZE];
   u64 title_id;
   u16 revision;

   if (!disc_volume_title_id(disc, partition, &title_id))
      title_id = 0;
   /* the game's is told by the disc's own header */
   if (partition == disc_volume_game_partition(disc))
      partition = DISC_PARTITION_NONE;
   if (!disc_volume_revision(disc, partition, &revision))
      revision = 0;
   disc_volume_game_id(disc, partition, game_id, sizeof(game_id));
   disc_volume_gametdb_id(disc, partition, gametdb_id, sizeof(gametdb_id));
   core_game_set(game_id, gametdb_id, title_id, revision, disc_volume_memory_size(disc));
}

void boot_set_running_title(const es_blob_t *tmd, disc_platform_t platform)
{
   const u64 title_id = es_tmd_title_id(tmd);
   char game_id[ES_GAME_ID_SIZE];
   char gametdb_id[ES_GAME_ID_SIZE];

   /* If we're launching a disc game, we want to read the revision from
    * the disc header instead of the TMD. They can differ.
    * (IOS HLE ES calls us with a TMD rather than a volume when launching
    * a disc game, because ES has no reason to be accessing the disc directly.) */
   if (platform != DISC_PLATFORM_WII_WAD &&
         dvdi_update_running_game_metadata(
               core_system_dvd_interface(core_system_instance()), &title_id))
      return;

   /* If not launching a disc game, just read everything from the TMD. */
   es_tmd_game_id(tmd, game_id);
   es_tmd_gametdb_id(tmd, gametdb_id);
   core_game_set(game_id, gametdb_id, title_id, es_tmd_title_version(tmd), 0);
}

void boot_set_running_disc(const disc_volume_t *disc)
{
   boot_set_running_partition(disc, disc_volume_game_partition(disc));
}

static void set_running_channel(const es_blob_t *tmd, disc_region_t *region)
{
   *region = es_tmd_region(tmd);
   core_system_set_is_wii(true);
   boot_set_running_title(tmd, DISC_PLATFORM_WII_WAD);
}

bool boot_set_running_wad(const disc_volume_t *wad, disc_region_t *region)
{
   const es_blob_t *const tmd = disc_wad_tmd(wad);
   if (!es_tmd_is_valid(tmd))
      return boot_alert("This WAD is not valid.");
   if (!es_title_is_channel(es_tmd_title_id(tmd)))
      return boot_alert("This WAD is not bootable.");
   set_running_channel(tmd, region);
   return true;
}

bool boot_set_running_nand_title(uint64_t title_id, disc_region_t *region)
{
   ios_kernel_t *const ios = ios_kernel_new_for_nand();
   es_blob_t tmd           = {NULL, 0};
   bool done;

   if (!ios)
      return false;
   es_find_tmd(&ios->es, title_id, &tmd, NULL);
   ios_kernel_free(ios);
   done = es_tmd_is_valid(&tmd) && es_title_is_channel(title_id);
   if (done)
      set_running_channel(&tmd, region);
   else
      boot_alert("This title cannot be booted.");
   es_blob_free(&tmd);
   return done;
}

/* ---- Each kind of title */

static void insert_default_disc(core_system_t *system)
{
   char *const path = config_get_string(&MAIN_DEFAULT_ISO);
   path_list_t none;
   path_list_init(&none); /* no disc changes */
   if (path && *path)
      dvdi_set_disc(core_system_dvd_interface(system), disc_volume_open_disc(path), &none);
   free(path);
}

/* The disc is the drive's from here on. What is returned must only be used while we are still
 * booting, because the disc thread can do whatever it wants to the disc after that. */
static const disc_volume_t *insert_disc(core_system_t *system, boot_parameters_t *boot)
{
   disc_volume_t *const disc = boot->volume;
   boot->volume              = NULL;
   dvdi_set_disc(core_system_dvd_interface(system), disc, &boot->auto_disc_change_paths);
   return disc;
}

static bool boot_disc(core_system_t *system, boot_parameters_t *boot)
{
   const disc_volume_t *disc;
   boot_log("Booting from disc", boot->path);
   disc = insert_disc(system, boot);
   return core_system_is_wii() ? boot_disc_wii(system, disc) : boot_disc_gc(system, disc);
}

static bool boot_ipl(core_system_t *system, boot_parameters_t *boot)
{
   const char *const path = g_core_config.boot_rom_path;
   boot_log("Booting GC IPL", path);
   if (!common_file_exists(path))
      return boot_alert("Cannot start the game, because the GC IPL could not be found.");
   if (!load_bs2(system, path))
      return false;
   boot_log("Inserting disc", boot->path);
   insert_disc(system, boot);
   return true;
}

static void write_default_exception_handlers(memory_manager_t *memory)
{
   static const u16 addresses[] = {0x0100, 0x0200, 0x0300, 0x0400, 0x0500, 0x0600, 0x0700, 0x0800,
         0x0900, 0x0C00, 0x0D00, 0x0F00, 0x1300, 0x1400, 0x1700};
   size_t i;
   for (i = 0; i < COUNT_OF(addresses); i++)
      mem_write_u32(memory, 0x4C000064, addresses[i]); /* rfi */
}

static bool boot_executable(core_system_t *system, const boot_parameters_t *boot)
{
   const executable_t *const executable = &boot->executable;
   ppc_state_t *const ppc_state         = &core_system_ppc(system)->ppc_state;
   memory_manager_t *const memory       = core_system_memory(system);
   symbol_db_t *const symbols           = core_system_ppc_symbols(system);
   const bool is_wii                    = core_system_is_wii();

   boot_log("Booting from executable", boot->path);
   if (executable->kind == EXECUTABLE_NONE)
      return false;

   insert_default_disc(system);
   boot_setup_msr(system);
   boot_setup_hid(system, is_wii);
   boot_setup_bat(system, is_wii);
   write_default_exception_handlers(memory);

   if (is_wii)
   {
      /* Set a value for the SP. It doesn't matter where this points to,
       * as long as it is a valid location. This value is taken from a homebrew binary. */
      ppc_state->gpr[1] = 0x8004d4bc;

      /* Because there is no TMD to get the requested system (IOS) version from,
       * we default to IOS58, which is the version used by the Homebrew Channel. */
      boot_setup_wii_memory(system, false);
      ios_kernel_boot_ios(core_system_ios(system), IOS_TITLE(58), false, NULL);

      /* The Apploader writes an IOS-like version number into memory.
       * Older versions of OSInit read it to check IOS compatibility. */
      mem_write_u32(memory, mem_read_u32(memory, 0x3140), 0x3188);
   }
   else
      boot_setup_gc_memory(system);

   if (!executable_load(executable, memory, false))
      return boot_alert("Failed to load the executable to memory.");

   /* Before its symbols, which take the place of any map's */
   core_on_title_directly_booted(system);
   ppc_state->pc = executable->entry_point;
   symbol_db_clear(symbols);
   if (executable_load_symbols(executable, symbols))
      hle_patch_functions(system);
   return true;
}

bool boot_up(core_system_t *system, boot_parameters_t *boot)
{
   bool booted = false;

   /* Triforce systems are region free and always must use the NTSC video mode */
   if (core_system_is_triforce())
      g_core_config.region = DISC_REGION_NTSC_J;

   /* PAL Wii uses NTSC framerate and linecount in 60Hz modes */
   vi_preset(core_system_video_interface(system),
         disc_region_is_ntsc(g_core_config.region) ||
               (core_system_is_wii() && config_get_bool(&SYSCONF_PAL60)));

   switch (boot->kind)
   {
   case BOOT_DISC:
      booted = boot_disc(system, boot);
      break;
   case BOOT_IPL:
      booted = boot_ipl(system, boot);
      break;
   case BOOT_EXECUTABLE:
      booted = boot_executable(system, boot);
      break;
   case BOOT_WAD:
      insert_default_disc(system);
      booted = boot_wad(system, boot->volume);
      break;
   case BOOT_NAND_TITLE:
      insert_default_disc(system);
      booted = boot_nand_title(system, boot->title_id);
      break;
   case BOOT_DFF:
      boot_log("Booting DFF", boot->path);
      booted = fifop_open(core_system_fifo_player(system), boot->path);
      break;
   }
   /* An executable has done this already, and a DFF is no title */
   if (booted && boot->kind != BOOT_EXECUTABLE && boot->kind != BOOT_DFF)
      core_on_title_directly_booted(system);
   boot_parameters_free(boot);
   return booted;
}
