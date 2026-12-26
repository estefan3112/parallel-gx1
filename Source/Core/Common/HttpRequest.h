/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_HTTPREQUEST_H
#define COMMON_HTTPREQUEST_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Blocking HTTP requests through the HTTP service, with what the last reply held. */
typedef struct common_http_request
{
   int timeout_ms;
   bool follow_redirects;
   /* The last reply's code; 0 when there was none */
   int32_t last_response_code;
   char *headers;
   /* The body of the last reply, valid until the next request; grown by doubling and kept
    * across requests */
   uint8_t *body;
   size_t body_size;
   size_t body_capacity;
} common_http_request_t;

typedef struct common_http_multiform
{
   const char *name;
   const void *data;
   size_t data_size;
} common_http_multiform_t;

void common_http_request_init(common_http_request_t *request, int timeout_ms);
void common_http_request_free(common_http_request_t *request);

/* The value of a header of the last reply, or NULL when it has none. */
const char *common_http_request_header_value(const common_http_request_t *request,
      const char *name);

/* False on anything other than a 200 reply. */
bool common_http_request_get(common_http_request_t *request, const char *url);
bool common_http_request_post(common_http_request_t *request, const char *url,
      const char *payload, size_t payload_size);
bool common_http_request_post_multiform(common_http_request_t *request, const char *url,
      const common_http_multiform_t *multiform, size_t multiform_count);

RETRO_END_DECLS

#endif
