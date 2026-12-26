/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/Boot.h"

#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/SettingsHandler.h"
#include "Core/Boot/WiiBoot.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/MemmapC.h"
#include "Core/IOS/DI/DiDevice.h"
#include "Core/IOS/ES/EsDevice.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/Uids.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/WiiNand.h"
#include "Core/WiiWad.h"
#include "DiscIO/Blob.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

static void boot_info(const char *text)
{
   common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__, "%s", text);
}

/* ---- The CPU */

void boot_setup_msr(core_system_t *system)
{
   /* 0x0002032 */
   ppc_state_t *const ppc_state = &core_system_ppc(system)->ppc_state;
   ppc_state->msr.RI            = 1;
   ppc_state->msr.DR            = 1;
   ppc_state->msr.IR            = 1;
   ppc_state->msr.FP            = 1;
   ppc_msr_updated(core_system_ppc(system));
}

void boot_setup_hid(core_system_t *system, bool is_wii)
{
   ppc_state_t *const ppc_state = &core_system_ppc(system)->ppc_state;

   /* HID0 is 0x0011c464 on GC, 0x0011c664 on Wii */
   HID0(*ppc_state).BHT  = 1;
   HID0(*ppc_state).BTIC = 1;
   HID0(*ppc_state).DCFA = 1;
   if (is_wii)
      HID0(*ppc_state).SPD = 1;
   HID0(*ppc_state).DCFI = 1;
   HID0(*ppc_state).DCE  = 1;
   /* Note that Datel titles will fail to boot if the instruction cache is not enabled; see
    * https://bugs.dolphin-emu.org/issues/8223 */
   HID0(*ppc_state).ICE = 1;
   HID0(*ppc_state).NHR = 1;
   HID0(*ppc_state).DPM = 1;

   /* HID1 is initialized in PowerPC.c to 0x80000000
    * HID2 is 0xe0000000 */
   HID2(*ppc_state).PSE  = 1;
   HID2(*ppc_state).WPE  = 1;
   HID2(*ppc_state).LSQE = 1;

   /* HID4 is 0 on GC and 0x83900000 on Wii */
   if (is_wii)
   {
      HID4(*ppc_state).L2CFI      = 1;
      HID4(*ppc_state).LPE        = 1;
      HID4(*ppc_state).ST0        = 1;
      HID4(*ppc_state).SBE        = 1;
      HID4(*ppc_state).reserved_3 = 1;
   }
}

void boot_setup_bat(core_system_t *system, bool is_wii)
{
   ppc_state_t *const ppc_state = &core_system_ppc(system)->ppc_state;
   ppc_state->spr[SPR_IBAT0U]   = 0x80001fff;
   ppc_state->spr[SPR_IBAT0L]   = 0x00000002;
   ppc_state->spr[SPR_DBAT0U]   = 0x80001fff;
   ppc_state->spr[SPR_DBAT0L]   = 0x00000002;
   ppc_state->spr[SPR_DBAT1U]   = 0xc0001fff;
   ppc_state->spr[SPR_DBAT1L]   = 0x0000002a;
   if (is_wii)
   {
      ppc_state->spr[SPR_IBAT4U] = 0x90001fff;
      ppc_state->spr[SPR_IBAT4L] = 0x10000002;
      ppc_state->spr[SPR_DBAT4U] = 0x90001fff;
      ppc_state->spr[SPR_DBAT4L] = 0x10000002;
      ppc_state->spr[SPR_DBAT5U] = 0xd0001fff;
      ppc_state->spr[SPR_DBAT5L] = 0x1000002a;
      HID4(*ppc_state).SBE       = 1;
   }
   mmu_dbat_updated(core_system_mmu(system), true);
   mmu_ibat_updated(core_system_mmu(system), true);
}

/* ---- The apploader, which brings a disc's executable and its file table to memory */

/* Reads the disc straight into emulated memory */
static bool read_disc(core_system_t *system, const disc_volume_t *disc, u64 partition, u64 offset,
      u32 address, u32 length)
{
   u8 *out;
   if (!length)
      return true;
   out = mem_get_pointer_for_range(core_system_memory(system), address, length);
   if (!out)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Invalid range in a disc read. %u bytes to %#010x", (unsigned)length,
            (unsigned)address);
      return false;
   }
   if (disc_volume_read(disc, partition, offset, length, out))
      return true;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
         "Could not read %u bytes of the disc at %#x%08x", (unsigned)length,
         (unsigned)(offset >> 32), (unsigned)offset);
   return false;
}

