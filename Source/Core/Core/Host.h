/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HOST_H
#define CORE_HOST_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The hooks the host, here the libretro core, gives the emulator */

/* The user's preferred locales, best first, and how many there are */
const char *const *host_get_preferred_locales(size_t *count);
bool host_ui_blocks_controller_state(void);
bool host_renderer_has_focus(void);
bool host_renderer_has_full_focus(void);
bool host_tas_input_has_focus(void);
/* The game is over: the frontend is asked to close it. Any thread. */
void host_stop(void);
void host_request_render_window_size(int width, int height);
void host_title_changed(void);

RETRO_END_DECLS

#endif
