// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/WiiUtils.h"

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>

#include <cstdio>

#include "Common/Align.h"
#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/CommonTitles.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Bluetooth/BTEmu.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/IOS/Uids.h"
#include "Core/SysConf.h"
#include "Core/System.h"
#include "Core/WiiNand.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeWad.h"

namespace WiiUtils
{
static bool CreateShopLogs(IOS::HLE::FS::FileSystem* fs)
{
  static const char* const paths[] = {"/shared2/ec/shopsetu.log", "/shared2/succession/shop.log"};
  static const u8 dummy_data[32] = {};
  constexpr IOS::HLE::FS::Mode rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  size_t i;
  for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
  {
    if (fs->CreateFullPath(IOS::SYSMENU_UID, IOS::SYSMENU_GID, paths[i], 0,
                           {rw_mode, rw_mode, rw_mode}) != IOS::HLE::FS::ResultCode::Success)
    {
      return false;
    }

    if (fs->OpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, paths[i], rw_mode))
      continue;

    const auto new_handle = fs->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, paths[i],
                                                  {rw_mode, rw_mode, rw_mode});
    if (!new_handle || !new_handle.Write(dummy_data, sizeof(dummy_data)))
      return false;
  }
  return true;
}

static bool ImportWAD(IOS::HLE::Kernel& ios, const DiscIO::VolumeWAD& wad,
                      IOS::HLE::ESCore::VerifySignature verify_signature)
{
  if (!wad.GetTicket().IsValid() || !wad.GetTMD().IsValid())
  {
    PanicAlert("WAD installation failed: The selected file is not a valid WAD.");
    return false;
  }

  const IOS::ES::TMDReader& tmd = wad.GetTMD();
  auto& es = ios.GetESCore();
  const auto fs = ios.GetFS();

  IOS::HLE::ESCore::Context context;
  IOS::HLE::ReturnCode ret;

  // Ensure the common key index is correct, as it's checked by IOS.
  IOS::ES::TicketReader ticket = wad.GetTicketWithFixedCommonKey();
  size_t cert_chain_size;
  const u8* const cert_chain = wad.GetCertificateChain(DiscIO::PARTITION_NONE, &cert_chain_size);
  size_t ticket_size;
  const u8* const ticket_bytes = ticket.GetBytes(&ticket_size);
  size_t tmd_size;
  const u8* const tmd_bytes = tmd.GetBytes(&tmd_size);

  if ((ret = es.ImportTicket(ticket_bytes, ticket_size, cert_chain, cert_chain_size,
                             IOS::HLE::ESCore::TicketImportType::Unpersonalised,
                             verify_signature)) < 0 ||
      (ret = es.ImportTitleInit(context, tmd_bytes, tmd_size, cert_chain, cert_chain_size,
                                verify_signature)) < 0)
  {
    if (ret != IOS::HLE::IOSC_FAIL_CHECKVALUE)
    {
      PanicAlert("WAD installation failed: Could not initialise title import (error %d).",
                 std::to_underlying(ret));
    }
    return false;
  }

  bool contents_imported = true;
  const u64 title_id = tmd.GetTitleId();
  constexpr u64 CHUNK_SIZE = 0x100000;
  u8* const chunk_buffer = static_cast<u8*>(std::malloc(CHUNK_SIZE));
  for (u16 i = 0; i < tmd.GetNumContents(); ++i)
  {
    IOS::ES::Content content;
    if (!tmd.GetContent(i, &content))
      continue;
    // The content goes to ES a chunk at a time, read through one buffer
    u64 content_offset = 0;
    u64 content_size = 0;
    if (!wad.GetContentLocation(content.index, &content_offset, &content_size))
      content_size = 0;
    bool imported = es.ImportContentBegin(context, title_id, content.id) >= 0;
    for (u64 done = 0; imported && done < content_size; done += CHUNK_SIZE)
    {
      const u64 chunk = content_size - done < CHUNK_SIZE ? content_size - done : CHUNK_SIZE;
      imported = chunk_buffer && wad.Read(content_offset + done, chunk, chunk_buffer) &&
                 es.ImportContentData(context, 0, chunk_buffer, static_cast<u32>(chunk)) >= 0;
    }
    if (!imported || es.ImportContentEnd(context, 0) < 0)
    {
      PanicAlert("WAD installation failed: Could not import content %08x.", content.id);
      contents_imported = false;
      break;
    }
  }
  std::free(chunk_buffer);

  if ((contents_imported && es.ImportTitleDone(context) < 0) ||
      (!contents_imported && es.ImportTitleCancel(context) < 0))
  {
    PanicAlert("WAD installation failed: Could not finalise title import.");
    return false;
  }

  // Under normal conditions, these two log files are created by the Wii Shop channel at some point
  // during the process of downloading a game, and some games (eg. Mega Man 9) refuse to load DLC if
  // they are not present. So ensure they exist and create them if they don't.
  if (!CreateShopLogs(fs))
  {
    PanicAlert("WAD installation failed: Could not create Wii Shop log files.");
    return false;
  }

  return true;
}

