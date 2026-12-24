/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Based on: https://github.com/GXTX/YACardEmu
 * Copyright (C) 2020-2023 wutno (https://github.com/GXTX)
 * Copyright (C) 2022-2023 tugpoat (https://github.com/tugpoat)
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/MagCard/MagneticCardReader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FileUtil.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"

#define MAG_START_OF_TEXT 0x02
#define MAG_END_OF_TEXT 0x03
#define MAG_ENQUIRY 0x05
#define MAG_ACK 0x06
#define MAG_NACK 0x15

/* Where the card is. What the program is told for each is the model's own. */
enum
{
   MAG_AT_NONE = 0,
   MAG_AT_READ_WRITE_HEAD,
   MAG_AT_THERMAL_HEAD,
   MAG_AT_DISPENSER,
   MAG_AT_ENTRY_SLOT,
   MAG_POSITIONS
};

/* There are more: a jam, 0x33, the motor, 0x34, the battery, 0x40, and which tracks could not be
 * read, from 0x51 on. */
enum
{
   MAG_NO_ERROR      = 0x30,
   MAG_ERROR_READ    = 0x31,
   MAG_ERROR_PRINT   = 0x35,
   MAG_ERROR_ILLEGAL = 0x38, /* generic error */
   MAG_ERROR_SYSTEM  = 0x41  /* reader/writer system err */
};

/* No dispenser is 0x36. */
enum
{
   MAG_JOB_NONE             = 0x30,
   MAG_JOB_ILLEGAL_COMMAND  = 0x32,
   MAG_JOB_RUNNING          = 0x33,
   MAG_JOB_WAITING_FOR_CARD = 0x34,
   MAG_JOB_DISPENSER_EMPTY  = 0x35,
   MAG_JOB_CARD_FULL        = 0x37
};

enum
{
   MAG_INITIALIZE      = 0x10,
   MAG_READ_STATUS     = 0x20,
   MAG_READ_DATA       = 0x33, /* Multi-track read. */
   MAG_GET_DATA        = 0x35, /* Read the entire card. */
   MAG_CANCEL          = 0x40,
   MAG_WRITE_DATA      = 0x53, /* Multi-track write. */
   MAG_PRINT_SETTINGS  = 0x78,
   MAG_REGISTER_FONT   = 0x7a,
   MAG_PRINT_IMAGE     = 0x7b,
   MAG_PRINT_LINE      = 0x7c,
   MAG_ERASE           = 0x7d, /* Erase the printed image. */
   MAG_PRINT_BARCODE   = 0x7e,
   MAG_EJECT_CARD      = 0x80,
   MAG_CLEAN           = 0xa0,
   MAG_DISPENSE_CARD   = 0xb0,
   MAG_CONTROL_LED     = 0xc0, /* 0x30 is off, 0x31 on, 0x32 a slow blink and 0x33 a fast one */
   MAG_SET_PRINT_RETRY = 0xc1, /* 0x31 NONE ~ 0x39 MAX8 */
   MAG_CONTROL_SHUTTER = 0xd0,
   MAG_GET_VERSION     = 0xf0
};

static const char s_version[] = "AP:S1234-5678,OS:S9012-3456,0000";

/* The card */

static void soft_reset(mag_card_reader_t *reader)
{
   reader->error = MAG_NO_ERROR;
   reader->job   = MAG_JOB_NONE;
}

static void finish_command(mag_card_reader_t *reader)
{
   reader->step = 0;
   if (reader->job != MAG_JOB_ILLEGAL_COMMAND)
      reader->job = MAG_JOB_NONE;
}

static void fail_command(mag_card_reader_t *reader, u8 error)
{
   common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "Command %02x failed: %02x",
         (unsigned)reader->command, (unsigned)error);
   reader->error = error;
   finish_command(reader);
}

static void refuse_command(mag_card_reader_t *reader)
{
   common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "Illegal command %02x",
         (unsigned)reader->command);
   reader->job = MAG_JOB_ILLEGAL_COMMAND;
   finish_command(reader);
}

/* Is a card anywhere the machine can sense it ? */
static bool has_card(const mag_card_reader_t *reader)
{
   return reader->position != MAG_AT_NONE;
}

/* Is a card beyond the entry slot ? */
static bool has_loaded_card(const mag_card_reader_t *reader)
{
   return reader->position != MAG_AT_NONE && reader->position != MAG_AT_ENTRY_SLOT;
}

