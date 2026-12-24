/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_BBA_BBA_H
#define CORE_HW_EXI_BBA_BBA_H

/* What is between the broadband adapter (EXI_DeviceEthernet.c) and the networks it can be on.
 *
 * Each network is made with the adapter and freed with it, which ends what it runs. The CPU thread
 * makes all of its calls: activate, each time the program resets the adapter, true where it is up,
 * and send, a frame that is lent.
 *
 * The frames for the program come on a thread of the network's own, which puts each right where
 * exi_ethernet_frame says. The adapter's registers and memory are the CPU thread's alone: it takes
 * the frames from there. */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Network.h"

RETRO_BEGIN_DECLS

struct exi_ethernet;

/* The largest frame the adapter is given: all that a common_net_frame_t has room for */
#define BBA_RECV_SIZE 0x800u

/* The CPU thread: the frame is gone, and the program is told */
void exi_ethernet_send_complete(struct exi_ethernet *eth);
/* The network's thread: the room for the next frame that comes, whose size is to be set, and then
 * that it is there. One that comes while the adapter is full is lost. */
common_net_frame_t *exi_ethernet_frame(struct exi_ethernet *eth);
void exi_ethernet_push_frame(struct exi_ethernet *eth);
bool exi_ethernet_is_full(const struct exi_ethernet *eth);
/* The CPU thread: the address the program gave the adapter */
common_mac_address_t exi_ethernet_mac_address(const struct exi_ethernet *eth);

/* A TAP device of the host */
struct bba_tap;
struct bba_tap *bba_tap_new(struct exi_ethernet *eth);
void bba_tap_free(struct bba_tap *tap);
bool bba_tap_activate(struct bba_tap *tap);
bool bba_tap_send(struct bba_tap *tap, const u8 *frame, u32 size);

/* XLink Kai's client at address, which knows this by its identifier */
struct bba_xlink;
struct bba_xlink *bba_xlink_new(struct exi_ethernet *eth, const char *address,
      const char *identifier, bool show_chat);
void bba_xlink_free(struct bba_xlink *xlink);
bool bba_xlink_activate(struct bba_xlink *xlink);
bool bba_xlink_send(struct bba_xlink *xlink, const u8 *frame, u32 size);

/* A network here, whose connections are the host's sockets */
struct bba_builtin;
struct bba_builtin *bba_builtin_new(struct exi_ethernet *eth, const char *dns_address,
      const char *local_address);
void bba_builtin_free(struct bba_builtin *net);
bool bba_builtin_activate(struct bba_builtin *net);
bool bba_builtin_send(struct bba_builtin *net, const u8 *frame, u32 size);
/* The program starts or stops receiving */
void bba_builtin_set_receiving(struct bba_builtin *net, bool receiving);

/* The other instances on this machine */
struct bba_ipc;
struct bba_ipc *bba_ipc_new(struct exi_ethernet *eth);
void bba_ipc_free(struct bba_ipc *ipc);
bool bba_ipc_activate(struct bba_ipc *ipc);
bool bba_ipc_send(struct bba_ipc *ipc, const u8 *frame, u32 size);

RETRO_END_DECLS

#endif
