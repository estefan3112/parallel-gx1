// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/OGL/OGLGfx.h"

#include "Common/GL/GLContext.h"
#include "Common/GL/GLExtensions/GLExtensions.h"
#include "Common/GL/GLUtil.h"
#include "Common/Logging/LogManager.h"

#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLPipeline.h"
#include "VideoBackends/OGL/OGLShader.h"
#include "VideoBackends/OGL/OGLTexture.h"
#include "VideoBackends/OGL/ProgramShaderCache.h"
#include "VideoBackends/OGL/SamplerCache.h"

#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VideoConfig.h"

#include <algorithm>
#include <retro_miscellaneous.h>
#include <string_view>
#include "VideoBackends/OGL/OGLBoundingBox.h"
#include "VideoBackends/OGL/OGLPerfQuery.h"
#include "VideoBackends/OGL/OGLVertexManager.h"
#include "VideoCommon/AbstractFramebuffer.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/AbstractShader.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VideoBackendKind.h"

/* The calls this backend takes from VideoCommon, made the ones in use by InstallGfxOps */
static struct gfx_backend_ops s_gfx_ops;

namespace OGL
{
VideoConfig g_ogl_config;

static void APIENTRY ErrorCallback(GLenum source, GLenum type, GLuint id, GLenum severity,
                                   GLsizei length, const char* message, const void* userParam)
{
  const char* s_source;
  const char* s_type;

  // Performance - DualCore driver performance warning:
  // DualCore application thread syncing with server thread
  if (id == 0x200b0)
    return;

  switch (source)
  {
  case GL_DEBUG_SOURCE_API_ARB:
    s_source = "API";
    break;
  case GL_DEBUG_SOURCE_WINDOW_SYSTEM_ARB:
    s_source = "Window System";
    break;
  case GL_DEBUG_SOURCE_SHADER_COMPILER_ARB:
    s_source = "Shader Compiler";
    break;
  case GL_DEBUG_SOURCE_THIRD_PARTY_ARB:
    s_source = "Third Party";
    break;
  case GL_DEBUG_SOURCE_APPLICATION_ARB:
    s_source = "Application";
    break;
  case GL_DEBUG_SOURCE_OTHER_ARB:
    s_source = "Other";
    break;
  default:
    s_source = "Unknown";
    break;
  }
  switch (type)
  {
  case GL_DEBUG_TYPE_ERROR_ARB:
    s_type = "Error";
    break;
  case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR_ARB:
    s_type = "Deprecated";
    break;
  case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR_ARB:
    s_type = "Undefined";
    break;
  case GL_DEBUG_TYPE_PORTABILITY_ARB:
    s_type = "Portability";
    break;
  case GL_DEBUG_TYPE_PERFORMANCE_ARB:
    s_type = "Performance";
    break;
  case GL_DEBUG_TYPE_OTHER_ARB:
    s_type = "Other";
    break;
  default:
    s_type = "Unknown";
    break;
  }
  switch (severity)
  {
  case GL_DEBUG_SEVERITY_HIGH_ARB:
    ERROR_LOG(HOST_GPU, "id: %x, source: %s, type: %s - %s", id, s_source, s_type, message);
    break;
  case GL_DEBUG_SEVERITY_MEDIUM_ARB:
    WARN_LOG(HOST_GPU, "id: %x, source: %s, type: %s - %s", id, s_source, s_type, message);
    break;
  case GL_DEBUG_SEVERITY_LOW_ARB:
    DEBUG_LOG(HOST_GPU, "id: %x, source: %s, type: %s - %s", id, s_source, s_type, message);
    break;
  case GL_DEBUG_SEVERITY_NOTIFICATION:
    DEBUG_LOG(HOST_GPU, "id: %x, source: %s, type: %s - %s", id, s_source, s_type, message);
    break;
  default:
    ERROR_LOG(HOST_GPU, "id: %x, source: %s, type: %s - %s", id, s_source, s_type, message);
    break;
  }
}

// Two small Fallbacks to avoid GL_ARB_ES2_compatibility
static void APIENTRY DepthRangef(GLfloat neardepth, GLfloat fardepth)
{
  glDepthRange(neardepth, fardepth);
}
static void APIENTRY ClearDepthf(GLfloat depthval)
{
  glClearDepth(depthval);
}

OGLGfx::OGLGfx(const gl_context_t& main_gl_context, float backbuffer_scale)
    : m_main_gl_context(main_gl_context),
      m_current_rasterization_state(RenderState::GetInvalidRasterizationState()),
      m_current_depth_state(RenderState::GetInvalidDepthState()),
      m_current_blend_state(RenderState::GetInvalidBlendingState()),
      m_backbuffer_scale(backbuffer_scale)
{
  g_video_backend_kind = VIDEO_BACKEND_OGL;
  InstallGfxOps();
  // The frontend's framebuffer, which frames are presented into.
  m_system_framebuffer = new OGLFramebuffer(
      nullptr, nullptr, AbstractTextureFormat::RGBA8, AbstractTextureFormat::Undefined,
      std::max(m_main_gl_context.backbuffer_width, 1u),
      std::max(m_main_gl_context.backbuffer_height, 1u), 1, 1, 0);
  m_current_framebuffer = m_system_framebuffer;

  if (!m_main_gl_context.is_gles)
  {
    // OpenGL 3 doesn't provide GLES like float functions for depth.
    // They are in core in OpenGL 4.1, so almost every driver should support them.
    // But for the oldest ones, we provide fallbacks to the old double functions.
    if (!common_gl_extensions_supports("GL_ARB_ES2_compatibility"))
    {
      glDepthRangef = DepthRangef;
      glClearDepthf = ClearDepthf;
    }
  }

  InitDriverInfo();

  // Setup Debug logging
  if (g_ogl_config.bSupportsDebug)
  {
    if (common_gl_extensions_supports("GL_KHR_debug"))
    {
      glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, true);
      glDebugMessageCallback(ErrorCallback, nullptr);
    }
    else
    {
      glDebugMessageControlARB(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, true);
      glDebugMessageCallbackARB(ErrorCallback, nullptr);
    }
    if (common_log_is_enabled(COMMON_LOG_HOST_GPU, COMMON_LOG_LERROR))
    {
      glEnable(GL_DEBUG_OUTPUT);
    }
    else
    {
      glDisable(GL_DEBUG_OUTPUT);
    }
  }

