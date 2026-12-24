/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_IP_HOST_NETWORK_H
#define CORE_IOS_NETWORK_IP_HOST_NETWORK_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* How the host is on the network. All addresses are IPv4 in the host's byte order. */

/* As one, from its four bytes */
#define HOST_IPV4(a, b, c, d) \
   (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct host_route
{
   uint32_t destination;
   uint32_t netmask;
   uint32_t gateway;
} host_route_t;

/* A title's buffer for them holds far fewer; the rest are dropped */
#define HOST_MAX_ROUTES 32

/* The interface that goes to the Internet */
typedef struct host_interface
{
   uint32_t address;
   uint32_t netmask;
   uint32_t broadcast;
   host_route_t routes[HOST_MAX_ROUTES];
   uint32_t num_routes;
} host_interface_t;

/* One that is made up when the host has none that is known. From the CPU thread. */
void host_default_interface(host_interface_t *out);
/* 0 when it is not known */
uint32_t host_dns_server(void);

RETRO_END_DECLS

#endif
