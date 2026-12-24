/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/HostSockets.h"
#include "Core/IOS/Network/IosSockets.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/Network/SslDevice.h"
#include "Core/NetworkCapture.h"
#include "Core/Wc24Patches.h"

/* The host's errors by the names of POSIX */
#ifdef _WIN32
#define HOST_ERROR(name) WSA##name
#define HOST_ENOTSOCK WSAENOTSOCK
#define HOST_EAGAIN WSAEWOULDBLOCK
#define host_last_error() WSAGetLastError()
#else
#define HOST_ERROR(name) name
#define HOST_ENOTSOCK EBADF
#define HOST_EAGAIN EAGAIN
#define host_last_error() errno
#endif

/* The flags of a request to send or receive */
#define MESSAGE_OOB 0x01u
#define MESSAGE_PEEK 0x02u
#define MESSAGE_NONBLOCK 0x04u

/* IOS_SO_FCNTL's commands and flag */
#define FCNTL_GETFL 3u
#define FCNTL_SETFL 4u
#define FCNTL_NONBLOCK 4u

/* A socket's address as it is in emulated memory, the last two in network byte order */
typedef struct wii_address
{
   uint8_t length;
   uint8_t family;
   uint16_t port;
   uint32_t address;
} wii_address_t;

typedef enum connecting
{
   CONNECTING_NONE,
   CONNECTING_STARTED,
   CONNECTING_DONE,
   CONNECTING_FAILED
} connecting_t;

typedef struct socket_op
{
   ios_request_t request;
   uint32_t type; /* IOS_SO_* or IOS_SSL_* */
   bool is_ssl;
   bool is_aborted; /* and replied to */
} socket_op_t;

#define MAX_OPS 32

typedef struct ios_socket
{
   int32_t host; /* negative when there is none */
   int32_t fd;
   /* As the title has it */
   bool non_block;
   connecting_t connecting;
   /* In the order they came */
   socket_op_t ops[MAX_OPS];
   uint32_t num_ops;
   /* When a connect that blocks gives up */
   bool has_timeout;
   TimePoint timeout;
} ios_socket_t;

typedef struct poll_command
{
   uint32_t request; /* the request's address */
   uint32_t buffer;  /* its descriptors: each what is polled, the events and those that are there */
   host_pollfd_t fds[IOS_MAX_SOCKETS];
   uint32_t num_fds;
   int64_t timeout; /* in ms, negative for none */
} poll_command_t;

#define WII_POLLFD_SIZE 0xcu

#define MAX_POLLS 16

struct ios_sockets
{
   ios_kernel_t *kernel;
   ios_socket_t sockets[IOS_MAX_SOCKETS];
   int32_t last_result;
   /* In the order they came */
   poll_command_t polls[MAX_POLLS];
   uint32_t num_polls;
   TimePoint last_time;
};

/* The host's functions can fail with
 *  - EAGAIN: send(to), recv(from), accept
 *  - EINPROGRESS: connect, bind
 *  - WSAEWOULDBLOCK: send(to), recv(from), accept, connect */
static int32_t translate_error(int error, bool transfers)
{
   switch (error)
   {
      case HOST_ERROR(EMSGSIZE):
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "Find out why this happened, looks like PEEK failure?");
         return -1; /* Should be -SO_EMSGSIZE */
      case HOST_ENOTSOCK:
         return -SO_EBADF;
      case HOST_ERROR(EADDRINUSE):
         return -SO_EADDRINUSE;
      case HOST_ERROR(ECONNRESET):
         return -SO_ECONNRESET;
      case HOST_ERROR(EISCONN):
         return -SO_EISCONN;
      case HOST_ERROR(ENOTCONN):
         return -SO_ENOTCONN;
      case HOST_ERROR(EINPROGRESS):
         return -SO_EINPROGRESS;
      case HOST_ERROR(EALREADY):
         return -SO_EALREADY;
      case HOST_ERROR(EACCES):
         return -SO_EACCES;
      case HOST_ERROR(ECONNREFUSED):
         return -SO_ECONNREFUSED;
      case HOST_ERROR(ENETUNREACH):
         return -SO_ENETUNREACH;
      case HOST_ERROR(EHOSTUNREACH):
         return -SO_EHOSTUNREACH;
      case ENOMEM: /* See man (7) ip */
      case HOST_ERROR(ENOBUFS):
         return -SO_ENOMEM;
      case HOST_ERROR(ENETRESET):
         return -SO_ENETRESET;
      case HOST_EAGAIN:
         return transfers ? -SO_EAGAIN : -SO_EINPROGRESS;
      default:
         break;
   }
   return -1;
}