  if (g_backend_info.bSupportsClipControl)
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);

  if (g_backend_info.bSupportsDepthClamp)
  {
    glEnable(GL_CLIP_DISTANCE0);
    glEnable(GL_CLIP_DISTANCE1);
    glEnable(GL_DEPTH_CLAMP);
  }

  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);  // 4-byte pixel alignment

  glGenFramebuffers(1, &m_shared_read_framebuffer);
  glGenFramebuffers(1, &m_shared_draw_framebuffer);

  if (g_backend_info.bSupportsPrimitiveRestart)
    common_gl_enable_primitive_restart(&m_main_gl_context);

  UpdateActiveConfig();
}

OGLGfx::~OGLGfx()
{
  OGLTexture::DestroyUploadBuffer();
  glDeleteFramebuffers(1, &m_shared_draw_framebuffer);
  glDeleteFramebuffers(1, &m_shared_read_framebuffer);
  delete m_system_framebuffer;
}

bool OGLGfx::IsHeadless() const
{
  // it always presents into the frontend's framebuffer
  return false;
}

AbstractTexture* OGLGfx::CreateTexture(const TextureConfig& config,
                                                       std::string_view name)
{
  return new OGLTexture(config, name);
}

AbstractStagingTexture* OGLGfx::CreateStagingTexture(StagingTextureType type,
                                                                     const TextureConfig& config)
{
  return OGLStagingTexture::Create(type, config);
}

AbstractFramebuffer*
OGLGfx::CreateFramebuffer(AbstractTexture* color_attachment, AbstractTexture* depth_attachment)
{
  return OGLFramebuffer::Create(static_cast<OGLTexture*>(color_attachment),
                                static_cast<OGLTexture*>(depth_attachment));
}

AbstractShader*
OGLGfx::CreateShaderFromSource(ShaderStage stage, ShaderCode* source,
                               std::string_view name)
{
  return OGLShader::CreateFromSource(stage, source, name);
}

AbstractShader* OGLGfx::CreateShaderFromBuild(ShaderStage stage, shader_build_fn fn,
                                              const void* arg, std::string_view name)
{
  return OGLShader::CreateFromBuild(stage, fn, arg, name);
}

AbstractShader* OGLGfx::CreateShaderFromBinary(ShaderStage /* stage */,
                                                               const void* /* data */,
                                                               size_t /* length */,
                                                               std::string_view /* name */)
{
  return nullptr;
}

AbstractPipeline* OGLGfx::CreatePipeline(const AbstractPipelineConfig& config,
                                                         const void* cache_data,
                                                         size_t cache_data_length)
{
  return OGLPipeline::Create(config, cache_data, cache_data_length);
}

void OGLGfx::SetScissorRect(const MathUtil::Rectangle<int>& rc)
{
  glScissor(rc.left, rc.top, rc.GetWidth(), rc.GetHeight());
}

void OGLGfx::SetViewport(float x, float y, float width, float height, float near_depth,
                         float far_depth)
{
  if (g_ogl_config.bSupportViewportFloat)
  {
    glViewportIndexedf(0, x, y, width, height);
  }
  else
  {
    auto iceilf = [](float f) { return static_cast<GLint>(std::ceil(f)); };
    glViewport(iceilf(x), iceilf(y), iceilf(width), iceilf(height));
  }

  glDepthRangef(near_depth, far_depth);
}

void OGLGfx::Draw(u32 base_vertex, u32 num_vertices)
{
  glDrawArrays(static_cast<const OGLPipeline*>(m_current_pipeline)->GetGLPrimitive(), base_vertex,
               num_vertices);
}

void OGLGfx::DrawIndexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
  if (g_ogl_config.bSupportsGLBaseVertex)
  {
    glDrawElementsBaseVertex(static_cast<const OGLPipeline*>(m_current_pipeline)->GetGLPrimitive(),
                             num_indices, GL_UNSIGNED_SHORT,
                             static_cast<u16*>(nullptr) + base_index, base_vertex);
  }
  else
  {
    glDrawElements(static_cast<const OGLPipeline*>(m_current_pipeline)->GetGLPrimitive(),
                   num_indices, GL_UNSIGNED_SHORT, static_cast<u16*>(nullptr) + base_index);
  }
}

void OGLGfx::DispatchComputeShader(const AbstractShader* shader, u32 groupsize_x, u32 groupsize_y,
                                   u32 groupsize_z, u32 groups_x, u32 groups_y, u32 groups_z)
{
  glUseProgram(static_cast<const OGLShader*>(shader)->GetGLComputeProgramID());
  glDispatchCompute(groups_x, groups_y, groups_z);

  // We messed up the program binding, so restore it.
  ProgramShaderCache::InvalidateLastProgram();
  if (m_current_pipeline)
    static_cast<const OGLPipeline*>(m_current_pipeline)->GetProgram()->shader.Bind();

  // Barrier to texture can be used for reads.
  if (std::ranges::any_of(m_bound_image_textures,
                          [](const auto* image) { return image != nullptr; }))
  {
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
  }
}

void OGLGfx::SelectLeftBuffer()
{
  glDrawBuffer(GL_BACK_LEFT);
}

