/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_BOOT_PARAMETERS_H
#define CORE_BOOT_PARAMETERS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/PathList.h"
#include "Core/Boot/Executable.h"
#include "DiscIO/VolumeC.h"

RETRO_BEGIN_DECLS

/* What to boot */

typedef enum boot_kind
{
   BOOT_DISC = 0,
   BOOT_IPL, /* the IPL, with the disc inserted ("skip IPL" disabled) */
   BOOT_EXECUTABLE,
   BOOT_WAD,
   BOOT_NAND_TITLE,
   BOOT_DFF
} boot_kind_t;

typedef struct boot_parameters
{
   boot_kind_t kind;
   char *path;            /* owned; the file, NULL for a NAND title */
   disc_volume_t *volume; /* owned; the disc or the WAD */
   path_list_t auto_disc_change_paths;
   executable_t executable;
   uint64_t title_id; /* the NAND title's */
} boot_parameters_t;

/* Freed with boot_parameters_free; NULL when the file is not recognized. The first path is booted,
 * and the paths are moved out of the list when there are more for disc changes. */
boot_parameters_t *boot_parameters_new(path_list_t *paths);
boot_parameters_t *boot_parameters_new_nand_title(uint64_t title_id);
/* NULL is let be */
void boot_parameters_free(boot_parameters_t *boot);

/* Fills paths with the existing files an M3U file lists, left empty when one is missing or there
 * are none. */
void boot_read_m3u(const char *m3u_path, const char *folder_path, path_list_t *paths);

/* Tells the settings (core_game_set) what runs, and gives the region, for the title of a disc, of
 * a WAD or of the NAND (Boot.cpp); false when a title cannot be booted */
void boot_set_running_disc(const disc_volume_t *disc);
/* As the game in the partition at that offset */
void boot_set_running_partition(const disc_volume_t *disc, uint64_t partition);
/* The same for what ES starts, whose TMD that is */
struct es_blob;
void boot_set_running_title(const struct es_blob *tmd, disc_platform_t platform);
bool boot_set_running_wad(const disc_volume_t *wad, disc_region_t *region);
bool boot_set_running_nand_title(uint64_t title_id, disc_region_t *region);

RETRO_END_DECLS

#endif
