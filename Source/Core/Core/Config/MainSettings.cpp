// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/MainSettings.h"
#include <retro_miscellaneous.h>

#include <cstdio>
#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Core/Config/DefaultLocale.h"
#include "Core/Core.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/HSP/HSP_Device.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/IOS/Network/Socket.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/USBUtils.h"
#include "DiscIO/Enums.h"
#include "VideoCommon/VideoBackendBase.h"

namespace Config
{
// Main.Core

config_bool_t MAIN_SKIP_IPL = CONFIG_SETTING(MAIN, "Core", "SkipIPL", true);
config_int_t MAIN_CPU_CORE =
    CONFIG_SETTING(MAIN, "Core", "CPUCore", static_cast<int>(PowerPC::DefaultCPUCore()));
config_bool_t MAIN_JIT_FOLLOW_BRANCH = CONFIG_SETTING(MAIN, "Core", "JITFollowBranch", true);
config_bool_t MAIN_FASTMEM = CONFIG_SETTING(MAIN, "Core", "Fastmem", true);
config_bool_t MAIN_PAGE_TABLE_FASTMEM = CONFIG_SETTING(MAIN, "Core", "PageTableFastmem", true);
config_bool_t MAIN_FASTMEM_ARENA = CONFIG_SETTING(MAIN, "Core", "FastmemArena", true);
config_bool_t MAIN_LARGE_ENTRY_POINTS_MAP =
    CONFIG_SETTING(MAIN, "Core", "LargeEntryPointsMap", true);
config_bool_t MAIN_ACCURATE_CPU_CACHE = CONFIG_SETTING(MAIN, "Core", "AccurateCPUCache", false);
config_bool_t MAIN_DSP_HLE = CONFIG_SETTING(MAIN, "Core", "DSPHLE", true);
#if defined(ANDROID)
// Currently enabled by default on Android because the performance boost is really needed.
constexpr bool DEFAULT_CPU_THREAD = true;
#else
constexpr bool DEFAULT_CPU_THREAD = false;
#endif
config_bool_t MAIN_CPU_THREAD = CONFIG_SETTING(MAIN, "Core", "CPUThread", DEFAULT_CPU_THREAD);
config_bool_t MAIN_LOAD_GAME_INTO_MEMORY =
    CONFIG_SETTING(MAIN, "Core", "LoadGameIntoMemory", false);
config_bool_t MAIN_SYNC_ON_SKIP_IDLE = CONFIG_SETTING(MAIN, "Core", "SyncOnSkipIdle", true);
config_string_t MAIN_DEFAULT_ISO = CONFIG_STRING(MAIN, "Core", "DefaultISO", "");
config_bool_t MAIN_ENABLE_CHEATS = CONFIG_SETTING(MAIN, "Core", "EnableCheats", false);
config_int_t MAIN_GC_LANGUAGE = CONFIG_SETTING(MAIN, "Core", "SelectedLanguage", 0);
config_bool_t MAIN_OVERRIDE_REGION_SETTINGS =
    CONFIG_SETTING(MAIN, "Core", "OverrideRegionSettings", false);
config_string_t MAIN_MEMCARD_A_PATH = CONFIG_STRING(MAIN, "Core", "MemcardAPath", "");
config_string_t MAIN_MEMCARD_B_PATH = CONFIG_STRING(MAIN, "Core", "MemcardBPath", "");
config_string_t* GetInfoForMemcardPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static config_string_t* const infos[] = {
      &MAIN_MEMCARD_A_PATH,
      &MAIN_MEMCARD_B_PATH,
  };
  return infos[int(slot)];
}
config_string_t MAIN_AGP_CART_A_PATH = CONFIG_STRING(MAIN, "Core", "AgpCartAPath", "");
config_string_t MAIN_AGP_CART_B_PATH = CONFIG_STRING(MAIN, "Core", "AgpCartBPath", "");
config_string_t* GetInfoForAGPCartPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static config_string_t* const infos[] = {
      &MAIN_AGP_CART_A_PATH,
      &MAIN_AGP_CART_B_PATH,
  };
  return infos[int(slot)];
}
config_string_t MAIN_GCI_FOLDER_A_PATH = CONFIG_STRING(MAIN, "Core", "GCIFolderAPath", "");
config_string_t MAIN_GCI_FOLDER_B_PATH = CONFIG_STRING(MAIN, "Core", "GCIFolderBPath", "");
config_string_t* GetInfoForGCIPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static config_string_t* const infos[] = {
      &MAIN_GCI_FOLDER_A_PATH,
      &MAIN_GCI_FOLDER_B_PATH,
  };
  return infos[int(slot)];
}
config_string_t MAIN_GCI_FOLDER_A_PATH_OVERRIDE =
    CONFIG_STRING(MAIN, "Core", "GCIFolderAPathOverride", "");
