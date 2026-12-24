// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOS.h"

namespace IOS::HLE
{
// /dev/fs as the kernel has devices: its commands to FsCore.h's functions
class FSDevice final : public EmulationDevice
{
public:
  FSDevice(EmulationKernel& ios, const char* device_name) : EmulationDevice(ios, device_name) {}

  void DoState(struct pointer_wrap* p) override;

  IPCReply Open(const OpenRequest& request) override;
  IPCReply Close(u32 fd) override;
  IPCReply Read(const ReadWriteRequest& request) override;
  IPCReply Write(const ReadWriteRequest& request) override;
  IPCReply Seek(const SeekRequest& request) override;
  IPCReply IOCtl(const IOCtlRequest& request) override;
  IPCReply IOCtlV(const IOCtlVRequest& request) override;
};
}  // namespace IOS::HLE
