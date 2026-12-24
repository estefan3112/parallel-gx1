/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Triforce/IOPorts.h"

#include <string.h>

#include "Common/BitUtils.h"
#include "Common/PointerWrap.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/Triforce/FZeroAX.h"
#include "Core/HW/Triforce/ICCardReader.h"
#include "Core/HW/Triforce/MarioKartGP.h"

/* In the first generic outputs of the games with card slots */
#define SLOT_A_LOCK 0x40
#define SLOT_B_LOCK 0x10
/* In Virtua Striker 4 2006's */
#define SLOT_A_EJECT 0x80
#define SLOT_B_EJECT 0x20

/* The bit that a pad's button is */
typedef struct tri_button
{
   u16 button;
   u8 byte;
   u8 bit;
} tri_button_t;

#define TRI_COUNT(array) (sizeof(array) / sizeof((array)[0]))

static void press_buttons(u8 *switches, const GCPadStatus *pad, const tri_button_t *buttons,
      u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
      if (pad->button & buttons[i].button)
         switches[buttons[i].byte] |= buttons[i].bit;
}

void tri_ports_init(tri_ports_t *ports, am_game_type_t game)
{
   memset(ports, 0, sizeof(*ports));
   ports->game               = game;
   ports->status_switches[0] = 0xff;
   ports->status_switches[1] = 0xff;
   ports->seat_reply         = 0xf0;
}

/* What every game has. Test/Service input is also possible with the status switches (0x80 and 0x40
 * of the first, cleared), but we handle them via JVS IO instead. */
static void update_common(tri_ports_t *ports, u32 player, const GCPadStatus *pad)
{
   if (pad->switches & SWITCH_TEST)
   {
      if (am_mediaboard_has_test_menu())
         ports->system_inputs |= 0x80;
      else
      {
         /* Trying to access the test menu without SegaBoot present will cause a crash. */
         common_log(TRI_LOG_USER, "Test menu is disabled due to missing SegaBoot.");
      }
   }
   if (pad->switches & SWITCH_SERVICE)
      ports->switch_inputs[player][0] |= 0x40;
   if (pad->switches & SWITCH_COIN)
      ports->coin_inputs[player] = true;
}

static void update_virtua_striker_3(tri_ports_t *ports, const GCPadStatus *pads)
{
   static const tri_button_t buttons[] = {
      { PAD_BUTTON_START, 0, 0x80 },
      { PAD_BUTTON_UP, 0, 0x20 },
      { PAD_BUTTON_DOWN, 0, 0x10 },
      { PAD_BUTTON_LEFT, 0, 0x08 },
      { PAD_BUTTON_RIGHT, 0, 0x04 },
      { PAD_BUTTON_X, 0, 0x02 }, /* Long Pass */
      { PAD_BUTTON_B, 0, 0x01 }, /* Shoot */
      { PAD_BUTTON_A, 1, 0x80 }  /* Short Pass */
   };
   u32 i;
   for (i = 0; i < TRI_PLAYERS; i++)
      press_buttons(ports->switch_inputs[i], &pads[i], buttons, TRI_COUNT(buttons));
}

/* Both Virtua Striker 4 and its 2006 version */
static void update_virtua_striker_4(tri_ports_t *ports, const GCPadStatus *pads)
{
   static const tri_button_t buttons[] = {
      { PAD_BUTTON_START, 0, 0x80 },
      { PAD_BUTTON_LEFT, 0, 0x20 },  /* Tactics (U) */
      { PAD_BUTTON_UP, 0, 0x08 },    /* Tactics (M) */
      { PAD_BUTTON_RIGHT, 0, 0x04 }, /* Tactics (D) */
      { PAD_BUTTON_A, 0, 0x02 },     /* Short Pass */
      { PAD_BUTTON_X, 0, 0x01 },     /* Long Pass */
      { PAD_BUTTON_B, 1, 0x80 },     /* Shoot */
      { PAD_BUTTON_Y, 1, 0x40 }      /* Dash */
   };
   ic_card_reader_t *const *const readers = ports->card_readers;
   u32 i;

   /* FYI: VS4 and VS4_2006 won't accept cards when both are presented at the same time. It expects
    * to load and lock one before the second is inserted. */
   if (ports->generic_outputs[0] & SLOT_A_LOCK)
   {
      /* If slot A is locked, insert slot B. */
      if (ic_card_reader_is_ready(readers[1]))
         ic_card_reader_insert(readers[1]);
   }
   else if (!(ports->generic_outputs[0] & SLOT_B_LOCK))
   {
      /* If slot A is unlocked, remove slot B if unlocked. */
      ic_card_reader_eject(readers[1]);
   }

   /* Insert slot A. */
   if (ic_card_reader_is_ready(readers[0]))
      ic_card_reader_insert(readers[0]);

   for (i = 0; i < TRI_PLAYERS; i++)
   {
      u8 *const switches = ports->switch_inputs[i];
      /* A card presence switch, and some kind of "eject" sensor. */
      common_set_bit(&switches[0], 4, ic_card_reader_has_card(readers[i]));
      common_set_bit(&switches[1], 5, ic_card_reader_is_ejecting(readers[i]));
      press_buttons(switches, &pads[i], buttons, TRI_COUNT(buttons));

      /* Movement */
      ports->analog_inputs[2 * i]     = common_expand_u16((u16)(0xff - pads[i].stickY), 8);
      ports->analog_inputs[2 * i + 1] = common_expand_u16(pads[i].stickX, 8);
   }
}