// tid_entry has the ID of the temporary title there is, 0 for none, in the host's byte order
static bool InstallWADWith(IOS::HLE::Kernel& ios, const DiscIO::VolumeWAD& wad,
                           InstallType install_type, sysconf_entry_t* tid_entry)
{
  const u64 previous_temporary_title_id = common_swap64(sysconf_entry_number(tid_entry, 8, 0));
  const u64 title_id = wad.GetTMD().GetTitleId();

  // Skip the install if the WAD is already installed.
  if (ios.GetESCore().GetStoredContentsCount(
          wad.GetTMD(), IOS::HLE::ESCore::CheckContentHashes::Yes) == wad.GetTMD().GetNumContents())
  {
    // Clear the "temporary title ID" flag in case the user tries to permanently install a title
    // that has already been imported as a temporary title.
    if (previous_temporary_title_id == title_id && install_type == InstallType::Permanent)
      sysconf_entry_set_number(tid_entry, 0);
    return true;
  }

  // If a different version is currently installed, warn the user to make sure
  // they don't overwrite the current version by mistake.
  const IOS::ES::TMDReader installed_tmd = ios.GetESCore().FindInstalledTMD(title_id);
  const bool has_another_version =
      installed_tmd.IsValid() && installed_tmd.GetTitleVersion() != wad.GetTMD().GetTitleVersion();
  if (has_another_version &&
      !AskYesNo("A different version of this title is already installed on the NAND.\n\n"
                "Installed version: %u\nWAD version: %u\n\n"
                "Installing this WAD will replace it irreversibly. Continue?",
                (unsigned)installed_tmd.GetTitleVersion(),
                (unsigned)wad.GetTMD().GetTitleVersion()))
  {
    return false;
  }

  // Delete a previous temporary title, if it exists.
  if (previous_temporary_title_id)
    ios.GetESCore().DeleteTitleContent(previous_temporary_title_id);

  // A lot of people use fakesigned WADs, so disable signature checking when installing a WAD.
  if (!ImportWAD(ios, wad, IOS::HLE::ESCore::VerifySignature::No))
    return false;

  // Keep track of the title ID so this title can be removed to make room for any future install.
  // We use the same mechanism as the System Menu for temporary SD card title data.
  if (!has_another_version && install_type == InstallType::Temporary)
    sysconf_entry_set_number(tid_entry, common_swap64(title_id));
  else
    sysconf_entry_set_number(tid_entry, 0);

  return true;
}

