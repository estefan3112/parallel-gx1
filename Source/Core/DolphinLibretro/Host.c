/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Host.h"

#include "Common/Logging/LogC.h"

const char *const *host_get_preferred_locales(size_t *count)
{
   *count = 0;
   return NULL;
}

bool host_tas_input_has_focus(void)
{
   return false;
}

void host_message(int id)
{
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_COMMON, __FILE__, __LINE__, "message id: %d\n", id);
}

void host_request_render_window_size(int width, int height)
{
   (void)width;
   (void)height;
}

/* called on input poll */
bool host_renderer_has_focus(void)
{
   return true;
}

bool host_renderer_has_full_focus(void)
{
   return true;
}

void host_title_changed(void)
{
}

bool host_ui_blocks_controller_state(void)
{
   return false;
}
