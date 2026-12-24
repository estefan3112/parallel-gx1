/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/ICCardReader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FileUtil.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/ConfigManager.h"
#include "Core/HW/DVD/AMMediaboard.h"

/* We return a card session with our card index in the lower bits. */
#define IC_SESSION_BASE 0x2300

/* The serial number is located here. Games seem to expect it to be read-only. */
#define IC_SERIAL_OFFSET (4 * IC_PAGE_SIZE)
#define IC_USE_COUNT_OFFSET 0x28u

/* TODO: Maybe we're supposed to error for out-of-bound pages instead? */
#define IC_PAGE_MASK 0xff

/* A reply's status.
 * TODO: I'm not so sure that this is really a device status. The values that Avalon seems to test
 * for seem very command-specific. It might be more like a command result code. There are 0x8000, no
 * card, 0x800e, unknown, and 0xffff, a bad card, too.
 * TODO: Figure out what's actually returned in these situations. */
#define IC_STATUS_OKAY 0x0000
#define IC_STATUS_ERROR 0x0080

enum
{
   IC_GET_STATUS         = 0x10,
   IC_SET_BAUDRATE       = 0x11,
   IC_FIELD_ON           = 0x14,
   IC_FIELD_OFF          = 0x15,
   IC_EJECT_CARD         = 0x16,
   IC_INSERT_CHECK       = 0x20,
   IC_ANTI_COLLISION     = 0x21,
   IC_SELECT_CARD        = 0x22,
   IC_READ_PAGE          = 0x24,
   IC_WRITE_PAGE         = 0x25,
   IC_DECREASE_USE_COUNT = 0x26,
   IC_HALT_CARD          = 0x27,
   IC_READ_USE_COUNT     = 0x33,
   IC_READ_PAGES         = 0x34,
   IC_WRITE_PAGES        = 0x35
};

/* Around a payload: a request has 0, the command and the size, a reply 0x10, the command, the size
 * with the status, and the status. Both end with an XOR of all before it. */
#define IC_REQUEST_HEADER_SIZE 4u
#define IC_REPLY_HEADER_SIZE 6u

/* The payload of a request, and of the reply to it, which is lent */
typedef struct ic_exchange
{
   u8 command;
   const u8 *payload;
   u32 payload_size;
   u16 status;
   const u8 *reply;
   u32 reply_size;
   u8 small_reply[8]; /* the least a reply has, where it is not of the card's own data */
} ic_exchange_t;

static u8 checksum_xor(const u8 *data, u32 size)
{
   u8 checksum = 0;
   u32 i;
   for (i = 0; i < size; i++)
      checksum ^= data[i];
   return checksum;
}

/* The cards and their files */

/* Into the reader's path */
static void card_path(ic_card_reader_t *reader, u32 index)
{
   /* Files for additional tags get naming like "slot1b.bin" */
   char tag[2];
   tag[0] = index > 0 ? (char)('a' + index) : '\0';
   tag[1] = '\0';
   snprintf(reader->path, sizeof(reader->path), "%stricard_%s_slot%u%s.bin",
         common_file_user_path(D_TRIUSER_IDX), core_game_enter()->id, reader->slot + 1u, tag);
   core_game_exit();
}

/* A range of a card's data to its file.
 * TODO: Maybe in the future we should write to disk after a delay. Games seem to write many chunks
 * when saving. */
static void flush_card(ic_card_reader_t *reader, u32 index, u32 offset, u32 size)
{
   RFILE *file;
   card_path(reader, index);
   /* made where it is not there, and otherwise kept: only the range is written */
   file = rfile_open(reader->path, "r+b");
   if (!file)
      file = rfile_open(reader->path, "w+b");
   if (!rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START)
         || !rfile_write(file, reader->cards[index].data + offset, size))
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Failed to write to: %s", reader->path);
   rfile_close(file);
}

static bool load_card(ic_card_reader_t *reader, u32 index)
{
   u8 *const data = reader->cards[index].data;
   u64 file_size;
   u32 size = IC_PAGE_SIZE * IC_PAGES;
   bool is_read;
   RFILE *file;

   card_path(reader, index);
   file = rfile_open(reader->path, "rb");
   if (!file)
      return false;
   file_size = rfile_size(file);
   if (file_size > size)
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "Unexpected size of %" PRIu64 " for file: %s",
            file_size, reader->path);
   else
      size = (u32)file_size;
   is_read = rfile_read(file, data, size);
   rfile_close(file);
   if (is_read)
      common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "Loaded %u bytes from file: %s", size,
            reader->path);
   else
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Failed to read from file: %s", reader->path);
   return is_read;
}

