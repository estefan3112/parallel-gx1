/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI_DeviceGCController.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "InputCommon/GCAdapter.h"
#include "InputCommon/GCPadStatus.h"

/* Without the sticks and the origin's flag, and with the buttons that the bongos have */
#define KONGA_MASK \
   ((u32)(PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_Y | PAD_BUTTON_START \
         | PAD_TRIGGER_R) << 16)

/* The wheel's force commands */
#define WHEEL_MOTOR_OFF 0x02
#define WHEEL_MOTOR_ON 0x03

/* The button combos that a controller watches for itself. Held for 3 seconds:
 * Y, X and Start update the origin with the current status (technically, only on the standard pad:
 * the wavebird does not support it for example), and B, X and Start trigger a reset (PI reset
 * button interrupt). The states keep the numbers. */
#define COMBO_NONE 0u
#define COMBO_ORIGIN 1u
#define COMBO_RESET 2u

/* As a program is told */
typedef struct gc_origin
{
   u8 buttons[2];
   u8 stick_x;
   u8 stick_y;
   u8 substick_x;
   u8 substick_y;
   u8 trigger_left;
   u8 trigger_right;
   u8 unknown[2];
} gc_origin_t;

typedef struct si_gc_controller
{
   si_device_t base; /* first */
   bool simulates_konga; /* the adapter's */

   /* What input is compared against. Set on connection to perfect neutral values, and on the button
    * combo to the current input's. */
   gc_origin_t origin;
   u8 mode; /* PADAnalogMode. Dunno if we need to do this, game/lib should set it? */
   u64 combo_start;
   u32 last_combo; /* of the last poll */
} si_gc_controller_t;

si_device_t *si_gc_controller_new(const si_device_t *base)
{
   si_gc_controller_t *const pad = (si_gc_controller_t*)calloc(1, sizeof(*pad));
   if (!pad)
      abort();
   pad->base = *base;
   pad->mode = 3;

   /* Here we set origin to perfectly centered values.
    * This purposely differs from real hardware which sets origin to current input state.
    * That behavior is less than ideal as the user may have inadvertently moved from neutral.
    * The X+Y+Start button combo can override this if desired. */
   pad->origin.stick_x    = GC_PAD_MAIN_STICK_CENTER_X;
   pad->origin.stick_y    = GC_PAD_MAIN_STICK_CENTER_Y;
   pad->origin.substick_x = GC_PAD_C_STICK_CENTER_X;
   pad->origin.substick_y = GC_PAD_C_STICK_CENTER_Y;

   if (base->type == SIDEVICE_WIIU_ADAPTER)
   {
      /* Make sure PAD_GET_ORIGIN gets set due to a newly connected device. */
      gc_adapter_reset_device_type(base->number);
      pad->simulates_konga = config_get_bool(&MAIN_SIMULATE_KONGA[base->number]);
   }
   return &pad->base;
}

static void set_origin(si_gc_controller_t *pad, const GCPadStatus *status)
{
   pad->origin.stick_x       = status->stickX;
   pad->origin.stick_y       = status->stickY;
   pad->origin.substick_x    = status->substickX;
   pad->origin.substick_y    = status->substickY;
   pad->origin.trigger_left  = status->triggerLeft;
   pad->origin.trigger_right = status->triggerRight;
}

static void get_status(si_gc_controller_t *pad, GCPadStatus *status)
{
   if (pad->base.type == SIDEVICE_WIIU_ADAPTER)
   {
      /* No adapter reports a status, nor an origin to calibrate to: a released controller */
      gc_pad_status_init(status);
      return;
   }
   *status = pad_get_status(pad->base.number);
   /* Our GCAdapter code sets PAD_GET_ORIGIN when a new device has been connected.
    * Watch for this to calibrate real controllers on connection. */
   if (status->button & PAD_GET_ORIGIN)
      set_origin(pad, status);
}