config_string_t MAIN_GCI_FOLDER_B_PATH_OVERRIDE =
    CONFIG_STRING(MAIN, "Core", "GCIFolderBPathOverride", "");
config_string_t* GetInfoForGCIPathOverride(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static config_string_t* const infos[] = {
      &MAIN_GCI_FOLDER_A_PATH_OVERRIDE,
      &MAIN_GCI_FOLDER_B_PATH_OVERRIDE,
  };
  return infos[int(slot)];
}

config_int_t MAIN_MEMORY_CARD_SIZE = CONFIG_SETTING(MAIN, "Core", "MemoryCardSize", -1);

config_int_t MAIN_SLOT_A = CONFIG_SETTING(
    MAIN, "Core", "SlotA", static_cast<int>(ExpansionInterface::EXIDeviceType::MemoryCardFolder));
config_int_t MAIN_SLOT_B = CONFIG_SETTING(
    MAIN, "Core", "SlotB", static_cast<int>(ExpansionInterface::EXIDeviceType::None));
config_int_t MAIN_SERIAL_PORT_1 = CONFIG_SETTING(
    MAIN, "Core", "SerialPort1", static_cast<int>(ExpansionInterface::EXIDeviceType::None));
config_int_t MAIN_SERIAL_PORT_2 = CONFIG_SETTING(
    MAIN, "Core", "SerialPort2", static_cast<int>(ExpansionInterface::EXIDeviceType::None));

config_int_t* GetInfoForEXIDevice(ExpansionInterface::Slot slot)
{
  static config_int_t* const infos[] = {
      &MAIN_SLOT_A,
      &MAIN_SLOT_B,
      &MAIN_SERIAL_PORT_1,
      &MAIN_SERIAL_PORT_2,
  };
  return infos[int(slot)];
}

config_string_t MAIN_BBA_MAC = CONFIG_STRING(MAIN, "Core", "BBA_MAC", "");
config_string_t MAIN_BBA_XLINK_IP = CONFIG_STRING(MAIN, "Core", "BBA_XLINK_IP", "127.0.0.1");
config_bool_t MAIN_BBA_XLINK_CHAT_OSD = CONFIG_SETTING(MAIN, "Core", "BBA_XLINK_CHAT_OSD", true);

// Schthack PSO Server - https://schtserv.com/
config_string_t MAIN_BBA_BUILTIN_DNS =
    CONFIG_STRING(MAIN, "Core", "BBA_BUILTIN_DNS", "3.18.217.27");
config_string_t MAIN_BBA_TAPSERVER_DESTINATION =
    CONFIG_STRING(MAIN, "Core", "BBA_TAPSERVER_DESTINATION", "/tmp/dolphin-tap");
config_string_t MAIN_MODEM_TAPSERVER_DESTINATION =
    CONFIG_STRING(MAIN, "Core", "MODEM_TAPSERVER_DESTINATION", "/tmp/dolphin-modem-tap");
config_string_t MAIN_BBA_BUILTIN_IP = CONFIG_STRING(MAIN, "Core", "BBA_BUILTIN_IP", "");

config_int_t* GetInfoForSIDevice(int channel)
{
  static config_int_t infos[4] = {
      CONFIG_SETTING(MAIN, "Core", "SIDevice0",
                     static_cast<int>(SerialInterface::SIDEVICE_GC_CONTROLLER)),
      CONFIG_SETTING(MAIN, "Core", "SIDevice1", static_cast<int>(SerialInterface::SIDEVICE_NONE)),
      CONFIG_SETTING(MAIN, "Core", "SIDevice2", static_cast<int>(SerialInterface::SIDEVICE_NONE)),
      CONFIG_SETTING(MAIN, "Core", "SIDevice3", static_cast<int>(SerialInterface::SIDEVICE_NONE)),
  };
  return &infos[channel];
}

config_bool_t* GetInfoForSimulateKonga(int channel)
{
  static config_bool_t infos[4] = {
      CONFIG_SETTING(MAIN, "Core", "SimulateKonga0", false),
      CONFIG_SETTING(MAIN, "Core", "SimulateKonga1", false),
      CONFIG_SETTING(MAIN, "Core", "SimulateKonga2", false),
      CONFIG_SETTING(MAIN, "Core", "SimulateKonga3", false),
  };
  return &infos[channel];
}

config_bool_t MAIN_WII_SD_CARD = CONFIG_SETTING(MAIN, "Core", "WiiSDCard", true);
config_bool_t MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC =
    CONFIG_SETTING(MAIN, "Core", "WiiSDCardEnableFolderSync", false);