static void read_disc_id(core_system_t *system, const disc_volume_t *disc)
{
   /* Transition out of the DiscIdNotRead state (which the drive should be in at this point,
    * on the assumption that this is only used for the first read) */
   if (read_disc(system, disc, DISC_PARTITION_NONE, 0, 0x00000000, 0x20))
      dvdi_set_drive_state(core_system_dvd_interface(system), DVD_DRIVE_READY_NO_READS_MADE);
}

static void run_function(core_system_t *system, u32 address)
{
   power_pc_t *const power_pc   = core_system_ppc(system);
   ppc_state_t *const ppc_state = &power_pc->ppc_state;
   ppc_state->pc                = address;
   LR(*ppc_state)               = 0;
   while (ppc_state->pc)
      ppc_single_step(power_pc);
}

/* It is given addresses that it fills in: of its functions at first, then of what to load */
static void run_with_pointers(core_system_t *system, u32 function, u32 address)
{
   ppc_state_t *const ppc_state = &core_system_ppc(system)->ppc_state;
   ppc_state->gpr[3]            = address;
   ppc_state->gpr[4]            = address + 4;
   ppc_state->gpr[5]            = address + 8;
   run_function(system, function);
}

#define APPLOADER_REPORT 0x81300000u
#define APPLOADER_LOAD   0x81300004u

static bool run_apploader(core_system_t *system, bool is_wii, const disc_volume_t *disc)
{
   const u64 partition          = disc_volume_game_partition(disc);
   ppc_state_t *const ppc_state = &core_system_ppc(system)->ppc_state;
   mmu_t *const mmu             = core_system_mmu(system);
   const u32 functions          = is_wii ? 0x80004000 : 0x80003100;
   u32 entry, size, trailer_size, init, load, end;

   /* The apploader is hardcoded to begin at 0x2440 on the disc,
    * but the size can differ between discs. Compare with YAGCD chap 13. */
   if (!disc_volume_read_be32(disc, partition, DISC_APPLOADER_ADDRESS + 0x10, &entry) ||
         !disc_volume_read_be32(disc, partition, DISC_APPLOADER_ADDRESS + 0x14, &size) ||
         !disc_volume_read_be32(disc, partition, DISC_APPLOADER_ADDRESS + 0x18, &trailer_size) ||
         entry == 0xFFFFFFFF || size + trailer_size == 0xFFFFFFFF)
   {
      boot_info("Invalid apploader. Your disc image is probably corrupted.");
      return false;
   }
   read_disc(system, disc, partition, DISC_APPLOADER_ADDRESS + 0x20, 0x01200000,
         size + trailer_size);

   run_with_pointers(system, entry, functions);
   init = mmu_read_u32(mmu, functions);
   load = mmu_read_u32(mmu, functions + 4);
   end  = mmu_read_u32(mmu, functions + 8);

   /* Its messages are printed by HLE's OSReport, over a blr */
   mmu_host_write_u32(0x4E800020, APPLOADER_REPORT);
   hle_patch(system, APPLOADER_REPORT, "AppLoaderReport");
   ppc_state->gpr[3] = APPLOADER_REPORT;
   run_function(system, init);

   /* Here we load the apploader, the DOL (the exe) and the FST (filesystem).
    * To give you an idea about where the stuff is located on the disc take a look at yagcd
    * ch 13.
    *
    * It returns 1 if the pointers in R3/R4/R5 were filled with values for DVD copy
    * Typical behaviour is doing it once for each section defined in the DOL header. Some
    * unlicensed titles don't have a properly constructed DOL and maintain a table of these values
    * in apploader. It returns 0 when there are no more sections to copy. */
   run_with_pointers(system, load, APPLOADER_LOAD);
   while (ppc_state->gpr[3])
   {
      const u32 address = mmu_read_u32(mmu, APPLOADER_LOAD);
      const u32 length  = mmu_read_u32(mmu, APPLOADER_LOAD + 4);
      const u64 offset  = (u64)mmu_read_u32(mmu, APPLOADER_LOAD + 8) << (is_wii ? 2 : 0);
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "DVDRead: offset: %x%08x   memOffset: %08x   length: %u", (unsigned)(offset >> 32),
            (unsigned)offset, (unsigned)address, (unsigned)length);
      read_disc(system, disc, partition, offset, address, length);
      run_with_pointers(system, load, APPLOADER_LOAD);
   }

   run_function(system, end);
   hle_unpatch(system, "AppLoaderReport");
   ppc_state->pc = ppc_state->gpr[3];

   if (core_system_is_triforce())
   {
      const memory_manager_t *const memory = core_system_memory(system);
      /* The game goes into the RAM, like on the actual Triforce. */
      am_mediaboard_insert_dimm(disc_blob_cached(disc_blob_copy(disc_volume_blob(disc)), false));
      /* Triforce disc register obfuscation */
      am_mediaboard_set_keys(mem_read_u32(memory, 0), mem_read_u32(memory, 4),
            mem_read_u32(memory, 8));
      am_mediaboard_map_firmware(false);
   }
   return true;
}

