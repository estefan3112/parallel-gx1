/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Config/MainSettings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Core/HW/HSP/HSP_Device.h"
#include "Core/HW/SI/SI_Types.h"
#include "Core/PowerPC/CPUCoreBase.h"

/* Main.Core */

config_bool_t MAIN_SKIP_IPL = CONFIG_SETTING(MAIN, "Core", "SkipIPL", true);
config_int_t MAIN_CPU_CORE = CONFIG_SETTING(MAIN, "Core", "CPUCore", CPU_CORE_PLATFORM_DEFAULT);
config_bool_t MAIN_JIT_FOLLOW_BRANCH = CONFIG_SETTING(MAIN, "Core", "JITFollowBranch", true);
config_bool_t MAIN_FASTMEM = CONFIG_SETTING(MAIN, "Core", "Fastmem", true);
config_bool_t MAIN_PAGE_TABLE_FASTMEM = CONFIG_SETTING(MAIN, "Core", "PageTableFastmem", true);
config_bool_t MAIN_FASTMEM_ARENA = CONFIG_SETTING(MAIN, "Core", "FastmemArena", true);
config_bool_t MAIN_LARGE_ENTRY_POINTS_MAP =
   CONFIG_SETTING(MAIN, "Core", "LargeEntryPointsMap", true);
config_bool_t MAIN_ACCURATE_CPU_CACHE = CONFIG_SETTING(MAIN, "Core", "AccurateCPUCache", false);
config_bool_t MAIN_DSP_HLE = CONFIG_SETTING(MAIN, "Core", "DSPHLE", true);
#if defined(ANDROID)
/* Currently enabled by default on Android because the performance boost is really needed. */
#define DEFAULT_CPU_THREAD true
#else
#define DEFAULT_CPU_THREAD false
#endif
config_bool_t MAIN_CPU_THREAD = CONFIG_SETTING(MAIN, "Core", "CPUThread", DEFAULT_CPU_THREAD);
config_bool_t MAIN_LOAD_GAME_INTO_MEMORY =
   CONFIG_SETTING(MAIN, "Core", "LoadGameIntoMemory", false);
config_bool_t MAIN_SYNC_ON_SKIP_IDLE = CONFIG_SETTING(MAIN, "Core", "SyncOnSkipIdle", true);
config_string_t MAIN_DEFAULT_ISO = CONFIG_SETTING(MAIN, "Core", "DefaultISO", "");
config_bool_t MAIN_ENABLE_CHEATS = CONFIG_SETTING(MAIN, "Core", "EnableCheats", false);
config_int_t MAIN_GC_LANGUAGE = CONFIG_SETTING(MAIN, "Core", "SelectedLanguage", 0);
config_bool_t MAIN_OVERRIDE_REGION_SETTINGS =
   CONFIG_SETTING(MAIN, "Core", "OverrideRegionSettings", false);
config_string_t MAIN_MEMCARD_PATH[EXI_SLOT_MEMCARD_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "MemcardAPath", ""),
   CONFIG_SETTING(MAIN, "Core", "MemcardBPath", "")
};
config_string_t MAIN_AGP_CART_PATH[EXI_SLOT_MEMCARD_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "AgpCartAPath", ""),
   CONFIG_SETTING(MAIN, "Core", "AgpCartBPath", "")
};
config_string_t MAIN_GCI_FOLDER_PATH[EXI_SLOT_MEMCARD_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "GCIFolderAPath", ""),
   CONFIG_SETTING(MAIN, "Core", "GCIFolderBPath", "")
};
config_string_t MAIN_GCI_FOLDER_PATH_OVERRIDE[EXI_SLOT_MEMCARD_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "GCIFolderAPathOverride", ""),
   CONFIG_SETTING(MAIN, "Core", "GCIFolderBPathOverride", "")
};
config_int_t MAIN_MEMORY_CARD_SIZE = CONFIG_SETTING(MAIN, "Core", "MemoryCardSize", -1);

