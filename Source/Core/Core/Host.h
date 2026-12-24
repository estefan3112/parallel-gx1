/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HOST_H
#define CORE_HOST_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What the core tells the host about. They begin at 10 in case there are already messages with
 * wParam = 0, 1, 2 and so on. */
enum host_message_id
{
   HOST_MESSAGE_WM_USER_STOP = 10,
   HOST_MESSAGE_WM_USER_JOB_DISPATCH
};

/* The hooks the host, here the libretro core, gives the emulator */

/* The user's preferred locales, best first, and how many there are */
const char *const *host_get_preferred_locales(size_t *count);
bool host_ui_blocks_controller_state(void);
bool host_renderer_has_focus(void);
bool host_renderer_has_full_focus(void);
bool host_tas_input_has_focus(void);
void host_message(int id);
void host_request_render_window_size(int width, int height);
void host_title_changed(void);

RETRO_END_DECLS

#endif
