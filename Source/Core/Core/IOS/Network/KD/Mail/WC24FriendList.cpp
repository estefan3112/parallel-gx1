// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/KD/Mail/WC24FriendList.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Swap.h"

#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/Uids.h"

namespace IOS::HLE::NWC24::Mail
{
WC24FriendList::WC24FriendList(nand_fs_t* fs) : m_fs{fs}
{
  ReadFriendList();
}

void WC24FriendList::ReadFriendList()
{
  const auto file = FS::OpenFile(m_fs, FRIEND_LIST_PATH, NAND_FS_READ);
  if (!file || !file.Read(&m_data, 1))
    return;

  const bool success = CheckFriendList();
  if (!success)
    ERROR_LOG(IOS_WC24, "There is an error in the Receive List for WC24 mail");
}

bool WC24FriendList::CheckFriendList() const
{
  // 'WcFl' magic
  if (common_swap32(m_data.header.magic) != FRIEND_LIST_MAGIC)
  {
    ERROR_LOG(IOS_WC24, "Receive List magic mismatch (%u != %u)",
              common_swap32(m_data.header.magic), FRIEND_LIST_MAGIC);
    return false;
  }

  return true;
}

}  // namespace IOS::HLE::NWC24::Mail