config_u64_t MAIN_WII_SD_CARD_FILESIZE = CONFIG_STRING(MAIN, "Core", "WiiSDCardFilesize", 0);
config_bool_t MAIN_WII_KEYBOARD = CONFIG_SETTING(MAIN, "Core", "WiiKeyboard", false);
config_bool_t MAIN_WIIMOTE_CONTINUOUS_SCANNING =
    CONFIG_SETTING(MAIN, "Core", "WiimoteContinuousScanning", false);
config_string_t MAIN_WIIMOTE_AUTO_CONNECT_ADDRESSES =
    CONFIG_STRING(MAIN, "Core", "WiimoteAutoConnectAddresses", "");
config_bool_t MAIN_WIIMOTE_ENABLE_SPEAKER =
    CONFIG_SETTING(MAIN, "Core", "WiimoteEnableSpeaker", false);
config_bool_t MAIN_MMU = CONFIG_SETTING(MAIN, "Core", "MMU", false);
config_bool_t MAIN_PAUSE_ON_PANIC = CONFIG_SETTING(MAIN, "Core", "PauseOnPanic", false);
config_int_t MAIN_BB_DUMP_PORT = CONFIG_SETTING(MAIN, "Core", "BBDumpPort", -1);
config_bool_t MAIN_SYNC_GPU = CONFIG_SETTING(MAIN, "Core", "SyncGPU", false);
config_int_t MAIN_SYNC_GPU_MAX_DISTANCE =
    CONFIG_SETTING(MAIN, "Core", "SyncGpuMaxDistance", 200000);
config_int_t MAIN_SYNC_GPU_MIN_DISTANCE =
    CONFIG_SETTING(MAIN, "Core", "SyncGpuMinDistance", -200000);
config_float_t MAIN_SYNC_GPU_OVERCLOCK = CONFIG_SETTING(MAIN, "Core", "SyncGpuOverclock", 1.0f);
config_bool_t MAIN_FAST_DISC_SPEED = CONFIG_SETTING(MAIN, "Core", "FastDiscSpeed", false);
config_bool_t MAIN_LOW_DCBZ_HACK = CONFIG_SETTING(MAIN, "Core", "LowDCBZHack", false);
config_bool_t MAIN_FLOAT_EXCEPTIONS = CONFIG_SETTING(MAIN, "Core", "FloatExceptions", false);
config_bool_t MAIN_DIVIDE_BY_ZERO_EXCEPTIONS =
    CONFIG_SETTING(MAIN, "Core", "DivByZeroExceptions", false);
config_bool_t MAIN_FPRF = CONFIG_SETTING(MAIN, "Core", "FPRF", false);
config_bool_t MAIN_ACCURATE_NANS = CONFIG_SETTING(MAIN, "Core", "AccurateNaNs", false);
config_bool_t MAIN_ACCURATE_FMADDS = CONFIG_SETTING(MAIN, "Core", "AccurateFmadds", true);
config_bool_t MAIN_DISABLE_ICACHE = CONFIG_SETTING(MAIN, "Core", "DisableICache", false);
config_float_t MAIN_OVERCLOCK = CONFIG_SETTING(MAIN, "Core", "Overclock", 1.0f);
config_bool_t MAIN_OVERCLOCK_ENABLE = CONFIG_SETTING(MAIN, "Core", "OverclockEnable", false);
config_float_t MAIN_VI_OVERCLOCK = CONFIG_SETTING(MAIN, "Core", "VIOverclock", 1.0f);
config_bool_t MAIN_VI_OVERCLOCK_ENABLE = CONFIG_SETTING(MAIN, "Core", "VIOverclockEnable", false);
config_bool_t MAIN_RAM_OVERRIDE_ENABLE = CONFIG_SETTING(MAIN, "Core", "RAMOverrideEnable", false);
config_uint_t MAIN_MEM1_SIZE = CONFIG_SETTING(MAIN, "Core", "MEM1Size", Memory::MEM1_SIZE_RETAIL);
config_uint_t MAIN_MEM2_SIZE = CONFIG_SETTING(MAIN, "Core", "MEM2Size", Memory::MEM2_SIZE_RETAIL);
config_string_t MAIN_GFX_BACKEND =
    CONFIG_STRING(MAIN, "Core", "GFXBackend", VideoBackendBase::GetDefaultBackendConfigName());
config_int_t MAIN_HSP_DEVICE =
    CONFIG_SETTING(MAIN, "Core", "HSPDevice", static_cast<int>(HSP::HSPDeviceType::None));
config_uint_t MAIN_ARAM_EXPANSION_SIZE =
    CONFIG_SETTING(MAIN, "Core", "ARAMExpansionSize", 0x400000);

config_string_t MAIN_GPU_DETERMINISM_MODE =
    CONFIG_STRING(MAIN, "Core", "GPUDeterminismMode", "auto");
config_int_t MAIN_OVERRIDE_BOOT_IOS = CONFIG_SETTING(MAIN, "Core", "OverrideBootIOS", -1);

