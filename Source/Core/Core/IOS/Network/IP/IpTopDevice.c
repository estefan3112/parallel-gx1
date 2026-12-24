/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/HostSockets.h"
#include "Core/IOS/Network/IP/IpTopDevice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <queues/mpsc_stack.h>

#include "Common/Logging/LogC.h"
#include "Common/Network.h"
#include "Common/SocketContext.h"
#include "Common/WorkQueue.h"
#include "Core/IOS/Network/IP/HostNetwork.h"
#include "Core/IOS/Network/IosSockets.h"
#include "Core/IOS/Network/MacAddress.h"
#include "Core/Wc24Patches.h"

/* Those that wait for a socket are in IosSockets.h */
enum
{
   IOCTL_SO_CLOSE = 3,
   IOCTL_SO_GETPEERNAME = 6,
   IOCTL_SO_GETSOCKNAME,
   IOCTL_SO_GETSOCKOPT,
   IOCTL_SO_SETSOCKOPT,
   IOCTL_SO_LISTEN,
   IOCTL_SO_POLL,
   IOCTL_SO_SHUTDOWN = 14,
   IOCTL_SO_SOCKET,
   IOCTL_SO_GETHOSTID,
   IOCTL_SO_GETHOSTBYNAME,
   IOCTL_SO_GETHOSTBYADDR,
   IOCTLV_SO_GETNAMEINFO,
   IOCTL_SO_GETLASTERROR,
   IOCTL_SO_INETATON,
   IOCTL_SO_INETPTON,
   IOCTL_SO_INETNTOP,
   IOCTLV_SO_GETADDRINFO,
   IOCTL_SO_SOCKATMARK,
   IOCTLV_SO_STARTUP,
   IOCTLV_SO_CLEANUP,
   IOCTLV_SO_GETINTERFACEOPT,
   IOCTLV_SO_SETINTERFACEOPT,
   IOCTL_SO_SETINTERFACE,
   IOCTL_SO_INITINTERFACE,
   IOCTL_SO_ICMPSOCKET = 0x30,
   IOCTLV_SO_ICMPPING,
   IOCTL_SO_ICMPCANCEL,
   IOCTL_SO_ICMPCLOSE
};

#define SO_ERROR_INVALID_REQUEST -51
#define SO_ERROR_HOST_NOT_FOUND -305

/* What is looked up can take long, so the network worker does it. The request stays where it is in
 * emulated memory until it is replied to. */
typedef struct lookup
{
   ios_request_t request;
   uint32_t type; /* IOCTL_SO_* or IOCTLV_SO_* */
} lookup_t;

typedef struct lookup_reply
{
   mpsc_stack_node_t link; /* first: the drained chain is cast back */
   ios_request_t request;
   int32_t value;
} lookup_reply_t;

typedef struct ip_top_device
{
   ios_device_t base;
   common_socket_context_t socket_context;
   work_queue_t lookups;
   /* From the worker, for the CPU thread to pass on */
   mpsc_stack_t replies;
} ip_top_device_t;

/* The names a host can have are at most this long */
#define MAX_TEXT_SIZE 1025

/* Text in emulated memory, terminated or, when size is not 0, at most that long, into out of
 * MAX_TEXT_SIZE chars */
static void copy_text(const memory_manager_t *memory, uint32_t address, uint32_t size, char *out)
{
   size_t length;
   const char *const text = (const char*)mem_get_pointer_and_size(memory, address, &length);
   size_t i;

   if (size && size < length)
      length = size;
   for (i = 0; text && i < length && i < MAX_TEXT_SIZE - 1 && text[i]; i++)
      out[i] = text[i];
   out[i] = '\0';
}

/* Sockets */

/* An option is a number, but for this one, which is two */
#define LEVEL_SOCKET 0xffffu
#define OPTION_LINGER 0x80u
#define OPTION_ERROR 0x1009u

static bool is_linger(uint32_t level, uint32_t name)
{
   return level == LEVEL_SOCKET && name == OPTION_LINGER;
}

static int host_option_level(uint32_t level)
{
   if (level == LEVEL_SOCKET)
      return SOL_SOCKET;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "SO_SETSOCKOPT: unknown level %u", (unsigned)level);
   return (int)level;
}

