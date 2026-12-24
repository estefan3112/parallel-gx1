// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Boot/Boot.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numeric>
#include <retro_miscellaneous.h>
#include <string>
#include <utility>
#include <vector>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"

#include "Core/Boot/DolReader.h"
#include "Core/Boot/ElfReader.h"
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

namespace
{
/* What reading an M3U file has found so far */
struct M3UReader
{
  const char* m3u_path;
  const char* folder_path;
  path_list_t* result;
  /* the paths not found, a line each, cut when they run past it */
  char missing[1024];
  size_t missing_len;
};
}  // namespace

/* One line of the file: a path, else a comment or nothing. */
static void ReadM3ULine(void* ud, const char* text, size_t length)
{
  M3UReader* const reader = static_cast<M3UReader*>(ud);
  /* This is the UTF-8 representation of U+FEFF. */
  static const char utf8_bom[] = "\xEF\xBB\xBF";

  if (length >= 3 && !memcmp(text, utf8_bom, 3))
  {
    WARN_LOG(BOOT, "UTF-8 BOM in file: %s", reader->m3u_path);
    text += 3;
    length -= 3;
  }

  if (!length || text[0] == '#') /* Comments start with # */
    return;

  /* the line, terminated, and after it the room for it joined to the folder */
  const size_t joined_size = strlen(reader->folder_path) + 1 + length + 1;
  char* const line = static_cast<char*>(malloc(length + 1 + joined_size));
  char* const path_to_add = line + length + 1;
  if (!line)
    return;
  memcpy(line, text, length);
  line[length] = '\0';
  common_file_join_path(reader->folder_path, line, path_to_add, joined_size);
  if (common_file_exists(path_to_add))
  {
    path_list_add(reader->result, path_to_add);
  }
  else if (reader->missing_len < sizeof(reader->missing))
  {
    const int n = snprintf(reader->missing + reader->missing_len,
                           sizeof(reader->missing) - reader->missing_len, "%s%s",
                           reader->missing_len ? "\n" : "", path_to_add);
    reader->missing_len =
        n < 0 ? sizeof(reader->missing) : reader->missing_len + static_cast<size_t>(n);
  }
  free(line);
}

void ReadM3UFile(const char* m3u_path, const char* folder_path, path_list_t* paths)
{
  M3UReader reader;

  path_list_clear(paths);
  reader.m3u_path = m3u_path;
  reader.folder_path = folder_path;
  reader.result = paths;
  reader.missing_len = 0;
  common_file_for_each_line(m3u_path, ReadM3ULine, &reader);

  if (reader.missing_len)
  {
    PanicAlert("Files specified in the M3U file \"%s\" were not found:\n%s", m3u_path,
               reader.missing);
    path_list_clear(paths);
    return;
  }

  if (!paths->count)
    PanicAlert("No paths found in the M3U file \"%s\"", m3u_path);
}

BootSessionData::BootSessionData()
{
}

BootSessionData::BootSessionData(BootSessionData&& other) = default;

BootSessionData& BootSessionData::operator=(BootSessionData&& other) = default;

BootSessionData::~BootSessionData() = default;

BootParameters::BootParameters(Parameters&& parameters_, BootSessionData boot_session_data_)
    : parameters(std::move(parameters_)), boot_session_data(std::move(boot_session_data_))
{
}

// A copy of path on the heap, freed with free(); nullptr when out of memory
static char* CopyPath(const char* path)
{
  const size_t size = std::strlen(path) + 1;
  char* const copy = static_cast<char*>(std::malloc(size));
  if (copy)
    std::memcpy(copy, path, size);
  return copy;
}

