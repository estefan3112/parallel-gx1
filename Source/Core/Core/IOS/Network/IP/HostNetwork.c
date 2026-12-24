/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/HostSockets.h"
#include "Core/IOS/Network/IP/HostNetwork.h"

#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#if !defined(_WIN32) && !defined(__SWITCH__)
#include <ifaddrs.h>
#include <resolv.h>
#endif
#ifdef __linux__
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#endif

#include "Common/Logging/LogC.h"
#include "Common/Network.h"

static void add_route(host_interface_t *host, uint32_t destination, uint32_t netmask,
      uint32_t gateway)
{
   if (host->num_routes < HOST_MAX_ROUTES)
   {
      host_route_t *const route = &host->routes[host->num_routes++];
      route->destination        = destination;
      route->netmask            = netmask;
      route->gateway            = gateway;
   }
}

#if defined(_WIN32)

/* All routes, and the index of the first interface that has a default one; 0 for none */
static DWORD read_routes(host_interface_t *out)
{
   MIB_IPFORWARDTABLE *table = NULL;
   DWORD size                = 0;
   DWORD index               = 0;
   DWORD i;

   if (GetIpForwardTable(NULL, &size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
      table = (MIB_IPFORWARDTABLE*)malloc(size);
   if (table && GetIpForwardTable(table, &size, FALSE) == NO_ERROR)
   {
      for (i = 0; i < table->dwNumEntries; i++)
      {
         const MIB_IPFORWARDROW *const row = &table->table[i];
         add_route(out, ntohl(row->dwForwardDest), ntohl(row->dwForwardMask),
               ntohl(row->dwForwardNextHop));
         if (!index && row->dwForwardDest == 0)
            index = row->dwForwardIfIndex;
      }
   }
   free(table);
   return index;
}

static bool read_interface(host_interface_t *out)
{
   const DWORD index      = read_routes(out);
   MIB_IPADDRTABLE *table = NULL;
   DWORD size             = 0;
   bool found             = false;
   DWORD i;

   if (index && GetIpAddrTable(NULL, &size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
      table = (MIB_IPADDRTABLE*)malloc(size);
   if (table && GetIpAddrTable(table, &size, FALSE) == NO_ERROR)
   {
      for (i = 0; i < table->dwNumEntries && !found; i++)
      {
         const MIB_IPADDRROW *const row = &table->table[i];
         if (row->dwIndex != index)
            continue;
         out->address   = ntohl(row->dwAddr);
         out->netmask   = ntohl(row->dwMask);
         out->broadcast = ntohl(row->dwBCastAddr);
         found          = true;
      }
   }
   free(table);
   return found;
}

uint32_t host_dns_server(void)
{
   IP_ADAPTER_ADDRESSES *adapters = NULL;
   ULONG size                     = 0;
   ULONG result                   = ERROR_BUFFER_OVERFLOW;
   DWORD index                    = 0;
   uint32_t server                = 0;
   int tries;

   /* What there is can grow meanwhile */
   for (tries = 0; tries < 5 && result == ERROR_BUFFER_OVERFLOW; tries++)
   {
      result = GetAdaptersAddresses(AF_INET, 0, NULL, adapters, &size);
      if (result == ERROR_BUFFER_OVERFLOW)
      {
         free(adapters);
         adapters = (IP_ADAPTER_ADDRESSES*)malloc(size);
         if (!adapters)
            return 0;
      }
   }
   if (result == NO_ERROR
         && GetBestInterface((IPAddr)htonl(HOST_IPV4(8, 8, 8, 8)), &index) == NO_ERROR)
   {
      const IP_ADAPTER_ADDRESSES *adapter;
      for (adapter = adapters; adapter && !server; adapter = adapter->Next)
      {
         if (adapter->IfIndex != index || !adapter->FirstDnsServerAddress
               || adapter->OperStatus != IfOperStatusUp)
            continue;
         server = ntohl(((const struct sockaddr_in*)
                  adapter->FirstDnsServerAddress->Address.lpSockaddr)->sin_addr.s_addr);
      }
   }
   free(adapters);
   return server;
}

#else

#ifdef __linux__
/* The kernel's routes, through an open netlink socket */
static void request_routes(int sock, host_interface_t *out)
{
   /* What is asked and the kernel's reply, which is large for the stack: IOS runs on the CPU thread
    * alone */
   static union
   {
      struct nlmsghdr header;
      char bytes[8192];
   } buffer;
   struct nlmsghdr *message = &buffer.header;
   unsigned length          = 0;

   memset(&buffer, 0, sizeof(buffer));
   message->nlmsg_len   = NLMSG_LENGTH(sizeof(struct rtmsg));
   message->nlmsg_type  = RTM_GETROUTE;
   message->nlmsg_flags = NLM_F_DUMP | NLM_F_REQUEST;
   message->nlmsg_pid   = (unsigned)getpid();
   if (send(sock, message, message->nlmsg_len, 0) < 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Failed to send netlink request (%s)", common_net_str_error());
      return;
   }

   memset(&buffer, 0, sizeof(buffer));
   for (;;)
   {
      const int received = (int)recv(sock, buffer.bytes + length, sizeof(buffer) - length, 0);

      message = (struct nlmsghdr*)(void*)(buffer.bytes + length);
      if (received < 0 || !NLMSG_OK(message, (unsigned)received)
            || message->nlmsg_type == NLMSG_ERROR)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "Failed to receive netlink response (%s)",
               received < 0 ? common_net_str_error() : "an error or too long");
         return;
      }
      if (message->nlmsg_type == NLMSG_DONE)
         break;
      length += (unsigned)received;
      if (!(message->nlmsg_flags & NLM_F_MULTI))
         break;
   }

   for (message = &buffer.header; NLMSG_OK(message, length); message = NLMSG_NEXT(message, length))
   {
      const struct rtmsg *const route = (const struct rtmsg*)NLMSG_DATA(message);
      const struct rtattr *attribute  = RTM_RTA(route);
      unsigned attributes_size        = (unsigned)RTM_PAYLOAD(message);
      uint32_t destination            = 0;
      uint32_t gateway                = 0;

      /* The Wii has no other */
      if (message->nlmsg_type != RTM_NEWROUTE || route->rtm_family != AF_INET)
         continue;
      while (RTA_OK(attribute, attributes_size))
      {
         if (attribute->rta_type == RTA_GATEWAY)
            memcpy(&gateway, RTA_DATA(attribute), sizeof(gateway));
         else if (attribute->rta_type == RTA_DST)
            memcpy(&destination, RTA_DATA(attribute), sizeof(destination));
         attribute = RTA_NEXT(attribute, attributes_size);
      }
      add_route(out, ntohl(destination),
            route->rtm_dst_len ? 0xffffffffu << (32 - route->rtm_dst_len) : 0, ntohl(gateway));
   }
}

static void read_routes(host_interface_t *out)
{
   const int sock = socket(PF_NETLINK, SOCK_DGRAM, NETLINK_ROUTE);
   struct timeval timeout;

   timeout.tv_sec  = 2;
   timeout.tv_usec = 0;
   if (sock < 0 || setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Failed to open netlink socket, error %s", common_net_str_error());
   else
      request_routes(sock, out);
   if (sock >= 0)
      close(sock);
}
#endif

#if defined(__ANDROID__) || defined(__SWITCH__)
/* getifaddrs() needs API 24, and the Switch has none */
static bool read_interface(host_interface_t *out)
{
   (void)out;
   return false;
}
#else
static uint32_t ipv4_of(const struct sockaddr *address)
{
   return address ? ntohl(((const struct sockaddr_in*)(const void*)address)->sin_addr.s_addr) : 0;
}

/* The address the host uses for the Internet, taken as that of its default interface; 0 for none.
 * Nothing is sent: any address and port do. */
static uint32_t internet_address(void)
{
   const int sock = socket(AF_INET, SOCK_DGRAM, 0);
   struct sockaddr_in name;
   socklen_t length = sizeof(name);
   uint32_t address = 0;

   if (sock < 0)
      return 0;
   memset(&name, 0, sizeof(name));
   name.sin_family      = AF_INET;
   name.sin_addr.s_addr = htonl(HOST_IPV4(8, 8, 8, 8));
   name.sin_port        = htons(53);
   if (connect(sock, (const struct sockaddr*)&name, sizeof(name)) == 0
         && getsockname(sock, (struct sockaddr*)&name, &length) == 0)
      address = ntohl(name.sin_addr.s_addr);
   close(sock);
   return address;
}

static bool read_interface(host_interface_t *out)
{
   const uint32_t address = internet_address();
   struct ifaddrs *interfaces;
   const struct ifaddrs *i;

   if (!address || getifaddrs(&interfaces) != 0)
      return false;
   for (i = interfaces; i; i = i->ifa_next)
   {
      if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && ipv4_of(i->ifa_addr) == address)
         break;
   }
   if (i)
   {
#ifdef __linux__
      read_routes(out);
#endif
      /* Not fully correct, but there is a gateway at least */
      if (out->num_routes == 0)
         add_route(out, 0, 0, ipv4_of(i->ifa_dstaddr));
      out->address   = address;
      out->netmask   = ipv4_of(i->ifa_netmask);
      out->broadcast = ipv4_of(i->ifa_broadaddr);
   }
   freeifaddrs(interfaces);
   return i != NULL;
}
#endif

uint32_t host_dns_server(void)
{
#if !defined(__ANDROID__) && !defined(__SWITCH__)
   int i;

   if (res_init() == 0)
   {
      for (i = 0; i < _res.nscount; i++)
      {
         if (_res.nsaddr_list[i].sin_family == AF_INET)
            return ntohl(_res.nsaddr_list[i].sin_addr.s_addr);
      }
   }
   else
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Call to res_init failed");
   }
#endif
   return 0;
}

#endif

void host_default_interface(host_interface_t *out)
{
   out->num_routes = 0;
   if (read_interface(out))
      return;
   out->address    = HOST_IPV4(10, 0, 1, 30);
   out->netmask    = HOST_IPV4(255, 255, 255, 0);
   out->broadcast  = HOST_IPV4(10, 0, 1, 255);
   out->num_routes = 0;
   add_route(out, 0, 0, HOST_IPV4(10, 0, 1, 1));
}
