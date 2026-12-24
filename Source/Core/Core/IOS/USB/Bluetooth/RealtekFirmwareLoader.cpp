// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Logic and structures are largely taken from Linux source:
// drivers/bluetooth/btusb.c
// drivers/bluetooth/btrtl.c
// drivers/bluetooth/btrtl.h

#include "Core/IOS/USB/Bluetooth/RealtekFirmwareLoader.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "Common/FileUtil.h"
#include "Common/HttpRequest.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"

#include "Core/IOS/USB/Bluetooth/LibUSBBluetoothAdapter.h"

namespace
{
constexpr u16 RTL_ROM_LMP_8723A = 0x1200;
constexpr u16 RTL_ROM_LMP_8723B = 0x8723;
constexpr u16 RTL_ROM_LMP_8821A = 0x8821;
constexpr u16 RTL_ROM_LMP_8761A = 0x8761;
constexpr u16 RTL_ROM_LMP_8822B = 0x8822;
constexpr u16 RTL_ROM_LMP_8852A = 0x8852;
constexpr u16 RTL_ROM_LMP_8851B = 0x8851;
constexpr u16 RTL_ROM_LMP_8922A = 0x8922;

constexpr std::string_view RTL_EPATCH_SIGNATURE = "Realtech";
constexpr std::string_view RTL_EPATCH_SIGNATURE_V2 = "RTBTCore";

#pragma pack(push, 1)
struct rtl_vendor_cmd
{
  u8 data[5];
};
static_assert(sizeof(rtl_vendor_cmd) == 5);
struct rtl_epatch_header
{
  u8 signature[8];
  u32 fw_version;
  u16 num_patches;
};
static_assert(sizeof(rtl_epatch_header) == 8 + 4 + 2);
struct rtl_download_cmd
{
  static constexpr int DATA_LEN = 252;

  u8 index;
  u8 data[DATA_LEN];
};
static_assert(sizeof(rtl_download_cmd) == 253);
struct rtl_download_response
{
  u8 status;
  u8 index;
};
static_assert(sizeof(rtl_download_response) == 2);
struct rtl_rom_version_evt
{
  u8 status;
  u8 version;
};
static_assert(sizeof(rtl_rom_version_evt) == 2);
#pragma pack(pop)
}  // namespace

bool IsRealtekVID(u16 vid)
{
  return vid == 0x0bda;
}

