// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/SettingsHandler.h"

#include "Core/Boot/Boot.h"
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

#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"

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

void CBoot::RunFunction(Core::System& system, u32 address)
{
  power_pc_t* const power_pc = system.GetPowerPC();
  auto& ppc_state = power_pc->ppc_state;

  ppc_state.pc = address;
  LR(ppc_state) = 0x00;

  while (ppc_state.pc != 0x00)
    ppc_single_step(power_pc);
}

void CBoot::SetupMSR(Core::System& system)
{
  // 0x0002032
  auto& ppc_state = system.GetPPCState();
  ppc_state.msr.RI = 1;
  ppc_state.msr.DR = 1;
  ppc_state.msr.IR = 1;
  ppc_state.msr.FP = 1;
  ppc_msr_updated(system.GetPowerPC());
}

void CBoot::SetupHID(PowerPC::PowerPCState& ppc_state, bool is_wii)
{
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

void CBoot::SetupBAT(Core::System& system, bool is_wii)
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

bool CBoot::RunApploader(Core::System& system, bool is_wii, const DiscIO::VolumeDisc& volume)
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
  DVDRead(system, volume, offset + 0x20, 0x01200000, size_value + trailer_value, partition);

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
    DVDRead(system, volume, dvd_offset, ram_address, length, partition);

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

void CBoot::SetupGCMemory(Core::System& system)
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
  mmu_host_write_u32(DiscIO::IsNTSC(SConfig::GetInstance().m_region) ? 0 : 1, 0x800000CC);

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
bool CBoot::EmulatedBS2_GC(Core::System& system, const DiscIO::VolumeDisc& volume)
{
  INFO_LOG(BOOT, "Faking GC BS2...");

  auto& ppc_state = system.GetPPCState();

  SetupMSR(system);
  SetupHID(ppc_state, /*is_wii*/ false);
  SetupBAT(system, /*is_wii*/ false);

  SetupGCMemory(system);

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

  DVDReadDiscID(system, volume, 0x00000000);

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

  const bool ntsc = DiscIO::IsNTSC(SConfig::GetInstance().m_region);

  // Setup pointers like real BS2 does

  // StackPointer, used to be set to 0x816ffff0
  ppc_state.gpr[1] = ntsc ? 0x81566550 : 0x815edca8;
  // Global pointer to Small Data Area 2 Base (haven't seen anything use it...meh)
  ppc_state.gpr[2] = ntsc ? 0x81465cc0 : 0x814b5b20;
  // Global pointer to Small Data Area Base (Luigi's Mansion's apploader uses it)
  ppc_state.gpr[13] = ntsc ? 0x81465320 : 0x814b4fc0;

  return RunApploader(system, /*is_wii*/ false, volume);
}

static DiscIO::Region CodeRegion(char c)
{
  switch (c)
  {
  case 'J':  // Japan
  case 'T':  // Taiwan
    return DiscIO::Region::NTSC_J;
  case 'B':  // Brazil
  case 'M':  // Middle East
  case 'R':  // Argentina
  case 'S':  // ???
  case 'U':  // USA
  case 'W':  // ???
    return DiscIO::Region::NTSC_U;
  case 'A':  // Australia
  case 'E':  // Europe
    return DiscIO::Region::PAL;
  case 'K':  // Korea
    return DiscIO::Region::NTSC_K;
  default:
    return DiscIO::Region::Unknown;
  }
}

bool CBoot::SetupWiiMemory(Core::System& system, IOS::HLE::IOSC::ConsoleType console_type)
{
  static const struct
  {
    DiscIO::Region region;
    const char* area;
    const char* video;
    const char* game;
    const char* code;
  } region_settings[] = {{DiscIO::Region::NTSC_J, "JPN", "NTSC", "JP", "LJH"},
                         {DiscIO::Region::NTSC_U, "USA", "NTSC", "US", "LU"},
                         {DiscIO::Region::PAL, "EUR", "PAL", "EU", "LEH"},
                         {DiscIO::Region::NTSC_K, "KOR", "NTSC", "KR", "LKH"}};
  // The settings, the region's defaults unless setting.txt has them for this region
  struct
  {
    char area[SETTINGS_VALUE_SIZE];
    char video[SETTINGS_VALUE_SIZE];
    char game[SETTINGS_VALUE_SIZE];
    char code[SETTINGS_VALUE_SIZE];
  } region_setting = {};
  const char* default_area = "";
  for (size_t i = 0; i < sizeof(region_settings) / sizeof(region_settings[0]); i++)
  {
    if (region_settings[i].region == SConfig::GetInstance().m_region)
    {
      std::snprintf(region_setting.area, sizeof(region_setting.area), "%s",
                    region_settings[i].area);
      std::snprintf(region_setting.video, sizeof(region_setting.video), "%s",
                    region_settings[i].video);
      std::snprintf(region_setting.game, sizeof(region_setting.game), "%s",
                    region_settings[i].game);
      std::snprintf(region_setting.code, sizeof(region_setting.code), "%s",
                    region_settings[i].code);
      default_area = region_settings[i].area;
      break;
    }
  }

  char serno[SETTINGS_VALUE_SIZE] = "";
  char model[SETTINGS_VALUE_SIZE];
  std::snprintf(model, sizeof(model), "RVL-001(%s)", default_area);
  CreateSystemMenuTitleDirs();
  char settings_file_path[COMMON_NAND_PATH_SIZE];
  common_nand_title_data_file_path(Titles::SYSTEM_MENU, WII_SETTING, settings_file_path,
                               sizeof(settings_file_path));

  const auto fs = system.GetIOS()->GetFS();
  {
    settings_buffer_t data;
    const auto file = fs->OpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, settings_file_path,
                                   IOS::HLE::FS::Mode::Read);
    if (file && file.Read(data, sizeof(data)))
    {
      settings_reader_t settings_reader;
      settings_reader_init(&settings_reader, data);
      settings_reader_get(&settings_reader, "SERNO", serno, sizeof(serno));
      settings_reader_get(&settings_reader, "MODEL", model, sizeof(model));

      bool region_matches = false;
      if (config_get_bool(&Config::MAIN_OVERRIDE_REGION_SETTINGS))
      {
        region_matches = true;
      }
      else
      {
        char code[SETTINGS_VALUE_SIZE];
        settings_reader_get(&settings_reader, "CODE", code, sizeof(code));
        if (std::strlen(code) >= 2 && CodeRegion(code[1]) == SConfig::GetInstance().m_region)
          region_matches = true;
      }

      if (region_matches)
      {
        settings_reader_get(&settings_reader, "AREA", region_setting.area,
                            sizeof(region_setting.area));
        settings_reader_get(&settings_reader, "VIDEO", region_setting.video,
                            sizeof(region_setting.video));
        settings_reader_get(&settings_reader, "GAME", region_setting.game,
                            sizeof(region_setting.game));
        settings_reader_get(&settings_reader, "CODE", region_setting.code,
                            sizeof(region_setting.code));
      }
      else
      {
        // The model keeps its name and takes the region's area in its parentheses.
        char* const parenthesis = std::strchr(model, '(');
        if (parenthesis)
        {
          const size_t prefix_size = static_cast<size_t>(parenthesis - model);
          std::snprintf(parenthesis, sizeof(model) - prefix_size, "(%s)", region_setting.area);
        }
      }
    }
  }
  fs->Delete(IOS::SYSMENU_UID, IOS::SYSMENU_GID, settings_file_path);

  if (!serno[0] || !std::strcmp(serno, "000000000"))
  {
    settings_generate_serial_number(serno, sizeof(serno));
    INFO_LOG(BOOT, "No previous serial number found, generated one instead: %s", serno);
  }
  else
  {
    INFO_LOG(BOOT, "Using serial number: %s", serno);
  }

  settings_writer_t settings_writer;
  settings_writer_init(&settings_writer);
  settings_writer_add(&settings_writer, "AREA", region_setting.area);
  settings_writer_add(&settings_writer, "MODEL", model);
  settings_writer_add(&settings_writer, "DVD", "0");
  settings_writer_add(&settings_writer, "MPCH", "0x7FFE");
  settings_writer_add(&settings_writer, "CODE", region_setting.code);
  settings_writer_add(&settings_writer, "SERNO", serno);
  settings_writer_add(&settings_writer, "VIDEO", region_setting.video);
  settings_writer_add(&settings_writer, "GAME", region_setting.game);

  constexpr IOS::HLE::FS::Mode rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  const auto settings_file = fs->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID,
                                                   settings_file_path, {rw_mode, rw_mode, rw_mode});
  if (!settings_file ||
      !settings_file.Write(settings_writer.buffer, sizeof(settings_writer.buffer)))
  {
    PanicAlert("SetupWiiMemory: Can't create setting.txt file");
    return false;
  }

  auto& memory = system.GetMemory();

  // Write the 256 byte setting.txt to memory.
  mem_copy_to_emu(&memory, 0x3800, settings_writer.buffer, sizeof(settings_writer.buffer));

  INFO_LOG(BOOT, "Setup Wii Memory...");

  /*
  Set hardcoded global variables to Wii memory. These are partly collected from
  WiiBrew. These values are needed for the games to function correctly. A few
  values in this region will also be placed here by the game as it boots.
  They are:
  0x80000038  Start of FST
  0x8000003c  Size of FST Size
  0x80000060  Copyright code
  */

  mem_write_u32(&memory, 0x0D15EA5E, 0x00000020);            // Another magic word
  mem_write_u32(&memory, 0x00000001, 0x00000024);            // Unknown
  mem_write_u32(&memory, memory.ram_size_real, 0x00000028);  // MEM1 size 24MB
  const Core::ConsoleType board_model = console_type == IOS::HLE::IOSC::ConsoleType::RVT ?
                                            Core::ConsoleType::NDEV2_1 :
                                            Core::ConsoleType::RVL_Retail3;
  mem_write_u32(&memory, static_cast<u32>(board_model), 0x0000002c);  // Board Model
  mem_write_u32(&memory, 0x00000000, 0x00000030);                     // Init
  mem_write_u32(&memory, 0x817FEC60, 0x00000034);                     // Init
  // 38, 3C should get start, size of FST through apploader
  mem_write_u32(&memory, 0x8008f7b8, 0x000000e4);  // Thread Init
  mem_write_u32(&memory, memory.ram_size_real,
                0x000000f0);                       // "Simulated memory size" (debug mode?)
  mem_write_u32(&memory, 0x8179b500, 0x000000f4);  // __start
  mem_write_u32(&memory, 0x0e7be2c0, 0x000000f8);  // Bus speed
  mem_write_u32(&memory, 0x2B73A840, 0x000000fc);  // CPU speed
  mem_write_u16(&memory, 0x0000, 0x000030e6);      // Console type
  mem_write_u32(&memory, 0x00000000, 0x000030c0);  // EXI
  mem_write_u32(&memory, 0x00000000, 0x000030c4);  // EXI
  mem_write_u32(&memory, 0x00000000, 0x000030dc);  // Time
  mem_write_u32(&memory, 0xffffffff, 0x000030d8);  // Unknown, set by any official NAND title
  mem_write_u16(&memory, 0x8201, 0x000030e6);      // Dev console / debug capable
  mem_write_u32(&memory, 0x00000000, 0x000030f0);  // Apploader

  // During the boot process, 0x315c is first set to 0xdeadbeef by IOS
  // in the boot_ppc syscall. The value is then partly overwritten by SDK titles.
  // Two bytes at 0x315e are used to indicate the "devkit boot program version".
  // It is only written to by the system menu, so we must do so here as well.
  //
  // 0x0113 appears to mean v1.13, which is the latest version.
  // It is fine to always use the latest value as apploaders work with all versions.
  mem_write_u16(&memory, 0x0113, 0x0000315e);

  mem_write_u8(&memory, 0x80, 0x0000315c);         // OSInit
  mem_write_u16(&memory, 0x0000, 0x000030e0);      // PADInit
  mem_write_u32(&memory, 0x80000000, 0x00003184);  // GameID Address

  // Fake the VI Init of the IPL
  mem_write_u32(&memory, DiscIO::IsNTSC(SConfig::GetInstance().m_region) ? 0 : 1, 0x000000CC);

  // Clear exception handler. Why? Don't we begin with only zeros?
  for (int i = 0x3000; i <= 0x3038; i += 4)
  {
    mem_write_u32(&memory, 0x00000000, i);
  }

  return true;
}