bool InstallWAD(IOS::HLE::Kernel& ios, const DiscIO::VolumeWAD& wad, InstallType install_type)
{
  if (!wad.GetTMD().IsValid())
    return false;

  sysconf_t conf;
  LoadSysConf(ios.GetFS(), &conf);
  sysconf_entry_t* const tid_entry = sysconf_find_or_add(&conf, "IPL.TID", SYSCONF_ENTRY_LONG_LONG);
  const bool installed = tid_entry && InstallWADWith(ios, wad, install_type, tid_entry);
  SaveSysConf(ios.GetFS(), &conf);
  sysconf_free(&conf);
  return installed;
}

static constexpr char SYSCONF_PATH[] = "/shared2/sys/SYSCONF";

bool LoadSysConf(IOS::HLE::FS::FileSystem* fs, sysconf_t* conf)
{
  sysconf_init(conf);
  const auto file = fs->OpenFile(IOS::HLE::FS::Uid{0}, IOS::HLE::FS::Gid{0}, SYSCONF_PATH,
                                 IOS::HLE::FS::Mode::Read);
  if (file && file.GetSize() == SYSCONF_SIZE)
  {
    u8* const image = static_cast<u8*>(std::malloc(SYSCONF_SIZE));
    if (image && file.Read(image, SYSCONF_SIZE))
    {
      if (sysconf_parse(conf, image))
        return true;
    }
    else
    {
      std::free(image);
    }
  }
  WARN_LOG(CORE, "No valid SYSCONF detected. Creating a new one.");
  sysconf_add_defaults(conf);
  return false;
}

bool SaveSysConf(IOS::HLE::FS::FileSystem* fs, const sysconf_t* conf)
{
  static constexpr char temp_file[] = "/tmp/SYSCONF";
  constexpr auto rw_mode = IOS::HLE::FS::Mode::ReadWrite;
  u8* const image = static_cast<u8*>(std::malloc(SYSCONF_SIZE));
  bool written;
  if (!image)
    return false;
  sysconf_write(conf, image);
  {
    auto file = fs->CreateAndOpenFile(IOS::SYSMENU_UID, IOS::SYSMENU_GID, temp_file,
                                      {rw_mode, rw_mode, rw_mode});
    written = file && file.Write(image, SYSCONF_SIZE);
  }
  std::free(image);
  if (!written)
    return false;
  fs->CreateDirectory(IOS::SYSMENU_UID, IOS::SYSMENU_GID, "/shared2/sys", 0,
                      {rw_mode, rw_mode, rw_mode});
  return fs->Rename(IOS::SYSMENU_UID, IOS::SYSMENU_GID, temp_file, SYSCONF_PATH) ==
         IOS::HLE::FS::ResultCode::Success;
}

static IOS::HLE::Device* GetBluetoothDevice()
{
  auto* ios = Core::System::GetInstance().GetIOS();
  return ios ? ios->GetDeviceByName("/dev/usb/oh1/57e/305") : nullptr;
}

IOS::HLE::BluetoothEmuDevice* GetBluetoothEmuDevice()
{
  if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    return nullptr;
  return static_cast<IOS::HLE::BluetoothEmuDevice*>(GetBluetoothDevice());
}

IOS::HLE::BluetoothRealDevice* GetBluetoothRealDevice()
{
  if (!config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    return nullptr;
  return static_cast<IOS::HLE::BluetoothRealDevice*>(GetBluetoothDevice());
}
}  // namespace WiiUtils

wii_nand_t* wii_nand_open(void)
{
  return reinterpret_cast<wii_nand_t*>(new IOS::HLE::Kernel);
}

void wii_nand_close(wii_nand_t* nand)
{
  delete reinterpret_cast<IOS::HLE::Kernel*>(nand);
}

bool wii_nand_load_sysconf(wii_nand_t* nand, sysconf_t* conf)
{
  return WiiUtils::LoadSysConf(reinterpret_cast<IOS::HLE::Kernel*>(nand)->GetFS(), conf);
}

bool wii_nand_save_sysconf(wii_nand_t* nand, const sysconf_t* conf)
{
  return WiiUtils::SaveSysConf(reinterpret_cast<IOS::HLE::Kernel*>(nand)->GetFS(), conf);
}