int32_t ios_sockets_result(ios_sockets_t *sockets, int32_t result, const char *function,
      bool transfers)
{
   int error = host_last_error();
   int32_t value;

   if (result >= 0)
   {
      sockets->last_result = result;
      return result;
   }
#ifdef _WIN32
   /* Winsock gives this for EALREADY to what links to an old version of it, which other programs
    * in the process can make of this one:
    * https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-connect */
   if (error == WSAEINVAL && !strcmp(function, "SO_CONNECT"))
      error = WSAEALREADY;
#endif
   value = translate_error(error, transfers);
   common_log(value == -SO_EAGAIN ? COMMON_LOG_LINFO : COMMON_LOG_LERROR, COMMON_LOG_IOS_NET,
         __FILE__, __LINE__, "%s failed with error %d: %s, ret = %d", function, error,
         common_net_decode_error(error), (int)result);
   sockets->last_result = value;
   return value;
}

int32_t ios_sockets_last_result(const ios_sockets_t *sockets)
{
   return sockets->last_result;
}

static struct sockaddr_in read_address(const memory_manager_t *memory, uint32_t address)
{
   wii_address_t wii;
   struct sockaddr_in host;

   mem_copy_from_emu(memory, &wii, address, sizeof(wii));
   memset(&host, 0, sizeof(host));
   host.sin_family      = wii.family;
   host.sin_port        = wii.port;
   host.sin_addr.s_addr = wii.address;
   return host;
}

static void write_address(memory_manager_t *memory, uint32_t address,
      const struct sockaddr_in *host, socklen_t length)
{
   wii_address_t wii;

   /* The length is signed on Windows: a negative one is none */
   if (length > (socklen_t)sizeof(wii))
      length = sizeof(wii);
   wii.length  = (uint8_t)(length > 0 ? length : 0);
   wii.family  = (uint8_t)host->sin_family;
   wii.port    = host->sin_port;
   wii.address = host->sin_addr.s_addr;
   mem_copy_to_emu(memory, address, &wii, sizeof(wii));
}

/* Sockets */

static ios_socket_t *find_socket(ios_sockets_t *sockets, int32_t fd)
{
   if (fd < 0 || fd >= IOS_MAX_SOCKETS || sockets->sockets[fd].host < 0)
      return NULL;
   return &sockets->sockets[fd];
}

int32_t ios_socket_host(const ios_sockets_t *sockets, int32_t fd)
{
   if (fd < 0 || fd >= IOS_MAX_SOCKETS)
      return -1;
   return sockets->sockets[fd].host;
}

/* The socket's type, without a trace of having asked; -1 when it has none */
static int host_socket_type(int32_t host)
{
   const common_net_error_state_t state = common_net_error_state_save();
   int type;
   socklen_t length = sizeof(type);

   if (getsockopt(host, SOL_SOCKET, SO_TYPE, (char*)&type, &length) != 0)
      type = -1;
   common_net_error_state_restore(&state);
   return type;
}

/* A descriptor for the host's socket, or what it failed with when that is negative */
static int32_t add_socket(ios_sockets_t *sockets, int32_t host, bool is_accepted)
{
   const char *const function = is_accepted ? "SO_ACCEPT" : "NewSocket";
   ios_socket_t *socket;
   int32_t fd = 0;

   if (host < 0)
      return ios_sockets_result(sockets, host, function, is_accepted);

   while (fd < IOS_MAX_SOCKETS && sockets->sockets[fd].host >= 0)
      fd++;
   if (fd == IOS_MAX_SOCKETS)
   {
      host_socket_close(host);
      sockets->last_result = -SO_EMFILE;
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "%s failed: Too many open sockets, ret=%d", function, -SO_EMFILE);
      return -SO_EMFILE;
   }

   socket = &sockets->sockets[fd];
   memset(socket, 0, sizeof(*socket));
   socket->host = host;
   socket->fd   = fd;
   {
#ifdef _WIN32
      u_long non_block = 1;
      ioctlsocket(host, FIONBIO, &non_block);
#else
      const int flags = fcntl(host, F_GETFL, 0);
      fcntl(host, F_SETFL, (flags == -1 ? 0 : flags) | O_NONBLOCK);
#endif
   }
   network_capture_new_socket(host);
   common_net_set_platform_socket_options(host);

   /* The Wii's UDP sockets can use the broadcast address by default */
   if (!is_accepted && host_socket_type(host) == SOCK_DGRAM)
   {
      const common_net_error_state_t state = common_net_error_state_save();
      const int broadcast                  = 1;
      if (setsockopt(host, SOL_SOCKET, SO_BROADCAST, (const char*)&broadcast, sizeof(broadcast))
            != 0)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "Failed to set SO_BROADCAST on socket");
      common_net_error_state_restore(&state);
   }
   sockets->last_result = fd;
   return fd;
}