void OGLGfx::SelectRightBuffer()
{
  glDrawBuffer(GL_BACK_RIGHT);
}

void OGLGfx::SelectMainBuffer()
{
  glDrawBuffer(GL_BACK);
}

void OGLGfx::SetFramebuffer(AbstractFramebuffer* framebuffer)
{
  if (m_current_framebuffer == framebuffer)
    return;

  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<OGLFramebuffer*>(framebuffer)->GetFBO());
  m_current_framebuffer = framebuffer;
}

void OGLGfx::SetAndDiscardFramebuffer(AbstractFramebuffer* framebuffer)
{
  // EXT_discard_framebuffer could be used here to save bandwidth on tilers.
  SetFramebuffer(framebuffer);
}

void OGLGfx::SetAndClearFramebuffer(AbstractFramebuffer* framebuffer, const ClearColor& color_value,
                                    float depth_value)
{
  SetFramebuffer(framebuffer);

  glDisable(GL_SCISSOR_TEST);
  GLbitfield clear_mask = 0;
  if (framebuffer->HasColorBuffer())
  {
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(color_value[0], color_value[1], color_value[2], color_value[3]);
    clear_mask |= GL_COLOR_BUFFER_BIT;
  }
  if (framebuffer->HasDepthBuffer())
  {
    glDepthMask(GL_TRUE);
    glClearDepthf(depth_value);
    clear_mask |= GL_DEPTH_BUFFER_BIT;
  }
  glClear(clear_mask);
  glEnable(GL_SCISSOR_TEST);

  // Restore color/depth mask.
  if (framebuffer->HasColorBuffer())
  {
    glColorMask(m_current_blend_state.color_update, m_current_blend_state.color_update,
                m_current_blend_state.color_update, m_current_blend_state.alpha_update);
  }
  if (framebuffer->HasDepthBuffer())
    glDepthMask(m_current_depth_state.update_enable);
}

void OGLGfx::ClearRegion(const MathUtil::Rectangle<int>& target_rc, bool colorEnable,
                         bool alphaEnable, bool zEnable, u32 color, u32 z)
{
  u32 clear_mask = 0;
  if (colorEnable || alphaEnable)
  {
    glColorMask(colorEnable, colorEnable, colorEnable, alphaEnable);
    glClearColor(float((color >> 16) & 0xFF) / 255.0f, float((color >> 8) & 0xFF) / 255.0f,
                 float((color >> 0) & 0xFF) / 255.0f, float((color >> 24) & 0xFF) / 255.0f);
    clear_mask = GL_COLOR_BUFFER_BIT;
  }
  if (zEnable)
  {
    glDepthMask(zEnable ? GL_TRUE : GL_FALSE);
    glClearDepthf(float(z & 0xFFFFFF) / 16777216.0f);
    clear_mask |= GL_DEPTH_BUFFER_BIT;
  }

  // Update rect for clearing the picture
  // glColorMask/glDepthMask/glScissor affect glClear (glViewport does not)
  g_gfx->SetScissorRect(target_rc);

  glClear(clear_mask);

  // Restore color/depth mask.
  if (colorEnable || alphaEnable)
  {
    glColorMask(m_current_blend_state.color_update, m_current_blend_state.color_update,
                m_current_blend_state.color_update, m_current_blend_state.alpha_update);
  }
  if (zEnable)
    glDepthMask(m_current_depth_state.update_enable);
}

bool OGLGfx::BindBackbuffer(const ClearColor& clear_color)
{
  SetAndClearFramebuffer(m_system_framebuffer, clear_color);
  return true;
}

void OGLGfx::PresentBackbuffer()
{
  if (g_ogl_config.bSupportsDebug)
  {
    if (common_log_is_enabled(COMMON_LOG_HOST_GPU, COMMON_LOG_LERROR))
    {
      glEnable(GL_DEBUG_OUTPUT);
    }
    else
    {
      glDisable(GL_DEBUG_OUTPUT);
    }
  }

  // Swap the back and front buffers, presenting the image.
  common_gl_context_swap(&m_main_gl_context);
}

void OGLGfx::OnConfigChanged(u32 bits)
{
  BaseOnConfigChanged(bits);

  if (bits & CONFIG_CHANGE_BIT_ANISOTROPY)
    g_sampler_cache->Clear();
}

void OGLGfx::Flush()
{
  // ensure all commands are sent to the GPU.
  // Otherwise the driver could batch several frames together.
  glFlush();
}

void OGLGfx::WaitForGPUIdle()
{
  glFinish();
}

void OGLGfx::BeginUtilityDrawing()
{
  BaseBeginUtilityDrawing();
  if (g_backend_info.bSupportsDepthClamp)
  {
    glDisable(GL_CLIP_DISTANCE0);
    glDisable(GL_CLIP_DISTANCE1);
  }
}

void OGLGfx::EndUtilityDrawing()
{
  BaseEndUtilityDrawing();
  if (g_backend_info.bSupportsDepthClamp)
  {
    glEnable(GL_CLIP_DISTANCE0);
    glEnable(GL_CLIP_DISTANCE1);
  }
}

void OGLGfx::ApplyRasterizationState(const RasterizationState state)
{
  if (m_current_rasterization_state == state)
    return;

  // none, ccw, cw, ccw
  if (state.cull_mode != CullMode::None)
  {
    // TODO: GX_CULL_ALL not supported, yet!
    glEnable(GL_CULL_FACE);
    glFrontFace(state.cull_mode == CullMode::Front ? GL_CCW : GL_CW);
  }
  else
  {
    glDisable(GL_CULL_FACE);
  }

  m_current_rasterization_state = state;
}

