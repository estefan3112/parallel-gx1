/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/PointerWrapC.h"

#include "Common/CommonFuncs.h"
#include "Common/MsgHandler.h"

void pointer_wrap_verify_failed(const void *data, const void *saved, uint32_t size)
{
   /* As DEBUG_ASSERT_MSG words it */
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                         "An error occurred.\n\n"
                         "Savestate verification failure: buf %p != %p (size %u).\n"
                         "\n\n"
                         "  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
                         "Ignore and continue?",
                         data, saved, (unsigned)size, "!memcmp(data, *ptr_current, size)", __FILE__,
                         __LINE__, "pointer_wrap_do"))
      Crash();
}
