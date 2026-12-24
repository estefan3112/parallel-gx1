/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI_DeviceAMBaseboard.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/MagCard/MagneticCardReader.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/Triforce/DeckReader.h"
#include "Core/HW/Triforce/FZeroAX.h"
#include "Core/HW/Triforce/ICCardReader.h"
#include "Core/HW/Triforce/IOPorts.h"
#include "Core/HW/Triforce/JVSIO.h"
#include "Core/HW/Triforce/MarioKartGP.h"
#include "Core/HW/Triforce/SerialDevice.h"
#include "Core/HW/Triforce/Touchscreen.h"

/* A response is a status, the size of the rest, that, and a checksum at the end of the buffer */
#define BB_RESPONSE_HEADER_SIZE 2u
#define BB_RESPONSE_END (SI_BUFFER_SIZE - 1u)

/* A request's commands, each answered with its number and the size of what follows */
enum
{
   BB_STATUS_SWITCHES = 0x10,
   BB_SERIAL_NUMBER   = 0x11,
   BB_UNKNOWN_12      = 0x12,
   BB_UNKNOWN_14      = 0x14,
   BB_FIRM_VERSION    = 0x15,
   BB_FPGA_VERSION    = 0x16,
   BB_REGION_SETTINGS = 0x1f,
   BB_UNKNOWN_21      = 0x21,
   BB_UNKNOWN_22      = 0x22,
   BB_UNKNOWN_23      = 0x23,
   BB_UNKNOWN_24      = 0x24,
   BB_SERIAL_A        = 0x31,
   BB_SERIAL_B        = 0x32,
   BB_JVS_IO_A        = 0x40,
   BB_JVS_IO_B        = 0x41,
   BB_UNKNOWN_60      = 0x60
};

/* This value prevents F-Zero AX mag card breakage.
 * It's now used for serial port reads in general.
 * TODO: Verify how the hardware actually works. */
#define BB_SERIAL_MAX_READ_SIZE 0x1fu

typedef struct am_baseboard
{
   si_device_t base; /* first */

   /* Reply has to be delayed due a bug in the parser */
   u8 responses[2][SI_BUFFER_SIZE];
   u8 response_index;

   tri_ports_t ports;
   jvs_io_board_t *jvs_io_board; /* owned, as the next two */
   tri_serial_t *serial_a;       /* NULL where the game has none, as the next */
   tri_serial_t *serial_b;
} am_baseboard_t;

/* What is left of a request, and the response so far */
typedef struct bb_exchange
{
   const u8 *in;
   const u8 *in_end;
   u8 *out;
   u32 out_size;
} bb_exchange_t;

/* Whether there are that many bytes left of the request, and that much room in the response. The
 * rest of the request is passed over where there are not. */
static bool has_bytes(bb_exchange_t *exchange, u32 num_in, u32 num_out, u32 command)
{
   const u32 in_left  = (u32)(exchange->in_end - exchange->in);
   const u32 out_left = BB_RESPONSE_END - exchange->out_size;
   if (num_in <= in_left && num_out <= out_left)
      return true;
   common_log(TRI_LOG_AMBB(COMMON_LOG_LERROR),
         "GC-AM: overflow in command %02x: %u bytes of %u left, response of %u with room for %u",
         command, num_in, in_left, num_out, out_left);
   exchange->in = exchange->in_end;
   return false;
}

/* A response there is room for */
static void respond(bb_exchange_t *exchange, u32 command, const void *data, u32 size)
{
   u8 *const out = exchange->out + exchange->out_size;
   out[0]        = (u8)command;
   out[1]        = (u8)size;
   if (size)
      memcpy(out + 2, data, size);
   exchange->out_size += 2 + size;
}

/* The request's next bytes with their size before them, lent; NULL where they are not all there */
static const u8 *sized_bytes(bb_exchange_t *exchange, u32 command, u32 *size)
{
   const u8 *data;
   if (!has_bytes(exchange, 1, 0, command))
      return NULL;
   *size = *exchange->in++;
   if (!has_bytes(exchange, *size, 0, command))
      return NULL;
   data = exchange->in;
   exchange->in += *size;
   return data;
}

