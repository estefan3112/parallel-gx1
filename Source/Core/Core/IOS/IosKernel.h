/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_IOS_KERNEL_H
#define CORE_IOS_IOS_KERNEL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/RetroDeque.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MemmapC.h"
#include "Core/IOS/ES/EsCore.h"
#include "Core/IOS/FS/FsCore.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/IosRequest.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct wii_ipc;

/* IOS, the system that runs on the Wii's ARM CPU, Starlet: its kernel, which takes the PPC's
 * requests to its devices, and starts titles and other versions of itself. None of its code is
 * emulated. */

typedef struct ios_kernel ios_kernel_t;
typedef struct ios_device ios_device_t;

/* What there is of a device. NULL is what most of them do: open and close as ios_device_open and
 * ios_device_close, a state of ios_device_do_state alone, no update, a plain free, and the other
 * requests refused. */
typedef struct ios_device_ops
{
   void (*destroy)(ios_device_t *device);
   void (*do_state)(ios_device_t *device, struct pointer_wrap *p);
   /* The kernel replies with the descriptor on success */
   ios_reply_t (*open)(ios_device_t *device, const ios_open_request_t *request);
   ios_reply_t (*close)(ios_device_t *device, uint32_t fd);
   ios_reply_t (*read)(ios_device_t *device, const ios_transfer_request_t *request);
   ios_reply_t (*write)(ios_device_t *device, const ios_transfer_request_t *request);
   ios_reply_t (*seek)(ios_device_t *device, const ios_seek_request_t *request);
   ios_reply_t (*ioctl)(ios_device_t *device, const ios_ioctl_request_t *request);
   ios_reply_t (*ioctlv)(ios_device_t *device, const ios_ioctlv_request_t *request);
   /* Regularly while it is open, or always */
   void (*update)(ios_device_t *device);
   bool always_update;
} ios_device_ops_t;

/* In savestates */
#define IOS_DEVICE_STATIC 0u /* there as long as the kernel is */
#define IOS_DEVICE_OH0 1u    /* made when it is opened, for a descriptor of its own */

/* A longer name is cut */
#define IOS_DEVICE_NAME_SIZE 64

/* The start of each device's own struct, which malloc made unless it has a destroy */
struct ios_device
{
   const ios_device_ops_t *ops;
   ios_kernel_t *kernel;
   char name[IOS_DEVICE_NAME_SIZE];
   uint32_t type; /* IOS_DEVICE_* */
   bool is_active;
};

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type);
void ios_device_do_state(ios_device_t *device, struct pointer_wrap *p);
ios_reply_t ios_device_open(ios_device_t *device);
ios_reply_t ios_device_close(ios_device_t *device);
/* To an IPC_CMD_* that it does not have */
ios_reply_t ios_device_unsupported(const ios_device_t *device, uint32_t command);
/* One that says yes to its commands and does nothing */
ios_device_t *ios_stub_device_new(ios_kernel_t *kernel, const char *name);

#define IOS_MAX_DESCRIPTORS 0x18
#define IOS_MAX_DEVICES 64

/* What answers the network's requests (Network/Socket.h) */
struct ios_sockets;

struct ios_kernel
{
   /* The console it runs, NULL when it only manages a NAND, and these parts of it */
   core_system_t *system;
   memory_manager_t *memory;
   core_timing_t *timing;
   struct wii_ipc *ipc;

   uint64_t title_id;

   /* Always there, but for MIOS's, which has neither a file system nor titles */
   nand_fs_t *nand;
   fs_core_t fs;
   es_core_t es;
   iosc_t iosc;
   bool owns_nand_root;

   struct ios_sockets *sockets; /* NULL without a network */

   /* The static devices, sorted by name: their state is saved in this order */
   ios_device_t *devices[IOS_MAX_DEVICES];
   /* When each was made. They go newest first, so a device outlives later ones. */
   uint32_t device_ages[IOS_MAX_DEVICES];
   uint32_t num_devices;
   uint32_t num_devices_made;

   /* A static device or one that is the descriptor's own; NULL when it is free */
   ios_device_t *descriptors[IOS_MAX_DESCRIPTORS];

   /* There are no processes, so only the PPC's user and group are known */
   uint32_t ppc_uid;
   uint16_t ppc_gid;

   u32_deque_t requests; /* addresses, from the PPC */
   u32_deque_t replies;  /* and to it */
   uint64_t last_reply_time;
   bool ipc_paused;
};

/* The version of a title that is an IOS */
#define IOS_TITLE(version) (UINT64_C(0x0000000100000000) | (version))

/* The one the console runs, with the devices that version has; NULL when out of memory */
ios_kernel_t *ios_kernel_new(core_system_t *system, uint64_t title_id);
/* One for the NAND alone, while the console has none */
ios_kernel_t *ios_kernel_new_for_nand(void);
/* NULL is let be */
void ios_kernel_free(ios_kernel_t *ios);
void ios_kernel_do_state(ios_kernel_t *ios, struct pointer_wrap *p);

uint32_t ios_kernel_version(const ios_kernel_t *ios);

/* Takes a static device, in place of one of that name */
void ios_kernel_add_device(ios_kernel_t *ios, ios_device_t *device);
/* Lent; NULL when there is none */
ios_device_t *ios_kernel_find_device(const ios_kernel_t *ios, const char *name);
ios_device_t *ios_kernel_device_of(const ios_kernel_t *ios, uint32_t fd);
void ios_kernel_update_devices(ios_kernel_t *ios);

/* The IPC with the PPC: a request it makes, and the next one or a reply when it can take them */
void ios_kernel_request(ios_kernel_t *ios, uint32_t address);
void ios_kernel_update_ipc(ios_kernel_t *ios);
/* The reply to a request a device did not reply to at once, from the CPU thread */
void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value);
/* In that many cycles, from any thread as from says */
void ios_kernel_reply_in(ios_kernel_t *ios, const ios_request_t *request, int32_t value,
      int64_t cycles, ct_from_t from);
/* The same for the request at address, at once */
void ios_kernel_reply_at(ios_kernel_t *ios, uint32_t address, int32_t value, ct_from_t from);
/* When the kernel is up: the PPC can make requests */
void ios_kernel_init_ipc(ios_kernel_t *ios);

/* Loads a program from the NAND and starts the PPC with it, with what this IOS tells it in
 * memory */
bool ios_kernel_bootstrap_ppc(ios_kernel_t *ios, const char *path);
/* Another IOS in place of this one, which is freed: at once when the emulation is not running. Its
 * program at path, or none for NULL, has to be on the NAND, though only the part of it for the PPC
 * is used. With hang_ppc the PPC waits for good. */
bool ios_kernel_boot_ios(ios_kernel_t *ios, uint64_t title_id, bool hang_ppc, const char *path);

/* The system's IOS */
void ios_init(core_system_t *system);
void ios_shutdown(core_system_t *system);

/* From C++ still */

/* The devices of the kernel's version but for the first ones */
void ios_kernel_add_devices(ios_kernel_t *ios);
ios_device_t *ios_es_device_new(ios_kernel_t *ios);
/* A device on the USB port, by its path or, for NULL, by a state that is loaded into it */
ios_device_t *ios_oh0_device_new(ios_kernel_t *ios, const char *path);
/* IOS for a GameCube game: the console becomes one */
void ios_load_mios(core_system_t *system);
/* The events of ES and the disc drive */
void ios_register_device_events(core_timing_t *timing);
void ios_sockets_free(struct ios_sockets *sockets);
void ios_sockets_do_state(struct ios_sockets *sockets, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
