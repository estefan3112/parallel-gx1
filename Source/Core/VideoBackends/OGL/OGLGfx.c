/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/OGL/OGLGfx.h"

#include "Common/Align.h"
#include "Common/GL/GLUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/Logging/LogManager.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLPipeline.h"
#include "VideoBackends/OGL/OGLQueries.h"
#include "VideoBackends/OGL/OGLShader.h"
#include "VideoBackends/OGL/OGLStreamBuffer.h"
#include "VideoBackends/OGL/OGLTexture.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfigC.h"

/* MAX_PIXEL_SHADER_SAMPLERS and MAX_COMPUTE_SHADER_SAMPLERS (VideoCommon/Constants.h) */
#define NUM_PIXEL_SAMPLERS 8
#define NUM_COMPUTE_SAMPLERS 2

/* TexelBufferFormat: R8, R16, RGBA8, R32G32 */
#define NUM_TEXEL_FORMATS 4
#define TEXEL_SIZE(format) (1u << (format))

/* The render states no draw has: the first of each is set whichever it is */
#define STATE_INVALID 0xFFFFFFFFu

struct cached_sampler
{
   uint64_t key; /* the state's two words */
   GLuint sampler;
};

struct active_sampler
{
   struct gfx_sampler_state state;
   GLuint sampler;
};

static struct gfx_backend_ops s_ops;

static struct
{
   struct gfx_links links;
   struct gfx_framebuffer **framebuffer; /* VideoCommon's slots */
   const struct gfx_pipeline **pipeline;
   gl_context_t context;
   /* the frontend's framebuffer, which frames are presented into */
   ogl_framebuffer_t system_framebuffer;
   const struct gfx_texture *textures[NUM_PIXEL_SAMPLERS];
   const struct gfx_texture *image_textures[NUM_COMPUTE_SAMPLERS];
   uint32_t rasterization;
   uint32_t depth;
   uint32_t blending;
   GLuint shared_read_framebuffer;
   GLuint shared_draw_framebuffer;
   GLuint bound_framebuffer; /* what GL draws into */
   float backbuffer_scale;
} s_gfx;

/* The samplers made, sorted by their state's bits, and the ones bound */
static struct
{
   struct cached_sampler *cache;
   uint32_t count;
   uint32_t capacity;
   struct active_sampler active[NUM_PIXEL_SAMPLERS];
   GLuint point_sampler;
   GLuint linear_sampler;
} s_samplers;

static struct
{
   ogl_stream_buffer_t *vertices;
   ogl_stream_buffer_t *indices;
   ogl_stream_buffer_t *texels;
   ogl_stream_buffer_t *uniforms;
   GLuint texel_views[NUM_TEXEL_FORMATS];
   uint32_t uniform_size; /* all the stages', each at the alignment */
   GLint uniform_alignment;
} s_vm;

/* ---- the context */

static void APIENTRY error_callback(GLenum source, GLenum type, GLuint id, GLenum severity,
      GLsizei length, const char *message, const void *user)
{
   const char *source_name;
   const char *type_name;
   int level;
   (void)length;
   (void)user;

   /* "DualCore application thread syncing with server thread", a performance warning */
   if (id == 0x200b0)
      return;

   switch (source)
   {
      case GL_DEBUG_SOURCE_API_ARB:
         source_name = "API";
         break;
      case GL_DEBUG_SOURCE_WINDOW_SYSTEM_ARB:
         source_name = "Window System";
         break;
      case GL_DEBUG_SOURCE_SHADER_COMPILER_ARB:
         source_name = "Shader Compiler";
         break;
      case GL_DEBUG_SOURCE_THIRD_PARTY_ARB:
         source_name = "Third Party";
         break;
      case GL_DEBUG_SOURCE_APPLICATION_ARB:
         source_name = "Application";
         break;
      case GL_DEBUG_SOURCE_OTHER_ARB:
         source_name = "Other";
         break;
      default:
         source_name = "Unknown";
         break;
   }
   switch (type)
   {
      case GL_DEBUG_TYPE_ERROR_ARB:
         type_name = "Error";
         break;
      case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR_ARB:
         type_name = "Deprecated";
         break;
      case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR_ARB:
         type_name = "Undefined";
         break;
      case GL_DEBUG_TYPE_PORTABILITY_ARB:
         type_name = "Portability";
         break;
      case GL_DEBUG_TYPE_PERFORMANCE_ARB:
         type_name = "Performance";
         break;
      case GL_DEBUG_TYPE_OTHER_ARB:
         type_name = "Other";
         break;
      default:
         type_name = "Unknown";
         break;
   }
   switch (severity)
   {
      case GL_DEBUG_SEVERITY_MEDIUM_ARB:
         level = COMMON_LOG_LWARNING;
         break;
      case GL_DEBUG_SEVERITY_LOW_ARB:
      case GL_DEBUG_SEVERITY_NOTIFICATION:
         level = COMMON_LOG_LDEBUG;
         break;
      default: /* high, or not known */
         level = COMMON_LOG_LERROR;
         break;
   }
   if (level <= COMMON_LOG_MAX_EFFECTIVE_LEVEL && common_log_is_enabled(COMMON_LOG_HOST_GPU, level))
      common_log(level, COMMON_LOG_HOST_GPU, __FILE__, __LINE__,
            "id: %x, source: %s, type: %s - %s", id, source_name, type_name, message);
}

