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
#include "Common/EnumMap.h"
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

const Info<bool> MAIN_SKIP_IPL{{System::Main, "Core", "SkipIPL"}, true};
const Info<PowerPC::CPUCore> MAIN_CPU_CORE{{System::Main, "Core", "CPUCore"},
                                           PowerPC::DefaultCPUCore()};
const Info<bool> MAIN_JIT_FOLLOW_BRANCH{{System::Main, "Core", "JITFollowBranch"}, true};
const Info<bool> MAIN_FASTMEM{{System::Main, "Core", "Fastmem"}, true};
const Info<bool> MAIN_PAGE_TABLE_FASTMEM{{System::Main, "Core", "PageTableFastmem"}, true};
const Info<bool> MAIN_FASTMEM_ARENA{{System::Main, "Core", "FastmemArena"}, true};
const Info<bool> MAIN_LARGE_ENTRY_POINTS_MAP{{System::Main, "Core", "LargeEntryPointsMap"}, true};
const Info<bool> MAIN_ACCURATE_CPU_CACHE{{System::Main, "Core", "AccurateCPUCache"}, false};
const Info<bool> MAIN_DSP_HLE{{System::Main, "Core", "DSPHLE"}, true};
#if defined(ANDROID)
// Currently enabled by default on Android because the performance boost is really needed.
constexpr bool DEFAULT_CPU_THREAD = true;
#else
constexpr bool DEFAULT_CPU_THREAD = false;
#endif
const Info<bool> MAIN_CPU_THREAD{{System::Main, "Core", "CPUThread"}, DEFAULT_CPU_THREAD};
const Info<bool> MAIN_LOAD_GAME_INTO_MEMORY{{System::Main, "Core", "LoadGameIntoMemory"}, false};
const Info<bool> MAIN_SYNC_ON_SKIP_IDLE{{System::Main, "Core", "SyncOnSkipIdle"}, true};
const Info<std::string> MAIN_DEFAULT_ISO{{System::Main, "Core", "DefaultISO"}, ""};
const Info<bool> MAIN_ENABLE_CHEATS{{System::Main, "Core", "EnableCheats"}, false};
const Info<int> MAIN_GC_LANGUAGE{{System::Main, "Core", "SelectedLanguage"}, 0};
const Info<bool> MAIN_OVERRIDE_REGION_SETTINGS{{System::Main, "Core", "OverrideRegionSettings"},
                                               false};
const Info<std::string> MAIN_MEMCARD_A_PATH{{System::Main, "Core", "MemcardAPath"}, ""};
const Info<std::string> MAIN_MEMCARD_B_PATH{{System::Main, "Core", "MemcardBPath"}, ""};
const Info<std::string>& GetInfoForMemcardPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static constexpr Common::EnumMap<const Info<std::string>*, ExpansionInterface::MAX_MEMCARD_SLOT>
      infos{
          &MAIN_MEMCARD_A_PATH,
          &MAIN_MEMCARD_B_PATH,
      };
  return *infos[slot];
}
const Info<std::string> MAIN_AGP_CART_A_PATH{{System::Main, "Core", "AgpCartAPath"}, ""};
const Info<std::string> MAIN_AGP_CART_B_PATH{{System::Main, "Core", "AgpCartBPath"}, ""};
const Info<std::string>& GetInfoForAGPCartPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static constexpr Common::EnumMap<const Info<std::string>*, ExpansionInterface::MAX_MEMCARD_SLOT>
      infos{
          &MAIN_AGP_CART_A_PATH,
          &MAIN_AGP_CART_B_PATH,
      };
  return *infos[slot];
}
const Info<std::string> MAIN_GCI_FOLDER_A_PATH{{System::Main, "Core", "GCIFolderAPath"}, ""};
const Info<std::string> MAIN_GCI_FOLDER_B_PATH{{System::Main, "Core", "GCIFolderBPath"}, ""};
const Info<std::string>& GetInfoForGCIPath(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static constexpr Common::EnumMap<const Info<std::string>*, ExpansionInterface::MAX_MEMCARD_SLOT>
      infos{
          &MAIN_GCI_FOLDER_A_PATH,
          &MAIN_GCI_FOLDER_B_PATH,
      };
  return *infos[slot];
}
const Info<std::string> MAIN_GCI_FOLDER_A_PATH_OVERRIDE{
    {System::Main, "Core", "GCIFolderAPathOverride"}, ""};
