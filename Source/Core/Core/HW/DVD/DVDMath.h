/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_DVD_MATH_H
#define CORE_HW_DVD_DVD_MATH_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* How long a disc drive takes, in seconds */

/* To move the read head from one offset to another, plus the time to read one ECC block
 * immediately afterwards */
double dvd_seek_time(u64 offset_from, u64 offset_to);
/* For the disc to spin to the angle where the read head is over the given offset, starting from
 * the given time in seconds */
double dvd_rotational_latency(u64 offset, double time, bool wii_disc);
/* To read an amount of data, without such things as seek times. This is the streaming rate of the
 * drive and varies between ~3-8MiB/s for Wii discs. Note that there is technically a DMA delay on
 * top of this, but we model that as part of this read time. */
double dvd_raw_read_time(u64 offset, u64 length, bool wii_disc);

RETRO_END_DECLS

#endif
