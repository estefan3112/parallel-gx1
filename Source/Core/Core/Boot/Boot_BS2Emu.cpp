// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cinttypes>
#include <cstdint>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/SettingsHandler.h"

#include "Core/Boot/Boot.h"
#include "Core/Boot/WiiBoot.h"
#include "Core/CommonTitles.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/DI/DI.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/WiiUtils.h"

#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeWad.h"

#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

namespace
{
void PresetTimeBaseTicks(Core::System& system)
{
  const u64 emulated_time =
      ExpansionInterface::CEXIIPL::GetEmulatedTime(system, ExpansionInterface::CEXIIPL::GC_EPOCH);

  const u64 time_base_ticks = emulated_time * 40500000ULL;

  mmu_host_write_u64(time_base_ticks, 0x800030D8);
}
}  // Anonymous namespace

// Reads the disc straight into emulated memory
static bool ReadDisc(Core::System& system, const DiscIO::VolumeDisc& disc, u64 offset, u32 address,
                     u32 length, const DiscIO::Partition& partition)
{
  if (!length)
    return true;
  u8* const out = mem_get_pointer_for_range(&system.GetMemory(), address, length);
  if (!out)
  {
    PanicAlert("Invalid range in a disc read. %u bytes to %#010x", length, address);
    return false;
  }
  if (disc.Read(offset, length, out, partition))
    return true;
  ERROR_LOG(BOOT, "Could not read %u bytes of the disc at %#" PRIx64, length, offset);
  return false;
}

static void ReadDiscID(Core::System& system, const DiscIO::VolumeDisc& disc)
{
  // Transition out of the DiscIdNotRead state (which the drive should be in at this point,
  // on the assumption that this is only used for the first read)
  if (ReadDisc(system, disc, 0, 0x00000000, 0x20, DiscIO::PARTITION_NONE))
    dvdi_set_drive_state(&system.GetDVDInterface(), DVD::DriveState::ReadyNoReadsMade);
}

static void RunFunction(Core::System& system, u32 address)
{
  power_pc_t* const power_pc = system.GetPowerPC();
  auto& ppc_state = power_pc->ppc_state;

  ppc_state.pc = address;
  LR(ppc_state) = 0x00;

  while (ppc_state.pc != 0x00)
    ppc_single_step(power_pc);
}

void boot_setup_msr(Core::System& system)
{
  // 0x0002032
  auto& ppc_state = system.GetPPCState();
  ppc_state.msr.RI = 1;
  ppc_state.msr.DR = 1;
  ppc_state.msr.IR = 1;
  ppc_state.msr.FP = 1;
  ppc_msr_updated(system.GetPowerPC());
}

void boot_setup_hid(Core::System& system, bool is_wii)
{
  auto& ppc_state = system.GetPPCState();

  // HID0 is 0x0011c464 on GC, 0x0011c664 on Wii
  HID0(ppc_state).BHT = 1;
  HID0(ppc_state).BTIC = 1;
  HID0(ppc_state).DCFA = 1;
  if (is_wii)
    HID0(ppc_state).SPD = 1;
  HID0(ppc_state).DCFI = 1;
  HID0(ppc_state).DCE = 1;
  // Note that Datel titles will fail to boot if the instruction cache is not enabled; see
  // https://bugs.dolphin-emu.org/issues/8223
  HID0(ppc_state).ICE = 1;
  HID0(ppc_state).NHR = 1;
  HID0(ppc_state).DPM = 1;

  // HID1 is initialized in PowerPC.cpp to 0x80000000
  // HID2 is 0xe0000000
  HID2(ppc_state).PSE = 1;
  HID2(ppc_state).WPE = 1;
  HID2(ppc_state).LSQE = 1;

  // HID4 is 0 on GC and 0x83900000 on Wii
  if (is_wii)
  {
    HID4(ppc_state).L2CFI = 1;
    HID4(ppc_state).LPE = 1;
    HID4(ppc_state).ST0 = 1;
    HID4(ppc_state).SBE = 1;
    HID4(ppc_state).reserved_3 = 1;
  }
}

void boot_setup_bat(Core::System& system, bool is_wii)
{
  auto& ppc_state = system.GetPPCState();
  ppc_state.spr[SPR_IBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_IBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_DBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT1U] = 0xc0001fff;
  ppc_state.spr[SPR_DBAT1L] = 0x0000002a;
  if (is_wii)
  {
    ppc_state.spr[SPR_IBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_IBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_DBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT5U] = 0xd0001fff;
    ppc_state.spr[SPR_DBAT5L] = 0x1000002a;
    HID4(ppc_state).SBE = 1;
  }

  auto& mmu = system.GetMMU();
  mmu_dbat_updated(&mmu, true);
  mmu_ibat_updated(&mmu, true);
}