const Info<std::string> MAIN_GCI_FOLDER_B_PATH_OVERRIDE{
    {System::Main, "Core", "GCIFolderBPathOverride"}, ""};
const Info<std::string>& GetInfoForGCIPathOverride(ExpansionInterface::Slot slot)
{
  ASSERT(ExpansionInterface::IsMemcardSlot(slot));
  static constexpr Common::EnumMap<const Info<std::string>*, ExpansionInterface::MAX_MEMCARD_SLOT>
      infos{
          &MAIN_GCI_FOLDER_A_PATH_OVERRIDE,
          &MAIN_GCI_FOLDER_B_PATH_OVERRIDE,
      };
  return *infos[slot];
}

const Info<int> MAIN_MEMORY_CARD_SIZE{{System::Main, "Core", "MemoryCardSize"}, -1};

const Info<ExpansionInterface::EXIDeviceType> MAIN_SLOT_A{
    {System::Main, "Core", "SlotA"}, ExpansionInterface::EXIDeviceType::MemoryCardFolder};
const Info<ExpansionInterface::EXIDeviceType> MAIN_SLOT_B{{System::Main, "Core", "SlotB"},
                                                          ExpansionInterface::EXIDeviceType::None};
const Info<ExpansionInterface::EXIDeviceType> MAIN_SERIAL_PORT_1{
    {System::Main, "Core", "SerialPort1"}, ExpansionInterface::EXIDeviceType::None};
const Info<ExpansionInterface::EXIDeviceType> MAIN_SERIAL_PORT_2{
    {System::Main, "Core", "SerialPort2"}, ExpansionInterface::EXIDeviceType::None};

const Info<ExpansionInterface::EXIDeviceType>& GetInfoForEXIDevice(ExpansionInterface::Slot slot)
{
  static constexpr Common::EnumMap<const Info<ExpansionInterface::EXIDeviceType>*,
                                   ExpansionInterface::MAX_SLOT>
      infos{
          &MAIN_SLOT_A,
          &MAIN_SLOT_B,
          &MAIN_SERIAL_PORT_1,
          &MAIN_SERIAL_PORT_2,
      };
  return *infos[slot];
}

const Info<std::string> MAIN_BBA_MAC{{System::Main, "Core", "BBA_MAC"}, ""};
const Info<std::string> MAIN_BBA_XLINK_IP{{System::Main, "Core", "BBA_XLINK_IP"}, "127.0.0.1"};
const Info<bool> MAIN_BBA_XLINK_CHAT_OSD{{System::Main, "Core", "BBA_XLINK_CHAT_OSD"}, true};

// Schthack PSO Server - https://schtserv.com/
const Info<std::string> MAIN_BBA_BUILTIN_DNS{{System::Main, "Core", "BBA_BUILTIN_DNS"},
                                             "3.18.217.27"};
const Info<std::string> MAIN_BBA_TAPSERVER_DESTINATION{
    {System::Main, "Core", "BBA_TAPSERVER_DESTINATION"}, "/tmp/dolphin-tap"};
const Info<std::string> MAIN_MODEM_TAPSERVER_DESTINATION{
    {System::Main, "Core", "MODEM_TAPSERVER_DESTINATION"}, "/tmp/dolphin-modem-tap"};
const Info<std::string> MAIN_BBA_BUILTIN_IP{{System::Main, "Core", "BBA_BUILTIN_IP"}, ""};

const Info<SerialInterface::SIDevices>& GetInfoForSIDevice(int channel)
{
  static const Info<SerialInterface::SIDevices> infos[4]{
      Info<SerialInterface::SIDevices>{{System::Main, "Core", "SIDevice0"},
                                       SerialInterface::SIDEVICE_GC_CONTROLLER},
      Info<SerialInterface::SIDevices>{{System::Main, "Core", "SIDevice1"},
                                       SerialInterface::SIDEVICE_NONE},
      Info<SerialInterface::SIDevices>{{System::Main, "Core", "SIDevice2"},
                                       SerialInterface::SIDEVICE_NONE},
      Info<SerialInterface::SIDevices>{{System::Main, "Core", "SIDevice3"},
                                       SerialInterface::SIDEVICE_NONE},
  };
  return infos[channel];
}

