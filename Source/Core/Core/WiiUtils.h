// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/SysConf.h"

// Small utility functions for common Wii related tasks.

namespace DiscIO
{
class VolumeWAD;
}

namespace IOS::HLE
{
class BluetoothEmuDevice;
class ESCore;
class Kernel;
}  // namespace IOS::HLE

namespace IOS::HLE::FS
{
class FileSystem;
}

namespace WiiUtils
{
enum class InstallType
{
  Permanent,
  Temporary,
};

bool InstallWAD(IOS::HLE::Kernel& ios, const DiscIO::VolumeWAD& wad, InstallType type);

// The SYSCONF of that NAND. False when it has no valid one: conf then has what a new one does, and
// it is for the caller to save it. sysconf_free afterwards in either case.
bool LoadSysConf(IOS::HLE::FS::FileSystem* fs, sysconf_t* conf);
bool SaveSysConf(IOS::HLE::FS::FileSystem* fs, const sysconf_t* conf);

IOS::HLE::BluetoothEmuDevice* GetBluetoothEmuDevice();
// Same as GetBluetoothEmuDevice, but for Bluetooth passthrough.
IOS::HLE::BluetoothRealDevice* GetBluetoothRealDevice();
}  // namespace WiiUtils
