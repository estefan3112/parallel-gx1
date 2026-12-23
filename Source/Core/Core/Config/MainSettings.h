// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <utility>

#include "Common/Common.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Core/USBUtils.h"
#include "DiscIO/Enums.h"

namespace PowerPC
{
enum class CPUCore;
}

namespace AudioCommon
{
}

namespace ExpansionInterface
{
enum class EXIDeviceType : int;
enum class Slot : int;
}  // namespace ExpansionInterface

namespace SerialInterface
{
enum SIDevices : int;
}

namespace HSP
{
enum class HSPDeviceType : int;
}

namespace Config
{
// Main.Core

extern config_bool_t MAIN_SKIP_IPL;
extern config_int_t MAIN_CPU_CORE;
extern config_bool_t MAIN_JIT_FOLLOW_BRANCH;
extern config_bool_t MAIN_FASTMEM;
extern config_bool_t MAIN_PAGE_TABLE_FASTMEM;
extern config_bool_t MAIN_FASTMEM_ARENA;
extern config_bool_t MAIN_LARGE_ENTRY_POINTS_MAP;
extern config_bool_t MAIN_ACCURATE_CPU_CACHE;
// Should really be in the DSP section, but we're kind of stuck with bad decisions made in the past.
extern config_bool_t MAIN_DSP_HLE;
extern config_bool_t MAIN_CPU_THREAD;
extern config_bool_t MAIN_LOAD_GAME_INTO_MEMORY;
extern config_bool_t MAIN_SYNC_ON_SKIP_IDLE;
extern config_string_t MAIN_DEFAULT_ISO;
extern config_bool_t MAIN_ENABLE_CHEATS;
extern config_int_t MAIN_GC_LANGUAGE;
extern config_bool_t MAIN_OVERRIDE_REGION_SETTINGS;
extern config_string_t MAIN_MEMCARD_A_PATH;
extern config_string_t MAIN_MEMCARD_B_PATH;
config_string_t* GetInfoForMemcardPath(ExpansionInterface::Slot slot);
extern config_string_t MAIN_AGP_CART_A_PATH;
extern config_string_t MAIN_AGP_CART_B_PATH;
config_string_t* GetInfoForAGPCartPath(ExpansionInterface::Slot slot);
extern config_string_t MAIN_GCI_FOLDER_A_PATH;
extern config_string_t MAIN_GCI_FOLDER_B_PATH;
config_string_t* GetInfoForGCIPath(ExpansionInterface::Slot slot);
extern config_string_t MAIN_GCI_FOLDER_A_PATH_OVERRIDE;
extern config_string_t MAIN_GCI_FOLDER_B_PATH_OVERRIDE;
config_string_t* GetInfoForGCIPathOverride(ExpansionInterface::Slot slot);
extern config_int_t MAIN_MEMORY_CARD_SIZE;
extern config_int_t MAIN_SLOT_A;
extern config_int_t MAIN_SLOT_B;
extern config_int_t MAIN_SERIAL_PORT_1;
extern config_int_t MAIN_SERIAL_PORT_2;
config_int_t* GetInfoForEXIDevice(ExpansionInterface::Slot slot);
extern config_string_t MAIN_BBA_MAC;
extern config_string_t MAIN_BBA_XLINK_IP;
extern config_bool_t MAIN_BBA_XLINK_CHAT_OSD;
extern config_string_t MAIN_BBA_BUILTIN_DNS;
extern config_string_t MAIN_BBA_BUILTIN_IP;
extern config_string_t MAIN_BBA_TAPSERVER_DESTINATION;
extern config_string_t MAIN_MODEM_TAPSERVER_DESTINATION;
config_int_t* GetInfoForSIDevice(int channel);
config_bool_t* GetInfoForSimulateKonga(int channel);
extern config_bool_t MAIN_WII_SD_CARD;
extern config_bool_t MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC;
extern config_u64_t MAIN_WII_SD_CARD_FILESIZE;
extern config_bool_t MAIN_WII_KEYBOARD;
extern config_bool_t MAIN_WIIMOTE_CONTINUOUS_SCANNING;
extern config_string_t MAIN_WIIMOTE_AUTO_CONNECT_ADDRESSES;
extern config_bool_t MAIN_WIIMOTE_ENABLE_SPEAKER;
extern config_bool_t MAIN_MMU;
extern config_bool_t MAIN_PAUSE_ON_PANIC;
extern config_int_t MAIN_BB_DUMP_PORT;
extern config_bool_t MAIN_SYNC_GPU;
extern config_int_t MAIN_SYNC_GPU_MAX_DISTANCE;
extern config_int_t MAIN_SYNC_GPU_MIN_DISTANCE;
extern config_float_t MAIN_SYNC_GPU_OVERCLOCK;
extern config_bool_t MAIN_FAST_DISC_SPEED;
extern config_bool_t MAIN_LOW_DCBZ_HACK;
extern config_bool_t MAIN_FLOAT_EXCEPTIONS;
extern config_bool_t MAIN_DIVIDE_BY_ZERO_EXCEPTIONS;
extern config_bool_t MAIN_FPRF;
extern config_bool_t MAIN_ACCURATE_NANS;
extern config_bool_t MAIN_ACCURATE_FMADDS;
extern config_bool_t MAIN_DISABLE_ICACHE;
extern config_float_t MAIN_OVERCLOCK;
extern config_bool_t MAIN_OVERCLOCK_ENABLE;
extern config_float_t MAIN_VI_OVERCLOCK;
extern config_bool_t MAIN_VI_OVERCLOCK_ENABLE;
extern config_bool_t MAIN_RAM_OVERRIDE_ENABLE;
extern config_uint_t MAIN_MEM1_SIZE;
extern config_uint_t MAIN_MEM2_SIZE;
// Should really be part of System::GFX, but again, we're stuck with past mistakes.
extern config_string_t MAIN_GFX_BACKEND;
extern config_int_t MAIN_HSP_DEVICE;
extern config_uint_t MAIN_ARAM_EXPANSION_SIZE;

enum class GPUDeterminismMode
{
  Auto,
  Disabled,
  // This is currently the only mode.  There will probably be at least
  // one more at some point.
  FakeCompletion,
};
extern config_string_t MAIN_GPU_DETERMINISM_MODE;
GPUDeterminismMode GetGPUDeterminismMode();

extern config_string_t MAIN_PERF_MAP_DIR;
extern config_bool_t MAIN_CUSTOM_RTC_ENABLE;
extern config_uint_t MAIN_CUSTOM_RTC_VALUE;
extern config_bool_t MAIN_AUTO_DISC_CHANGE;
extern config_bool_t MAIN_ALLOW_SD_WRITES;
extern config_bool_t MAIN_ENABLE_SAVESTATES;
extern config_int_t MAIN_FALLBACK_REGION;
extern config_bool_t MAIN_REAL_WII_REMOTE_REPEAT_REPORTS;
extern config_int_t MAIN_OVERRIDE_BOOT_IOS;
extern config_string_t MAIN_WII_NUS_SHOP_URL;
extern config_bool_t MAIN_WII_WIILINK_ENABLE;

// Main.DSP

extern config_bool_t MAIN_DSP_THREAD;
extern config_bool_t MAIN_DSP_CAPTURE_LOG;
extern config_bool_t MAIN_DSP_JIT;
extern config_bool_t MAIN_DUMP_UCODE;

// Main.Display

extern config_bool_t MAIN_RENDER_WINDOW_AUTOSIZE;

// Main.General

extern config_string_t MAIN_DUMP_PATH;
extern config_string_t MAIN_LOAD_PATH;
extern config_string_t MAIN_FS_PATH;
extern config_string_t MAIN_WII_SD_CARD_IMAGE_PATH;
extern config_string_t MAIN_WII_SD_CARD_SYNC_FOLDER_PATH;
extern config_string_t MAIN_WFS_PATH;
extern config_string_t MAIN_WIRELESS_MAC;
extern config_string_t MAIN_SKYLANDERS_PATH;

// Main.GBA

#ifdef HAS_LIBMGBA
extern config_string_t MAIN_GBA_BIOS_PATH;
extern config_string_t MAIN_GBA_ROM_PATHS[5];
extern config_string_t MAIN_GBA_SAVES_PATH;
extern config_bool_t MAIN_GBA_SAVES_IN_ROM_PATH;

static constexpr std::size_t GBPLAYER_GBA_INDEX = 4;
#endif

// Main.Network

extern config_bool_t MAIN_NETWORK_SSL_DUMP_READ;
extern config_bool_t MAIN_NETWORK_SSL_DUMP_WRITE;
extern config_bool_t MAIN_NETWORK_SSL_VERIFY_CERTIFICATES;
extern config_bool_t MAIN_NETWORK_SSL_DUMP_ROOT_CA;
extern config_bool_t MAIN_NETWORK_DUMP_BBA;
extern config_bool_t MAIN_NETWORK_DUMP_AS_PCAP;
extern config_int_t MAIN_NETWORK_TIMEOUT;

// Main.Interface

extern config_bool_t MAIN_USE_PANIC_HANDLERS;
extern config_bool_t MAIN_ABORT_ON_PANIC_ALERT;

extern config_bool_t MAIN_LOCK_CURSOR;

// Main.FifoPlayer

extern config_bool_t MAIN_FIFOPLAYER_LOOP_REPLAY;
extern config_bool_t MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES;

// Main.Movie

extern config_bool_t MAIN_MOVIE_PAUSE_MOVIE;
extern config_string_t MAIN_MOVIE_MOVIE_AUTHOR;
extern config_bool_t MAIN_MOVIE_SHOW_INPUT_DISPLAY;
extern config_bool_t MAIN_MOVIE_SHOW_RTC;
extern config_bool_t MAIN_MOVIE_SHOW_RERECORD;
extern config_bool_t MAIN_MOVIE_SHOW_OSD;

// Main.Input

extern config_bool_t MAIN_INPUT_BACKGROUND_INPUT;

// Main.Debug

extern config_bool_t MAIN_DEBUG_JIT_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF;
extern config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF;
extern config_bool_t MAIN_DEBUG_JIT_FLOATING_POINT_OFF;
extern config_bool_t MAIN_DEBUG_JIT_INTEGER_OFF;
extern config_bool_t MAIN_DEBUG_JIT_PAIRED_OFF;
extern config_bool_t MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF;
extern config_bool_t MAIN_DEBUG_JIT_BRANCH_OFF;
extern config_bool_t MAIN_DEBUG_JIT_REGISTER_CACHE_OFF;

// Main.BluetoothPassthrough

extern config_bool_t MAIN_BLUETOOTH_PASSTHROUGH_ENABLED;
extern config_int_t MAIN_BLUETOOTH_PASSTHROUGH_VID;
extern config_int_t MAIN_BLUETOOTH_PASSTHROUGH_PID;
extern config_string_t MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS;

// Main.USBPassthrough

extern config_bool_t MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII;
extern config_string_t MAIN_USB_PASSTHROUGH_DEVICES;
// Whether a device list, "VID:PID" pairs split by commas, has the device; with device nullptr,
// whether it has any
bool USBDeviceListHas(const char* list, const USBUtils::DeviceInfo* device);

// Main.EmulatedUSBDevices

extern config_bool_t MAIN_EMULATE_SKYLANDER_PORTAL;
extern config_bool_t MAIN_EMULATE_INFINITY_BASE;
extern config_bool_t MAIN_EMULATE_WII_SPEAK;
extern config_string_t MAIN_WII_SPEAK_MICROPHONE;
extern config_bool_t MAIN_WII_SPEAK_MUTED;
extern config_int_t MAIN_WII_SPEAK_VOLUME_MODIFIER;

static constexpr std::size_t EMULATED_LOGITECH_MIC_COUNT = 4;

extern config_bool_t MAIN_EMULATE_LOGITECH_MIC[EMULATED_LOGITECH_MIC_COUNT];
extern config_string_t MAIN_LOGITECH_MIC_MICROPHONE[EMULATED_LOGITECH_MIC_COUNT];
extern config_bool_t MAIN_LOGITECH_MIC_MUTED[EMULATED_LOGITECH_MIC_COUNT];
extern config_int_t MAIN_LOGITECH_MIC_VOLUME_MODIFIER[EMULATED_LOGITECH_MIC_COUNT];

extern config_string_t MAIN_TRIFORCE_IP_REDIRECTIONS;

// Main.WiimoteAudioRouting

static constexpr std::size_t WIIMOTE_SPEAKER_COUNT = 4;

// GameCube path utility functions

// Replaces NTSC-K with some other region, and doesn't replace non-NTSC-K regions
DiscIO::Region ToGameCubeRegion(DiscIO::Region region);

// The region argument must be valid for GameCube (i.e. must not be NTSC-K)
enum class RegionDirectoryStyle
{
  Legacy,
  Modern,
};
const char* GetDirectoryForRegion(DiscIO::Region region,
                                  RegionDirectoryStyle style = RegionDirectoryStyle::Legacy);

std::string GetBootROMPath(const std::string& region_directory);
// Builds the memory card according to the configuration with the given region and size.
std::string GetMemcardPath(ExpansionInterface::Slot slot, DiscIO::Region region,
                           u16 size_mb = 0x80);
std::string GetMemcardPath(std::string configured_filename, ExpansionInterface::Slot slot,
                           DiscIO::Region region, u16 size_mb = 0x80);
std::string GetGCIFolderPath(ExpansionInterface::Slot slot, DiscIO::Region region);
std::string GetGCIFolderPath(std::string configured_folder, ExpansionInterface::Slot slot,
                             DiscIO::Region region);
bool AreCheatsEnabled();
}  // namespace Config
