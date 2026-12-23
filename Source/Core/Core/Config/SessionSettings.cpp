// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/SessionSettings.h"

#include "Common/CPUDetect.h"

namespace Config
{
// Runs before the core's init, so it asks for the detection itself
config_bool_t SESSION_USE_FMA =
    CONFIG_SETTING(SESSION, "Core", "UseFMA", (common_cpu_detect(), cpu_info.bFMA));
config_bool_t SESSION_LOAD_IPL_DUMP = CONFIG_SETTING(SESSION, "Core", "LoadIPLDump", true);
config_bool_t SESSION_GCI_FOLDER_CURRENT_GAME_ONLY =
    CONFIG_SETTING(SESSION, "Core", "GCIFolderCurrentGameOnly", false);
config_bool_t SESSION_SAVE_DATA_WRITABLE =
    CONFIG_SETTING(SESSION, "Core", "SaveDataWritable", true);
config_bool_t SESSION_SHOULD_FAKE_ERROR_001 =
    CONFIG_SETTING(SESSION, "Core", "ShouldFakeError001", false);
}  // namespace Config