config_int_t MAIN_EXI_DEVICE[EXI_SLOT_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "SlotA", EXI_DEVICE_MEMORY_CARD_FOLDER),
   CONFIG_SETTING(MAIN, "Core", "SlotB", EXI_DEVICE_NONE),
   CONFIG_SETTING(MAIN, "Core", "SerialPort1", EXI_DEVICE_NONE),
   CONFIG_SETTING(MAIN, "Core", "SerialPort2", EXI_DEVICE_NONE)
};

config_string_t MAIN_BBA_MAC = CONFIG_SETTING(MAIN, "Core", "BBA_MAC", "");
config_string_t MAIN_BBA_XLINK_IP = CONFIG_SETTING(MAIN, "Core", "BBA_XLINK_IP", "127.0.0.1");
config_bool_t MAIN_BBA_XLINK_CHAT_OSD = CONFIG_SETTING(MAIN, "Core", "BBA_XLINK_CHAT_OSD", true);

/* Schthack PSO Server - https://schtserv.com/ */
config_string_t MAIN_BBA_BUILTIN_DNS =
   CONFIG_SETTING(MAIN, "Core", "BBA_BUILTIN_DNS", "3.18.217.27");
config_string_t MAIN_BBA_TAPSERVER_DESTINATION =
   CONFIG_SETTING(MAIN, "Core", "BBA_TAPSERVER_DESTINATION", "/tmp/dolphin-tap");
config_string_t MAIN_MODEM_TAPSERVER_DESTINATION =
   CONFIG_SETTING(MAIN, "Core", "MODEM_TAPSERVER_DESTINATION", "/tmp/dolphin-modem-tap");
config_string_t MAIN_BBA_BUILTIN_IP = CONFIG_SETTING(MAIN, "Core", "BBA_BUILTIN_IP", "");

config_int_t MAIN_SI_DEVICE[MAIN_SI_DEVICE_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "SIDevice0", SIDEVICE_GC_CONTROLLER),
   CONFIG_SETTING(MAIN, "Core", "SIDevice1", SIDEVICE_NONE),
   CONFIG_SETTING(MAIN, "Core", "SIDevice2", SIDEVICE_NONE),
   CONFIG_SETTING(MAIN, "Core", "SIDevice3", SIDEVICE_NONE)
};
config_bool_t MAIN_SIMULATE_KONGA[MAIN_SI_DEVICE_COUNT] = {
   CONFIG_SETTING(MAIN, "Core", "SimulateKonga0", false),
   CONFIG_SETTING(MAIN, "Core", "SimulateKonga1", false),
   CONFIG_SETTING(MAIN, "Core", "SimulateKonga2", false),
   CONFIG_SETTING(MAIN, "Core", "SimulateKonga3", false)
};

config_bool_t MAIN_WII_SD_CARD = CONFIG_SETTING(MAIN, "Core", "WiiSDCard", true);
config_bool_t MAIN_WII_SD_CARD_ENABLE_FOLDER_SYNC =
   CONFIG_SETTING(MAIN, "Core", "WiiSDCardEnableFolderSync", false);
config_u64_t MAIN_WII_SD_CARD_FILESIZE = CONFIG_SETTING(MAIN, "Core", "WiiSDCardFilesize", 0);
config_bool_t MAIN_WII_KEYBOARD = CONFIG_SETTING(MAIN, "Core", "WiiKeyboard", false);
config_bool_t MAIN_WIIMOTE_CONTINUOUS_SCANNING =
   CONFIG_SETTING(MAIN, "Core", "WiimoteContinuousScanning", false);
config_string_t MAIN_WIIMOTE_AUTO_CONNECT_ADDRESSES =
   CONFIG_SETTING(MAIN, "Core", "WiimoteAutoConnectAddresses", "");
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
/* as much as a console has */
config_uint_t MAIN_MEM1_SIZE = CONFIG_SETTING(MAIN, "Core", "MEM1Size", 0x01800000);
config_uint_t MAIN_MEM2_SIZE = CONFIG_SETTING(MAIN, "Core", "MEM2Size", 0x04000000);
/* empty: the first backend the build has */
config_string_t MAIN_GFX_BACKEND = CONFIG_SETTING(MAIN, "Core", "GFXBackend", "");
config_int_t MAIN_HSP_DEVICE = CONFIG_SETTING(MAIN, "Core", "HSPDevice", HSP_DEVICE_NONE);
config_uint_t MAIN_ARAM_EXPANSION_SIZE =
   CONFIG_SETTING(MAIN, "Core", "ARAMExpansionSize", 0x400000);

