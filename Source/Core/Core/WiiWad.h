/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_WII_WAD_H
#define CORE_WII_WAD_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/ES/EsCore.h"
#include "DiscIO/VolumeC.h"

RETRO_BEGIN_DECLS

/* Puts the title in a WAD on the NAND, unless it is there. A temporary one makes room for the next
 * temporary one, as the system menu has it for those on an SD card. */
bool wii_wad_install(es_core_t *es, const disc_volume_t *wad, bool temporary);

RETRO_END_DECLS

#endif
