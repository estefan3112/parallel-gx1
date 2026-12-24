/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/InputProfile.h"

#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/StringUtil.h"

void input_profile_list_from_setting(const char *setting, const char *root, path_list_t *result)
{
   const size_t root_length = strlen(root);
   const char *choice;
   size_t choice_length;
   size_t split_pos = 0;
   while (common_string_split_next(setting, strlen(setting), ',', &split_pos, &choice,
                                   &choice_length))
   {
      /* root, the choice, then room for ".ini" */
      char *path;
      choice = common_string_strip_whitespace(choice, &choice_length);
      path = (char *)malloc(root_length + choice_length + sizeof(".ini"));
      if (!path)
         continue;
      memcpy(path, root, root_length);
      memcpy(path + root_length, choice, choice_length);
      path[root_length + choice_length] = '\0';
      if (common_file_is_directory(path))
      {
         path_list_t files_under_directory;
         unsigned i;
         path_list_init(&files_under_directory);
         common_file_search_one(path, ".ini", true, &files_under_directory);
         for (i = 0; i < files_under_directory.count; i++)
            path_list_add(result, path_list_get(&files_under_directory, i));
         path_list_free(&files_under_directory);
      }
      else
      {
         memcpy(path + root_length + choice_length, ".ini", sizeof(".ini"));
         if (common_file_exists(path))
            path_list_add(result, path);
      }
      free(path);
   }
}
