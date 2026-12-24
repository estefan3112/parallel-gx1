/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_NETWORK_CAPTURE_H
#define CORE_NETWORK_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct sockaddr;

/* What a game sends and receives over the network, captured as the settings ask when it does:
 * nothing, the raw SSL streams, or everything as PCAP, in files next to each other. The sockets are
 * the host's. From any thread, but for network_capture_close. */

/* One starts over that may have been another before */
void network_capture_new_socket(int32_t socket);

/* What went through an SSL connection, in clear text */
void network_capture_ssl_read(const void *data, size_t length, int32_t socket);
void network_capture_ssl_write(const void *data, size_t length, int32_t socket);

/* With the IPv4 address it is from or to; NULL for the one the socket is connected with */
void network_capture_read(const void *data, size_t length, int32_t socket,
      const struct sockaddr *from);
void network_capture_write(const void *data, size_t length, int32_t socket,
      const struct sockaddr *to);

/* An Ethernet frame of the Broadband Adapter */
void network_capture_frame(const void *data, size_t length);

/* Writes what is still queued and closes the file, once nothing captures any more */
void network_capture_close(void);

RETRO_END_DECLS

#endif
