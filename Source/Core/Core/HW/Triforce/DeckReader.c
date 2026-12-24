/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/DeckReader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rjson.h>

#include "Common/FileUtil.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/ConfigManager.h"

/* Avalon seems to not care about the actual value. */
#define DECK_SHUTTER_TIME 1234567890u

/* In updates */
#define DECK_FIRMWARE_UPDATE_TIMEOUT 240

#define DECK_VERSION_SIZE 48

enum
{
   DECK_SHUTTER_AUTO     = 0x61,
   DECK_BOOT_VERSION     = 0x62,
   DECK_SENS_LOCK        = 0x63,
   DECK_SENS_CARD        = 0x65,
   DECK_FIRMWARE_UPDATE  = 0x66,
   DECK_SHUTTER_GET      = 0x67,
   DECK_CAMERA_CHECK     = 0x68,
   DECK_SHUTTER          = 0x69,
   DECK_PROGRAM_CHECKSUM = 0x6b,
   DECK_SHUTTER_ALT      = 0x6c, /* What is the difference? Avalon seems to only use 0x69. */
   DECK_BOOT_CHECKSUM    = 0x6d,
   DECK_SHUTTER_LOAD     = 0x6f,
   DECK_READ_CARD        = 0x72,
   DECK_SHUTTER_SAVE     = 0x73,
   DECK_SELF_TEST        = 0x74,
   DECK_PROGRAM_VERSION  = 0x76
};

/* A card is its table, a byte, and its index in it, big endian.
 *
 * When the 0x01 bit of the table is set, Avalon indexes a separate smaller table. It specifically
 * requires 0x80, 0x40, and 0x20 bits are not set. We don't know the relevance of this second table.
 * There are even some duplicates between the two tables. */
#define DECK_CARD_SIZE 3u

/* The most cards a deck file can hold; more than any game reads. */
#define DECK_MAX_CARDS 256u

typedef struct deck
{
   u32 num_cards;
   u8 cards[DECK_MAX_CARDS * DECK_CARD_SIZE];
} deck_t;

/* The deck's file */

static int json_read(void *buf, int len, void *user)
{
   return (int)filestream_read((RFILE*)user, buf, len);
}

/* Past the value whose first token was t; false where the document is broken. */
static bool json_skip(rjson_t *json, enum rjson_type t)
{
   unsigned depth = 0;
   for (;;)
   {
      if (t == RJSON_OBJECT || t == RJSON_ARRAY)
         depth++;
      else if (t == RJSON_OBJECT_END || t == RJSON_ARRAY_END)
         depth--;
      else if (t == RJSON_ERROR || t == RJSON_DONE)
         return false;
      if (!depth)
         return true;
      t = rjson_next(json);
   }
}

static bool json_is_key(rjson_t *json, const char *name)
{
   size_t len;
   const char *const key = rjson_get_string(json, &len);
   return len == strlen(name) && memcmp(key, name, len) == 0;
}

/* A card's object after its start, into the deck as many times as it says */
static bool json_card(rjson_t *json, deck_t *deck)
{
   enum { KEY_OTHER, KEY_INDEX, KEY_TABLE, KEY_QUANTITY } key;
   bool has_index = false;
   u16 index      = 0;
   u8 table       = 0;
   u8 quantity    = 1;
   enum rjson_type t;

   while ((t = rjson_next(json)) == RJSON_STRING)
   {
      key = json_is_key(json, "index") ? KEY_INDEX
         : json_is_key(json, "table") ? KEY_TABLE
         : json_is_key(json, "quantity") ? KEY_QUANTITY : KEY_OTHER;
      t = rjson_next(json);
      if (t != RJSON_NUMBER)
      {
         if (!json_skip(json, t))
            return false;
      }
      else if (key == KEY_INDEX)
      {
         index     = (u16)(s32)rjson_get_double(json);
         has_index = true;
      }
      else if (key == KEY_TABLE)
         table = (u8)(s32)rjson_get_double(json);
      else if (key == KEY_QUANTITY)
         quantity = (u8)(s32)rjson_get_double(json);
   }
   if (t != RJSON_OBJECT_END)
      return false;
   if (!has_index)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "The deck has a card with no \"index\".");
      return true;
   }

   for (; quantity; quantity--)
   {
      u8 *const card = deck->cards + deck->num_cards * DECK_CARD_SIZE;
      if (deck->num_cards == DECK_MAX_CARDS)
      {
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "The deck has too many cards.");
         break;
      }
      card[0] = table;
      common_write_be16(card + 1, index);
      deck->num_cards++;
   }
   return true;
}