/* What a device has sent, up to max_size of it, right from its stream */
static void read_device(bb_exchange_t *exchange, tri_serial_t *device, u32 command, u32 max_size)
{
   u32 size = tri_queue_count(&device->tx);
   if (size > max_size)
      size = max_size;
   if (size == 0 || !has_bytes(exchange, 0, size + 2, command))
      return;
   respond(exchange, command, tri_queue_bytes(&device->tx), size);
   tri_queue_consume(&device->tx, size);
}

static void run_jvs_io(am_baseboard_t *board, bb_exchange_t *exchange, u32 command)
{
   tri_serial_t *const device = &board->jvs_io_board->base;
   u32 size;
   const u8 *const data = sized_bytes(exchange, command, &size);
   if (!data)
      return;
   tri_queue_write(&device->rx, data, size);
   jvs_io_board_update(board->jvs_io_board);
   size = tri_queue_count(&device->tx);
   if (size + 2 > BB_RESPONSE_END - BB_RESPONSE_HEADER_SIZE)
   {
      /* It is sent whole, and so never could be: it would be in the way of all after it */
      common_log(TRI_LOG_AMBB(COMMON_LOG_LERROR), "GC-AM: JVS-IO response too long: %u", size);
      tri_queue_consume(&device->tx, size);
      return;
   }
   read_device(exchange, device, command, size);
}

/* The commands that are only answered, by how many bytes they have, or are not known */
static void run_command(bb_exchange_t *exchange, u32 command)
{
   /* The region's flags are Japan's with 01 fe, the USA's with 02 fd and those for export with
    * 03 fc. SegaBoot uses them for region checks (dev mode skips this check). In some games this
    * also controls the displayed language. */
   static const u8 region[0x14] = {
      0x00, 0x00, 0x30, 0x00, 0x02, 0xfd, 0x00, 0x00,
      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
   };
   static const struct
   {
      u8 command;
      u8 in_size;
      u8 is_answered;
      u8 out_size;
      const void *out;
   } answers[] = {
      { BB_SERIAL_NUMBER, 1, 1, 16, "AADE-01B98394904" },
      { BB_UNKNOWN_12, 2, 1, 0, "" },
      { BB_UNKNOWN_14, 2, 1, 0, "" },
      { BB_FIRM_VERSION, 1, 1, 2, "\x00\x26" }, /* 00.26 */
      { BB_FPGA_VERSION, 1, 1, 2, "\x07\x06" }, /* 07.06 */
      { BB_REGION_SETTINGS, 5, 1, sizeof(region), region },
      /* Always sends three bytes even though size is set to two */
      { BB_UNKNOWN_21, 4, 0, 0, "" },
      { BB_UNKNOWN_23, 2, 1, 0, "" },
      { BB_UNKNOWN_24, 2, 1, 0, "" }
   };
   u32 i;

   for (i = 0; i < sizeof(answers) / sizeof(answers[0]); i++)
   {
      if (answers[i].command != command)
         continue;
      if (!has_bytes(exchange, answers[i].in_size,
               answers[i].is_answered ? 2u + answers[i].out_size : 0, command))
         return;
      if (TRI_HAS_DEBUG)
      {
         const common_log_text_t text = common_bytes_to_hex_string(exchange->in,
               answers[i].in_size);
         common_log(TRI_LOG_AMBB(COMMON_LOG_LDEBUG), "GC-AM: Command %02x: %s", command,
               text.str);
      }
      exchange->in += answers[i].in_size;
      if (answers[i].is_answered)
         respond(exchange, command, answers[i].out, answers[i].out_size);
      return;
   }

   /* Its bytes are taken for commands */
   if (has_bytes(exchange, 5, 0, command))
      common_log(TRI_LOG_AMBB(COMMON_LOG_LERROR),
            "GC-AM: Command %02x (unknown) %02x %02x %02x %02x %02x", command,
            (unsigned)exchange->in[0], (unsigned)exchange->in[1], (unsigned)exchange->in[2],
            (unsigned)exchange->in[3], (unsigned)exchange->in[4]);
}