/* The serial number of a new card. This seems to be treated as a 16-digit BCD value.
 *
 * Avalon: 9571 264_ XXXX XXXX
 * Where _ is mod 10 of the sum of all the X digits.
 *
 * VirtuaStriker4: 9571 440_ XXXX XXXX
 * I think this might be generated from the SN physically printed on the card. The game code that
 * deals with this is very complicated. We're lucky that all zeros seems to work.
 *
 * Gekitou: 9571 765_ XXXX XXXX
 * How does the checksum work ? */
static void make_serial_number(u8 *serial)
{
   u32 sum = 0;
   int i;

   serial[0] = 0x95;
   serial[1] = 0x71;
   switch (am_mediaboard_game_type())
   {
      case AM_GAME_KEY_OF_AVALON:
         for (i = 4; i < 8; i++)
            sum += (serial[i] & 0x0f) + (serial[i] >> 4);
         serial[2] = 0x26;
         serial[3] = (u8)(0x40 | sum % 10);
         break;
      case AM_GAME_VIRTUA_STRIKER_4:
      case AM_GAME_VIRTUA_STRIKER_4_2006:
         serial[2] = 0x44;
         serial[3] = 0x00;
         break;
      case AM_GAME_GEKITOU_PRO_YAKYUU:
         serial[2] = 0x76;
         serial[3] = 0x50;
         break;
      default:
         break;
   }
}

/* That many cards are inserted, with nothing on them */
static void create_cards(ic_card_reader_t *reader, u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      ic_card_t *const card = &reader->cards[i];
      memset(card, 0, sizeof(*card));
      /* With the slot and the card's number just for uniqueness. */
      card->uid[2] = 0x54;
      card->uid[3] = 0x4d;
      card->uid[4] = 0x50;
      card->uid[6] = reader->slot;
      card->uid[7] = (u8)i;
   }
   reader->num_cards = count;
}

bool ic_card_reader_has_card(const ic_card_reader_t *reader)
{
   return reader->num_cards != 0;
}

bool ic_card_reader_is_ejecting(const ic_card_reader_t *reader)
{
   return reader->eject_timer > 60;
}

bool ic_card_reader_is_ready(const ic_card_reader_t *reader)
{
   return reader->num_cards == 0 && reader->eject_timer == 0;
}

void ic_card_reader_insert(ic_card_reader_t *reader)
{
   if (reader->num_cards != 0)
      return;
   common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "InsertCard");
   create_cards(reader, 1);
   if (!load_card(reader, 0))
   {
      u8 *const data = reader->cards[0].data;
      common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Creating new IC Card data.");
      make_serial_number(data + IC_SERIAL_OFFSET);
      /* The use count seems to be a big endian count down from 0xffff. */
      common_write_be16(data + IC_USE_COUNT_OFFSET, 0xffff);
      flush_card(reader, 0, IC_SERIAL_OFFSET, IC_PAGE_SIZE * 2);
   }
}

void ic_card_reader_eject(ic_card_reader_t *reader)
{
   if (reader->num_cards == 0)
      return;
   common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "EjectCard");
   reader->num_cards          = 0;
   reader->eject_timer        = 120;
   reader->insert_check_count = 0;
}

/* The commands. FYI: Many of the big-endian u16 parameters may just be u8 values. Avalon writes
 * single bytes, but at odd addresses, so u16 seems like the intention.
 *
 * TODO: Many of these should probably fail when the field is off. */

static bool has_payload(ic_exchange_t *exchange, u32 expected_size)
{
   if (exchange->payload_size < expected_size)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Undersized payload size %u for command: %02x",
            exchange->payload_size, (unsigned)exchange->command);
      exchange->status = IC_STATUS_ERROR;
      return false;
   }
   if (exchange->payload_size > expected_size)
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "Oversized payload size %u for command: %02x",
            exchange->payload_size, (unsigned)exchange->command);
   return true;
}