const Info<bool>& GetInfoForSimulateKonga(int channel)
{
  static const Info<bool> infos[4]{
      Info<bool>{{System::Main, "Core", "SimulateKonga0"}, false},
      Info<bool>{{System::Main, "Core", "SimulateKonga1"}, false},
      Info<bool>{{System::Main, "Core", "SimulateKonga2"}, false},
      Info<bool>{{System::Main, "Core", "SimulateKonga3"}, false},
  };
  return infos[channel];
}

const Info<bool> MAIN_WII_SD_CARD{{System::Main, "Core", "WiiSDCard"}, true};
const Info<bool> MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC{
    {System::Main, "Core", "WiiSDCardEnableFolderSync"}, false};
const Info<u64> MAIN_WII_SD_CARD_FILESIZE{{System::Main, "Core", "WiiSDCardFilesize"}, 0};
const Info<bool> MAIN_WII_KEYBOARD{{System::Main, "Core", "WiiKeyboard"}, false};
const Info<bool> MAIN_WIIMOTE_CONTINUOUS_SCANNING{
    {System::Main, "Core", "WiimoteContinuousScanning"}, false};
const Info<std::string> MAIN_WIIMOTE_AUTO_CONNECT_ADDRESSES{
    {System::Main, "Core", "WiimoteAutoConnectAddresses"}, ""};
const Info<bool> MAIN_WIIMOTE_ENABLE_SPEAKER{{System::Main, "Core", "WiimoteEnableSpeaker"}, false};
const Info<bool> MAIN_MMU{{System::Main, "Core", "MMU"}, false};
const Info<bool> MAIN_PAUSE_ON_PANIC{{System::Main, "Core", "PauseOnPanic"}, false};
const Info<int> MAIN_BB_DUMP_PORT{{System::Main, "Core", "BBDumpPort"}, -1};
const Info<bool> MAIN_SYNC_GPU{{System::Main, "Core", "SyncGPU"}, false};
const Info<int> MAIN_SYNC_GPU_MAX_DISTANCE{{System::Main, "Core", "SyncGpuMaxDistance"}, 200000};
const Info<int> MAIN_SYNC_GPU_MIN_DISTANCE{{System::Main, "Core", "SyncGpuMinDistance"}, -200000};
const Info<float> MAIN_SYNC_GPU_OVERCLOCK{{System::Main, "Core", "SyncGpuOverclock"}, 1.0f};
const Info<bool> MAIN_FAST_DISC_SPEED{{System::Main, "Core", "FastDiscSpeed"}, false};
const Info<bool> MAIN_LOW_DCBZ_HACK{{System::Main, "Core", "LowDCBZHack"}, false};
const Info<bool> MAIN_FLOAT_EXCEPTIONS{{System::Main, "Core", "FloatExceptions"}, false};
const Info<bool> MAIN_DIVIDE_BY_ZERO_EXCEPTIONS{{System::Main, "Core", "DivByZeroExceptions"},
                                                false};
const Info<bool> MAIN_FPRF{{System::Main, "Core", "FPRF"}, false};
const Info<bool> MAIN_ACCURATE_NANS{{System::Main, "Core", "AccurateNaNs"}, false};
const Info<bool> MAIN_ACCURATE_FMADDS{{System::Main, "Core", "AccurateFmadds"}, true};
const Info<bool> MAIN_DISABLE_ICACHE{{System::Main, "Core", "DisableICache"}, false};
const Info<float> MAIN_OVERCLOCK{{System::Main, "Core", "Overclock"}, 1.0f};
const Info<bool> MAIN_OVERCLOCK_ENABLE{{System::Main, "Core", "OverclockEnable"}, false};
const Info<float> MAIN_VI_OVERCLOCK{{System::Main, "Core", "VIOverclock"}, 1.0f};
const Info<bool> MAIN_VI_OVERCLOCK_ENABLE{{System::Main, "Core", "VIOverclockEnable"}, false};
const Info<bool> MAIN_RAM_OVERRIDE_ENABLE{{System::Main, "Core", "RAMOverrideEnable"}, false};
const Info<u32> MAIN_MEM1_SIZE{{System::Main, "Core", "MEM1Size"}, Memory::MEM1_SIZE_RETAIL};
const Info<u32> MAIN_MEM2_SIZE{{System::Main, "Core", "MEM2Size"}, Memory::MEM2_SIZE_RETAIL};
const Info<std::string> MAIN_GFX_BACKEND{{System::Main, "Core", "GFXBackend"},
                                         VideoBackendBase::GetDefaultBackendConfigName()};
