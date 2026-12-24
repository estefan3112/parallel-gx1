// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/NandPaths.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/EsCore.h"
#include "Core/IOS/IOS.h"
#include "DiscIO/Enums.h"

struct pointer_wrap;

typedef struct core_timing core_timing_t;

namespace IOS::HLE
{
// /dev/es: its commands go to EsCore.h, but for those that have the kernel launch a title or
// change the PPC's user.
class ESDevice final : public EmulationDevice
{
public:
  ESDevice(EmulationKernel& ios, const char* device_name);
  ESDevice(const ESDevice& other) = delete;
  ESDevice(ESDevice&& other) = delete;
  ESDevice& operator=(const ESDevice& other) = delete;
  ESDevice& operator=(ESDevice&& other) = delete;
  ~ESDevice() override;

  static void InitializeEmulationState(core_timing_t& core_timing);
  static void FinalizeEmulationState();

  // Makes a disc's title the one that runs
  ReturnCode DIVerify(const es_blob_t& tmd, const es_blob_t& ticket);
  bool LaunchTitle(u64 title_id, HangPPC hang_ppc = HangPPC::No);

  void DoState(struct pointer_wrap* p) override;

  IPCReply Open(const OpenRequest& request) override;
  IPCReply Close(u32 fd) override;
  IPCReply IOCtlV(const IOCtlVRequest& request) override;

private:
  IPCReply SetUID(u32 uid, const es_request_t& request);
  IPCReply Launch(const es_request_t& request);
  IPCReply LaunchBC(const es_request_t& request);

  // nullptr when there is none.
  es_context_t* FindActiveContext(s32 fd);

  void SetActiveTitle(const es_blob_t& tmd, const es_blob_t& ticket, disc_platform_t platform);
  bool LaunchIOS(u64 ios_title_id, HangPPC hang_ppc);
  bool LaunchPPCTitle(u64 title_id);

  void FinishInit();

  s32 WriteLaunchFile(const es_blob_t& tmd, u64* ticks);
  bool BootstrapPPC();

  es_core_t& m_core;
  // ES can only have 3 contexts at one time.
  es_context_t m_contexts[ES_NUM_CONTEXTS]{};
  bool m_first_title = true;
  char m_pending_ppc_boot_content_path[COMMON_NAND_PATH_SIZE] = {};
};
}  // namespace IOS::HLE
