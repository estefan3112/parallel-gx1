/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_PATCH_ENGINE_H
#define CORE_PATCH_ENGINE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* The CPU thread, once a field: the patches and cheats that are on. False where the CPU is in no
 * state for them now, and it is to be tried again soon. */
bool patch_engine_apply_frame_patches(core_system_t *system);

RETRO_END_DECLS

#ifdef __cplusplus
#include <cstddef>

#include "Common/CommonTypes.h"
#include "Common/Swap.h"

struct ini_data;

// Writes size octets of value to address in RAM, invalidating the instruction cache where it
// changed. With store_existing_value, value is given back what was there.
void ApplyMemoryPatch(u8* value, size_t size, const u32 address, bool store_existing_value = true);

template <typename T>
void ApplyMemoryPatch(T value, const u32 address)
{
  common_swap_bytes(&value, sizeof(T));
  ApplyMemoryPatch(reinterpret_cast<u8*>(&value), sizeof(T), address);
}

namespace PatchEngine
{
void LoadPatches();

void Shutdown();
void Reload(Core::System& system);
}  // namespace PatchEngine
#endif

#endif