config_string_t MAIN_GPU_DETERMINISM_MODE =
   CONFIG_SETTING(MAIN, "Core", "GPUDeterminismMode", "auto");
config_int_t MAIN_OVERRIDE_BOOT_IOS = CONFIG_SETTING(MAIN, "Core", "OverrideBootIOS", -1);

config_string_t MAIN_PERF_MAP_DIR = CONFIG_SETTING(MAIN, "Core", "PerfMapDir", "");
config_bool_t MAIN_CUSTOM_RTC_ENABLE = CONFIG_SETTING(MAIN, "Core", "EnableCustomRTC", false);
/* Measured in seconds since the unix epoch (1.1.1970).  Default is 1.1.2000; there are 7 leap years
 * between those dates. */
config_uint_t MAIN_CUSTOM_RTC_VALUE =
   CONFIG_SETTING(MAIN, "Core", "CustomRTCValue", (30 * 365 + 7) * 24 * 60 * 60);
/* the default is the host's (HostDefaults.c) */
config_int_t MAIN_FALLBACK_REGION = CONFIG_SETTING(MAIN, "Core", "FallbackRegion", DISC_REGION_PAL);
config_bool_t MAIN_AUTO_DISC_CHANGE = CONFIG_SETTING(MAIN, "Core", "AutoDiscChange", false);
config_bool_t MAIN_ALLOW_SD_WRITES = CONFIG_SETTING(MAIN, "Core", "WiiSDCardAllowWrites", true);
config_bool_t MAIN_ENABLE_SAVESTATES = CONFIG_SETTING(MAIN, "Core", "EnableSaveStates", false);
config_bool_t MAIN_REAL_WII_REMOTE_REPEAT_REPORTS =
   CONFIG_SETTING(MAIN, "Core", "RealWiiRemoteRepeatReports", true);
config_bool_t MAIN_WII_WIILINK_ENABLE = CONFIG_SETTING(MAIN, "Core", "EnableWiiLink", false);

/* Empty means use the Dolphin default URL */
config_string_t MAIN_WII_NUS_SHOP_URL = CONFIG_SETTING(MAIN, "Core", "WiiNusShopUrl", "");

/* Main.Display */

config_bool_t MAIN_RENDER_WINDOW_AUTOSIZE =
   CONFIG_SETTING(MAIN, "Display", "RenderWindowAutoSize", false);

/* Main.DSP */

config_bool_t MAIN_DSP_THREAD = CONFIG_SETTING(MAIN, "DSP", "DSPThread", false);
config_bool_t MAIN_DSP_CAPTURE_LOG = CONFIG_SETTING(MAIN, "DSP", "CaptureLog", false);
config_bool_t MAIN_DSP_JIT = CONFIG_SETTING(MAIN, "DSP", "EnableJIT", true);
config_bool_t MAIN_DUMP_UCODE = CONFIG_SETTING(MAIN, "DSP", "DumpUCode", false);

/* Main.General */

config_string_t MAIN_DUMP_PATH = CONFIG_SETTING(MAIN, "General", "DumpPath", "");
config_string_t MAIN_LOAD_PATH = CONFIG_SETTING(MAIN, "General", "LoadPath", "");
config_string_t MAIN_FS_PATH = CONFIG_SETTING(MAIN, "General", "NANDRootPath", "");
config_string_t MAIN_WII_SD_CARD_IMAGE_PATH = CONFIG_SETTING(MAIN, "General", "WiiSDCardPath", "");
config_string_t MAIN_WII_SD_CARD_SYNC_FOLDER_PATH =
   CONFIG_SETTING(MAIN, "General", "WiiSDCardSyncFolder", "");
