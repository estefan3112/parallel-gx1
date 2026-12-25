/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/OGL/OGLPipeline.h"

#include "Common/AtomicMap.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoBackends/OGL/OGLShader.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

#define GL_COMPLETION_STATUS_KHR 0x91B1

/* One slot a key, holding the live program. A program whose count fell to 0 is dead and may be
 * replaced; it is freed once no thread is looking at it. */
static atomic_slot_map_t *s_programs; /* keyed by the key's bytes */
static quiesce_t s_programs_quiesce;
static GLuint s_attributeless_vbo;
static GLuint s_attributeless_vao;
static GLuint s_last_vao;

/* ---- vertex formats */

void ogl_bind_vertex_format(const struct gfx_vertex_format *format)
{
   const GLuint vao = format ? ((const ogl_vertex_format_t*)format)->vao : s_attributeless_vao;
   if (s_last_vao == vao)
      return;
   glBindVertexArray(vao);
   s_last_vao = vao;
}

bool ogl_is_vertex_format_bound(void)
{
   return s_last_vao != 0 && s_last_vao != s_attributeless_vao;
}

static void attribute_set(GLuint attrib, uint32_t stride, const struct gfx_attribute *format)
{
   /* by ComponentFormat */
   static const GLenum types[8] = {
      GL_UNSIGNED_BYTE, GL_BYTE, GL_UNSIGNED_SHORT, GL_SHORT, GL_FLOAT, GL_FLOAT, GL_FLOAT,
      GL_FLOAT
   };
   const void *offset = (const void*)(uintptr_t)format->offset;
   if (!format->enable)
      return;
   glEnableVertexAttribArray(attrib);
   if (format->integer)
      glVertexAttribIPointer(attrib, format->components, types[format->type & 7], stride,
            offset);
   else
      glVertexAttribPointer(attrib, format->components, types[format->type & 7], GL_TRUE,
            stride, offset);
}

static struct gfx_vertex_format *ogl_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   const uint32_t stride       = (uint32_t)decl->stride;
   ogl_vertex_format_t *format = (ogl_vertex_format_t*)malloc(sizeof(*format));
   uint32_t i;
   (void)self;
   if (!format)
      return NULL;
   format->base.decl = *decl;

   /* no components that make the stride uneven */
   if (stride & 3)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Uneven vertex stride: %u", stride);

   glGenVertexArrays(1, &format->vao);
   glBindVertexArray(format->vao);

   /* the element buffer is the vertex array's own: set for each */
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ogl_index_buffer_id());
   glBindBuffer(GL_ARRAY_BUFFER, ogl_vertex_buffer_id());

   attribute_set(GFX_ATTRIB_POSITION, stride, &decl->position);
   for (i = 0; i < 3; i++)
      attribute_set(GFX_ATTRIB_NORMAL + i, stride, &decl->normals[i]);
   for (i = 0; i < 2; i++)
      attribute_set(GFX_ATTRIB_COLOR0 + i, stride, &decl->colors[i]);
   for (i = 0; i < 8; i++)
      attribute_set(GFX_ATTRIB_TEXCOORD0 + i, stride, &decl->texcoords[i]);
   attribute_set(GFX_ATTRIB_POSITION_MATRIX, stride, &decl->posmtx);

   /* the one that was bound stays so */
   if (s_last_vao)
      glBindVertexArray(s_last_vao);
   return &format->base;
}

static void ogl_vertex_format_delete(struct gfx_vertex_format *base)
{
   ogl_vertex_format_t *format = (ogl_vertex_format_t*)base;
   if (!format)
      return;
   if (s_last_vao == format->vao)
      s_last_vao = 0;
   glDeleteVertexArrays(1, &format->vao);
   free(format);
}

/* ---- programs */

static bool program_reference(ogl_program_t *program)
{
   for (;;)
   {
      const int count = retro_atomic_load_acquire_int(&program->refs);
      if (count == 0)
         return false;
      if (retro_atomic_cas_int(&program->refs, count, count + 1))
         return true;
   }
}

/* The live program in slot with a count taken, or NULL */
static ogl_program_t *program_find(retro_atomic_ptr_t *slot)
{
   ogl_program_t *existing;
   quiesce_enter(&s_programs_quiesce);
   existing = (ogl_program_t*)retro_atomic_load_acquire_ptr(slot);
   if (existing && !program_reference(existing))
      existing = NULL;
   quiesce_exit(&s_programs_quiesce);
   return existing;
}

static void program_free(quiesce_node_t *node)
{
   free(node);
}

static void program_discard(ogl_program_t *program)
{
   glDeleteProgram(program->id);
   free(program);
}

