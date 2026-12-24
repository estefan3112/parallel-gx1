/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_SSL_DEVICE_H
#define CORE_IOS_NETWORK_SSL_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/net/ssl, TLS on the sockets of /dev/net/ip/top */

/* What it replies */
enum
{
   SSL_OK              = 0,
   SSL_ERR_FAILED      = -1,
   SSL_ERR_RAGAIN      = -2,
   SSL_ERR_WAGAIN      = -3,
   SSL_ERR_SYSCALL     = -5,
   SSL_ERR_ZERO        = -6,  /* read or write returned 0 */
   SSL_ERR_CAGAIN      = -7,  /* BIO not connected */
   SSL_ERR_ID          = -8,  /* invalid SSL id */
   SSL_ERR_VCOMMONNAME = -9,  /* verify failed: common name */
   SSL_ERR_VROOTCA     = -10, /* verify failed: root ca */
   SSL_ERR_VCHAIN      = -11, /* verify failed: certificate chain */
   SSL_ERR_VDATE       = -12, /* verify failed: date invalid */
   SSL_ERR_SERVER_CERT = -13  /* certificate cert invalid */
};

/* NULL when out of memory */
ios_device_t *ios_ssl_device_new(ios_kernel_t *kernel);

/* For IosSockets.h, which does these once the socket can */

typedef struct ios_ssl ios_ssl_t;

/* The connection by the ID it has for the title; NULL when there is none */
ios_ssl_t *ios_ssl_find(uint32_t id);
/* One step of the handshake: SSL_OK when done, SSL_ERR_RAGAIN or SSL_ERR_WAGAIN while it goes on,
 * or how it failed */
int32_t ios_ssl_handshake(ios_ssl_t *ssl);
/* How many bytes, SSL_ERR_ZERO, SSL_ERR_RAGAIN, SSL_ERR_WAGAIN or how it failed */
int32_t ios_ssl_write(ios_ssl_t *ssl, const uint8_t *data, uint32_t size);
int32_t ios_ssl_read(ios_ssl_t *ssl, uint8_t *data, uint32_t size);

RETRO_END_DECLS

#endif