config_string_t MAIN_WFS_PATH = CONFIG_SETTING(MAIN, "General", "WFSPath", "");
config_string_t MAIN_WIRELESS_MAC = CONFIG_SETTING(MAIN, "General", "WirelessMac", "");
config_string_t MAIN_SKYLANDERS_PATH =
   CONFIG_SETTING(MAIN, "General", "SkylandersCollectionPath", "");

/* Main.GBA */

#ifdef HAS_LIBMGBA
config_string_t MAIN_GBA_BIOS_PATH = CONFIG_SETTING(MAIN, "GBA", "BIOS", "");
config_string_t MAIN_GBA_ROM_PATHS[5] = {
   CONFIG_SETTING(MAIN, "GBA", "Rom1", ""),
   CONFIG_SETTING(MAIN, "GBA", "Rom2", ""),
   CONFIG_SETTING(MAIN, "GBA", "Rom3", ""),
   CONFIG_SETTING(MAIN, "GBA", "Rom4", ""),
   CONFIG_SETTING(MAIN, "GBA", "GBPlayerRom", "")
};
config_string_t MAIN_GBA_SAVES_PATH = CONFIG_SETTING(MAIN, "GBA", "SavesPath", "");
config_bool_t MAIN_GBA_SAVES_IN_ROM_PATH = CONFIG_SETTING(MAIN, "GBA", "SavesInRomPath", false);
#endif

/* Main.Network */

config_bool_t MAIN_NETWORK_SSL_DUMP_READ = CONFIG_SETTING(MAIN, "Network", "SSLDumpRead", false);
config_bool_t MAIN_NETWORK_SSL_DUMP_WRITE = CONFIG_SETTING(MAIN, "Network", "SSLDumpWrite", false);
config_bool_t MAIN_NETWORK_SSL_VERIFY_CERTIFICATES =
   CONFIG_SETTING(MAIN, "Network", "SSLVerifyCertificates", true);
config_bool_t MAIN_NETWORK_SSL_DUMP_ROOT_CA =
   CONFIG_SETTING(MAIN, "Network", "SSLDumpRootCA", false);
config_bool_t MAIN_NETWORK_DUMP_BBA = CONFIG_SETTING(MAIN, "Network", "DumpBBA", false);
config_bool_t MAIN_NETWORK_DUMP_AS_PCAP = CONFIG_SETTING(MAIN, "Network", "DumpAsPCAP", false);
/* Default value based on:
 *  - [RFC 1122] 4.2.3.5 TCP Connection Failures (at least 3 minutes)
 *  - https://dolp.in/pr8759 hwtest (3 minutes and 10 seconds) */
config_int_t MAIN_NETWORK_TIMEOUT = CONFIG_SETTING(MAIN, "Network", "NetworkTimeout", 190);

/* Main.Interface */

config_bool_t MAIN_USE_PANIC_HANDLERS = CONFIG_SETTING(MAIN, "Interface", "UsePanicHandlers", true);
config_bool_t MAIN_ABORT_ON_PANIC_ALERT =
   CONFIG_SETTING(MAIN, "Interface", "AbortOnPanicAlert", false);
config_bool_t MAIN_LOCK_CURSOR = CONFIG_SETTING(MAIN, "Interface", "LockCursor", false);

/* Main.FifoPlayer */

config_bool_t MAIN_FIFOPLAYER_LOOP_REPLAY = CONFIG_SETTING(MAIN, "FifoPlayer", "LoopReplay", true);
config_bool_t MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES =
   CONFIG_SETTING(MAIN, "FifoPlayer", "EarlyMemoryUpdates", false);

/* Main.Movie */

config_bool_t MAIN_MOVIE_PAUSE_MOVIE = CONFIG_SETTING(MAIN, "Movie", "PauseMovie", false);
config_string_t MAIN_MOVIE_MOVIE_AUTHOR = CONFIG_SETTING(MAIN, "Movie", "Author", "");
config_bool_t MAIN_MOVIE_SHOW_INPUT_DISPLAY =
   CONFIG_SETTING(MAIN, "Movie", "ShowInputDisplay", false);