// The parameters for the file at path, which is the first of paths
static BootParameters* GenerateFromPath(const char* path, path_list_t* paths,
                                        BootSessionData&& boot_session_data_)
{
  using Disc = BootParameters::Disc;
  using Executable = BootParameters::Executable;
  using DFF = BootParameters::DFF;

  // Check if the file exist, we may have gotten it from a --elf command line
  // that gave an incorrect file name
  if (!common_file_exists(path))
  {
    PanicAlert("The specified file \"%s\" does not exist", path);
    return nullptr;
  }

  // The extension, lowercased, from the last '.' in the file name; empty when it has none, or
  // one longer than any known
  char extension[8] = "";
  {
    const char* name = path;
    const char* dot = nullptr;
    const char* c;
    for (c = path; *c; c++)
    {
      if (*c == '/'
#ifdef _WIN32
          || *c == ':'
#endif
      )
      {
        name = c + 1;
      }
    }
    for (c = name; *c; c++)
    {
      if (*c == '.')
        dot = c;
    }
    if (dot && std::strlen(dot) < sizeof(extension))
    {
      size_t i;
      for (i = 0; dot[i]; i++)
        extension[i] = (dot[i] >= 'A' && dot[i] <= 'Z') ? dot[i] + ('a' - 'A') : dot[i];
      extension[i] = '\0';
    }
  }

  if (paths->count == 1)
    path_list_clear(paths);

  static const char* const disc_image_extensions[] = {".gcm",  ".bin",  ".iso", ".tgc",
                                                      ".wbfs", ".ciso", ".gcz", ".wia",
                                                      ".rvz",  ".nfs",  ".dol", ".elf"};
  bool is_disc_image = false;
  for (size_t i = 0; i < sizeof(disc_image_extensions) / sizeof(disc_image_extensions[0]); i++)
  {
    if (!std::strcmp(extension, disc_image_extensions[i]))
    {
      is_disc_image = true;
      break;
    }
  }
  if (is_disc_image)
  {
    DiscIO::VolumeDisc* disc = DiscIO::CreateDiscForCore(path);
    if (disc)
      return new BootParameters(Disc{path, disc, paths}, std::move(boot_session_data_));

    if (!std::strcmp(extension, ".elf"))
    {
      ElfReader* elf_reader = new ElfReader(path);
      return new BootParameters(Executable{path, elf_reader}, std::move(boot_session_data_));
    }

    if (!std::strcmp(extension, ".dol"))
    {
      DolReader* dol_reader = new DolReader(path);
      return new BootParameters(Executable{path, dol_reader}, std::move(boot_session_data_));
    }

    PanicAlert("\"%s\" is an invalid GCM/ISO file, or is not a GC/Wii ISO.", path);
    return nullptr;
  }

  if (!std::strcmp(extension, ".dff"))
    return new BootParameters(DFF{path}, std::move(boot_session_data_));

  if (!std::strcmp(extension, ".wad"))
  {
    DiscIO::VolumeWAD* wad = DiscIO::CreateWAD(path);
    if (wad)
    {
      // the WAD moves into the parameters, its reader with it; what is left of it goes
      auto parameters = new BootParameters(std::move(*wad), std::move(boot_session_data_));
      DiscIO::DestroyVolume(wad);
      return parameters;
    }
  }

  PanicAlert("Could not recognize file %s", path);
  return nullptr;
}

BootParameters* BootParameters::GenerateFromFile(path_list_t* paths,
                                                 BootSessionData boot_session_data_)
{
  ASSERT(paths->count);

#ifdef _WIN32
  for (size_t i = 0; i < paths->text_size; i++)
  {
    if (paths->text[i] == '\\')
      paths->text[i] = '/';
  }
#endif

  // copied, as the paths can move into the parameters
  char* const path = CopyPath(path_list_get(paths, 0));
  if (!path)
    return nullptr;
  BootParameters* const parameters = GenerateFromPath(path, paths, std::move(boot_session_data_));
  std::free(path);
  return parameters;
}

BootParameters::Disc::Disc(const char* path_, DiscIO::VolumeDisc* volume_,
                           path_list_t* auto_disc_change_paths_)
    : path(CopyPath(path_)), volume(volume_)
{
  path_list_init(&auto_disc_change_paths);
  if (auto_disc_change_paths_)
    path_list_move(&auto_disc_change_paths, auto_disc_change_paths_);
}

BootParameters::Disc::Disc(Disc&& other) noexcept : path(other.path), volume(other.volume)
{
  other.path = nullptr;
  other.volume = nullptr;
  path_list_init(&auto_disc_change_paths);
  path_list_move(&auto_disc_change_paths, &other.auto_disc_change_paths);
}

BootParameters::Disc& BootParameters::Disc::operator=(Disc&& other) noexcept
{
  if (this != &other)
  {
    DiscIO::DestroyVolume(volume);
    std::free(path);
    path = other.path;
    other.path = nullptr;
    volume = other.volume;
    other.volume = nullptr;
    path_list_move(&auto_disc_change_paths, &other.auto_disc_change_paths);
  }
  return *this;
}

BootParameters::Disc::~Disc()
{
  DiscIO::DestroyVolume(volume);
  std::free(path);
  path_list_free(&auto_disc_change_paths);
}

BootParameters::Executable::Executable(const char* path_, BootExecutableReader* reader_)
    : path(CopyPath(path_)), reader(reader_)
{
}

