// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/InputProfile.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/StringUtil.h"

#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/Wiimote.h"

#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/InputConfig.h"

namespace InputProfile
{
std::vector<std::string> GetProfilesFromSetting(const std::string& setting, const std::string& root)
{
  std::vector<std::string> result;
  const char* setting_choice;
  size_t setting_choice_length;
  size_t split_pos = 0;
  while (common_string_split_next(setting.data(), setting.size(), ',', &split_pos, &setting_choice,
                                  &setting_choice_length))
  {
    setting_choice = common_string_strip_whitespace(setting_choice, &setting_choice_length);
    const std::string path = root + std::string(setting_choice, setting_choice_length);
    if (common_file_is_directory(path.c_str()))
    {
      path_list_t files_under_directory;
      path_list_init(&files_under_directory);
      common_file_search_one(path.c_str(), ".ini", true, &files_under_directory);
      for (unsigned i = 0; i < files_under_directory.count; i++)
        result.push_back(path_list_get(&files_under_directory, i));
      path_list_free(&files_under_directory);
    }
    else
    {
      const std::string file_path = path + ".ini";
      if (common_file_exists(file_path.c_str()))
      {
        result.push_back(file_path);
      }
    }
  }

  return result;
}

}  // namespace InputProfile