/* The card of the session that a payload starts with; NULL where there is none, which the status
 * then has. FYI: We don't verify that this session was actually created before using it. This is
 * fine, but I'm sure it's not really hardware accurate. */
static ic_card_t *session_card(ic_card_reader_t *reader, ic_exchange_t *exchange)
{
   const u16 session = common_read_be16(exchange->payload);
   const u32 index   = session & 0xffu;
   if ((session & 0xff00) == IC_SESSION_BASE && index < reader->num_cards)
      return &reader->cards[index];
   common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Unexpected card session: %04x",
         (unsigned)session);
   exchange->status = IC_STATUS_ERROR;
   return NULL;
}

static void log_data(const u8 *data, u32 size)
{
   const common_log_text_t text = common_hex_dump(data, size);
   common_log(TRI_LOG_CARD(COMMON_LOG_LDEBUG), "\n%s", text.str);
}

/* The reply is of the card's own bytes */
static void read_pages(ic_exchange_t *exchange, const ic_card_t *card, u32 page, u32 count)
{
   if (page + count > IC_PAGES)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING),
            "ReadData: Attempt to read beyond end of card.");
      exchange->status = IC_STATUS_ERROR;
      return;
   }
   exchange->reply      = card->data + page * IC_PAGE_SIZE;
   exchange->reply_size = count * IC_PAGE_SIZE;
   if (TRI_HAS_DEBUG)
      log_data(exchange->reply, exchange->reply_size);
}

static void write_pages(ic_card_reader_t *reader, ic_exchange_t *exchange, ic_card_t *card,
      u32 page, u32 count)
{
   const u32 offset = page * IC_PAGE_SIZE;
   const u32 size   = count * IC_PAGE_SIZE;

   if (offset < IC_SERIAL_OFFSET + IC_PAGE_SIZE && offset + size > IC_SERIAL_OFFSET)
   {
      /* Must return error. */
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "WriteData: Read-only page.");
      exchange->status = IC_STATUS_ERROR;
      return;
   }
   if (page + count > IC_PAGES)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING),
            "WriteData: Attempt to write beyond end of card.");
      exchange->status = IC_STATUS_ERROR;
      return;
   }
   memcpy(card->data + offset, exchange->payload + 6, size);
   if (TRI_HAS_DEBUG)
      log_data(card->data + offset, size);
   flush_card(reader, (u32)(card - reader->cards), offset, size);
}

static void decrease_use_count(ic_card_reader_t *reader, ic_exchange_t *exchange)
{
   /* Avalon seems to always sends 5 and 1. Guessing on the meaning and behavior. */
   const u32 offset      = (common_read_be16(exchange->payload + 2) & IC_PAGE_MASK) * IC_PAGE_SIZE;
   const u16 amount      = common_read_be16(exchange->payload + 4);
   ic_card_t *const card = session_card(reader, exchange);
   u16 old_count, new_count;
   if (!card)
      return;

   /* We're not sure how the real hardware functions when decreasing below 0.
    * We'll clamp it to 0 for now. */
   old_count = common_read_be16(card->data + offset);
   new_count = old_count > amount ? (u16)(old_count - amount) : 0;
   common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "DecreaseUseCount: %u -> %u", (unsigned)old_count,
         (unsigned)new_count);
   common_write_be16(card->data + offset, new_count);
   flush_card(reader, (u32)(card - reader->cards), offset, sizeof(new_count));

   common_write_be16(exchange->small_reply, new_count);
   exchange->reply      = exchange->small_reply;
   exchange->reply_size = sizeof(exchange->small_reply);
}

/* The first of the cards that is not halted, and how many of them there are */
static const ic_card_t *active_card(const ic_card_reader_t *reader, u32 *count)
{
   const ic_card_t *first = NULL;
   u32 i;
   *count = 0;
   for (i = 0; i < reader->num_cards; i++)
   {
      if (reader->cards[i].is_halted)
         continue;
      if (!first)
         first = &reader->cards[i];
      (*count)++;
   }
   return first;
}

