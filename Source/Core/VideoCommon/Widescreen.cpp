// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/Widescreen.h"

#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/System.h"

#include "VideoCommon/VertexManagerBase.h"

WidescreenManager* g_widescreen = nullptr;

WidescreenManager::WidescreenManager()
{
  bool is_game_widescreen;
  if (GetWidescreenOverride(&is_game_widescreen))
    m_is_game_widescreen = is_game_widescreen;

  // Throw a warning as unsupported aspect ratio modes have no specific behavior to them
  const bool is_valid_suggested_aspect_mode =
      g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_AUTO ||
      g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_FORCE_STANDARD ||
      g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_FORCE_WIDE;
  if (!is_valid_suggested_aspect_mode)
  {
    WARN_LOG(VIDEO, "Invalid suggested aspect ratio mode: only Auto, 4:3 and 16:9 are supported");
  }

  auto& system = Core::System::GetInstance();
  video_events_t& video_events = system.GetVideoEvents();

  event_hook_register(
      &m_config_changed, &video_events.config_changed_event,
      [](void* user, void* bits) {
        WidescreenManager* const self = static_cast<WidescreenManager*>(user);
        if (*static_cast<const u32*>(bits) & (CONFIG_CHANGE_BIT_ASPECT_RATIO))
        {
          // If the widescreen flag isn't being overridden by any settings,
          // reset it to default if heuristic aren't running or to the last
          // heuristic value if they were running.
          bool overridden_widescreen;
          if (self->GetWidescreenOverride(&overridden_widescreen))
            self->m_is_game_widescreen = overridden_widescreen;
          else
            self->m_is_game_widescreen =
                (self->m_heuristic_state == HeuristicState::Active_Found_Anamorphic);
        }
      },
      this);

  // VertexManager doesn't maintain statistics in Wii mode.
  if (!system.IsWii())
  {
    event_hook_register(
        &m_update_widescreen, &video_events.after_frame_event,
        [](void* user, void*) {
          static_cast<WidescreenManager*>(user)->UpdateWidescreenHeuristic();
        },
        this);
  }
}

WidescreenManager::~WidescreenManager()
{
  event_hook_remove(&m_config_changed);
  event_hook_remove(&m_update_widescreen);
}

bool WidescreenManager::GetWidescreenOverride(bool* is_game_widescreen) const
{
  bool overridden = false;

  auto& system = Core::System::GetInstance();
  if (system.IsWii())
  {
    *is_game_widescreen = config_get_bool(&SYSCONF_WIDESCREEN);
    overridden = true;
  }

  // suggested_aspect_mode overrides SYSCONF_WIDESCREEN
  if (g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_FORCE_STANDARD ||
      g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_FORCE_WIDE)
  {
    *is_game_widescreen = g_ActiveConfig.suggested_aspect_mode == ASPECT_MODE_FORCE_WIDE;
    overridden = true;
  }

  // If widescreen hack is disabled override game's AR if UI is set to 4:3 or 16:9.
  if (!g_ActiveConfig.bWidescreenHack)
  {
    const auto aspect_mode = g_ActiveConfig.aspect_mode;
    if (aspect_mode == ASPECT_MODE_FORCE_STANDARD || aspect_mode == ASPECT_MODE_FORCE_WIDE)
    {
      *is_game_widescreen = aspect_mode == ASPECT_MODE_FORCE_WIDE;
      overridden = true;
    }
  }

  return overridden;
}

// Heuristic to detect if a GameCube game is in 16:9 anamorphic widescreen mode.
// Cheats that change the game aspect ratio to natively unsupported ones won't be recognized here.
void WidescreenManager::UpdateWidescreenHeuristic()
{
  // Reset to baseline state before the update
  const auto flush_statistics = g_vertex_manager->ResetFlushAspectRatioCount();
  const bool was_orthographically_anamorphic = m_was_orthographically_anamorphic;
  m_heuristic_state = HeuristicState::Inactive;
  m_was_orthographically_anamorphic = false;

  // If suggested_aspect_mode (GameINI) is configured don't use heuristic.
  // We also don't need to check "GetWidescreenOverride()" in this case as
  // nothing would have changed there.
  if (g_ActiveConfig.suggested_aspect_mode != ASPECT_MODE_AUTO)
    return;

  bool is_game_widescreen = false;
  bool has_widescreen = GetWidescreenOverride(&is_game_widescreen);

  // If widescreen hack isn't active and aspect_mode (UI) is 4:3 or 16:9 don't use heuristic.
  if (g_ActiveConfig.bWidescreenHack || (g_ActiveConfig.aspect_mode != ASPECT_MODE_FORCE_STANDARD &&
                                         g_ActiveConfig.aspect_mode != ASPECT_MODE_FORCE_WIDE))
  {
    // Modify the threshold based on which aspect ratio we're already using:
    // If the game's in 4:3, it probably won't switch to anamorphic, and vice-versa.
    const u32 transition_threshold = g_ActiveConfig.widescreen_heuristic_transition_threshold;

    const auto looks_normal = [transition_threshold](auto& counts) {
      return counts.normal_vertex_count > counts.anamorphic_vertex_count * transition_threshold;
    };
    const auto looks_anamorphic = [transition_threshold](auto& counts) {
      return counts.anamorphic_vertex_count > counts.normal_vertex_count * transition_threshold;
    };

    const auto& persp = flush_statistics.perspective;
    const auto& ortho = flush_statistics.orthographic;

    const auto ortho_looks_anamorphic = looks_anamorphic(ortho);
    const auto persp_looks_normal = looks_normal(persp);

    if (looks_anamorphic(persp) || ortho_looks_anamorphic)
    {
      // If either perspective or orthographic projections look anamorphic, it's a safe bet.
      is_game_widescreen = true;
      has_widescreen = true;
      m_heuristic_state = HeuristicState::Active_Found_Anamorphic;
    }
    else if (persp_looks_normal || looks_normal(ortho))
    {
      // Many widescreen games (or AR/GeckoCodes) use anamorphic perspective projections
      // with NON-anamorphic orthographic projections.
      // This can cause incorrect changes to 4:3 when perspective projections are temporarily not
      // shown. e.g. Animal Crossing's inventory menu.
      // Unless we were in a situation which was orthographically anamorphic
      // we won't consider orthographic data for changes from 16:9 to 4:3.
      if (persp_looks_normal || was_orthographically_anamorphic)
      {
        is_game_widescreen = false;
        has_widescreen = true;
      }
      m_heuristic_state = HeuristicState::Active_Found_Normal;
    }
    else
    {
      m_heuristic_state = HeuristicState::Active_NotFound;
    }

    m_was_orthographically_anamorphic = ortho_looks_anamorphic;
  }

  if (has_widescreen)
    m_is_game_widescreen = is_game_widescreen;
}

void WidescreenManager::DoState(pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &m_is_game_widescreen);

  if (pointer_wrap_is_read(p))
  {
    bool overridden_widescreen;

    m_was_orthographically_anamorphic = false;
    m_heuristic_state = HeuristicState::Inactive;
    // A setting that overrides the flag overrides the state's too: no heuristic runs to
    // correct it.
    if (GetWidescreenOverride(&overridden_widescreen))
      m_is_game_widescreen = overridden_widescreen;
  }
}