void OGLGfx::ApplyDepthState(const DepthState state)
{
  if (m_current_depth_state == state)
    return;

  const GLenum glCmpFuncs[8] = {GL_NEVER,   GL_LESS,     GL_EQUAL,  GL_LEQUAL,
                                GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};

  if (state.test_enable)
  {
    glEnable(GL_DEPTH_TEST);
    glDepthMask(state.update_enable ? GL_TRUE : GL_FALSE);
    glDepthFunc(glCmpFuncs[u32(state.func.Value())]);
  }
  else
  {
    // if the test is disabled write is disabled too
    // TODO: When PE performance metrics are being emulated via occlusion queries, we should
    // (probably?) enable depth test with depth function ALWAYS here
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
  }

  m_current_depth_state = state;
}

void OGLGfx::ApplyBlendingState(const BlendingState state)
{
  if (m_current_blend_state == state)
    return;

  bool useDualSource = state.use_dual_src;

  const GLenum src_factors[8] = {GL_ZERO,
                                 GL_ONE,
                                 GL_DST_COLOR,
                                 GL_ONE_MINUS_DST_COLOR,
                                 useDualSource ? GL_SRC1_ALPHA : (GLenum)GL_SRC_ALPHA,
                                 useDualSource ? GL_ONE_MINUS_SRC1_ALPHA :
                                                 (GLenum)GL_ONE_MINUS_SRC_ALPHA,
                                 GL_DST_ALPHA,
                                 GL_ONE_MINUS_DST_ALPHA};
  const GLenum dst_factors[8] = {GL_ZERO,
                                 GL_ONE,
                                 GL_SRC_COLOR,
                                 GL_ONE_MINUS_SRC_COLOR,
                                 useDualSource ? GL_SRC1_ALPHA : (GLenum)GL_SRC_ALPHA,
                                 useDualSource ? GL_ONE_MINUS_SRC1_ALPHA :
                                                 (GLenum)GL_ONE_MINUS_SRC_ALPHA,
                                 GL_DST_ALPHA,
                                 GL_ONE_MINUS_DST_ALPHA};

  if (state.blend_enable)
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);

  // Always call glBlendEquationSeparate and glBlendFuncSeparate, even when
  // GL_BLEND is disabled, as a workaround for some bugs (possibly graphics
  // driver issues?). See https://bugs.dolphin-emu.org/issues/10120 : "Sonic
  // Adventure 2 Battle: graphics crash when loading first Dark level"
  GLenum equation = state.subtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
  GLenum equationAlpha = state.subtract_alpha ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD;
  glBlendEquationSeparate(equation, equationAlpha);
  glBlendFuncSeparate(src_factors[u32(state.src_factor.Value())],
                      dst_factors[u32(state.dst_factor.Value())],
                      src_factors[u32(state.src_factor_alpha.Value())],
                      dst_factors[u32(state.dst_factor_alpha.Value())]);

  const GLenum logic_op_codes[16] = {
      GL_CLEAR,         GL_AND,         GL_AND_REVERSE, GL_COPY,  GL_AND_INVERTED, GL_NOOP,
      GL_XOR,           GL_OR,          GL_NOR,         GL_EQUIV, GL_INVERT,       GL_OR_REVERSE,
      GL_COPY_INVERTED, GL_OR_INVERTED, GL_NAND,        GL_SET};

  // Logic ops aren't available in GLES3
  if (!IsGLES())
  {
    if (state.logic_op_enable)
    {
      glEnable(GL_COLOR_LOGIC_OP);
      glLogicOp(logic_op_codes[u32(state.logic_mode.Value())]);
    }
    else
    {
      glDisable(GL_COLOR_LOGIC_OP);
    }
  }

  glColorMask(state.color_update, state.color_update, state.color_update, state.alpha_update);
  m_current_blend_state = state;
}

void OGLGfx::SetPipeline(const AbstractPipeline* pipeline)
{
  if (m_current_pipeline == pipeline)
    return;

  if (pipeline)
  {
    ApplyRasterizationState(static_cast<const OGLPipeline*>(pipeline)->GetRasterizationState());
    ApplyDepthState(static_cast<const OGLPipeline*>(pipeline)->GetDepthState());
    ApplyBlendingState(static_cast<const OGLPipeline*>(pipeline)->GetBlendingState());
    ProgramShaderCache::BindVertexFormat(
        static_cast<const OGLPipeline*>(pipeline)->GetVertexFormat());
    /* a program still linking is waited for here, the first time it is drawn with */
    PipelineProgram* program = const_cast<PipelineProgram*>(
        static_cast<const OGLPipeline*>(pipeline)->GetProgram());
    ProgramShaderCache::FinishLink(program, true);
    program->shader.Bind();
  }
  else
  {
    ProgramShaderCache::InvalidateLastProgram();
    glUseProgram(0);
  }
  m_current_pipeline = pipeline;
}

void OGLGfx::SetTexture(u32 index, const AbstractTexture* texture)
{
  const OGLTexture* gl_texture = static_cast<const OGLTexture*>(texture);
  if (m_bound_textures[index] == gl_texture)
    return;

  glActiveTexture(GL_TEXTURE0 + index);
  if (gl_texture)
    glBindTexture(gl_texture->GetGLTarget(), gl_texture->GetGLTextureId());
  else
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
  m_bound_textures[index] = gl_texture;
}

void OGLGfx::SetSamplerState(u32 index, const SamplerState& state)
{
  g_sampler_cache->SetSamplerState(index, state);
}

