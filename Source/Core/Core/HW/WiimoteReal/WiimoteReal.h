/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEREAL_WIIMOTEREAL_H
#define CORE_HW_WIIMOTEREAL_WIIMOTEREAL_H

/* The real Wii Remotes: a thread looks for them, and another, the manager, puts them in the slots
 * that are to have one, or in a pool for a while */

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct hid_source;

/* Starts the scanner the first time, and has it scan as the settings say */
void wiimote_real_init(void);
/* A game was shut down */
void wiimote_real_stop(void);
/* The core exits */
void wiimote_real_shutdown(void);

/* Has the scanner look for new remotes once, where it does not all the time */
void wiimote_real_scan_once(void);
/* Asks for the remotes' devices, which the manager makes on its own thread */
void wiimote_real_populate_devices(void);

/* The CPU thread: the one in the slot, NULL for none */
struct hid_source *wiimote_real_hid_source(unsigned index);
/* What is to be in the slot changed (Wiimote.h) */
void wiimote_real_source_changed(unsigned index);

RETRO_END_DECLS

#endif
