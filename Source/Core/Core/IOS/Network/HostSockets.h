/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_HOST_SOCKETS_H
#define CORE_IOS_NETWORK_HOST_SOCKETS_H

/* The host's sockets, for what emulates some with them */

#ifdef _WIN32
/* Each needs the one before it */
#include <winsock2.h>

#include <ws2tcpip.h>

#include <iphlpapi.h>

typedef WSAPOLLFD host_pollfd_t;
#define host_socket_close closesocket
#else
/* Which some systems' others need */
#include <sys/types.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct pollfd host_pollfd_t;
#define host_socket_close close
#endif

#endif
