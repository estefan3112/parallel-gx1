// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/SI/SI_DeviceGCAdapter.h"

#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/GCPad.h"
#include "Core/System.h"
#include "InputCommon/GCAdapter.h"

namespace SerialInterface
{
CSIDevice_GCAdapter::CSIDevice_GCAdapter(Core::System& system, si_device_kind_t device,
                                         int device_number)
    : CSIDevice_GCController(system, SIDeviceClass::GCAdapter, device, device_number)
{
  // Make sure PAD_GET_ORIGIN gets set due to a newly connected device.
  gc_adapter_reset_device_type(m_device_number);

  if (m_device_number < 4)
    m_simulate_konga = config_get_bool(Config::GetInfoForSimulateKonga(m_device_number));
}

GCPadStatus CSIDevice_GCAdapter::GetPadStatus()
{
  // No adapter reports a status, nor an origin to calibrate to: a released controller
  return GCPadStatus{};
}

int CSIDevice_GCAdapter::RunBuffer(u8* buffer, int request_length)
{
  // This returns an error value if there is no controller plugged
  // into this port on the hardware gc adapter, exposing it to the game.
  if (!gc_adapter_device_connected(m_device_number))
  {
    const u32 device = common_swap32(SI_NONE);
    memcpy(buffer, &device, sizeof(device));
    return 4;
  }
  return CSIDevice_GCController::RunBuffer(buffer, request_length);
}

DataResponse CSIDevice_GCAdapter::GetData(u32& hi, u32& low)
{
  CSIDevice_GCController::GetData(hi, low);

  if (m_simulate_konga)
  {
    hi &= CSIDevice_TaruKonga::HI_BUTTON_MASK;
  }

  return DataResponse::Success;
}

void CSIDevice_GCController::Rumble(int pad_num, ControlState strength, si_device_kind_t device)
{
  if (device == SIDEVICE_WIIU_ADAPTER)
    gc_adapter_output(pad_num, static_cast<u8>(strength));
  else if (SIDevice_IsGCController(device))
    pad_rumble(pad_num, strength);
}
}  // namespace SerialInterface