GPUDeterminismMode GetGPUDeterminismMode()
{
  GPUDeterminismMode mode = GPUDeterminismMode::Auto;
  config_read_string(
      &MAIN_GPU_DETERMINISM_MODE,
      [](void* user, const char* value) {
        if (!std::strcmp(value, "none"))
          *static_cast<GPUDeterminismMode*>(user) = GPUDeterminismMode::Disabled;
        else if (!std::strcmp(value, "fake-completion"))
          *static_cast<GPUDeterminismMode*>(user) = GPUDeterminismMode::FakeCompletion;
        else if (std::strcmp(value, "auto"))
          NOTICE_LOG(CORE, "Unknown GPU determinism mode %s", value);
      },
      &mode);
  return mode;
}

config_string_t MAIN_PERF_MAP_DIR = CONFIG_STRING(MAIN, "Core", "PerfMapDir", "");
config_bool_t MAIN_CUSTOM_RTC_ENABLE = CONFIG_SETTING(MAIN, "Core", "EnableCustomRTC", false);
// Measured in seconds since the unix epoch (1.1.1970).  Default is 1.1.2000; there are 7 leap years
// between those dates.
config_uint_t MAIN_CUSTOM_RTC_VALUE =
    CONFIG_SETTING(MAIN, "Core", "CustomRTCValue", (30 * 365 + 7) * 24 * 60 * 60);
config_int_t MAIN_FALLBACK_REGION =
    CONFIG_SETTING(MAIN, "Core", "FallbackRegion", static_cast<int>(GetDefaultRegion()));
config_bool_t MAIN_AUTO_DISC_CHANGE = CONFIG_SETTING(MAIN, "Core", "AutoDiscChange", false);
config_bool_t MAIN_ALLOW_SD_WRITES = CONFIG_SETTING(MAIN, "Core", "WiiSDCardAllowWrites", true);
config_bool_t MAIN_ENABLE_SAVESTATES = CONFIG_SETTING(MAIN, "Core", "EnableSaveStates", false);
config_bool_t MAIN_REAL_WII_REMOTE_REPEAT_REPORTS =
    CONFIG_SETTING(MAIN, "Core", "RealWiiRemoteRepeatReports", true);
config_bool_t MAIN_WII_WIILINK_ENABLE = CONFIG_SETTING(MAIN, "Core", "EnableWiiLink", false);

// Empty means use the Dolphin default URL
config_string_t MAIN_WII_NUS_SHOP_URL = CONFIG_STRING(MAIN, "Core", "WiiNusShopUrl", "");

// Main.Display

config_bool_t MAIN_RENDER_WINDOW_AUTOSIZE =
    CONFIG_SETTING(MAIN, "Display", "RenderWindowAutoSize", false);

// Main.DSP

config_bool_t MAIN_DSP_THREAD = CONFIG_SETTING(MAIN, "DSP", "DSPThread", false);
config_bool_t MAIN_DSP_CAPTURE_LOG = CONFIG_SETTING(MAIN, "DSP", "CaptureLog", false);
config_bool_t MAIN_DSP_JIT = CONFIG_SETTING(MAIN, "DSP", "EnableJIT", true);
config_bool_t MAIN_DUMP_UCODE = CONFIG_SETTING(MAIN, "DSP", "DumpUCode", false);

// Main.General

config_string_t MAIN_DUMP_PATH = CONFIG_STRING(MAIN, "General", "DumpPath", "");
config_string_t MAIN_LOAD_PATH = CONFIG_STRING(MAIN, "General", "LoadPath", "");
config_string_t MAIN_FS_PATH = CONFIG_STRING(MAIN, "General", "NANDRootPath", "");
config_string_t MAIN_WII_SD_CARD_IMAGE_PATH = CONFIG_STRING(MAIN, "General", "WiiSDCardPath", "");
config_string_t MAIN_WII_SD_CARD_SYNC_FOLDER_PATH =
    CONFIG_STRING(MAIN, "General", "WiiSDCardSyncFolder", "");
config_string_t MAIN_WFS_PATH = CONFIG_STRING(MAIN, "General", "WFSPath", "");
config_string_t MAIN_WIRELESS_MAC = CONFIG_STRING(MAIN, "General", "WirelessMac", "");
config_string_t MAIN_SKYLANDERS_PATH =
    CONFIG_STRING(MAIN, "General", "SkylandersCollectionPath", "");

// Main.GBA