static bool RunApploader(Core::System& system, bool is_wii, const DiscIO::VolumeDisc& volume)
{
  const DiscIO::Partition partition = volume.GetGamePartition();

  // Load Apploader to Memory - The apploader is hardcoded to begin at 0x2440 on the disc,
  // but the size can differ between discs. Compare with YAGCD chap 13.
  constexpr u32 offset = 0x2440;
  u32 entry_value, size_value, trailer_value;
  if (!volume.ReadSwapped<u32>(offset + 0x10, partition, &entry_value) ||
      !volume.ReadSwapped<u32>(offset + 0x14, partition, &size_value) ||
      !volume.ReadSwapped<u32>(offset + 0x18, partition, &trailer_value) ||
      entry_value == UINT32_MAX || size_value + trailer_value == UINT32_MAX)
  {
    INFO_LOG(BOOT, "Invalid apploader. Your disc image is probably corrupted.");
    return false;
  }
  ReadDisc(system, volume, offset + 0x20, 0x01200000, size_value + trailer_value, partition);

  // TODO - Make Apploader(or just RunFunction()) debuggable!!!

  auto& ppc_state = system.GetPPCState();
  auto& mmu = system.GetMMU();

  // Call iAppLoaderEntry.
  DEBUG_LOG(BOOT, "Call iAppLoaderEntry");
  const u32 iAppLoaderFuncAddr = is_wii ? 0x80004000 : 0x80003100;
  ppc_state.gpr[3] = iAppLoaderFuncAddr + 0;
  ppc_state.gpr[4] = iAppLoaderFuncAddr + 4;
  ppc_state.gpr[5] = iAppLoaderFuncAddr + 8;
  RunFunction(system, entry_value);
  const u32 iAppLoaderInit = mmu_read_u32(&mmu, iAppLoaderFuncAddr + 0);
  const u32 iAppLoaderMain = mmu_read_u32(&mmu, iAppLoaderFuncAddr + 4);
  const u32 iAppLoaderClose = mmu_read_u32(&mmu, iAppLoaderFuncAddr + 8);

  // iAppLoaderInit
  DEBUG_LOG(BOOT, "Call iAppLoaderInit");
  mmu_host_write_u32(0x4E800020, 0x81300000);                   // Write BLR
  HLE::Patch(system, 0x81300000, "AppLoaderReport");            // HLE OSReport for Apploader
  ppc_state.gpr[3] = 0x81300000;
  RunFunction(system, iAppLoaderInit);

  // iAppLoaderMain - Here we load the apploader, the DOL (the exe) and the FST (filesystem).
  // To give you an idea about where the stuff is located on the disc take a look at yagcd
  // ch 13.
  DEBUG_LOG(BOOT, "Call iAppLoaderMain");

  ppc_state.gpr[3] = 0x81300004;
  ppc_state.gpr[4] = 0x81300008;
  ppc_state.gpr[5] = 0x8130000c;

  RunFunction(system, iAppLoaderMain);

  // iAppLoaderMain returns 1 if the pointers in R3/R4/R5 were filled with values for DVD copy
  // Typical behaviour is doing it once for each section defined in the DOL header. Some unlicensed
  // titles don't have a properly constructed DOL and maintain a table of these values in apploader.
  // iAppLoaderMain returns 0 when there are no more sections to copy.
  while (ppc_state.gpr[3] != 0x00)
  {
    const u32 ram_address = mmu_read_u32(&mmu, 0x81300004);
    const u32 length = mmu_read_u32(&mmu, 0x81300008);
    const u32 dvd_offset = mmu_read_u32(&mmu, 0x8130000c) << (is_wii ? 2 : 0);

    INFO_LOG(BOOT, "DVDRead: offset: %08x   memOffset: %08x   length: %u", dvd_offset, ram_address,
             length);
    ReadDisc(system, volume, dvd_offset, ram_address, length, partition);

    ppc_state.gpr[3] = 0x81300004;
    ppc_state.gpr[4] = 0x81300008;
    ppc_state.gpr[5] = 0x8130000c;

    RunFunction(system, iAppLoaderMain);
  }

  // iAppLoaderClose
  DEBUG_LOG(BOOT, "call iAppLoaderClose");
  RunFunction(system, iAppLoaderClose);
  HLE::UnPatch(system, "AppLoaderReport");

  // return
  ppc_state.pc = ppc_state.gpr[3];

  if (system.IsTriforce())
  {
    auto& memory = system.GetMemory();

    AMMediaboard::InitDIMM(volume);

    // Triforce disc register obfuscation
    AMMediaboard::InitKeys(mem_read_u32(&memory, 0), mem_read_u32(&memory, 4),
                           mem_read_u32(&memory, 8));
    AMMediaboard::FirmwareMap(false);
  }

  return true;
}

