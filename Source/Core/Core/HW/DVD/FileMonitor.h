/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DVD_FILE_MONITOR_H
#define CORE_HW_DVD_FILE_MONITOR_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "DiscIO/VolumeC.h"

RETRO_BEGIN_DECLS

/* The last file of the disc that was logged as read; zeros when none was */
typedef struct file_monitor
{
   u64 partition;
   u64 file_offset;
} file_monitor_t;

/* Whether the files read are logged at all */
bool file_monitor_is_on(void);
/* Logs the file that is at offset, unless it is the one before still. It reads the disc's file
 * system, so nothing else may read the disc meanwhile. */
void file_monitor_log(file_monitor_t *monitor, const disc_volume_t *disc, u64 partition,
      u64 offset);

RETRO_END_DECLS

#endif