/* The combo that was held for long enough with this status */
static u32 handle_combos(si_gc_controller_t *pad, const GCPadStatus *status)
{
   core_system_t *const system = pad->base.system;
   const u32 buttons           = status->button & 0xff00;
   const u32 combo             =
      buttons == (PAD_BUTTON_Y | PAD_BUTTON_X | PAD_BUTTON_START) ? COMBO_ORIGIN
      : buttons == (PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_START) ? COMBO_RESET : COMBO_NONE;
   u64 now;

   if (combo == COMBO_NONE)
   {
      pad->last_combo = COMBO_NONE;
      return COMBO_NONE;
   }
   now = ct_ticks(core_system_timing(system));
   if (combo != pad->last_combo)
   {
      pad->last_combo  = combo;
      pad->combo_start = now;
   }
   if ((u32)(now - pad->combo_start) <= st_ticks_per_second(core_system_timers(system)) * 3)
      return COMBO_NONE;

   pad->last_combo = COMBO_NONE;
   if (combo == COMBO_RESET)
   {
      common_log(SI_LOG(COMMON_LOG_LINFO), "PAD - COMBO_RESET");
      pi_reset_button_tap(core_system_processor_interface(system));
   }
   else
   {
      common_log(SI_LOG(COMMON_LOG_LINFO), "PAD - COMBO_ORIGIN");
      set_origin(pad, status);
   }
   return combo;
}

/* Map the dpad to the blue arrows, the buttons to the orange arrows
 * Z = + button, Start = - button. Active Life Mats have a different layout. */
static u32 map_dance_mat(u32 buttons)
{
   static const struct
   {
      u16 button;
      u16 mat;
   } map[] = {
      { PAD_BUTTON_UP, 0x8 },
      { PAD_BUTTON_DOWN, 0x4 },
      { PAD_BUTTON_LEFT, 0x1 },
      { PAD_BUTTON_RIGHT, 0x2 },
      { PAD_BUTTON_Y, 0x400 }, /* Only Active Life Mat has this button. Maps as + button. */
      { PAD_BUTTON_A, 0x100 },
      { PAD_BUTTON_B, 0x200 },
      { PAD_BUTTON_X, 0x800 }, /* Only Active Life Mat has this. Maps as Right Foot Right. */
      { PAD_TRIGGER_Z, 0x10 },
      { PAD_BUTTON_START, 0x1000 }
   };
   u32 mat = 0;
   u32 i;
   for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
      if (buttons & map[i].button)
         mat |= map[i].mat;
   return mat << 16 | 0x8080;
}

/* What a standard controller reports (max 7 Bytes and 6 bits ;)
 * [00?SYXBA] [1LRZUDRL] [x] [y] [cx] [cy] [l] [r]
 *  |\_ ERR_LATCH (error latched - check SISR)
 *  |_ ERR_STATUS (error on last GetData or SendCmd?) */
static si_data_response_t get_standard_data(si_gc_controller_t *pad, u32 *hi, u32 *lo)
{
   GCPadStatus status;
   get_status(pad, &status);
   if (!status.isConnected)
      return SI_DATA_NO_RESPONSE;

   if (handle_combos(pad, &status) == COMBO_ORIGIN)
      status.button |= PAD_GET_ORIGIN;

   /* Thankfully changing mode does not change the high bits ;) */
   if (pad->base.type == SIDEVICE_DANCEMAT)
      *hi = map_dance_mat(status.button);
   else
      *hi = (u32)(status.button | PAD_USE_ORIGIN) << 16 | (u32)status.stickX << 8
         | status.stickY;

   /* Low bits are packed differently per mode: with all 8 bits or the top 4 */
   switch (pad->mode)
   {
      case 0:
      case 5:
      case 6:
      case 7:
         *lo = (u32)status.substickX << 24 | (u32)status.substickY << 16
            | (u32)(status.triggerLeft >> 4) << 12 | (u32)(status.triggerRight >> 4) << 8
            | (u32)(status.analogA >> 4) << 4 | status.analogB >> 4;
         break;
      case 1:
         *lo = (u32)(status.substickX >> 4) << 28 | (u32)(status.substickY >> 4) << 24
            | (u32)status.triggerLeft << 16 | (u32)status.triggerRight << 8
            | (u32)(status.analogA >> 4) << 4 | status.analogB >> 4;
         break;
      case 2:
         *lo = (u32)(status.substickX >> 4) << 28 | (u32)(status.substickY >> 4) << 24
            | (u32)(status.triggerLeft >> 4) << 20 | (u32)(status.triggerRight >> 4) << 16
            | (u32)status.analogA << 8 | status.analogB;
         break;
      case 3: /* Analog A/B are always 0 */
         *lo = (u32)status.substickX << 24 | (u32)status.substickY << 16
            | (u32)status.triggerLeft << 8 | status.triggerRight;
         break;
      case 4: /* The triggers are always 0 */
         *lo = (u32)status.substickX << 24 | (u32)status.substickY << 16
            | (u32)status.analogA << 8 | status.analogB;
         break;
      default:
         break;
   }
   return SI_DATA_SUCCESS;
}