void boot_setup_gc_memory(Core::System& system)
{
  auto& memory = system.GetMemory();

  // Booted from bootrom. 0xE5207C22 = booted from jtag
  mmu_host_write_u32(0x0D15EA5E, 0x80000020);

  // Physical Memory Size (24MB on retail)
  mmu_host_write_u32(memory.ram_size_real, 0x80000028);

  // Console type - DevKit  (retail ID == 0x00000003) see YAGCD 4.2.1.1.2
  // TODO: determine why some games fail when using a retail ID.
  // (Seem to take different EXI paths, see Ikaruga for example)
  const u32 console_type = static_cast<u32>(Core::ConsoleType::LatestDevkit);
  mmu_host_write_u32(console_type, 0x8000002C);

  // Fake the VI Init of the IPL (YAGCD 4.2.1.4)
  mmu_host_write_u32(disc_region_is_ntsc(g_core_config.region) ? 0 : 1, 0x800000CC);

  // ARAM Size. 16MB main + 4/16/32MB external. (retail consoles have no external ARAM)
  mmu_host_write_u32(0x01000000, 0x800000d0);

  mmu_host_write_u32(0x09a7ec80, 0x800000F8);  // Bus Clock Speed
  mmu_host_write_u32(0x1cf7c580, 0x800000FC);  // CPU Clock Speed

  mmu_host_write_u32(0x4c000064, 0x80000300);  // Write default DSI Handler: rfi
  mmu_host_write_u32(0x4c000064, 0x80000800);  // Write default FPU Handler: rfi
  mmu_host_write_u32(0x4c000064,
                     0x80000C00);  // Write default Syscall Handler: rfi

  PresetTimeBaseTicks(system);

  // HIO checks this
  // mmu_host_write_u16(0x8200, 0x000030e6);   // Console type
}

// __________________________________________________________________________________________________
// GameCube Bootstrap 2 HLE:
// copy the apploader to 0x81200000
// execute the apploader, function by function, using the above utility.
bool boot_disc_gc(Core::System& system, const DiscIO::VolumeDisc& volume)
{
  INFO_LOG(BOOT, "Faking GC BS2...");

  auto& ppc_state = system.GetPPCState();

  boot_setup_msr(system);
  boot_setup_hid(system, /*is_wii*/ false);
  boot_setup_bat(system, /*is_wii*/ false);

  boot_setup_gc_memory(system);

  // Datel titles don't initialize the postMatrices, but they have dual-texture coordinate
  // transformation enabled. We initialize all of xfmem to 0, which results in everything using
  // a texture coordinate of (0, 0), breaking textures. Normally the IPL will initialize the last
  // entry to the identity matrix, but the whole point of BS2 EMU is that it skips the IPL, so we
  // need to do this initialization ourselves.
  xfmem.postMatrices[0x3d * 4 + 0] = 1.0f;
  xfmem.postMatrices[0x3e * 4 + 1] = 1.0f;
  xfmem.postMatrices[0x3f * 4 + 2] = 1.0f;
  g_vertex_manager->Flush();
  xf_state_t* const xf_state = &system.GetXFState();
  xf_state_invalidate_range(xf_state, XFMEM_POSTMATRICES + 0x3d * 4, XFMEM_POSTMATRICES_END);

  ReadDiscID(system, volume);

  auto& memory = system.GetMemory();
  bool streaming = mem_read_u8(&memory, 0x80000008);
  if (streaming)
  {
    u8 streaming_size = mem_read_u8(&memory, 0x80000009);
    // If the streaming buffer size is 0, then BS2 uses a default size of 10 instead.
    // No known game uses a size other than the default.
    if (streaming_size == 0)
      streaming_size = 10;
    dvdi_audio_buffer_config(&system.GetDVDInterface(), true, streaming_size);
  }
  else
  {
    dvdi_audio_buffer_config(&system.GetDVDInterface(), false, 0);
  }

  const bool ntsc = disc_region_is_ntsc(g_core_config.region);

  // Setup pointers like real BS2 does

  // StackPointer, used to be set to 0x816ffff0
  ppc_state.gpr[1] = ntsc ? 0x81566550 : 0x815edca8;
  // Global pointer to Small Data Area 2 Base (haven't seen anything use it...meh)
  ppc_state.gpr[2] = ntsc ? 0x81465cc0 : 0x814b5b20;
  // Global pointer to Small Data Area Base (Luigi's Mansion's apploader uses it)
  ppc_state.gpr[13] = ntsc ? 0x81465320 : 0x814b4fc0;

  return RunApploader(system, /*is_wii*/ false, volume);
}