const Info<HSP::HSPDeviceType> MAIN_HSP_DEVICE{{System::Main, "Core", "HSPDevice"},
                                               HSP::HSPDeviceType::None};
const Info<u32> MAIN_ARAM_EXPANSION_SIZE{{System::Main, "Core", "ARAMExpansionSize"}, 0x400000};

const Info<std::string> MAIN_GPU_DETERMINISM_MODE{{System::Main, "Core", "GPUDeterminismMode"},
                                                  "auto"};
const Info<s32> MAIN_OVERRIDE_BOOT_IOS{{System::Main, "Core", "OverrideBootIOS"}, -1};

GPUDeterminismMode GetGPUDeterminismMode()
{
  auto mode = Config::Get(Config::MAIN_GPU_DETERMINISM_MODE);
  if (mode == "auto")
    return GPUDeterminismMode::Auto;
  if (mode == "none")
    return GPUDeterminismMode::Disabled;
  if (mode == "fake-completion")
    return GPUDeterminismMode::FakeCompletion;

  NOTICE_LOG(CORE, "Unknown GPU determinism mode %s", mode.c_str());
  return GPUDeterminismMode::Auto;
}

const Info<std::string> MAIN_PERF_MAP_DIR{{System::Main, "Core", "PerfMapDir"}, ""};
const Info<bool> MAIN_CUSTOM_RTC_ENABLE{{System::Main, "Core", "EnableCustomRTC"}, false};
// Measured in seconds since the unix epoch (1.1.1970).  Default is 1.1.2000; there are 7 leap years
// between those dates.
const Info<u32> MAIN_CUSTOM_RTC_VALUE{{System::Main, "Core", "CustomRTCValue"},
                                      (30 * 365 + 7) * 24 * 60 * 60};
const Info<DiscIO::Region> MAIN_FALLBACK_REGION{{System::Main, "Core", "FallbackRegion"},
                                                GetDefaultRegion()};
const Info<bool> MAIN_AUTO_DISC_CHANGE{{System::Main, "Core", "AutoDiscChange"}, false};
const Info<bool> MAIN_ALLOW_SD_WRITES{{System::Main, "Core", "WiiSDCardAllowWrites"}, true};
const Info<bool> MAIN_ENABLE_SAVESTATES{{System::Main, "Core", "EnableSaveStates"}, false};
const Info<bool> MAIN_REAL_WII_REMOTE_REPEAT_REPORTS{
    {System::Main, "Core", "RealWiiRemoteRepeatReports"}, true};
const Info<bool> MAIN_WII_WIILINK_ENABLE{{System::Main, "Core", "EnableWiiLink"}, false};

// Empty means use the Dolphin default URL
const Info<std::string> MAIN_WII_NUS_SHOP_URL{{System::Main, "Core", "WiiNusShopUrl"}, ""};

// Main.Display

const Info<bool> MAIN_RENDER_WINDOW_AUTOSIZE{{System::Main, "Display", "RenderWindowAutoSize"},
                                             false};

// Main.DSP

const Info<bool> MAIN_DSP_THREAD{{System::Main, "DSP", "DSPThread"}, false};
const Info<bool> MAIN_DSP_CAPTURE_LOG{{System::Main, "DSP", "CaptureLog"}, false};
const Info<bool> MAIN_DSP_JIT{{System::Main, "DSP", "EnableJIT"}, true};
const Info<bool> MAIN_DUMP_UCODE{{System::Main, "DSP", "DumpUCode"}, false};

// Main.General

