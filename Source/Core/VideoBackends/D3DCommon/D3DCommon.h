// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <d3dcommon.h>
#include <dxgiformat.h>
#include <string>
#include <string_view>
#include <vector>
#include <wrl/client.h>

#include "Common/CommonTypes.h"


namespace D3DCommon
{
// This function will assign a name to the given resource.
// The DirectX debug layer will make it easier to identify resources that way,
// e.g. when listing up all resources who have unreleased references.
void SetDebugObjectName(IUnknown* resource, std::string_view name);
}  // namespace D3DCommon
