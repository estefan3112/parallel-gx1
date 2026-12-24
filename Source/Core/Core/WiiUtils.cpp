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
static bool ImportContent(es_core_t* es, es_title_transfer_t* transfer,
                          const DiscIO::VolumeWAD& wad, u64 title_id, const es_content_t& content)
{
  if (es_import_content_begin(transfer, title_id, content.id) < 0)
    return false;
  // read from the WAD straight to where ES decrypts it
  u64 offset;
  u64 size;
  if (wad.GetContentLocation(content.index, &offset, &size) && size)
  {
    u8* const data = es_import_content_data(transfer, size);
    if (!data || !wad.Read(offset, size, data))
      return false;
  }
  return es_import_content_end(es, transfer) >= 0;
}

// The transfer is left for the caller to end.
static bool ImportTitle(es_core_t* es, es_title_transfer_t* transfer, const DiscIO::VolumeWAD& wad)
{
  const es_blob_t& tmd = wad.GetTMD();
  // Ensure the common key index is correct, as it's checked by IOS.
  const IOS::ES::TicketReader fixed_ticket = wad.GetTicketWithFixedCommonKey();
  const es_blob_t& ticket = fixed_ticket;
  size_t certs_size;
  const u8* const certs = wad.GetCertificateChain(DiscIO::PARTITION_NONE, &certs_size);

  // A lot of people use fakesigned WADs, so signatures are not checked.
  s32 ret = es_import_ticket(es, ticket.bytes, ticket.size, certs, certs_size, false, false);
  if (ret >= 0)
    ret = es_import_title(es, transfer, tmd.bytes, tmd.size, certs, certs_size, false);
  if (ret < 0)
  {
    PanicAlert("WAD installation failed: Could not initialise title import (error %d).", ret);
    return false;
  }

  es_content_t content;
  const u16 num_contents = es_tmd_num_contents(&tmd);
  for (u16 i = 0; i < num_contents; ++i)
  {
    if (es_tmd_content(&tmd, i, &content) &&
        !ImportContent(es, transfer, wad, es_tmd_title_id(&tmd), content))
    {
      PanicAlert("WAD installation failed: Could not import content %08x.", content.id);
      return false;
    }
  }

  if (es_import_done(es, transfer) < 0)
  {
    PanicAlert("WAD installation failed: Could not finalise title import.");
    return false;
  }
  return true;
}

static bool ImportWAD(IOS::HLE::Kernel& ios, const DiscIO::VolumeWAD& wad)
{
  if (!wad.GetTicket().IsValid() || !wad.GetTMD().IsValid())
  {
    PanicAlert("WAD installation failed: The selected file is not a valid WAD.");
    return false;
  }

  es_core_t* const es = ios.GetES();
  es_title_transfer_t transfer{};
  const bool imported = ImportTitle(es, &transfer, wad);
  // One that failed is removed from the NAND
  if (!imported)
  {
    transfer.content.valid = false;
    es_import_cancel(es, &transfer);
  }
  es_transfer_free(&transfer);
  if (!imported)
    return false;

  // Under normal conditions, these two log files are created by the Wii Shop channel at some point
  // during the process of downloading a game, and some games (eg. Mega Man 9) refuse to load DLC if
  // they are not present. So ensure they exist and create them if they don't.
  if (!wii_nand_create_shop_logs(ios.GetFS()))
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
  if (es_stored_content_count(ios.GetES(), &static_cast<const es_blob_t&>(wad.GetTMD()), true) ==
      wad.GetTMD().GetNumContents())
  {
    // Clear the "temporary title ID" flag in case the user tries to permanently install a title
    // that has already been imported as a temporary title.
    if (previous_temporary_title_id == title_id && install_type == InstallType::Permanent)
      sysconf_entry_set_number(tid_entry, 0);
    return true;
  }

  // If a different version is currently installed, warn the user to make sure
  // they don't overwrite the current version by mistake.
  IOS::ES::TMDReader installed_tmd;
  es_find_tmd(ios.GetES(), title_id, installed_tmd.GetBlob(), nullptr);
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
    es_delete_title_contents(ios.GetES(), previous_temporary_title_id);

  if (!ImportWAD(ios, wad))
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
  wii_nand_load_sysconf(ios.GetFS(), &conf);
  sysconf_entry_t* const tid_entry = sysconf_find_or_add(&conf, "IPL.TID", SYSCONF_ENTRY_LONG_LONG);
  const bool installed = tid_entry && InstallWADWith(ios, wad, install_type, tid_entry);
  wii_nand_save_sysconf(ios.GetFS(), &conf);
  sysconf_free(&conf);
  return installed;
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
