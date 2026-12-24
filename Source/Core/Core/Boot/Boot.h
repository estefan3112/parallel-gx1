// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "Core/Boot/BootParameters.h"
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

class CBoot
{
public:
  // takes boot
  static bool BootUp(Core::System& system, boot_parameters_t* boot);

  // Tells the settings (core_game_set) which game runs now
  static void SetRunningGame(const DiscIO::Volume& volume, const DiscIO::Partition& partition);
  static void SetRunningGame(const IOS::ES::TMDReader& tmd, disc_platform_t platform);

private:
  static bool BootDisc(Core::System& system, boot_parameters_t* boot);
  static bool BootIPL(Core::System& system, boot_parameters_t* boot);
  static bool BootExecutable(Core::System& system, const boot_parameters_t* boot);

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
