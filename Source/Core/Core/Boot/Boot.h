// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/Boot/BootParameters.h"
#include "Core/IOS/IOSC.h"
#include "DiscIO/Enums.h"

namespace Core
{
class System;
}
namespace DiscIO
{
class Volume;
class VolumeDisc;
class VolumeWAD;
struct Partition;
}  // namespace DiscIO
namespace IOS::ES
{
class TMDReader;
}

// The emulation thread's part of a boot: brings the emulated console to where the title starts.
// Takes boot.
bool boot_up(Core::System& system, boot_parameters_t* boot);

// Tells the settings (core_game_set) which game runs now
void boot_set_running_game(const DiscIO::Volume& volume, const DiscIO::Partition& partition);
void boot_set_running_title(const IOS::ES::TMDReader& tmd, disc_platform_t platform);

// The steps of it, in Boot_BS2Emu.cpp: the CPU's registers and the start of memory as the console's
// own software leaves them, and that software's part in starting a disc or a title of the NAND

void boot_setup_msr(Core::System& system);
void boot_setup_hid(Core::System& system, bool is_wii);
void boot_setup_bat(Core::System& system, bool is_wii);
void boot_setup_gc_memory(Core::System& system);
bool boot_setup_wii_memory(Core::System& system, IOS::HLE::IOSC::ConsoleType console_type);

// The disc is the one in the emulated disc drive
bool boot_disc_gc(Core::System& system, const DiscIO::VolumeDisc& disc);
bool boot_disc_wii(Core::System& system, const DiscIO::VolumeDisc& disc);
bool boot_nand_title(Core::System& system, u64 title_id);
// Installed for as long as it runs
bool boot_wad(Core::System& system, const DiscIO::VolumeWAD& wad);