static int host_option_name(uint32_t name)
{
   switch (name)
   {
      case 0x4:
         return SO_REUSEADDR;
      case 0x100:
         return SO_OOBINLINE;
      case 0x1001:
         return SO_SNDBUF;
      case 0x1002:
         return SO_RCVBUF;
      case 0x1003:
         return SO_SNDLOWAT;
      case 0x1004:
         return SO_RCVLOWAT;
      case 0x1008:
         return SO_TYPE;
      case OPTION_ERROR:
         return SO_ERROR;
      default:
         break;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "SO_SETSOCKOPT: unknown optname %u", (unsigned)name);
   return (int)name;
}

static int32_t get_option(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = kernel->memory;
   const uint32_t arguments       = request->buffer_out;
   const int32_t fd               = (int32_t)mem_read_u32(memory, arguments);
   const uint32_t level           = mem_read_u32(memory, arguments + 4);
   const uint32_t name            = mem_read_u32(memory, arguments + 8);
   const int32_t host             = ios_socket_host(kernel->sockets, fd);
   int32_t result;

   if (is_linger(level, name))
   {
      struct linger linger;
      socklen_t length = sizeof(linger);

      memset(&linger, 0, sizeof(linger));
      result = getsockopt(host, SOL_SOCKET, SO_LINGER, (char*)&linger, &length);
      result = ios_sockets_result(result, "SO_GETSOCKOPT", false);
      mem_write_u32(memory, 8, arguments + 0xc);
      mem_write_u32(memory, (uint32_t)linger.l_onoff, arguments + 0x10);
      mem_write_u32(memory, (uint32_t)linger.l_linger, arguments + 0x14);
   }
   else
   {
      int value        = 0;
      socklen_t length = sizeof(value);

      result = getsockopt(host, host_option_level(level), host_option_name(name), (char*)&value,
            &length);
      result = ios_sockets_result(result, "SO_GETSOCKOPT", false);
      if (level == LEVEL_SOCKET && name == OPTION_ERROR)
         value = ios_socket_error(value);
      mem_write_u32(memory, sizeof(uint32_t), arguments + 0xc);
      mem_write_u32(memory, (uint32_t)value, arguments + 0x10);
   }
   return result;
}

static int32_t set_option(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = kernel->memory;
   const uint32_t arguments             = request->buffer_in;
   const int32_t fd                     = (int32_t)mem_read_u32(memory, arguments);
   const uint32_t level                 = mem_read_u32(memory, arguments + 4);
   const uint32_t name                  = mem_read_u32(memory, arguments + 8);
   const uint32_t length                = mem_read_u32(memory, arguments + 0xc);
   const int32_t host                   = ios_socket_host(kernel->sockets, fd);
   int result;

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_SETSOCKOPT(%08x, %08x, %08x, %08x)", (unsigned)fd, (unsigned)level,
         (unsigned)name, (unsigned)length);

   /* TODO: bug booto about this, 0x2005 most likely timeout related, default value on Wii is ,
    * 0x2001 is most likely tcpnodelay */
   if (level == 6 && (name == 0x2005 || name == 0x2001))
      return 0;
   if (is_linger(level, name))
   {
      struct linger linger;
      if (length < 8)
         return -SO_EINVAL;
      linger.l_onoff  = mem_read_u32(memory, arguments + 0x10) != 0;
      linger.l_linger = (unsigned short)mem_read_u32(memory, arguments + 0x14);
      result = setsockopt(host, SOL_SOCKET, SO_LINGER, (const char*)&linger, sizeof(linger));
   }
   else
   {
      const int value = (int)mem_read_u32(memory, arguments + 0x10);
      if (length < sizeof(value))
         return -SO_EINVAL;
      result = setsockopt(host, host_option_level(level), host_option_name(name),
            (const char*)&value, sizeof(value));
   }
   return ios_sockets_result(result, "SO_SETSOCKOPT", false);
}