int32_t ios_socket_open(ios_sockets_t *sockets, int32_t family, int32_t type, int32_t protocol)
{
   /* IOS's numbers are not all systems' */
   if (family == 2)
      family = AF_INET;
   else if (family == 23)
      family = AF_INET6;
   else
      return -SO_EAFNOSUPPORT;

   if (protocol != 0) /* IPPROTO_IP */
      return -SO_EPROTONOSUPPORT;
   if (type != 1 && type != 2) /* SOCK_STREAM and SOCK_DGRAM */
      return -SO_EPROTOTYPE;
   return add_socket(sockets, (int32_t)socket(family, type, protocol), false);
}

static int32_t close_socket(ios_sockets_t *sockets, ios_socket_t *socket)
{
   const int32_t result =
         ios_sockets_result(sockets, host_socket_close(socket->host), "CloseFd", false);
   uint32_t i;

   socket->host = -1;
   for (i = 0; i < socket->num_ops; i++)
      ios_kernel_reply(sockets->kernel, &socket->ops[i].request, -SO_ENOTCONN);
   socket->num_ops = 0;
   return result;
}

int32_t ios_socket_close(ios_sockets_t *sockets, int32_t fd)
{
   ios_socket_t *const socket = find_socket(sockets, fd);
   return socket ? close_socket(sockets, socket) : -SO_EBADF;
}

void ios_sockets_close_all(ios_sockets_t *sockets)
{
   int32_t fd;
   for (fd = 0; fd < IOS_MAX_SOCKETS; fd++)
      ios_socket_close(sockets, fd);
}

int32_t ios_socket_shut_down(ios_sockets_t *sockets, int32_t fd, uint32_t how)
{
   ios_socket_t *const socket = find_socket(sockets, fd);
   const bool reads           = how != 1;
   const bool writes          = how != 0;
   int32_t result;
   int type;
   uint32_t i;

   if (!socket)
      return -SO_EBADF;
   if (how > 2)
      return -SO_EINVAL;
   type = host_socket_type(socket->host);
   if (type != SOCK_STREAM && type != SOCK_DGRAM)
      return -SO_EBADF;
   if (type == SOCK_DGRAM)
      return SO_SUCCESS;

   result = ios_sockets_result(sockets, shutdown(socket->host, (int)how), "SO_SHUTDOWN", false);
   /* What waits fails as in https://dolp.in/pr8758's hardware test
    * TODO: Create hwtest for SSL */
   for (i = 0; i < socket->num_ops; i++)
   {
      socket_op_t *const op = &socket->ops[i];
      int32_t value         = 0;

      if (op->is_ssl)
         continue;
      if (op->type == IOS_SO_ACCEPT && writes)
         value = -SO_EINVAL;
      else if (op->type == IOS_SO_CONNECT && writes && !socket->non_block)
         value = -SO_ENETUNREACH;
      else if ((op->type == IOS_SO_RECVFROM && reads) || (op->type == IOS_SO_SENDTO && writes))
         value = -SO_ENOTCONN;
      if (value)
      {
         op->is_aborted = true;
         ios_kernel_reply(sockets->kernel, &op->request, value);
      }
   }
   return result;
}

void ios_socket_queue(ios_sockets_t *sockets, int32_t fd, const ios_request_t *request,
      bool is_ssl, uint32_t type)
{
   ios_socket_t *const socket = find_socket(sockets, fd);
   socket_op_t *op;

   if (!socket)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "DoSock: Error, fd not found (%08x, %08X, %08X)", (unsigned)fd,
            (unsigned)request->address, (unsigned)type);
      ios_kernel_reply(sockets->kernel, request, -SO_EBADF);
      return;
   }
   if (socket->num_ops == MAX_OPS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Socket %d: too many pending operations", (int)fd);
      ios_kernel_reply(sockets->kernel, request, is_ssl ? SSL_ERR_FAILED : -SO_ENOBUFS);
      return;
   }
   op             = &socket->ops[socket->num_ops++];
   op->request    = *request;
   op->type       = type;
   op->is_ssl     = is_ssl;
   op->is_aborted = false;
}

/* What is queued */

