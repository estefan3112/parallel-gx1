// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "Common/Config/Config.h"

// This file lets you register callbacks like in Common/Config/Config.h, with the difference that
// callbacks registered here are guaranteed to run on the CPU thread. Callbacks registered here may
// run with a slight delay compared to regular config callbacks.

namespace CPUThreadConfigCallback
{
// Returns an ID that should be passed to RemoveConfigChangedCallback() when the callback is no
// longer needed. It is never COMMON_CONFIG_NO_CALLBACK.
[[nodiscard]] size_t AddConfigChangedCallback(void (*func)(void* user), void* user);

void RemoveConfigChangedCallback(size_t callback_id);

// Should be called regularly from the CPU thread
void CheckForConfigChanges();

}  // namespace CPUThreadConfigCallback