/* What ARB_ES2_compatibility has, for a context without */
static void APIENTRY depth_range_double(GLfloat near_depth, GLfloat far_depth)
{
   glDepthRange(near_depth, far_depth);
}

static void APIENTRY clear_depth_double(GLfloat depth)
{
   glClearDepth(depth);
}

/* The driver's messages are taken where errors of the GPU's are logged */
static void debug_output_update(void)
{
   if (!g_ogl_config.bSupportsDebug)
      return;
   if (common_log_is_enabled(COMMON_LOG_HOST_GPU, COMMON_LOG_LERROR))
      glEnable(GL_DEBUG_OUTPUT);
   else
      glDisable(GL_DEBUG_OUTPUT);
}

bool ogl_is_gles(void)
{
   return s_gfx.context.is_gles;
}

void ogl_efb_size(uint32_t *width, uint32_t *height)
{
   s_gfx.links.efb_size(width, height);
}

/* ---- the render states */

static void rasterization_apply(uint32_t state)
{
   if (s_gfx.rasterization == state)
      return;

   /* none, back, front, all: all is not culled */
   if (RS_CULL(state) != 0)
   {
      glEnable(GL_CULL_FACE);
      glFrontFace(RS_CULL(state) == 2 ? GL_CCW : GL_CW);
   }
   else
      glDisable(GL_CULL_FACE);

   s_gfx.rasterization = state;
}

static void depth_apply(uint32_t state)
{
   /* by CompareMode */
   static const GLenum compare_funcs[8] = {
      GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS
   };
   if (s_gfx.depth == state)
      return;

   if (DS_TEST(state))
   {
      glEnable(GL_DEPTH_TEST);
      glDepthMask(DS_UPDATE(state) ? GL_TRUE : GL_FALSE);
      glDepthFunc(compare_funcs[DS_FUNC(state)]);
   }
   else
   {
      /* with no test there is no write either */
      glDisable(GL_DEPTH_TEST);
      glDepthMask(GL_FALSE);
   }

   s_gfx.depth = state;
}

static void blending_apply(uint32_t state)
{
   /* by SrcBlendFactor and DstBlendFactor, their source alpha the second output's where two
    * are blended of */
   static const GLenum src_factors[2][8] = {
      {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA,
         GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA},
      {GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC1_ALPHA,
         GL_ONE_MINUS_SRC1_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA}
   };
   static const GLenum dst_factors[2][8] = {
      {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
         GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA},
      {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC1_ALPHA,
         GL_ONE_MINUS_SRC1_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA}
   };
   /* by LogicOp */
   static const GLenum logic_ops[16] = {
      GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_AND_INVERTED, GL_NOOP, GL_XOR, GL_OR, GL_NOR,
      GL_EQUIV, GL_INVERT, GL_OR_REVERSE, GL_COPY_INVERTED, GL_OR_INVERTED, GL_NAND, GL_SET
   };
   const GLenum *src = src_factors[BS_DUAL_SRC(state)];
   const GLenum *dst = dst_factors[BS_DUAL_SRC(state)];
   if (s_gfx.blending == state)
      return;

   if (BS_BLEND(state))
      glEnable(GL_BLEND);
   else
      glDisable(GL_BLEND);

   /* The equation and the factors are set with no blending too, which works around what may be
    * a driver's bug: https://bugs.dolphin-emu.org/issues/10120 */
   glBlendEquationSeparate(BS_SUBTRACT(state) ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD,
         BS_SUBTRACT_A(state) ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
   glBlendFuncSeparate(src[BS_SRC(state)], dst[BS_DST(state)], src[BS_SRC_A(state)],
         dst[BS_DST_A(state)]);

   /* GLES 3 has no logic operations */
   if (!s_gfx.context.is_gles)
   {
      if (BS_LOGIC_OP(state))
      {
         glEnable(GL_COLOR_LOGIC_OP);
         glLogicOp(logic_ops[BS_LOGIC_MODE(state)]);
      }
      else
         glDisable(GL_COLOR_LOGIC_OP);
   }

   glColorMask(BS_COLOR_UPDATE(state), BS_COLOR_UPDATE(state), BS_COLOR_UPDATE(state),
         BS_ALPHA_UPDATE(state));
   s_gfx.blending = state;
}

/* The masks a clear changed, as the states bound have them */
static void color_mask_restore(void)
{
   glColorMask(BS_COLOR_UPDATE(s_gfx.blending), BS_COLOR_UPDATE(s_gfx.blending),
         BS_COLOR_UPDATE(s_gfx.blending), BS_ALPHA_UPDATE(s_gfx.blending));
}

static void depth_mask_restore(void)
{
   glDepthMask(DS_UPDATE(s_gfx.depth));
}

/* ---- the samplers */

static void sampler_set_parameters(GLuint sampler, const struct gfx_sampler_state *state)
{
   /* by WrapMode */
   static const GLenum address_modes[4] = {
      GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE
   };
   const uint32_t tm0 = state->tm0;
   GLenum min_filter;

   if (TM0_MIP_LINEAR(tm0))
      min_filter = TM0_MIN_LINEAR(tm0) ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
   else
      min_filter = TM0_MIN_LINEAR(tm0) ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;

   glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, min_filter);
   glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER,
         TM0_MAG_LINEAR(tm0) ? GL_LINEAR : GL_NEAREST);
   glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, address_modes[TM0_WRAP_U(tm0)]);
   glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, address_modes[TM0_WRAP_V(tm0)]);

   glSamplerParameterf(sampler, GL_TEXTURE_MIN_LOD, TM1_MIN_LOD(state->tm1));
   glSamplerParameterf(sampler, GL_TEXTURE_MAX_LOD, TM1_MAX_LOD(state->tm1));

   if (g_backend_info.bSupportsLodBiasInSampler)
      glSamplerParameterf(sampler, GL_TEXTURE_LOD_BIAS, TM0_LOD_BIAS(tm0));

   if (TM0_ANISOTROPY(tm0) != 0 && g_ogl_config.bSupportsAniso)
      glSamplerParameterf(sampler, GL_TEXTURE_MAX_ANISOTROPY_EXT,
            (float)(1 << TM0_ANISOTROPY(tm0)));
}