config_bool_t MAIN_MOVIE_SHOW_RTC = CONFIG_SETTING(MAIN, "Movie", "ShowRTC", false);
config_bool_t MAIN_MOVIE_SHOW_RERECORD = CONFIG_SETTING(MAIN, "Movie", "ShowRerecord", false);
config_bool_t MAIN_MOVIE_SHOW_OSD = CONFIG_SETTING(MAIN, "Movie", "ShowMovieWindow", false);

/* Main.Input */

config_bool_t MAIN_INPUT_BACKGROUND_INPUT = CONFIG_SETTING(MAIN, "Input", "BackgroundInput", false);

/* Main.Debug */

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

/* Main.BluetoothPassthrough */

config_bool_t MAIN_BLUETOOTH_PASSTHROUGH_ENABLED =
   CONFIG_SETTING(MAIN, "BluetoothPassthrough", "Enabled", false);
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_VID =
   CONFIG_SETTING(MAIN, "BluetoothPassthrough", "VID", -1);
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_PID =
   CONFIG_SETTING(MAIN, "BluetoothPassthrough", "PID", -1);
config_string_t MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS =
   CONFIG_SETTING(MAIN, "BluetoothPassthrough", "LinkKeys", "");

/* Main.USBPassthrough */

config_bool_t MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII =
   CONFIG_SETTING(MAIN, "USBPassthrough", "DisguisePlayStationAsWii", true);
config_string_t MAIN_USB_PASSTHROUGH_DEVICES =
   CONFIG_SETTING(MAIN, "USBPassthrough", "Devices", "");

/* Main.EmulatedUSBDevices */

config_bool_t MAIN_EMULATE_SKYLANDER_PORTAL =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateSkylanderPortal", false);

config_bool_t MAIN_EMULATE_INFINITY_BASE =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateInfinityBase", false);

config_bool_t MAIN_EMULATE_WII_SPEAK =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateWiiSpeak", false);

config_string_t MAIN_WII_SPEAK_MICROPHONE =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "WiiSpeakMicrophone", "");

config_bool_t MAIN_WII_SPEAK_MUTED =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "WiiSpeakMuted", false);
config_int_t MAIN_WII_SPEAK_VOLUME_MODIFIER =
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "WiiSpeakVolumeModifier", 0);

config_bool_t MAIN_EMULATE_LOGITECH_MIC[EMULATED_LOGITECH_MIC_COUNT] = {
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic1", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic2", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic3", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "EmulateLogitechMic4", false)
};
config_string_t MAIN_LOGITECH_MIC_MICROPHONE[EMULATED_LOGITECH_MIC_COUNT] = {
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic1Microphone", ""),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic2Microphone", ""),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic3Microphone", ""),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic4Microphone", "")
};
config_bool_t MAIN_LOGITECH_MIC_MUTED[EMULATED_LOGITECH_MIC_COUNT] = {
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic1Muted", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic2Muted", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic3Muted", false),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic4Muted", false)
};
config_int_t MAIN_LOGITECH_MIC_VOLUME_MODIFIER[EMULATED_LOGITECH_MIC_COUNT] = {
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic1VolumeModifier", 0),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic2VolumeModifier", 0),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic3VolumeModifier", 0),
   CONFIG_SETTING(MAIN, "EmulatedUSBDevices", "LogitechMic4VolumeModifier", 0)
};

