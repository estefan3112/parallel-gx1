/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* the names of the registers in ucontext.h, for Core/MachineContext.h */
#endif

#include "Core/MemTools.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef _WIN32
#include <signal.h>
#include <unistd.h> /* _POSIX_VERSION */
#endif

#include "Common/MsgHandler.h"
#include "Common/Thread.h"
#include "Core/MachineContext.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/SystemC.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#ifdef _M_X86_64
#define THREAD_STATE64_COUNT x86_THREAD_STATE64_COUNT
#define THREAD_STATE64 x86_THREAD_STATE64
#define thread_state64_t x86_thread_state64_t
#elif defined(_M_ARM_64)
#define THREAD_STATE64_COUNT ARM_THREAD_STATE64_COUNT
#define THREAD_STATE64 ARM_THREAD_STATE64
#define thread_state64_t arm_thread_state64_t
#else
#error Unsupported architecture
#endif
#endif

/* Whether it was the JIT's, whose code then goes on from ctx */
#if !defined(_M_GENERIC)
static bool is_jit_fault(uintptr_t address, SContext *ctx)
{
   return jiti_handle_fault(core_system_jit_interface(core_system_instance()), address, ctx);
}
#endif

#ifdef _WIN32

static PVOID s_veh_handle;

static LONG NTAPI handle_exception(PEXCEPTION_POINTERS info)
{
   const EXCEPTION_RECORD *const record = info->ExceptionRecord;
   /* Of the others, which are bugs or the lack of memory, none is prevented from being debugged */
   if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION
         && record->ExceptionInformation[0] != 8 /* DEP */
         && is_jit_fault((uintptr_t)record->ExceptionInformation[1], info->ContextRecord))
      return EXCEPTION_CONTINUE_EXECUTION;
   return EXCEPTION_CONTINUE_SEARCH;
}

void emm_install_exception_handler(void)
{
   if (!s_veh_handle)
      s_veh_handle = AddVectoredExceptionHandler(TRUE, handle_exception);
   if (!s_veh_handle)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "The handler for the JIT's faults could not be installed");
}

void emm_uninstall_exception_handler(void)
{
   if (s_veh_handle)
      RemoveVectoredExceptionHandler(s_veh_handle);
   s_veh_handle = NULL;
}

bool emm_is_exception_handler_supported(void)
{
   return true;
}

#elif defined(__APPLE__) && !defined(USE_SIGACTION_ON_APPLE) && !TARGET_OS_TV

static void check_kr(const char *name, kern_return_t kr)
{
   if (kr)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "%s failed: kr=%x", name, (unsigned)kr);
}

#pragma pack(4)
typedef struct exception_request
{
   mach_msg_header_t Head;
   NDR_record_t NDR;
   exception_type_t exception;
   mach_msg_type_number_t codeCnt;
   int64_t code[2];
   int flavor;
   mach_msg_type_number_t old_stateCnt;
   natural_t old_state[THREAD_STATE64_COUNT];
   mach_msg_trailer_t trailer;
} exception_request_t;

typedef struct exception_reply
{
   mach_msg_header_t Head;
   NDR_record_t NDR;
   kern_return_t RetCode;
   int flavor;
   mach_msg_type_number_t new_stateCnt;
   natural_t new_state[THREAD_STATE64_COUNT];
} exception_reply_t;
#pragma pack()

/* The reply to in: with the state the thread goes on from, or for the next handler, a debugger or
 * the crash */
static void reply_to_exception(exception_request_t *in, exception_reply_t *out)
{
   const bool handled =
         is_jit_fault((uintptr_t)in->code[1], (thread_state64_t*)(void*)in->old_state);

   out->Head.msgh_bits        = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(in->Head.msgh_bits), 0);
   out->Head.msgh_remote_port = in->Head.msgh_remote_port;
   out->Head.msgh_local_port  = MACH_PORT_NULL;
   out->Head.msgh_id          = in->Head.msgh_id + 100;
   out->NDR                   = in->NDR;
   out->RetCode               = handled ? KERN_SUCCESS : KERN_FAILURE;
   out->flavor                = handled ? THREAD_STATE64 : 0;
   out->new_stateCnt          = handled ? THREAD_STATE64_COUNT : 0;
   if (handled)
      memcpy(out->new_state, in->old_state, THREAD_STATE64_COUNT * sizeof(natural_t));
   out->Head.msgh_size = (mach_msg_size_t)(offsetof(exception_reply_t, new_state)
         + out->new_stateCnt * sizeof(natural_t));
}