/* The address of the socket, or of its peer */
static int32_t get_name(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = kernel->memory;
   const uint32_t size            = request->buffer_out_size;
   const bool is_peer             = request->request == IOCTL_SO_GETPEERNAME;
   const int32_t host =
         ios_socket_host(kernel->sockets, (int32_t)mem_read_u32(memory, request->buffer_in));
   struct sockaddr name;
   socklen_t length = sizeof(name);
   int result;

   memset(&name, 0, sizeof(name));
   result = is_peer ? getpeername(host, &name, &length) : getsockname(host, &name, &length);
   if (size < 2 + sizeof(name.sa_data))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "The buffer for a socket's name is too small. Truncating");
   if (size > 0)
      mem_write_u8(memory, (uint8_t)size, request->buffer_out);
   if (size > 1)
      mem_write_u8(memory, (uint8_t)(is_peer ? AF_INET : name.sa_family),
            request->buffer_out + 1);
   if (size > 2)
      mem_copy_to_emu(memory, request->buffer_out + 2, name.sa_data,
            size - 2 < sizeof(name.sa_data) ? size - 2 : sizeof(name.sa_data));
   return result;
}

static int32_t do_listen(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   const int32_t fd  = (int32_t)mem_read_u32(kernel->memory, request->buffer_in);
   const int backlog = (int)mem_read_u32(kernel->memory, request->buffer_in + 4);
   return ios_sockets_result(listen(ios_socket_host(kernel->sockets, fd), backlog), "SO_LISTEN",
         false);
}

static int32_t shut_down(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   if (request->buffer_in == 0 || request->buffer_in_size < 8)
      return -SO_EINVAL;
   return ios_socket_shut_down(kernel->sockets,
         (int32_t)mem_read_u32(kernel->memory, request->buffer_in),
         mem_read_u32(kernel->memory, request->buffer_in + 4));
}

/* Addresses */

/* A dotted IPv4 address to the 4 bytes at out; false when it is not one */
static bool parse_ipv4(const char *text, uint8_t *out)
{
   int octets       = 0;
   bool has_digit   = false;
   unsigned value   = 0;

   for (; *text; text++)
   {
      if (*text >= '0' && *text <= '9')
      {
         if (!has_digit && ++octets > 4)
            return false;
         value     = (has_digit ? value * 10 : 0) + (unsigned)(*text - '0');
         has_digit = true;
         if (value > 255)
            return false;
         out[octets - 1] = (uint8_t)value;
      }
      else if (*text == '.' && has_digit && octets < 4)
      {
         has_digit = false;
      }
      else
      {
         return false;
      }
   }
   return octets == 4;
}

static int32_t text_to_address(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   char text[MAX_TEXT_SIZE];
   uint8_t address[4];

   copy_text(kernel->memory, request->buffer_in, 0, text);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_INETPTON (Translating: %s)", text);
   if (!parse_ipv4(text, address))
      return 0;
   mem_copy_to_emu(kernel->memory, request->buffer_out + 4, address, sizeof(address));
   return 1;
}

static int32_t address_to_text(ios_kernel_t *kernel, const ios_ioctl_request_t *request)
{
   char text[16];
   const uint32_t address = mem_read_u32(kernel->memory, request->buffer_in + 8);

   /* Not terminated */
   sprintf(text, "%u.%u.%u.%u", (unsigned)(address >> 24), (unsigned)((address >> 16) & 0xff),
         (unsigned)((address >> 8) & 0xff), (unsigned)(address & 0xff));
   mem_copy_to_emu(kernel->memory, request->buffer_out, text, strlen(text));
   return 0;
}

static int32_t get_host_id(void)
{
   host_interface_t host;
   host_default_interface(&host);
   return (int32_t)host.address;
}