static void samplers_clear(void)
{
   uint32_t i;
   for (i = 0; i < s_samplers.count; i++)
      glDeleteSamplers(1, &s_samplers.cache[i].sampler);
   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
      s_samplers.active[i].sampler = 0;
   s_samplers.count = 0;
}

static void samplers_init(void)
{
   memset(&s_samplers, 0, sizeof(s_samplers));
   glGenSamplers(1, &s_samplers.point_sampler);
   glGenSamplers(1, &s_samplers.linear_sampler);
   glSamplerParameteri(s_samplers.point_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glSamplerParameteri(s_samplers.point_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glSamplerParameteri(s_samplers.point_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glSamplerParameteri(s_samplers.point_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glSamplerParameteri(s_samplers.linear_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glSamplerParameteri(s_samplers.linear_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glSamplerParameteri(s_samplers.linear_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glSamplerParameteri(s_samplers.linear_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void samplers_destroy(void)
{
   samplers_clear();
   free(s_samplers.cache);
   s_samplers.cache    = NULL;
   s_samplers.capacity = 0;
   glDeleteSamplers(1, &s_samplers.point_sampler);
   glDeleteSamplers(1, &s_samplers.linear_sampler);
}

static void ogl_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   struct active_sampler *active = &s_samplers.active[index];
   const uint64_t key            = state->tm0 | ((uint64_t)state->tm1 << 32);
   uint32_t low                  = 0;
   uint32_t high                 = s_samplers.count;
   GLuint sampler;
   (void)self;

   if (active->state.tm0 == state->tm0 && active->state.tm1 == state->tm1
         && active->sampler != 0)
      return;

   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (s_samplers.cache[mid].key < key)
         low = mid + 1;
      else
         high = mid;
   }

   if (low < s_samplers.count && s_samplers.cache[low].key == key)
      sampler = s_samplers.cache[low].sampler;
   else
   {
      glGenSamplers(1, &sampler);
      sampler_set_parameters(sampler, state);

      if (s_samplers.count == s_samplers.capacity)
      {
         const uint32_t capacity      = s_samplers.capacity ? s_samplers.capacity * 2 : 64;
         struct cached_sampler *grown = (struct cached_sampler*)realloc(s_samplers.cache,
               capacity * sizeof(*grown));
         if (grown)
         {
            s_samplers.cache    = grown;
            s_samplers.capacity = capacity;
         }
      }
      /* out of memory, it is not kept */
      if (s_samplers.count < s_samplers.capacity)
      {
         memmove(s_samplers.cache + low + 1, s_samplers.cache + low,
               (s_samplers.count - low) * sizeof(*s_samplers.cache));
         s_samplers.cache[low].key     = key;
         s_samplers.cache[low].sampler = sampler;
         s_samplers.count++;
      }
   }

   active->state   = *state;
   active->sampler = sampler;
   glBindSampler(index, sampler);
}

/* ---- the device: what draws are made with */

static void ogl_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *base)
{
   const ogl_pipeline_t *pipeline = (const ogl_pipeline_t*)base;
   (void)self;
   if (*s_gfx.pipeline == base)
      return;

   if (pipeline)
   {
      rasterization_apply(base->config.rasterization);
      depth_apply(base->config.depth);
      blending_apply(base->config.blending);
      ogl_bind_vertex_format(base->config.vertex_format);
      /* a program still linking is waited for here, the first time it is drawn with */
      ogl_program_finish_link(pipeline->program, true);
      ogl_program_use(pipeline->program->id);
   }
   else
   {
      ogl_program_forget();
      glUseProgram(0);
   }
   *s_gfx.pipeline = base;
}

void ogl_forget_pipeline(const struct gfx_pipeline *pipeline)
{
   if (*s_gfx.pipeline == pipeline)
      *s_gfx.pipeline = NULL;
}

static void ogl_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *base)
{
   const ogl_texture_t *texture = (const ogl_texture_t*)base;
   (void)self;
   if (s_gfx.textures[index] == base)
      return;

   glActiveTexture(GL_TEXTURE0 + index);
   if (texture)
      glBindTexture(texture->target, texture->id);
   else
      glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
   s_gfx.textures[index] = base;
}

static void ogl_set_compute_image_texture(struct gfx_device *self, uint32_t index,
      struct gfx_texture *base, bool read, bool write)
{
   const ogl_texture_t *texture = (const ogl_texture_t*)base;
   (void)self;
   if (s_gfx.image_textures[index] == base)
      return;

   if (texture)
      glBindImageTexture(index, texture->id, 0, GL_TRUE, 0,
            read ? (write ? GL_READ_WRITE : GL_READ_ONLY) : GL_WRITE_ONLY,
            ogl_texture_internal_format(base->config.format, true));
   else
      glBindImageTexture(index, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);

   s_gfx.image_textures[index] = base;
}

void ogl_unbind_texture(const struct gfx_texture *texture)
{
   uint32_t i;
   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
   {
      if (s_gfx.textures[i] != texture)
         continue;
      glActiveTexture(GL_TEXTURE0 + i);
      glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
      s_gfx.textures[i] = NULL;
   }
   for (i = 0; i < NUM_COMPUTE_SAMPLERS; i++)
   {
      if (s_gfx.image_textures[i] != texture)
         continue;
      glBindImageTexture(i, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
      s_gfx.image_textures[i] = NULL;
   }
}

static void ogl_unbind_texture_op(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   ogl_unbind_texture(texture);
}

static void ogl_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   (void)self;
   glScissor(rect->left, rect->top, gfx_rect_width(rect), gfx_rect_height(rect));
}

static void ogl_set_viewport(struct gfx_device *self, float x, float y, float width,
      float height, float near_depth, float far_depth)
{
   (void)self;
   if (g_ogl_config.bSupportViewportFloat)
      glViewportIndexedf(0, x, y, width, height);
   else
      glViewport((GLint)ceilf(x), (GLint)ceilf(y), (GLint)ceilf(width), (GLint)ceilf(height));
   glDepthRangef(near_depth, far_depth);
}

static void ogl_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   glDrawArrays(((const ogl_pipeline_t*)*s_gfx.pipeline)->primitive, base_vertex, num_vertices);
}

static void ogl_draw_indexed(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
      uint32_t base_vertex)
{
   const GLenum primitive = ((const ogl_pipeline_t*)*s_gfx.pipeline)->primitive;
   const void *offset     = (const void*)((uintptr_t)base_index * sizeof(uint16_t));
   (void)self;
   if (g_ogl_config.bSupportsGLBaseVertex)
      glDrawElementsBaseVertex(primitive, num_indices, GL_UNSIGNED_SHORT, offset, base_vertex);
   else
      glDrawElements(primitive, num_indices, GL_UNSIGNED_SHORT, offset);
}

static void ogl_dispatch_compute_shader(struct gfx_device *self, const struct gfx_shader *shader,
      uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groupsize_z, uint32_t groups_x,
      uint32_t groups_y, uint32_t groups_z)
{
   uint32_t i;
   (void)self;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groupsize_z;
   glUseProgram(((const ogl_shader_t*)shader)->compute_program);
   glDispatchCompute(groups_x, groups_y, groups_z);

   /* the pipeline's program is bound again */
   ogl_program_forget();
   if (*s_gfx.pipeline)
      ogl_program_use(((const ogl_pipeline_t*)*s_gfx.pipeline)->program->id);

   /* what it wrote can be read as a texture after */
   for (i = 0; i < NUM_COMPUTE_SAMPLERS; i++)
      if (s_gfx.image_textures[i])
      {
         glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
         break;
      }
}

static void ogl_select_left_buffer(struct gfx_device *self)
{
   (void)self;
   glDrawBuffer(GL_BACK_LEFT);
}

static void ogl_select_right_buffer(struct gfx_device *self)
{
   (void)self;
   glDrawBuffer(GL_BACK_RIGHT);
}

static void ogl_select_main_buffer(struct gfx_device *self)
{
   (void)self;
   glDrawBuffer(GL_BACK);
}

/* ---- framebuffers */

void ogl_set_system_framebuffer(GLuint fbo)
{
   s_gfx.system_framebuffer.fbo = fbo;
}

void ogl_bind_shared_read_framebuffer(void)
{
   glBindFramebuffer(GL_READ_FRAMEBUFFER, s_gfx.shared_read_framebuffer);
}

void ogl_bind_shared_draw_framebuffer(void)
{
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s_gfx.shared_draw_framebuffer);
}

void ogl_restore_framebuffer_binding(void)
{
   glBindFramebuffer(GL_FRAMEBUFFER, s_gfx.bound_framebuffer);
}

void ogl_forget_framebuffer(GLuint fbo)
{
   if (s_gfx.bound_framebuffer == fbo)
      s_gfx.bound_framebuffer = 0;
}

static void ogl_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   const GLuint fbo = ((const ogl_framebuffer_t*)framebuffer)->fbo;
   (void)self;
   /* by what GL has too: one made at the address of the one that went is not it */
   if (*s_gfx.framebuffer == framebuffer && s_gfx.bound_framebuffer == fbo)
      return;
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   s_gfx.bound_framebuffer = fbo;
   *s_gfx.framebuffer      = framebuffer;
}

static void ogl_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   const bool has_color = framebuffer->color_format != GFX_TEXFMT_UNDEFINED;
   const bool has_depth = framebuffer->depth_format != GFX_TEXFMT_UNDEFINED;
   GLbitfield clear_mask = 0;
   ogl_set_framebuffer(self, framebuffer);

   glDisable(GL_SCISSOR_TEST);
   if (has_color)
   {
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(color[0], color[1], color[2], color[3]);
      clear_mask |= GL_COLOR_BUFFER_BIT;
   }
   if (has_depth)
   {
      glDepthMask(GL_TRUE);
      glClearDepthf(depth);
      clear_mask |= GL_DEPTH_BUFFER_BIT;
   }
   glClear(clear_mask);
   glEnable(GL_SCISSOR_TEST);

   if (has_color)
      color_mask_restore();
   if (has_depth)
      depth_mask_restore();
}

static void ogl_clear_region(struct gfx_device *self, const struct gfx_rect *rect,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   GLbitfield clear_mask = 0;
   if (color_enable || alpha_enable)
   {
      glColorMask(color_enable, color_enable, color_enable, alpha_enable);
      glClearColor((float)((color >> 16) & 0xFF) / 255.0f, (float)((color >> 8) & 0xFF) / 255.0f,
            (float)(color & 0xFF) / 255.0f, (float)((color >> 24) & 0xFF) / 255.0f);
      clear_mask = GL_COLOR_BUFFER_BIT;
   }
   if (z_enable)
   {
      glDepthMask(GL_TRUE);
      glClearDepthf((float)(z & 0xFFFFFF) / 16777216.0f);
      clear_mask |= GL_DEPTH_BUFFER_BIT;
   }

   /* the masks and the scissor clip a clear, the viewport does not */
   ogl_set_scissor_rect(self, rect);
   glClear(clear_mask);

   if (color_enable || alpha_enable)
      color_mask_restore();
   if (z_enable)
      depth_mask_restore();
}

/* ---- the frame */

static bool ogl_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   ogl_set_and_clear_framebuffer(self, &s_gfx.system_framebuffer.base, clear_color, 0.0f);
   return true;
}