static void exception_thread(void *data)
{
   const mach_port_t port = (mach_port_t)(uintptr_t)data;
   __attribute__((aligned(8))) exception_request_t in;
   __attribute__((aligned(8))) exception_reply_t out;
   mach_msg_size_t send_size = 0;
   mach_msg_option_t option  = MACH_RCV_MSG;

   common_set_current_thread_name("Mach exception thread");
   memset(&in, 0xee, sizeof(in));
   memset(&out, 0xee, sizeof(out));
   for (;;)
   {
      /* Sends the reply, but for the first time. Then receives a message: either a
       * mach_exception_raise_state RPC due to thread_set_exception_ports, or
       * MACH_NOTIFY_NO_SENDERS due to mach_port_request_notification. */
      check_kr("mach_msg_overwrite",
            mach_msg_overwrite(&out.Head, option, send_size, sizeof(in), port,
                  MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL, &in.Head, 0));

      if (in.Head.msgh_id == MACH_NOTIFY_NO_SENDERS)
      {
         /* the other thread exited */
         mach_port_destroy(mach_task_self(), port);
         return;
      }
      if (in.Head.msgh_id != 2406 || in.flavor != THREAD_STATE64)
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "unknown exception message received: id %d, flavor %d", (int)in.Head.msgh_id,
               in.flavor);
         return;
      }
      reply_to_exception(&in, &out);
      send_size = out.Head.msgh_size;
      option |= MACH_SEND_MSG;
   }
}

void emm_install_exception_handler(void)
{
   mach_port_t port, previous;
   check_kr("mach_port_allocate",
         mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port));
   common_start_detached_thread(exception_thread, (void*)(uintptr_t)port);
   /* a send right for thread_set_exception_ports to copy... */
   check_kr("mach_port_insert_right",
         mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND));
   /* Mach tries the exception ports of the thread, the task and the host in this order. Debuggers
    * set the task's, so this takes the thread's. */
   check_kr("thread_set_exception_ports",
         thread_set_exception_ports(mach_thread_self(), EXC_MASK_BAD_ACCESS, port,
               EXCEPTION_STATE | MACH_EXCEPTION_CODES, THREAD_STATE64));
   /* ...and the copy here goes, for MACH_NOTIFY_NO_SENDERS to work */
   check_kr("mach_port_mod_refs",
         mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, -1));
   check_kr("mach_port_request_notification",
         mach_port_request_notification(mach_task_self(), port, MACH_NOTIFY_NO_SENDERS, 0, port,
               MACH_MSG_TYPE_MAKE_SEND_ONCE, &previous));
}

void emm_uninstall_exception_handler(void)
{
}

bool emm_is_exception_handler_supported(void)
{
   return true;
}

#elif defined(_POSIX_VERSION) && !defined(_M_GENERIC) && !(defined(TARGET_OS_TV) && TARGET_OS_TV)

static struct sigaction s_old_segv;
#if defined(__APPLE__)
static struct sigaction s_old_bus;
#endif
/* the FIFO player runs without it */
static bool s_is_installed;

static void handle_signal(int sig, siginfo_t *info, void *raw_context)
{
   ucontext_t *const context = (ucontext_t*)raw_context;
#if defined(__OpenBSD__)
   SContext *const ctx = context;
#elif defined(__APPLE__)
   SContext *const ctx = context->uc_mcontext; /* a pointer here */
#else
   SContext *const ctx = &context->uc_mcontext;
#endif
   const struct sigaction *old = &s_old_segv;

   if (info->si_code != SEGV_MAPERR && info->si_code != SEGV_ACCERR)
      return;
   if (is_jit_fault((uintptr_t)info->si_addr, ctx))
      return;

   /* the handler from before is restored, and has it */
#if defined(__APPLE__)
   if (sig == SIGBUS)
      old = &s_old_bus;
#endif
   sigaction(sig, old, NULL);
   raise(sig);
}

void emm_install_exception_handler(void)
{
   struct sigaction action;
   if (s_is_installed)
      return;
   s_is_installed = true;
   /* On the stack of the code that faulted: a thread's signal stack is the frontend's */
   memset(&action, 0, sizeof(action));
   action.sa_sigaction = handle_signal;
   action.sa_flags     = SA_SIGINFO;
   sigemptyset(&action.sa_mask);
   sigaction(SIGSEGV, &action, &s_old_segv);
#ifdef __APPLE__
   sigaction(SIGBUS, &action, &s_old_bus);
#endif
}

void emm_uninstall_exception_handler(void)
{
   if (!s_is_installed)
      return;
   s_is_installed = false;
   sigaction(SIGSEGV, &s_old_segv, NULL);
#ifdef __APPLE__
   sigaction(SIGBUS, &s_old_bus, NULL);
#endif
}

bool emm_is_exception_handler_supported(void)
{
   return true;
}

#else /* _M_GENERIC or a platform without */

void emm_install_exception_handler(void)
{
}

void emm_uninstall_exception_handler(void)
{
}

bool emm_is_exception_handler_supported(void)
{
   return false;
}

#endif
