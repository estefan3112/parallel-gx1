// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>

#include <Metal/Metal.h>

#include <queues/mpsc_stack.h>

#include "VideoBackends/Metal/MRCHelpers.h"

#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"

namespace Metal
{
class Shader : public AbstractShader
{
public:
  explicit Shader(ShaderStage stage, std::string msl, MRCOwned<id<MTLFunction>> shader);
  ~Shader();

  id<MTLFunction> GetShader() const { return m_shader; }
  const std::string& GetMSL() const { return m_msl; }
  BinaryData GetBinary() const override;
  /// The object cache's pipelines made with this shader, which any thread adds to
  mpsc_stack_t* GetPipelines() const { return &m_pipelines; }

private:
  std::string m_msl;
  MRCOwned<id<MTLFunction>> m_shader;
  mutable mpsc_stack_t m_pipelines;
};
}  // namespace Metal