static void run_commands(am_baseboard_t *board, bb_exchange_t *exchange)
{
   while (exchange->in < exchange->in_end)
   {
      const u32 command = *exchange->in++;
      switch (command)
      {
         case BB_STATUS_SWITCHES:
            if (has_bytes(exchange, 1, 2 + TRI_STATUS_SWITCH_BYTES, command))
            {
               exchange->in++;
               respond(exchange, command, board->ports.status_switches, TRI_STATUS_SWITCH_BYTES);
            }
            break;
         case BB_SERIAL_A:
         case BB_SERIAL_B:
         {
            tri_serial_t *const device = command == BB_SERIAL_A
               ? board->serial_a : board->serial_b;
            u32 size;
            const u8 *const data = sized_bytes(exchange, command, &size);
            if (data && device)
               tri_queue_write(&device->rx, data, size);
            break;
         }
         case BB_JVS_IO_A:
         case BB_JVS_IO_B:
            run_jvs_io(board, exchange, command);
            break;
         /* Not answered. These have a size, and at least that many bytes. */
         case BB_UNKNOWN_22: /* Always sends six bytes */
         case BB_UNKNOWN_60:
            if (has_bytes(exchange, command == BB_UNKNOWN_22 ? 7 : 3, 0, command))
            {
               u32 size;
               sized_bytes(exchange, command, &size);
            }
            break;
         default:
            run_command(exchange, command);
            break;
      }
   }
}

static int run_request(am_baseboard_t *board, u8 *buffer, int request_length)
{
   u8 *const out        = board->responses[board->response_index];
   const u32 in_size    = buffer[1];
   tri_serial_t *device = board->serial_a;
   bb_exchange_t exchange;
   u8 sum = 0;
   u32 i;

   if (2 + (int)in_size > request_length)
   {
      common_log(TRI_LOG_AMBB(COMMON_LOG_LERROR),
            "Bad command_length: %u for request_length: %d", in_size, request_length);
      return -1;
   }
   exchange.in       = buffer + 2;
   exchange.in_end   = exchange.in + in_size;
   exchange.out      = out;
   exchange.out_size = BB_RESPONSE_HEADER_SIZE;
   run_commands(board, &exchange);

   /* The devices are updated and read regardless of the game having just written to them. */
   for (i = 0; i < 2; i++)
   {
      if (device)
      {
         tri_serial_update(device);
         read_device(&exchange, device, i == 0 ? BB_SERIAL_A : BB_SERIAL_B,
               BB_SERIAL_MAX_READ_SIZE);
      }
      device = board->serial_b;
   }

   out[0] = 0x01; /* Status code ? */
   out[1] = (u8)(exchange.out_size - BB_RESPONSE_HEADER_SIZE);
   memset(out + exchange.out_size, 0, BB_RESPONSE_END - exchange.out_size);
   for (i = 0; i < exchange.out_size; i++)
      sum += out[i];
   out[BB_RESPONSE_END] = (u8)~sum;
   if (TRI_HAS_DEBUG)
   {
      const common_log_text_t text = common_hex_dump(out, SI_BUFFER_SIZE);
      common_log(TRI_LOG_AMBB(COMMON_LOG_LDEBUG), "Command response: %s", text.str);
   }

   /* The one before it is returned, if there is one. */
   board->response_index ^= 1;
   if (board->responses[board->response_index][0] == 0x00)
      return 0;
   memcpy(buffer, board->responses[board->response_index], SI_BUFFER_SIZE);
   return SI_BUFFER_SIZE;
}

