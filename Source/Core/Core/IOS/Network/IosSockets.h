/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_IOS_SOCKETS_H
#define CORE_IOS_NETWORK_IOS_SOCKETS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* The sockets /dev/net/ip/top has, each one of the host's. What can block is queued and tried until
 * it is done, for the host's never block. */

typedef struct ios_sockets ios_sockets_t;

/* IOS's descriptors for them are 0 up to this */
#define IOS_MAX_SOCKETS 24

/* What /dev/net/ip/top replies as a negative number when something fails */
enum
{
   SO_SUCCESS,
   SO_E2BIG = 1,
   SO_EACCES,
   SO_EADDRINUSE,
   SO_EADDRNOTAVAIL,
   SO_EAFNOSUPPORT,
   SO_EAGAIN,
   SO_EALREADY,
   SO_EBADF,
   SO_EBADMSG,
   SO_EBUSY,
   SO_ECANCELED,
   SO_ECHILD,
   SO_ECONNABORTED,
   SO_ECONNREFUSED,
   SO_ECONNRESET,
   SO_EDEADLK,
   SO_EDESTADDRREQ,
   SO_EDOM,
   SO_EDQUOT,
   SO_EEXIST,
   SO_EFAULT,
   SO_EFBIG,
   SO_EHOSTUNREACH,
   SO_EIDRM,
   SO_EILSEQ,
   SO_EINPROGRESS,
   SO_EINTR,
   SO_EINVAL,
   SO_EIO,
   SO_EISCONN,
   SO_EISDIR,
   SO_ELOOP,
   SO_EMFILE,
   SO_EMLINK,
   SO_EMSGSIZE,
   SO_EMULTIHOP,
   SO_ENAMETOOLONG,
   SO_ENETDOWN,
   SO_ENETRESET,
   SO_ENETUNREACH,
   SO_ENFILE,
   SO_ENOBUFS,
   SO_ENODATA,
   SO_ENODEV,
   SO_ENOENT,
   SO_ENOEXEC,
   SO_ENOLCK,
   SO_ENOLINK,
   SO_ENOMEM,
   SO_ENOMSG,
   SO_ENOPROTOOPT,
   SO_ENOSPC,
   SO_ENOSR,
   SO_ENOSTR,
   SO_ENOSYS,
   SO_ENOTCONN,
   SO_ENOTDIR,
   SO_ENOTEMPTY,
   SO_ENOTSOCK,
   SO_ENOTSUP,
   SO_ENOTTY,
   SO_ENXIO,
   SO_EOPNOTSUPP,
   SO_EOVERFLOW,
   SO_EPERM,
   SO_EPIPE,
   SO_EPROTO,
   SO_EPROTONOSUPPORT,
   SO_EPROTOTYPE,
   SO_ERANGE,
   SO_EROFS,
   SO_ESPIPE,
   SO_ESRCH,
   SO_ESTALE,
   SO_ETIME,
   SO_ETIMEDOUT,
   SO_ETXTBSY,
   SO_EXDEV
};

/* /dev/net/ip/top's requests that wait for a socket */
#define IOS_SO_ACCEPT 1u
#define IOS_SO_BIND 2u
#define IOS_SO_CONNECT 4u
#define IOS_SO_FCNTL 5u
#define IOS_SO_RECVFROM 12u /* an ioctlv, and so is the next */
#define IOS_SO_SENDTO 13u
/* And /dev/net/ssl's */
#define IOS_SSL_DOHANDSHAKE 0x03u
#define IOS_SSL_READ 0x04u
#define IOS_SSL_WRITE 0x05u

/* NULL when out of memory. The kernel, which has it, frees it with its state in IosKernel.h. */
ios_sockets_t *ios_sockets_new(ios_kernel_t *kernel);
/* Tries what is queued and replies to what is done */
void ios_sockets_update(ios_sockets_t *sockets);

/* These reply a descriptor or 0, or fail as above */
int32_t ios_socket_open(ios_sockets_t *sockets, int32_t family, int32_t type, int32_t protocol);
int32_t ios_socket_shut_down(ios_sockets_t *sockets, int32_t fd, uint32_t how);
int32_t ios_socket_close(ios_sockets_t *sockets, int32_t fd);
void ios_sockets_close_all(ios_sockets_t *sockets);

/* A request to queue, by one of the numbers above, for which the reply comes later */
void ios_socket_queue(ios_sockets_t *sockets, int32_t fd, const ios_request_t *request,
      bool is_ssl, uint32_t type);
/* IOCTL_SO_POLL */
ios_reply_t ios_sockets_poll(ios_sockets_t *sockets, const ios_ioctl_request_t *request);

/* The host's socket, negative when there is none */
int32_t ios_socket_host(const ios_sockets_t *sockets, int32_t fd);
/* What to reply for a function of the host's that returned result, with the error it left when that
 * is negative. transfers is for the ones that send, receive or accept. */
int32_t ios_sockets_result(ios_sockets_t *sockets, int32_t result, const char *function,
      bool transfers);
/* The last of those */
int32_t ios_sockets_last_result(const ios_sockets_t *sockets);

RETRO_END_DECLS

#endif