static void ogl_present_backbuffer(struct gfx_device *self)
{
   (void)self;
   debug_output_update();
   /* the frontend shows what was drawn */
   common_gl_context_swap(&s_gfx.context);
}

static void ogl_flush(struct gfx_device *self)
{
   (void)self;
   /* everything is sent to the GPU, or the driver could batch frames together */
   glFlush();
}

static void ogl_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
   glFinish();
}

static struct gfx_surface_info ogl_get_surface_info(const struct gfx_device *self)
{
   struct gfx_surface_info info;
   (void)self;
   info.width  = MAX(s_gfx.context.backbuffer_width, 1u);
   info.height = MAX(s_gfx.context.backbuffer_height, 1u);
   info.scale  = s_gfx.backbuffer_scale;
   info.format = GFX_TEXFMT_RGBA8;
   return info;
}

static void ogl_on_config_changed(struct gfx_device *self, uint32_t bits)
{
   gfx_default_ops.on_config_changed(self, bits);
   if (bits & CONFIG_CHANGE_BIT_ANISOTROPY)
      samplers_clear();
}

static bool ogl_is_headless(const struct gfx_device *self)
{
   (void)self;
   /* it always presents into the frontend's framebuffer */
   return false;
}

static bool ogl_compiles_shaders_on_its_own_threads(const struct gfx_device *self)
{
   (void)self;
   return g_ogl_config.bSupportsParallelShaderCompile;
}