bool ogl_program_finish_link(ogl_program_t *program, bool wait)
{
   if (!program->link_pending)
      return !program->link_failed;
   if (!wait)
   {
      GLint done = GL_FALSE;
      glGetProgramiv(program->id, GL_COMPLETION_STATUS_KHR, &done);
      if (done != GL_TRUE)
         return false;
   }
   program->link_pending = false;
   if (!ogl_program_check_link(program->id, NULL, NULL, NULL))
   {
      program->link_failed = true;
      return false;
   }
   ogl_program_set_variables(program->id);
   return true;
}

static ogl_program_t *program_get(const struct gfx_pipeline_config *config,
      const void *cache_data, size_t cache_data_size)
{
   const ogl_vertex_format_t *format = (const ogl_vertex_format_t*)config->vertex_format;
   const ogl_shader_t *vertex        = (const ogl_shader_t*)config->vertex_shader;
   const ogl_shader_t *geometry      = (const ogl_shader_t*)config->geometry_shader;
   const ogl_shader_t *pixel         = (const ogl_shader_t*)config->pixel_shader;
   uint64_t key[3];
   retro_atomic_ptr_t *slot;
   ogl_program_t *program;

   key[0]  = vertex ? vertex->id : 0;
   key[1]  = geometry ? geometry->id : 0;
   key[2]  = pixel ? pixel->id : 0;
   slot    = atomic_slot_map_slot(s_programs, key, sizeof(key));
   program = program_find(slot);
   if (program)
      return program;

   program = (ogl_program_t*)calloc(1, sizeof(*program));
   if (!program)
      return NULL;
   memcpy(program->key, key, sizeof(key));
   retro_atomic_store_release_int(&program->refs, 1);
   program->id = glCreateProgram();

   /* From the cache's data, if there is some. Where that fails it is said to have, so the
    * same data is not tried again. */
   if (cache_data_size >= sizeof(uint32_t))
   {
      uint32_t binary_type;
      GLint status = GL_FALSE;
      memcpy(&binary_type, cache_data, sizeof(binary_type));
      glProgramBinary(program->id, (GLenum)binary_type,
            (const uint8_t*)cache_data + sizeof(binary_type),
            (GLsizei)(cache_data_size - sizeof(binary_type)));
      glGetProgramiv(program->id, GL_LINK_STATUS, &status);
      if (status != GL_TRUE)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to create GL program from program binary.");
         program_discard(program);
         return NULL;
      }
      /* its binary is in the cache already (pipeline_write_cache_data) */
      program->binary_retrieved = true;
   }
   else
   {
      /* linked with the pipeline's vertex array bound, which can keep the NVIDIA driver from
       * compiling again when it is first drawn with */
      const GLuint vao = format ? format->vao : s_attributeless_vao;
      if (!vertex || !pixel)
      {
         program_discard(program);
         return NULL;
      }
      if (vao != s_last_vao)
         glBindVertexArray(vao);

      glAttachShader(program->id, vertex->gl_id);
      glAttachShader(program->id, pixel->gl_id);
      if (geometry)
         glAttachShader(program->id, geometry->gl_id);
      if (g_backend_info.bSupportsPipelineCacheData)
         glProgramParameteri(program->id, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);

      ogl_program_set_bindings(program->id, false);
      glLinkProgram(program->id);

      if (vao != s_last_vao)
         glBindVertexArray(s_last_vao);

      if (g_ogl_config.bSupportsParallelShaderCompile)
         program->link_pending = true;
      else if (!ogl_program_check_link(program->id, vertex, geometry, pixel))
      {
         program_discard(program);
         return NULL;
      }
   }

   /* for drivers without the binding layout */
   if (!program->link_pending)
      ogl_program_set_variables(program->id);

   /* Published, unless another thread made the same program meanwhile; a dead program in the
    * slot is replaced. */
   for (;;)
   {
      ogl_program_t *existing;
      bool published;
      quiesce_enter(&s_programs_quiesce);
      existing = (ogl_program_t*)retro_atomic_load_acquire_ptr(slot);
      if (existing && program_reference(existing))
      {
         quiesce_exit(&s_programs_quiesce);
         /* the one made first is used */
         program_discard(program);
         return existing;
      }
      published = retro_atomic_cas_ptr(slot, existing, program);
      quiesce_exit(&s_programs_quiesce);
      if (published)
         return program;
   }
}

static void program_release(ogl_program_t *program)
{
   if (retro_atomic_fetch_sub_int(&program->refs, 1) > 1)
      return;
   ogl_program_delete(program->id);
   program->id = 0;
   /* unless a newer program took its slot already */
   retro_atomic_cas_ptr(atomic_slot_map_slot(s_programs, program->key, sizeof(program->key)),
         program, NULL);
   quiesce_retire(&s_programs_quiesce, &program->node, program_free);
}

