// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>

#include "Common/CommonTypes.h"
#include "Core/MachineContext.h"

typedef struct cpu_core cpu_core_t;
struct pointer_wrap;
class JitBase;

namespace Core
{
class System;
}  // namespace Core
namespace PowerPC
{
enum class CPUCore;
}

/* Which JIT the CPU runs with, if any, and what the rest of the core asks of it */
typedef struct jit_interface
{
  JitBase* jit;
  Core::System* system;
} jit_interface_t;

void jiti_construct(jit_interface_t* jiti, Core::System* system);
void jiti_destroy(jit_interface_t* jiti);

void jiti_do_state(jit_interface_t* jiti, struct pointer_wrap* p);

cpu_core_t* jiti_init_core(jit_interface_t* jiti, PowerPC::CPUCore core);
cpu_core_t* jiti_core(const jit_interface_t* jiti);

#ifdef _ARCH_32
static inline bool jiti_wants_page_table_mappings(const jit_interface_t* jiti)
{
  return false;
}
#else
bool jiti_wants_page_table_mappings(const jit_interface_t* jiti);
#endif

void jiti_update_membase(jit_interface_t* jiti);

/* Memory utilities */
bool jiti_handle_fault(jit_interface_t* jiti, uintptr_t access_address, SContext* ctx);
void jiti_restore_fastmem_accesses(jit_interface_t* jiti);

/* Clearing the code cache */
void jiti_clear_cache(jit_interface_t* jiti);

/* This clear is "safe" in the sense that it's okay to run from inside a JIT'ed block: it clears
 * the instruction cache, but not the JIT'ed code. */
void jiti_clear_safe(jit_interface_t* jiti);

/* The emulated instruction cache was emptied: the code is fetched again, and what is fetched can
 * differ from what the blocks were made from. Okay to run from inside a JIT'ed block. */
void jiti_suspend_all(jit_interface_t* jiti);

/* If forced is true, a recompile is being requested on code that hasn't been modified. The JITs
 * call the line invalidations and the exception check from their code. */
void jiti_invalidate_icache(jit_interface_t* jiti, u32 address, u32 size, bool forced);
void jiti_invalidate_icache_line(jit_interface_t* jiti, u32 address);
void jiti_invalidate_icache_lines(jit_interface_t* jiti, u32 address, u32 count);

enum jiti_exception_type
{
  JITI_EXCEPTION_FIFO_WRITE,
  JITI_EXCEPTION_PAIRED_QUANTIZE,
  JITI_EXCEPTION_SPECULATIVE_CONSTANTS
};
void jiti_compile_exception_check(jit_interface_t* jiti, enum jiti_exception_type type);

void jiti_shutdown(jit_interface_t* jiti);
