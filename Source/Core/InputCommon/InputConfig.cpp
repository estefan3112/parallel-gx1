// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/InputConfig.h"

#include <cstdio>
#include <utility>

#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/Wiimote.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/InputProfile.h"

InputConfig::InputConfig(const char* ini_name, const char* gui_name,
                         const char* profile_directory_name, const char* profile_key)
    : m_ini_name(ini_name), m_gui_name(gui_name), m_profile_directory_name(profile_directory_name),
      m_profile_key(profile_key)
{
}

InputConfig::~InputConfig()
{
  UnregisterHotplugCallback();
  ClearControllers();
  dit_manager_free(&m_dynamic_input_tex_config_manager);
}

bool InputConfig::LoadConfig()
{
  ini_data inifile;
  bool loaded;
  bool useProfile[MAX_BBMOTES] = {false, false, false, false, false};
  static const char* const num[MAX_BBMOTES] = {"1", "2", "3", "4", "BB"};
  std::string profile[MAX_BBMOTES];

  if (SConfig::GetInstance().GetGameID() != "00000000")
  {
    const std::string profile_directory = GetUserProfileDirectoryPath();

    ini_data game_ini;
    ini_data_init(&game_ini);
    SConfig::GetInstance().LoadGameIni(&game_ini);
    const ini_section* const control_section = ini_data_section_named(&game_ini, "Controls");

    for (int i = 0; i < 4 && control_section; i++)
    {
      char profile_name[64];
      snprintf(profile_name, sizeof(profile_name), "%sProfile%s", m_profile_key, num[i]);

      const char* const profile_setting =
          ini_section_get(control_section, profile_name, std::strlen(profile_name));
      if (profile_setting)
      {
        path_list_t profiles;
        path_list_init(&profiles);
        input_profile_list_from_setting(profile_setting, profile_directory.c_str(), &profiles);

        if (!profiles.count)
        {
          // TODO: PanicAlert shouldn't be used for this.
          PanicAlert("No profiles found for game setting '%s'", profile_setting);
          path_list_free(&profiles);
          continue;
        }

        // Use the first profile by default
        profile[i] = path_list_get(&profiles, 0);
        useProfile[i] = true;
        path_list_free(&profiles);
      }
    }
    ini_data_free(&game_ini);
  }

  ini_data_init(&inifile);
  {
    const std::string path = std::string(common_file_user_path(D_CONFIG_IDX)) + m_ini_name + ".ini";
    loaded = ini_data_load(&inifile, path.c_str(), false) && inifile.num_sections != 0;
  }
  if (loaded)
  {
    int n;

    for (n = 0; n < m_num_controllers; n++)
    {
      ControllerEmu::EmulatedController* const controller = m_controllers[n];
      ini_section* config;
      // Load settings from ini
      if (useProfile[n])
      {
        size_t dir_end = 0;
        size_t name_end = 0;
        common_path_split(profile[n].c_str(), profile[n].size(), &dir_end, &name_end);
        const std::string base = profile[n].substr(dir_end, name_end - dir_end);
        Core::DisplayMessage("Loading game specific input profile '%s' for device '%s'",
                             base.c_str(), controller->GetName());

        ini_data_load(&inifile, profile[n].c_str(), false);
        config = ini_data_section_make_named(&inifile, "Profile");
      }
      else
      {
        config = ini_data_section_make_named(&inifile, controller->GetName());
      }
      controller->LoadConfig(config);
      controller->UpdateReferences();
    }
    ini_data_free(&inifile);
    return true;
  }
  else
  {
    ini_data_free(&inifile);
    // Only load the default profile for the first controller and clear the others,
    // otherwise they would all share the same mappings on the same (default) device
    int i;
    if (m_num_controllers > 0)
    {
      m_controllers[0]->LoadDefaults();
      m_controllers[0]->UpdateReferences();
    }
    for (i = 1; i < m_num_controllers; ++i)
    {
      // Calling the base version just clears all settings without overwriting them with a default
      m_controllers[i]->EmulatedController::LoadDefaults();
      m_controllers[i]->UpdateReferences();
    }
    return false;
  }
}

void InputConfig::SaveConfig()
{
  std::string ini_filename = std::string(common_file_user_path(D_CONFIG_IDX)) + m_ini_name + ".ini";

  ini_data inifile;
  int i;
  ini_data_init(&inifile);
  ini_data_load(&inifile, ini_filename.c_str(), false);

  for (i = 0; i < m_num_controllers; i++)
    m_controllers[i]->SaveConfig(
        ini_data_section_make_named(&inifile, m_controllers[i]->GetName()));

  ini_data_save(&inifile, ini_filename.c_str());
  ini_data_free(&inifile);
}

ControllerEmu::EmulatedController* InputConfig::GetController(int index) const
{
  if (index < 0 || index >= m_num_controllers)
    return nullptr;
  return m_controllers[index];
}

void InputConfig::ClearControllers()
{
  int i;
  for (i = 0; i < m_num_controllers; i++)
    delete m_controllers[i];
  m_num_controllers = 0;
}

bool InputConfig::ControllersNeedToBeCreated() const
{
  return m_num_controllers == 0;
}

std::string InputConfig::GetUserProfileDirectoryPath() const
{
  return std::string(common_file_user_path(D_CONFIG_IDX)) + "Profiles/" + m_profile_directory_name +
         "/";
}

void InputConfig::RegisterHotplugCallback()
{
  // Update control references on all controllers
  // as configured devices may have been added or removed.
  UnregisterHotplugCallback();
  m_hotplug_event_hook = ciface_register_devices_changed(
      [](void* user) {
        InputConfig* const config = static_cast<InputConfig*>(user);
        int i;
        for (i = 0; i < config->m_num_controllers; i++)
          config->m_controllers[i]->UpdateReferences();
      },
      this);
}

void InputConfig::UnregisterHotplugCallback()
{
  ciface_unregister_devices_changed(m_hotplug_event_hook);
  m_hotplug_event_hook = nullptr;
}

void InputConfig::GenerateControllerTextures(const ini_data* file)
{
  const char* controller_names[MAX_CONTROLLERS];
  int i;
  dit_manager_load(&m_dynamic_input_tex_config_manager);
  for (i = 0; i < m_num_controllers; i++)
    controller_names[i] = m_controllers[i]->GetName();
  dit_manager_generate(&m_dynamic_input_tex_config_manager, file, controller_names,
                       (size_t)m_num_controllers);
}

void InputConfig::GenerateControllerTextures()
{
  const std::string ini_filename =
      std::string(common_file_user_path(D_CONFIG_IDX)) + m_ini_name + ".ini";

  ini_data inifile;
  int i;
  ini_data_init(&inifile);
  ini_data_load(&inifile, ini_filename.c_str(), false);

  for (i = 0; i < m_num_controllers; i++)
    m_controllers[i]->SaveConfig(
        ini_data_section_make_named(&inifile, m_controllers[i]->GetName()));

  GenerateControllerTextures(&inifile);
  ini_data_free(&inifile);
}
