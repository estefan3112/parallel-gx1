// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Boot/Boot.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"

#include "Core/CommonTitles.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeWad.h"

// Inserts a disc into the emulated disc drive and returns a pointer to it.
// The returned pointer must only be used while we are still booting,
// because DVDThread can do whatever it wants to the disc after that.
// Takes disc.
static const DiscIO::VolumeDisc* SetDisc(dvd_interface_t& dvd_interface, DiscIO::VolumeDisc* disc,
                                         const path_list_t* auto_disc_change_paths = nullptr)
{
  // No list means no disc changes, as an empty one does.
  path_list_t none;
  path_list_init(&none);
  dvdi_set_disc(&dvd_interface, disc, auto_disc_change_paths ? auto_disc_change_paths : &none);
  return disc;
}

bool CBoot::DVDRead(Core::System& system, const DiscIO::VolumeDisc& disc, u64 dvd_offset,
                    u32 output_address, u32 length, const DiscIO::Partition& partition)
{
  std::vector<u8> buffer(length);
  if (!disc.Read(dvd_offset, length, buffer.data(), partition))
    return false;

  auto& memory = system.GetMemory();
  mem_copy_to_emu(&memory, output_address, buffer.data(), length);
  return true;
}

bool CBoot::DVDReadDiscID(Core::System& system, const DiscIO::VolumeDisc& disc, u32 output_address)
{
  u8 buffer[0x20];
  if (!disc.Read(0, ARRAY_SIZE(buffer), buffer, DiscIO::PARTITION_NONE))
    return false;

  auto& memory = system.GetMemory();
  mem_copy_to_emu(&memory, output_address, buffer, ARRAY_SIZE(buffer));

  // Transition out of the DiscIdNotRead state (which the drive should be in at this point,
  // on the assumption that this is only used for the first read)
  dvdi_set_drive_state(&system.GetDVDInterface(), DVD::DriveState::ReadyNoReadsMade);
  return true;
}