#ifdef HAS_LIBMGBA
config_string_t MAIN_GBA_BIOS_PATH = CONFIG_STRING(MAIN, "GBA", "BIOS", "");
config_string_t MAIN_GBA_ROM_PATHS[5] = {
    CONFIG_STRING(MAIN, "GBA", "Rom1", ""),        CONFIG_STRING(MAIN, "GBA", "Rom2", ""),
    CONFIG_STRING(MAIN, "GBA", "Rom3", ""),        CONFIG_STRING(MAIN, "GBA", "Rom4", ""),
    CONFIG_STRING(MAIN, "GBA", "GBPlayerRom", ""),
};
config_string_t MAIN_GBA_SAVES_PATH = CONFIG_STRING(MAIN, "GBA", "SavesPath", "");
config_bool_t MAIN_GBA_SAVES_IN_ROM_PATH = CONFIG_SETTING(MAIN, "GBA", "SavesInRomPath", false);
#endif

// Main.Network

config_bool_t MAIN_NETWORK_SSL_DUMP_READ = CONFIG_SETTING(MAIN, "Network", "SSLDumpRead", false);
config_bool_t MAIN_NETWORK_SSL_DUMP_WRITE = CONFIG_SETTING(MAIN, "Network", "SSLDumpWrite", false);
config_bool_t MAIN_NETWORK_SSL_VERIFY_CERTIFICATES =
    CONFIG_SETTING(MAIN, "Network", "SSLVerifyCertificates", true);
config_bool_t MAIN_NETWORK_SSL_DUMP_ROOT_CA =
    CONFIG_SETTING(MAIN, "Network", "SSLDumpRootCA", false);
config_bool_t MAIN_NETWORK_DUMP_BBA = CONFIG_SETTING(MAIN, "Network", "DumpBBA", false);
config_bool_t MAIN_NETWORK_DUMP_AS_PCAP = CONFIG_SETTING(MAIN, "Network", "DumpAsPCAP", false);
// Default value based on:
//  - [RFC 1122] 4.2.3.5 TCP Connection Failures (at least 3 minutes)
//  - https://dolp.in/pr8759 hwtest (3 minutes and 10 seconds)
config_int_t MAIN_NETWORK_TIMEOUT = CONFIG_SETTING(MAIN, "Network", "NetworkTimeout", 190);

// Main.Interface

config_bool_t MAIN_USE_PANIC_HANDLERS = CONFIG_SETTING(MAIN, "Interface", "UsePanicHandlers", true);
config_bool_t MAIN_ABORT_ON_PANIC_ALERT =
    CONFIG_SETTING(MAIN, "Interface", "AbortOnPanicAlert", false);
config_bool_t MAIN_LOCK_CURSOR = CONFIG_SETTING(MAIN, "Interface", "LockCursor", false);

// Main.FifoPlayer

config_bool_t MAIN_FIFOPLAYER_LOOP_REPLAY = CONFIG_SETTING(MAIN, "FifoPlayer", "LoopReplay", true);
config_bool_t MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES =
    CONFIG_SETTING(MAIN, "FifoPlayer", "EarlyMemoryUpdates", false);

// Main.Movie

config_bool_t MAIN_MOVIE_PAUSE_MOVIE = CONFIG_SETTING(MAIN, "Movie", "PauseMovie", false);
config_string_t MAIN_MOVIE_MOVIE_AUTHOR = CONFIG_STRING(MAIN, "Movie", "Author", "");
config_bool_t MAIN_MOVIE_SHOW_INPUT_DISPLAY =
    CONFIG_SETTING(MAIN, "Movie", "ShowInputDisplay", false);
config_bool_t MAIN_MOVIE_SHOW_RTC = CONFIG_SETTING(MAIN, "Movie", "ShowRTC", false);
config_bool_t MAIN_MOVIE_SHOW_RERECORD = CONFIG_SETTING(MAIN, "Movie", "ShowRerecord", false);
config_bool_t MAIN_MOVIE_SHOW_OSD = CONFIG_SETTING(MAIN, "Movie", "ShowMovieWindow", false);

// Main.Input

config_bool_t MAIN_INPUT_BACKGROUND_INPUT = CONFIG_SETTING(MAIN, "Input", "BackgroundInput", false);

// Main.Debug

config_bool_t MAIN_DEBUG_JIT_OFF = CONFIG_SETTING(MAIN, "Debug", "JitOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStoreOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStorelXzOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStorelwzOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStorelbzxOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStoreFloatingOff", false);
config_bool_t MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitLoadStorePairedOff", false);
config_bool_t MAIN_DEBUG_JIT_FLOATING_POINT_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitFloatingPointOff", false);
config_bool_t MAIN_DEBUG_JIT_INTEGER_OFF = CONFIG_SETTING(MAIN, "Debug", "JitIntegerOff", false);
config_bool_t MAIN_DEBUG_JIT_PAIRED_OFF = CONFIG_SETTING(MAIN, "Debug", "JitPairedOff", false);
config_bool_t MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitSystemRegistersOff", false);
config_bool_t MAIN_DEBUG_JIT_BRANCH_OFF = CONFIG_SETTING(MAIN, "Debug", "JitBranchOff", false);
config_bool_t MAIN_DEBUG_JIT_REGISTER_CACHE_OFF =
    CONFIG_SETTING(MAIN, "Debug", "JitRegisterCacheOff", false);

