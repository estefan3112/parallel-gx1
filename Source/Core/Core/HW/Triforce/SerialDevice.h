/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_SERIAL_DEVICE_H
#define CORE_HW_TRIFORCE_SERIAL_DEVICE_H

/* What is on the serial ports of the Triforce's baseboard: a stream of bytes to a device and one
 * from it. Each kind starts with this, and is updated, saved and freed by its kind. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

#define TRI_LOG_AMBB(level) level, COMMON_LOG_SERIALINTERFACE_AMBB, __FILE__, __LINE__
#define TRI_LOG_CARD(level) level, COMMON_LOG_SERIALINTERFACE_CARD, __FILE__, __LINE__
#define TRI_LOG_JVSIO(level) level, COMMON_LOG_SERIALINTERFACE_JVSIO, __FILE__, __LINE__
/* For the user, though nothing is drawn over the game */
#define TRI_LOG_USER COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__
/* Compiled out of a release build */
#define TRI_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

/* The bytes that wait are together, from start to end. There is room for the longest request there
 * is, an IC card reader's of a 16-bit size, with more than a command of the baseboard's after it;
 * the pages past what is used are never touched. */
#define TRI_QUEUE_SIZE 0x10200u

typedef struct tri_queue
{
   u32 start;
   u32 end;
   u8 bytes[TRI_QUEUE_SIZE];
} tri_queue_t;

u32 tri_queue_count(const tri_queue_t *queue);
/* The bytes that wait, lent until the next write */
const u8 *tri_queue_bytes(const tri_queue_t *queue);
/* All of data, or none of it where there is no room */
void tri_queue_write(tri_queue_t *queue, const void *data, u32 size);
void tri_queue_write_byte(tri_queue_t *queue, u8 value);
/* Of the ones that wait */
void tri_queue_consume(tri_queue_t *queue, u32 count);
void tri_queue_take(tri_queue_t *queue, u8 *out, u32 count);

typedef enum tri_serial_kind
{
   TRI_SERIAL_JVS_IO_BOARD,
   TRI_SERIAL_F_ZERO_WHEEL,
   TRI_SERIAL_MARIO_KART_WHEEL,
   TRI_SERIAL_IC_CARD_READER,
   TRI_SERIAL_DECK_READER,
   TRI_SERIAL_TOUCHSCREEN,
   TRI_SERIAL_MAG_CARD_READER_BR,
   TRI_SERIAL_MAG_CARD_READER_LR
} tri_serial_kind_t;

typedef struct tri_serial
{
   tri_serial_kind_t kind;
   tri_queue_t rx; /* from the baseboard */
   tri_queue_t tx; /* to it */
} tri_serial_t;

/* What came is handled */
void tri_serial_update(tri_serial_t *device);
void tri_serial_do_state(tri_serial_t *device, struct pointer_wrap *p);
/* NULL is let be */
void tri_serial_free(tri_serial_t *device);

/* The state of the two streams, for the kinds that save them */
void tri_serial_do_queues(tri_serial_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
