// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerEmu/ControllerEmu.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include "Common/IniData.h"

#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/ControllerEmu/ControlGroup/ControlGroup.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

namespace ControllerEmu
{
// This should theoretically be per EmulatedController instance,
// though no EmulatedController usually run in parallel, so it makes little difference

EmulatedController::~EmulatedController()
{
  delete static_cast<DefaultDevice*>(retro_atomic_exchange_ptr(&m_default_device, nullptr));
  // the expressions still bound hold their variables
  ciface::ExpressionParser::FreeExpressionVariables(&m_expression_vars);
}

EmulatedController::EmulatedController() = default;

void EmulatedController::FreeDefaultDevice(quiesce_node_t* node)
{
  delete reinterpret_cast<DefaultDevice*>(node);
}

void EmulatedController::UpdateReferences(const ControllerInterface& devi)
{
  retro_atomic_store_release_int(&m_rebind_requested, 1);
  // Pairs with the fence below: either this thread finds the role free, or the thread that
  // held it sees the request.
  retro_atomic_thread_fence_seq_cst();
  for (;;)
  {
    // Someone else is rebinding: they see the request before they stop.
    if (!retro_atomic_cas_int(&m_rebinding, 0, 1))
      return;
    while (retro_atomic_exchange_int(&m_rebind_requested, 0))
      RebindNow(devi);
    retro_atomic_store_release_int(&m_rebinding, 0);
    // A request that came in after the last check, while this thread still held the role.
    retro_atomic_thread_fence_seq_cst();
    if (!retro_atomic_load_seq_cst_int(&m_rebind_requested))
      return;
  }
}

void EmulatedController::RebindNow(const ControllerInterface& devi)
{
  const ciface::Core::DeviceQualifier default_device = GetDefaultDevice();
  retro_atomic_store_release_int(&m_default_device_is_connected,
                                 devi.HasConnectedDevice(default_device));

  ciface::ExpressionParser::ControlEnvironment env(devi, default_device, m_expression_vars);

  UpdateGroupsReferences(env);

  env.CleanUnusedVariables();
}

void ControlGroupContainer::UpdateGroupsReferences(
    ciface::ExpressionParser::ControlEnvironment& env)
{
  int i;
  for (i = 0; i < num_groups; i++)
    groups[i]->UpdateReferences(env);
}

bool EmulatedController::IsDefaultDeviceConnected() const
{
  return retro_atomic_load_acquire_int(
             const_cast<retro_atomic_int_t*>(&m_default_device_is_connected)) != 0;
}

ciface::Core::DeviceQualifier EmulatedController::GetDefaultDevice() const
{
  ciface::InputReadScope scope;
  const auto* d = static_cast<const DefaultDevice*>(retro_atomic_load_acquire_ptr(&m_default_device));
  return d ? d->qualifier : ciface::Core::DeviceQualifier{};
}

void EmulatedController::SetDefaultDevice(const char* device)
{
  ciface::Core::DeviceQualifier devq;
  devq.FromString(device, strlen(device));
  SetDefaultDevice(std::move(devq));
}

void EmulatedController::SetDefaultDevice(ciface::Core::DeviceQualifier devq)
{
  auto* d = new DefaultDevice{{}, std::move(devq)};
  if (void* old = retro_atomic_exchange_ptr(&m_default_device, d))
    quiesce_retire(ciface::InputQuiesce(), &static_cast<DefaultDevice*>(old)->node,
                   FreeDefaultDevice);
}

ControlGroupContainer::~ControlGroupContainer()
{
  int i;
  for (i = 0; i < num_groups; i++)
    delete groups[i];
  std::free(groups);
}

/* The array grows while the container is made; a controller cannot be made
 * without its groups, so running out of memory here ends the program, as
 * the vector this was did. */
void ControlGroupContainer::AddGroup(ControlGroup* group)
{
  if (num_groups == m_cap_groups)
  {
    const int cap = m_cap_groups ? m_cap_groups * 2 : 16;
    ControlGroup** const grown =
        static_cast<ControlGroup**>(std::realloc(groups, cap * sizeof(*grown)));
    if (!grown)
      std::abort();
    groups = grown;
    m_cap_groups = cap;
  }
  groups[num_groups++] = group;
}

void EmulatedController::LoadConfig(ini_section* sec)
{
  const char* const defdev = ini_section_get(sec, "Device", 6);
  if (defdev && *defdev)
    SetDefaultDevice(defdev);

  LoadGroupsConfig(sec, "");
}

void ControlGroupContainer::LoadGroupsConfig(ini_section* sec, const char* base)
{
  int i;
  for (i = 0; i < num_groups; i++)
    groups[i]->LoadConfig(sec, base);
}

void EmulatedController::SaveConfig(ini_section* sec)
{
  const ciface::Core::DeviceQualifier device = GetDefaultDevice();
  char text[256];
  const std::size_t len = device.ToString(text, sizeof(text));

  if (!len)
    ini_section_delete(sec, "Device", 6);
  else if (len < sizeof(text))
    ini_section_set(sec, "Device", 6, text, len);
  else if (char* const long_text = static_cast<char*>(std::malloc(len + 1)))
  {
    // a name too long for the stack
    device.ToString(long_text, len + 1);
    ini_section_set(sec, "Device", 6, long_text, len);
    std::free(long_text);
  }

  SaveGroupsConfig(sec, "");
}

void ControlGroupContainer::SaveGroupsConfig(ini_section* sec, const char* base)
{
  int i;
  for (i = 0; i < num_groups; i++)
    groups[i]->SaveConfig(sec, base);
}

void EmulatedController::LoadDefaults(const ControllerInterface& ciface)
{
  // load an empty inifile section, clears everything
  ini_section sec;
  ini_section_init(&sec);
  LoadConfig(&sec);
  ini_section_clear(&sec);

  ciface::Core::DeviceQualifier default_device;
  if (ciface.GetDefaultDevice(&default_device))
    SetDefaultDevice(std::move(default_device));
}

}  // namespace ControllerEmu
