/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/JVSIO.h"

#include <stdlib.h>
#include <string.h>

#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"

/* Before each frame, and before a byte in it that is one of the two, which is one less then */
#define JVS_SYNC 0xe0
#define JVS_MARK 0xd0

#define JVS_BROADCAST_ADDRESS 0xff
#define JVS_HOST_ADDRESS 0x00

/* The frame's status */
#define JVS_STATUS_OKAY 1
#define JVS_STATUS_UNKNOWN_COMMAND 2
#define JVS_STATUS_CHECKSUM_ERROR 3
#define JVS_STATUS_RESPONSE_OVERFLOW 4

/* A command's report. There is 4, busy, too. An unknown command has none, and fails the frame. */
#define JVS_REPORT_UNKNOWN_COMMAND 0
#define JVS_REPORT_OKAY 1
#define JVS_REPORT_SIZE_ERROR 2
#define JVS_REPORT_DATA_ERROR 3

/* The commands; not all of them are here. */
enum
{
   JVS_IO_IDENTIFY           = 0x10,
   JVS_COMMAND_REVISION      = 0x11,
   JVS_JVS_REVISION          = 0x12,
   JVS_COMM_VERSION          = 0x13,
   JVS_FEATURE_CHECK         = 0x14,
   JVS_MAIN_ID               = 0x15,

   JVS_SWITCH_INPUT          = 0x20,
   JVS_COIN_INPUT            = 0x21,
   JVS_ANALOG_INPUT          = 0x22,
   JVS_ROTARY_INPUT          = 0x23, /* not here, as the next */
   JVS_KEYCODE_INPUT         = 0x24,
   JVS_SCREEN_POSITION_INPUT = 0x25,
   JVS_MISC_SWITCH_INPUT     = 0x26,

   JVS_REMAINING_PAYOUT      = 0x2e, /* not here */
   JVS_DATA_RETRANSMIT       = 0x2f,
   JVS_COIN_COUNTER_DEC      = 0x30,
   JVS_PAYOUT_COUNTER_INC    = 0x31, /* not here */
   JVS_GENERIC_OUTPUT        = 0x32,
   JVS_ANALOG_OUTPUT         = 0x33, /* not here, as the next */
   JVS_CHARACTER_OUTPUT      = 0x34,
   JVS_COIN_COUNTER_INC      = 0x35,
   JVS_PAYOUT_COUNTER_DEC    = 0x36, /* not here, as the next */
   JVS_GENERIC_OUTPUT_BYTE   = 0x37,
   JVS_GENERIC_OUTPUT_BIT    = 0x38,

   JVS_NAMCO_COMMAND         = 0x70,

   JVS_RESET                 = 0xf0,
   JVS_SET_ADDRESS           = 0xf1,
   JVS_COMM_METHOD_CHANGE    = 0xf2  /* not here */
};

/* The features, each with three parameters */
enum
{
   JVS_FEATURE_SWITCH_INPUT          = 0x01, /* players, buttons, 0 */
   JVS_FEATURE_COIN_INPUT            = 0x02, /* slots, 0, 0 */
   JVS_FEATURE_ANALOG_INPUT          = 0x03, /* channels, bits, 0 */
   JVS_FEATURE_ROTARY_INPUT          = 0x04, /* channels, 0, 0 */
   JVS_FEATURE_KEYCODE_INPUT         = 0x05, /* 0, 0, 0 */
   JVS_FEATURE_SCREEN_POSITION_INPUT = 0x06, /* X-bits, Y-bits, channels */
   JVS_FEATURE_MISC_SWITCH_INPUT     = 0x07, /* SW-MSB, SW-LSB, 0 */

   JVS_FEATURE_CARD_SYSTEM           = 0x10, /* slots, 0, 0 */
   JVS_FEATURE_MEDAL_HOPPER          = 0x11, /* channels, 0, 0 */
   JVS_FEATURE_GENERAL_OUTPUT        = 0x12, /* slots, 0, 0 */
   JVS_FEATURE_ANALOG_OUTPUT         = 0x13, /* channels, 0, 0 */
   JVS_FEATURE_CHARACTER_OUTPUT      = 0x14, /* width, height, type */
   JVS_FEATURE_BACKUP                = 0x15  /* 0, 0, 0 */
};