// If ipl.bin is not found, this function does *some* of what BS1 does:
// loading IPL(BS2) and jumping to it.
// It does not initialize the hardware or anything else like BS1 does.
bool CBoot::Load_BS2(Core::System& system, const char* boot_rom_filename)
{
  // CRC32 hashes of the IPL file, obtained from Redump
  // DOL-001(USA) / DOL-001(JPN) / DOT-001 / SL-GC10 (NTSC Revision 1.0)
  constexpr u32 NTSC_v1_0 = 0x6DAC1F2A;
  // DOL-001(USA) / DOL-001(JPN) / DOT-001 (NTSC Revision 1.1)
  constexpr u32 NTSC_v1_1 = 0xD5E6FEEA;
  // DOL-001(USA) / DOL-001(JPN) (NTSC Revision 1.2)
  constexpr u32 NTSC_v1_2_001 = 0xD235E3F9;
  // DOL-101(USA) / DOL-101(JPN) (NTSC Revision 1.2)
  constexpr u32 NTSC_v1_2_101 = 0x86573808;
  // DOL-002(BRA) (MPAL Revision 1.1)
  constexpr u32 MPAL_v1_1 = 0x667D0B64;
  // DOL-001(EUR) / DOT-001P (PAL Revision 1.0)
  constexpr u32 PAL_v1_0 = 0x4F319F43;
  // DOL-101(EUR) (PAL Revision 1.2)
  constexpr u32 PAL_v1_2 = 0xAD1B7F16;
  // Triforce Arcade IPL (DEV Revision 1.0)
  constexpr u32 Triforce = 0xD1883221;

  // Load the IPL ROM dump, limited to 2MiB which is the size of the official IPLs.
  constexpr size_t max_ipl_size = 2 * 1024 * 1024;
  // a copy, as the descrambler rewrites it
  u8* data;
  size_t data_size;
  {
    RFILE* const file = rfile_open(boot_rom_filename, "rb");
    if (!file)
      return false;

    data_size = static_cast<size_t>(std::min<u64>(rfile_size(file), max_ipl_size));
    data = static_cast<u8*>(std::malloc(data_size ? data_size : 1));
    const bool read = data && rfile_read(file, data, data_size);
    rfile_close(file);
    if (!read)
    {
      std::free(data);
      return false;
    }
  }

  const u32 ipl_hash = common_crc32_compute(data, data_size);
  bool known_ipl = false;
  bool pal_ipl = false;
  switch (ipl_hash)
  {
  case NTSC_v1_0:
  case NTSC_v1_1:
  case NTSC_v1_2_001:
  case NTSC_v1_2_101:
  case MPAL_v1_1:
    known_ipl = true;
    break;
  case PAL_v1_0:
  case PAL_v1_2:
    pal_ipl = true;
    known_ipl = true;
    break;
  case Triforce:
    known_ipl = true;
    break;
  default:
    PanicAlert("The IPL file is not a known good dump. (CRC32: %x)", ipl_hash);
    break;
  }

  const disc_region_t boot_region = g_core_config.region;
  if (known_ipl && pal_ipl != (boot_region == DISC_REGION_PAL))
  {
    PanicAlert("%s IPL found in %s directory. The disc might not be recognized",
               pal_ipl ? "PAL" : "NTSC", main_region_directory(boot_region, false));
  }

  // Run the descrambler over the encrypted section containing BS1/BS2
  if (data_size > 0x100)
  {
    ExpansionInterface::CEXIIPL::Descrambler(
        data + 0x100, static_cast<u32>(std::min<size_t>(data_size - 0x100, 0x1AFE00)));
  }

  // TODO: Execution is supposed to start at 0xFFF00000, not 0x81200000;
  // copying the initial boot code to 0x81200000 is a hack.
  // For now, HLE the first few instructions and start at 0x81200150
  // to work around this.
  auto& memory = system.GetMemory();
  if (data_size > 0x100)
    mem_copy_to_emu(&memory, 0x01200000, data + 0x100, std::min<size_t>(data_size - 0x100, 0x700));
  if (data_size > 0x820)
    mem_copy_to_emu(&memory, 0x01300000, data + 0x820,
                    std::min<size_t>(data_size - 0x820, 0x1AFE00));
  std::free(data);

  auto& ppc_state = system.GetPPCState();
  ppc_state.gpr[3] = 0xfff0001f;
  ppc_state.gpr[4] = 0x00002030;
  ppc_state.gpr[5] = 0x0000009c;

  ppc_state.msr.FP = 1;
  ppc_state.msr.DR = 1;
  ppc_state.msr.IR = 1;

  ppc_state.spr[SPR_HID0] = 0x0011c464;
  ppc_state.spr[SPR_IBAT3U] = 0xfff0001f;
  ppc_state.spr[SPR_IBAT3L] = 0xfff00001;
  ppc_state.spr[SPR_DBAT3U] = 0xfff0001f;
  ppc_state.spr[SPR_DBAT3L] = 0xfff00001;
  SetupBAT(system, /*is_wii*/ false);

  if (ipl_hash == Triforce)
  {
    HLE::Patch(system, 0x813048B8, "OSReport");
    HLE::Patch(system, 0x8130095C, "OSReport");  // Apploader

    AMMediaboard::FirmwareMap(true);
  }

  ppc_state.pc = 0x81200150;

  ppc_msr_updated(system.GetPowerPC());

  return true;
}

static void SetDefaultDisc(dvd_interface_t& dvd_interface)
{
  char* const default_iso = config_get_string(&MAIN_DEFAULT_ISO);
  if (*default_iso)
    SetDisc(dvd_interface, DiscIO::CreateDiscForCore(default_iso));
  std::free(default_iso);
}

static void CopyDefaultExceptionHandlers(Core::System& system)
{
  constexpr u32 EXCEPTION_HANDLER_ADDRESSES[] = {0x00000100, 0x00000200, 0x00000300, 0x00000400,
                                                 0x00000500, 0x00000600, 0x00000700, 0x00000800,
                                                 0x00000900, 0x00000C00, 0x00000D00, 0x00000F00,
                                                 0x00001300, 0x00001400, 0x00001700};

  auto& memory = system.GetMemory();
  constexpr u32 RFI_INSTRUCTION = 0x4C000064;
  for (const u32 address : EXCEPTION_HANDLER_ADDRESSES)
    mem_write_u32(&memory, RFI_INSTRUCTION, address);
}

void CBoot::SetRunningGame(const DiscIO::Volume& volume, const DiscIO::Partition& partition)
{
  const bool game_partition = partition == volume.GetGamePartition();
  u64 title_id;
  u16 revision;
  if (!(game_partition ? volume.GetTitleID(&title_id) : volume.GetTitleID(partition, &title_id)))
    title_id = 0;
  if (!volume.GetRevision(game_partition ? DiscIO::PARTITION_NONE : partition, &revision))
    revision = 0;
  const std::string id = game_partition ? volume.GetGameID() : volume.GetGameID(partition);
  const std::string gametdb_id =
      game_partition ? volume.GetGameTDBID() : volume.GetGameTDBID(partition);
  core_game_set(id.c_str(), gametdb_id.c_str(), title_id, revision,
                volume.GetSimulatedMemorySize());
}