static void select_card(const ic_card_reader_t *reader, ic_exchange_t *exchange)
{
   u32 i;
   /* FYI: The request includes the UID that we produced in anti-collision. */
   for (i = 0; i < reader->num_cards; i++)
   {
      if (memcmp(reader->cards[i].uid, exchange->payload, IC_PAGE_SIZE) == 0)
      {
         common_write_be16(exchange->small_reply, (u16)(IC_SESSION_BASE | i));
         exchange->reply      = exchange->small_reply;
         exchange->reply_size = sizeof(exchange->small_reply);
         return;
      }
   }
   common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "SelectCard: Unexpected Card ID.");
   exchange->status = IC_STATUS_ERROR;
}

static void run_command(ic_card_reader_t *reader, ic_exchange_t *exchange)
{
   const u8 *const payload = exchange->payload;
   ic_card_t *card;
   u32 i, count;

   common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "IC card reader: command %02x, %u bytes",
         (unsigned)exchange->command, exchange->payload_size);
   if (exchange->command != IC_INSERT_CHECK)
      reader->insert_check_count = 0;

   switch (exchange->command)
   {
      case IC_GET_STATUS:
         /* Avalon's tests expect one of these specific values. */
         if (has_payload(exchange, 0))
            exchange->status = reader->is_field_on ? 0x30 : 0x20;
         break;

      case IC_SET_BAUDRATE:
         has_payload(exchange, 8);
         break;

      case IC_FIELD_ON:
         /* FYI: Avalon's tests expect status code here to be 0x0000. */
         if (has_payload(exchange, 0))
            reader->is_field_on = true;
         break;

      case IC_FIELD_OFF:
         if (has_payload(exchange, 0))
         {
            reader->is_field_on = false;
            for (i = 0; i < reader->num_cards; i++)
               reader->cards[i].is_halted = 0;
         }
         break;

      case IC_EJECT_CARD:
         if (has_payload(exchange, 0))
            ic_card_reader_eject(reader);
         break;

      case IC_INSERT_CHECK:
         /* Avalon sends 0 or 1 here, not sure what the meaning is.
          * This is maybe the "Time Slot Number" (TSN)? 0=1-slot, 1=2-slots, etc. */
         if (!has_payload(exchange, 8))
            break;
         /* Avalon seems to test specifically for zero. */
         if (!active_card(reader, &count))
            exchange->status = IC_STATUS_ERROR;
         else if (reader->insert_check_count < 0xff)
            reader->insert_check_count++;
         break;

      case IC_ANTI_COLLISION:
         /* Avalon's logic optionally sets the first parameter to 0x20 and 8 bytes after it but
          * never seems to do it. */
         if (!has_payload(exchange, 16))
            break;
         card = (ic_card_t*)active_card(reader, &count);
         if (card)
         {
            exchange->reply      = card->uid;
            exchange->reply_size = sizeof(card->uid);
            /* Avalon seems to like a value of 0x00 or 0x01. 0x01 causes two cards to be
             * processed. */
            exchange->status     = count > 1 ? 0x01 : 0x00;
         }
         else
            exchange->status = IC_STATUS_ERROR;
         break;

      case IC_SELECT_CARD:
         if (has_payload(exchange, 8))
            select_card(reader, exchange);
         break;

      /* FYI: These two seem to have the same parameters. Maybe the use count's is meant to copy
       * just 2 bytes? The response is still expected to be 8. */
      case IC_READ_PAGE:
      case IC_READ_USE_COUNT:
         if (has_payload(exchange, 8) && (card = session_card(reader, exchange)) != NULL)
            read_pages(exchange, card, common_read_be16(payload + 2) & IC_PAGE_MASK, 1);
         break;

      case IC_WRITE_PAGE:
         /* Avalon specifically puts a zero before the page. */
         if (has_payload(exchange, 16) && (card = session_card(reader, exchange)) != NULL)
            write_pages(reader, exchange, card, common_read_be16(payload + 4) & IC_PAGE_MASK, 1);
         break;

      case IC_DECREASE_USE_COUNT:
         if (has_payload(exchange, 8))
            decrease_use_count(reader, exchange);
         break;

      case IC_HALT_CARD:
         if (has_payload(exchange, 8) && (card = session_card(reader, exchange)) != NULL)
            card->is_halted = 1;
         break;

      case IC_READ_PAGES:
         if (has_payload(exchange, 8) && (card = session_card(reader, exchange)) != NULL)
            read_pages(exchange, card, common_read_be16(payload + 2) & IC_PAGE_MASK,
                  common_read_be16(payload + 4));
         break;

      case IC_WRITE_PAGES:
         if (exchange->payload_size < 8)
         {
            common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "WritePages: Undersized payload size: %u",
                  exchange->payload_size);
            break;
         }
         count = common_read_be16(payload + 4);
         if ((card = session_card(reader, exchange)) != NULL
               && has_payload(exchange, 8 + count * IC_PAGE_SIZE))
            write_pages(reader, exchange, card, common_read_be16(payload + 2) & IC_PAGE_MASK,
                  count);
         break;

      default:
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Unknown command: %02x",
               (unsigned)exchange->command);
         break;
   }
}

