/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/Widescreen.h"

#include <string.h>

#include "Common/Config/Config.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/SystemC.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"

static struct
{
   bool active;
   bool game_widescreen;
   /* what the heuristic found in the last frame it looked at */
   bool found_anamorphic;
   bool was_orthographically_anamorphic;
   event_hook_t frame_end_hook;
   event_hook_t config_hook;
} s_widescreen;

/* Whether a setting decides that the game is widescreen, or that it is not, and what it decides */
static bool widescreen_override(bool *game_widescreen)
{
   const aspect_mode_t suggested = g_ActiveConfig.suggested_aspect_mode;
   const aspect_mode_t aspect = g_ActiveConfig.aspect_mode;

   /* the user's aspect ratio, when it is 4:3 or 16:9 and the widescreen hack is off */
   if (!g_ActiveConfig.bWidescreenHack
         && (aspect == ASPECT_MODE_FORCE_STANDARD || aspect == ASPECT_MODE_FORCE_WIDE))
   {
      *game_widescreen = aspect == ASPECT_MODE_FORCE_WIDE;
      return true;
   }

   /* the game's (GameINI), before the console's */
   if (suggested == ASPECT_MODE_FORCE_STANDARD || suggested == ASPECT_MODE_FORCE_WIDE)
   {
      *game_widescreen = suggested == ASPECT_MODE_FORCE_WIDE;
      return true;
   }

   if (core_system_is_wii())
   {
      *game_widescreen = config_get_bool(&SYSCONF_WIDESCREEN);
      return true;
   }
   return false;
}

static bool looks_normal(const struct projection_counts *counts)
{
   return counts->normal_vertices
         > counts->anamorphic_vertices * g_ActiveConfig.widescreen_heuristic_transition_threshold;
}

static bool looks_anamorphic(const struct projection_counts *counts)
{
   return counts->anamorphic_vertices
         > counts->normal_vertices * g_ActiveConfig.widescreen_heuristic_transition_threshold;
}

/* After a frame: whether the game is in 16:9 anamorphic widescreen, by what it drew. Cheats that
 * change the aspect ratio to natively unsupported ones won't be recognized here. */
static void widescreen_on_frame_end(void *user, void *data)
{
   const bool was_orthographically_anamorphic = s_widescreen.was_orthographically_anamorphic;
   const aspect_mode_t aspect = g_ActiveConfig.aspect_mode;
   struct flush_statistics statistics;
   bool game_widescreen = false;
   bool decided;
   (void)user;
   (void)data;

   vertex_manager_take_statistics(&statistics);
   s_widescreen.found_anamorphic = false;
   s_widescreen.was_orthographically_anamorphic = false;

   /* A GameINI that has an aspect ratio decides alone, and nothing has changed about that */
   if (g_ActiveConfig.suggested_aspect_mode != ASPECT_MODE_AUTO)
      return;

   decided = widescreen_override(&game_widescreen);

   /* A game in 4:3 probably won't switch to anamorphic, and the other way round: it takes a good
    * part of what is drawn to change. */
   if (g_ActiveConfig.bWidescreenHack
         || (aspect != ASPECT_MODE_FORCE_STANDARD && aspect != ASPECT_MODE_FORCE_WIDE))
   {
      const bool ortho_anamorphic = looks_anamorphic(&statistics.orthographic);
      const bool perspective_normal = looks_normal(&statistics.perspective);
      if (looks_anamorphic(&statistics.perspective) || ortho_anamorphic)
      {
         /* If either kind of projection looks anamorphic, it's a safe bet */
         game_widescreen = true;
         decided = true;
         s_widescreen.found_anamorphic = true;
      }
      else if (perspective_normal
            || (was_orthographically_anamorphic && looks_normal(&statistics.orthographic)))
      {
         /* Many widescreen games (or AR/GeckoCodes) use anamorphic perspective projections with
          * NON-anamorphic orthographic projections. This can cause incorrect changes to 4:3 when
          * perspective projections are temporarily not shown. e.g. Animal Crossing's inventory
          * menu. Unless the game was orthographically anamorphic, orthographic projections alone
          * don't change it from 16:9 to 4:3. */
         game_widescreen = false;
         decided = true;
      }
      s_widescreen.was_orthographically_anamorphic = ortho_anamorphic;
   }

   if (decided)
      s_widescreen.game_widescreen = game_widescreen;
}

static void widescreen_on_config_changed(void *user, void *bits)
{
   bool game_widescreen;
   (void)user;
   if (!(*(const u32 *)bits & CONFIG_CHANGE_BIT_ASPECT_RATIO))
      return;
   /* Where no setting decides it, what the heuristic found last does, if it ran */
   if (widescreen_override(&game_widescreen))
      s_widescreen.game_widescreen = game_widescreen;
   else
      s_widescreen.game_widescreen = s_widescreen.found_anamorphic;
}

void widescreen_init(void)
{
   video_events_t *const events = video_events_get();
   const aspect_mode_t suggested = g_ActiveConfig.suggested_aspect_mode;
   bool game_widescreen;

   memset(&s_widescreen, 0, sizeof(s_widescreen));
   s_widescreen.active = true;
   if (widescreen_override(&game_widescreen))
      s_widescreen.game_widescreen = game_widescreen;

   if (suggested != ASPECT_MODE_AUTO && suggested != ASPECT_MODE_FORCE_STANDARD
         && suggested != ASPECT_MODE_FORCE_WIDE)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Invalid suggested aspect ratio mode: only Auto, 4:3 and 16:9 are supported");

   event_hook_register(&s_widescreen.config_hook, &events->config_changed_event,
         widescreen_on_config_changed, NULL);
   /* a Wii has a setting, and the vertex manager counts nothing for it */
   if (!core_system_is_wii())
      event_hook_register(&s_widescreen.frame_end_hook, &events->after_frame_event,
            widescreen_on_frame_end, NULL);
}

void widescreen_free(void)
{
   if (!s_widescreen.active)
      return;
   event_hook_remove(&s_widescreen.config_hook);
   event_hook_remove(&s_widescreen.frame_end_hook);
   s_widescreen.active = false;
}

bool widescreen_active(void)
{
   return s_widescreen.active;
}

bool widescreen_is_game_widescreen(void)
{
   return s_widescreen.game_widescreen;
}

void widescreen_do_state(struct pointer_wrap *p)
{
   bool game_widescreen;
   pointer_wrap_do_bool(p, &s_widescreen.game_widescreen);
   if (!pointer_wrap_is_read(p))
      return;

   s_widescreen.found_anamorphic = false;
   s_widescreen.was_orthographically_anamorphic = false;
   /* A setting that overrides the flag overrides the state's too: no heuristic runs to correct
    * it. */
   if (widescreen_override(&game_widescreen))
      s_widescreen.game_widescreen = game_widescreen;
}
