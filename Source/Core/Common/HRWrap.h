/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_HRWRAP_H
#define COMMON_HRWRAP_H

#include <retro_common_api.h>
#include <windows.h>

RETRO_BEGIN_DECLS

/* An HRESULT as text, "message (0x........)", returned whole: callers keep the struct in a
 * local. */
typedef struct common_hresult_text
{
   char text[384];
} common_hresult_text_t;

common_hresult_text_t common_hr_text(HRESULT hr);

RETRO_END_DECLS

#endif
