/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_H
#define CORE_HW_SI_SI_DEVICE_H

/* What is on a port of the serial interface. Each device starts with this, and its calls branch on
 * the class it has. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Core/HW/SI/SI_Types.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct system_timers;

#define SI_LOG(level) level, COMMON_LOG_SERIALINTERFACE, __FILE__, __LINE__
#define SI_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* The IDs devices answer with. The ones of the N64, its microphone 0x00010000, keyboard 0x00020000,
 * mouse 0x02000000 and controller 0x05000000, and the GBA's, 0x00040000, are not given here. */
/* Nothing is attached. An unknown device is 0x40, a busy one 0x80. */
#define SI_ID_NONE 0x00000008u
#define SI_ID_GC_CONTROLLER 0x09000000u
#define SI_ID_GC_KEYBOARD 0x08200000u
/* (shuffle2)I think the "chainsaw" is the same (Or else it's just standard) */
#define SI_ID_GC_STEERING 0x08000000u
#define SI_ID_DANCEMAT 0x09000300u
#define SI_ID_AM_BASEBOARD 0x10110800u /* gets ORd with dipswitch state */

/* The commands in the buffer */
enum
{
   SI_COMMAND_STATUS       = 0x00,
   SI_COMMAND_READ_GBA     = 0x14,
   SI_COMMAND_WRITE_GBA    = 0x15,
   SI_COMMAND_SET_GAME_ID  = 0x1d,
   SI_COMMAND_DIRECT       = 0x40,
   SI_COMMAND_ORIGIN       = 0x41,
   SI_COMMAND_RECALIBRATE  = 0x42,
   SI_COMMAND_DIRECT_KB    = 0x54,
   SI_COMMAND_AM_BASEBOARD = 0x70,
   SI_COMMAND_RESET        = 0xff
};

/* The direct ones, in a word: 0, the command, and two parameters, the first of them the lowest
 * byte */
enum
{
   SI_DIRECT_FORCE = 0x30,
   SI_DIRECT_WRITE = 0x40,
   SI_DIRECT_POLL  = 0x54
};
#define SI_DIRECT_COMMAND(word) (((word) >> 16) & 0xffu)
#define SI_DIRECT_PARAMETER_1(word) ((word) & 0xffu)
#define SI_DIRECT_PARAMETER_2(word) (((word) >> 8) & 0xffu)

typedef enum si_data_response
{
   SI_DATA_NONE,
   SI_DATA_SUCCESS,
   SI_DATA_NO_RESPONSE
} si_data_response_t;

/* Some of the types on a port are of one class, and the ones there are none of are nothing */
typedef enum si_device_class
{
   SI_CLASS_NULL,
   SI_CLASS_GC_CONTROLLER,
   SI_CLASS_KEYBOARD,
   SI_CLASS_GBA,
   SI_CLASS_GBA_EMULATED,
   SI_CLASS_AM_BASEBOARD
} si_device_class_t;

typedef struct si_device
{
   core_system_t *system;
   si_device_class_t device_class;
   si_device_kind_t type;
   int number; /* the port */
} si_device_t;

si_device_t *si_device_new(core_system_t *system, si_device_kind_t type, int number);
/* NULL is let be */
void si_device_free(si_device_t *device);
void si_device_do_state(si_device_t *device, struct pointer_wrap *p);

/* The request in buffer, which is of SI_BUFFER_SIZE, is answered there: the size of the response, 0
 * where it is not ready, to be asked for again after that interval, or -1 for none */
int si_device_run_buffer(si_device_t *device, u8 *buffer, int request_length);
int si_device_transfer_interval(si_device_t *device);

/* The input, where it is a success */
si_data_response_t si_device_get_data(si_device_t *device, u32 *hi, u32 *lo);

/* Send a command directly (no detour per buffer). is_poll is whether the port is polled. */
void si_device_send_command(si_device_t *device, u32 command, bool is_poll);

/* The one it scheduled with si_schedule_event */
void si_device_on_event(si_device_t *device, u64 userdata);

/* For the devices */

/* Only the three high bytes of an ID are used. */
int si_respond_id(u8 *buffer, u32 id);
/* What si_device_get_data gave */
int si_respond_data(u8 *buffer, u32 hi, u32 lo);

int si_gba_transfer_time(const struct system_timers *timers, u8 command);

RETRO_END_DECLS

#endif