/* ---- The GameCube */

/* The latest development kit's; a retail console's is 3, see YAGCD 4.2.1.1.2 */
#define CONSOLE_TYPE_LATEST_DEVKIT 0x10000006u

#define RFI 0x4c000064u

void boot_setup_gc_memory(core_system_t *system)
{
   /* Booted from bootrom. 0xE5207C22 = booted from jtag */
   mmu_host_write_u32(0x0D15EA5E, 0x80000020);

   /* Physical Memory Size (24MB on retail) */
   mmu_host_write_u32(mem_mem1_size_real(core_system_memory(system)), 0x80000028);

   /* TODO: determine why some games fail when using a retail ID.
    * (Seem to take different EXI paths, see Ikaruga for example) */
   mmu_host_write_u32(CONSOLE_TYPE_LATEST_DEVKIT, 0x8000002C);

   /* Fake the VI Init of the IPL (YAGCD 4.2.1.4) */
   mmu_host_write_u32(disc_region_is_ntsc(g_core_config.region) ? 0 : 1, 0x800000CC);

   /* ARAM Size. 16MB main + 4/16/32MB external. (retail consoles have no external ARAM) */
   mmu_host_write_u32(0x01000000, 0x800000d0);

   mmu_host_write_u32(0x09a7ec80, 0x800000F8); /* Bus Clock Speed */
   mmu_host_write_u32(0x1cf7c580, 0x800000FC); /* CPU Clock Speed */

   mmu_host_write_u32(RFI, 0x80000300); /* Write default DSI Handler */
   mmu_host_write_u32(RFI, 0x80000800); /* Write default FPU Handler */
   mmu_host_write_u32(RFI, 0x80000C00); /* Write default Syscall Handler */

   /* the time in ticks of the time base */
   mmu_host_write_u64((u64)exi_ipl_emulated_time(system, EXI_IPL_GC_EPOCH) * 40500000, 0x800030D8);
}

/* GameCube Bootstrap 2 HLE:
 * copy the apploader to 0x81200000
 * execute the apploader, function by function, using the above utility. */