/* A pedal: the stick or the other one's opposite, whichever is further, from a half of its range to
 * all of 0 to 255. We're only getting half the precision we could potentially have. */
static u32 wheel_pedal(int stick, int opposite)
{
   const int value = (stick > opposite ? stick : opposite) * 2;
   return value < 0 ? 0 : value > 0xff ? 0xff : (u32)value;
}

static si_data_response_t get_wheel_data(si_gc_controller_t *pad, u32 *hi, u32 *lo)
{
   GCPadStatus status;
   int stick, substick;
   if (pad->mode != 6)
      return get_standard_data(pad, hi, lo);
   get_status(pad, &status);

   /* The buttons, the flag that the pedals are connected, and the steering */
   *hi = (u32)(status.button | PAD_USE_ORIGIN) << 16 | 0x800 | status.stickX;

   /* The GC Steering Wheel has 8 bit values for both the accelerator/brake.
    * Our mapping UI and GCPadEmu weren't really designed to provide input data other than what the
    * regular GC controller has. Without a big redesign we really don't have a choice but to use the
    * analog stick values for accelerator/brake.
    *
    * Main-stick: up:accelerator / down:brake
    *
    * But that doesn't allow the user to press both at the same time. so also provide the opposite
    * functionality on the c-stick.
    *
    * C-stick: up:brake / down:accelerator */
   stick    = status.stickY - GC_PAD_MAIN_STICK_CENTER_Y;
   substick = status.substickY - GC_PAD_C_STICK_CENTER_Y;
   *lo = wheel_pedal(stick, -substick) << 24 | wheel_pedal(substick, -stick) << 16
      | (u32)status.triggerLeft << 8 | status.triggerRight;

   handle_combos(pad, &status);
   return SI_DATA_SUCCESS;
}

si_data_response_t si_gc_controller_get_data(si_device_t *device, u32 *hi, u32 *lo)
{
   si_gc_controller_t *const pad = (si_gc_controller_t*)device;
   switch (device->type)
   {
      case SIDEVICE_GC_STEERING:
         return get_wheel_data(pad, hi, lo);
      case SIDEVICE_GC_TARUKONGA:
         get_standard_data(pad, hi, lo);
         *hi &= KONGA_MASK;
         return SI_DATA_SUCCESS;
      case SIDEVICE_DANCEMAT:
         get_standard_data(pad, hi, lo);
         *lo = 0x8080ffff; /* Identifies the dance mat */
         return SI_DATA_SUCCESS;
      case SIDEVICE_WIIU_ADAPTER:
         get_standard_data(pad, hi, lo);
         if (pad->simulates_konga)
            *hi &= KONGA_MASK;
         return SI_DATA_SUCCESS;
      default:
         return get_standard_data(pad, hi, lo);
   }
}