void OGLGfx::SetComputeImageTexture(u32 index, AbstractTexture* texture, bool read, bool write)
{
  if (m_bound_image_textures[index] == texture)
    return;

  if (texture)
  {
    const GLenum access = read ? (write ? GL_READ_WRITE : GL_READ_ONLY) : GL_WRITE_ONLY;
    glBindImageTexture(index, static_cast<OGLTexture*>(texture)->GetGLTextureId(), 0, GL_TRUE, 0,
                       access, static_cast<OGLTexture*>(texture)->GetGLFormatForImageTexture());
  }
  else
  {
    glBindImageTexture(index, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
  }

  m_bound_image_textures[index] = texture;
}

void OGLGfx::UnbindTexture(const AbstractTexture* texture)
{
  for (size_t i = 0; i < ARRAY_SIZE(m_bound_textures); i++)
  {
    if (m_bound_textures[i] != texture)
      continue;

    glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + i));
    glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    m_bound_textures[i] = nullptr;
  }

  for (size_t i = 0; i < ARRAY_SIZE(m_bound_image_textures); i++)
  {
    if (m_bound_image_textures[i] != texture)
      continue;

    glBindImageTexture(static_cast<GLuint>(i), 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
    m_bound_image_textures[i] = nullptr;
  }
}

bool OGLGfx::IsGLES() const
{
  return m_main_gl_context.is_gles;
}

void OGLGfx::BindSharedReadFramebuffer()
{
  glBindFramebuffer(GL_READ_FRAMEBUFFER, m_shared_read_framebuffer);
}

void OGLGfx::BindSharedDrawFramebuffer()
{
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_shared_draw_framebuffer);
}

void OGLGfx::RestoreFramebufferBinding()
{
  glBindFramebuffer(
      GL_FRAMEBUFFER,
      m_current_framebuffer ? static_cast<OGLFramebuffer*>(m_current_framebuffer)->GetFBO() : 0);
}

SurfaceInfo OGLGfx::GetSurfaceInfo() const
{
  return {std::max(m_main_gl_context.backbuffer_width, 1u),
          std::max(m_main_gl_context.backbuffer_height, 1u), m_backbuffer_scale,
          AbstractTextureFormat::RGBA8};
}

}  // namespace OGL

/* The backend interface's calls into this backend (VideoCommon/GfxBackend.h) */
extern "C" {
static void ogl_set_pipeline(struct gfx_device* self, const struct gfx_pipeline* pipeline)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetPipeline(reinterpret_cast<const AbstractPipeline*>(pipeline));
}

static void ogl_set_texture(struct gfx_device* self, uint32_t index,
                            const struct gfx_texture* texture)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetTexture(index, reinterpret_cast<const AbstractTexture*>(texture));
}

static void ogl_set_sampler_state(struct gfx_device* self, uint32_t index,
                                  const struct gfx_sampler_state* state)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetSamplerState(index, *reinterpret_cast<const SamplerState*>(state));
}

static void ogl_upload_uniforms(struct gfx_vertex_manager* self)
{
  static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))->UploadUniforms();
}

static void ogl_commit_buffer(struct gfx_vertex_manager* self, uint32_t num_vertices,
                              uint32_t vertex_stride, uint32_t num_indices,
                              uint32_t* out_base_vertex, uint32_t* out_base_index)
{
  static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->CommitBuffer(num_vertices, vertex_stride, num_indices, out_base_vertex, out_base_index);
}

static void ogl_draw_indexed(struct gfx_device* self, uint32_t base_index, uint32_t num_indices,
                             uint32_t base_vertex)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DrawIndexed(base_index, num_indices, base_vertex);
}

static void ogl_draw(struct gfx_device* self, uint32_t base_vertex, uint32_t num_vertices)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->Draw(base_vertex, num_vertices);
}

static void ogl_reset_buffer(struct gfx_vertex_manager* self, uint32_t vertex_stride)
{
  static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->ResetBuffer(vertex_stride);
}

static void ogl_enable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->EnableQuery(static_cast<PerfQueryGroup>(group));
}

static void ogl_disable_query(struct gfx_perf_query* self, uint32_t group)
{
  static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->DisableQuery(static_cast<PerfQueryGroup>(group));
}

static void ogl_set_viewport(struct gfx_device* self, float x, float y, float width, float height,
                             float near_depth, float far_depth)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetViewport(x, y, width, height, near_depth, far_depth);
}

static void ogl_set_scissor_rect(struct gfx_device* self, const struct gfx_rect* rect)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetScissorRect(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect));
}

static void ogl_set_compute_image_texture(struct gfx_device* self, uint32_t index,
                                          struct gfx_texture* texture, bool read, bool write)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetComputeImageTexture(index, reinterpret_cast<AbstractTexture*>(texture), read, write);
}

static void ogl_unbind_texture(struct gfx_device* self, const struct gfx_texture* texture)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->UnbindTexture(reinterpret_cast<const AbstractTexture*>(texture));
}

static void ogl_set_framebuffer(struct gfx_device* self, struct gfx_framebuffer* framebuffer)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void ogl_set_and_discard_framebuffer(struct gfx_device* self,
                                            struct gfx_framebuffer* framebuffer)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndDiscardFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void ogl_set_and_clear_framebuffer(struct gfx_device* self,
                                          struct gfx_framebuffer* framebuffer, const float* color,
                                          float depth)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->SetAndClearFramebuffer(reinterpret_cast<AbstractFramebuffer*>(framebuffer),
                               *reinterpret_cast<const ClearColor*>(color), depth);
}

static void ogl_clear_region(struct gfx_device* self, const struct gfx_rect* rect,
                             bool color_enable, bool alpha_enable, bool z_enable, uint32_t color,
                             uint32_t z)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->ClearRegion(*reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), color_enable,
                    alpha_enable, z_enable, color, z);
}

static void ogl_dispatch_compute_shader(struct gfx_device* self, const struct gfx_shader* shader,
                                        uint32_t groupsize_x, uint32_t groupsize_y,
                                        uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y,
                                        uint32_t groups_z)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->DispatchComputeShader(reinterpret_cast<const AbstractShader*>(shader), groupsize_x,
                              groupsize_y, groupsize_z, groups_x, groups_y, groups_z);
}