bool boot_disc_gc(core_system_t *system, const disc_volume_t *disc)
{
   ppc_state_t *const ppc_state         = &core_system_ppc(system)->ppc_state;
   const memory_manager_t *const memory = core_system_memory(system);
   const bool ntsc                      = disc_region_is_ntsc(g_core_config.region);
   u8 stream_size                       = 0;

   boot_info("Faking GC BS2...");
   boot_setup_msr(system);
   boot_setup_hid(system, false);
   boot_setup_bat(system, false);
   boot_setup_gc_memory(system);

   /* Datel titles don't initialize the postMatrices, but they have dual-texture coordinate
    * transformation enabled. We initialize all of xfmem to 0, which results in everything using
    * a texture coordinate of (0, 0), breaking textures. Normally the IPL will initialize the last
    * entry to the identity matrix, but the whole point of BS2 EMU is that it skips the IPL, so we
    * need to do this initialization ourselves. */
   xfmem.postMatrices[0x3d * 4 + 0] = 1.0f;
   xfmem.postMatrices[0x3e * 4 + 1] = 1.0f;
   xfmem.postMatrices[0x3f * 4 + 2] = 1.0f;
   vertex_manager_flush();
   xf_state_invalidate_range(core_system_xf_state(system), XFMEM_POSTMATRICES + 0x3d * 4,
         XFMEM_POSTMATRICES_END);

   read_disc_id(system, disc);

   /* The disc's header tells whether it streams audio, and with what buffer size. If the streaming
    * buffer size is 0, then BS2 uses a default size of 10 instead.
    * No known game uses a size other than the default. */
   if (mem_read_u8(memory, 0x80000008))
   {
      stream_size = mem_read_u8(memory, 0x80000009);
      if (!stream_size)
         stream_size = 10;
   }
   dvdi_audio_buffer_config(core_system_dvd_interface(system), stream_size != 0, stream_size);

   /* Setup pointers like real BS2 does */

   /* StackPointer, used to be set to 0x816ffff0 */
   ppc_state->gpr[1] = ntsc ? 0x81566550 : 0x815edca8;
   /* Global pointer to Small Data Area 2 Base (haven't seen anything use it...meh) */
   ppc_state->gpr[2] = ntsc ? 0x81465cc0 : 0x814b5b20;
   /* Global pointer to Small Data Area Base (Luigi's Mansion's apploader uses it) */
   ppc_state->gpr[13] = ntsc ? 0x81465320 : 0x814b4fc0;

   return run_apploader(system, false, disc);
}

/* ---- The Wii, whose system menu has files on the NAND that it writes as it starts a title */

static nand_fs_t *boot_nand(core_system_t *system)
{
   return core_system_ios(system)->nand;
}

/* Create title directories for the system menu (if needed).
 *
 * Normally, this is automatically done by ES when the System Menu is installed,
 * but we cannot rely on this because we don't require any system titles to be installed. */
static void create_system_menu_directories(core_system_t *system)
{
   es_create_title_directories(
         &core_system_ios(system)->es, WII_SYSTEM_MENU_TITLE, WII_SYSTEM_MENU_GID);
}

static bool read_system_menu_file(core_system_t *system, const char *name, void *data, u32 size)
{
   char path[COMMON_NAND_PATH_SIZE];
   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, name, path, sizeof(path));
   return nand_fs_read_file(boot_nand(system), path, data, size);
}

static bool write_system_menu_file(core_system_t *system, const char *name, const void *data,
      u32 size)
{
   char path[COMMON_NAND_PATH_SIZE];
   create_system_menu_directories(system);
   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, name, path, sizeof(path));
   return nand_fs_write_file(
         boot_nand(system), WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, path, data, size);
}

static void update_state_flags(core_system_t *system, bool disc)
{
   wii_state_flags_t state;
   if (!read_system_menu_file(system, WII_STATE, &state, sizeof(state)))
      memset(&state, 0, sizeof(state));
   wii_state_flags_set(&state, disc);
   write_system_menu_file(system, WII_STATE, &state, sizeof(state));
}

bool boot_setup_wii_memory(core_system_t *system, bool is_devkit)
{
   char path[COMMON_NAND_PATH_SIZE];
   settings_buffer_t old;
   settings_writer_t setting;
   bool has_old;

   create_system_menu_directories(system);
   has_old = read_system_menu_file(system, WII_SETTING, old, sizeof(old));
   wii_setting_make(&setting, has_old ? old : NULL, g_core_config.region,
         config_get_bool(&MAIN_OVERRIDE_REGION_SETTINGS));
   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, WII_SETTING, path, sizeof(path));
   nand_fs_delete(boot_nand(system), WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, path);
   if (!write_system_menu_file(system, WII_SETTING, setting.buffer, sizeof(setting.buffer)))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "SetupWiiMemory: Can't create setting.txt file");
      return false;
   }

   boot_info("Setup Wii Memory...");
   wii_memory_init(core_system_memory(system), setting.buffer, is_devkit, g_core_config.region);
   return true;
}

/* Wii Bootstrap 2 HLE:
 * copy the apploader to 0x81200000
 * execute the apploader */
