/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_SOCKET_CONTEXT_H
#define COMMON_SOCKET_CONTEXT_H

#ifdef _WIN32
#include <winsock2.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Winsock started for as long as its owner uses sockets; nothing on other systems. Winsock
 * counts WSAStartup calls itself and tears down at the matching last WSACleanup, so each
 * context makes its own pair and nothing is shared between threads. */
typedef struct common_socket_context
{
   int started;
} common_socket_context_t;

void common_socket_context_init(common_socket_context_t *context);
/* After the owner's last socket is closed */
void common_socket_context_free(common_socket_context_t *context);

#ifdef __cplusplus
}
#endif

#endif
