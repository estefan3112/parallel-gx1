/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/SerialDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/PointerWrap.h"
#include "Core/HW/MagCard/MagneticCardReader.h"
#include "Core/HW/Triforce/DeckReader.h"
#include "Core/HW/Triforce/FZeroAX.h"
#include "Core/HW/Triforce/ICCardReader.h"
#include "Core/HW/Triforce/JVSIO.h"
#include "Core/HW/Triforce/MarioKartGP.h"
#include "Core/HW/Triforce/Touchscreen.h"

u32 tri_queue_count(const tri_queue_t *queue)
{
   return queue->end - queue->start;
}

const u8 *tri_queue_bytes(const tri_queue_t *queue)
{
   return queue->bytes + queue->start;
}

void tri_queue_write(tri_queue_t *queue, const void *data, u32 size)
{
   const u32 count = tri_queue_count(queue);
   if (size > TRI_QUEUE_SIZE - count)
   {
      common_log(TRI_LOG_AMBB(COMMON_LOG_LERROR), "No room for %u bytes after %u", size, count);
      return;
   }
   if (size > TRI_QUEUE_SIZE - queue->end)
   {
      /* What waits goes to the front */
      memmove(queue->bytes, queue->bytes + queue->start, count);
      queue->start = 0;
      queue->end   = count;
   }
   memcpy(queue->bytes + queue->end, data, size);
   queue->end += size;
}

void tri_queue_write_byte(tri_queue_t *queue, u8 value)
{
   tri_queue_write(queue, &value, 1);
}

void tri_queue_consume(tri_queue_t *queue, u32 count)
{
   queue->start += count;
   if (queue->start == queue->end)
      queue->start = queue->end = 0;
}

void tri_queue_take(tri_queue_t *queue, u8 *out, u32 count)
{
   memcpy(out, tri_queue_bytes(queue), count);
   tri_queue_consume(queue, count);
}

/* The count, then the bytes */
static void tri_queue_do_state(tri_queue_t *queue, struct pointer_wrap *p)
{
   u32 count = tri_queue_count(queue);
   POINTER_WRAP_DO(p, count);
   if (pointer_wrap_is_read(p))
   {
      queue->start = queue->end = 0;
      if (count > TRI_QUEUE_SIZE)
      {
         p->mode = POINTER_WRAP_MEASURE;
         return;
      }
      queue->end = count;
   }
   pointer_wrap_do(p, queue->bytes + queue->start, count);
}

void tri_serial_do_queues(tri_serial_t *device, struct pointer_wrap *p)
{
   tri_queue_do_state(&device->rx, p);
   tri_queue_do_state(&device->tx, p);
}

void tri_serial_update(tri_serial_t *device)
{
   switch (device->kind)
   {
      case TRI_SERIAL_JVS_IO_BOARD:
         jvs_io_board_update((jvs_io_board_t*)device);
         break;
      case TRI_SERIAL_F_ZERO_WHEEL:
         f_zero_wheel_update((f_zero_wheel_t*)device);
         break;
      case TRI_SERIAL_MARIO_KART_WHEEL:
         mario_kart_wheel_update((mario_kart_wheel_t*)device);
         break;
      case TRI_SERIAL_IC_CARD_READER:
         ic_card_reader_update((ic_card_reader_t*)device);
         break;
      case TRI_SERIAL_DECK_READER:
         deck_reader_update((deck_reader_t*)device);
         break;
      case TRI_SERIAL_TOUCHSCREEN:
         touchscreen_update(device);
         break;
      case TRI_SERIAL_MAG_CARD_READER_BR:
      case TRI_SERIAL_MAG_CARD_READER_LR:
         mag_card_reader_update((mag_card_reader_t*)device);
         break;
   }
}

void tri_serial_do_state(tri_serial_t *device, struct pointer_wrap *p)
{
   switch (device->kind)
   {
      case TRI_SERIAL_JVS_IO_BOARD:
         jvs_io_board_do_state((jvs_io_board_t*)device, p);
         break;
      case TRI_SERIAL_F_ZERO_WHEEL:
         f_zero_wheel_do_state((f_zero_wheel_t*)device, p);
         break;
      case TRI_SERIAL_MARIO_KART_WHEEL:
         mario_kart_wheel_do_state((mario_kart_wheel_t*)device, p);
         break;
      case TRI_SERIAL_IC_CARD_READER:
         ic_card_reader_do_state((ic_card_reader_t*)device, p);
         break;
      case TRI_SERIAL_DECK_READER:
         deck_reader_do_state((deck_reader_t*)device, p);
         break;
      case TRI_SERIAL_TOUCHSCREEN:
         tri_serial_do_queues(device, p);
         break;
      case TRI_SERIAL_MAG_CARD_READER_BR:
      case TRI_SERIAL_MAG_CARD_READER_LR:
         mag_card_reader_do_state((mag_card_reader_t*)device, p);
         break;
   }
}

void tri_serial_free(tri_serial_t *device)
{
   if (!device)
      return;
   if (device->kind == TRI_SERIAL_DECK_READER)
      deck_reader_deinit((deck_reader_t*)device);
   else if (device->kind == TRI_SERIAL_MAG_CARD_READER_BR
         || device->kind == TRI_SERIAL_MAG_CARD_READER_LR)
      mag_card_reader_deinit((mag_card_reader_t*)device);
   free(device);
}