bool boot_disc_wii(core_system_t *system, const disc_volume_t *disc)
{
   static const u8 empty_play_record[0x80] = {0};
   ppc_state_t *const ppc_state            = &core_system_ppc(system)->ppc_state;
   memory_manager_t *const memory          = core_system_memory(system);
   const u64 partition                     = disc_volume_game_partition(disc);
   const es_blob_t *const tmd              = disc_volume_tmd(disc, partition);
   const es_blob_t *const ticket           = disc_volume_ticket(disc, partition);
   const int ios_override                  = config_get_int(&MAIN_OVERRIDE_BOOT_IOS);

   boot_info("Faking Wii BS2...");
   if (disc_volume_platform(disc) != DISC_PLATFORM_WII_DISC || !es_tmd_is_valid(tmd))
      return false;

   write_system_menu_file(system, "play_rec.dat", empty_play_record, sizeof(empty_play_record));
   update_state_flags(system, true);

   /* The system menu clears the RTC flags.
    * However, the system menu also updates the disc cache when this happens; see
    * https://wiibrew.org/wiki/MX23L4005#DI and
    * https://wiibrew.org/wiki//title/00000001/00000002/data/cache.dat for details. If we clear the
    * RTC flags, then the system menu thinks the disc cache is up to date, and will show the wrong
    * disc in the disc channel (and reboot the first time the disc is opened) */

   /* While reading a disc, the system menu reads the first partition table
    * (0x20 bytes from 0x00040020) and stores a pointer to the data partition entry.
    * When launching the disc game, it copies the partition type and offset to 0x3194
    * and 0x3198 respectively. */
   mem_write_u32(memory, 0, 0x3194);
   mem_write_u32(memory, (u32)(partition >> 2), 0x3198);

   if (!boot_setup_wii_memory(
             system, es_ticket_is_valid(ticket) && es_ticket_is_devkit(ticket)) ||
         !ios_kernel_boot_ios(core_system_ios(system),
               ios_override >= 0 ? IOS_TITLE((u32)ios_override) : es_tmd_ios_id(tmd), false, NULL))
      return false;

   ios_di_set_partition(partition);
   read_disc_id(system, disc);

   /* This is some kind of consistency check that is compared to the 0x00
    * values as the game boots. This location keeps the 4 byte ID for as long
    * as the game is running. The 6 byte ID at 0x00 is overwritten sometime
    * after this check during booting. */
   read_disc(system, disc, partition, 0, 0x3180, 4);

   boot_setup_msr(system);
   boot_setup_hid(system, true);
   boot_setup_bat(system, true);

   mem_write_u32(memory, RFI, 0x00000300); /* Write default DSI Handler */
   mem_write_u32(memory, RFI, 0x00000800); /* Write default FPU Handler */
   mem_write_u32(memory, RFI, 0x00000C00); /* Write default Syscall Handler */

   ppc_state->gpr[1] = 0x816ffff0; /* StackPointer */

   if (!run_apploader(system, true, disc))
      return false;

   /* The Apploader probably just overwrote values needed for RAM Override.  Run this again! */
   ios_override_memory_sizes(memory, true);

   /* Warning: This call will set incorrect running game metadata if our volume parameter
    * doesn't point to the same disc as the one that's inserted in the emulated disc drive! */
   ios_es_verify_disc(core_system_ios(system), tmd, ticket);
   return true;
}

bool boot_nand_title(core_system_t *system, u64 title_id)
{
   es_blob_t ticket = {NULL, 0};
   bool is_devkit   = false;

   update_state_flags(system, false);

   es_find_ticket(&core_system_ios(system)->es, title_id, ES_ANY_TICKET_VERSION, &ticket);
   if (es_ticket_is_valid(&ticket))
      is_devkit = es_ticket_is_devkit(&ticket);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "No ticket was found for %08x%08x", (unsigned)(title_id >> 32), (unsigned)title_id);
   es_blob_free(&ticket);
   boot_setup_wii_memory(system, is_devkit);
   return ios_es_launch_title(core_system_ios(system), title_id, false);
}

bool boot_wad(core_system_t *system, const disc_volume_t *wad)
{
   if (!wii_wad_install(&core_system_ios(system)->es, wad, true))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Cannot boot this WAD because it could not be installed to the NAND.");
      return false;
   }
   return boot_nand_title(system, es_tmd_title_id(disc_wad_tmd(wad)));
}