// Main.BluetoothPassthrough

config_bool_t MAIN_BLUETOOTH_PASSTHROUGH_ENABLED =
    CONFIG_SETTING(MAIN, "BluetoothPassthrough", "Enabled", false);
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_VID =
    CONFIG_SETTING(MAIN, "BluetoothPassthrough", "VID", -1);
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_PID =
    CONFIG_SETTING(MAIN, "BluetoothPassthrough", "PID", -1);
config_string_t MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS =
    CONFIG_STRING(MAIN, "BluetoothPassthrough", "LinkKeys", "");

// Main.USBPassthrough

config_bool_t MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII =
    CONFIG_SETTING(MAIN, "USBPassthrough", "DisguisePlayStationAsWii", true);
config_string_t MAIN_USB_PASSTHROUGH_DEVICES = CONFIG_STRING(MAIN, "USBPassthrough", "Devices", "");

// A hex number from begin, read as far as hex digits go, into *out; false when there is no digit
// or it does not fit 16 bits
static bool ParseUSBIdHex(const char* begin, const char* end, u16* out)
{
  u32 value = 0;
  const char* p = begin;
  for (; p != end; p++)
  {
    u32 digit;
    if (*p >= '0' && *p <= '9')
      digit = static_cast<u32>(*p - '0');
    else if (*p >= 'a' && *p <= 'f')
      digit = static_cast<u32>(*p - 'a' + 10);
    else if (*p >= 'A' && *p <= 'F')
      digit = static_cast<u32>(*p - 'A' + 10);
    else
      break;
    if (value > 0xFFFF)
      continue;
    value = value * 16 + digit;
  }
  if (p == begin || value > 0xFFFF)
    return false;
  *out = static_cast<u16>(value);
  return true;
}

bool USBDeviceListHas(const char* list, const USBUtils::DeviceInfo* device)
{
  const char* entry = list;
  for (;;)
  {
    const char* entry_end = std::strchr(entry, ',');
    if (!entry_end)
      entry_end = entry + std::strlen(entry);

    const char* colon = static_cast<const char*>(std::memchr(entry, ':', entry_end - entry));
    USBUtils::DeviceInfo info;
    if (colon && ParseUSBIdHex(entry, colon, &info.vid) &&
        ParseUSBIdHex(colon + 1, entry_end, &info.pid) &&
        (!device || (info.vid == device->vid && info.pid == device->pid)))
    {
      return true;
    }

    if (!*entry_end)
      return false;
    entry = entry_end + 1;
  }
}

// Main.EmulatedUSBDevices

config_bool_t MAIN_EMULATE_SKYLANDER_PORTAL =
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateSkylanderPortal", false);

config_bool_t MAIN_EMULATE_INFINITY_BASE =
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateInfinityBase", false);

config_bool_t MAIN_EMULATE_WII_SPEAK =
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateWiiSpeak", false);

config_string_t MAIN_WII_SPEAK_MICROPHONE =
    CONFIG_STRING(MAIN, "EmulatedUSBDevices", "WiiSpeakMicrophone", "");

config_bool_t MAIN_WII_SPEAK_MUTED =
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "WiiSpeakMuted", true);
config_int_t MAIN_WII_SPEAK_VOLUME_MODIFIER =
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "WiiSpeakVolumeModifier", 0);

config_bool_t MAIN_EMULATE_LOGITECH_MIC[EMULATED_LOGITECH_MIC_COUNT] = {
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic1", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic2", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic3", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic4", false),
};
config_string_t MAIN_LOGITECH_MIC_MICROPHONE[EMULATED_LOGITECH_MIC_COUNT] = {
    CONFIG_STRING(MAIN, "EmulatedUSBDevices", "LogitechMic1Microphone", ""),
    CONFIG_STRING(MAIN, "EmulatedUSBDevices", "LogitechMic2Microphone", ""),
    CONFIG_STRING(MAIN, "EmulatedUSBDevices", "LogitechMic3Microphone", ""),
    CONFIG_STRING(MAIN, "EmulatedUSBDevices", "LogitechMic4Microphone", ""),
};
config_bool_t MAIN_LOGITECH_MIC_MUTED[EMULATED_LOGITECH_MIC_COUNT] = {
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic1Muted", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic2Muted", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic3Muted", false),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic4Muted", false),
};
config_int_t MAIN_LOGITECH_MIC_VOLUME_MODIFIER[EMULATED_LOGITECH_MIC_COUNT] = {
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic1VolumeModifier", 0),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic2VolumeModifier", 0),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic3VolumeModifier", 0),
    CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic4VolumeModifier", 0),
};