BootParameters::Executable::Executable(Executable&& other) noexcept
    : path(other.path), reader(other.reader)
{
  other.path = nullptr;
  other.reader = nullptr;
}

BootParameters::Executable& BootParameters::Executable::operator=(Executable&& other) noexcept
{
  if (this != &other)
  {
    DestroyBootExecutableReader(reader);
    std::free(path);
    path = other.path;
    other.path = nullptr;
    reader = other.reader;
    other.reader = nullptr;
  }
  return *this;
}

BootParameters::Executable::~Executable()
{
  DestroyBootExecutableReader(reader);
  std::free(path);
}

BootParameters::IPL::IPL(disc_region_t region_, Disc&& disc_)
    : region(region_), disc(std::move(disc_))
{
  path = main_boot_rom_path(main_region_directory(region, false));
}

BootParameters::IPL::IPL(IPL&& other) noexcept
    : path(other.path), region(other.region), disc(std::move(other.disc))
{
  other.path = nullptr;
}

BootParameters::IPL& BootParameters::IPL::operator=(IPL&& other) noexcept
{
  if (this != &other)
  {
    std::free(path);
    path = other.path;
    other.path = nullptr;
    region = other.region;
    disc = std::move(other.disc);
  }
  return *this;
}

BootParameters::IPL::~IPL()
{
  std::free(path);
}

BootParameters::DFF::DFF(const char* dff_path_) : dff_path(CopyPath(dff_path_))
{
}

BootParameters::DFF::DFF(DFF&& other) noexcept : dff_path(other.dff_path)
{
  other.dff_path = nullptr;
}

BootParameters::DFF& BootParameters::DFF::operator=(DFF&& other) noexcept
{
  if (this != &other)
  {
    std::free(dff_path);
    dff_path = other.dff_path;
    other.dff_path = nullptr;
  }
  return *this;
}

BootParameters::DFF::~DFF()
{
  std::free(dff_path);
}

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

// Third boot step after BootManager and Core. See Call schedule in BootManager.cpp
bool CBoot::BootUp(Core::System& system, BootParameters* boot)
{
  // Triforce systems are region free and always must use the NTSC video mode
  if (system.IsTriforce())
  {
    g_core_config.region = DISC_REGION_NTSC_J;
  }

  // PAL Wii uses NTSC framerate and linecount in 60Hz modes
  vi_preset(&system.GetVideoInterface(), disc_region_is_ntsc(g_core_config.region) ||
                                             (system.IsWii() && config_get_bool(&SYSCONF_PAL60)));

  struct BootTitle
  {
    explicit BootTitle(Core::System& system_) : system(system_) {}
    bool operator()(BootParameters::Disc& disc) const
    {
      NOTICE_LOG(BOOT, "Booting from disc: %s", disc.path);
      DiscIO::VolumeDisc* const taken = disc.volume;
      disc.volume = nullptr;
      const DiscIO::VolumeDisc* volume =
          SetDisc(system.GetDVDInterface(), taken, &disc.auto_disc_change_paths);

      if (!volume)
        return false;

      if (!EmulatedBS2(system, system.IsWii(), *volume))
        return false;

      Core::OnTitleDirectlyBooted(system);
      return true;
    }

    bool operator()(const BootParameters::Executable& executable) const
    {
      NOTICE_LOG(BOOT, "Booting from executable: %s", executable.path);

      if (!executable.reader->IsValid())
        return false;

      SetDefaultDisc(system.GetDVDInterface());

      auto& ppc_state = system.GetPPCState();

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

      if (!executable.reader->LoadIntoMemory(system))
      {
        PanicAlert("Failed to load the executable to memory.");
        return false;
      }

      Core::OnTitleDirectlyBooted(system);

      ppc_state.pc = executable.reader->GetEntryPoint();

      auto& ppc_symbol_db = system.GetPPCSymbolDB();
      symbol_db_clear(&ppc_symbol_db);

      if (executable.reader->LoadSymbols(ppc_symbol_db))
        HLE::PatchFunctions(system);

      return true;
    }

    bool operator()(const DiscIO::VolumeWAD& wad) const
    {
      SetDefaultDisc(system.GetDVDInterface());
      if (!Boot_WiiWAD(system, wad))
        return false;

      Core::OnTitleDirectlyBooted(system);
      return true;
    }

    bool operator()(const BootParameters::NANDTitle& nand_title) const
    {
      SetDefaultDisc(system.GetDVDInterface());
      if (!BootNANDTitle(system, nand_title.id))
        return false;

      Core::OnTitleDirectlyBooted(system);
      return true;
    }

    bool operator()(const BootParameters::IPL& ipl) const
    {
      NOTICE_LOG(BOOT, "Booting GC IPL: %s", ipl.path);
      if (!common_file_exists(ipl.path))
      {
        PanicAlert("Cannot start the game, because the GC IPL could not be found.");
        return false;
      }

      if (!Load_BS2(system, ipl.path))
        return false;

      NOTICE_LOG(BOOT, "Inserting disc: %s", ipl.disc.path);
      SetDisc(system.GetDVDInterface(), DiscIO::CreateDiscForCore(ipl.disc.path),
              &ipl.disc.auto_disc_change_paths);

      Core::OnTitleDirectlyBooted(system);
      return true;
    }

    bool operator()(const BootParameters::DFF& dff) const
    {
      NOTICE_LOG(BOOT, "Booting DFF: %s", dff.dff_path);
      return fifop_open(system.GetFifoPlayer(), dff.dff_path);
    }

  private:
    Core::System& system;
  };

  const bool booted = std::visit(BootTitle(system), boot->parameters);
  delete boot;
  return booted;
}

