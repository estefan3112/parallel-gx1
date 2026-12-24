/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_WC24_PATCHES_H
#define CORE_WC24_PATCHES_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The domains that a WiiConnect24 channel's INI file has other ones for */

/* Those of the title that runs, which only channels have */
void wc24_patches_reload(void);

/* What replaces the domain, lent until a reload; NULL when nothing does. is_kd is for the KD's
 * downloads, and else for the channel's own requests. */
const char *wc24_patch_domain(const char *domain, size_t length, bool is_kd);

/* Data a channel sends, in which its domain is in an HTTP request's Host header: with that
 * replaced, which the caller frees, or NULL when nothing replaces it */
char *wc24_patch_payload(const char *payload, size_t size, size_t *patched_size);

RETRO_END_DECLS

#endif