/* What a model answers with. The features end with a 0.
 * JVS board specs largely sourced from:
 * https://www.arcade-projects.com/threads/jvs-information-extractor.2071/ */
typedef struct jvs_io_info
{
   const char *id;
   u8 features_size;
   u8 features[21];
} jvs_io_info_t;

static const jvs_io_info_t s_infos[] = {
   {
      "namco ltd.;FCA-1;Ver1.01;JPN,Multipurpose + Rotary Encoder", 21,
      /* There are 2 rotary inputs too, left out to avoid unnecessary implementation of them */
      { JVS_FEATURE_SWITCH_INPUT, 1, 16, 0, JVS_FEATURE_COIN_INPUT, 2, 0, 0,
         JVS_FEATURE_ANALOG_INPUT, 7, 0, 0, JVS_FEATURE_GENERAL_OUTPUT, 6, 0, 0,
         JVS_FEATURE_ANALOG_OUTPUT, 4, 0, 0, 0 }
   },
   {
      "SEGA ENTERPRISES,LTD.;I/O BD JVS;837-13551 ;Ver1.00;98/10", 17,
      { JVS_FEATURE_SWITCH_INPUT, 2, 13, 0, JVS_FEATURE_COIN_INPUT, 2, 0, 0,
         JVS_FEATURE_ANALOG_INPUT, 8, 0, 0, JVS_FEATURE_GENERAL_OUTPUT, 6, 0, 0, 0 }
   },
   {
      "SEGA ENTERPRISES,LTD.;837-13844-01 I/O CNTL BD2 ;Ver1.00;99/07", 17,
      { JVS_FEATURE_SWITCH_INPUT, 2, 12, 0, JVS_FEATURE_COIN_INPUT, 2, 0, 0,
         JVS_FEATURE_ANALOG_INPUT, 8, 0, 0, JVS_FEATURE_GENERAL_OUTPUT, 22, 0, 0, 0 }
   }
};

/* What is left of a frame's commands, lent */
typedef struct jvs_request
{
   const u8 *data;
   u32 size;
} jvs_request_t;

/* Of the bytes there are */
static u8 request_byte(jvs_request_t *request)
{
   request->size--;
   return *request->data++;
}

static void request_skip(jvs_request_t *request, u32 count)
{
   request->data += count;
   request->size -= count;
}

/* The response. Bytes past its room are counted but dropped: the frame overflows, and its end cuts
 * it. */

static void response_byte(jvs_io_board_t *board, u8 value)
{
   if (board->response_size < JVS_MAX_RESPONSE_SIZE)
      board->response[board->response_size] = value;
   board->response_size++;
}

static void response_data(jvs_io_board_t *board, const void *data, u32 size)
{
   const u8 *const bytes = (const u8*)data;
   u32 i;
   for (i = 0; i < size; i++)
      response_byte(board, bytes[i]);
}

static void response_u16(jvs_io_board_t *board, u16 value)
{
   response_byte(board, (u8)(value >> 8));
   response_byte(board, (u8)value);
}

static void response_start(jvs_io_board_t *board)
{
   board->response_size = 0;
   response_byte(board, JVS_HOST_ADDRESS);
   response_byte(board, 0); /* Later becomes byte count. */
   response_byte(board, 0); /* Later becomes status code. */
}

static void send_response(jvs_io_board_t *board)
{
   tri_queue_t *const tx = &board->base.tx;
   u32 i;
   tri_queue_write_byte(tx, JVS_SYNC);
   for (i = 0; i < board->response_size; i++)
   {
      const u8 value = board->response[i];
      if (value == JVS_SYNC || value == JVS_MARK)
      {
         tri_queue_write_byte(tx, JVS_MARK);
         tri_queue_write_byte(tx, (u8)(value - 1));
      }
      else
         tri_queue_write_byte(tx, value);
   }
}

static void response_send(jvs_io_board_t *board, u8 status)
{
   u8 checksum = 0;
   u32 i;

   /* The count is of all after it, with the checksum */
   if (board->response_size - 1 > 255)
   {
      status               = JVS_STATUS_RESPONSE_OVERFLOW;
      board->response_size = 3;
   }
   board->response[1] = (u8)(board->response_size - 1);
   board->response[2] = status;
   for (i = 0; i < board->response_size; i++)
      checksum += board->response[i];
   response_byte(board, checksum);
   send_response(board);
}