bool IsKnownRealtekBluetoothDevice(u16 vid, u16 pid)
{
  // This list comes mostly from Linux source: drivers/bluetooth/btusb.c
  static const struct
  {
    u16 vid;
    u16 pid;
  } realtek_ids[] = {
      // Realtek 8821CE Bluetooth devices
      {0x13d3, 0x3529},
      {0x13d3, 0x3533},
      // Realtek 8822CE Bluetooth devices
      {0x0bda, 0xb00c},
      {0x0bda, 0xc822},
      // Realtek 8822CU Bluetooth devices
      {0x13d3, 0x3549},
      // Realtek 8851BE Bluetooth devices
      {0x0bda, 0xb850},
      {0x13d3, 0x3600},
      {0x13d3, 0x3601},
      {0x0489, 0xe112},
      // Realtek 8851BU Bluetooth devices
      {0x3625, 0x010b},
      {0x2001, 0x332a},
      {0x7392, 0xe611},
      {0x2c4e, 0x0128},
      // Realtek 8852AE Bluetooth devices
      {0x0bda, 0x2852},
      {0x0bda, 0xc852},
      {0x0bda, 0x385a},
      {0x0bda, 0x4852},
      {0x04c5, 0x165c},
      {0x04ca, 0x4006},
      {0x0cb8, 0xc549},
      // Realtek 8852CE Bluetooth devices
      {0x04ca, 0x4007},
      {0x04c5, 0x1675},
      {0x0cb8, 0xc558},
      {0x13d3, 0x3587},
      {0x13d3, 0x3586},
      {0x13d3, 0x3592},
      {0x13d3, 0x3612},
      {0x0489, 0xe122},
      // Realtek 8852BE Bluetooth devices
      {0x0cb8, 0xc559},
      {0x0bda, 0x4853},
      {0x0bda, 0x887b},
      {0x0bda, 0xb85b},
      {0x13d3, 0x3570},
      {0x13d3, 0x3571},
      {0x13d3, 0x3572},
      {0x13d3, 0x3591},
      {0x0489, 0xe123},
      {0x0489, 0xe125},
      // Realtek 8852BT/8852BE-VT Bluetooth devices
      {0x0bda, 0x8520},
      {0x0489, 0xe12f},
      {0x13d3, 0x3618},
      {0x13d3, 0x3619},
      // Realtek 8922AE Bluetooth devices
      {0x0bda, 0x8922},
      {0x0bda, 0xd922},
      {0x0bda, 0xd923},
      {0x13d3, 0x3617},
      {0x13d3, 0x3616},
      {0x0489, 0xe130},
      // Additional Realtek 8723AE Bluetooth devices
      {0x0930, 0x021d},
      {0x13d3, 0x3394},
      // Additional Realtek 8723BE Bluetooth devices
      {0x0489, 0xe085},
      {0x0489, 0xe08b},
      {0x04f2, 0xb49f},
      {0x13d3, 0x3410},
      {0x13d3, 0x3416},
      {0x13d3, 0x3459},
      {0x13d3, 0x3494},
      // Additional Realtek 8723BU Bluetooth devices
      {0x7392, 0xa611},
      {0x2c0a, 0x8761},
      // Additional Realtek 8723DE Bluetooth devices
      {0x0bda, 0xb009},
      {0x2ff8, 0xb011},
      // Additional Realtek 8761BUV Bluetooth devices
      {0x04bb, 0x0a15},
      {0x2c4e, 0x0115},
      {0x2357, 0x0604},
      {0x2357, 0x0607},
      {0x0b05, 0x190e},
      {0x2550, 0x8761},
      {0x0bda, 0x2550},
      {0x0bda, 0x876e},
      {0x0bda, 0x8771},
      {0x0bda, 0x877b},
      {0x0bda, 0x877c},
      {0x0bda, 0xa725},
      {0x0bda, 0xa729},
      {0x2357, 0x0604},
      {0x2550, 0x8761},
      {0x2b89, 0x3cfa},
      {0x2b89, 0x6275},
      {0x2b89, 0x8761},
      {0x2c0a, 0x8761},
      {0x2c4e, 0x0115},  // Mercusys MA530 Adapter
      {0x3188, 0x8771},
      {0x33f2, 0x1688},
      {0x6655, 0x8771},
      {0x7392, 0xc611},
      {0x2b89, 0x8761},
      {0x2b89, 0x6275},
      {0x37ad, 0x0600},
      // Additional Realtek 8821AE Bluetooth devices
      {0x0b05, 0x17dc},
      {0x13d3, 0x3414},
      {0x13d3, 0x3458},
      {0x13d3, 0x3461},
      {0x13d3, 0x3462},
      // Additional Realtek 8822BE Bluetooth devices
      {0x13d3, 0x3526},
      {0x0b05, 0x185c},
      // Additional Realtek 8822CE Bluetooth devices
      {0x04ca, 0x4005},
      {0x04c5, 0x161f},
      {0x0b05, 0x18ef},
      {0x13d3, 0x3548},
      {0x13d3, 0x3549},
      {0x13d3, 0x3553},
      {0x13d3, 0x3555},
      {0x2ff8, 0x3051},
      {0x1358, 0xc123},
      {0x0bda, 0xc123},
      {0x0cb5, 0xc547},
  };

  for (const auto& id : realtek_ids)
  {
    if (id.vid == vid && id.pid == pid)
      return true;
  }
  return false;
}