static void ogl_begin_utility_drawing(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->BeginUtilityDrawing();
}

static void ogl_end_utility_drawing(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->EndUtilityDrawing();
}

static void ogl_upload_utility_uniforms(struct gfx_vertex_manager* self, const void* uniforms,
                                        uint32_t uniforms_size)
{
  static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadUtilityUniforms(uniforms, uniforms_size);
}

static bool ogl_upload_texel_buffer(struct gfx_vertex_manager* self, const void* data,
                                    uint32_t data_size, uint32_t format, uint32_t* out_offset)
{
  return static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset);
}

static bool ogl_upload_texel_buffer_palette(struct gfx_vertex_manager* self, const void* data,
                                            uint32_t data_size, uint32_t format,
                                            uint32_t* out_offset, const void* palette_data,
                                            uint32_t palette_size, uint32_t palette_format,
                                            uint32_t* out_palette_offset)
{
  return static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))
      ->UploadTexelBuffer(data, data_size, static_cast<TexelBufferFormat>(format), out_offset,
                          palette_data, palette_size,
                          static_cast<TexelBufferFormat>(palette_format), out_palette_offset);
}

static bool ogl_bind_backbuffer(struct gfx_device* self, const float* clear_color)
{
  return static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
      ->BindBackbuffer(*reinterpret_cast<const ClearColor*>(clear_color));
}

static void ogl_present_backbuffer(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->PresentBackbuffer();
}

static void ogl_flush(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->Flush();
}

static void ogl_wait_for_gpu_idle(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->WaitForGPUIdle();
}

static void ogl_select_left_buffer(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->SelectLeftBuffer();
}

static void ogl_select_right_buffer(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->SelectRightBuffer();
}

static void ogl_select_main_buffer(struct gfx_device* self)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->SelectMainBuffer();
}

static struct gfx_surface_info ogl_get_surface_info(const struct gfx_device* self)
{
  return GfxSurfaceInfo(static_cast<const OGL::OGLGfx*>(reinterpret_cast<const AbstractGfx*>(self))
                            ->GetSurfaceInfo());
}

static void ogl_on_config_changed(struct gfx_device* self, uint32_t changed_bits)
{
  static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))->OnConfigChanged(changed_bits);
}

static bool ogl_is_headless(const struct gfx_device* self)
{
  return static_cast<const OGL::OGLGfx*>(reinterpret_cast<const AbstractGfx*>(self))->IsHeadless();
}

static bool ogl_compiles_shaders_on_its_own_threads(const struct gfx_device* self)
{
  return OGL::g_ogl_config.bSupportsParallelShaderCompile;
}

static struct gfx_texture* ogl_create_texture(struct gfx_device* self,
                                              const struct gfx_texture_config* config,
                                              const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_texture*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateTexture(*reinterpret_cast<const TextureConfig*>(config),
                          std::string_view(name, name_len)));
}

static struct gfx_staging_texture*
ogl_create_staging_texture(struct gfx_device* self, uint32_t type,
                           const struct gfx_texture_config* config)
{
  return reinterpret_cast<struct gfx_staging_texture*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateStagingTexture(static_cast<StagingTextureType>(type),
                                 *reinterpret_cast<const TextureConfig*>(config)));
}

static struct gfx_framebuffer* ogl_create_framebuffer(struct gfx_device* self,
                                                      struct gfx_texture* color_attachment,
                                                      struct gfx_texture* depth_attachment)
{
  return reinterpret_cast<struct gfx_framebuffer*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateFramebuffer(reinterpret_cast<AbstractTexture*>(color_attachment),
                              reinterpret_cast<AbstractTexture*>(depth_attachment)));
}

static struct gfx_shader* ogl_create_shader_from_source(struct gfx_device* self, uint32_t stage,
                                                        struct shader_code* source,
                                                        const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromSource(static_cast<ShaderStage>(stage),
                                   reinterpret_cast<ShaderCode*>(source),
                                   std::string_view(name, name_len)));
}

static struct gfx_shader* ogl_create_shader_from_build(struct gfx_device* self, uint32_t stage,
                                                       shader_build_fn fn, const void* arg,
                                                       const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBuild(static_cast<ShaderStage>(stage), fn, arg,
                                  std::string_view(name, name_len)));
}

static struct gfx_shader* ogl_create_shader_from_binary(struct gfx_device* self, uint32_t stage,
                                                        const void* data, size_t length,
                                                        const char* name, size_t name_len)
{
  return reinterpret_cast<struct gfx_shader*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateShaderFromBinary(static_cast<ShaderStage>(stage), data, length,
                                   std::string_view(name, name_len)));
}

static struct gfx_vertex_format* ogl_create_vertex_format(struct gfx_device* self,
                                                          const struct gfx_vertex_decl* decl)
{
  return reinterpret_cast<struct gfx_vertex_format*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreateNativeVertexFormat(*reinterpret_cast<const PortableVertexDeclaration*>(decl)));
}

static struct gfx_pipeline* ogl_create_pipeline(struct gfx_device* self,
                                                const struct gfx_pipeline_config* config,
                                                const void* cache_data, size_t cache_data_length)
{
  return reinterpret_cast<struct gfx_pipeline*>(
      static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self))
          ->CreatePipeline(*reinterpret_cast<const AbstractPipelineConfig*>(config), cache_data,
                           cache_data_length));
}

static void ogl_texture_delete(struct gfx_texture* texture)
{
  delete static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture));
}

static void ogl_texture_copy_rectangle(struct gfx_texture* texture, const struct gfx_texture* src,
                                       const struct gfx_rect* src_rect, uint32_t src_layer,
                                       uint32_t src_level, const struct gfx_rect* dst_rect,
                                       uint32_t dst_layer, uint32_t dst_level)
{
  static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->CopyRectangleFromTexture(
          reinterpret_cast<const AbstractTexture*>(src),
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer, src_level,
          *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer, dst_level);
}