static constexpr const char* DEFAULT_TRIFORCE_IP_REDIRECTIONS =
#if defined(ANDROID)
    "0.0.0.0/0=127.0.0.1";
#else
    // Mario Kart Arcade GP 1 + 2
    // This config allows for 4x Multicabinet on the same PC.
    "192.168.29.150:5000-5008=127.0.0.1:5000-5008 MarioKart Seat #1 Static,"
    "192.168.29.151:5000-5008=127.0.0.1:5010-5018 MarioKart Seat #2 Static,"
    "192.168.29.152:5000-5008=127.0.0.1:5020-5028 MarioKart Seat #3 Static,"
    "192.168.29.153:5000-5008=127.0.0.1:5030-5038 MarioKart Seat #4 Static,"
    // Ephemeral ports are constrained to differentiate incoming connections.
    "192.168.29.150=127.0.0.1:50000-50999 MarioKart Seat #1 Ephemeral,"
    "192.168.29.151=127.0.0.1:51000-51999 MarioKart Seat #2 Ephemeral,"
    "192.168.29.152=127.0.0.1:52000-52999 MarioKart Seat #3 Ephemeral,"
    "192.168.29.153=127.0.0.1:53000-53999 MarioKart Seat #4 Ephemeral,"
    // The cameras.
    "192.168.29.104-107=127.0.0.1 MarioKart namcam2,"

    // CyCraft Connect IP
    "192.168.11.0/24=127.0.0.1 CyCraft,"

    // The Key of Avalon
    // This config isn't usable as-is. It's just here for reference.
    "192.168.13.0/24=127.0.0.1 The Key of Avalon,"

    // Sega ALL.Net
    "192.168.150.0/24=127.0.0.1 ALL.Net";
#endif

config_string_t MAIN_TRIFORCE_IP_REDIRECTIONS =
    CONFIG_STRING(MAIN, "Core", "TriforceIPRedirections", DEFAULT_TRIFORCE_IP_REDIRECTIONS);

// Main.WiimoteAudioRouting

// The reason we need this function is because some memory card code
// expects to get a non-NTSC-K region even if we're emulating an NTSC-K Wii.
DiscIO::Region ToGameCubeRegion(DiscIO::Region region)
{
  if (region != DiscIO::Region::NTSC_K)
    return region;

  // GameCube has no NTSC-K region. No choice of replacement value is completely
  // non-arbitrary, but let's go with NTSC-J since Korean GameCubes are NTSC-J.
  return DiscIO::Region::NTSC_J;
}

const char* GetDirectoryForRegion(DiscIO::Region region, RegionDirectoryStyle style)
{
  if (region == DiscIO::Region::Unknown)
    region = ToGameCubeRegion(
        static_cast<DiscIO::Region>(config_get_int(&Config::MAIN_FALLBACK_REGION)));

  switch (region)
  {
  case DiscIO::Region::NTSC_J:
    return style == RegionDirectoryStyle::Legacy ? JAP_DIR : JPN_DIR;

  case DiscIO::Region::NTSC_U:
    return USA_DIR;

  case DiscIO::Region::PAL:
    return EUR_DIR;

  case DiscIO::Region::NTSC_K:
    // See ToGameCubeRegion
    ASSERT_MSG(BOOT, false, "NTSC-K is not a valid GameCube region");
    return style == RegionDirectoryStyle::Legacy ? JAP_DIR : JPN_DIR;

  case DiscIO::Region::DEV:
    return DEV_DIR;

  default:
    ASSERT_MSG(BOOT, false, "Default case should not be reached");
    return EUR_DIR;
  }
}

std::string GetBootROMPath(const std::string& region_directory)
{
  const std::string path = std::string(common_file_user_path(D_GCUSER_IDX)) + DIR_SEP +
                           region_directory + DIR_SEP GC_IPL;
  if (!common_file_exists(path.c_str()))
    return std::string(common_file_sys_directory()) + GC_SYS_DIR + DIR_SEP + region_directory +
           DIR_SEP GC_IPL;
  return path;
}

static std::string GetText(const config_string_t* setting)
{
  std::string text;
  config_read_string(
      setting, [](void* user, const char* value) { *static_cast<std::string*>(user) = value; },
      &text);
  return text;
}

std::string GetMemcardPath(ExpansionInterface::Slot slot, DiscIO::Region region, u16 size_mb)
{
  return GetMemcardPath(GetText(GetInfoForMemcardPath(slot)), slot, region, size_mb);
}