void CBoot::SetRunningGame(const IOS::ES::TMDReader& tmd, disc_platform_t platform)
{
  const u64 title_id = tmd.GetTitleId();

  // If we're launching a disc game, we want to read the revision from
  // the disc header instead of the TMD. They can differ.
  // (IOS HLE ES calls us with a TMDReader rather than a volume when launching
  // a disc game, because ES has no reason to be accessing the disc directly.)
  if (platform != DISC_PLATFORM_WII_WAD &&
      dvdi_update_running_game_metadata(&Core::System::GetInstance().GetDVDInterface(), &title_id))
    return;

  // If not launching a disc game, just read everything from the TMD.
  core_game_set(tmd.GetGameID().c_str(), tmd.GetGameTDBID().c_str(), title_id,
                tmd.GetTitleVersion(), 0);
}

void boot_set_running_disc(const disc_volume_t* disc)
{
  const DiscIO::Volume& volume = *DiscIO::FromC(disc);
  CBoot::SetRunningGame(volume, volume.GetGamePartition());
}

static void SetRunningTitle(const IOS::ES::TMDReader& tmd, disc_region_t* region)
{
  *region = tmd.GetRegion();
  Core::System::GetInstance().SetIsWii(true);
  CBoot::SetRunningGame(tmd, DISC_PLATFORM_WII_WAD);
}

bool boot_set_running_wad(const disc_volume_t* wad, disc_region_t* region)
{
  const IOS::ES::TMDReader& tmd = DiscIO::FromC(wad)->GetTMD(DiscIO::PARTITION_NONE);
  if (!tmd.IsValid())
  {
    PanicAlert("This WAD is not valid.");
    return false;
  }
  if (!IOS::ES::IsChannel(tmd.GetTitleId()))
  {
    PanicAlert("This WAD is not bootable.");
    return false;
  }
  SetRunningTitle(tmd, region);
  return true;
}

bool boot_set_running_nand_title(uint64_t title_id, disc_region_t* region)
{
  // The kernel is too large for the stack
  IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
  const IOS::ES::TMDReader tmd = ios->GetESCore().FindInstalledTMD(title_id);
  delete ios;
  if (!tmd.IsValid() || !IOS::ES::IsChannel(title_id))
  {
    PanicAlert("This title cannot be booted.");
    return false;
  }
  SetRunningTitle(tmd, region);
  return true;
}

// The disc is the drive's from here on
static const DiscIO::VolumeDisc* InsertDisc(Core::System& system, boot_parameters_t* boot)
{
  auto* const disc = static_cast<DiscIO::VolumeDisc*>(DiscIO::FromC(boot->volume));
  boot->volume = nullptr;
  return SetDisc(system.GetDVDInterface(), disc, &boot->auto_disc_change_paths);
}

bool CBoot::BootDisc(Core::System& system, boot_parameters_t* boot)
{
  NOTICE_LOG(BOOT, "Booting from disc: %s", boot->path);
  return EmulatedBS2(system, system.IsWii(), *InsertDisc(system, boot));
}

bool CBoot::BootIPL(Core::System& system, boot_parameters_t* boot)
{
  const char* const ipl_path = g_core_config.boot_rom_path;
  NOTICE_LOG(BOOT, "Booting GC IPL: %s", ipl_path);
  if (!common_file_exists(ipl_path))
  {
    PanicAlert("Cannot start the game, because the GC IPL could not be found.");
    return false;
  }
  if (!Load_BS2(system, ipl_path))
    return false;

  NOTICE_LOG(BOOT, "Inserting disc: %s", boot->path);
  InsertDisc(system, boot);
  return true;
}