/* The commands. Each returns its report. */

static u8 switch_input(jvs_io_board_t *board, jvs_request_t *request)
{
   u32 players, bytes, player, i;
   if (request->size < 2)
      return JVS_REPORT_SIZE_ERROR;
   players = request_byte(request);
   bytes   = request_byte(request);

   response_byte(board, board->ports->system_inputs);
   /* Zeros if the game requests more inputs than we have (unlikely). */
   for (player = 0; player < players; player++)
      for (i = 0; i < bytes; i++)
         response_byte(board, player < TRI_PLAYERS && i < TRI_SWITCH_INPUT_BYTES
               ? board->ports->switch_inputs[player][i] : 0);
   return JVS_REPORT_OKAY;
}

static u8 analog_input(jvs_io_board_t *board, jvs_request_t *request)
{
   u32 channels, i;
   if (request->size < 1)
      return JVS_REPORT_SIZE_ERROR;
   channels = request_byte(request);
   for (i = 0; i < channels; i++)
      response_u16(board, i < TRI_ANALOG_INPUTS
            ? board->ports->analog_inputs[i] : TRI_ANALOG_NEUTRAL);
   return JVS_REPORT_OKAY;
}

static u8 coin_input(jvs_io_board_t *board, jvs_request_t *request)
{
   u32 slots, i;
   if (request->size < 1)
      return JVS_REPORT_SIZE_ERROR;
   slots = request_byte(request);
   /* The top 2 bits are the slot's condition: 0 is normal, 1 a jam, 2 a disconnected counter and 3
    * busy. The bottom 14 bits are its count. */
   for (i = 0; i < slots; i++)
      response_u16(board, i < TRI_COIN_SLOTS ? board->coin_counts[i] & 0x3fff : 2u << 14);
   return JVS_REPORT_OKAY;
}

static u8 change_coins(jvs_io_board_t *board, jvs_request_t *request, bool is_decrease)
{
   u32 slot;
   s32 amount;
   if (request->size < 3)
      return JVS_REPORT_SIZE_ERROR;
   slot   = request_byte(request);
   amount = request_byte(request) << 8;
   amount |= request_byte(request);
   if (is_decrease)
      amount = -amount;
   common_log(TRI_LOG_JVSIO(COMMON_LOG_LNOTICE), "CoinCounter: slot:%u adjustment:%d", slot,
         amount);
   if (slot < TRI_COIN_SLOTS)
   {
      const s32 count          = board->coin_counts[slot] + amount;
      board->coin_counts[slot] = (u16)(count < 0 ? 0 : count > 0x3fff ? 0x3fff : count);
   }
   return JVS_REPORT_OKAY;
}

static u8 generic_output(jvs_io_board_t *board, jvs_request_t *request)
{
   u32 count;
   if (request->size < 1)
      return JVS_REPORT_SIZE_ERROR;
   count = request_byte(request);
   if (request->size < count)
      return JVS_REPORT_SIZE_ERROR;
   if (TRI_HAS_DEBUG)
   {
      const common_log_text_t text = common_bytes_to_hex_string(request->data, count);
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LDEBUG), "GenericOutput: %s", text.str);
   }
   tri_ports_set_generic_outputs(board->ports, request->data, count);
   request_skip(request, count);
   return JVS_REPORT_OKAY;
}

static u8 namco_command(jvs_io_board_t *board, jvs_request_t *request)
{
   u8 command;
   if (request->size < 1)
      return JVS_REPORT_SIZE_ERROR;
   command = request_byte(request);
   if (command != 0x18)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Unknown NAMCO_COMMAND: %02x",
            (unsigned)command);
      return JVS_REPORT_DATA_ERROR;
   }
   if (request->size < 4)
      return JVS_REPORT_SIZE_ERROR;
   common_log(TRI_LOG_JVSIO(COMMON_LOG_LINFO), "NAMCO_COMMAND(%02x): %02x%02x%02x%02x",
         (unsigned)command, (unsigned)request->data[0], (unsigned)request->data[1],
         (unsigned)request->data[2], (unsigned)request->data[3]);
   request_skip(request, 4);
   response_byte(board, 0xff);
   return JVS_REPORT_OKAY;
}

