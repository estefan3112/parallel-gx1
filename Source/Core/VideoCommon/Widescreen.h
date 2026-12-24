// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"

struct pointer_wrap;

// This class is responsible for tracking the game's aspect ratio.
// This exclusively supports 4:3 or 16:9 detection by default.
class WidescreenManager
{
public:
  WidescreenManager();
  ~WidescreenManager();
  WidescreenManager(const WidescreenManager&) = delete;
  WidescreenManager& operator=(const WidescreenManager&) = delete;

  // Just a helper to tell whether the game seems to be running in widescreen,
  // or if it's being forced to.
  bool IsGameWidescreen() const { return m_is_game_widescreen; }

  void DoState(struct pointer_wrap* p);

private:
  enum class HeuristicState
  {
    Inactive,
    Active_NotFound,
    Active_Found_Normal,
    Active_Found_Anamorphic,
  };

  // Returns whether the widescreen state wants to change, and its target value
  // Whether a setting decides the game is widescreen, writing what it decides.
  bool GetWidescreenOverride(bool* is_game_widescreen) const;
  void UpdateWidescreenHeuristic();

  bool m_is_game_widescreen = false;
  bool m_was_orthographically_anamorphic = false;
  HeuristicState m_heuristic_state = HeuristicState::Inactive;

  event_hook_t m_update_widescreen = {};
  event_hook_t m_config_changed = {};
};

extern WidescreenManager* g_widescreen;