bool CBoot::BootExecutable(Core::System& system, const boot_parameters_t* boot)
{
  const executable_t* const executable = &boot->executable;
  auto& ppc_state = system.GetPPCState();

  NOTICE_LOG(BOOT, "Booting from executable: %s", boot->path);

  if (executable->kind == EXECUTABLE_NONE)
    return false;

  SetDefaultDisc(system.GetDVDInterface());

  SetupMSR(system);
  SetupHID(ppc_state, system.IsWii());
  SetupBAT(system, system.IsWii());
  CopyDefaultExceptionHandlers(system);

  if (system.IsWii())
  {
    // Set a value for the SP. It doesn't matter where this points to,
    // as long as it is a valid location. This value is taken from a homebrew binary.
    ppc_state.gpr[1] = 0x8004d4bc;

    // Because there is no TMD to get the requested system (IOS) version from,
    // we default to IOS58, which is the version used by the Homebrew Channel.
    SetupWiiMemory(system, IOS::HLE::IOSC::ConsoleType::Retail);
    system.GetIOS()->BootIOS(Titles::IOS(58));

    // The Apploader writes an IOS-like version number into memory.
    // Older versions of OSInit read it to check IOS compatibility.
    constexpr u32 ADDR_IOS_VERSION = 0x3140;
    constexpr u32 ADDR_APPLOADER_VERSION = 0x3188;
    const u32 ios_version = mem_read_u32(&system.GetMemory(), ADDR_IOS_VERSION);
    mem_write_u32(&system.GetMemory(), ios_version, ADDR_APPLOADER_VERSION);
  }
  else
  {
    SetupGCMemory(system);
  }

  if (!executable_load(executable, &system.GetMemory(), false))
  {
    PanicAlert("Failed to load the executable to memory.");
    return false;
  }

  // Before its symbols, which take the place of any map's
  Core::OnTitleDirectlyBooted(system);

  ppc_state.pc = executable->entry_point;

  auto& ppc_symbol_db = system.GetPPCSymbolDB();
  symbol_db_clear(&ppc_symbol_db);
  if (executable_load_symbols(executable, &ppc_symbol_db))
    HLE::PatchFunctions(system);

  return true;
}

// Third boot step, after boot_manager_start and Core::EmuThread
bool CBoot::BootUp(Core::System& system, boot_parameters_t* boot)
{
  bool booted = false;

  // Triforce systems are region free and always must use the NTSC video mode
  if (system.IsTriforce())
    g_core_config.region = DISC_REGION_NTSC_J;

  // PAL Wii uses NTSC framerate and linecount in 60Hz modes
  vi_preset(&system.GetVideoInterface(), disc_region_is_ntsc(g_core_config.region) ||
                                             (system.IsWii() && config_get_bool(&SYSCONF_PAL60)));

  switch (boot->kind)
  {
  case BOOT_DISC:
    booted = BootDisc(system, boot);
    break;
  case BOOT_IPL:
    booted = BootIPL(system, boot);
    break;
  case BOOT_EXECUTABLE:
    booted = BootExecutable(system, boot);
    break;
  case BOOT_WAD:
    SetDefaultDisc(system.GetDVDInterface());
    booted = Boot_WiiWAD(system, *static_cast<DiscIO::VolumeWAD*>(DiscIO::FromC(boot->volume)));
    break;
  case BOOT_NAND_TITLE:
    SetDefaultDisc(system.GetDVDInterface());
    booted = BootNANDTitle(system, boot->title_id);
    break;
  case BOOT_DFF:
    NOTICE_LOG(BOOT, "Booting DFF: %s", boot->path);
    booted = fifop_open(system.GetFifoPlayer(), boot->path);
    break;
  }
  // An executable has done this already, and a DFF is no title
  if (booted && boot->kind != BOOT_EXECUTABLE && boot->kind != BOOT_DFF)
    Core::OnTitleDirectlyBooted(system);
  boot_parameters_free(boot);
  return booted;
}

void StateFlags::UpdateChecksum()
{
  constexpr size_t length_in_bytes = sizeof(StateFlags) - 4;
  constexpr size_t num_elements = length_in_bytes / sizeof(u32);
  u32 flag_data[num_elements];
  std::memcpy(flag_data, &flags, length_in_bytes);
  u32 sum = 0;
  for (size_t i = 0; i < num_elements; i++)
    sum += flag_data[i];
  checksum = sum;
}

void UpdateStateFlags(void (*update_function)(StateFlags*))
{
  CreateSystemMenuTitleDirs();
  char file_path[COMMON_NAND_PATH_SIZE];
  common_nand_title_data_file_path(Titles::SYSTEM_MENU, WII_STATE, file_path, sizeof(file_path));
  const auto fs = Core::System::GetInstance().GetIOS()->GetFS();
  constexpr IOS::HLE::FS::Mode rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  const auto file = fs->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, file_path,
                                          {rw_mode, rw_mode, rw_mode});
  if (!file)
    return;

  StateFlags state{};
  if (file.GetSize() == sizeof(StateFlags))
    (void)file.Read(&state, 1);

  update_function(&state);
  state.UpdateChecksum();

  (void)file.Seek(0, IOS::HLE::FS::SeekMode::Set);
  (void)file.Write(&state, 1);
}

void CreateSystemMenuTitleDirs()
{
  const auto& es = Core::System::GetInstance().GetIOS()->GetESCore();
  es.CreateTitleDirectories(Titles::SYSTEM_MENU, IOS::SYSMENU_GID);
}