static bool json_deck(rjson_t *json, deck_t *deck)
{
   bool has_cards = false;
   enum rjson_type t;

   if (rjson_next(json) != RJSON_OBJECT)
      return false;
   while ((t = rjson_next(json)) == RJSON_STRING)
   {
      const bool is_cards = json_is_key(json, "cards");
      t = rjson_next(json);
      if (!is_cards)
      {
         if (!json_skip(json, t))
            return false;
         continue;
      }
      if (t != RJSON_ARRAY)
         return false;
      has_cards       = true;
      deck->num_cards = 0;
      while ((t = rjson_next(json)) != RJSON_ARRAY_END)
         if (!(t == RJSON_OBJECT ? json_card(json, deck) : json_skip(json, t)))
            return false;
   }
   return t == RJSON_OBJECT_END && has_cards;
}

/* An example of the file. The table defaults to 0 and the quantity to 1.
 *
 * {
 *   "cards": [
 *     { "index": 12 },
 *     { "table": 1, "index": 13 },
 *     { "index": 18, "quantity": 3 }
 *   ]
 * } */
static void load_deck(deck_reader_t *reader, deck_t *deck)
{
   char *const path = reader->ic_card_reader.path; /* it is free here */
   rjson_t *json;
   RFILE *file;

   deck->num_cards = 0;
   snprintf(path, PATH_MAX_LENGTH, "%stricard_%s_deck.json", common_file_user_path(D_TRIUSER_IDX),
         core_game_enter()->id);
   core_game_exit();
   file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Cannot read the deck %s", path);
      return;
   }
   json = rjson_open_user(json_read, file, 4096);
   if (json)
   {
      if (!json_deck(json, deck))
      {
         const char *const error = rjson_get_error(json);
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "%s is not a deck: %s", path,
               error[0] ? error : "it is to be an object with an array \"cards\"");
         deck->num_cards = 0;
      }
      rjson_free(json);
   }
   filestream_close(file);
}

/* The commands */

static void write_u32(tri_queue_t *tx, u32 value)
{
   const u32 big_endian = common_swap32(value);
   tri_queue_write(tx, &big_endian, sizeof(big_endian));
}

/* Padded with zeros. Note: Avalon literally skips strlen("Version ") bytes in the display. */
static void write_version(tri_queue_t *tx, const char *version)
{
   char text[DECK_VERSION_SIZE];
   memset(text, 0, sizeof(text));
   memcpy(text, version, strlen(version));
   tri_queue_write(tx, text, sizeof(text));
}

static void close_firmware_dump(deck_reader_t *reader)
{
   rfile_close(reader->firmware_dump);
   reader->firmware_dump = NULL;
}

/* The game will now send the raw firmware data which we write to a file.
 * FYI: It appears to be SuperH4:LE code. */
static void start_firmware_update(deck_reader_t *reader)
{
   char *const path = reader->ic_card_reader.path; /* it is free here */
   snprintf(path, PATH_MAX_LENGTH, "%scard_deck_reader_firmware.bin",
         common_file_user_path(D_TRIUSER_IDX));
   close_firmware_dump(reader);
   reader->firmware_dump           = rfile_open(path, "wb");
   reader->firmware_update_timeout = DECK_FIRMWARE_UPDATE_TIMEOUT;
   if (reader->firmware_dump)
      common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Writing firmware to: %s", path);
   else
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Failed to open: %s", path);
}

static void update_firmware(deck_reader_t *reader)
{
   tri_queue_t *const rx = &reader->base.rx;
   const u32 size        = tri_queue_count(rx);

   if (size)
   {
      if (reader->firmware_dump
            && !rfile_write(reader->firmware_dump, tri_queue_bytes(rx), size))
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Failed to write %u bytes to firmware.",
               size);
      tri_queue_consume(rx, size);
      reader->firmware_update_timeout = DECK_FIRMWARE_UPDATE_TIMEOUT;
      return;
   }

   /* No idea how the real hardware works.
    * There doesn't seem to be any sort of size field so.. here's a timeout. */
   reader->firmware_update_timeout--;
   if (reader->firmware_update_timeout == 0)
   {
      static const u8 done[3] = { 0xaa, DECK_FIRMWARE_UPDATE, 0x00 };
      tri_queue_write(&reader->base.tx, done, sizeof(done));
      common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "Fake FirmwareUpdate done.");
      close_firmware_dump(reader);
   }
}

static void read_cards(deck_reader_t *reader)
{
   /* We've had one, yes, but what about second header ? With 0xaa and 0x52 I think it means that
    * there are no cards or maybe "not ready". */
   static const u8 header[2] = { 0xaa, DECK_READ_CARD };
   tri_queue_t *const tx     = &reader->base.tx;
   deck_t deck;

   load_deck(reader, &deck);
   tri_queue_write(tx, header, sizeof(header));
   /* What happens with more than 30 cards ? */
   tri_queue_write_byte(tx, (u8)(deck.num_cards * DECK_CARD_SIZE));
   tri_queue_write(tx, deck.cards, deck.num_cards * DECK_CARD_SIZE);
}

