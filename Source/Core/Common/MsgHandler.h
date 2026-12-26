/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MSGHANDLER_H
#define COMMON_MSGHANDLER_H

#if defined(__MINGW32__)
/* __MINGW_PRINTF_FORMAT */
#include <stdio.h>
#endif

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Logging/LogC.h"

RETRO_BEGIN_DECLS

/* Message alerts */
enum
{
   COMMON_MSG_INFORMATION = 0,
   COMMON_MSG_QUESTION,
   COMMON_MSG_WARNING,
   COMMON_MSG_CRITICAL
};

/* Shows an alert of a COMMON_MSG_* style; for a yes_no one, true is yes */
typedef bool (*common_msg_alert_handler_t)(const char *caption, const char *text, bool yes_no,
      int style);

/* Select the function that is used for message boxes. */
void common_register_msg_alert_handler(common_msg_alert_handler_t handler);

/* enable/disable the alert handler: questions and critical alerts are shown either way */
void common_set_enable_alert(bool enable);
void common_set_abort_on_panic_alert(bool should_abort);

/* An alert in printf's terms of a COMMON_MSG_* style, logged as a COMMON_LOG_* type at the
 * caller's file and line, formatted into a buffer on the stack (a longer one is cut). */
bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 6, 7)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 6, 7)))
#endif
   ;

RETRO_END_DECLS

#ifdef __cplusplus
/* The Metal backend's shorthands; C callers call common_msg_alert themselves */
#define GenericAlert(yes_no, style, log_type, ...) \
  common_msg_alert(yes_no, style, COMMON_LOG_##log_type, __FILE__, __LINE__, __VA_ARGS__)
#define SuccessAlert(...) GenericAlert(false, COMMON_MSG_INFORMATION, MASTER_LOG, __VA_ARGS__)
#define PanicAlert(...) GenericAlert(false, COMMON_MSG_WARNING, MASTER_LOG, __VA_ARGS__)
#define PanicYesNo(...) GenericAlert(true, COMMON_MSG_WARNING, MASTER_LOG, __VA_ARGS__)
#define AskYesNo(...) GenericAlert(true, COMMON_MSG_QUESTION, MASTER_LOG, __VA_ARGS__)
#define CriticalAlert(...) GenericAlert(false, COMMON_MSG_CRITICAL, MASTER_LOG, __VA_ARGS__)
#define PanicYesNoAssert(log_type, ...) \
  GenericAlert(true, COMMON_MSG_WARNING, log_type, __VA_ARGS__)
#endif

#endif