/* ---- pipelines */

static struct gfx_pipeline *ogl_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length)
{
   /* by PrimitiveType */
   static const GLenum primitives[4] = {GL_POINTS, GL_LINES, GL_TRIANGLES, GL_TRIANGLE_STRIP};
   ogl_program_t *program = program_get(config, cache_data, cache_data_length);
   ogl_pipeline_t *pipeline;
   (void)self;
   if (!program)
      return NULL;
   pipeline = (ogl_pipeline_t*)malloc(sizeof(*pipeline));
   if (!pipeline)
   {
      program_release(program);
      return NULL;
   }
   pipeline->base.config = *config;
   pipeline->program     = program;
   pipeline->primitive   = primitives[RS_PRIMITIVE(config->rasterization)];
   return &pipeline->base;
}

static void ogl_pipeline_delete(struct gfx_pipeline *base)
{
   ogl_pipeline_t *pipeline = (ogl_pipeline_t*)base;
   if (!pipeline)
      return;
   /* the next pipeline set is bound, at this one's address or not */
   ogl_forget_pipeline(base);
   /* the shaders are not the pipeline's */
   program_release(pipeline->program);
   free(pipeline);
}

static size_t ogl_pipeline_write_cache_data(const struct gfx_pipeline *base,
      gfx_cache_reserve_fn reserve, void *ctx)
{
   ogl_program_t *program = ((const ogl_pipeline_t*)base)->program;
   GLint program_size     = 0;
   GLsizei data_size      = 0;
   GLenum program_format  = 0;
   uint32_t format;
   uint8_t *data;

   /* Pipelines can share their stages. For the cache not to hold as many copies of the program,
    * it is marked once it was fetched: the cache is loaded in order, and the later pipelines of
    * the same stages find the program made. */
   if (!g_backend_info.bSupportsPipelineCacheData || program->binary_retrieved
         || !ogl_program_finish_link(program, true))
      return 0;

   glGetProgramiv(program->id, GL_PROGRAM_BINARY_LENGTH, &program_size);
   if (program_size == 0)
      return 0;

   /* any error there was is not this fetch's */
   glGetError();

   /* the format first, then the binary, which the driver writes into the store */
   data = reserve(ctx, (size_t)program_size + sizeof(format));
   if (!data)
      return 0;
   glGetProgramBinary(program->id, program_size, &data_size, &program_format,
         data + sizeof(format));
   if (glGetError() != GL_NO_ERROR || data_size == 0)
      return 0;

   format = (uint32_t)program_format;
   memcpy(data, &format, sizeof(format));
   program->binary_retrieved = true;
   return (size_t)data_size + sizeof(format);
}

static bool ogl_pipeline_is_ready(const struct gfx_pipeline *base)
{
   return ogl_program_finish_link(((const ogl_pipeline_t*)base)->program, false);
}

static bool ogl_pipeline_is_building(const struct gfx_pipeline *base)
{
   ogl_program_t *program = ((const ogl_pipeline_t*)base)->program;
   ogl_program_finish_link(program, false);
   return program->link_pending;
}

/* ---- the backend's */

void ogl_pipelines_init(void)
{
   s_programs = atomic_slot_map_new(1024);

   glGenVertexArrays(1, &s_attributeless_vao);
   /* a compatibility context wants an array buffer bound, with something in it: 16 floats is
    * an arbitrary size that may work around driver issues */
   glGenBuffers(1, &s_attributeless_vbo);
   glBindBuffer(GL_ARRAY_BUFFER, s_attributeless_vbo);
   glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * 16, NULL, GL_STATIC_DRAW);
   /* and attribute 0 defined */
   glBindVertexArray(s_attributeless_vao);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);

   ogl_program_forget();
}

void ogl_pipelines_shutdown(void)
{
   glBindVertexArray(0);
   glDeleteBuffers(1, &s_attributeless_vbo);
   glDeleteVertexArrays(1, &s_attributeless_vao);
   s_attributeless_vbo = 0;
   s_attributeless_vao = 0;
   s_last_vao          = 0;

   /* every pipeline is gone by now, and with it every program */
   atomic_slot_map_free(s_programs);
   s_programs = NULL;
   quiesce_deinit(&s_programs_quiesce);
}

void ogl_pipeline_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_vertex_format      = ogl_create_vertex_format;
   ops->create_pipeline           = ogl_create_pipeline;
   ops->vertex_format_delete      = ogl_vertex_format_delete;
   ops->pipeline_delete           = ogl_pipeline_delete;
   ops->pipeline_write_cache_data = ogl_pipeline_write_cache_data;
   ops->pipeline_is_ready         = ogl_pipeline_is_ready;
   ops->pipeline_is_building      = ogl_pipeline_is_building;
}
