/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/CPUCoreBase.h"

#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

#ifdef _M_X86_64
#define CALL_JIT64(call) \
   case CPU_CORE_JIT64: \
      jit64_##call((jit_base_t*)core); \
      break;
#else
#define CALL_JIT64(call)
#endif

#ifdef _M_ARM_64
#define CALL_JIT_ARM64(call) \
   case CPU_CORE_JITARM64: \
      jit_arm64_##call((jit_base_t*)core); \
      break;
#else
#define CALL_JIT_ARM64(call)
#endif

/* The call made on the core this is */
#define CPU_CORE_CALL(call) \
void cpu_core_##call(cpu_core_t *core) \
{ \
   switch (core->kind) \
   { \
      case CPU_CORE_INTERPRETER: \
         interp_##call((interpreter_t*)core); \
         break; \
      case CPU_CORE_CACHED_INTERPRETER: \
         cached_interp_##call((jit_base_t*)core); \
         break; \
      case CPU_CORE_FIFO_PLAYER: \
         fifop_core_##call((fifo_player_t*)core); \
         break; \
      CALL_JIT64(call) \
      CALL_JIT_ARM64(call) \
   } \
}

CPU_CORE_CALL(init)
CPU_CORE_CALL(shutdown)
CPU_CORE_CALL(clear_cache)
CPU_CORE_CALL(run)
CPU_CORE_CALL(single_step)

const char *cpu_core_name(const cpu_core_t *core)
{
   switch (core->kind)
   {
      case CPU_CORE_INTERPRETER:
         return interp_name((const interpreter_t*)core);
      case CPU_CORE_CACHED_INTERPRETER:
         return "Cached Interpreter";
      case CPU_CORE_FIFO_PLAYER:
         return "FifoPlayer";
      case CPU_CORE_JIT64:
         return "JIT64";
      case CPU_CORE_JITARM64:
         return "JITARM64";
   }
   return "";
}