// Create title directories for the system menu (if needed).
//
// Normally, this is automatically done by ES when the System Menu is installed,
// but we cannot rely on this because we don't require any system titles to be installed.
static void CreateSystemMenuTitleDirs(Core::System& system)
{
  system.GetIOS()->GetESCore().CreateTitleDirectories(Titles::SYSTEM_MENU, IOS::SYSMENU_GID);
}

// A file of the system menu's on the NAND, made when it is not there
static IOS::HLE::FS::FileHandle OpenSystemMenuFile(Core::System& system, const char* name)
{
  constexpr IOS::HLE::FS::Mode rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  char path[COMMON_NAND_PATH_SIZE];
  CreateSystemMenuTitleDirs(system);
  common_nand_title_data_file_path(Titles::SYSTEM_MENU, name, path, sizeof(path));
  return system.GetIOS()->GetFS()->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, path,
                                                     {rw_mode, rw_mode, rw_mode});
}

static void UpdateStateFlags(Core::System& system, bool disc)
{
  wii_state_flags_t state{};
  const auto file = OpenSystemMenuFile(system, WII_STATE);
  if (!file)
    return;
  if (file.GetSize() == sizeof(state))
    (void)file.Read(&state, 1);
  wii_state_flags_set(&state, disc);
  (void)file.Seek(0, IOS::HLE::FS::SeekMode::Set);
  (void)file.Write(&state, 1);
}

bool boot_setup_wii_memory(Core::System& system, IOS::HLE::IOSC::ConsoleType console_type)
{
  const auto fs = system.GetIOS()->GetFS();
  char path[COMMON_NAND_PATH_SIZE];
  settings_writer_t setting;

  CreateSystemMenuTitleDirs(system);
  common_nand_title_data_file_path(Titles::SYSTEM_MENU, WII_SETTING, path, sizeof(path));
  {
    settings_buffer_t old;
    const auto file =
        fs->OpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, path, IOS::HLE::FS::Mode::Read);
    const bool has_old = file && file.Read(old, sizeof(old));
    wii_setting_make(&setting, has_old ? old : nullptr, g_core_config.region,
                     config_get_bool(&MAIN_OVERRIDE_REGION_SETTINGS));
  }
  fs->Delete(IOS::SYSMENU_UID, IOS::SYSMENU_GID, path);

  const auto file = OpenSystemMenuFile(system, WII_SETTING);
  if (!file || !file.Write(setting.buffer, sizeof(setting.buffer)))
  {
    PanicAlert("SetupWiiMemory: Can't create setting.txt file");
    return false;
  }

  INFO_LOG(BOOT, "Setup Wii Memory...");
  wii_memory_init(&system.GetMemory(), setting.buffer,
                  console_type == IOS::HLE::IOSC::ConsoleType::RVT, g_core_config.region);
  return true;
}

static void WriteEmptyPlayRecord(Core::System& system)
{
  static constexpr u8 empty_record[0x80] = {};
  const auto file = OpenSystemMenuFile(system, "play_rec.dat");
  if (file)
    (void)file.Write(empty_record, sizeof(empty_record));
}