void ic_card_reader_update(ic_card_reader_t *reader)
{
   tri_queue_t *const rx    = &reader->base.rx;
   const u8 *const request  = tri_queue_bytes(rx);
   const u32 available      = tri_queue_count(rx);
   ic_exchange_t exchange;
   u8 header[IC_REPLY_HEADER_SIZE];
   u32 request_size;

   if (reader->eject_timer != 0)
      reader->eject_timer--;

   if (available < IC_REQUEST_HEADER_SIZE)
      return; /* Wait for more data. */
   exchange.payload_size = common_read_be16(request + 2);
   request_size          = IC_REQUEST_HEADER_SIZE + exchange.payload_size + 1;
   if (available < request_size)
      return; /* Wait for more data. */
   if (checksum_xor(request, request_size) != 0)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Bad checksum!");
      tri_queue_consume(rx, 1);
      return;
   }

   /* The request is lent from the stream until its reply is sent */
   exchange.command    = request[1];
   exchange.payload    = request + IC_REQUEST_HEADER_SIZE;
   exchange.status     = IC_STATUS_OKAY;
   exchange.reply      = NULL;
   exchange.reply_size = 0;
   memset(exchange.small_reply, 0, sizeof(exchange.small_reply));
   run_command(reader, &exchange);

   header[0] = 0x10; /* Games seem to expect 0x10. */
   header[1] = exchange.command;
   common_write_be16(header + 2, (u16)(sizeof(exchange.status) + exchange.reply_size));
   common_write_be16(header + 4, exchange.status);
   tri_queue_write(reader->tx, header, sizeof(header));
   if (exchange.reply_size)
      tri_queue_write(reader->tx, exchange.reply, exchange.reply_size);
   tri_queue_write_byte(reader->tx, checksum_xor(header, sizeof(header))
         ^ checksum_xor(exchange.reply, exchange.reply_size));

   tri_queue_consume(rx, request_size);
}

void ic_card_reader_do_state(ic_card_reader_t *reader, struct pointer_wrap *p)
{
   u8 num_cards = (u8)reader->num_cards;
   u32 i;

   tri_serial_do_queues(&reader->base, p);

   /* TODO: Think about what to do with the card data on the filesystem. */
   POINTER_WRAP_DO(p, num_cards);
   if (num_cards > IC_MAX_CARDS)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   if (num_cards != reader->num_cards)
      create_cards(reader, num_cards);
   for (i = 0; i < reader->num_cards; i++)
   {
      POINTER_WRAP_DO(p, reader->cards[i].data);
      /* It is always the same, but we'll sync it in case that changes. */
      POINTER_WRAP_DO(p, reader->cards[i].uid);
      POINTER_WRAP_DO(p, reader->cards[i].is_halted);
   }
   pointer_wrap_do_bool(p, &reader->is_field_on);
   POINTER_WRAP_DO(p, reader->eject_timer);
   POINTER_WRAP_DO(p, reader->insert_check_count);
}

void ic_card_reader_init(ic_card_reader_t *reader, u8 slot, tri_queue_t *tx)
{
   reader->base.kind = TRI_SERIAL_IC_CARD_READER;
   reader->tx        = tx;
   reader->slot      = slot;
}

ic_card_reader_t *ic_card_reader_new(u8 slot)
{
   ic_card_reader_t *const reader = (ic_card_reader_t*)calloc(1, sizeof(*reader));
   if (!reader)
      abort();
   ic_card_reader_init(reader, slot, &reader->base.tx);
   return reader;
}
