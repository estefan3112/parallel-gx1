/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTE_H
#define CORE_HW_WIIMOTE_H

/* The slots of the Wii Remotes and the Balance Board: what is in each, an emulated one or a real
 * one, and the emulated ones' controls */

#include <retro_common_api.h>

#include "Core/Config/WiimoteSettings.h"

RETRO_BEGIN_DECLS

struct input_config;

enum
{
   WIIMOTE_CHAN_0 = 0,
   WIIMOTE_CHAN_1,
   WIIMOTE_CHAN_2,
   WIIMOTE_CHAN_3,
   WIIMOTE_BALANCE_BOARD,
   MAX_WIIMOTES = WIIMOTE_BALANCE_BOARD,
   MAX_BBMOTES  = 5
};

#define WIIMOTE_INI_NAME "WiimoteNew"

/* A remote sends a report every 5 ms or so */
#define WIIMOTE_UPDATE_FREQ 200

/* The frontend's thread. The emulated remotes are made the first time and kept until shutdown. */
void wiimotes_init(void);
void wiimotes_shutdown(void);
/* The emulated ones as if just switched on */
void wiimotes_reset(void);

/* The emulated ones' controls */
struct input_config *wiimotes_config(void);
void wiimotes_load_config(void);
void wiimotes_generate_textures(void);

/* What is in a slot; any thread */
wiimote_source_t wiimote_source(unsigned index);
void wiimote_set_source(unsigned index, wiimote_source_t source);
/* The CPU thread: connects the emulated Bluetooth's remote to what is in the slot */
void wiimote_update_source(unsigned index);

RETRO_END_DECLS

#endif