const Info<std::string> MAIN_DUMP_PATH{{System::Main, "General", "DumpPath"}, ""};
const Info<std::string> MAIN_LOAD_PATH{{System::Main, "General", "LoadPath"}, ""};
const Info<std::string> MAIN_FS_PATH{{System::Main, "General", "NANDRootPath"}, ""};
const Info<std::string> MAIN_WII_SD_CARD_IMAGE_PATH{{System::Main, "General", "WiiSDCardPath"}, ""};
const Info<std::string> MAIN_WII_SD_CARD_SYNC_FOLDER_PATH{
    {System::Main, "General", "WiiSDCardSyncFolder"}, ""};
const Info<std::string> MAIN_WFS_PATH{{System::Main, "General", "WFSPath"}, ""};
const Info<std::string> MAIN_WIRELESS_MAC{{System::Main, "General", "WirelessMac"}, ""};
const Info<std::string> MAIN_SKYLANDERS_PATH{{System::Main, "General", "SkylandersCollectionPath"},
                                             ""};

// Main.GBA

#ifdef HAS_LIBMGBA
const Info<std::string> MAIN_GBA_BIOS_PATH{{System::Main, "GBA", "BIOS"}, ""};
const Info<std::string> MAIN_GBA_ROM_PATHS[5]{
    Info<std::string>{{System::Main, "GBA", "Rom1"}, ""},
    Info<std::string>{{System::Main, "GBA", "Rom2"}, ""},
    Info<std::string>{{System::Main, "GBA", "Rom3"}, ""},
    Info<std::string>{{System::Main, "GBA", "Rom4"}, ""},
    Info<std::string>{{System::Main, "GBA", "GBPlayerRom"}, ""},
};
const Info<std::string> MAIN_GBA_SAVES_PATH{{System::Main, "GBA", "SavesPath"}, ""};
const Info<bool> MAIN_GBA_SAVES_IN_ROM_PATH{{System::Main, "GBA", "SavesInRomPath"}, false};
#endif

// Main.Network

const Info<bool> MAIN_NETWORK_SSL_DUMP_READ{{System::Main, "Network", "SSLDumpRead"}, false};
const Info<bool> MAIN_NETWORK_SSL_DUMP_WRITE{{System::Main, "Network", "SSLDumpWrite"}, false};
const Info<bool> MAIN_NETWORK_SSL_VERIFY_CERTIFICATES{
    {System::Main, "Network", "SSLVerifyCertificates"}, true};
const Info<bool> MAIN_NETWORK_SSL_DUMP_ROOT_CA{{System::Main, "Network", "SSLDumpRootCA"}, false};
const Info<bool> MAIN_NETWORK_DUMP_BBA{{System::Main, "Network", "DumpBBA"}, false};
const Info<bool> MAIN_NETWORK_DUMP_AS_PCAP{{System::Main, "Network", "DumpAsPCAP"}, false};
// Default value based on:
//  - [RFC 1122] 4.2.3.5 TCP Connection Failures (at least 3 minutes)
//  - https://dolp.in/pr8759 hwtest (3 minutes and 10 seconds)
const Info<int> MAIN_NETWORK_TIMEOUT{{System::Main, "Network", "NetworkTimeout"}, 190};

// Main.Interface

const Info<bool> MAIN_USE_PANIC_HANDLERS{{System::Main, "Interface", "UsePanicHandlers"}, true};
const Info<bool> MAIN_ABORT_ON_PANIC_ALERT{{System::Main, "Interface", "AbortOnPanicAlert"}, false};
const Info<bool> MAIN_LOCK_CURSOR{{System::Main, "Interface", "LockCursor"}, false};

// Main.FifoPlayer

const Info<bool> MAIN_FIFOPLAYER_LOOP_REPLAY{{System::Main, "FifoPlayer", "LoopReplay"}, true};
const Info<bool> MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES{
    {System::Main, "FifoPlayer", "EarlyMemoryUpdates"}, false};

// Main.Movie

const Info<bool> MAIN_MOVIE_PAUSE_MOVIE{{System::Main, "Movie", "PauseMovie"}, false};
const Info<std::string> MAIN_MOVIE_MOVIE_AUTHOR{{System::Main, "Movie", "Author"}, ""};
const Info<bool> MAIN_MOVIE_SHOW_INPUT_DISPLAY{{System::Main, "Movie", "ShowInputDisplay"}, false};
const Info<bool> MAIN_MOVIE_SHOW_RTC{{System::Main, "Movie", "ShowRTC"}, false};
const Info<bool> MAIN_MOVIE_SHOW_RERECORD{{System::Main, "Movie", "ShowRerecord"}, false};
const Info<bool> MAIN_MOVIE_SHOW_OSD{{System::Main, "Movie", "ShowMovieWindow"}, false};