int si_gc_controller_run_buffer(si_device_t *device, u8 *buffer)
{
   si_gc_controller_t *const pad = (si_gc_controller_t*)device;
   const u8 command              = buffer[0];
   GCPadStatus status;

   /* These two answer without a controller being there */
   if (device->type == SIDEVICE_WIIU_ADAPTER && !gc_adapter_device_connected(device->number))
   {
      /* An error value if there is no controller plugged into this port on the hardware gc adapter,
       * exposing it to the game. */
      si_respond_id(buffer, SI_ID_NONE);
      buffer[3] = (u8)SI_ID_NONE;
      return 4;
   }
   if (device->type == SIDEVICE_GC_STEERING
         && (command == SI_COMMAND_STATUS || command == SI_COMMAND_RESET))
      return si_respond_id(buffer, SI_ID_GC_STEERING);
   if (device->type == SIDEVICE_DANCEMAT && command == SI_COMMAND_STATUS)
      return si_respond_id(buffer, SI_ID_DANCEMAT);

   get_status(pad, &status);
   if (!status.isConnected)
      return -1;

   switch (command)
   {
      case SI_COMMAND_STATUS:
      case SI_COMMAND_RESET:
         return si_respond_id(buffer, SI_ID_GC_CONTROLLER);
      case SI_COMMAND_DIRECT:
      {
         u32 hi = 0;
         u32 lo = 0;
         get_standard_data(pad, &hi, &lo);
         return si_respond_data(buffer, hi, lo);
      }
      case SI_COMMAND_ORIGIN:
      case SI_COMMAND_RECALIBRATE: /* (FiRES: i am not 100 percent sure about this) */
         memcpy(buffer, &pad->origin, sizeof(pad->origin));
         return sizeof(pad->origin);
      case SI_COMMAND_SET_GAME_ID:
         /* On real hardware, this is used to configure the BlueRetro controller adapter, while
          * licensed accessories ignore this command. */
         return -1;
      default:
         common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown SI command     (%#x)", (unsigned)command);
         common_msg_alert(SI_ALERT, "SI: Unknown command (%#x)", (unsigned)command);
         return -1;
   }
}

static void set_mode(si_gc_controller_t *pad, u32 command)
{
   pad->mode = (u8)SI_DIRECT_PARAMETER_2(command);
   common_log(SI_LOG(COMMON_LOG_LINFO), "PAD %d set to mode %u", pad->base.number,
         (unsigned)pad->mode);
}

void si_gc_controller_send_command(si_device_t *device, u32 command, bool is_poll)
{
   si_gc_controller_t *const pad = (si_gc_controller_t*)device;
   const u32 direct              = SI_DIRECT_COMMAND(command);

   if (direct == SI_DIRECT_FORCE && device->type == SIDEVICE_GC_STEERING)
   {
      /* The lowest bit is the high bit of the strength, a 9 bit value from 0 to 256, which are left
       * and right strong */
      const u32 type     = SI_DIRECT_PARAMETER_2(command) >> 1;
      const u32 strength = command & 0x1ff;
      if (type == WHEEL_MOTOR_ON)
         pad_rumble(device->number, strength / 128.0 - 1);
      else if (type == WHEEL_MOTOR_OFF)
         pad_rumble(device->number, 0);
      else
         common_log(SI_LOG(COMMON_LOG_LWARNING), "Unknown CMD_FORCE type %u", type);
      if (!is_poll)
         set_mode(pad, command);
   }
   else if (direct == SI_DIRECT_WRITE)
   {
      /* 0 = stop, 1 = rumble, 2 = stop hard */
      const bool is_on = SI_DIRECT_PARAMETER_1(command) == 1;
      if (device->type == SIDEVICE_WIIU_ADAPTER)
         gc_adapter_output(device->number, is_on);
      else
         pad_rumble(device->number, is_on ? 1.0 : 0.0);
      if (!is_poll)
         set_mode(pad, command);
   }
   else if (direct != 0x00) /* Costis sent 0x00 in some demos :) */
   {
      common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown direct command     (%#x)", command);
      common_msg_alert(SI_ALERT, "SI: Unknown direct command");
   }
}

void si_gc_controller_do_state(si_device_t *device, struct pointer_wrap *p)
{
   si_gc_controller_t *const pad = (si_gc_controller_t*)device;
   POINTER_WRAP_DO(p, pad->origin);
   POINTER_WRAP_DO(p, pad->mode);
   POINTER_WRAP_DO(p, pad->combo_start);
   POINTER_WRAP_DO(p, pad->last_combo);
}