static u8 run_command(jvs_io_board_t *board, u8 command, jvs_request_t *request)
{
   const jvs_io_info_t *const info = &s_infos[board->model];
   switch (command)
   {
      case JVS_IO_IDENTIFY:
         response_data(board, info->id, (u32)strlen(info->id) + 1);
         return JVS_REPORT_OKAY;
      case JVS_COMMAND_REVISION:
         response_byte(board, 0x11);
         return JVS_REPORT_OKAY;
      case JVS_JVS_REVISION:
         response_byte(board, 0x20);
         return JVS_REPORT_OKAY;
      case JVS_COMM_VERSION:
         response_byte(board, 0x10);
         return JVS_REPORT_OKAY;
      case JVS_FEATURE_CHECK:
         response_data(board, info->features, info->features_size);
         return JVS_REPORT_OKAY;
      case JVS_MAIN_ID:
      {
         const u8 *const end = request->size
            ? (const u8*)memchr(request->data, 0, request->size) : NULL;
         if (!end)
            return JVS_REPORT_DATA_ERROR;
         common_log(TRI_LOG_JVSIO(COMMON_LOG_LINFO), "MainID: %s", (const char*)request->data);
         request_skip(request, (u32)(end - request->data) + 1);
         return JVS_REPORT_OKAY;
      }
      case JVS_SWITCH_INPUT:
         return switch_input(board, request);
      case JVS_COIN_INPUT:
         return coin_input(board, request);
      case JVS_ANALOG_INPUT:
         return analog_input(board, request);
      case JVS_COIN_COUNTER_DEC:
      case JVS_COIN_COUNTER_INC:
         return change_coins(board, request, command == JVS_COIN_COUNTER_DEC);
      case JVS_GENERIC_OUTPUT:
         return generic_output(board, request);
      case JVS_NAMCO_COMMAND:
         if (board->model == JVS_IO_NAMCO_FCA)
            return namco_command(board, request);
         break;
      default:
         break;
   }
   return JVS_REPORT_UNKNOWN_COMMAND;
}

/* The frames */

static void run_broadcast(jvs_io_board_t *board, jvs_request_t *request)
{
   static const u8 no_outputs[TRI_GENERIC_OUTPUT_BYTES] = { 0, 0, 0, 0 };
   u8 command, value;

   if (request->size < 1)
      return;
   command = request_byte(request);
   if (command != JVS_RESET && command != JVS_SET_ADDRESS)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Unknown broadcast command: %02x",
            (unsigned)command);
      return;
   }
   if (request->size < 1)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Broadcast command %02x has no parameter",
            (unsigned)command);
      return;
   }
   value = request_byte(request);

   if (command == JVS_RESET)
   {
      if (value == 0xd9)
      {
         common_log(TRI_LOG_JVSIO(COMMON_LOG_LNOTICE), "Reset");
         board->address = 0;
         board->ports->status_switches[1] |= 0x01; /* Update "sense" line. */
      }
      /* TODO: Does the real hardware reset coin counts ? */
      tri_ports_set_generic_outputs(board->ports, no_outputs, sizeof(no_outputs));
      board->response_size = 0;
      return;
   }

   /* Note: We don't currently support daisy chaining.
    * This message would otherwise be conditionally ignored. */
   common_log(TRI_LOG_JVSIO(COMMON_LOG_LINFO), "SetAddress: %u", (unsigned)value);
   board->address = value;
   board->ports->status_switches[1] &= ~0x01u; /* Update "sense" line. */
   response_start(board);
   response_byte(board, JVS_REPORT_OKAY);
   response_send(board, JVS_STATUS_OKAY);
}

static void run_commands(jvs_io_board_t *board, jvs_request_t *request)
{
   u8 status = JVS_STATUS_OKAY;
   u8 report = JVS_REPORT_OKAY;

   if (request->size > 0 && request->data[0] == JVS_DATA_RETRANSMIT)
   {
      request_skip(request, 1);
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LINFO), "DataRetransmit");
      send_response(board);
      return;
   }

   response_start(board);
   while (request->size > 0 && report == JVS_REPORT_OKAY)
   {
      const u32 report_index = board->response_size;
      const u8 command       = request_byte(request);
      response_byte(board, 0); /* Later becomes the report. */
      report = run_command(board, command, request);
      if (report == JVS_REPORT_UNKNOWN_COMMAND)
         status = JVS_STATUS_UNKNOWN_COMMAND;
      else if (report_index < JVS_MAX_RESPONSE_SIZE)
         board->response[report_index] = report;
      if (report != JVS_REPORT_OKAY)
         common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Command %02x failed: status %u, report %u",
               (unsigned)command, (unsigned)status, (unsigned)report);
   }
   response_send(board, status);
}