static int32_t get_interface_option(ios_kernel_t *kernel, const ios_ioctlv_request_t *request)
{
   memory_manager_t *const memory = kernel->memory;
   const uint32_t arguments       = request->in_vectors[0].address;
   const uint32_t level           = mem_read_u32(memory, arguments);
   const uint32_t option          = mem_read_u32(memory, arguments + 4);
   /* The option, and its size */
   const uint32_t out       = request->io_vectors[0].address;
   const uint32_t out_size  = request->io_vectors[1].address;

   if (level != 0xfffe)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "GetInterfaceOpt: received invalid request with param0=%08x", (unsigned)level);
      return SO_ERROR_INVALID_REQUEST;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTLV_SO_GETINTERFACEOPT(%08X, %08X)", (unsigned)level, (unsigned)option);

   switch (option)
   {
      case 0x1003: /* error */
         mem_write_u32(memory, 0, out);
         break;
      case 0x1004: /* mac address */
      {
         const common_mac_address_t mac = ios_mac_address();
         mem_copy_to_emu(memory, out, mac.bytes, sizeof(mac.bytes));
         break;
      }
      case 0x1005: /* link state */
      case 0x4002: /* ip addr numberHandle */
         mem_write_u32(memory, 1, out);
         break;
      case 0x3001:
         mem_write_u32(memory, 0x10, out);
         break;
      case 0x4003: /* ip addr table */
      {
         host_interface_t host;
         /* XXX: this isn't exactly right; the buffer can be larger than 12 bytes, in which case,
          * depending on some interface settings, SO can write 12 more bytes */
         mem_write_u32(memory, 0xc, out_size);
         host_default_interface(&host);
         mem_write_u32(memory, host.address, out);
         mem_write_u32(memory, host.netmask, out + 4);
         mem_write_u32(memory, host.broadcast, out + 8);
         break;
      }
      case 0x4005:
         /* The routing table's size, which is almost always 0x20 in IOS */
         mem_write_u32(memory, 0x20, out);
         break;
      case 0x4006: /* routing table */
      {
         const uint32_t max_size = mem_read_u32(memory, out_size);
         uint32_t size = request->io_vectors[0].size >= 8 ? mem_read_u32(memory, out + 4) : 0;
         host_interface_t host;
         uint32_t i;

         host_default_interface(&host);
         for (i = 0; i < host.num_routes; i++)
         {
            const host_route_t *const route = &host.routes[i];
            mem_write_u32(memory, route->destination, out + size);
            mem_write_u32(memory, route->netmask, out + size + 4);
            mem_write_u32(memory, route->gateway, out + size + 8);
            /* Unknown flags, of which the first was always 0 without a gateway */
            mem_write_u32(memory, route->gateway ? 1 : 0, out + size + 12);
            mem_write_u64(memory, 0, out + size + 16);
            size += 24;
            if (size >= max_size)
               break;
         }
         mem_write_u32(memory, size, out_size);
         break;
      }
      case 0x6003:
      case 0x600a:
      case 0x600c:
         mem_write_u32(memory, 0x80, out);
         break;
      case 0xb002:
         mem_write_u32(memory, 2, out);
         break;
      case 0xb003: /* dns server table */
      {
         const uint32_t server = host_dns_server();
         mem_write_u32(memory, server ? server : HOST_IPV4(8, 8, 8, 8), out);
         mem_write_u32(memory, HOST_IPV4(8, 8, 4, 4), out + 4);
         break;
      }
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "Unknown param2: %08X", (unsigned)option);
         break;
   }
   return 0;
}

/* Lookups, on the network worker */

static int32_t find_address(memory_manager_t *memory, const ios_ioctl_request_t *request)
{
   char name[MAX_TEXT_SIZE];
   const struct hostent *host;

   copy_text(memory, request->buffer_in, 0, name);
   host = gethostbyname(name);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_INETATON %s, found: %d", name, host != NULL);
   if (!host || !host->h_addr_list || !host->h_addr_list[0])
      return 0;
   mem_copy_to_emu(memory, request->buffer_out, host->h_addr_list[0], 4);
   return 1;
}

/* The struct it replies, whose parts the software expects right there: the name, the addresses and
 * the pointers to them */
#define HOST_ENTRY_SIZE 0x460u
#define HOST_ENTRY_NAME 0x10u
#define HOST_ENTRY_ADDRESSES 0x110u
#define HOST_ENTRY_POINTERS 0x340u
#define HOST_ENTRY_MAX_ADDRESSES 71u