std::string GetMemcardPath(std::string configured_filename, ExpansionInterface::Slot slot,
                           DiscIO::Region region, u16 size_mb)
{
  char blocks_string[16] = "";
  if (size_mb < Memcard::MBIT_SIZE_MEMORY_CARD_2043)
    snprintf(blocks_string, sizeof(blocks_string), ".%u", Memcard::MbitToFreeBlocks(size_mb));

  if (configured_filename.empty())
  {
    // Use default memcard path if there is no user defined one.
    const bool is_slot_a = slot == ExpansionInterface::Slot::A;
    const std::string region_string =
        Config::GetDirectoryForRegion(Config::ToGameCubeRegion(region));
    char text[PATH_MAX_LENGTH];
    snprintf(text, sizeof(text), "%s%s.%s%s.raw", common_file_user_path(D_GCUSER_IDX),
             is_slot_a ? GC_MEMCARDA : GC_MEMCARDB, region_string.c_str(), blocks_string);
    return text;
  }

  // Custom path is expected to be stored in the form of
  // "/path/to/file.{region_code}.raw"
  // with an arbitrary but supported region code.
  // Try to extract and replace that region code.
  // If there's no region code just insert one before the extension.

  size_t dir_end = 0;
  size_t name_end = 0;
  common_path_unify_separators(configured_filename.data(), configured_filename.size());
  common_path_split(configured_filename.data(), configured_filename.size(), &dir_end, &name_end);
  std::string_view name(configured_filename.data() + dir_end, name_end - dir_end);

  constexpr std::string_view us_region = "." USA_DIR;
  constexpr std::string_view jp_region = "." JAP_DIR;
  constexpr std::string_view eu_region = "." EUR_DIR;
  constexpr std::string_view dv_region = "." DEV_DIR;
  if (name.ends_with(us_region))
  {
    name = name.substr(0, name.size() - us_region.size());
  }
  else if (name.ends_with(jp_region))
  {
    name = name.substr(0, name.size() - jp_region.size());
  }
  else if (name.ends_with(eu_region))
  {
    name = name.substr(0, name.size() - eu_region.size());
  }
  else if (name.ends_with(dv_region))
  {
    name = name.substr(0, name.size() - dv_region.size());
  }

  const DiscIO::Region used_region = region;
  char text[PATH_MAX_LENGTH];
  snprintf(text, sizeof(text), "%.*s%.*s.%s%s%s", static_cast<int>(dir_end),
           configured_filename.c_str(), static_cast<int>(name.size()), name.data(),
           Config::GetDirectoryForRegion(Config::ToGameCubeRegion(used_region)), blocks_string,
           configured_filename.c_str() + name_end);
  return text;
}

std::string GetGCIFolderPath(ExpansionInterface::Slot slot, DiscIO::Region region)
{
  return GetGCIFolderPath(GetText(GetInfoForGCIPath(slot)), slot, region);
}

std::string GetGCIFolderPath(std::string configured_folder, ExpansionInterface::Slot slot,
                             DiscIO::Region region)
{
  if (configured_folder.empty())
  {
    const auto region_dir = Config::GetDirectoryForRegion(Config::ToGameCubeRegion(region));
    const bool is_slot_a = slot == ExpansionInterface::Slot::A;
    char text[PATH_MAX_LENGTH];
    snprintf(text, sizeof(text), "%s%s/Card %c", common_file_user_path(D_GCUSER_IDX), region_dir,
             is_slot_a ? 'A' : 'B');
    return text;
  }

  // Custom path is expected to be stored in the form of
  // "/path/to/folder/{region_code}"
  // with an arbitrary but supported region code.
  // Try to extract and replace that region code.
  // If there's no region code just insert one at the end.

  common_path_unify_separators(configured_folder.data(), configured_folder.size());
  while (configured_folder.ends_with('/'))
    configured_folder.pop_back();

  constexpr std::string_view us_region = "/" USA_DIR;
  constexpr std::string_view jp_region = "/" JPN_DIR;
  constexpr std::string_view eu_region = "/" EUR_DIR;
  constexpr std::string_view dv_region = "/" DEV_DIR;
  std::string_view base_path = configured_folder;
  if (base_path.ends_with(us_region))
  {
    base_path = base_path.substr(0, base_path.size() - us_region.size());
  }
  else if (base_path.ends_with(jp_region))
  {
    base_path = base_path.substr(0, base_path.size() - jp_region.size());
  }
  else if (base_path.ends_with(eu_region))
  {
    base_path = base_path.substr(0, base_path.size() - eu_region.size());
  }
  else if (base_path.ends_with(dv_region))
  {
    base_path = base_path.substr(0, base_path.size() - dv_region.size());
  }

  const DiscIO::Region used_region = region;
  char text[PATH_MAX_LENGTH];
  snprintf(text, sizeof(text), "%.*s/%s", static_cast<int>(base_path.size()), base_path.data(),
           Config::GetDirectoryForRegion(Config::ToGameCubeRegion(used_region),
                                         Config::RegionDirectoryStyle::Modern));
  return text;
}

bool AreCheatsEnabled()
{
  return config_get_bool(&::Config::MAIN_ENABLE_CHEATS);
}

}  // namespace Config
