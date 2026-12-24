// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>
#include "VideoBackends/D3DCommon/D3DCommon.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/ShaderBinary.h"
#include "VideoCommon/ShaderBuild.h"

class ShaderCode;

namespace D3DCommon
{
/* The DXBC shader model a Direct3D 11 feature level runs: 40, 41 or 50 */
inline unsigned ShaderModel(D3D_FEATURE_LEVEL feature_level)
{
  return feature_level == D3D_FEATURE_LEVEL_10_0 ? 40 :
         feature_level == D3D_FEATURE_LEVEL_10_1 ? 41 :
                                                   50;
}

class Shader : public AbstractShader
{
public:
  ~Shader();

  const u8* GetByteCode() const { return m_bytecode.code; }
  size_t GetByteCodeSize() const { return m_bytecode.size; }

  const u8* GetBinary(size_t* size) const
  {
    *size = m_bytecode.size;
    return m_bytecode.code;
  }

  /* Compiles a stage to shader model shader_model (40, 41 or 50 as DXBC,
   * 60 as DXIL) into *bytecode, which owns rslc's result block then.
   * False, with the failure logged and dumped, if rslc refused it. */
  static bool CompileShader(unsigned shader_model, ShaderStage stage, ShaderCode* source,
                            shader_binary_t* bytecode);
  /* The same for a stage fn builds by calls. */
  static bool CompileBuild(unsigned shader_model, ShaderStage stage, shader_build_fn fn,
                           const void* arg, shader_binary_t* bytecode);

protected:
  /* Takes the bytecode's block. */
  Shader(ShaderStage stage, shader_binary_t bytecode);

  shader_binary_t m_bytecode;
};

}  // namespace D3DCommon
