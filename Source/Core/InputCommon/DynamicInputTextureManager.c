/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/DynamicInputTextureManager.h"

#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>

#include "Common/CommonPaths.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/PathList.h"
#include "Core/ConfigManager.h"
#include "VideoCommon/HiresTexturesC.h"

void dit_manager_free(dit_manager_t *manager)
{
   size_t i;
   for (i = 0; i < manager->count; i++)
      dit_configuration_free(&manager->configs[i]);
   free(manager->configs);
   manager->configs = NULL;
   manager->count = 0;
}

void dit_manager_load(dit_manager_t *manager)
{
   char ids[2][CORE_TEXTURE_ID_SIZE];
   path_list_t directories;
   path_list_t json_files;
   unsigned id_count;
   unsigned d;
   unsigned i;

   dit_manager_free(manager);
   path_list_init(&directories);
   path_list_init(&json_files);

   /* the directories of the first id, in order of preference, that has any */
   id_count = core_config_texture_game_ids(ids[0], ids[1], sizeof(ids[0]));
   for (i = 0; i < id_count; i++)
   {
      path_list_clear(&directories);
      video_hires_texture_dirs_with_game_id(common_file_user_path(D_DYNAMICINPUT_IDX), ids[i],
                                            &directories);
      if (directories.count)
         break;
   }

   for (d = 0; d < directories.count; d++)
   {
      path_list_clear(&json_files);
      common_file_search_one(path_list_get(&directories, d), ".json", false, &json_files);
      for (i = 0; i < json_files.count; i++)
      {
         dit_configuration_t *const grown = (dit_configuration_t *)realloc(
               manager->configs, (manager->count + 1) * sizeof(*manager->configs));
         if (!grown)
            break;
         manager->configs = grown;
         memset(&grown[manager->count], 0, sizeof(*grown));
         dit_configuration_load(&grown[manager->count], path_list_get(&json_files, i));
         manager->count++;
      }
   }
   path_list_free(&json_files);
   path_list_free(&directories);
}

/* parts joined, malloc'd */
static char *dit_concat3(const char *a, const char *b, const char *c)
{
   char *const s = (char *)malloc(strlen(a) + strlen(b) + strlen(c) + 1);
   if (s)
   {
      strcpy(s, a);
      strcat(s, b);
      strcat(s, c);
   }
   return s;
}

void dit_manager_generate(const dit_manager_t *manager, const struct ini_data *file,
                          const char *const *controller_names, size_t controller_count)
{
   dit_output_t output = {NULL, 0};
   char ids[2][CORE_TEXTURE_ID_SIZE];
   size_t i;

   for (i = 0; i < manager->count; i++)
      dit_configuration_generate(&manager->configs[i], file, controller_names, controller_count,
                                 &output);

   /* written for the most preferred id for textures */
   core_config_texture_game_ids(ids[0], ids[1], sizeof(ids[0]));
   for (i = 0; i < output.count; i++)
   {
      const dit_output_image_t *const entry = &output.images[i];
      char *const hi_res_folder =
            dit_concat3(common_file_user_path(D_HIRESTEXTURES_IDX), entry->folder, "");
      char *game_id_folder;
      char *game_id_file;
      char *image_path;
      if (!hi_res_folder)
         continue;
      if (!common_file_is_directory(hi_res_folder))
         common_file_create_dir(hi_res_folder);
      game_id_folder = dit_concat3(hi_res_folder, DIR_SEP, "gameids");
      if (game_id_folder)
      {
         if (!common_file_is_directory(game_id_folder))
            common_file_create_dir(game_id_folder);
         game_id_file = dit_concat3(game_id_folder, DIR_SEP, ids[0]);
         if (game_id_file)
         {
            char *const with_ext = dit_concat3(game_id_file, ".txt", "");
            if (with_ext)
               common_file_create_empty(with_ext);
            free(with_ext);
         }
         free(game_id_file);
      }
      image_path = dit_concat3(hi_res_folder, DIR_SEP, entry->name);
      if (image_path)
         input_image_write(image_path, &entry->image);
      free(image_path);
      free(game_id_folder);
      free(hi_res_folder);
   }
   dit_output_free(&output);
}