static void ogl_begin_utility_drawing(struct gfx_device *self)
{
   gfx_default_ops.begin_utility_drawing(self);
   if (g_backend_info.bSupportsDepthClamp)
   {
      glDisable(GL_CLIP_DISTANCE0);
      glDisable(GL_CLIP_DISTANCE1);
   }
}

static void ogl_end_utility_drawing(struct gfx_device *self)
{
   gfx_default_ops.end_utility_drawing(self);
   if (g_backend_info.bSupportsDepthClamp)
   {
      glEnable(GL_CLIP_DISTANCE0);
      glEnable(GL_CLIP_DISTANCE1);
   }
}

static void ogl_device_delete(struct gfx_device *self)
{
   ogl_texture_destroy_upload_buffer();
   glDeleteFramebuffers(1, &s_gfx.shared_draw_framebuffer);
   glDeleteFramebuffers(1, &s_gfx.shared_read_framebuffer);
   gfx_default_ops.device_delete(self);
}

/* ---- the vertex manager: vertices and indices, written in place */

GLuint ogl_vertex_buffer_id(void)
{
   return s_vm.vertices->buffer;
}

GLuint ogl_index_buffer_id(void)
{
   return s_vm.indices->buffer;
}

/* The index buffer is part of the vertex array bound: one with it has to be */
static void buffer_binding_check(void)
{
   if (!ogl_is_vertex_format_bound())
      ogl_bind_vertex_format(s_gfx.links.current_vertex_format());
}

