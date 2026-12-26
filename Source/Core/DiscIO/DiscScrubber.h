/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_DISC_SCRUBBER_H
#define DISCIO_DISC_SCRUBBER_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct disc_volume;

/* Finds the padding of a disc, pseudorandom data that nothing on the disc refers to.
 * Note: the technique is inspired by Wiiscrubber, but much simpler - intentionally :) */

#define DISC_CLUSTER_SIZE 0x8000

/* For each cluster of the disc a byte: 1 when it only has padding, 0 when it is used. For the
 * caller to free; NULL when the disc's file systems cannot be read. */
u8 *disc_scrub(const struct disc_volume *volume);

RETRO_END_DECLS

#endif