config_string_t MAIN_TRIFORCE_IP_REDIRECTIONS = {
   { CONFIG_SYSTEM_MAIN, "Core", "TriforceIPRedirections" },
#if defined(ANDROID)
      "0.0.0.0/0=127.0.0.1"
#else
      /* Mario Kart Arcade GP 1 + 2
       * This config allows for 4x Multicabinet on the same PC. */
      "192.168.29.150:5000-5008=127.0.0.1:5000-5008 MarioKart Seat #1 Static,"
      "192.168.29.151:5000-5008=127.0.0.1:5010-5018 MarioKart Seat #2 Static,"
      "192.168.29.152:5000-5008=127.0.0.1:5020-5028 MarioKart Seat #3 Static,"
      "192.168.29.153:5000-5008=127.0.0.1:5030-5038 MarioKart Seat #4 Static,"
      /* Ephemeral ports are constrained to differentiate incoming connections. */
      "192.168.29.150=127.0.0.1:50000-50999 MarioKart Seat #1 Ephemeral,"
      "192.168.29.151=127.0.0.1:51000-51999 MarioKart Seat #2 Ephemeral,"
      "192.168.29.152=127.0.0.1:52000-52999 MarioKart Seat #3 Ephemeral,"
      "192.168.29.153=127.0.0.1:53000-53999 MarioKart Seat #4 Ephemeral,"
      /* The cameras. */
      "192.168.29.104-107=127.0.0.1 MarioKart namcam2,"

      /* CyCraft Connect IP */
      "192.168.11.0/24=127.0.0.1 CyCraft,"

      /* The Key of Avalon
       * This config isn't usable as-is. It's just here for reference. */
      "192.168.13.0/24=127.0.0.1 The Key of Avalon,"

      /* Sega ALL.Net */
      "192.168.150.0/24=127.0.0.1 ALL.Net"
#endif
};

static void gpu_determinism_mode_read(void *user, const char *value)
{
   if (!strcmp(value, "fake-completion"))
      *(bool*)user = true;
   else if (strcmp(value, "none") && strcmp(value, "auto"))
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Unknown GPU determinism mode %s", value);
}

bool main_gpu_is_deterministic(void)
{
   bool deterministic = false;
   config_read_string(&MAIN_GPU_DETERMINISM_MODE, gpu_determinism_mode_read, &deterministic);
   return deterministic;
}

/* A hex number from begin, read as far as hex digits go, into *out; false when there is no digit
 * or it does not fit 16 bits */
static bool usb_id_parse(const char *begin, const char *end, uint16_t *out)
{
   uint32_t value = 0;
   const char *p;

   for (p = begin; p != end; p++)
   {
      uint32_t digit;
      if (*p >= '0' && *p <= '9')
         digit = (uint32_t)(*p - '0');
      else if (*p >= 'a' && *p <= 'f')
         digit = (uint32_t)(*p - 'a' + 10);
      else if (*p >= 'A' && *p <= 'F')
         digit = (uint32_t)(*p - 'A' + 10);
      else
         break;
      if (value <= 0xFFFF)
         value = value * 16 + digit;
   }
   if (p == begin || value > 0xFFFF)
      return false;
   *out = (uint16_t)value;
   return true;
}

bool main_usb_device_list_has(const char *list, const usb_device_id_t *device)
{
   const char *entry = list;
   for (;;)
   {
      usb_device_id_t id;
      const char *colon;
      const char *entry_end = strchr(entry, ',');
      if (!entry_end)
         entry_end = entry + strlen(entry);

      colon = (const char*)memchr(entry, ':', (size_t)(entry_end - entry));
      if (colon && usb_id_parse(entry, colon, &id.vid)
            && usb_id_parse(colon + 1, entry_end, &id.pid)
            && (!device || (id.vid == device->vid && id.pid == device->pid)))
         return true;

      if (!*entry_end)
         return false;
      entry = entry_end + 1;
   }
}

const char *main_region_directory(disc_region_t region, bool modern)
{
   if (region == DISC_REGION_UNKNOWN)
      region = disc_region_to_gamecube((disc_region_t)config_get_int(&MAIN_FALLBACK_REGION));

   switch (region)
   {
      case DISC_REGION_NTSC_U:
         return USA_DIR;
      case DISC_REGION_PAL:
         return EUR_DIR;
      case DISC_REGION_DEV:
         return DEV_DIR;
      case DISC_REGION_NTSC_J:
         break;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__,
               "%s is not a GameCube region", disc_region_name(region));
         if (region != DISC_REGION_NTSC_K)
            return EUR_DIR;
         break;
   }
   return modern ? JPN_DIR : JAP_DIR;
}

