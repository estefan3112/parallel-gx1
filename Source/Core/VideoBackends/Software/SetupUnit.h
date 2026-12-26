/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_SETUP_UNIT_H
#define VIDEOBACKENDS_SOFTWARE_SETUP_UNIT_H

#include "Common/CommonTypes.h"
#include "VideoBackends/Software/SWVertex.h"

/* Puts vertices together to primitives, each clipped and drawn with its last one */
struct sw_setup
{
   u32 primitive; /* IndexGenerator.h */
   int count;
   struct sw_vertex storage[3];
   struct sw_vertex *vertices[3];
   struct sw_vertex *next;
};

void sw_setup_init(struct sw_setup *setup, u32 primitive);
/* Where the next vertex goes, zeroed; lent */
struct sw_vertex *sw_setup_next_vertex(struct sw_setup *setup);
/* It is there */
void sw_setup_vertex_done(struct sw_setup *setup);

#endif
