// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/TextureUtils.h"
#include <cstring>
#include <utility>

#include <cinttypes>
#include <cstdio>

#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"

#include "Core/ConfigManager.h"

#include "VideoCommon/Gfx.h"

namespace
{
std::string BuildDumpTextureFilename(std::string basename, u32 level, bool is_arbitrary)
{
  if (is_arbitrary)
    basename += "_arb";

  if (level > 0)
  {
    char mip[24];
    snprintf(mip, sizeof(mip), "_mip%u", level);
    basename += mip;
  }

  return basename;
}
}  // namespace
namespace VideoCommon::TextureUtils
{
void DumpTexture(const struct gfx_texture& texture, std::string basename, u32 level,
                 bool is_arbitrary)
{
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string dump_dir = std::string(common_file_user_path(D_DUMPTEXTURES_IDX)) + game_id;

  if (!common_file_is_directory(dump_dir.c_str()))
    common_file_create_dir(dump_dir.c_str());

  const std::string name = BuildDumpTextureFilename(std::move(basename), level, is_arbitrary);
  const std::string filename = dump_dir + "/" + name + ".png";

  if (common_file_exists(filename.c_str()))
    return;

  gfx_texture_save(&texture, filename.c_str(), level);
}

void TextureDumper::DumpTexture(const struct gfx_texture& texture, std::string basename, u32 level,
                                bool is_arbitrary)
{
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string dump_dir = std::string(common_file_user_path(D_DUMPTEXTURES_IDX)) + game_id;

  if (!m_dumped_textures.count)
  {
    if (!common_file_is_directory(dump_dir.c_str()))
      common_file_create_dir(dump_dir.c_str());

    path_list_t filenames;
    path_list_init(&filenames);
    common_file_search_one(dump_dir.c_str(), ".png", true, &filenames);
    for (unsigned i = 0; i < filenames.count; i++)
    {
      const char* const path = path_list_get(&filenames, i);
      size_t dir_end = 0;
      size_t name_end = 0;
      common_path_split(path, strlen(path), &dir_end, &name_end);
      string_set_add(&m_dumped_textures, path + dir_end, name_end - dir_end);
    }
    path_list_free(&filenames);

    NOTICE_LOG(VIDEO, "Found %" PRIu64 " dumped textures that will not be re-dumped.",
               (u64)m_dumped_textures.count);
  }

  const std::string name = BuildDumpTextureFilename(std::move(basename), level, is_arbitrary);
  // a name the set has, or cannot take, is not dumped
  if (!string_set_add(&m_dumped_textures, name.c_str(), name.size()))
    return;

  gfx_texture_save(&texture, (dump_dir + "/" + name + ".png").c_str(), level);
}
}  // namespace VideoCommon::TextureUtils