static int32_t find_host(memory_manager_t *memory, const ios_ioctl_request_t *request)
{
   const uint32_t out      = request->buffer_out;
   const uint32_t pointers = out + HOST_ENTRY_POINTERS;
   char name[MAX_TEXT_SIZE];
   const struct hostent *host;
   size_t name_size;
   uint32_t i;

   if (request->buffer_out_size != HOST_ENTRY_SIZE)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Bad buffer size for IOCTL_SO_GETHOSTBYNAME");
      return -1;
   }
   copy_text(memory, request->buffer_in, 0, name);
   host = gethostbyname(name);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_GETHOSTBYNAME %s, found: %d", name, host != NULL);
   if (!host || host->h_addrtype != AF_INET || host->h_length != 4)
      return -1;
   name_size = strlen(host->h_name) + 1;
   if (name_size > HOST_ENTRY_ADDRESSES - HOST_ENTRY_NAME)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Hostname too long in IOCTL_SO_GETHOSTBYNAME");
      return -1;
   }

   mem_write_u32(memory, out + HOST_ENTRY_NAME, out);
   mem_copy_to_emu(memory, out + HOST_ENTRY_NAME, host->h_name, name_size);
   for (i = 0; i < HOST_ENTRY_MAX_ADDRESSES && host->h_addr_list[i]; i++)
   {
      mem_copy_to_emu(memory, out + HOST_ENTRY_ADDRESSES + i * 4, host->h_addr_list[i], 4);
      mem_write_u32(memory, out + HOST_ENTRY_ADDRESSES + i * 4, pointers + i * 4);
   }
   mem_write_u32(memory, 0, pointers + i * 4);
   /* No aliases, as on hardware */
   mem_write_u32(memory, pointers + i * 4, out + 4);
   mem_write_u16(memory, AF_INET, out + 8);
   mem_write_u16(memory, 4, out + 10);
   mem_write_u32(memory, pointers, out + 12);
   return 0;
}

/* Each in the list it replies, and where the addresses they have are behind them */
#define ADDRESS_INFO_SIZE 0x20u
#define ADDRESS_INFO_NAMES 0x460u
#define ADDRESS_INFO_NAME_SIZE 0x1cu

static int32_t find_address_info(memory_manager_t *memory, const ios_ioctlv_request_t *request)
{
   const mem_buffer_t *const node_text    = &request->in_vectors[0];
   const mem_buffer_t *const service_text = &request->in_vectors[1];
   const mem_buffer_t *const hints_buffer = &request->in_vectors[2];
   char node[MAX_TEXT_SIZE];
   char service[MAX_TEXT_SIZE];
   const char *node_name = NULL;
   struct addrinfo hints;
   struct addrinfo *infos = NULL;
   const struct addrinfo *info;
   uint32_t out      = request->io_vectors[0].address;
   uint32_t name_out = out + ADDRESS_INFO_NAMES;
   int error;

   if (hints_buffer->size)
   {
      memset(&hints, 0, sizeof(hints));
      hints.ai_flags    = (int)mem_read_u32(memory, hints_buffer->address);
      hints.ai_family   = (int)mem_read_u32(memory, hints_buffer->address + 4);
      hints.ai_socktype = (int)mem_read_u32(memory, hints_buffer->address + 8);
      hints.ai_protocol = (int)mem_read_u32(memory, hints_buffer->address + 0xc);
      hints.ai_addrlen  = (socklen_t)mem_read_u32(memory, hints_buffer->address + 0x10);
   }
   if (node_text->size)
   {
      copy_text(memory, node_text->address, node_text->size, node);
      node_name = wc24_patch_domain(node, strlen(node), false);
      if (!node_name)
         node_name = node;
   }
   if (service_text->size)
      copy_text(memory, service_text->address, service_text->size, service);

   error = getaddrinfo(node_name, service_text->size ? service : NULL,
         hints_buffer->size ? &hints : NULL, &infos);
   if (error)
   {
      /* gai_strerror isn't thread safe on Windows. Elsewhere these are not errno's errors. */
#ifdef _WIN32
      const char *const message = common_net_decode_error(error);
#else
      const char *const message = gai_strerror(error);
#endif
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "getaddrinfo failed with error %d: %s - hostname: %s, service: %s", error, message,
            node_name ? node_name : "(null)", service_text->size ? service : "(null)");
      return SO_ERROR_HOST_NOT_FOUND;
   }

   for (info = infos; info; info = info->ai_next)
   {
      mem_write_u32(memory, (uint32_t)info->ai_flags, out);
      mem_write_u32(memory, (uint32_t)info->ai_family, out + 0x04);
      mem_write_u32(memory, (uint32_t)info->ai_socktype, out + 0x08);
      mem_write_u32(memory, (uint32_t)info->ai_protocol, out + 0x0c);
      mem_write_u32(memory, (uint32_t)info->ai_addrlen, out + 0x10);
      /* The canonical name: the buffer of 0x834 has no space for it */
      mem_write_u32(memory, 0, out + 0x14);
      mem_write_u32(memory, info->ai_addr ? name_out : 0, out + 0x18);
      mem_write_u32(memory, info->ai_next ? out + ADDRESS_INFO_SIZE : 0, out + 0x1c);
      if (info->ai_addr)
      {
         mem_write_u8(memory, (uint8_t)info->ai_addrlen, name_out);
         mem_write_u8(memory, (uint8_t)info->ai_addr->sa_family, name_out + 1);
         mem_copy_to_emu(memory, name_out + 2, info->ai_addr->sa_data,
               sizeof(info->ai_addr->sa_data));
         name_out += ADDRESS_INFO_NAME_SIZE;
      }
      out += ADDRESS_INFO_SIZE;
   }
   freeaddrinfo(infos);
   return 0;
}