static bool ogl_vertex_manager_initialize(struct gfx_vertex_manager *self)
{
   /* by TexelBufferFormat */
   static const GLenum texel_formats[NUM_TEXEL_FORMATS] = {
      GL_R8UI, GL_R16UI, GL_RGBA8UI, GL_RG32UI
   };
   if (!gfx_default_ops.vertex_manager_initialize(self))
      return false;

   s_vm.vertices = ogl_stream_buffer_create(GL_ARRAY_BUFFER, GFX_VERTEX_STREAM_SIZE);
   s_vm.indices  = ogl_stream_buffer_create(GL_ELEMENT_ARRAY_BUFFER, GFX_INDEX_STREAM_SIZE);
   if (!s_vm.vertices || !s_vm.indices)
      return false;
   if (video_config_vs_line_point_expand(&g_ActiveConfig)
         || g_backend_info.bSupportsDynamicVertexLoader)
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, s_vm.vertices->buffer);

   if (g_backend_info.bSupportsPaletteConversion)
   {
      /* The least GL_MAX_TEXTURE_BUFFER_SIZE there can be is 65 KB. It also holds the textures
       * a compute shader decodes. */
      GLint max_buffer_size = 0;
      uint32_t i;
      glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &max_buffer_size);
      s_vm.texels = ogl_stream_buffer_create(GL_TEXTURE_BUFFER,
            (uint32_t)MIN(max_buffer_size, (GLint)GFX_TEXEL_STREAM_SIZE));
      if (!s_vm.texels)
         return false;

      /* a view of it for each format */
      glGenTextures(NUM_TEXEL_FORMATS, s_vm.texel_views);
      glActiveTexture(GL_MUTABLE_TEXTURE_INDEX);
      for (i = 0; i < NUM_TEXEL_FORMATS; i++)
      {
         glBindTexture(GL_TEXTURE_BUFFER, s_vm.texel_views[i]);
         glTexBuffer(GL_TEXTURE_BUFFER, texel_formats[i], s_vm.texels->buffer);
      }
   }
   return true;
}

static void ogl_vertex_manager_delete(struct gfx_vertex_manager *self)
{
   if (g_backend_info.bSupportsPaletteConversion)
      glDeleteTextures(NUM_TEXEL_FORMATS, s_vm.texel_views);

   /* the index buffer is found through the vertex array */
   if (s_vm.indices)
      buffer_binding_check();

   ogl_stream_buffer_destroy(s_vm.texels);
   ogl_stream_buffer_destroy(s_vm.indices);
   ogl_stream_buffer_destroy(s_vm.vertices);
   s_vm.texels   = NULL;
   s_vm.indices  = NULL;
   s_vm.vertices = NULL;
   memset(s_vm.texel_views, 0, sizeof(s_vm.texel_views));
   gfx_default_ops.vertex_manager_delete(self);
}

static void ogl_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   uint8_t *vertices;
   uint8_t *indices;
   uint32_t offset;
   buffer_binding_check();

   vertices = ogl_stream_buffer_map_aligned(s_vm.vertices, s_gfx.links.max_vertex_bytes,
         vertex_stride, &offset);
   indices  = ogl_stream_buffer_map(s_vm.indices,
         s_gfx.links.max_indices * (uint32_t)sizeof(uint16_t), &offset);
   gfx_vertex_manager_set_buffer(self, vertices, vertices,
         vertices + s_gfx.links.max_vertex_bytes, (uint16_t*)(void*)indices);
}

static void ogl_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   (void)self;
   *out_base_vertex = vertex_stride > 0 ? s_vm.vertices->iterator / vertex_stride : 0;
   *out_base_index  = s_vm.indices->iterator / (uint32_t)sizeof(uint16_t);

   buffer_binding_check();
   ogl_stream_buffer_unmap(s_vm.vertices, num_vertices * vertex_stride);
   ogl_stream_buffer_unmap(s_vm.indices, num_indices * (uint32_t)sizeof(uint16_t));
}

/* ---- its constants */

static void ogl_upload_uniforms(struct gfx_vertex_manager *self)
{
   const struct gfx_links *links = &s_gfx.links;
   const uint32_t alignment      = (uint32_t)s_vm.uniform_alignment;
   const GLuint buffer           = s_vm.uniforms->buffer;
   uint32_t offset;
   uint32_t vertex_at, geometry_at;
   uint8_t *mapped;
   (void)self;
   if (!*links->pixel.dirty && !*links->vertex.dirty && !*links->geometry.dirty)
      return;

   vertex_at   = common_align_up_u32(links->pixel.size, alignment);
   geometry_at = vertex_at + common_align_up_u32(links->vertex.size, alignment);
   mapped      = ogl_stream_buffer_map_aligned(s_vm.uniforms, s_vm.uniform_size, alignment,
         &offset);
   memcpy(mapped, links->pixel.data, links->pixel.size);
   memcpy(mapped + vertex_at, links->vertex.data, links->vertex.size);
   memcpy(mapped + geometry_at, links->geometry.data, links->geometry.size);
   ogl_stream_buffer_unmap(s_vm.uniforms, s_vm.uniform_size);

   glBindBufferRange(GL_UNIFORM_BUFFER, 1, buffer, offset, links->pixel.size);
   glBindBufferRange(GL_UNIFORM_BUFFER, 2, buffer, offset + vertex_at, links->vertex.size);
   glBindBufferRange(GL_UNIFORM_BUFFER, 4, buffer, offset + geometry_at, links->geometry.size);

   *links->pixel.dirty    = false;
   *links->vertex.dirty   = false;
   *links->geometry.dirty = false;
}

