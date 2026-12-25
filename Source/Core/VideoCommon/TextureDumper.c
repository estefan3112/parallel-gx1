/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureDumper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/PathList.h"
#include "Common/StringSet.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "VideoCommon/Gfx.h"

/* The names of the textures dumped, or found dumped before */
static string_set_t s_dumped;

/* Takes the names in the directory, made where it is not there */
static void find_dumped(const char *directory)
{
   path_list_t files;
   unsigned i;

   if (!common_file_is_directory(directory))
      common_file_create_dir(directory);

   path_list_init(&files);
   common_file_search_one(directory, ".png", true, &files);
   for (i = 0; i < files.count; i++)
   {
      const char *path = path_list_get(&files, i);
      size_t dir_end = 0;
      size_t name_end = 0;
      common_path_split(path, strlen(path), &dir_end, &name_end);
      string_set_add(&s_dumped, path + dir_end, name_end - dir_end);
   }
   path_list_free(&files);

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Found %u dumped textures that will not be re-dumped.", (unsigned)s_dumped.count);
}

void texture_dumper_dump(
      const struct gfx_texture *texture, const char *name, u32 level, bool has_arbitrary_mips)
{
   const char *root = common_file_user_path(D_DUMPTEXTURES_IDX);
   const char *arb = has_arbitrary_mips ? "_arb" : "";
   char game_id[CORE_GAME_ID_SIZE];
   char mip[24];
   char *path;
   size_t name_at;
   size_t size;

   core_config_game_id(game_id, sizeof(game_id));
   mip[0] = '\0';
   if (level > 0)
      snprintf(mip, sizeof(mip), "_mip%u", level);

   size = strlen(root) + strlen(game_id) + 1 + strlen(name) + strlen(arb) + strlen(mip)
         + sizeof(".png");
   path = (char *)malloc(size);
   if (!path)
      return;
   name_at = (size_t)snprintf(path, size, "%s%s", root, game_id);
   if (!s_dumped.count)
      find_dumped(path);

   path[name_at++] = '/';
   snprintf(path + name_at, size - name_at, "%s%s%s", name, arb, mip);
   /* a name the set has, or cannot take, is not dumped */
   if (string_set_add(&s_dumped, path + name_at, strlen(path + name_at)))
   {
      strcat(path + name_at, ".png");
      gfx_texture_save(texture, path, level);
   }
   free(path);
}

void texture_dumper_free(void)
{
   string_set_free(&s_dumped);
}