// The data to be loaded, its size in *out_size, freed with free(); nullptr on error.
static char* ParseFirmware(const char* fw_data, std::size_t fw_size, const char* cfg_data,
                           std::size_t cfg_size, const hci_read_local_ver_rp& local_ver,
                           u8 rom_version, std::size_t* out_size)
{
  if (fw_size < sizeof(rtl_epatch_header))
  {
    ERROR_LOG(IOS_WIIMOTE, "Undersized firmware file");
    return nullptr;
  }

  rtl_epatch_header epatch_info;
  std::memcpy(&epatch_info, fw_data, sizeof(epatch_info));
  if (std::memcmp(epatch_info.signature, RTL_EPATCH_SIGNATURE.data(),
                  sizeof(epatch_info.signature)) != 0)
  {
    if (std::memcmp(epatch_info.signature, RTL_EPATCH_SIGNATURE_V2.data(),
                    sizeof(epatch_info.signature)) == 0)
    {
      ERROR_LOG(IOS_WIIMOTE, "EPATCH v2 not implemented. Please report device to developers.");
    }
    else
    {
      ERROR_LOG(IOS_WIIMOTE, "Bad EPATCH signature");
    }
    return nullptr;
  }

  const auto fw_version = epatch_info.fw_version;
  const auto num_patches = epatch_info.num_patches;

  INFO_LOG(IOS_WIIMOTE, "fw_version=%u num_patches=%u", epatch_info.fw_version,
           (unsigned)num_patches);

  static constexpr u8 EXTENSION_SIGNATURE[] = {0x51, 0x04, 0xfd, 0x77};
  const char* const extension = fw_data + fw_size - sizeof(EXTENSION_SIGNATURE);
  if (fw_size < sizeof(rtl_epatch_header) + sizeof(EXTENSION_SIGNATURE) ||
      std::memcmp(extension, EXTENSION_SIGNATURE, sizeof(EXTENSION_SIGNATURE)) != 0)
  {
    ERROR_LOG(IOS_WIIMOTE, "Bad extension section signature");
    return nullptr;
  }

  // Look for the project ID starting from the end of the file.
  int project_id = -1;
  for (const char* iter = extension; iter >= fw_data + (sizeof(rtl_epatch_header) + 3);)
  {
    const u8 opcode = *--iter;
    const u8 length = *--iter;
    const u8 data = *--iter;

    // EOF
    if (opcode == 0xff)
      break;

    if (length == 0)
    {
      ERROR_LOG(IOS_WIIMOTE, "Found instruction with length 0");
      return nullptr;
    }

    if (opcode == 0 && length == 1)
    {
      project_id = data;
      break;
    }

    iter -= length;
  }

  struct LMPSubverProjectID
  {
    u16 lmp_subver;
    u8 project_id;
  };

  constexpr LMPSubverProjectID subver_project_ids[] = {
      {RTL_ROM_LMP_8723B, 1},  {RTL_ROM_LMP_8821A, 2},  {RTL_ROM_LMP_8761A, 3},
      {RTL_ROM_LMP_8822B, 8},  {RTL_ROM_LMP_8723B, 9},  {RTL_ROM_LMP_8821A, 10},
      {RTL_ROM_LMP_8822B, 13}, {RTL_ROM_LMP_8761A, 14}, {RTL_ROM_LMP_8852A, 18},
      {RTL_ROM_LMP_8852A, 20}, {RTL_ROM_LMP_8852A, 25}, {RTL_ROM_LMP_8851B, 36},
      {RTL_ROM_LMP_8922A, 44}, {RTL_ROM_LMP_8852A, 47},
  };

  // Verify that the project ID is what we expect for our LMP subversion.
  const LMPSubverProjectID* it = nullptr;
  for (const LMPSubverProjectID& entry : subver_project_ids)
  {
    if (entry.project_id == project_id)
    {
      it = &entry;
      break;
    }
  }
  if (!it || it->lmp_subver != local_ver.lmp_subversion)
  {
    ERROR_LOG(IOS_WIIMOTE, "Unexpected project_id: %d", project_id);
    return nullptr;
  }

  // Structure is:
  // u16 chip_ids[num_patches]; u16 patch_lengths[num_patches]; u32 patch_offsets[num_patches];
  if (fw_size <
      sizeof(rtl_epatch_header) + num_patches * (sizeof(u16) + sizeof(u16) + sizeof(u32)))
  {
    ERROR_LOG(IOS_WIIMOTE, "Undersized firmware file");
    return nullptr;
  }
  const char* chip_id_base = fw_data + sizeof(rtl_epatch_header);
  const auto* const patch_length_base = chip_id_base + (sizeof(u16) * num_patches);
  const auto* const patch_offset_base = patch_length_base + (sizeof(u16) * num_patches);
  for (int i = 0; i != num_patches; ++i)
  {
    const u16 chip_id = retro_unaligned16(chip_id_base + (i * sizeof(u16)));
    if (chip_id == rom_version + 1)
    {
      const u16 patch_length = retro_unaligned16(patch_length_base + (i * sizeof(u16)));
      const u32 patch_offset = retro_unaligned32(patch_offset_base + (i * sizeof(u32)));

      INFO_LOG(IOS_WIIMOTE, "Patch length:%u offset:%u", (unsigned)patch_length, patch_offset);

      if (patch_offset + patch_length > fw_size)
      {
        ERROR_LOG(IOS_WIIMOTE, "Undersized firmware file");
        return nullptr;
      }

      char* const result = static_cast<char*>(std::malloc(patch_length + cfg_size));
      if (!result)
        return nullptr;
      *out_size = patch_length + cfg_size;
      std::memcpy(result, fw_data + patch_offset, patch_length - sizeof(fw_version));

      // The last 4 bytes are replaced with fw_version.
      std::memcpy(result + patch_length - sizeof(fw_version), &fw_version, sizeof(fw_version));

      // Append the config binary.
      if (cfg_size)
        std::memcpy(result + patch_length, cfg_data, cfg_size);

      return result;
    }
  }

  ERROR_LOG(IOS_WIIMOTE, "Patch not found");
  return nullptr;
}