static void run_lookup(void *user, void *item)
{
   ip_top_device_t *const device  = (ip_top_device_t*)user;
   const lookup_t *const lookup   = (const lookup_t*)item;
   memory_manager_t *const memory = device->base.kernel->memory;
   const uint32_t address         = lookup->request.address;
   lookup_reply_t *reply;
   int32_t value;

   if (lookup->type == IOCTLV_SO_GETADDRINFO)
   {
      ios_ioctlv_request_t request;
      ios_read_ioctlv_request(&request, memory, address);
      value = find_address_info(memory, &request);
   }
   else
   {
      const ios_ioctl_request_t request = ios_ioctl_request_at(memory, address);
      value = lookup->type == IOCTL_SO_INETATON ? find_address(memory, &request)
                                                : find_host(memory, &request);
   }

   reply = (lookup_reply_t*)malloc(sizeof(*reply));
   if (!reply)
      return;
   reply->request = lookup->request;
   reply->value   = value;
   mpsc_stack_push(&device->replies, &reply->link);
}

static ios_reply_t queue_lookup(ip_top_device_t *device, const ios_request_t *request,
      uint32_t type)
{
   lookup_t *const lookup = (lookup_t*)work_queue_item(&device->lookups);
   if (lookup)
   {
      lookup->request = *request;
      lookup->type    = type;
      work_queue_push(&device->lookups, lookup);
   }
   return ios_reply_none();
}

/* The device */

static ios_reply_t ip_top_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   ios_kernel_t *const kernel           = device->kernel;
   const memory_manager_t *const memory = kernel->memory;
   int32_t value                        = IPC_SUCCESS;

   switch (request->request)
   {
      case IOS_SO_ACCEPT:
      case IOS_SO_BIND:
      case IOS_SO_CONNECT:
      case IOS_SO_FCNTL:
         ios_socket_queue(kernel->sockets, (int32_t)mem_read_u32(memory, request->buffer_in),
               &request->base, false, request->request);
         return ios_reply_none();
      case IOCTL_SO_POLL:
         return ios_sockets_poll(kernel->sockets, request);
      case IOCTL_SO_INETATON:
      case IOCTL_SO_GETHOSTBYNAME:
         return queue_lookup((ip_top_device_t*)device, &request->base, request->request);

      case IOCTL_SO_SOCKET:
         value = ios_socket_open(kernel->sockets, (int32_t)mem_read_u32(memory, request->buffer_in),
               (int32_t)mem_read_u32(memory, request->buffer_in + 4),
               (int32_t)mem_read_u32(memory, request->buffer_in + 8));
         break;
      case IOCTL_SO_ICMPSOCKET:
         value = ios_socket_open(kernel->sockets, (int32_t)mem_read_u32(memory, request->buffer_in),
               SOCK_RAW, IPPROTO_ICMP);
         break;
      case IOCTL_SO_CLOSE:
      case IOCTL_SO_ICMPCLOSE:
         value = ios_socket_close(kernel->sockets,
               (int32_t)mem_read_u32(memory, request->buffer_in));
         break;
      case IOCTL_SO_SHUTDOWN:
         value = shut_down(kernel, request);
         break;
      case IOCTL_SO_LISTEN:
         value = do_listen(kernel, request);
         break;
      case IOCTL_SO_GETSOCKOPT:
         value = get_option(kernel, request);
         break;
      case IOCTL_SO_SETSOCKOPT:
         value = set_option(kernel, request);
         break;
      case IOCTL_SO_GETSOCKNAME:
      case IOCTL_SO_GETPEERNAME:
         value = get_name(kernel, request);
         break;
      case IOCTL_SO_GETHOSTID:
         value = get_host_id();
         break;
      case IOCTL_SO_INETPTON:
         value = text_to_address(kernel, request);
         break;
      case IOCTL_SO_INETNTOP:
         value = address_to_text(kernel, request);
         break;
      case IOCTL_SO_INITINTERFACE:
      case IOCTL_SO_ICMPCANCEL:
         break;
      default:
         ios_ioctl_dump_unknown(request, memory, device->name, COMMON_LOG_IOS_NET,
               COMMON_LOG_LERROR);
         break;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "Command %#x = %d, In: (%08x, %u), Out: (%08x, %u)", (unsigned)request->request,
         (int)value, (unsigned)request->buffer_in, (unsigned)request->buffer_in_size,
         (unsigned)request->buffer_out, (unsigned)request->buffer_out_size);
   return ios_reply(value);
}