/* Through the machine */
static void move_card(mag_card_reader_t *reader, u8 position)
{
   if (reader->position == position)
      return;
   common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "The card moves from %u to %u",
         (unsigned)reader->position, (unsigned)position);
   reader->position                      = position;
   reader->time_since_machine_moved_card = 0;
}

static void clear_tracks(mag_card_reader_t *reader)
{
   u32 i;
   for (i = 0; i < MAG_CARD_TRACKS; i++)
      reader->tracks[i].is_present = false;
}

/* Unloads the card and moves it to the entry slot. */
static void eject_card(mag_card_reader_t *reader)
{
   if (!has_loaded_card(reader))
      return;
   clear_tracks(reader);
   move_card(reader, MAG_AT_ENTRY_SLOT);
   common_log(TRI_LOG_USER, "Ejected Magnetic Card");
}

static void read_card_file(mag_card_reader_t *reader)
{
   RFILE *const file = rfile_open(reader->path, "rb");
   const u64 size    = rfile_size(file);
   u32 i;

   common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Reading card data from: %s", reader->path);
   if (size == 0 || size % MAG_CARD_TRACK_SIZE != 0
         || size > MAG_CARD_TRACK_SIZE * MAG_CARD_TRACKS)
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Incorrect card file size: %" PRIu64, size);

   clear_tracks(reader);
   for (i = 0; i < MAG_CARD_TRACKS && i < size / MAG_CARD_TRACK_SIZE; i++)
   {
      mag_card_track_t *const track = &reader->tracks[i];
      track->is_present             = rfile_read(file, track->data, sizeof(track->data));
      if (!track->is_present)
      {
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "File read failed.");
         break;
      }
   }
   rfile_close(file);
}

/* Note: Creating empty cards upsets games when reinserting them later. Games expect to dispense
 * their own blank cards, not have such cards inserted. We only write files when the game itself
 * writes, so this won't happen. */
static void write_card_file(mag_card_reader_t *reader)
{
   RFILE *const file = rfile_open(reader->path, "wb");
   u32 i;

   common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Writing card data to: %s", reader->path);
   for (i = 0; i < MAG_CARD_TRACKS; i++)
   {
      const mag_card_track_t *const track = &reader->tracks[i];
      if (!track->is_present)
         continue;
      /* FYI: Our simple file format assumes contiguously filled tracks. I don't think games ever
       * just skip the 2nd track, but we better write out every used tracks at the correct offset in
       * case they do. */
      if (!rfile_seek(file, i * MAG_CARD_TRACK_SIZE, RETRO_VFS_SEEK_POSITION_START)
            || !rfile_write(file, track->data, sizeof(track->data)))
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "File write failed.");
   }
   rfile_close(file);
}

/* The commands, each called once a step until it is finished */

static void append_response(mag_card_reader_t *reader, const void *data, u32 size)
{
   if (size > MAG_CARD_MAX_DATA - reader->response_size)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Response data too long");
      return;
   }
   memcpy(reader->response + reader->response_size, data, size);
   reader->response_size += size;
}

/* A bit for each track the parameter stands for, the first track's lowest; 0 for no known one */
static u32 track_mask(u8 parameter)
{
   static const u8 masks[] = { 1, 2, 4, 1 | 2, 1 | 4, 2 | 4, 1 | 2 | 4 };
   const u32 index         = parameter - 0x30u;
   return index < sizeof(masks) ? masks[index] : 0;
}

/* The tracks to the response; false, and the command failed, where one is not there.
 * TODO: Are we supposed to return partial data ? */
static bool respond_with_tracks(mag_card_reader_t *reader, u32 mask)
{
   u32 i;
   for (i = 0; i < MAG_CARD_TRACKS; i++)
   {
      if (!(mask & (1u << i)))
         continue;
      if (!reader->tracks[i].is_present)
      {
         fail_command(reader, MAG_ERROR_READ);
         return false;
      }
      append_response(reader, reader->tracks[i].data, MAG_CARD_TRACK_SIZE);
   }
   return true;
}

