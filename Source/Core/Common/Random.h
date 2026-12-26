/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_RANDOM_H
#define COMMON_RANDOM_H

#include <retro_common_api.h>
#include <stddef.h>

RETRO_BEGIN_DECLS

/* Fills buffer with random bytes using a cryptographically secure pseudo-random number
 * generator. */
void common_random_generate(void *buffer, size_t size);

RETRO_END_DECLS

#endif
