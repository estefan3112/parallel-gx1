// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Config/ConfigC.h"

namespace Config
{
// Layers in ascending order of priority.
enum class LayerType
{
  Base,
  CommandLine,
  GlobalGame,
  LocalGame,
  Movie,
  CurrentRun,
  Meta,
};

enum class System
{
  Main,
  SYSCONF,
  GCPad,
  WiiPad,
  GCKeyboard,
  GFX,
  Logger,
  Session,
  GameSettingsOnly,
  Achievements,
};

// The same numbers as C's names
static_assert(static_cast<int>(LayerType::Base) == CONFIG_LAYER_BASE);
static_assert(static_cast<int>(LayerType::CommandLine) == CONFIG_LAYER_COMMAND_LINE);
static_assert(static_cast<int>(LayerType::GlobalGame) == CONFIG_LAYER_GLOBAL_GAME);
static_assert(static_cast<int>(LayerType::LocalGame) == CONFIG_LAYER_LOCAL_GAME);
static_assert(static_cast<int>(LayerType::Movie) == CONFIG_LAYER_MOVIE);
static_assert(static_cast<int>(LayerType::CurrentRun) == CONFIG_LAYER_CURRENT_RUN);
static_assert(static_cast<int>(LayerType::Meta) == CONFIG_LAYER_META);
static_assert(static_cast<int>(System::Main) == CONFIG_SYSTEM_MAIN);
static_assert(static_cast<int>(System::SYSCONF) == CONFIG_SYSTEM_SYSCONF);
static_assert(static_cast<int>(System::GCPad) == CONFIG_SYSTEM_GCPAD);
static_assert(static_cast<int>(System::WiiPad) == CONFIG_SYSTEM_WIIPAD);
static_assert(static_cast<int>(System::GCKeyboard) == CONFIG_SYSTEM_GCKEYBOARD);
static_assert(static_cast<int>(System::GFX) == CONFIG_SYSTEM_GFX);
static_assert(static_cast<int>(System::Logger) == CONFIG_SYSTEM_LOGGER);
static_assert(static_cast<int>(System::Session) == CONFIG_SYSTEM_SESSION);
static_assert(static_cast<int>(System::GameSettingsOnly) == CONFIG_SYSTEM_GAME_SETTINGS_ONLY);
static_assert(static_cast<int>(System::Achievements) == CONFIG_SYSTEM_ACHIEVEMENTS);
static_assert(static_cast<int>(System::Achievements) + 1 == CONFIG_SYSTEM_COUNT);
}  // namespace Config