static void initialize(mag_card_reader_t *reader)
{
   if (reader->base.kind == TRI_SERIAL_MAG_CARD_READER_BR)
   {
      /* TODO: Not hardware tested. The mode 0x31 ejects, 0x30 is the standard one and 0x32 resets
       * specifications. */
      if (reader->parameters_size != 0 && reader->parameters[0] == 0x31)
      {
         reader->is_shutter_open = true;
         move_card(reader, MAG_AT_ENTRY_SLOT);
      }
   }
   else
   {
      eject_card(reader);
      soft_reset(reader);
   }
   finish_command(reader);
}

static void read_data(mag_card_reader_t *reader)
{
   /* The mode is 0x30, standard, to read 69 bytes, 0x31 for a variable length, or this, to pull in
    * the card. The next is the bits', 0x30 for seven with parity or 0x31 for eight without. */
   const bool is_capture = reader->parameters[0] == 0x32;
   u32 mask;

   if (reader->parameters_size < 3)
   {
      fail_command(reader, MAG_ERROR_SYSTEM);
      return;
   }
   if (reader->step < 2)
      return;

   if (is_capture)
   {
      /* Doesn't return card data. */
      if (!has_card(reader))
      {
         reader->job = MAG_JOB_WAITING_FOR_CARD;
         reader->step--;
         return;
      }
      /* How does hardware behave when the card is already elsewhere in the machine ? */
      if (reader->step == 2 && reader->position != MAG_AT_READ_WRITE_HEAD)
      {
         move_card(reader, MAG_AT_READ_WRITE_HEAD);
         read_card_file(reader);
         common_log(TRI_LOG_USER, "Inserted Magnetic Card");
      }
      finish_command(reader);
      return;
   }

   mask = track_mask(reader->parameters[2]);
   if (!has_loaded_card(reader) || !mask)
      fail_command(reader, MAG_ERROR_ILLEGAL);
   else if (respond_with_tracks(reader, mask))
      finish_command(reader);
}

static void get_data(mag_card_reader_t *reader)
{
   if (reader->step < 2)
      return;
   if (!has_loaded_card(reader))
      fail_command(reader, MAG_ERROR_ILLEGAL); /* TODO: Is this correct ? */
   else if (respond_with_tracks(reader, (1u << MAG_CARD_TRACKS) - 1))
      finish_command(reader);
}

static void write_data(mag_card_reader_t *reader)
{
   /* The tracks written, one after the other */
   const u8 *data = reader->parameters + 3;
   u32 mask;
   u32 size = 0;
   u32 i;

   if (reader->parameters_size < 3)
   {
      fail_command(reader, MAG_ERROR_SYSTEM);
      return;
   }
   if (reader->step < 2)
      return;

   mask = track_mask(reader->parameters[2]);
   for (i = 0; i < MAG_CARD_TRACKS; i++)
      if (mask & (1u << i))
         size += MAG_CARD_TRACK_SIZE;
   /* The one mode there is, standard, is of 69 bytes */
   if (reader->parameters[0] != 0x30 || !has_loaded_card(reader) || !mask
         || reader->parameters_size - 3 != size)
   {
      fail_command(reader, MAG_ERROR_ILLEGAL);
      return;
   }

   for (i = 0; i < MAG_CARD_TRACKS; i++)
   {
      if (!(mask & (1u << i)))
         continue;
      reader->tracks[i].is_present = true;
      memcpy(reader->tracks[i].data, data, MAG_CARD_TRACK_SIZE);
      data += MAG_CARD_TRACK_SIZE;
   }
   common_log(TRI_LOG_USER, "Writing Magnetic Card");
   write_card_file(reader);
   finish_command(reader);
}

/* Prints a line or erases what is printed */
static void print_line(mag_card_reader_t *reader, u32 min_parameters)
{
   if (reader->parameters_size < min_parameters)
      fail_command(reader, MAG_ERROR_SYSTEM);
   else if (reader->step >= 2)
   {
      move_card(reader, MAG_AT_READ_WRITE_HEAD);
      finish_command(reader);
   }
   else if (!has_card(reader))
      fail_command(reader, MAG_ERROR_PRINT);
   else
   {
      /* FIXME: Should we only move the head when we're actually about to print? */
      move_card(reader, MAG_AT_THERMAL_HEAD);
   }
}

