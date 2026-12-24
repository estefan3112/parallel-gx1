/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLLERINTERFACE_COREDEVICEC_H
#define INPUTCOMMON_CONTROLLERINTERFACE_COREDEVICEC_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Common/Quiesce.h"

RETRO_BEGIN_DECLS

/* idk in case I wanted to change it to double or something, idk what's best */
typedef double ControlState;

/* Everything the input code shares between threads (the device list, control bindings,
 * stick calibration) is published whole and freed through this quiesce, so reading input
 * takes no lock and a reconfiguration never waits for a reader. A thread reading input
 * enters it for as long as it reads; entering nests. */
quiesce_t *ciface_input_quiesce(void);

/* 100Hz which homebrew docs very roughly imply is within WiiMote normal range, used for
 * periodic haptic effects though often ignored by devices */
#define CIFACE_RUMBLE_PERIOD_MS 10
/* At least as long as the longest rumble that might ever be played: too short and it stops in
 * the middle of a long effect. Infinite values are invalid for ramp effects. */
#define CIFACE_RUMBLE_LENGTH_MS (1000 * 10)

/* All inputs (other than accel/gyro) return 1.0 as their maximum value. Battery inputs will
 * almost always be mapped to the "Battery" setting which is a percentage; mapped to a regular
 * control they can be divided by 100. */
#define CIFACE_BATTERY_INPUT_MAX_VALUE 100.0

enum ciface_device_removal
{
   CIFACE_DEVICE_REMOVE,
   CIFACE_DEVICE_KEEP
};

/* An input or an output of a device. The device that adds it owns it. */
typedef struct ciface_control ciface_control_t;
struct ciface_control
{
   /* Kept by the control for as long as it lives */
   const char *name;
   /* An input's state, from 0.0 to 1.0 across its normal range; one input for each direction
    * (two for an axis). It may go negative where the opposing direction is active; negatives
    * are clamped off before they reach a binding. Null for an output. */
   ControlState (*get_state)(const ciface_control_t *control);
   /* Sets an output; null for an input */
   void (*set_state)(ciface_control_t *control, ControlState state);
};

typedef struct ciface_device ciface_device_t;

typedef struct ciface_device_ops
{
   /* Frees the device, after ciface_device_deinit has freed what the base holds */
   void (*destroy)(ciface_device_t *device);
   /* Reads the device's input for the frame; null for a device kept as it is */
   enum ciface_device_removal (*update_input)(ciface_device_t *device);
} ciface_device_ops_t;

/* A device of inputs and outputs. Counted: made with one reference, it takes another for each
 * holder (the device list, a bound control) and is freed with the last. */
struct ciface_device
{
   const ciface_device_ops_t *ops;
   /* The device's name and its backend's, kept for as long as the device lives */
   const char *name;
   const char *source;
   /* Devices are listed by it, higher first; the first one is the default device when it is
    * not negative. */
   int sort_priority;
   int id;
   retro_atomic_int_t refs;
   /* The first num_inputs and num_outputs of them, owned by whoever owns the device */
   ciface_control_t **inputs;
   int num_inputs;
   int cap_inputs;
   ciface_control_t **outputs;
   int num_outputs;
   int cap_outputs;
};

void ciface_device_init(ciface_device_t *device, const ciface_device_ops_t *ops, const char *name,
                        const char *source);
/* Frees the control lists, not the controls */
void ciface_device_deinit(ciface_device_t *device);
/* Lists the control among the device's inputs or outputs, which hold it for the device's life;
 * the lists grow while the device is made, and running out of memory there ends the program. */
void ciface_device_add_input(ciface_device_t *device, ciface_control_t *input);
void ciface_device_add_output(ciface_device_t *device, ciface_control_t *output);
/* The input or output named name, or null */
ciface_control_t *ciface_device_find_input(const ciface_device_t *device, const char *name);
ciface_control_t *ciface_device_find_output(const ciface_device_t *device, const char *name);

static INLINE void ciface_device_add_ref(ciface_device_t *device)
{
   retro_atomic_fetch_add_int(&device->refs, 1);
}

void ciface_device_release(ciface_device_t *device);

/* Matches devices by source, id and name. Longer sources and names are cut to fit, terminator
 * included. */
#define CIFACE_QUALIFIER_SOURCE_SIZE 64
#define CIFACE_QUALIFIER_NAME_SIZE 256

typedef struct ciface_device_qualifier
{
   char source[CIFACE_QUALIFIER_SOURCE_SIZE];
   int cid;
   char name[CIFACE_QUALIFIER_NAME_SIZE];
} ciface_device_qualifier_t;

/* A qualifier of nothing: no source, no id, no name */
void ciface_qualifier_init(ciface_device_qualifier_t *qualifier);
void ciface_qualifier_from_device(ciface_device_qualifier_t *qualifier,
                                  const ciface_device_t *device);
/* From "source/cid/name": len characters, not terminated */
void ciface_qualifier_from_string(ciface_device_qualifier_t *qualifier, const char *str,
                                  size_t len);
/* Writes "source/cid/name" terminated, as much as fits in size; the length of all of it, which is
 * 0 for a qualifier of nothing. */
size_t ciface_qualifier_to_string(const ciface_device_qualifier_t *qualifier, char *buf,
                                  size_t size);
bool ciface_qualifier_equals(const ciface_device_qualifier_t *a,
                             const ciface_device_qualifier_t *b);
bool ciface_qualifier_matches(const ciface_device_qualifier_t *qualifier,
                              const ciface_device_t *device);

RETRO_END_DECLS

#endif