/* That many bytes without the escapes, from what is there; how many bytes they were with them, or 0
 * where there are not that many yet */
static u32 unescape(const u8 *in, u32 in_size, u8 *out, u32 out_size)
{
   u32 position = 0;
   u32 i;
   for (i = 0; i < out_size; i++)
   {
      if (position < in_size && in[position] != JVS_MARK)
         out[i] = in[position++];
      else if (in_size - position >= 2)
      {
         out[i]    = (u8)(in[position + 1] + 1);
         position += 2;
      }
      else
         return 0;
   }
   return position;
}

/* The next frame of the stream; false where all of it is not there yet */
static bool run_frame(jvs_io_board_t *board)
{
   tri_queue_t *const rx = &board->base.rx;
   const u8 *const bytes = tri_queue_bytes(rx);
   const u32 available   = tri_queue_count(rx);
   /* The destination, the size of all after it, and that, of which the last is a checksum */
   u8 frame[2 + 255];
   u32 header_size, payload_size, frame_size, i;
   jvs_request_t request;
   u8 checksum = 0;

   if (available == 0)
      return false;
   if (bytes[0] != JVS_SYNC)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Expected JVSIO_SYNC");
      tri_queue_consume(rx, 1);
      return true;
   }
   header_size = unescape(bytes + 1, available - 1, frame, 2);
   if (header_size == 0)
      return false;
   payload_size = frame[1];
   frame_size   = 1 + header_size;
   if (payload_size)
   {
      const u32 size = unescape(bytes + frame_size, available - frame_size, frame + 2,
            payload_size);
      if (size == 0)
         return false;
      frame_size += size;
   }
   tri_queue_consume(rx, frame_size);
   if (payload_size == 0)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Empty payload");
      return true;
   }

   for (i = 0; i <= payload_size; i++)
      checksum += frame[i];
   if (checksum != frame[payload_size + 1])
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LERROR), "Bad checksum");
      response_start(board);
      response_send(board, JVS_STATUS_CHECKSUM_ERROR);
      return true;
   }

   request.data = frame + 2;
   request.size = payload_size - 1;
   if (frame[0] == JVS_BROADCAST_ADDRESS)
      run_broadcast(board, &request);
   else if (frame[0] == board->address)
      run_commands(board, &request);
   else
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LWARNING), "Unexpected destination node: 0x%02x",
            (unsigned)frame[0]);
   if (request.size > 0)
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LWARNING), "Excess request bytes: %u", request.size);
   return true;
}

void jvs_io_board_update(jvs_io_board_t *board)
{
   u32 i;
   for (i = 0; i < TRI_COIN_SLOTS; i++)
   {
      const bool is_inserted = board->ports->coin_inputs[i];
      if (is_inserted && !board->coin_states[i])
         board->coin_counts[i]++;
      board->coin_states[i] = is_inserted;
   }
   while (run_frame(board))
      ;
}

void jvs_io_board_do_state(jvs_io_board_t *board, struct pointer_wrap *p)
{
   u32 i;
   tri_serial_do_queues(&board->base, p);
   POINTER_WRAP_DO(p, board->address);
   POINTER_WRAP_DO(p, board->response_size);
   if (board->response_size > JVS_MAX_RESPONSE_SIZE)
   {
      board->response_size = 0;
      p->mode              = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, board->response, board->response_size);
   POINTER_WRAP_DO(p, board->coin_counts);
   for (i = 0; i < TRI_COIN_SLOTS; i++)
      pointer_wrap_do_bool(p, &board->coin_states[i]);
}

jvs_io_board_t *jvs_io_board_new(jvs_io_model_t model, tri_ports_t *ports)
{
   jvs_io_board_t *const board = (jvs_io_board_t*)calloc(1, sizeof(*board));
   if (!board)
      abort();
   board->base.kind = TRI_SERIAL_JVS_IO_BOARD;
   board->model     = model;
   board->ports     = ports;
   return board;
}
