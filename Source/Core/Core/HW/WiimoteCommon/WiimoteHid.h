// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <type_traits>

#include "Common/CommonTypes.h"
#include "Core/HW/WiimoteCommon/WiimoteConstants.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"

namespace WiimoteCommon
{
#pragma pack(push, 1)

template <typename T>
struct TypedInputData
{
  TypedInputData(InputReportID _rpt_id) : report_id(_rpt_id) {}

  InputReportID report_id;
  T payload = {};

  static_assert(std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>);

  u8* GetData() { return reinterpret_cast<u8*>(this); }
  const u8* GetData() const { return reinterpret_cast<const u8*>(this); }
  constexpr u32 GetSize() const { return sizeof(*this); }
};

#pragma pack(pop)

}  // namespace WiimoteCommon
