/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdint.h>
#include <stdlib.h>

#include <retro_atomic.h>

#include "DolphinLibretro/Input.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

/* The frontend's devices: each port's joypad, analog sticks, mouse and pointer, a keyboard, and
 * the sensors of the ports that have them. Their inputs are read in retro_run, as the emulation
 * threads never call the frontend themselves; their rumble is handed over there too. */

/* A device has a few dozen inputs at most: a joypad 16 buttons, a pointer 20. */
#define MAX_BUTTONS 32
#define MAX_AXES 32
#define MAX_MOTORS 2
#define SENSOR_INPUTS 16

typedef struct input_button
{
   ciface_control_t control; /* first: the callbacks cast it back */
   unsigned port;
   unsigned device;
   unsigned index;
   unsigned id;
   retro_atomic_int_t value;
} input_button_t;

typedef struct input_axis
{
   ciface_control_t control; /* first, as above */
   unsigned port;
   unsigned device;
   unsigned index;
   unsigned id;
   ControlState range;
   retro_atomic_int_t value;
} input_axis_t;

typedef struct input_motor
{
   ciface_control_t control; /* first, as above */
   unsigned port;
   retro_atomic_int_t wanted;
   int sent; /* retro_run only */
} input_motor_t;

typedef struct libretro_device
{
   ciface_device_t base; /* first: the ops cast it back */
   unsigned device;
   unsigned port;
   input_button_t buttons[MAX_BUTTONS];
   input_axis_t axes[MAX_AXES];
   input_motor_t motors[MAX_MOTORS];
   unsigned num_buttons;
   unsigned num_axes;
   unsigned num_motors;
} libretro_device_t;

typedef struct sensor_input
{
   ciface_control_t control; /* first, as above */
   const double *slot;
} sensor_input_t;

typedef struct sensor_device
{
   ciface_device_t base; /* first, as above */
   sensor_input_t inputs[SENSOR_INPUTS];
} sensor_device_t;

const char *libretro_input_device_name(unsigned device)
{
   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:
         return "Joypad";
      case RETRO_DEVICE_ANALOG:
         return "Analog";
      case RETRO_DEVICE_MOUSE:
         return "Mouse";
      case RETRO_DEVICE_POINTER:
         return "Pointer";
      case RETRO_DEVICE_KEYBOARD:
         return "Keyboard";
   }
   return "Unknown";
}

/* The state retro_run read */
static ControlState button_get_state(const ciface_control_t *control)
{
   input_button_t *const button = (input_button_t *)control;
   return retro_atomic_load_acquire_int(&button->value);
}

static ControlState axis_get_state(const ciface_control_t *control)
{
   input_axis_t *const axis = (input_axis_t *)control;
   const ControlState value = retro_atomic_load_acquire_int(&axis->value) / axis->range;
   return value > 0.0 ? value : 0.0;
}

/* Any thread: kept until retro_run hands it to the frontend. */
static void motor_set_state(ciface_control_t *control, ControlState state)
{
   input_motor_t *const motor = (input_motor_t *)control;
   /* 0 to 0xFFFF, rounded to the nearest step. */
   int strength = 0;
   if (state >= 1.0)
      strength = 0xFFFF;
   else if (state > 0.0)
      strength = (int)(state * 65535.0 + 0.5);
   retro_atomic_store_release_int(&motor->wanted, strength);
}

static ControlState sensor_get_state(const ciface_control_t *control)
{
   return *((const sensor_input_t *)control)->slot;
}

static void destroy_device(ciface_device_t *device)
{
   free(device);
}

static const ciface_device_ops_t s_libretro_device_ops = {destroy_device, NULL};
static const ciface_device_ops_t s_sensor_device_ops = {destroy_device, NULL};

static void add_button(libretro_device_t *d, unsigned id, const char *name, unsigned index)
{
   input_button_t *button;
   if (d->num_buttons == MAX_BUTTONS)
      return;
   button = &d->buttons[d->num_buttons++];
   button->control.name = name;
   button->control.get_state = button_get_state;
   button->port = d->port;
   button->device = d->device;
   button->index = index;
   button->id = id;
   ciface_device_add_input(&d->base, &button->control);
}

static void add_axis(libretro_device_t *d, unsigned id, int16_t range, const char *name,
                     unsigned index)
{
   input_axis_t *axis;
   if (d->num_axes == MAX_AXES)
      return;
   axis = &d->axes[d->num_axes++];
   axis->control.name = name;
   axis->control.get_state = axis_get_state;
   axis->port = d->port;
   axis->device = d->device;
   axis->index = index;
   axis->id = id;
   axis->range = range;
   ciface_device_add_input(&d->base, &axis->control);
}