int am_baseboard_run_buffer(si_device_t *device, u8 *buffer, int request_length)
{
   am_baseboard_t *const board        = (am_baseboard_t*)device;
   const serial_interface_t *const si = core_system_serial_interface(device->system);
   u32 baseboards                     = 0;
   int i;

   for (i = 0; i < SI_MAX_CHANNELS; i++)
      if (si_device_type(si, i) == SIDEVICE_AM_BASEBOARD)
         baseboards |= 1u << i;
   tri_ports_update(&board->ports, baseboards);
   switch (buffer[0])
   {
      case SI_COMMAND_STATUS:
         return si_respond_id(buffer, SI_ID_AM_BASEBOARD | 0x100);
      case SI_COMMAND_AM_BASEBOARD:
         return run_request(board, buffer, request_length);
      default:
         common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown SI command (0x%08x)",
               (unsigned)buffer[0]);
         common_msg_alert(SI_ALERT, "SI: Unknown command");
         return -1;
   }
}

si_device_t *am_baseboard_new(const si_device_t *base)
{
   am_baseboard_t *const board = (am_baseboard_t*)calloc(1, sizeof(*board));
   tri_ports_t *ports;
   jvs_io_model_t model = JVS_IO_SEGA_837_13551; /* where the game's own is not known */
   if (!board)
      abort();
   board->base = *base;
   ports       = &board->ports;
   tri_ports_init(ports, am_mediaboard_game_type());

   switch (ports->game)
   {
      case AM_GAME_F_ZERO_AX:
         /* This board enables DX mode on AX machines.
          * All this does is enable the chair motion. */
         model           = JVS_IO_SEGA_837_13844;
         board->serial_b = &mag_card_reader_new(TRI_SERIAL_MAG_CARD_READER_BR)->base;
         /* fall through */
      case AM_GAME_F_ZERO_AX_MONSTER:
         ports->f_zero_wheel = f_zero_wheel_new();
         board->serial_a     = &ports->f_zero_wheel->base;
         break;
      case AM_GAME_MARIO_KART_GP:
      case AM_GAME_MARIO_KART_GP2:
         model                   = JVS_IO_NAMCO_FCA;
         ports->mario_kart_wheel = mario_kart_wheel_new();
         board->serial_a         = &ports->mario_kart_wheel->base;
         board->serial_b         = &mag_card_reader_new(TRI_SERIAL_MAG_CARD_READER_LR)->base;
         break;
      case AM_GAME_VIRTUA_STRIKER_4:
      case AM_GAME_VIRTUA_STRIKER_4_2006:
      case AM_GAME_GEKITOU_PRO_YAKYUU:
         ports->card_readers[0] = ic_card_reader_new(0);
         ports->card_readers[1] = ic_card_reader_new(1);
         board->serial_a        = &ports->card_readers[0]->base;
         board->serial_b        = &ports->card_readers[1]->base;
         break;
      case AM_GAME_KEY_OF_AVALON:
      {
         deck_reader_t *const reader = deck_reader_new();
         ports->card_readers[0]      = &reader->ic_card_reader;
         board->serial_a             = &reader->base;
         board->serial_b             = touchscreen_new();
         break;
      }
      default:
         break;
   }
   board->jvs_io_board = jvs_io_board_new(model, ports);
   return &board->base;
}

void am_baseboard_deinit(si_device_t *device)
{
   am_baseboard_t *const board = (am_baseboard_t*)device;
   tri_serial_free(board->serial_b);
   tri_serial_free(board->serial_a);
   tri_serial_free(&board->jvs_io_board->base);
}

void am_baseboard_do_state(si_device_t *device, struct pointer_wrap *p)
{
   am_baseboard_t *const board = (am_baseboard_t*)device;
   POINTER_WRAP_DO(p, board->responses);
   POINTER_WRAP_DO(p, board->response_index);
   board->response_index &= 1;
   tri_ports_do_state(&board->ports, p);
   jvs_io_board_do_state(board->jvs_io_board, p);
   if (board->serial_a)
      tri_serial_do_state(board->serial_a, p);
   if (board->serial_b)
      tri_serial_do_state(board->serial_b, p);
}
