// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Config/Config.h"

namespace ConfigLoaders
{
enum class WriteBackChangedValues
{
  No,
  Yes,
};

enum class SkipIfControlledByGuest
{
  No,
  Yes,
};

void TransferSYSCONFControlToGuest();
void TransferSYSCONFControlFromGuest(WriteBackChangedValues write_back_changed_values);
// layer is a CONFIG_LAYER_*
void SaveToSYSCONF(int layer, SkipIfControlledByGuest skip);
// The caller's, handed on to common_config_add_layer
config_layer_loader_t* GenerateBaseConfigLoader();
}  // namespace ConfigLoaders
