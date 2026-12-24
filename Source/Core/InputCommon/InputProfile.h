/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_INPUTPROFILE_H
#define INPUTCOMMON_INPUTPROFILE_H

#include <retro_common_api.h>

#include "Common/PathList.h"

RETRO_BEGIN_DECLS

/* The profile files a game ini's comma-separated setting names, in its order, appended to result:
 * each name is root followed by a profile, a .ini file, or a folder whose .ini files, its
 * subfolders' included, are all profiles. */
void input_profile_list_from_setting(const char *setting, const char *root, path_list_t *result);

RETRO_END_DECLS

#endif