/* Where a connect that was started is. It reports what failed itself. */
static connecting_t poll_connecting(const ios_socket_t *socket)
{
   const char *function = "poll";
   struct sockaddr_in peer;
   socklen_t length;
   int error;

   {
#ifdef _WIN32
      /* WSAPoll did not tell of a connect that failed before Windows 10 2004 */
      struct timeval now = {0, 0};
      fd_set write_fds;
      fd_set except_fds;
      FD_ZERO(&write_fds);
      FD_ZERO(&except_fds);
      FD_SET((SOCKET)socket->host, &write_fds);
      FD_SET((SOCKET)socket->host, &except_fds);
      error = select(0, NULL, &write_fds, &except_fds, &now);
#else
      struct pollfd fd;
      fd.fd      = socket->host;
      fd.events  = POLLOUT | POLLPRI;
      fd.revents = 0;
      error      = poll(&fd, 1, 0);
#endif
   }
   if (error == 0)
      return CONNECTING_STARTED;
   if (error > 0)
   {
      function = "SO_ERROR";
      error    = 0;
      length   = sizeof(error);
      if (getsockopt(socket->host, SOL_SOCKET, SO_ERROR, (char*)&error, &length) != 0)
         error = -1;
      if (error == 0)
      {
         /* One that is connected has a peer */
         function = "getpeername";
         length   = sizeof(peer);
         if (getpeername(socket->host, (struct sockaddr*)&peer, &length) != 0)
            error = -1;
      }
   }
   if (error == 0)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
            "Non-blocking connect (fd=%d) succeeded", (int)socket->fd);
      return CONNECTING_DONE;
   }
   if (error < 0)
      error = host_last_error();
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
         "Non-blocking connect (fd=%d) failed: %s (err=%d): %s", (int)socket->fd, function, error,
         common_net_decode_error(error));
   return CONNECTING_FAILED;
}

static void update_connecting(ios_socket_t *socket)
{
   if (socket->connecting == CONNECTING_STARTED)
   {
      const common_net_error_state_t state = common_net_error_state_save();
      socket->connecting                   = poll_connecting(socket);
      common_net_error_state_restore(&state);
   }
}

/* The Wii sends and receives on a socket that is still connecting. Not all systems do, so it is
 * told to try again here. */
static bool is_connecting(ios_socket_t *socket)
{
   update_connecting(socket);
   return socket->non_block && socket->connecting == CONNECTING_STARTED
         && host_socket_type(socket->host) == SOCK_STREAM;
}

static bool would_block(int32_t result)
{
   return result == -SO_EAGAIN || result == -SO_EALREADY || result == -SO_EINPROGRESS;
}

static int32_t do_fcntl(ios_socket_t *socket, uint32_t command, uint32_t arg)
{
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_FCNTL(%08x, %08X, %08X)", (unsigned)socket->fd, (unsigned)command,
         (unsigned)arg);
   if (command == FCNTL_GETFL)
      return socket->non_block ? (int32_t)FCNTL_NONBLOCK : 0;
   if (command == FCNTL_SETFL)
      socket->non_block = (arg & FCNTL_NONBLOCK) != 0;
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "SO_FCNTL unknown command");
   return 0;
}

static int32_t do_bind(ios_sockets_t *sockets, const ios_socket_t *socket, uint32_t address)
{
   const struct sockaddr_in name = read_address(sockets->kernel->memory, address);
   const int result = bind(socket->host, (const struct sockaddr*)&name, sizeof(name));
   const int32_t value = ios_sockets_result(sockets, result, "SO_BIND", false);

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_BIND (%08X, %s:%u) = %d", (unsigned)socket->fd, inet_ntoa(name.sin_addr),
         (unsigned)ntohs(name.sin_port), result);
   return value;
}

static int32_t do_connect(ios_sockets_t *sockets, ios_socket_t *socket, uint32_t address)
{
   const struct sockaddr_in name = read_address(sockets->kernel->memory, address);
   const int result = connect(socket->host, (const struct sockaddr*)&name, sizeof(name));
   int32_t value    = ios_sockets_result(sockets, result, "SO_CONNECT", false);

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "IOCTL_SO_CONNECT (%08x, %s:%u) = %d", (unsigned)socket->fd, inet_ntoa(name.sin_addr),
         (unsigned)ntohs(name.sin_port), result);
   socket->connecting = would_block(value) ? CONNECTING_STARTED
         : value >= 0                      ? CONNECTING_DONE
                                           : CONNECTING_FAILED;
   if (socket->non_block)
      return value;

   if (would_block(value))
   {
      const TimePoint now = core_clock_now();
      if (!socket->has_timeout)
      {
         socket->timeout     = now + DT_FROM_SECONDS(config_get_int(&MAIN_NETWORK_TIMEOUT));
         socket->has_timeout = true;
      }
      if (now <= socket->timeout)
         return value;
      value              = -SO_ENETUNREACH;
      socket->connecting = CONNECTING_FAILED;
   }
   else if (value == -SO_EISCONN)
   {
      value              = SO_SUCCESS;
      socket->connecting = CONNECTING_DONE;
   }
   socket->has_timeout = false;
   return value;
}

