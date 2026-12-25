/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEREAL_WIIMOTEREALC_H
#define CORE_HW_WIIMOTEREAL_WIIMOTEREALC_H

/* The real Wii Remotes (WiimoteReal.h), for C */

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct hid_source;

/* Starts the scanner the first time, and has it scan as the settings say */
void wiimote_real_init(void);
/* A game was shut down */
void wiimote_real_stop(void);
/* The core exits */
void wiimote_real_shutdown(void);
void wiimote_real_pause(void);
void wiimote_real_resume(void);

/* Asks the scanner for the remotes' devices, on its own thread */
void wiimote_real_populate_devices(void);

/* The CPU thread: the one in the slot, NULL for none */
struct hid_source *wiimote_real_hid_source(unsigned index);
/* What is to be in the slot changed (Wiimote.h) */
void wiimote_real_source_changed(unsigned index);

RETRO_END_DECLS

#endif