// Loads the provided data on the adapter.
static bool WriteFirmwareBlock(LibUSBBluetoothAdapter& adapter, const void* block,
                               std::size_t size)
{
  rtl_download_response result{};
  if (!adapter.SendBlockingCommand(block, size, &result, sizeof(result)))
    return false;

  if (result.status != 0x00)
  {
    ERROR_LOG(IOS_WIIMOTE, "Bad load firmware status: 0x%02x", (unsigned)result.status);
    return false;
  }

  return true;
}

static bool LoadFirmware(LibUSBBluetoothAdapter& adapter, const char* data, std::size_t size)
{
  if (!size)
  {
    ERROR_LOG(IOS_WIIMOTE, "Firmware data is empty");
    return false;
  }

  INFO_LOG(IOS_WIIMOTE, "Loading firmware, total size: %" PRIu64, (u64)size);

  HCICommandPayload<0xfc20, rtl_download_cmd> payload{};

  // Write all blocks except the last one.
  std::size_t offset = 0;
  while (size - offset > rtl_download_cmd::DATA_LEN)
  {
    std::memcpy(payload.command.data, data + offset, rtl_download_cmd::DATA_LEN);

    if (!WriteFirmwareBlock(adapter, &payload, sizeof(payload)))
      return false;

    if (++payload.command.index == 0x80)
      payload.command.index = 1;

    offset += rtl_download_cmd::DATA_LEN;
  }

  // Write the last block.
  const std::size_t last_block_size = size - offset;
  const std::size_t bytes_short_of_full_block = rtl_download_cmd::DATA_LEN - last_block_size;

  // Mark data end.
  payload.command.index |= 0x80u;
  payload.header.length -= u8(bytes_short_of_full_block);
  std::memcpy(payload.command.data, data + offset, last_block_size);

  if (!WriteFirmwareBlock(adapter, &payload, sizeof(payload) - bytes_short_of_full_block))
    return false;

  NOTICE_LOG(IOS_WIIMOTE, "Loading firmware complete");
  return true;
}

static constexpr u64 LocalVerUID(u16 lmp_subversion, u16 hci_revision, u8 hci_version)
{
  return u64(lmp_subversion) | (u64(hci_revision) << 16u) | (u64(hci_version) << 32u);
}