/* An IC card reader's command, once all of it is there.
 *
 * How does the actual hardware deal with this ?
 * Does the Deck Reader really parse the IC Card Reader commands ? */
static void forward_command(deck_reader_t *reader)
{
   tri_queue_t *const rx   = &reader->base.rx;
   const u8 *const request = tri_queue_bytes(rx);
   const u32 available     = tri_queue_count(rx);
   if (available >= 4)
   {
      const u32 size = common_read_be16(request + 2) + 5u;
      if (available >= size)
      {
         tri_queue_write(&reader->ic_card_reader.base.rx, request, size);
         tri_queue_consume(rx, size);
      }
   }
}

/* All Deck Reader commands are exactly one byte (except the firmware's update, the only known
 * stateful one). Responses must be the correct length, which varies by command. Only the one with
 * the cards actually includes some kind of length field.
 *
 * A leading 2 bytes and trailing 1 byte are expected for all responses. Avalon seems to largely not
 * check the actual values, but a few handlers do verify them. */
static void run_command(deck_reader_t *reader, u8 command)
{
   static const u8 zeros[10] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
   tri_queue_t *const tx     = &reader->base.tx;

   common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "Deck reader: command %02x", (unsigned)command);
   tri_queue_write_byte(tx, 0xaa);
   tri_queue_write_byte(tx, command);
   switch (command)
   {
      case DECK_SELF_TEST:
         /* Avalon appears to not inspect this value. */
         tri_queue_write_byte(tx, 0x00);
         break;
      case DECK_SENS_LOCK:
         /* That it is closed: Avalon will ask the user to close the shutter if open. */
         tri_queue_write_byte(tx, 0x01);
         break;
      case DECK_PROGRAM_VERSION:
         write_version(tx, "Version 1.22,2003/09/19,171-8213B");
         break;
      case DECK_BOOT_VERSION:
         write_version(tx, "Version 1.04,2003/06/17,171-8213B");
         break;
      case DECK_PROGRAM_CHECKSUM:
         /* Avalon seems to not care about the actual value of either. */
         write_u32(tx, 0x89abcdef);
         break;
      case DECK_BOOT_CHECKSUM:
         write_u32(tx, 0x01234567);
         break;
      case DECK_CAMERA_CHECK:
         /* FYI: If the second byte is not the command the game inspects some bits and 9 bytes.
          * Some error state ? */
         tri_queue_write(tx, zeros, sizeof(zeros));
         break;
      case DECK_SHUTTER_GET:
      case DECK_SHUTTER_AUTO:
         write_u32(tx, DECK_SHUTTER_TIME);
         break;
      case DECK_SHUTTER:
      case DECK_SHUTTER_ALT:
      case DECK_SHUTTER_LOAD:
      case DECK_SHUTTER_SAVE:
         break;
      case DECK_SENS_CARD:
         /* TODO: What is the meaning of this value ? Avalon tests for 0x01. */
         tri_queue_write_byte(tx, 0x01);
         break;
      case DECK_READ_CARD:
         read_cards(reader);
         break;
      case DECK_FIRMWARE_UPDATE:
         start_firmware_update(reader);
         break;
      default:
         /* TODO: I think maybe we're supposed to produce a header of {0xaa, 0x55} ?
          * Responses seem to be variable in length and unspecified so we can't do much. */
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Unknown command: %02x", (unsigned)command);
         break;
   }
   /* TODO: Is this an error code maybe ? */
   tri_queue_write_byte(tx, 0x00);
}

void deck_reader_update(deck_reader_t *reader)
{
   tri_queue_t *const rx = &reader->base.rx;

   if (reader->firmware_update_timeout != 0)
      update_firmware(reader);
   else if (tri_queue_count(rx) != 0)
   {
      const u8 command = tri_queue_bytes(rx)[0];
      if (command == 0x00)
         forward_command(reader);
      else
      {
         run_command(reader, command);
         tri_queue_consume(rx, 1);
      }
   }

   /* It replies into our stream */
   ic_card_reader_update(&reader->ic_card_reader);
}

void deck_reader_do_state(deck_reader_t *reader, struct pointer_wrap *p)
{
   tri_serial_do_queues(&reader->base, p);
   ic_card_reader_do_state(&reader->ic_card_reader, p);
   POINTER_WRAP_DO(p, reader->firmware_update_timeout);
   if (pointer_wrap_is_read(p))
      close_firmware_dump(reader);
}

deck_reader_t *deck_reader_new(void)
{
   deck_reader_t *const reader = (deck_reader_t*)calloc(1, sizeof(*reader));
   if (!reader)
      abort();
   reader->base.kind = TRI_SERIAL_DECK_READER;
   ic_card_reader_init(&reader->ic_card_reader, 0, &reader->base.tx);
   return reader;
}

void deck_reader_deinit(deck_reader_t *reader)
{
   close_firmware_dump(reader);
}