static void update_gekitou(tri_ports_t *ports, const GCPadStatus *pads)
{
   static const tri_button_t buttons[] = {
      { PAD_BUTTON_START, 0, 0x80 },
      { PAD_BUTTON_UP, 0, 0x20 },
      { PAD_BUTTON_DOWN, 0, 0x10 },
      { PAD_BUTTON_LEFT, 0, 0x08 },
      { PAD_BUTTON_RIGHT, 0, 0x04 },
      { PAD_BUTTON_A, 0, 0x02 }, /* B */
      { PAD_BUTTON_B, 0, 0x01 }, /* A */
      { PAD_TRIGGER_L, 1, 0x80 } /* Gekitou */
   };
   u32 i;
   for (i = 0; i < TRI_PLAYERS; i++)
   {
      ic_card_reader_t *const reader = ports->card_readers[i];
      /* Gekitou isn't as picky as VS4. We can insert cards whenever. */
      if (ic_card_reader_is_ready(reader))
         ic_card_reader_insert(reader);
      /* A card presence switch. */
      common_set_bit(&ports->switch_inputs[i][1], 6, ic_card_reader_has_card(reader));
      press_buttons(ports->switch_inputs[i], &pads[i], buttons, TRI_COUNT(buttons));
   }
}

static void update_key_of_avalon(tri_ports_t *ports, const GCPadStatus *pad)
{
   static const tri_button_t buttons[] = {
      { PAD_BUTTON_START, 0, 0x80 }, /* Debug On */
      { PAD_BUTTON_B, 0, 0x08 },     /* Switch 2 */
      { PAD_BUTTON_A, 0, 0x04 }      /* Switch 1 */
   };
   ic_card_reader_t *const reader = ports->card_readers[0];

   /* The card is removed after so many checks for it. Note that the game sometimes does a few when
    * it still wants a card. */
   if (reader->insert_check_count >= 10)
      ic_card_reader_eject(reader);
   if (ic_card_reader_is_ready(reader))
      ic_card_reader_insert(reader);
   press_buttons(ports->switch_inputs[0], pad, buttons, TRI_COUNT(buttons));
}

void tri_ports_update(tri_ports_t *ports, u32 baseboards)
{
   GCPadStatus pads[TRI_PLAYERS];
   u32 i;

   ports->system_inputs = 0;
   memset(ports->switch_inputs, 0, sizeof(ports->switch_inputs));
   memset(ports->coin_inputs, 0, sizeof(ports->coin_inputs));
   for (i = 0; i < TRI_ANALOG_INPUTS; i++)
      ports->analog_inputs[i] = TRI_ANALOG_NEUTRAL;

   for (i = 0; i < TRI_PLAYERS; i++)
   {
      pads[i] = pad_get_status((int)i);
      if (baseboards & (1u << i))
         update_common(ports, i, &pads[i]);
   }

   switch (ports->game)
   {
      case AM_GAME_F_ZERO_AX:
         f_zero_update_ports(ports, &pads[0]);
         f_zero_update_seat(ports);
         break;
      case AM_GAME_F_ZERO_AX_MONSTER:
         f_zero_update_ports(ports, &pads[0]);
         f_zero_update_monster(ports);
         break;
      case AM_GAME_MARIO_KART_GP:
      case AM_GAME_MARIO_KART_GP2:
         mario_kart_update_ports(ports, &pads[0]);
         break;
      case AM_GAME_VIRTUA_STRIKER_3:
         update_virtua_striker_3(ports, pads);
         break;
      case AM_GAME_VIRTUA_STRIKER_4:
      case AM_GAME_VIRTUA_STRIKER_4_2006:
         update_virtua_striker_4(ports, pads);
         break;
      case AM_GAME_GEKITOU_PRO_YAKYUU:
         update_gekitou(ports, pads);
         break;
      case AM_GAME_KEY_OF_AVALON:
         update_key_of_avalon(ports, &pads[0]);
         break;
      default:
         break;
   }
}