static void clean(mag_card_reader_t *reader)
{
   if (reader->step == 2 && !has_loaded_card(reader))
   {
      /* TODO: How is this command supposed to behave if a card is already in the machine ? */
      common_log(TRI_LOG_USER, "Inserting cleaning card");
      move_card(reader, MAG_AT_THERMAL_HEAD);
   }
   else if (reader->step >= 3)
   {
      eject_card(reader);
      finish_command(reader);
   }
}

static void dispense_card(mag_card_reader_t *reader)
{
   if (reader->step >= 3)
   {
      if (reader->position == MAG_AT_DISPENSER)
         move_card(reader, MAG_AT_READ_WRITE_HEAD);
      finish_command(reader);
   }
   else if (reader->step == 2)
   {
      /* The mode is 0x31 to dispense, or this to check only.
       * MarioKart GP1 issues this command without options. */
      const bool is_check = reader->parameters_size != 0 && reader->parameters[0] == 0x32;
      if (is_check)
         reader->job = reader->reports_empty_dispenser
            ? MAG_JOB_DISPENSER_EMPTY : MAG_JOB_CARD_FULL;
      else if (has_loaded_card(reader))
         refuse_command(reader);
      else if (reader->reports_empty_dispenser)
         reader->job = MAG_JOB_DISPENSER_EMPTY;
      else
      {
         /* TODO: Think about how multiple card management UX should work.
          * Since this is a new card, we maybe shouldn't be overwriting existing files.
          *
          * TODO: This behavior doesn't seem to match protocol dumps. */
         common_log(TRI_LOG_USER, "Created Magnetic Card");
         move_card(reader, MAG_AT_DISPENSER);
      }
   }
}

static void control_shutter(mag_card_reader_t *reader)
{
   if (reader->base.kind != TRI_SERIAL_MAG_CARD_READER_BR)
      refuse_command(reader); /* Only BR model supports this command. */
   else if (reader->parameters_size == 0)
      fail_command(reader, MAG_ERROR_SYSTEM);
   else
   {
      reader->is_shutter_open = reader->parameters[0] == 0x31; /* 0x30 closes it */
      common_log(TRI_LOG_CARD(COMMON_LOG_LINFO), "Shutter: %s",
            reader->is_shutter_open ? "Open" : "Close");
      finish_command(reader);
   }
}

static void step_command(mag_card_reader_t *reader)
{
   switch (reader->command)
   {
      case MAG_INITIALIZE:
         initialize(reader);
         break;
      case MAG_READ_DATA:
         read_data(reader);
         break;
      case MAG_GET_DATA:
         get_data(reader);
         break;
      case MAG_WRITE_DATA:
         write_data(reader);
         break;
      case MAG_PRINT_IMAGE:
         /* TODO: Are these print functions supposed to succeed before the card is actually
          * grabbed ? */
         if (!has_card(reader))
            fail_command(reader, MAG_ERROR_PRINT);
         else
         {
            soft_reset(reader);
            finish_command(reader);
         }
         break;
      case MAG_PRINT_LINE:
         print_line(reader, 3);
         break;
      case MAG_ERASE:
         print_line(reader, 0);
         break;
      case MAG_PRINT_BARCODE:
         if (reader->step >= 2)
         {
            if (has_card(reader))
               finish_command(reader);
            else
               fail_command(reader, MAG_ERROR_ILLEGAL);
         }
         break;
      case MAG_EJECT_CARD:
         if (reader->step >= 3)
         {
            eject_card(reader);
            finish_command(reader);
         }
         break;
      case MAG_CLEAN:
         clean(reader);
         break;
      case MAG_DISPENSE_CARD:
         dispense_card(reader);
         break;
      case MAG_CONTROL_SHUTTER:
         control_shutter(reader);
         break;
      case MAG_GET_VERSION:
         append_response(reader, s_version, sizeof(s_version) - 1);
         soft_reset(reader);
         finish_command(reader);
         break;
      case MAG_READ_STATUS:
      case MAG_CANCEL:
      case MAG_PRINT_SETTINGS:
      case MAG_REGISTER_FONT:
      case MAG_CONTROL_LED:
      case MAG_SET_PRINT_RETRY:
         soft_reset(reader);
         finish_command(reader);
         break;
      default:
         refuse_command(reader);
         break;
   }
   if (reader->step > 0)
      reader->step++;
}