static void ogl_texture_resolve(struct gfx_texture* texture, const struct gfx_texture* src,
                                const struct gfx_rect* rect, uint32_t layer, uint32_t level)
{
  static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->ResolveFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                           *reinterpret_cast<const MathUtil::Rectangle<int>*>(rect), layer, level);
}

static void ogl_texture_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                             uint32_t height, uint32_t row_length, const uint8_t* buffer,
                             size_t buffer_size, uint32_t layer)
{
  static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->Load(level, width, height, row_length, buffer, buffer_size, layer);
}

static uint8_t* ogl_texture_lend_load(struct gfx_texture* texture, uint32_t level, uint32_t width,
                                      uint32_t height, uint32_t row_length, size_t size,
                                      uint32_t layer)
{
  return static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture))
      ->LendLoad(level, width, height, row_length, size, layer);
}

static void ogl_texture_commit_load(struct gfx_texture* texture)
{
  static_cast<OGL::OGLTexture*>(reinterpret_cast<AbstractTexture*>(texture))->CommitLoad();
}

static void ogl_staging_delete(struct gfx_staging_texture* staging)
{
  delete static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging));
}

static void ogl_staging_copy_from_texture(struct gfx_staging_texture* staging,
                                          const struct gfx_texture* src,
                                          const struct gfx_rect* src_rect, uint32_t src_layer,
                                          uint32_t src_level, const struct gfx_rect* dst_rect)
{
  static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyFromTexture(reinterpret_cast<const AbstractTexture*>(src),
                        *reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect), src_layer,
                        src_level, *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect));
}

static void ogl_staging_copy_to_texture(struct gfx_staging_texture* staging,
                                        const struct gfx_rect* src_rect, struct gfx_texture* dst,
                                        const struct gfx_rect* dst_rect, uint32_t dst_layer,
                                        uint32_t dst_level)
{
  static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->CopyToTexture(*reinterpret_cast<const MathUtil::Rectangle<int>*>(src_rect),
                      reinterpret_cast<AbstractTexture*>(dst),
                      *reinterpret_cast<const MathUtil::Rectangle<int>*>(dst_rect), dst_layer,
                      dst_level);
}

static bool ogl_staging_map(struct gfx_staging_texture* staging)
{
  return static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))
      ->Map();
}

static void ogl_staging_unmap(struct gfx_staging_texture* staging)
{
  static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Unmap();
}

static void ogl_staging_flush(struct gfx_staging_texture* staging)
{
  static_cast<OGL::OGLStagingTexture*>(reinterpret_cast<AbstractStagingTexture*>(staging))->Flush();
}

static void ogl_framebuffer_delete(struct gfx_framebuffer* framebuffer)
{
  delete static_cast<OGL::OGLFramebuffer*>(reinterpret_cast<AbstractFramebuffer*>(framebuffer));
}

static void ogl_shader_delete(struct gfx_shader* shader)
{
  delete static_cast<OGL::OGLShader*>(reinterpret_cast<AbstractShader*>(shader));
}

static void ogl_pipeline_delete(struct gfx_pipeline* pipeline)
{
  delete static_cast<OGL::OGLPipeline*>(reinterpret_cast<AbstractPipeline*>(pipeline));
}

static size_t ogl_pipeline_write_cache_data(const struct gfx_pipeline* pipeline,
                                            gfx_cache_reserve_fn reserve, void* ctx)
{
  return static_cast<const OGL::OGLPipeline*>(reinterpret_cast<const AbstractPipeline*>(pipeline))
      ->WriteCacheData(reserve, ctx);
}

static bool ogl_pipeline_is_ready(const struct gfx_pipeline* pipeline)
{
  return static_cast<const OGL::OGLPipeline*>(reinterpret_cast<const AbstractPipeline*>(pipeline))
      ->IsReady();
}

static bool ogl_pipeline_is_building(const struct gfx_pipeline* pipeline)
{
  return static_cast<const OGL::OGLPipeline*>(reinterpret_cast<const AbstractPipeline*>(pipeline))
      ->IsBuilding();
}

static void ogl_vertex_format_delete(struct gfx_vertex_format* format)
{
  delete static_cast<OGL::GLVertexFormat*>(reinterpret_cast<NativeVertexFormat*>(format));
}

static void ogl_device_delete(struct gfx_device* self)
{
  delete static_cast<OGL::OGLGfx*>(reinterpret_cast<AbstractGfx*>(self));
}

static void ogl_vertex_manager_delete(struct gfx_vertex_manager* self)
{
  delete static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self));
}

static bool ogl_vertex_manager_initialize(struct gfx_vertex_manager* self)
{
  return static_cast<OGL::VertexManager*>(reinterpret_cast<VertexManagerBase*>(self))->Initialize();
}

static void ogl_bounding_box_delete(struct gfx_bounding_box* self)
{
  delete static_cast<OGL::OGLBoundingBox*>(reinterpret_cast<BoundingBox*>(self));
}

static bool ogl_bounding_box_initialize(struct gfx_bounding_box* self)
{
  return static_cast<OGL::OGLBoundingBox*>(reinterpret_cast<BoundingBox*>(self))->Initialize();
}

static void ogl_bounding_box_read(struct gfx_bounding_box* self, uint32_t index, uint32_t length,
                                  int32_t* values)
{
  static_cast<OGL::OGLBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Read(index, length, values);
}

static void ogl_bounding_box_write(struct gfx_bounding_box* self, uint32_t index,
                                   const int32_t* values, uint32_t length)
{
  static_cast<OGL::OGLBoundingBox*>(reinterpret_cast<BoundingBox*>(self))
      ->Write(index, values, length);
}