static int32_t do_accept(ios_sockets_t *sockets, const ios_socket_t *socket,
      const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = sockets->kernel->memory;
   int32_t host;

   if (request->buffer_out_size > 0)
   {
      struct sockaddr_in name = read_address(memory, request->buffer_out);
      socklen_t length        = sizeof(name);
      host = (int32_t)accept(socket->host, (struct sockaddr*)&name, &length);
      write_address(memory, request->buffer_out, &name, length);
   }
   else
   {
      host = (int32_t)accept(socket->host, NULL, NULL);
   }
   ios_ioctl_log(request, "IOCTL_SO_ACCEPT", COMMON_LOG_IOS_NET, COMMON_LOG_LINFO);
   return add_socket(sockets, host, true);
}

/* These two set non_block when the request is not to wait, whatever the socket does */

static int32_t do_send(ios_sockets_t *sockets, ios_socket_t *socket,
      const ios_ioctlv_request_t *request, bool *non_block)
{
   const memory_manager_t *const memory = sockets->kernel->memory;
   /* The data, and the socket with the flags and the address */
   const mem_buffer_t *const buffer = &request->in_vectors[0];
   const uint32_t arguments         = request->in_vectors[1].address;
   struct sockaddr_in name;
   const char *data;
   char *patched;
   size_t size = buffer->size;
   uint32_t flags;
   bool has_name;
   int result;
   int32_t value;

   if (is_connecting(socket))
      return -SO_EAGAIN;
   flags    = mem_read_u32(memory, arguments + 0x04);
   has_name = mem_read_u32(memory, arguments + 0x08) != 0;

   data = (const char*)mem_get_pointer_for_range(memory, buffer->address, buffer->size);
   if (!data && buffer->size != 0)
      return -SO_EFAULT;
   patched = wc24_patch_payload(data, size, &size);
   if (patched)
      data = patched;
   if (has_name)
      name = read_address(memory, arguments + 0x0c);

   *non_block = (flags & MESSAGE_NONBLOCK) != 0;
   result     = (int)sendto(socket->host, data, size, (int)(flags & MESSAGE_OOB),
         has_name ? (const struct sockaddr*)&name : NULL, has_name ? sizeof(name) : 0);
   value      = ios_sockets_result(sockets, result, "SO_SENDTO", true);
   if (result > 0)
      network_capture_write(data, (size_t)result, socket->host,
            has_name ? (const struct sockaddr*)&name : NULL);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "%s = %d Socket: %08x, Data: (%08x, %u), %s", has_name ? "SO_SENDTO" : "SO_SEND",
         (int)value, (unsigned)socket->fd, (unsigned)buffer->address, (unsigned)size,
         has_name ? inet_ntoa(name.sin_addr) : "");
   free(patched);
   return value;
}

static int32_t do_receive(ios_sockets_t *sockets, ios_socket_t *socket,
      const ios_ioctlv_request_t *request, bool *non_block)
{
   memory_manager_t *const memory = sockets->kernel->memory;
   /* The data, and where it is from */
   const mem_buffer_t *const buffer = &request->io_vectors[0];
   const mem_buffer_t *const from   = &request->io_vectors[1];
   const bool has_name              = from->size != 0;
   struct sockaddr_in name;
   socklen_t length = sizeof(name);
   char *data;
   uint32_t flags;
   int result;
   int32_t value;

   if (is_connecting(socket))
      return -SO_EAGAIN;
   flags = mem_read_u32(memory, request->in_vectors[0].address + 0x04);
   data  = (char*)mem_get_pointer_for_range(memory, buffer->address, buffer->size);
   if (has_name)
      name = read_address(memory, from->address);

   *non_block = (flags & MESSAGE_NONBLOCK) != 0;
   flags     &= MESSAGE_PEEK | MESSAGE_OOB;
#ifdef _WIN32
   if (flags & MESSAGE_PEEK)
   {
      u_long available = 0;
      ioctlsocket(socket->host, FIONREAD, &available);
      return (int32_t)available;
   }
#endif
   result = (int)recvfrom(socket->host, data, buffer->size, (int)flags,
         has_name ? (struct sockaddr*)&name : NULL, has_name ? &length : NULL);
   value  = ios_sockets_result(sockets, result, has_name ? "SO_RECVFROM" : "SO_RECV", true);
   if (result > 0)
      network_capture_read(data, (size_t)result, socket->host,
            has_name ? (const struct sockaddr*)&name : NULL);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "%s = %d Socket: %08X, Flags: %08X, Data: (%08x, %u), From: (%08x, %u)",
         has_name ? "SO_RECVFROM" : "SO_RECV", (int)value, (unsigned)socket->fd, (unsigned)flags,
         (unsigned)buffer->address, (unsigned)buffer->size, (unsigned)from->address,
         (unsigned)from->size);
   if (has_name)
      write_address(memory, from->address, &name, length);
   return value;
}