static ios_reply_t ip_top_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   ios_kernel_t *const kernel = device->kernel;

   switch (request->request)
   {
      case IOS_SO_SENDTO:
      case IOS_SO_RECVFROM:
      {
         /* The one that has the socket */
         const uint32_t address =
               request->in_vectors[request->request == IOS_SO_SENDTO ? 1 : 0].address;
         ios_socket_queue(kernel->sockets, (int32_t)mem_read_u32(kernel->memory, address),
               &request->base, false, request->request);
         return ios_reply_none();
      }
      case IOCTLV_SO_GETADDRINFO:
         return queue_lookup((ip_top_device_t*)device, &request->base, request->request);
      case IOCTLV_SO_GETINTERFACEOPT:
         return ios_reply(get_interface_option(kernel, request));
      case IOCTLV_SO_ICMPPING:
         /* Nothing is sent: most systems let only root do that
          * TODO proper error codes */
         common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "IOCTLV_SO_ICMPPING %x",
               (unsigned)mem_read_u32(kernel->memory, request->in_vectors[0].address + 20));
         break;
      default:
         ios_ioctlv_dump_unknown(request, kernel->memory, device->name, COMMON_LOG_IOS_NET,
               COMMON_LOG_LERROR);
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static void ip_top_update(ios_device_t *device)
{
   ip_top_device_t *const top = (ip_top_device_t*)device;

   if (!mpsc_stack_empty(&top->replies))
   {
      /* In the order the worker made them */
      mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&top->replies));
      while (node)
      {
         lookup_reply_t *const reply = (lookup_reply_t*)node;
         node                        = node->next;
         ios_kernel_reply(device->kernel, &reply->request, reply->value);
         free(reply);
      }
   }
   ios_sockets_update(device->kernel->sockets);
}

static void ip_top_destroy(ios_device_t *device)
{
   ip_top_device_t *const top = (ip_top_device_t*)device;
   mpsc_stack_node_t *node;

   /* The worker may be in a function of the network's, so that stays up until it has stopped */
   work_queue_free(&top->lookups);
   common_socket_context_free(&top->socket_context);
   node = mpsc_stack_drain(&top->replies);
   while (node)
   {
      lookup_reply_t *const reply = (lookup_reply_t*)node;
      node                        = node->next;
      free(reply);
   }
   free(top);
}

ios_device_t *ios_ip_top_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      ip_top_destroy, NULL, NULL, NULL, NULL, NULL, NULL, ip_top_ioctl, ip_top_ioctlv,
      ip_top_update, false
   };
   ip_top_device_t *const device = (ip_top_device_t*)malloc(sizeof(*device));

   if (!device)
      return NULL;
   ios_device_init(&device->base, &ops, kernel, "/dev/net/ip/top", IOS_DEVICE_STATIC);
   common_socket_context_init(&device->socket_context);
   mpsc_stack_init(&device->replies);
   work_queue_init(&device->lookups, sizeof(lookup_t));
#ifndef SKIP_NETWORK_WORKER_THREAD
   work_queue_start(&device->lookups, "Network Worker", run_lookup, device);
#endif
   return &device->base;
}
