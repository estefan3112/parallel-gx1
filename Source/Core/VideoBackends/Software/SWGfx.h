// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <string_view>
#include <vector>

#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/GfxRect.h"

namespace SW
{
class SWGfx final : public AbstractGfx
{
public:
  SWGfx();
  ~SWGfx();

  bool IsHeadless() const;
  bool SupportsUtilityDrawing() const;

  AbstractTexture* CreateTexture(const TextureConfig& config,
                                                 std::string_view name);
  AbstractStagingTexture*
  CreateStagingTexture(StagingTextureType type, const TextureConfig& config);
  AbstractFramebuffer*
  CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment);

  bool BindBackbuffer(const ClearColor& clear_color = {});

  AbstractShader* CreateShaderFromSource(ShaderStage stage, shader_text* source,
                                         std::string_view name);
  AbstractShader* CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn, const void* arg,
                                        std::string_view name);
  AbstractShader* CreateShaderFromBinary(ShaderStage stage, const void* data,
                                                         size_t length,
                                                         std::string_view name);
  NativeVertexFormat*
  CreateNativeVertexFormat(const PortableVertexDeclaration& vtx_decl);
  AbstractPipeline* CreatePipeline(const AbstractPipelineConfig& config,
                                                   const void* cache_data = nullptr,
                                                   size_t cache_data_length = 0);

  void ShowImage(const AbstractTexture* source_texture, const struct gfx_rect& source_rc);

  void ScaleTexture(AbstractFramebuffer* dst_framebuffer, const struct gfx_rect& dst_rect,
                    const AbstractTexture* src_texture, const struct gfx_rect& src_rect);

  void SetScissorRect(const struct gfx_rect& rc);

  void ClearRegion(const struct gfx_rect& target_rc, bool colorEnable, bool alphaEnable,
                   bool zEnable, u32 color, u32 z);

  SurfaceInfo GetSurfaceInfo() const;

private:
  // The frame handed to the frontend; grown, never shrunk
  u32* m_picture = nullptr;
  size_t m_picture_capacity = 0;
};

/* Makes this backend the one VideoCommon calls (VideoCommon/GfxBackend.h) */
void InstallGfxOps();

}  // namespace SW
