/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/PointerWrap.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
/* A verify mode mismatch, as a debug assert reports it */
static void pointer_wrap_verify_failed(const void *data, const void *saved,
      uint32_t size)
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
#endif

void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   uint8_t *const current = *p->ptr_current;

   if (p->mode != POINTER_WRAP_MEASURE && size > (size_t)(p->ptr_end - current))
      p->mode = POINTER_WRAP_MEASURE;

   switch (p->mode)
   {
      case POINTER_WRAP_READ:
         memcpy(data, current, size);
         break;
      case POINTER_WRAP_WRITE:
         memcpy(current, data, size);
         break;
      case POINTER_WRAP_MEASURE:
         break;
      case POINTER_WRAP_VERIFY:
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         if (memcmp(data, current, size))
            pointer_wrap_verify_failed(data, current, size);
#endif
         break;
   }
   *p->ptr_current = current + size;
}

void pointer_wrap_do_bool(pointer_wrap_t *p, bool *x)
{
   uint8_t stable = (uint8_t)*x;
   pointer_wrap_do(p, &stable, 1);
   if (pointer_wrap_is_read(p))
      *x = stable != 0;
}

void pointer_wrap_do_atomic_int(pointer_wrap_t *p, retro_atomic_int_t *x)
{
   int32_t value = (int32_t)retro_atomic_load_relaxed_int(x);
   pointer_wrap_do(p, &value, sizeof(value));
   if (pointer_wrap_is_read(p))
      retro_atomic_store_relaxed_int(x, (int)value);
}

void pointer_wrap_do_offset(pointer_wrap_t *p, uint8_t **x, uint8_t *base)
{
   ptrdiff_t offset = *x - base;
   pointer_wrap_do(p, &offset, sizeof(offset));
   if (pointer_wrap_is_read(p))
      *x = base + offset;
}

void pointer_wrap_do_cstring(pointer_wrap_t *p, char *buffer, uint32_t size)
{
   uint32_t length = pointer_wrap_is_read(p) ? 0 : (uint32_t)strlen(buffer);
   uint8_t *bytes;

   pointer_wrap_do(p, &length, sizeof(length));
   bytes = pointer_wrap_skip(p, length);
   if (!bytes || p->mode == POINTER_WRAP_MEASURE)
      return;

   if (p->mode == POINTER_WRAP_READ)
   {
      const uint32_t kept = length < size ? length : size - 1;
      memcpy(buffer, bytes, kept);
      buffer[kept] = '\0';
   }
   else if (p->mode == POINTER_WRAP_WRITE)
      memcpy(bytes, buffer, length);
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
   else if (memcmp(buffer, bytes, length))
      pointer_wrap_verify_failed(buffer, bytes, length);
#endif
}

uint8_t *pointer_wrap_skip(pointer_wrap_t *p, uint32_t size)
{
   uint8_t *const current = *p->ptr_current;
   if (p->mode != POINTER_WRAP_MEASURE && size > (size_t)(p->ptr_end - current))
   {
      p->mode = POINTER_WRAP_MEASURE;
      return NULL;
   }
   *p->ptr_current = current + size;
   return current;
}

uint8_t *pointer_wrap_do_external(pointer_wrap_t *p, uint32_t *count)
{
   uint8_t *current;
   pointer_wrap_do(p, count, sizeof(*count));
   current          = *p->ptr_current;
   *p->ptr_current += *count;
   if (p->mode != POINTER_WRAP_MEASURE && *p->ptr_current > p->ptr_end)
      p->mode = POINTER_WRAP_MEASURE;
   return current;
}

void pointer_wrap_do_cookie(pointer_wrap_t *p, const char *part, uint32_t cookie)
{
   uint32_t found = cookie;
   pointer_wrap_do(p, &found, sizeof(found));

   if (pointer_wrap_is_read(p) && found != cookie)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Error: After \"%s\", found %u (%#x) instead of save marker %u (%#x). "
                       "Aborting savestate load...",
                       part, (unsigned)found, (unsigned)found, (unsigned)cookie, (unsigned)cookie);
      p->mode = POINTER_WRAP_MEASURE;
   }
}
