/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if defined(__linux__) && !defined(_GNU_SOURCE)
/* syscall */
#define _GNU_SOURCE
#endif

#include "Common/Thread.h"

#ifdef _WIN32
#include <windows.h>
#include <processthreadsapi.h>
#else
#include <unistd.h>
#endif

#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#endif

int common_current_thread_id(void)
{
#ifdef _WIN32
   return (int)GetCurrentThreadId();
#elif defined __APPLE__
   return (int)mach_thread_self();
#else
   return 0;
#endif
}

void common_set_current_thread_name(const char *name)
{
   sthread_setname(name);
}

void common_lower_current_thread_priority(void)
{
#ifdef _WIN32
   SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
   /* Linux keeps a nice value per thread: this one only */
   setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 5);
#endif
}

bool common_start_detached_thread(void (*entry)(void *), void *data)
{
   sthread_t *thread = sthread_create(entry, data);
   if (!thread)
      return false;
   sthread_detach(thread);
   return true;
}

void common_join_thread(sthread_t **thread)
{
   if (*thread)
   {
      sthread_join(*thread);
      *thread = NULL;
   }
}