/* What it did goes to the request's first vector. The reply is that as well when it has to wait on
 * a socket that blocks, and else 0. */
static int32_t do_ssl(ios_sockets_t *sockets, ios_socket_t *socket, uint32_t type,
      const ios_ioctlv_request_t *request)
{
   memory_manager_t *const memory = sockets->kernel->memory;
   ios_ssl_t *const ssl = ios_ssl_find(mem_read_u32(memory, request->io_vectors[0].address));
   int32_t result       = SSL_ERR_FAILED;
   int32_t value        = 0;

   if (!ssl)
   {
      result = SSL_ERR_ID;
   }
   else if (type == IOS_SSL_DOHANDSHAKE)
   {
      /* The Wii does the handshake with a socket that is still connecting, but not the host */
      update_connecting(socket);
      if (socket->connecting == CONNECTING_DONE)
      {
         result = ios_ssl_handshake(ssl);
         if (!socket->non_block && result != SSL_OK && result != SSL_ERR_FAILED)
            value = result;
      }
      else
      {
         result = socket->connecting == CONNECTING_STARTED ? SSL_ERR_RAGAIN : SSL_ERR_SYSCALL;
         value  = result;
      }
      common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SSL, __FILE__, __LINE__,
            "IOCTLV_NET_SSL_DOHANDSHAKE = %d", (int)result);
   }
   else
   {
      const bool writes = type == IOS_SSL_WRITE;
      const mem_buffer_t *const buffer =
            writes ? &request->io_vectors[1] : &request->in_vectors[1];
      uint8_t *const data = mem_get_pointer_for_range(memory, buffer->address, buffer->size);

      if (data)
         result = writes ? ios_ssl_write(ssl, data, buffer->size)
                         : ios_ssl_read(ssl, data, buffer->size);
      if (!socket->non_block && (result == SSL_ERR_RAGAIN || result == SSL_ERR_WAGAIN))
         value = result;
   }
   mem_write_u32(memory, (uint32_t)result, request->in_vectors[0].address);
   return value;
}

static int32_t do_op(ios_sockets_t *sockets, ios_socket_t *socket, const socket_op_t *op,
      bool *non_block)
{
   const memory_manager_t *const memory = sockets->kernel->memory;

   if (op->request.command == IPC_CMD_IOCTLV)
   {
      ios_ioctlv_request_t request;
      ios_read_ioctlv_request(&request, memory, op->request.address);
      if (op->is_ssl)
         return do_ssl(sockets, socket, op->type, &request);
      if (op->type == IOS_SO_SENDTO)
         return do_send(sockets, socket, &request, non_block);
      if (op->type == IOS_SO_RECVFROM)
         return do_receive(sockets, socket, &request, non_block);
   }
   else
   {
      const ios_ioctl_request_t request = ios_ioctl_request_at(memory, op->request.address);
      switch (op->type)
      {
         case IOS_SO_FCNTL:
            return do_fcntl(socket, mem_read_u32(memory, request.buffer_in + 4),
                  mem_read_u32(memory, request.buffer_in + 8));
         case IOS_SO_BIND:
            return do_bind(sockets, socket, request.buffer_in + 8);
         case IOS_SO_CONNECT:
            return do_connect(sockets, socket, request.buffer_in + 8);
         case IOS_SO_ACCEPT:
            return do_accept(sockets, socket, &request);
         default:
            break;
      }
   }
   return 0;
}

