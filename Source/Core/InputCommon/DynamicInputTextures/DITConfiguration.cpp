// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/DynamicInputTextures/DITConfiguration.h"

#include <string>

#include "Common/IniData.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "InputCommon/DynamicInputTextures/DITSpecification.h"
#include "InputCommon/ImageOperations.h"

namespace InputCommon::DynamicInputTextures
{
Configuration::Configuration(const std::string& json_path)
{
  size_t dir_end = 0;
  common_path_split(json_path.c_str(), json_path.size(), &dir_end, nullptr);
  m_base_path.assign(json_path, 0, dir_end);
  m_valid = LoadSpecification(json_path, m_dynamic_input_textures, m_base_path);
}

Configuration::~Configuration() = default;

void Configuration::GenerateTextures(const ini_data* file,
                                     const std::vector<std::string>& controller_names,
                                     OutputDetails* output) const
{
  for (const auto& texture_data : m_dynamic_input_textures)
  {
    GenerateTexture(file, controller_names, texture_data, output);
  }
}

void Configuration::GenerateTexture(const ini_data* file,
                                    const std::vector<std::string>& controller_names,
                                    const Data& texture_data, OutputDetails* output) const
{
  // Two copies of the loaded texture
  // The first one is used as a fallback if a key or device isn't mapped
  // the second one is used as the final image to write to the textures directory
  ImagePixelData original_image;
  if (!LoadImage(m_base_path + texture_data.m_image_name, &original_image))
  {
    ERROR_LOG(VIDEO, "Failed to load image '%s' needed for dynamic input texture generation",
              texture_data.m_image_name.c_str());
    return;
  }
  ImagePixelData image_to_write = original_image;

  bool dirty = false;

  for (const auto& controller_name : controller_names)
  {
    const ini_section* const sec = ini_data_section_named(file, controller_name.c_str());
    if (!sec)
    {
      continue;
    }

    const char* const found_device = ini_section_get(sec, "Device", 6);
    if (!found_device)
    {
      continue;
    }
    const std::string device_name = found_device;

    auto emulated_controls_iter = texture_data.m_emulated_controllers.find(controller_name);
    if (emulated_controls_iter == texture_data.m_emulated_controllers.end())
    {
      continue;
    }

    bool device_found = true;
    auto host_devices_iter = texture_data.m_host_devices.find(device_name);
    if (host_devices_iter == texture_data.m_host_devices.end())
    {
      // If we fail to find our exact device,
      // it's possible the creator doesn't care (single player game)
      // and has used a wildcard for any device
      host_devices_iter = texture_data.m_host_devices.find("");

      if (host_devices_iter == texture_data.m_host_devices.end())
      {
        device_found = false;
      }
    }

    for (auto& [emulated_key, rects] : emulated_controls_iter->second)
    {
      if (!device_found)
      {
        // If we get here, that means the controller is set to a
        // device not exposed to the pack
        dirty = true;
        continue;
      }

      const char* const found_key = ini_section_get(sec, emulated_key.c_str(), emulated_key.size());
      const std::string host_key = found_key ? found_key : "";

      const auto input_image_iter = host_devices_iter->second.find(host_key);
      if (input_image_iter == host_devices_iter->second.end())
      {
        dirty = true;
      }
      else
      {
        const std::string full_image_path = m_base_path + input_image_iter->second;
        ImagePixelData host_key_image;
        if (!LoadImage(full_image_path, &host_key_image))
        {
          ERROR_LOG(VIDEO, "Failed to load image '%s' needed for dynamic input texture generation",
                    full_image_path.c_str());
          continue;
        }

        for (const auto& rect : rects)
        {
          InputCommon::ImagePixelData pixel_data;
          if (host_key_image.width == rect.GetWidth() && host_key_image.height == rect.GetHeight())
          {
            pixel_data = host_key_image;
          }
          else if (texture_data.m_preserve_aspect_ratio)
          {
            pixel_data = ResizeKeepAspectRatio(ResizeMode::Nearest, host_key_image, rect.GetWidth(),
                                               rect.GetHeight(), Pixel{0, 0, 0, 0});
          }
          else
          {
            pixel_data =
                Resize(ResizeMode::Nearest, host_key_image, rect.GetWidth(), rect.GetHeight());
          }

          CopyImageRegion(pixel_data, image_to_write, Rect{0, 0, rect.GetWidth(), rect.GetHeight()},
                          rect);
          dirty = true;
        }
      }
    }
  }

  if (dirty)
  {
    (*output)[texture_data.m_generated_folder_name][texture_data.m_hires_texture_name] =
        std::move(image_to_write);
  }
}
}  // namespace InputCommon::DynamicInputTextures
