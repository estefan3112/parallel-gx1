// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/DynamicInputTextureManager.h"

#include "Common/CommonPaths.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Core/ConfigManager.h"

#include "InputCommon/DynamicInputTextures/DITConfiguration.h"
#include "InputCommon/ImageOperations.h"
#include "VideoCommon/HiresTextures.h"

namespace InputCommon
{
DynamicInputTextureManager::DynamicInputTextureManager() = default;

DynamicInputTextureManager::~DynamicInputTextureManager() = default;

void DynamicInputTextureManager::Load()
{
  m_configuration.clear();
  path_list_t directories;
  path_list_t json_files;
  path_list_init(&directories);
  path_list_init(&json_files);
  GetTextureDirectoriesForFirstMatchingGameId(common_file_user_path(D_DYNAMICINPUT_IDX),
                                              SConfig::GetInstance().GetGameIDsForTextures(),
                                              &directories);
  for (unsigned d = 0; d < directories.count; d++)
  {
    path_list_clear(&json_files);
    common_file_search_one(path_list_get(&directories, d), ".json", false, &json_files);
    for (unsigned i = 0; i < json_files.count; i++)
      m_configuration.emplace_back(path_list_get(&json_files, i));
  }
  path_list_free(&json_files);
  path_list_free(&directories);
}

void DynamicInputTextureManager::GenerateTextures(const ini_data* file,
                                                  const std::vector<std::string>& controller_names)
{
  DynamicInputTextures::OutputDetails output;
  for (const auto& configuration : m_configuration)
  {
    configuration.GenerateTextures(file, controller_names, &output);
  }
  // write to highest preference gameid for textures
  const std::string& game_id_for_textures = SConfig::GetInstance().GetGameIDForTextures();
  for (const auto& [generated_folder_name, images] : output)
  {
    const auto hi_res_folder =
        std::string(common_file_user_path(D_HIRESTEXTURES_IDX)) + generated_folder_name;

    if (!common_file_is_directory(hi_res_folder.c_str()))
    {
      common_file_create_dir(hi_res_folder.c_str());
    }

    const auto game_id_folder = hi_res_folder + DIR_SEP + "gameids";
    if (!common_file_is_directory(game_id_folder.c_str()))
    {
      common_file_create_dir(game_id_folder.c_str());
    }

    common_file_create_empty((game_id_folder + DIR_SEP + game_id_for_textures + ".txt").c_str());

    for (const auto& [image_name, image] : images)
    {
      WriteImage(hi_res_folder + DIR_SEP + image_name, image);
    }
  }
}
}  // namespace InputCommon
