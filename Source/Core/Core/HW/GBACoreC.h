/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GBA_CORE_C_H
#define CORE_HW_GBA_CORE_C_H

/* An emulated GBA (GBACore.h), for C */

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

#ifdef __cplusplus
namespace HW::GBA
{
class Core;
}
typedef HW::GBA::Core gba_core_t;
#else
typedef struct gba_core gba_core_t;
#endif

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* It runs from there on. Times are the console's ticks. */
gba_core_t *gba_core_new(core_system_t *system, int device_number, u64 ticks);
void gba_core_free(gba_core_t *core);
void gba_core_reset(gba_core_t *core);
void gba_core_do_state(gba_core_t *core, struct pointer_wrap *p);

/* It runs up to that time with these keys held, on its own thread */
void gba_core_sync(gba_core_t *core, u64 ticks, u16 keys);
/* The same, and is sent the command in buffer, and up to 5 bytes with it, at that time */
void gba_core_send_command(gba_core_t *core, u64 ticks, int transfer_time, const u8 *buffer,
      u16 keys);
/* The response, waited for, of at most 5 bytes; how many they are */
int gba_core_get_response(gba_core_t *core, u8 *buffer);

RETRO_END_DECLS

#endif