static void ogl_perf_query_delete(struct gfx_perf_query* self)
{
  delete static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self));
}

static void ogl_reset_query(struct gfx_perf_query* self)
{
  static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->ResetQuery();
}

static uint32_t ogl_get_query_result(struct gfx_perf_query* self, uint32_t type)
{
  return static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))
      ->GetQueryResult(static_cast<PerfQueryType>(type));
}

static void ogl_flush_results(struct gfx_perf_query* self)
{
  static_cast<OGL::PerfQuery*>(reinterpret_cast<PerfQueryBase*>(self))->FlushResults();
}

static bool ogl_is_flushed(const struct gfx_perf_query* self)
{
  return static_cast<const OGL::PerfQuery*>(reinterpret_cast<const PerfQueryBase*>(self))
      ->IsFlushed();
}
}

/* Makes this backend the one VideoCommon calls */
void OGL::InstallGfxOps()
{
  struct gfx_backend_ops ops = gfx_default_ops;
  ops.set_pipeline = ogl_set_pipeline;
  ops.set_texture = ogl_set_texture;
  ops.set_sampler_state = ogl_set_sampler_state;
  ops.upload_uniforms = ogl_upload_uniforms;
  ops.commit_buffer = ogl_commit_buffer;
  ops.draw_indexed = ogl_draw_indexed;
  ops.draw = ogl_draw;
  ops.reset_buffer = ogl_reset_buffer;
  ops.enable_query = ogl_enable_query;
  ops.disable_query = ogl_disable_query;
  ops.set_viewport = ogl_set_viewport;
  ops.set_scissor_rect = ogl_set_scissor_rect;
  ops.set_compute_image_texture = ogl_set_compute_image_texture;
  ops.unbind_texture = ogl_unbind_texture;
  ops.set_framebuffer = ogl_set_framebuffer;
  ops.set_and_discard_framebuffer = ogl_set_and_discard_framebuffer;
  ops.set_and_clear_framebuffer = ogl_set_and_clear_framebuffer;
  ops.clear_region = ogl_clear_region;
  ops.dispatch_compute_shader = ogl_dispatch_compute_shader;
  ops.begin_utility_drawing = ogl_begin_utility_drawing;
  ops.end_utility_drawing = ogl_end_utility_drawing;
  ops.upload_utility_uniforms = ogl_upload_utility_uniforms;
  ops.upload_texel_buffer = ogl_upload_texel_buffer;
  ops.upload_texel_buffer_palette = ogl_upload_texel_buffer_palette;
  ops.bind_backbuffer = ogl_bind_backbuffer;
  ops.present_backbuffer = ogl_present_backbuffer;
  ops.flush = ogl_flush;
  ops.wait_for_gpu_idle = ogl_wait_for_gpu_idle;
  ops.select_left_buffer = ogl_select_left_buffer;
  ops.select_right_buffer = ogl_select_right_buffer;
  ops.select_main_buffer = ogl_select_main_buffer;
  ops.get_surface_info = ogl_get_surface_info;
  ops.on_config_changed = ogl_on_config_changed;
  ops.is_headless = ogl_is_headless;
  ops.compiles_shaders_on_its_own_threads = ogl_compiles_shaders_on_its_own_threads;
  ops.create_texture = ogl_create_texture;
  ops.create_staging_texture = ogl_create_staging_texture;
  ops.create_framebuffer = ogl_create_framebuffer;
  ops.create_shader_from_source = ogl_create_shader_from_source;
  ops.create_shader_from_build = ogl_create_shader_from_build;
  ops.create_shader_from_binary = ogl_create_shader_from_binary;
  ops.create_vertex_format = ogl_create_vertex_format;
  ops.create_pipeline = ogl_create_pipeline;
  ops.texture_delete = ogl_texture_delete;
  ops.texture_copy_rectangle = ogl_texture_copy_rectangle;
  ops.texture_resolve = ogl_texture_resolve;
  ops.texture_load = ogl_texture_load;
  ops.texture_lend_load = ogl_texture_lend_load;
  ops.texture_commit_load = ogl_texture_commit_load;
  ops.staging_delete = ogl_staging_delete;
  ops.staging_copy_from_texture = ogl_staging_copy_from_texture;
  ops.staging_copy_to_texture = ogl_staging_copy_to_texture;
  ops.staging_map = ogl_staging_map;
  ops.staging_unmap = ogl_staging_unmap;
  ops.staging_flush = ogl_staging_flush;
  ops.framebuffer_delete = ogl_framebuffer_delete;
  ops.shader_delete = ogl_shader_delete;
  ops.pipeline_delete = ogl_pipeline_delete;
  ops.pipeline_write_cache_data = ogl_pipeline_write_cache_data;
  ops.pipeline_is_ready = ogl_pipeline_is_ready;
  ops.pipeline_is_building = ogl_pipeline_is_building;
  ops.vertex_format_delete = ogl_vertex_format_delete;
  ops.device_delete = ogl_device_delete;
  ops.vertex_manager_delete = ogl_vertex_manager_delete;
  ops.vertex_manager_initialize = ogl_vertex_manager_initialize;
  ops.bounding_box_delete = ogl_bounding_box_delete;
  ops.bounding_box_initialize = ogl_bounding_box_initialize;
  ops.bounding_box_read = ogl_bounding_box_read;
  ops.bounding_box_write = ogl_bounding_box_write;
  ops.perf_query_delete = ogl_perf_query_delete;
  ops.reset_query = ogl_reset_query;
  ops.get_query_result = ogl_get_query_result;
  ops.flush_results = ogl_flush_results;
  ops.is_flushed = ogl_is_flushed;
  s_gfx_ops = ops;
  g_gfx_ops = &s_gfx_ops;
}