// Main.Input

const Info<bool> MAIN_INPUT_BACKGROUND_INPUT{{System::Main, "Input", "BackgroundInput"}, false};

// Main.Debug

const Info<bool> MAIN_DEBUG_JIT_OFF{{System::Main, "Debug", "JitOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_OFF{{System::Main, "Debug", "JitLoadStoreOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF{{System::Main, "Debug", "JitLoadStorelXzOff"},
                                                   false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF{{System::Main, "Debug", "JitLoadStorelwzOff"},
                                                   false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF{{System::Main, "Debug", "JitLoadStorelbzxOff"},
                                                    false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF{
    {System::Main, "Debug", "JitLoadStoreFloatingOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF{
    {System::Main, "Debug", "JitLoadStorePairedOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_FLOATING_POINT_OFF{{System::Main, "Debug", "JitFloatingPointOff"},
                                                   false};
const Info<bool> MAIN_DEBUG_JIT_INTEGER_OFF{{System::Main, "Debug", "JitIntegerOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_PAIRED_OFF{{System::Main, "Debug", "JitPairedOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF{
    {System::Main, "Debug", "JitSystemRegistersOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_BRANCH_OFF{{System::Main, "Debug", "JitBranchOff"}, false};
const Info<bool> MAIN_DEBUG_JIT_REGISTER_CACHE_OFF{{System::Main, "Debug", "JitRegisterCacheOff"},
                                                   false};

// Main.BluetoothPassthrough

const Info<bool> MAIN_BLUETOOTH_PASSTHROUGH_ENABLED{
    {System::Main, "BluetoothPassthrough", "Enabled"}, false};
const Info<int> MAIN_BLUETOOTH_PASSTHROUGH_VID{{System::Main, "BluetoothPassthrough", "VID"}, -1};
const Info<int> MAIN_BLUETOOTH_PASSTHROUGH_PID{{System::Main, "BluetoothPassthrough", "PID"}, -1};
const Info<std::string> MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS{
    {System::Main, "BluetoothPassthrough", "LinkKeys"}, ""};

// Main.USBPassthrough

const Info<bool> MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII{
    {System::Main, "USBPassthrough", "DisguisePlayStationAsWii"}, true};
const Info<std::string> MAIN_USB_PASSTHROUGH_DEVICES{{System::Main, "USBPassthrough", "Devices"},
                                                     ""};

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

const Info<bool> MAIN_EMULATE_SKYLANDER_PORTAL{
    {System::Main, "EmulatedUSBDevices", "EmulateSkylanderPortal"}, false};

const Info<bool> MAIN_EMULATE_INFINITY_BASE{
    {System::Main, "EmulatedUSBDevices", "EmulateInfinityBase"}, false};

const Info<bool> MAIN_EMULATE_WII_SPEAK{{System::Main, "EmulatedUSBDevices", "EmulateWiiSpeak"},
                                        false};

const Info<std::string> MAIN_WII_SPEAK_MICROPHONE{
    {System::Main, "EmulatedUSBDevices", "WiiSpeakMicrophone"}, ""};

const Info<bool> MAIN_WII_SPEAK_MUTED{{System::Main, "EmulatedUSBDevices", "WiiSpeakMuted"}, true};
const Info<s16> MAIN_WII_SPEAK_VOLUME_MODIFIER{
    {System::Main, "EmulatedUSBDevices", "WiiSpeakVolumeModifier"}, 0};

const Info<bool> MAIN_EMULATE_LOGITECH_MIC[EMULATED_LOGITECH_MIC_COUNT]{
    Info<bool>{{System::Main, "EmulatedUSBDevices", "EmulateLogitechMic1"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "EmulateLogitechMic2"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "EmulateLogitechMic3"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "EmulateLogitechMic4"}, false}};
const Info<std::string> MAIN_LOGITECH_MIC_MICROPHONE[EMULATED_LOGITECH_MIC_COUNT]{
    Info<std::string>{{System::Main, "EmulatedUSBDevices", "LogitechMic1Microphone"}, ""},
    Info<std::string>{{System::Main, "EmulatedUSBDevices", "LogitechMic2Microphone"}, ""},
    Info<std::string>{{System::Main, "EmulatedUSBDevices", "LogitechMic3Microphone"}, ""},
    Info<std::string>{{System::Main, "EmulatedUSBDevices", "LogitechMic4Microphone"}, ""}};
const Info<bool> MAIN_LOGITECH_MIC_MUTED[EMULATED_LOGITECH_MIC_COUNT]{
    Info<bool>{{System::Main, "EmulatedUSBDevices", "LogitechMic1Muted"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "LogitechMic2Muted"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "LogitechMic3Muted"}, false},
    Info<bool>{{System::Main, "EmulatedUSBDevices", "LogitechMic4Muted"}, false}};
const Info<s16> MAIN_LOGITECH_MIC_VOLUME_MODIFIER[EMULATED_LOGITECH_MIC_COUNT]{
    Info<s16>{{System::Main, "EmulatedUSBDevices", "LogitechMic1VolumeModifier"}, 0},
    Info<s16>{{System::Main, "EmulatedUSBDevices", "LogitechMic2VolumeModifier"}, 0},
    Info<s16>{{System::Main, "EmulatedUSBDevices", "LogitechMic3VolumeModifier"}, 0},
    Info<s16>{{System::Main, "EmulatedUSBDevices", "LogitechMic4VolumeModifier"}, 0}};

static std::string GetDefaultTriforceIPRedirections()
{
#if defined(ANDROID)
  return "0.0.0.0/0=127.0.0.1";
#else
  constexpr std::string_view entries[] = {

      // Mario Kart Arcade GP 1 + 2
      // This config allows for 4x Multicabinet on the same PC.
      "192.168.29.150:5000-5008=127.0.0.1:5000-5008 MarioKart Seat #1 Static",
      "192.168.29.151:5000-5008=127.0.0.1:5010-5018 MarioKart Seat #2 Static",
      "192.168.29.152:5000-5008=127.0.0.1:5020-5028 MarioKart Seat #3 Static",
      "192.168.29.153:5000-5008=127.0.0.1:5030-5038 MarioKart Seat #4 Static",
      // Ephemeral ports are constrained to differentiate incoming connections.
      "192.168.29.150=127.0.0.1:50000-50999 MarioKart Seat #1 Ephemeral",
      "192.168.29.151=127.0.0.1:51000-51999 MarioKart Seat #2 Ephemeral",
      "192.168.29.152=127.0.0.1:52000-52999 MarioKart Seat #3 Ephemeral",
      "192.168.29.153=127.0.0.1:53000-53999 MarioKart Seat #4 Ephemeral",
      // The cameras.
      "192.168.29.104-107=127.0.0.1 MarioKart namcam2",

      // CyCraft Connect IP
      "192.168.11.0/24=127.0.0.1 CyCraft",

      // The Key of Avalon
      // This config isn't usable as-is. It's just here for reference.
      "192.168.13.0/24=127.0.0.1 The Key of Avalon",

      // Sega ALL.Net
      "192.168.150.0/24=127.0.0.1 ALL.Net",
  };

  std::string joined;
  for (const std::string_view entry : entries)
  {
    if (!joined.empty())
      joined += ',';
    joined += entry;
  }
  return joined;
#endif
}

const Info<std::string> MAIN_TRIFORCE_IP_REDIRECTIONS{
    {System::Main, "Core", "TriforceIPRedirections"}, GetDefaultTriforceIPRedirections()};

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
    region = ToGameCubeRegion(Config::Get(Config::MAIN_FALLBACK_REGION));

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

std::string GetMemcardPath(ExpansionInterface::Slot slot, DiscIO::Region region, u16 size_mb)
{
  return GetMemcardPath(Config::Get(GetInfoForMemcardPath(slot)), slot, region, size_mb);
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
  return GetGCIFolderPath(Config::Get(GetInfoForGCIPath(slot)), slot, region);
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
  return Config::Get(::Config::MAIN_ENABLE_CHEATS);
}

}  // namespace Config
