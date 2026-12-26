/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_LOGGING_LOG_H
#define COMMON_LOGGING_LOG_H

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogManager.h"

/* The Metal backend's shorthands for common_log; C callers call it themselves. The arguments are
 * evaluated only when the message goes somewhere, so they must not do anything the code relies
 * on. t is a COMMON_LOG_* type and v a COMMON_LOG_L* level; the others take the type without its
 * COMMON_LOG_. */

#define GENERIC_LOG(t, v, ...) \
   do \
   { \
      if ((v) <= COMMON_LOG_MAX_EFFECTIVE_LEVEL && common_log_is_enabled(t, v)) \
         common_log(v, t, __FILE__, __LINE__, __VA_ARGS__); \
   } while (0)

#define ERROR_LOG(t, ...) GENERIC_LOG(COMMON_LOG_##t, COMMON_LOG_LERROR, __VA_ARGS__)
#define WARN_LOG(t, ...) GENERIC_LOG(COMMON_LOG_##t, COMMON_LOG_LWARNING, __VA_ARGS__)
#define NOTICE_LOG(t, ...) GENERIC_LOG(COMMON_LOG_##t, COMMON_LOG_LNOTICE, __VA_ARGS__)
#define INFO_LOG(t, ...) GENERIC_LOG(COMMON_LOG_##t, COMMON_LOG_LINFO, __VA_ARGS__)
#define DEBUG_LOG(t, ...) GENERIC_LOG(COMMON_LOG_##t, COMMON_LOG_LDEBUG, __VA_ARGS__)

#endif
