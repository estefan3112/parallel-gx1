// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Core

// The external interface to the emulator core. Plus some extras.
// This is another part of the emu that needs cleaning - Core.cpp really has
// too much random junk inside.

#pragma once

#include <cstring>
#include <memory>
#include <rthreads/rthreads.h>
#include <string>
#include <string_view>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

typedef struct boot_parameters boot_parameters_t;

namespace Core
{
class System;

enum class State
{
  Uninitialized,
  Paused,
  Running,
  Stopping,
  Starting,
};

// These three are normally called from the Host thread. However, they can be called from any thread
// that isn't launched by the emulator core.
void Stop(Core::System& system);
void Shutdown(Core::System& system);

void DeclareAsCPUThread();
void UndeclareAsCPUThread();
void DeclareAsGPUThread();
void UndeclareAsGPUThread();

std::string StopMessage(bool main_thread, std::string_view message);

// Returns true when GetState returns Running or Paused.
bool IsRunning(Core::System& system);
// Returns true when GetState returns Starting, Running or Paused.
bool IsRunningOrStarting(Core::System& system);
// Returns true when GetState returns Uninitialized.
bool IsUninitialized(Core::System& system);

// SetState can be called from any thread.
void SetState(Core::System& system, State state);
State GetState(Core::System& system);

// Emulation reached a title the emulator boots itself: its symbol map, patches and textures
void OnTitleDirectlyBooted(Core::System& system);
// ES changed the title: its controller profiles and textures. A GameCube's never comes here; a
// Wii's comes to OnTitleDirectlyBooted as well.
void OnESTitleChanged(Core::System& system);

// Runs run(context) on the CPU thread: queued for it from another, which waits until it is done.
// Never called from a thread the CPU thread waits for.
void RunOnCPUThread(Core::System& system, void (*run)(void* context), void* context);

/* The frame gate (dual core; Core.cpp): retro_run lets the CPU thread
 * run the next field; whether one is granted and not yet ended. */
void RunField(Core::System& system);
bool IsFieldInFlight();

// takes boot
void EmuThread(Core::System& system, boot_parameters_t* boot);
void SingleCorePostRunShutdown();
extern boot_parameters_t* g_boot_params;  // owned until the emulation thread takes it
// Starts EmuThread on its own thread (dual core); s_emu_thread is its handle.
// takes boot
bool StartEmuThread(Core::System& system, boot_parameters_t* boot);
extern sthread_t* s_emu_thread;

}  // namespace Core