/* What a person would do with the card, by these rules:
 *
 * F-Zero AX: Polls for a card with command 0x20 ReadStatus(). It demands a card is removed from the
 * entry slot during boot. It pauses and spams ReadStatus() until that happens. When wanted, it
 * loads a card detected at the entry slot. There's not a perfectly reliably way to detect when it
 * wants a card.
 *
 * MarioKart GP: Polls for wanted cards with command 0x33 ReadData(Mode:CardCapture). It does this
 * regardless of the card being detected in the entry slot. This makes it easy to detect when cards
 * are wanted. It pauses until cards are pulled from the entry slot on game over. */
static void step_person(mag_card_reader_t *reader)
{
   if (has_loaded_card(reader))
      return; /* People can't interact with cards inside the machine. */

   if (!has_card(reader))
   {
      const bool is_ready = reader->base.kind != TRI_SERIAL_MAG_CARD_READER_BR
         || reader->is_shutter_open;
      if (reader->inserts_card && is_ready
            && reader->time_since_person_moved_card > DT_FROM_MS(500)
            && common_file_exists(reader->path))
      {
         /* Place the card in the entry slot after a delay. */
         common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Inserting card.");
         reader->position                     = MAG_AT_ENTRY_SLOT;
         reader->time_since_person_moved_card = 0;
      }
      return;
   }

   if ((reader->time_since_machine_moved_card < reader->time_since_person_moved_card
            && reader->time_since_machine_moved_card > DT_FROM_MS(100))
         || !common_file_exists(reader->path))
   {
      /* Take the card from the machine when ejected or if the file is deleted. */
      common_log(TRI_LOG_CARD(COMMON_LOG_LNOTICE), "Removing card.");
      reader->position                     = MAG_AT_NONE;
      reader->time_since_person_moved_card = 0;
   }
}

/* The stream */

static u8 position_value(const mag_card_reader_t *reader)
{
   /* FYI: I see a 0xd0 command transition from: 11000 -> 01110 -> 00111
    * Are these 5 bits individual sensors placed within the machine ? */
   static const u8 values_br[MAG_POSITIONS] = { 0x00, 0x18, 0x07, 0x1c, 0x01 };
   if (reader->base.kind != TRI_SERIAL_MAG_CARD_READER_BR)
      return (u8)(0x30 + reader->position);
   return (u8)((reader->is_shutter_open ? 0x80 : 0x40)
         | (reader->reports_empty_dispenser ? 0x00 : 0x20) | values_br[reader->position]);
}

static void send_response(mag_card_reader_t *reader)
{
   tri_queue_t *const tx = &reader->base.tx;
   u8 checksum           = MAG_END_OF_TEXT;
   u8 header[6];
   u32 i;

   header[0] = MAG_START_OF_TEXT;                /* Not included in the checksum. */
   header[1] = (u8)(reader->response_size + 6);  /* With the header and footer. */
   header[2] = reader->command;
   header[3] = position_value(reader);
   header[4] = reader->error;
   header[5] = reader->job;
   for (i = 1; i < sizeof(header); i++)
      checksum ^= header[i];
   for (i = 0; i < reader->response_size; i++)
      checksum ^= reader->response[i];

   tri_queue_write(tx, header, sizeof(header));
   tri_queue_write(tx, reader->response, reader->response_size);
   tri_queue_write_byte(tx, MAG_END_OF_TEXT);
   tri_queue_write_byte(tx, checksum);
}

/* The host sends an enquiry regularly. This triggers sending of the latest command buffer. We also
 * step the state machine here. */
static void answer_enquiry(mag_card_reader_t *reader)
{
   /* TODO: Get time from Core rather than assuming. */
   const DT elapsed_time = DT_FROM_MS(50);
   reader->time_since_machine_moved_card += elapsed_time;
   if (reader->step > 0)
      step_command(reader);
   reader->time_since_person_moved_card += elapsed_time;
   step_person(reader);
   send_response(reader);
}

/* A command: its number, the host's 3 status bytes, the parameters, the end of the text and a
 * checksum, an XOR of all before it, the count byte included. False where it is none. */