static void add_motor(libretro_device_t *d)
{
   input_motor_t *motor;
   if (d->num_motors == MAX_MOTORS)
      return;
   motor = &d->motors[d->num_motors++];
   motor->control.name = "Rumble";
   motor->control.set_state = motor_set_state;
   motor->port = d->port;
   ciface_device_add_output(&d->base, &motor->control);
}

static libretro_device_t *make_device(unsigned device, unsigned port)
{
   libretro_device_t *const d = (libretro_device_t *)calloc(1, sizeof(*d));
   unsigned i;
   if (!d)
      return NULL;
   ciface_device_init(&d->base, &s_libretro_device_ops, libretro_input_device_name(device),
                      LIBRETRO_INPUT_SOURCE);
   d->device = device;
   d->port = port;
   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:
         add_button(d, RETRO_DEVICE_ID_JOYPAD_B, "B", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_Y, "Y", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_START, "Start", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_UP, "Up", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_A, "A", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_X, "X", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_L, "L", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_R, "R", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_L2, "L2", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_R2, "R2", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_L3, "L3", 0);
         add_button(d, RETRO_DEVICE_ID_JOYPAD_R3, "R3", 0);
         add_motor(d);
         break;
      case RETRO_DEVICE_ANALOG:
         add_axis(d, RETRO_DEVICE_ID_ANALOG_X, -0x8000, "X0-", RETRO_DEVICE_INDEX_ANALOG_LEFT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_X, 0x7FFF, "X0+", RETRO_DEVICE_INDEX_ANALOG_LEFT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_Y, -0x8000, "Y0-", RETRO_DEVICE_INDEX_ANALOG_LEFT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_Y, 0x7FFF, "Y0+", RETRO_DEVICE_INDEX_ANALOG_LEFT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_X, -0x8000, "X1-", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_X, 0x7FFF, "X1+", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_Y, -0x8000, "Y1-", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
         add_axis(d, RETRO_DEVICE_ID_ANALOG_Y, 0x7FFF, "Y1+", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
         add_axis(d, RETRO_DEVICE_ID_JOYPAD_L2, 0x7FFF, "Trigger0+",
                  RETRO_DEVICE_INDEX_ANALOG_BUTTON);
         add_axis(d, RETRO_DEVICE_ID_JOYPAD_R2, 0x7FFF, "Trigger1+",
                  RETRO_DEVICE_INDEX_ANALOG_BUTTON);
         break;
      case RETRO_DEVICE_MOUSE:
         /* TODO: handle last poll_cb relative coordinates correctly. */
         add_axis(d, RETRO_DEVICE_ID_MOUSE_X, -0x8000, "X-", 0);
         add_axis(d, RETRO_DEVICE_ID_MOUSE_X, 0x7FFF, "X+", 0);
         add_axis(d, RETRO_DEVICE_ID_MOUSE_Y, -0x8000, "Y-", 0);
         add_axis(d, RETRO_DEVICE_ID_MOUSE_Y, 0x7FFF, "Y+", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_LEFT, "Left", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_RIGHT, "Right", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_WHEELUP, "WheelUp", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_WHEELDOWN, "WheelDown", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_MIDDLE, "Middle", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP, "HorizWheelUp", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN, "HorizWheelDown", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_BUTTON_4, "Button4", 0);
         add_button(d, RETRO_DEVICE_ID_MOUSE_BUTTON_5, "Button5", 0);
         break;
      case RETRO_DEVICE_POINTER:
         /* Four touch indices, one per IR object. Index 0 keeps its old names. */
         {
            static const char *const pressed[] = {"Pressed0", "Pressed1", "Pressed2", "Pressed3"};
            static const char *const x_neg[] = {"X0-", "X1-", "X2-", "X3-"};
            static const char *const x_pos[] = {"X0+", "X1+", "X2+", "X3+"};
            static const char *const y_neg[] = {"Y0-", "Y1-", "Y2-", "Y3-"};
            static const char *const y_pos[] = {"Y0+", "Y1+", "Y2+", "Y3+"};
            for (i = 0; i < 4; ++i)
            {
               add_button(d, RETRO_DEVICE_ID_POINTER_PRESSED, pressed[i], i);
               add_axis(d, RETRO_DEVICE_ID_POINTER_X, -0x8000, x_neg[i], i);
               add_axis(d, RETRO_DEVICE_ID_POINTER_X, 0x7FFF, x_pos[i], i);
               add_axis(d, RETRO_DEVICE_ID_POINTER_Y, -0x8000, y_neg[i], i);
               add_axis(d, RETRO_DEVICE_ID_POINTER_Y, 0x7FFF, y_pos[i], i);
            }
         }
         break;
      case RETRO_DEVICE_KEYBOARD:
         break;
   }
   return d;
}

static void add_device(unsigned device, unsigned port)
{
   libretro_device_t *const d = make_device(device, port);
   if (d)
      ciface_add_device(&d->base);
}

void libretro_input_add_port_devices(unsigned port)
{
   add_device(RETRO_DEVICE_JOYPAD, port);
   add_device(RETRO_DEVICE_ANALOG, port);
   add_device(RETRO_DEVICE_MOUSE, port);
   add_device(RETRO_DEVICE_POINTER, port);
}

void libretro_input_add_keyboard_device(void)
{
   add_device(RETRO_DEVICE_KEYBOARD, 0);
}

void libretro_input_add_sensor_device(unsigned port)
{
   /* Each axis is a pair of one-sided inputs: a binding clamps a control to >= 0, so a lone
    * signed input loses half its travel. The IMU groups subtract one direction from the other,
    * rebuilding the signed value. */
   static const char *const names[SENSOR_INPUTS] = {
         "GyroX+",     "GyroX-",    "GyroY+",    "GyroY-",  "GyroZ+",  "GyroZ-",
         "AccelX+",    "AccelX-",   "AccelY+",   "AccelY-", "AccelZ+", "AccelZ-",
         "PointRight", "PointLeft", "PointDown", "PointUp"};
   sensor_device_t *const d = (sensor_device_t *)calloc(1, sizeof(*d));
   const double *slots[SENSOR_INPUTS];
   unsigned i;
   if (!d)
      return;
   for (i = 0; i < 3; i++)
   {
      slots[i * 2] = &libretro_input_gyro_pos[port][i];
      slots[i * 2 + 1] = &libretro_input_gyro_neg[port][i];
      slots[6 + i * 2] = &libretro_input_accel_pos[port][i];
      slots[6 + i * 2 + 1] = &libretro_input_accel_neg[port][i];
   }
   for (i = 0; i < 4; i++)
      slots[12 + i] = &libretro_input_point[port][i];
   ciface_device_init(&d->base, &s_sensor_device_ops, "Sensor", LIBRETRO_INPUT_SOURCE);
   for (i = 0; i < SENSOR_INPUTS; i++)
   {
      d->inputs[i].control.name = names[i];
      d->inputs[i].control.get_state = sensor_get_state;
      d->inputs[i].slot = slots[i];
      ciface_device_add_input(&d->base, &d->inputs[i].control);
   }
   ciface_add_device(&d->base);
}

/* Reads every input of a libretro device from the frontend */
static void poll_device(ciface_device_t *device, void *ctx)
{
   libretro_device_t *const d = (libretro_device_t *)device;
   unsigned i;
   (void)ctx;
   if (device->ops != &s_libretro_device_ops)
      return;
   for (i = 0; i < d->num_buttons; i++)
   {
      input_button_t *const b = &d->buttons[i];
      retro_atomic_store_release_int(&b->value,
                                     libretro_input_state_cb(b->port, b->device, b->index, b->id));
   }
   for (i = 0; i < d->num_axes; i++)
   {
      input_axis_t *const a = &d->axes[i];
      retro_atomic_store_release_int(&a->value,
                                     libretro_input_state_cb(a->port, a->device, a->index, a->id));
   }
}

/* Hands the frontend the rumble the emulation asked for */
static void flush_device(ciface_device_t *device, void *ctx)
{
   libretro_device_t *const d = (libretro_device_t *)device;
   unsigned i;
   (void)ctx;
   if (device->ops != &s_libretro_device_ops)
      return;
   for (i = 0; i < d->num_motors; i++)
   {
      input_motor_t *const m = &d->motors[i];
      const int wanted = retro_atomic_load_acquire_int(&m->wanted);
      if (wanted == m->sent || !libretro_input_rumble.set_rumble_state)
         continue;
      m->sent = wanted;
      libretro_input_rumble.set_rumble_state(m->port, RETRO_RUMBLE_WEAK, (uint16_t)wanted);
      libretro_input_rumble.set_rumble_state(m->port, RETRO_RUMBLE_STRONG, (uint16_t)wanted);
   }
}

void libretro_input_poll_devices(void)
{
   ciface_for_each_device(poll_device, NULL);
}

void libretro_input_flush_devices(void)
{
   ciface_for_each_device(flush_device, NULL);
}

static void stop_device_rumble(ciface_device_t *device, void *ctx)
{
   libretro_device_t *const d = (libretro_device_t *)device;
   unsigned i;
   if (device->ops != &s_libretro_device_ops || d->port != *(const unsigned *)ctx)
      return;
   for (i = 0; i < d->num_motors; i++)
      retro_atomic_store_release_int(&d->motors[i].wanted, 0);
}

void libretro_input_stop_rumble(unsigned port)
{
   ciface_for_each_device(stop_device_rumble, &port);
}