static void update_socket(ios_sockets_t *sockets, ios_socket_t *socket)
{
   uint32_t kept = 0;
   uint32_t i;

   for (i = 0; i < socket->num_ops; i++)
   {
      const socket_op_t *const op = &socket->ops[i];
      bool non_block              = false;
      const int32_t value         = do_op(sockets, socket, op, &non_block);

      if (op->is_aborted)
         continue;
      if (socket->non_block || non_block
            || (op->is_ssl ? value != SSL_ERR_WAGAIN && value != SSL_ERR_RAGAIN
                           : !would_block(value)))
      {
#if COMMON_LOG_HAS_DEBUG
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "IOCTL(V) Sock: %08x ioctl/v: %u returned: %d", (unsigned)socket->fd,
               (unsigned)op->type, (int)value);
#endif
         ios_kernel_reply(sockets->kernel, &op->request, value);
         continue;
      }
      if (kept != i)
         socket->ops[kept] = *op;
      kept++;
   }
   socket->num_ops = kept;
}

/* Polls */

static const struct
{
   int host;
   int wii;
} s_poll_events[] = {
   { POLLRDNORM, 0x0001 }, { POLLRDBAND, 0x0002 }, { POLLPRI, 0x0004 }, { POLLWRNORM, 0x0008 },
   { POLLWRBAND, 0x0010 }, { POLLERR, 0x0020 }, { POLLHUP, 0x0040 }, { POLLNVAL, 0x0080 }
};
#define NUM_POLL_EVENTS (sizeof(s_poll_events) / sizeof(s_poll_events[0]))

/* Those the host can wait for: the last three come unasked, and WSAPoll refuses these two */
#ifdef _WIN32
#define POLL_INPUT_EVENTS (POLLRDNORM | POLLRDBAND | POLLWRNORM)
#else
#define POLL_INPUT_EVENTS (POLLRDNORM | POLLRDBAND | POLLPRI | POLLWRNORM | POLLWRBAND)
#endif

/* What a poll from a savestate finds, for the sockets it was for are gone */
#define POLL_GONE (POLLHUP | POLLERR)

ios_reply_t ios_sockets_poll(ios_sockets_t *sockets, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = sockets->kernel->memory;
   const uint32_t num_fds               = request->buffer_out_size / WII_POLLFD_SIZE;
   poll_command_t *command;
   uint32_t i;

   if (!request->buffer_in || !request->buffer_out)
      return ios_reply(-SO_EINVAL);
   if (num_fds == 0 || num_fds > IOS_MAX_SOCKETS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "IOCTL_SO_POLL failed: Invalid array size %u, ret=%d", (unsigned)num_fds, -SO_EINVAL);
      return ios_reply(-SO_EINVAL);
   }
   if (sockets->num_polls == MAX_POLLS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Too many pending polls");
      return ios_reply(-SO_ENOMEM);
   }

   /* Only what passes from here on counts */
   if (sockets->num_polls == 0)
      sockets->last_time = core_clock_now();
   command          = &sockets->polls[sockets->num_polls++];
   command->request = request->base.address;
   command->buffer  = request->buffer_out;
   command->num_fds = num_fds;
   command->timeout = (int64_t)mem_read_u64(memory, request->buffer_in);
   for (i = 0; i < num_fds; i++)
   {
      const uint32_t entry = request->buffer_out + WII_POLLFD_SIZE * i;
      const int32_t fd     = (int32_t)mem_read_u32(memory, entry);
      int unknown          = (int)mem_read_u32(memory, entry + 4);
      int events           = 0;
      size_t j;

      for (j = 0; j < NUM_POLL_EVENTS; j++)
      {
         if (unknown & s_poll_events[j].wii)
            events |= s_poll_events[j].host;
         unknown &= ~s_poll_events[j].wii;
      }
      if (unknown)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
               "SO_POLL: unhandled Wii event types: %04x", (unsigned)unknown);
      command->fds[i].fd      = ios_socket_host(sockets, fd);
      command->fds[i].events  = (short)(events & POLL_INPUT_EVENTS);
      command->fds[i].revents = 0;
   }
   return ios_reply_none();
}

/* How many of its sockets have something, or what the poll failed with */
static int32_t try_poll(ios_sockets_t *sockets, poll_command_t *command)
{
   /* Without the sockets that are not there, on which systems differ: one has no event on Linux and
    * POLLNVAL on Windows, which also refuses to poll none */
   host_pollfd_t fds[IOS_MAX_SOCKETS];
   uint32_t indices[IOS_MAX_SOCKETS];
   uint32_t count = 0;
   int32_t result = 0;
   uint32_t i;

   if (command->fds[0].revents & POLL_GONE)
      return (int32_t)command->num_fds;
   for (i = 0; i < command->num_fds; i++)
   {
      const uint32_t entry = command->buffer + WII_POLLFD_SIZE * i;
      if (ios_socket_host(sockets, (int32_t)mem_read_u32(sockets->kernel->memory, entry)) >= 0)
      {
         indices[count] = i;
         fds[count++]   = command->fds[i];
      }
   }
   if (count > 0)
   {
#ifdef _WIN32
      result = WSAPoll(fds, count, 0);
#else
      result = poll(fds, count, 0);
#endif
   }
   if (result < 0)
      result = ios_sockets_result(sockets, result, "UpdatePollCommands", false);
   for (i = 0; i < count; i++)
      command->fds[indices[i]] = fds[i];
   return result;
}

