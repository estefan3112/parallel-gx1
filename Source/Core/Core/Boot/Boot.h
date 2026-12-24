// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdlib>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/PathList.h"
#include "Core/Boot/Executable.h"
#include "Core/IOS/IOSC.h"
#include "DiscIO/Blob.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeWad.h"

namespace Core
{
class System;
}  // namespace Core

namespace IOS::HLE::FS
{
class FileSystem;
}

namespace PowerPC
{
struct PowerPCState;
}

class BootSessionData
{
public:
  BootSessionData();
  BootSessionData(const BootSessionData& other) = delete;
  BootSessionData(BootSessionData&& other);
  BootSessionData& operator=(const BootSessionData& other) = delete;
  BootSessionData& operator=(BootSessionData&& other);
  ~BootSessionData();
};

struct BootParameters
{
  struct Disc
  {
    Disc() = default;
    // takes volume, and moves the paths out of auto_disc_change_paths_ when it is not null
    Disc(const char* path_, DiscIO::VolumeDisc* volume_,
         path_list_t* auto_disc_change_paths_ = nullptr);
    // the volume goes with it
    Disc(Disc&& other) noexcept;
    Disc& operator=(Disc&& other) noexcept;
    Disc(const Disc&) = delete;
    Disc& operator=(const Disc&) = delete;
    ~Disc();

    char* path = nullptr;                  // owned
    DiscIO::VolumeDisc* volume = nullptr;  // owned
    path_list_t auto_disc_change_paths = {};
  };

  struct Executable
  {
    Executable() = default;
    Executable(const char* path_, executable_kind_t kind);
    // the program goes with it
    Executable(Executable&& other) noexcept;
    Executable& operator=(Executable&& other) noexcept;
    Executable(const Executable&) = delete;
    Executable& operator=(const Executable&) = delete;
    ~Executable();

    char* path = nullptr;  // owned
    executable_t program = {};
  };

  struct NANDTitle
  {
    u64 id;
  };

  struct IPL
  {
    // the IPL boots with the disc inserted ("skip IPL" disabled)
    IPL(disc_region_t region_, Disc&& disc_);
    IPL(IPL&& other) noexcept;
    IPL& operator=(IPL&& other) noexcept;
    IPL(const IPL&) = delete;
    IPL& operator=(const IPL&) = delete;
    ~IPL();

    char* path = nullptr;  // owned
    disc_region_t region;
    Disc disc;
  };

  struct DFF
  {
    explicit DFF(const char* dff_path_);
    DFF(DFF&& other) noexcept;
    DFF& operator=(DFF&& other) noexcept;
    DFF(const DFF&) = delete;
    DFF& operator=(const DFF&) = delete;
    ~DFF();

    char* dff_path = nullptr;  // owned
  };

  // The caller's, freed with delete; nullptr when the file is not recognized. The first path is
  // booted, and the paths are moved out of the list when there are more for disc changes.
  static BootParameters* GenerateFromFile(path_list_t* paths,
                                          BootSessionData boot_session_data_ = BootSessionData());

  using Parameters = std::variant<Disc, Executable, DiscIO::VolumeWAD, NANDTitle, IPL, DFF>;
  BootParameters(Parameters&& parameters_, BootSessionData boot_session_data_ = BootSessionData());

  Parameters parameters;
  BootSessionData boot_session_data;
};

class CBoot
{
public:
  // takes boot
  static bool BootUp(Core::System& system, BootParameters* boot);

  // Tells the settings (core_game_set) which game runs now
  static void SetRunningGame(const DiscIO::Volume& volume, const DiscIO::Partition& partition);
  static void SetRunningGame(const IOS::ES::TMDReader& tmd, disc_platform_t platform);

private:
  static bool DVDRead(Core::System& system, const DiscIO::VolumeDisc& disc, u64 dvd_offset,
                      u32 output_address, u32 length, const DiscIO::Partition& partition);
  static bool DVDReadDiscID(Core::System& system, const DiscIO::VolumeDisc& disc,
                            u32 output_address);
  static void RunFunction(Core::System& system, u32 address);

  static bool Boot_WiiWAD(Core::System& system, const DiscIO::VolumeWAD& wad);
  static bool BootNANDTitle(Core::System& system, u64 title_id);

  static void SetupMSR(Core::System& system);
  static void SetupHID(PowerPC::PowerPCState& ppc_state, bool is_wii);
  static void SetupBAT(Core::System& system, bool is_wii);
  static bool RunApploader(Core::System& system, bool is_wii, const DiscIO::VolumeDisc& volume);
  static bool EmulatedBS2_GC(Core::System& system, const DiscIO::VolumeDisc& volume);
  static bool EmulatedBS2_Wii(Core::System& system, const DiscIO::VolumeDisc& volume);
  static bool EmulatedBS2(Core::System& system, bool is_wii, const DiscIO::VolumeDisc& volume);
  static bool Load_BS2(Core::System& system, const char* boot_rom_filename);

  static void SetupGCMemory(Core::System& system);
  static bool SetupWiiMemory(Core::System& system, IOS::HLE::IOSC::ConsoleType console_type);
};

struct StateFlags
{
  void UpdateChecksum();
  u32 checksum;
  u8 flags;
  u8 type;
  u8 discstate;
  u8 returnto;
  u32 unknown[6];
};

// Reads the state file from the NAND, then calls the passed update function to update the struct,
// and finally writes the updated state file to the NAND.
void UpdateStateFlags(void (*update_function)(StateFlags*));

/// Create title directories for the system menu (if needed).
///
/// Normally, this is automatically done by ES when the System Menu is installed,
/// but we cannot rely on this because we don't require any system titles to be installed.
void CreateSystemMenuTitleDirs();

// Fills paths with the existing files an M3U file lists, left empty when one is missing or there
// are none.
void ReadM3UFile(const char* m3u_path, const char* folder_path, path_list_t* paths);