// __________________________________________________________________________________________________
// Wii Bootstrap 2 HLE:
// copy the apploader to 0x81200000
// execute the apploader
bool boot_disc_wii(Core::System& system, const DiscIO::VolumeDisc& volume)
{
  INFO_LOG(BOOT, "Faking Wii BS2...");
  if (volume.GetVolumeType() != DISC_PLATFORM_WII_DISC)
    return false;

  const DiscIO::Partition partition = volume.GetGamePartition();
  const IOS::ES::TMDReader tmd = volume.GetTMD(partition);

  if (!tmd.IsValid())
    return false;

  WriteEmptyPlayRecord(system);
  UpdateStateFlags(system, true);

  auto& memory = system.GetMemory();

  // The system menu clears the RTC flags.
  // However, the system menu also updates the disc cache when this happens; see
  // https://wiibrew.org/wiki/MX23L4005#DI and
  // https://wiibrew.org/wiki//title/00000001/00000002/data/cache.dat for details. If we clear the
  // RTC flags, then the system menu thinks the disc cache is up to date, and will show the wrong
  // disc in the disc channel (and reboot the first time the disc is opened)
  // ExpansionInterface::g_rtc_flags = 0;

  // While reading a disc, the system menu reads the first partition table
  // (0x20 bytes from 0x00040020) and stores a pointer to the data partition entry.
  // When launching the disc game, it copies the partition type and offset to 0x3194
  // and 0x3198 respectively.
  const DiscIO::Partition data_partition = volume.GetGamePartition();
  mem_write_u32(&memory, 0, 0x3194);
  mem_write_u32(&memory, static_cast<u32>(data_partition.offset >> 2), 0x3198);

  const s32 ios_override = config_get_int(&MAIN_OVERRIDE_BOOT_IOS);
  const u64 ios = ios_override >= 0 ? Titles::IOS(static_cast<u32>(ios_override)) : tmd.GetIOSId();

  const auto console_type = volume.GetTicket(data_partition).GetConsoleType();
  if (!boot_setup_wii_memory(system, console_type) || !system.GetIOS()->BootIOS(ios))
    return false;

  auto di = static_cast<IOS::HLE::DIDevice*>(system.GetIOS()->GetDeviceByName("/dev/di"));

  di->InitializeIfFirstTime();
  di->ChangePartition(data_partition);

  ReadDiscID(system, volume);

  // This is some kind of consistency check that is compared to the 0x00
  // values as the game boots. This location keeps the 4 byte ID for as long
  // as the game is running. The 6 byte ID at 0x00 is overwritten sometime
  // after this check during booting.
  ReadDisc(system, volume, 0, 0x3180, 4, partition);

  auto& ppc_state = system.GetPPCState();

  boot_setup_msr(system);
  boot_setup_hid(system, /*is_wii*/ true);
  boot_setup_bat(system, /*is_wii*/ true);

  mem_write_u32(&memory, 0x4c000064, 0x00000300);  // Write default DSI Handler:   rfi
  mem_write_u32(&memory, 0x4c000064, 0x00000800);  // Write default FPU Handler:   rfi
  mem_write_u32(&memory, 0x4c000064, 0x00000C00);  // Write default Syscall Handler: rfi

  ppc_state.gpr[1] = 0x816ffff0;  // StackPointer

  if (!RunApploader(system, /*is_wii*/ true, volume))
    return false;

  // The Apploader probably just overwrote values needed for RAM Override.  Run this again!
  IOS::HLE::RAMOverrideForIOSMemoryValues(memory, IOS::HLE::MemorySetupType::IOSReload);

  // Warning: This call will set incorrect running game metadata if our volume parameter
  // doesn't point to the same disc as the one that's inserted in the emulated disc drive!
  system.GetIOS()->GetESDevice()->DIVerify(tmd, volume.GetTicket(partition));

  return true;
}

bool boot_nand_title(Core::System& system, u64 title_id)
{
  auto* const es = system.GetIOS()->GetESDevice();
  auto console_type = IOS::HLE::IOSC::ConsoleType::Retail;

  UpdateStateFlags(system, false);

  const IOS::ES::TicketReader ticket = es->GetCore().FindSignedTicket(title_id);
  if (ticket.IsValid())
    console_type = ticket.GetConsoleType();
  else
    ERROR_LOG(BOOT, "No ticket was found for %016" PRIx64, title_id);
  boot_setup_wii_memory(system, console_type);
  return es->LaunchTitle(title_id);
}

bool boot_wad(Core::System& system, const DiscIO::VolumeWAD& wad)
{
  if (!WiiUtils::InstallWAD(*system.GetIOS(), wad, WiiUtils::InstallType::Temporary))
  {
    PanicAlert("Cannot boot this WAD because it could not be installed to the NAND.");
    return false;
  }
  return boot_nand_title(system, wad.GetTMD().GetTitleId());
}