void tri_log_leds(const tri_led_t *leds, u32 count, u8 bits_set, u8 bits_cleared)
{
   u32 i;
   for (i = 0; i < count; i++)
      if ((bits_set | bits_cleared) & leds[i].bit)
         common_log(TRI_LOG_JVSIO(COMMON_LOG_LINFO), "JVS-IO: %s: %s", leds[i].name,
               (bits_set & leds[i].bit) ? "ON" : "OFF");
}

static void outputs_changed(tri_ports_t *ports, const u8 *bits_set, const u8 *bits_cleared)
{
   static const tri_led_t locks[] = {
      { SLOT_A_LOCK, "Slot 1 lock" },
      { SLOT_B_LOCK, "Slot 2 lock" }
   };
   u8 ejected = 0;

   switch (ports->game)
   {
      case AM_GAME_F_ZERO_AX:
      case AM_GAME_F_ZERO_AX_MONSTER:
         f_zero_outputs_changed(bits_set, bits_cleared);
         return;
      case AM_GAME_MARIO_KART_GP:
      case AM_GAME_MARIO_KART_GP2:
         mario_kart_outputs_changed(ports->mario_kart_wheel, bits_set, bits_cleared);
         return;
      case AM_GAME_VIRTUA_STRIKER_4:
         /* Ejects with a command of the reader's */
         break;
      case AM_GAME_VIRTUA_STRIKER_4_2006:
         /* Triggers card ejection here */
         ejected = (u8)((bits_set[0] & SLOT_A_EJECT ? SLOT_A_LOCK : 0)
               | (bits_set[0] & SLOT_B_EJECT ? SLOT_B_LOCK : 0));
         break;
      case AM_GAME_GEKITOU_PRO_YAKYUU:
         /* When a card is inserted Gekitou sets the relevant "lock" bit. When done with the card it
          * clears this bit, then expects the card presence to be cleared. I guess we need to treat
          * this as an alternative to the command. */
         ejected = bits_cleared[0];
         break;
      default:
         return;
   }
   tri_log_leds(locks, TRI_COUNT(locks), bits_set[0], bits_cleared[0]);
   if (ejected & SLOT_A_LOCK)
      ic_card_reader_eject(ports->card_readers[0]);
   if (ejected & SLOT_B_LOCK)
      ic_card_reader_eject(ports->card_readers[1]);
}

void tri_ports_set_generic_outputs(tri_ports_t *ports, const u8 *bytes, u32 size)
{
   u8 bits_set[TRI_GENERIC_OUTPUT_BYTES]     = { 0, 0, 0, 0 };
   u8 bits_cleared[TRI_GENERIC_OUTPUT_BYTES] = { 0, 0, 0, 0 };
   u32 i;

   if (size > TRI_GENERIC_OUTPUT_BYTES)
   {
      common_log(TRI_LOG_JVSIO(COMMON_LOG_LWARNING), "Unexpected count of generic outputs: %u",
            size);
      size = TRI_GENERIC_OUTPUT_BYTES;
   }
   if (memcmp(bytes, ports->generic_outputs, size) == 0)
      return;

   for (i = 0; i < size && i < TRI_GENERIC_OUTPUT_BYTES; i++)
   {
      const u8 old              = ports->generic_outputs[i];
      bits_set[i]               = (u8)(~old & bytes[i]);
      bits_cleared[i]           = (u8)(old & ~bytes[i]);
      ports->generic_outputs[i] = bytes[i];
   }
   outputs_changed(ports, bits_set, bits_cleared);
}

void tri_ports_do_state(tri_ports_t *ports, struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, ports->status_switches);
   /* Input states need not be state saved. They are updated before use. */
   POINTER_WRAP_DO(p, ports->generic_outputs);
   if (ports->game == AM_GAME_F_ZERO_AX)
   {
      POINTER_WRAP_DO(p, ports->seat_delay);
      POINTER_WRAP_DO(p, ports->seat_reply);
   }
}