static bool start_command(mag_card_reader_t *reader, const u8 *packet, u32 size)
{
   u8 checksum = (u8)size;
   u32 i;

   for (i = 0; i < size; i++)
      checksum ^= packet[i];
   if (size < 6 || packet[size - 2] != MAG_END_OF_TEXT || checksum != 0)
   {
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "A bad packet of %u bytes", size);
      return false;
   }
   if (reader->step > 0)
   {
      /* What does the real hardware do here, but for a cancel ? */
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING),
            "Running command: %02x interrupted by command: %02x", (unsigned)reader->command,
            (unsigned)packet[0]);
   }

   reader->command         = packet[0];
   reader->parameters_size = size - 6;
   memcpy(reader->parameters, packet + 4, reader->parameters_size);
   reader->error           = MAG_NO_ERROR; /* TODO: Is this sensible for every command ? */
   reader->job             = MAG_JOB_RUNNING;
   reader->step            = 1;
   reader->response_size   = 0;
   return true;
}

void mag_card_reader_update(mag_card_reader_t *reader)
{
   tri_queue_t *const rx = &reader->base.rx;
   u32 available;
   while ((available = tri_queue_count(rx)) != 0)
   {
      const u8 *const bytes = tri_queue_bytes(rx);
      if (bytes[0] == MAG_ENQUIRY)
      {
         answer_enquiry(reader);
         tri_queue_consume(rx, 1);
      }
      else if (bytes[0] == MAG_START_OF_TEXT)
      {
         /* A command packet. The next byte provides the size. */
         if (available < 2 || bytes[1] > available - 2)
            break; /* Wait for more data. */
         tri_queue_write_byte(&reader->base.tx,
               start_command(reader, bytes + 2, bytes[1]) ? MAG_ACK : MAG_NACK);
         tri_queue_consume(rx, bytes[1] + 2u);
      }
      else
      {
         common_log(TRI_LOG_CARD(COMMON_LOG_LERROR), "Unexpected %02x", (unsigned)bytes[0]);
         tri_queue_consume(rx, 1);
      }
   }
}

/* The count, then the bytes; false where the state is broken */
static bool do_data(struct pointer_wrap *p, u8 *data, u32 *size)
{
   POINTER_WRAP_DO(p, *size);
   if (*size > MAG_CARD_MAX_DATA)
   {
      *size   = 0;
      p->mode = POINTER_WRAP_MEASURE;
      return false;
   }
   pointer_wrap_do(p, data, *size);
   return true;
}

void mag_card_reader_do_state(mag_card_reader_t *reader, struct pointer_wrap *p)
{
   u32 i;
   tri_serial_do_queues(&reader->base, p);
   POINTER_WRAP_DO(p, reader->position);
   POINTER_WRAP_DO(p, reader->error);
   POINTER_WRAP_DO(p, reader->job);
   if (reader->position >= MAG_POSITIONS)
      reader->position = MAG_AT_NONE;
   POINTER_WRAP_DO(p, reader->command);
   if (do_data(p, reader->response, &reader->response_size)
         && do_data(p, reader->parameters, &reader->parameters_size))
   {
      POINTER_WRAP_DO(p, reader->step);
      for (i = 0; i < MAG_CARD_TRACKS; i++)
      {
         pointer_wrap_do_bool(p, &reader->tracks[i].is_present);
         if (reader->tracks[i].is_present)
            POINTER_WRAP_DO(p, reader->tracks[i].data);
      }
      POINTER_WRAP_DO(p, reader->time_since_machine_moved_card);
      POINTER_WRAP_DO(p, reader->time_since_person_moved_card);
   }
   if (reader->base.kind == TRI_SERIAL_MAG_CARD_READER_BR)
      pointer_wrap_do_bool(p, &reader->is_shutter_open);
}

mag_card_reader_t *mag_card_reader_new(tri_serial_kind_t kind)
{
   mag_card_reader_t *const reader = (mag_card_reader_t*)calloc(1, sizeof(*reader));
   if (!reader)
      abort();
   reader->base.kind       = kind;
   reader->inserts_card    = true;
   reader->is_shutter_open = true;
   soft_reset(reader);
   snprintf(reader->path, sizeof(reader->path), "%stricard_%s.bin",
         common_file_user_path(D_TRIUSER_IDX), core_game_enter()->id);
   core_game_exit();
   return reader;
}

void mag_card_reader_deinit(mag_card_reader_t *reader)
{
   /* Games do seem to write the entire save data in a single command.
    * But the printed messages are another story.
    * I suppose there's potential for data loss here. */
   if (has_loaded_card(reader))
      common_log(TRI_LOG_CARD(COMMON_LOG_LWARNING), "Shutdown before ejecting card!");
}
