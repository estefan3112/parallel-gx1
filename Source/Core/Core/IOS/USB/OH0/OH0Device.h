// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"

struct pointer_wrap;

namespace IOS::HLE
{
class OH0;
class OH0Device final : public Device
{
public:
  OH0Device(ios_kernel_t* ios, const char* device_name);

  IPCReply Open(const OpenRequest& request);
  IPCReply Close(u32 fd);
  IPCReply IOCtl(const IOCtlRequest& request);
  IPCReply IOCtlV(const IOCtlVRequest& request);
  void DoState(struct pointer_wrap* p);

private:
  OH0* m_oh0 = nullptr;  // a static device, which outlives the descriptors' devices
  u16 m_vid = 0;
  u16 m_pid = 0;
  u64 m_device_id = 0;
};
}  // namespace IOS::HLE
