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

void EmulatedController::UpdateReferences()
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
      RebindNow();
    retro_atomic_store_release_int(&m_rebinding, 0);
    // A request that came in after the last check, while this thread still held the role.
    retro_atomic_thread_fence_seq_cst();
    if (!retro_atomic_load_seq_cst_int(&m_rebind_requested))
      return;
  }
}

void EmulatedController::RebindNow()
{
  const ciface_device_qualifier_t default_device = GetDefaultDevice();
  retro_atomic_store_release_int(&m_default_device_is_connected,
                                 ciface_has_connected_device(&default_device));

  ciface::ExpressionParser::ControlEnvironment env(default_device, m_expression_vars);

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

ciface_device_qualifier_t EmulatedController::GetDefaultDevice() const
{
  ciface::InputReadScope scope;
  const auto* d = static_cast<const DefaultDevice*>(retro_atomic_load_acquire_ptr(&m_default_device));
  ciface_device_qualifier_t qualifier;
  if (d)
    return d->qualifier;
  ciface_qualifier_init(&qualifier);
  return qualifier;
}

void EmulatedController::SetDefaultDevice(const char* device)
{
  ciface_device_qualifier_t devq;
  ciface_qualifier_from_string(&devq, device, strlen(device));
  SetDefaultDevice(devq);
}

void EmulatedController::SetDefaultDevice(const ciface_device_qualifier_t& devq)
{
  auto* d = new DefaultDevice{{}, devq};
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
  const ciface_device_qualifier_t device = GetDefaultDevice();
  char text[256];
  const std::size_t len = ciface_qualifier_to_string(&device, text, sizeof(text));

  if (!len)
    ini_section_delete(sec, "Device", 6);
  else if (len < sizeof(text))
    ini_section_set(sec, "Device", 6, text, len);
  else if (char* const long_text = static_cast<char*>(std::malloc(len + 1)))
  {
    // a name too long for the stack
    ciface_qualifier_to_string(&device, long_text, len + 1);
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

void EmulatedController::LoadDefaults()
{
  // load an empty inifile section, clears everything
  ini_section sec;
  ini_section_init(&sec);
  LoadConfig(&sec);
  ini_section_clear(&sec);

  ciface_device_qualifier_t default_device;
  if (ciface_get_default_device(&default_device))
    SetDefaultDevice(default_device);
}

}  // namespace ControllerEmu