// Returns the firmware name for a given local version.
static std::string GetFirmwareName(const hci_read_local_ver_rp& local_ver)
{
  // This list comes from Linux source: drivers/bluetooth/btrtl.c
  switch (LocalVerUID(local_ver.lmp_subversion, local_ver.hci_revision, local_ver.hci_version))
  {
  case LocalVerUID(RTL_ROM_LMP_8723A, 0xb, 0x6):
    return "8723a";
  case LocalVerUID(RTL_ROM_LMP_8723B, 0xb, 0x6):
    return "8723b";
  case LocalVerUID(RTL_ROM_LMP_8723B, 0xd, 0x8):
    return "8723d";
  case LocalVerUID(RTL_ROM_LMP_8761A, 0xa, 0x6):
    return "8761a";
  case LocalVerUID(RTL_ROM_LMP_8761A, 0xb, 0xa):
    return "8761bu";
  case LocalVerUID(RTL_ROM_LMP_8821A, 0xa, 0x6):
    return "8821a";
  case LocalVerUID(RTL_ROM_LMP_8821A, 0xc, 0x8):
    return "8821c";
  case LocalVerUID(RTL_ROM_LMP_8822B, 0xc, 0xa):
    return "8822cu";
  case LocalVerUID(RTL_ROM_LMP_8822B, 0xb, 0x7):
    return "8822b";
  case LocalVerUID(RTL_ROM_LMP_8851B, 0xb, 0xc):
    return "8851bu";
  case LocalVerUID(RTL_ROM_LMP_8852A, 0xa, 0xb):
    return "8852au";
  case LocalVerUID(RTL_ROM_LMP_8852A, 0xb, 0xb):
    return "8852bu";
  case LocalVerUID(RTL_ROM_LMP_8852A, 0xc, 0xc):
    return "8852cu";
  case LocalVerUID(RTL_ROM_LMP_8852A, 0x87, 0xc):
    return "8852btu";
  case LocalVerUID(RTL_ROM_LMP_8922A, 0xa, 0xc):
    return "8922au";
  default:
    return {};
  }
}

static std::string GetFirmwareLoadPath()
{
  return std::string(common_file_user_path(D_FIRMWARE_IDX)) + "rtl_bt/";
}

static void DownloadFirmwareFilesWith(common_http_request_t* request,
                                      const std::string& fw_filename,
                                      const std::string& config_filename)
{
  // Gitlab seems to be an appropriate source.
  // An alternative could be kernel.org
  // https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/rtl_bt/
  constexpr auto base_url = "https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/rtl_bt/";

  request->follow_redirects = true;

  const auto firmware_load_path = GetFirmwareLoadPath();
  common_file_create_full_path(firmware_load_path.c_str());

  // _fw.bin
  {
    const auto fw_url = base_url + fw_filename;
    if (!common_http_request_get(request, fw_url.c_str()))
    {
      PanicAlert("HTTP GET %s\n\nError: %d", fw_url.c_str(), request->last_response_code);
      return;
    }

    common_file_write_string((firmware_load_path + fw_filename).c_str(),
                             reinterpret_cast<const char*>(request->body), request->body_size);
  }

  // _config.bin
  {
    const auto config_url = base_url + config_filename;
    if (!common_http_request_get(request, config_url.c_str()))
    {
      if (request->last_response_code == 404)
      {
        // Some devices don't have this _config.bin.
        // But the very popular 8761B does, so I suppose it makes sense to show this error.
        PanicAlert("File %s was not found on the server.\n\nThis might be normal.\n\n"
                   "Not all devices expect this file.",
                   config_filename.c_str());
      }
      else
      {
        PanicAlert("HTTP GET %s\n\nError: %d", config_url.c_str(), request->last_response_code);
      }
      return;
    }

    common_file_write_string((firmware_load_path + config_filename).c_str(),
                             reinterpret_cast<const char*>(request->body), request->body_size);
  }
}

static void DownloadFirmwareFilesFromInternet(const std::string& fw_filename,
                                              const std::string& config_filename)
{
  common_http_request_t request;
  common_http_request_init(&request, 3000);
  DownloadFirmwareFilesWith(&request, fw_filename, config_filename);
  common_http_request_free(&request);
}

static void ShowFirmwareReadError(std::string_view fw_path)
{
  PanicAlert("Bluetooth passthrough failed to read firmware file from:\n"
             "%.*s\n\n"
             "Refer to https://wiki.dolphin-emu.org/index.php?title=Bluetooth_Passthrough "
             "for instructions.",
             static_cast<int>(fw_path.size()), fw_path.data());
}

