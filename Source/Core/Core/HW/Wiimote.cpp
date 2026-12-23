// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Wiimote.h"

#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/PointerWrap.h"

#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/CPU.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Bluetooth/BTEmu.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "Core/WiiUtils.h"

#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/InputConfig.h"

// Limit the amount of wiimote connect requests, when a button is pressed in disconnected state

namespace WiimoteCommon
{
static retro_atomic_int_t s_wiimote_sources[MAX_BBMOTES]; /* wiimote_source_t values */
static size_t s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;

// The sources the emulated Bluetooth device is still to be told of, one bit each, and the one job
// the CPU thread tells it from: queued at most once at a time, the frontend not waiting on it.
static retro_atomic_int_t s_sources_to_update;
static retro_atomic_int_t s_update_job_queued;
static cpu_job_t s_update_job;

// CPU thread
static void UpdateChangedSources(void*)
{
  // Re-armed first: a change from here on queues the job again, or is taken below.
  retro_atomic_store_release_int(&s_update_job_queued, 0);
  const int sources = retro_atomic_exchange_int(&s_sources_to_update, 0);
  unsigned int i;
  for (i = 0; i < MAX_BBMOTES; i++)
  {
    if (sources & (1 << i))
      UpdateSource(i);
  }
}

wiimote_source_t GetSource(unsigned int index)
{
  return static_cast<wiimote_source_t>(retro_atomic_load_acquire_int(&s_wiimote_sources[index]));
}

void OnSourceChanged(unsigned int index, wiimote_source_t source)
{
  const wiimote_source_t previous_source = static_cast<wiimote_source_t>(
      retro_atomic_exchange_int(&s_wiimote_sources[index], static_cast<int>(source)));

  if (previous_source == source)
  {
    // No change. Do nothing.
    return;
  }

  WiimoteReal::HandleWiimoteSourceChange(index);

  Core::System& system = Core::System::GetInstance();
  if (core_is_cpu_thread() || !Core::IsRunning(system))
  {
    UpdateSource(index);
    return;
  }
  retro_atomic_fetch_or_int(&s_sources_to_update, 1 << index);
  if (!retro_atomic_exchange_int(&s_update_job_queued, 1))
  {
    s_update_job.run = UpdateChangedSources;
    s_update_job.context = nullptr;
    s_update_job.done = nullptr;
    cpu_add_job(&system.GetCPU(), &s_update_job);
  }
}

void RefreshConfig()
{
  for (int i = 0; i < MAX_BBMOTES; ++i)
    OnSourceChanged(i, static_cast<wiimote_source_t>(config_get_int(&WIIMOTE_SOURCES[i])));
}

}  // namespace

namespace WiimoteCommon
{
void UpdateSource(unsigned int index)
{
  const auto bluetooth = WiiUtils::GetBluetoothEmuDevice();
  if (bluetooth == nullptr)
    return;

  bluetooth->AccessWiimoteByIndex(index)->SetSource(GetHIDWiimoteSource(index));
}

HIDWiimote* GetHIDWiimoteSource(unsigned int index)
{
  HIDWiimote* hid_source = nullptr;

  switch (GetSource(index))
  {
  case WIIMOTE_SOURCE_EMULATED:
    hid_source = static_cast<WiimoteEmu::Wiimote*>(
        input_config_controller(::Wiimote::GetConfig(), static_cast<int>(index)));
    break;

  case WIIMOTE_SOURCE_REAL:
    hid_source = WiimoteReal::GetWiimote(index);
    break;

  default:
    break;
  }

  return hid_source;
}

}  // namespace WiimoteCommon

namespace Wiimote
{
static input_config_t s_config =
    INPUT_CONFIG_INIT(WIIMOTE_INI_NAME, _trans("Wii Remote"), "Wiimote", "Wiimote");

input_config_t* GetConfig()
{
  return &s_config;
}

// The emulated Wii Remote in the slot
static WiimoteEmu::Wiimote* GetEmulated(int number)
{
  return static_cast<WiimoteEmu::Wiimote*>(input_config_controller(&s_config, number));
}

void Shutdown()
{
  input_config_deinit(&s_config);

  WiimoteReal::Stop();

  if (WiimoteCommon::s_config_callback_id != COMMON_CONFIG_NO_CALLBACK)
  {
    common_config_remove_callback(WiimoteCommon::s_config_callback_id);
    WiimoteCommon::s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;
  }
}

void Initialize(InitializeMode init_mode)
{
  if (input_config_needs_controllers(&s_config))
  {
    for (unsigned int i = WIIMOTE_CHAN_0; i < MAX_BBMOTES; ++i)
      input_config_add(&s_config, new WiimoteEmu::Wiimote(i));
  }

  input_config_register_hotplug(&s_config);

  LoadConfig();

  if (WiimoteCommon::s_config_callback_id == COMMON_CONFIG_NO_CALLBACK)
    WiimoteCommon::s_config_callback_id =
        common_config_add_callback([](void*) { WiimoteCommon::RefreshConfig(); }, nullptr);
  // a job the last game's CPU thread dropped at shutdown is not queued
  retro_atomic_store_release_int(&WiimoteCommon::s_update_job_queued, 0);
  retro_atomic_store_release_int(&WiimoteCommon::s_sources_to_update, 0);
  WiimoteCommon::RefreshConfig();

  WiimoteReal::Initialize(init_mode);
}

void ResetAllWiimotes()
{
  for (int i = WIIMOTE_CHAN_0; i < MAX_BBMOTES; ++i)
    GetEmulated(i)->Reset();
}

void LoadConfig()
{
  input_config_load(&s_config);
}

void GenerateDynamicInputTextures()
{
  input_config_generate_textures(&s_config);
}

void Resume()
{
  WiimoteReal::Resume();
}

void Pause()
{
  WiimoteReal::Pause();
}

void DoState(pointer_wrap_t* p)
{
  for (int i = 0; i < MAX_BBMOTES; ++i)
  {
    const wiimote_source_t source = WiimoteCommon::GetSource(i);
    auto state_wiimote_source = u8(source);
    POINTER_WRAP_DO(p, state_wiimote_source);

    if (wiimote_source_t(state_wiimote_source) == WIIMOTE_SOURCE_EMULATED)
    {
      // Sync complete state of emulated wiimotes.
      GetEmulated(i)->DoState(p);
    }

    if (pointer_wrap_is_read(p))
    {
      // If using a real wiimote or the save-state source does not match the current source,
      // then force a reconnection on load.
      if (source == WIIMOTE_SOURCE_REAL || source != wiimote_source_t(state_wiimote_source))
        WiimoteCommon::UpdateSource(i);
    }
  }
}
}  // namespace Wiimote