static void ogl_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *uniforms,
      uint32_t uniforms_size)
{
   const uint32_t alignment = (uint32_t)s_vm.uniform_alignment;
   const uint32_t size      = common_align_up_u32(uniforms_size, alignment);
   uint32_t offset;
   uint32_t index;
   uint8_t *mapped;
   (void)self;
   gfx_vertex_manager_invalidate_constants();

   mapped = ogl_stream_buffer_map_aligned(s_vm.uniforms, size, alignment, &offset);
   memcpy(mapped, uniforms, uniforms_size);
   ogl_stream_buffer_unmap(s_vm.uniforms, size);

   /* the same to every stage */
   for (index = 1; index <= 4; index++)
      glBindBufferRange(GL_UNIFORM_BUFFER, index, s_vm.uniforms->buffer, offset, uniforms_size);
}

/* ---- texel buffers */

/* A view of the texel buffer in a unit, which borrows it from the texture that was bound */
static void texel_view_bind(uint32_t unit, uint32_t format)
{
   glActiveTexture(GL_TEXTURE0 + unit);
   glBindTexture(GL_TEXTURE_BUFFER, s_vm.texel_views[format]);
   s_gfx.textures[unit] = NULL;
}

static bool ogl_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset)
{
   const uint32_t texel_size = TEXEL_SIZE(format);
   uint32_t offset;
   uint8_t *mapped;
   (void)self;
   if (size > s_vm.texels->size)
      return false;

   mapped = ogl_stream_buffer_map_aligned(s_vm.texels, size, texel_size, &offset);
   memcpy(mapped, data, size);
   *out_offset = offset / texel_size;
   ogl_stream_buffer_unmap(s_vm.texels, size);

   texel_view_bind(0, format);
   return true;
}

static bool ogl_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset, const void *palette,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   const uint32_t texel_size         = TEXEL_SIZE(format);
   const uint32_t palette_texel_size = TEXEL_SIZE(palette_format);
   const uint32_t reserve_size       = size + palette_size + palette_texel_size;
   const uint32_t palette_at         = common_align_up_u32(size, palette_texel_size);
   uint32_t offset;
   uint8_t *mapped;
   (void)self;
   if (reserve_size > s_vm.texels->size)
      return false;

   mapped = ogl_stream_buffer_map_aligned(s_vm.texels, reserve_size, texel_size, &offset);
   memcpy(mapped, data, size);
   memcpy(mapped + palette_at, palette, palette_size);
   *out_offset         = offset / texel_size;
   *out_palette_offset = (offset + palette_at) / palette_texel_size;
   ogl_stream_buffer_unmap(s_vm.texels, palette_at + palette_size);

   texel_view_bind(0, format);
   texel_view_bind(1, palette_format);
   return true;
}

/* ---- the interface */

static void ogl_gfx_fill_ops(struct gfx_backend_ops *ops)
{
   ops->set_pipeline                        = ogl_set_pipeline;
   ops->set_texture                         = ogl_set_texture;
   ops->set_sampler_state                   = ogl_set_sampler_state;
   ops->upload_uniforms                     = ogl_upload_uniforms;
   ops->commit_buffer                       = ogl_commit_buffer;
   ops->draw_indexed                        = ogl_draw_indexed;
   ops->draw                                = ogl_draw;
   ops->reset_buffer                        = ogl_reset_buffer;
   ops->set_viewport                        = ogl_set_viewport;
   ops->set_scissor_rect                    = ogl_set_scissor_rect;
   ops->set_compute_image_texture           = ogl_set_compute_image_texture;
   ops->unbind_texture                      = ogl_unbind_texture_op;
   ops->set_framebuffer                     = ogl_set_framebuffer;
   /* EXT_discard_framebuffer could save a tiler bandwidth here */
   ops->set_and_discard_framebuffer         = ogl_set_framebuffer;
   ops->set_and_clear_framebuffer           = ogl_set_and_clear_framebuffer;
   ops->clear_region                        = ogl_clear_region;
   ops->dispatch_compute_shader             = ogl_dispatch_compute_shader;
   ops->begin_utility_drawing               = ogl_begin_utility_drawing;
   ops->end_utility_drawing                 = ogl_end_utility_drawing;
   ops->upload_utility_uniforms             = ogl_upload_utility_uniforms;
   ops->upload_texel_buffer                 = ogl_upload_texel_buffer;
   ops->upload_texel_buffer_palette         = ogl_upload_texel_buffer_palette;
   ops->bind_backbuffer                     = ogl_bind_backbuffer;
   ops->present_backbuffer                  = ogl_present_backbuffer;
   ops->flush                               = ogl_flush;
   ops->wait_for_gpu_idle                   = ogl_wait_for_gpu_idle;
   ops->select_left_buffer                  = ogl_select_left_buffer;
   ops->select_right_buffer                 = ogl_select_right_buffer;
   ops->select_main_buffer                  = ogl_select_main_buffer;
   ops->get_surface_info                    = ogl_get_surface_info;
   ops->on_config_changed                   = ogl_on_config_changed;
   ops->is_headless                         = ogl_is_headless;
   ops->compiles_shaders_on_its_own_threads = ogl_compiles_shaders_on_its_own_threads;
   ops->device_delete                       = ogl_device_delete;
   ops->vertex_manager_initialize           = ogl_vertex_manager_initialize;
   ops->vertex_manager_delete               = ogl_vertex_manager_delete;
}