static void WriteEmptyPlayRecord()
{
  CreateSystemMenuTitleDirs();
  char file_path[COMMON_NAND_PATH_SIZE];
  common_nand_title_data_file_path(Titles::SYSTEM_MENU, "play_rec.dat", file_path,
                                   sizeof(file_path));
  const auto fs = Core::System::GetInstance().GetIOS()->GetFS();
  constexpr IOS::HLE::FS::Mode rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  const auto playrec_file = fs->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, file_path,
                                                  {rw_mode, rw_mode, rw_mode});
  if (!playrec_file)
    return;
  std::vector<u8> empty_record(0x80);
  (void)playrec_file.Write(empty_record.data(), empty_record.size());
}

// __________________________________________________________________________________________________
// Wii Bootstrap 2 HLE:
// copy the apploader to 0x81200000
// execute the apploader
bool CBoot::EmulatedBS2_Wii(Core::System& system, const DiscIO::VolumeDisc& volume)
{
  INFO_LOG(BOOT, "Faking Wii BS2...");
  if (volume.GetVolumeType() != DiscIO::Platform::WiiDisc)
    return false;

  const DiscIO::Partition partition = volume.GetGamePartition();
  const IOS::ES::TMDReader tmd = volume.GetTMD(partition);

  if (!tmd.IsValid())
    return false;

  WriteEmptyPlayRecord();
  UpdateStateFlags([](StateFlags* state) {
    state->flags = 0xc1;
    state->type = 0xff;
    state->discstate = 0x01;
  });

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

  const s32 ios_override = config_get_int(&Config::MAIN_OVERRIDE_BOOT_IOS);
  const u64 ios = ios_override >= 0 ? Titles::IOS(static_cast<u32>(ios_override)) : tmd.GetIOSId();

  const auto console_type = volume.GetTicket(data_partition).GetConsoleType();
  if (!SetupWiiMemory(system, console_type) || !system.GetIOS()->BootIOS(ios))
    return false;

  auto di = static_cast<IOS::HLE::DIDevice*>(system.GetIOS()->GetDeviceByName("/dev/di"));

  di->InitializeIfFirstTime();
  di->ChangePartition(data_partition);

  DVDReadDiscID(system, volume, 0x00000000);

  // This is some kind of consistency check that is compared to the 0x00
  // values as the game boots. This location keeps the 4 byte ID for as long
  // as the game is running. The 6 byte ID at 0x00 is overwritten sometime
  // after this check during booting.
  DVDRead(system, volume, 0, 0x3180, 4, partition);

  auto& ppc_state = system.GetPPCState();

  SetupMSR(system);
  SetupHID(ppc_state, /*is_wii*/ true);
  SetupBAT(system, /*is_wii*/ true);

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

// Returns true if apploader has run successfully. If is_wii is true, the disc
// that volume refers to must currently be inserted into the emulated disc drive.
bool CBoot::EmulatedBS2(Core::System& system, bool is_wii, const DiscIO::VolumeDisc& volume)
{
  return is_wii ? EmulatedBS2_Wii(system, volume) : EmulatedBS2_GC(system, volume);
}