bool InitializeRealtekBluetoothDevice(LibUSBBluetoothAdapter& adapter)
{
  // Read local version.
  hci_read_local_ver_rp local_ver{};
  const hci_cmd_hdr_t read_local_ver{.opcode = HCI_CMD_READ_LOCAL_VER, .length = 0};
  if (!adapter.SendBlockingCommand(&read_local_ver, sizeof(read_local_ver), &local_ver,
                                   sizeof(local_ver)))
  {
    return false;
  }
  if (local_ver.status != 0x00)
  {
    ERROR_LOG(IOS_WIIMOTE, "Bad local version status: 0x%02x", (unsigned)local_ver.status);
    return false;
  }

  const auto firmware_name = GetFirmwareName(local_ver);
  // If firmware has already been loaded then the subversion changes and we won't find a match.
  if (firmware_name.empty())
  {
    INFO_LOG(IOS_WIIMOTE, "Assuming no firmware load is needed");
    return true;
  }

  // A name like "8761bu" is turned into "rtl8761bu_fw.bin"
  const auto base_filename = "rtl" + firmware_name;
  const auto fw_filename = base_filename + "_fw.bin";
  const auto config_filename = base_filename + "_config.bin";

  const auto firmware_load_path = GetFirmwareLoadPath();

  const auto fw_path = firmware_load_path + fw_filename;
  const auto config_path = firmware_load_path + config_filename;

  NOTICE_LOG(IOS_WIIMOTE, "Loading firmware: %s", base_filename.c_str());

  if (!common_file_exists(fw_path.c_str()))
  {
    const bool should_download = AskYesNo("Bluetooth passthrough requires missing firmware: %s\n\n"
                                          "Automatically download from gitlab.com now?",
                                          base_filename.c_str());

    if (should_download)
      DownloadFirmwareFilesFromInternet(fw_filename, config_filename);
  }

  char* fw_data;
  size_t fw_size;
  if (!common_file_read_string(fw_path.c_str(), &fw_data, &fw_size))
  {
    ShowFirmwareReadError(fw_path);
    return false;
  }

  // 8723A is old and the binary is loaded as-is without "parsing".
  if (local_ver.lmp_subversion == RTL_ROM_LMP_8723A)
  {
    // File should *not* have the epatch signature.
    if (fw_size >= RTL_EPATCH_SIGNATURE.size() &&
        !std::memcmp(fw_data, RTL_EPATCH_SIGNATURE.data(), RTL_EPATCH_SIGNATURE.size()))
    {
      ERROR_LOG(IOS_WIIMOTE, "Unexpected EPATCH signature");
      free(fw_data);
      return false;
    }

    const bool loaded = LoadFirmware(adapter, fw_data, fw_size);
    free(fw_data);
    return loaded;
  }

  // Read ROM version.
  rtl_rom_version_evt read_rom_ver{};
  const hci_cmd_hdr_t read_rom{.opcode = 0xfc6d, .length = 0};
  if (!adapter.SendBlockingCommand(&read_rom, sizeof(read_rom), &read_rom_ver,
                                   sizeof(read_rom_ver)))
  {
    free(fw_data);
    return false;
  }
  if (read_rom_ver.status != 0x00)
  {
    ERROR_LOG(IOS_WIIMOTE, "Bad ROM version status: 0x%02x", (unsigned)read_rom_ver.status);
    free(fw_data);
    return false;
  }

  const u8 rom_version = read_rom_ver.version;
  INFO_LOG(IOS_WIIMOTE, "ROM version: 0x%02x", (unsigned)rom_version);

  // Apparently only certain devices require the config binary. We load it whenever present.
  char* config_data;
  size_t config_size;
  common_file_read_string(config_path.c_str(), &config_data, &config_size);

  std::size_t firmware_size = 0;
  char* const firmware = ParseFirmware(fw_data, fw_size, config_data, config_size, local_ver,
                                       rom_version, &firmware_size);
  free(config_data);
  free(fw_data);
  const bool loaded = LoadFirmware(adapter, firmware, firmware_size);
  free(firmware);
  return loaded;
}