void ogl_gfx_install(struct gfx_device *self, const gl_context_t *context,
      float backbuffer_scale)
{
   memset(&s_gfx, 0, sizeof(s_gfx));
   gfx_links_fill(&s_gfx.links);
   s_gfx.framebuffer      = gfx_device_framebuffer(self);
   s_gfx.pipeline         = gfx_device_pipeline(self);
   s_gfx.context          = *context;
   s_gfx.rasterization    = STATE_INVALID;
   s_gfx.depth            = STATE_INVALID;
   s_gfx.blending         = STATE_INVALID;
   s_gfx.backbuffer_scale = backbuffer_scale;

   s_ops = gfx_default_ops;
   ogl_gfx_fill_ops(&s_ops);
   ogl_texture_fill_ops(&s_ops);
   ogl_shader_fill_ops(&s_ops);
   ogl_pipeline_fill_ops(&s_ops);
   ogl_queries_fill_ops(&s_ops);
   g_gfx_ops            = &s_ops;
   g_video_backend_kind = VIDEO_BACKEND_OGL;

   s_gfx.system_framebuffer.base.color_format = GFX_TEXFMT_RGBA8;
   s_gfx.system_framebuffer.base.depth_format = GFX_TEXFMT_UNDEFINED;
   s_gfx.system_framebuffer.base.width        = MAX(context->backbuffer_width, 1u);
   s_gfx.system_framebuffer.base.height       = MAX(context->backbuffer_height, 1u);
   s_gfx.system_framebuffer.base.layers       = 1;
   s_gfx.system_framebuffer.base.samples      = 1;
   *s_gfx.framebuffer                         = &s_gfx.system_framebuffer.base;

   /* OpenGL 3 has no depth functions of floats as GLES has: in OpenGL 4.1, so in most
    * drivers, and for the oldest the functions of doubles */
   if (!context->is_gles && !common_gl_extensions_supports("GL_ARB_ES2_compatibility"))
   {
      glDepthRangef = depth_range_double;
      glClearDepthf = clear_depth_double;
   }

   ogl_init_driver_info();

   if (g_ogl_config.bSupportsDebug)
   {
      if (common_gl_extensions_supports("GL_KHR_debug"))
      {
         glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, true);
         glDebugMessageCallback(error_callback, NULL);
      }
      else
      {
         glDebugMessageControlARB(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, true);
         glDebugMessageCallbackARB(error_callback, NULL);
      }
      debug_output_update();
   }

   if (g_backend_info.bSupportsClipControl)
      glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);

   if (g_backend_info.bSupportsDepthClamp)
   {
      glEnable(GL_CLIP_DISTANCE0);
      glEnable(GL_CLIP_DISTANCE1);
      glEnable(GL_DEPTH_CLAMP);
   }

   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

   glGenFramebuffers(1, &s_gfx.shared_read_framebuffer);
   glGenFramebuffers(1, &s_gfx.shared_draw_framebuffer);

   if (g_backend_info.bSupportsPrimitiveRestart)
      common_gl_enable_primitive_restart(&s_gfx.context);
}

void ogl_gfx_create_caches(void)
{
   const struct gfx_links *links = &s_gfx.links;
   uint32_t alignment;
   ogl_pipelines_init();

   /* a block bound where the alignment does not divide is refused */
   s_vm.uniform_alignment = 1;
   glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &s_vm.uniform_alignment);
   alignment         = (uint32_t)s_vm.uniform_alignment;
   s_vm.uniform_size = common_align_up_u32(links->pixel.size, alignment)
      + common_align_up_u32(links->vertex.size, alignment)
      + common_align_up_u32(links->geometry.size, alignment);
   s_vm.uniforms     = ogl_stream_buffer_create(GL_UNIFORM_BUFFER, GFX_UNIFORM_STREAM_SIZE);

   ogl_shaders_create_header();
   samplers_init();
}

void ogl_gfx_destroy_caches(void)
{
   ogl_stream_buffer_destroy(s_vm.uniforms);
   s_vm.uniforms = NULL;
   ogl_pipelines_shutdown();
   samplers_destroy();
}