static void finish_poll(ios_sockets_t *sockets, const poll_command_t *command, int32_t result)
{
   memory_manager_t *const memory = sockets->kernel->memory;
   const ios_request_t request    = ios_request_at(memory, command->request);
   uint32_t i;

   for (i = 0; i < command->num_fds; i++)
   {
      uint32_t events = 0;
      size_t j;
      for (j = 0; j < NUM_POLL_EVENTS; j++)
      {
         if (command->fds[i].revents & s_poll_events[j].host)
            events |= (uint32_t)s_poll_events[j].wii;
      }
      mem_write_u32(memory, events, command->buffer + WII_POLLFD_SIZE * i + 8);
   }
   ios_kernel_reply(sockets->kernel, &request, result);
}

static void update_polls(ios_sockets_t *sockets)
{
   TimePoint now;
   int64_t passed;
   uint32_t kept = 0;
   uint32_t i;

   if (sockets->num_polls == 0)
      return;
   now                = core_clock_now();
   passed             = DT_TO_MS(now - sockets->last_time);
   /* What is less than one stays for the next time */
   sockets->last_time += DT_FROM_MS(passed);

   for (i = 0; i < sockets->num_polls; i++)
   {
      poll_command_t *const command = &sockets->polls[i];
      const int32_t result          = try_poll(sockets, command);

      if (command->timeout > 0)
         command->timeout = command->timeout > passed ? command->timeout - passed : 0;
      if (result != 0 || command->timeout == 0)
      {
         finish_poll(sockets, command, result);
         continue;
      }
      if (kept != i)
         sockets->polls[kept] = *command;
      kept++;
   }
   sockets->num_polls = kept;
}

/* All of them */

ios_sockets_t *ios_sockets_new(ios_kernel_t *kernel)
{
   ios_sockets_t *const sockets = (ios_sockets_t*)calloc(1, sizeof(*sockets));
   int32_t fd;

   if (!sockets)
      return NULL;
   sockets->kernel    = kernel;
   sockets->last_time = core_clock_now();
   for (fd = 0; fd < IOS_MAX_SOCKETS; fd++)
      sockets->sockets[fd].host = -1;
   return sockets;
}

void ios_sockets_free(ios_sockets_t *sockets)
{
   int32_t fd;
   /* Whoever waits for them is gone, so nothing is replied */
   for (fd = 0; fd < IOS_MAX_SOCKETS; fd++)
   {
      if (sockets->sockets[fd].host >= 0)
         host_socket_close(sockets->sockets[fd].host);
   }
   free(sockets);
}

void ios_sockets_update(ios_sockets_t *sockets)
{
   int32_t fd;
   for (fd = 0; fd < IOS_MAX_SOCKETS; fd++)
   {
      ios_socket_t *const socket = &sockets->sockets[fd];
      if (socket->host >= 0 && socket->num_ops != 0)
         update_socket(sockets, socket);
   }
   update_polls(sockets);
}

void ios_sockets_do_state(ios_sockets_t *sockets, pointer_wrap_t *p)
{
   const bool saves = p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_MEASURE;
   size_t num_polls = sockets->num_polls;
   uint32_t i;
   uint32_t j;

   POINTER_WRAP_DO(p, num_polls);
   if (num_polls > MAX_POLLS)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   for (i = 0; i < num_polls; i++)
   {
      poll_command_t *const command = &sockets->polls[i];
      uint32_t num_fds              = command->num_fds;

      POINTER_WRAP_DO(p, command->request);
      POINTER_WRAP_DO(p, command->buffer);
      POINTER_WRAP_DO(p, num_fds);
      if (!saves)
      {
         if (num_fds == 0 || num_fds > IOS_MAX_SOCKETS)
         {
            sockets->num_polls = 0;
            p->mode            = POINTER_WRAP_MEASURE;
            return;
         }
         command->num_fds = num_fds;
         command->timeout = 0;
      }
      pointer_wrap_do(p, command->fds, (uint32_t)(num_fds * sizeof(command->fds[0])));
      for (j = 0; !saves && j < num_fds; j++)
         command->fds[j].revents = POLL_GONE;
   }
   sockets->num_polls = (uint32_t)num_polls;
}
