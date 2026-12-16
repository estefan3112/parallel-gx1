/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/SocketContext.h"

#ifdef _WIN32
#include "Common/Logging/LogC.h"
#endif

void common_socket_context_init(common_socket_context_t *context)
{
#ifdef _WIN32
   WSADATA data;
   /* WSAStartup returns the error itself: WSAGetLastError is not to be called for it */
   const int ret = WSAStartup(MAKEWORD(2, 2), &data);
   char text[256];

   context->started = 0;
   if (ret == 0)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "WSAStartup succeeded, wVersion=%d.%d, wHighVersion=%d.%d",
                 (int)LOBYTE(data.wVersion), (int)HIBYTE(data.wVersion),
                 (int)LOBYTE(data.wHighVersion), (int)HIBYTE(data.wHighVersion));
      context->started = 1;
      return;
   }
   text[0] = '\0';
   FormatMessageA(
       FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK,
       NULL, (DWORD)ret, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), text, sizeof(text), NULL);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
              "WSAStartup failed with error %d: %s", ret, text);
#else
   context->started = 0;
#endif
}

void common_socket_context_free(common_socket_context_t *context)
{
#ifdef _WIN32
   if (context->started)
      WSACleanup();
#endif
   context->started = 0;
}