/* a, with b, c and so on after it, on the heap */
static char *path_join(const char *a, size_t a_length, const char *b, const char *c, const char *d,
      const char *e)
{
   const size_t b_length = strlen(b);
   const size_t c_length = strlen(c);
   const size_t d_length = strlen(d);
   const size_t e_length = strlen(e);
   char *const path      = (char*)malloc(a_length + b_length + c_length + d_length + e_length + 1);
   char *at              = path;
   if (!path)
      abort();
   memcpy(at, a, a_length);
   memcpy(at += a_length, b, b_length);
   memcpy(at += b_length, c, c_length);
   memcpy(at += c_length, d, d_length);
   memcpy(at + d_length, e, e_length + 1);
   return path;
}

char *main_boot_rom_path(const char *region_directory)
{
   const char *const user = common_file_user_path(D_GCUSER_IDX);
   const char *const sys  = common_file_sys_directory();
   char *const path       = path_join(user, strlen(user), DIR_SEP, region_directory,
         DIR_SEP GC_IPL, "");
   if (common_file_exists(path))
      return path;
   free(path);
   return path_join(sys, strlen(sys), GC_SYS_DIR DIR_SEP, region_directory, DIR_SEP GC_IPL, "");
}

/* The length of the text at path without the region that ends it after a separator, if one does */
static size_t path_strip_region(const char *path, size_t length, char separator,
      const char *japan)
{
   const char *regions[4];
   size_t i;
   regions[0] = USA_DIR;
   regions[1] = japan;
   regions[2] = EUR_DIR;
   regions[3] = DEV_DIR;
   for (i = 0; i < sizeof(regions) / sizeof(regions[0]); i++)
   {
      const size_t region_length = strlen(regions[i]);
      if (length > region_length && path[length - region_length - 1] == separator
            && !memcmp(path + length - region_length, regions[i], region_length))
         return length - region_length - 1;
   }
   return length;
}

char *main_memcard_path(exi_slot_t slot, disc_region_t region, unsigned free_blocks)
{
   char *const configured       = config_get_string(&MAIN_MEMCARD_PATH[slot]);
   const char *const region_dir = main_region_directory(disc_region_to_gamecube(region), false);
   size_t dir_end               = 0;
   size_t name_end              = 0;
   char blocks[16];
   char *path;

   blocks[0] = '\0';
   if (free_blocks)
      snprintf(blocks, sizeof(blocks), ".%u", free_blocks);

   if (!*configured)
   {
      /* The default, when the user names none */
      const char *const user = common_file_user_path(D_GCUSER_IDX);
      free(configured);
      return path_join(user, strlen(user), slot == EXI_SLOT_A ? GC_MEMCARDA "." : GC_MEMCARDB ".",
            region_dir, blocks, ".raw");
   }

   /* One the user names is to be like "/path/to/file.{region_code}.raw": the region there makes
    * way for this one, which goes before the extension when there is none. */
   common_path_unify_separators(configured, strlen(configured));
   common_path_split(configured, strlen(configured), &dir_end, &name_end);
   path = path_join(configured,
         dir_end + path_strip_region(configured + dir_end, name_end - dir_end, '.', JAP_DIR), ".",
         region_dir, blocks, configured + name_end);
   free(configured);
   return path;
}

char *main_gci_folder_path(exi_slot_t slot, disc_region_t region)
{
   char *const configured       = config_get_string(&MAIN_GCI_FOLDER_PATH[slot]);
   const disc_region_t gamecube = disc_region_to_gamecube(region);
   size_t length                = strlen(configured);
   char *path;

   if (!length)
   {
      const char *const user = common_file_user_path(D_GCUSER_IDX);
      free(configured);
      return path_join(user, strlen(user), main_region_directory(gamecube, false),
            slot == EXI_SLOT_A ? "/Card A" : "/Card B", "", "");
   }

   /* One the user names is to be like "/path/to/folder/{region_code}": as for a memory card, with
    * the region at the end when there is none. */
   common_path_unify_separators(configured, length);
   while (length && configured[length - 1] == '/')
      length--;
   path = path_join(configured, path_strip_region(configured, length, '/', JPN_DIR), "/",
         main_region_directory(gamecube, true), "", "");
   free(configured);
   return path;
}