BootExecutableReader::BootExecutableReader(BootExecutableKind kind, const char* file_name)
    : executable_kind(kind), m_file(rfile_open(file_name, "rb"))
{
  int64_t mapped = 0;
  u64 size;
  const u8* map = filestream_get_mapped_ptr(m_file, &mapped);
  if (map)
  {
    m_bytes = map;
    m_size = size_t(mapped);
    return;
  }
  size = rfile_size(m_file);
  if (!size || !(m_mutable = static_cast<u8*>(std::malloc(size_t(size)))))
    return;
  m_owned = true;
  if (!rfile_read(m_file, m_mutable, size_t(size)))
    size = 0;
  rfile_close(m_file);
  m_file = nullptr;
  m_bytes = m_mutable;
  m_size = size_t(size);
}

BootExecutableReader::BootExecutableReader(BootExecutableKind kind, u8* data, size_t size,
                                           bool take_ownership)
    : executable_kind(kind), m_bytes(data), m_size(data ? size : 0), m_mutable(data),
      m_owned(take_ownership)
{
}

BootExecutableReader::~BootExecutableReader()
{
  if (m_owned)
    std::free(m_mutable);
  rfile_close(m_file);
}

u32 BootExecutableReader::GetEntryPoint() const
{
  if (executable_kind == BootExecutableKind::Elf)
    return static_cast<const ElfReader*>(this)->GetEntryPoint();
  return static_cast<const DolReader*>(this)->GetEntryPoint();
}

bool BootExecutableReader::IsValid() const
{
  if (executable_kind == BootExecutableKind::Elf)
    return static_cast<const ElfReader*>(this)->IsValid();
  return static_cast<const DolReader*>(this)->IsValid();
}

bool BootExecutableReader::IsWii() const
{
  if (executable_kind == BootExecutableKind::Elf)
    return static_cast<const ElfReader*>(this)->IsWii();
  return static_cast<const DolReader*>(this)->IsWii();
}

bool BootExecutableReader::LoadIntoMemory(Core::System& system, bool only_in_mem1) const
{
  if (executable_kind == BootExecutableKind::Elf)
    return static_cast<const ElfReader*>(this)->LoadIntoMemory(system, only_in_mem1);
  return static_cast<const DolReader*>(this)->LoadIntoMemory(system, only_in_mem1);
}

// A DOL carries no symbols
bool BootExecutableReader::LoadSymbols(symbol_db_t& ppc_symbol_db) const
{
  if (executable_kind == BootExecutableKind::Elf)
    return static_cast<const ElfReader*>(this)->LoadSymbols(ppc_symbol_db);
  return false;
}

void DestroyBootExecutableReader(BootExecutableReader* reader)
{
  if (!reader)
    return;
  if (reader->executable_kind == BootExecutableKind::Elf)
    delete static_cast<ElfReader*>(reader);
  else
    delete static_cast<DolReader*>(reader);
}

u8* BootExecutableReader::MutableBytes()
{
  if (!m_mutable && m_size)
  {
    m_mutable = static_cast<u8*>(std::malloc(m_size));
    if (!m_mutable)
    {
      m_size = 0;
      return nullptr;
    }
    std::memcpy(m_mutable, m_bytes, m_size);
    m_owned = true;
    m_bytes = m_mutable;
    rfile_close(m_file);
    m_file = nullptr;
  }
  return m_mutable;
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
