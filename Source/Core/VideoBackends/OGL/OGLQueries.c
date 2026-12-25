/* Copyright 2012 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "VideoBackends/OGL/OGLQueries.h"

#include "Common/GL/GLExtensions/GLExtensions.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/VideoConfigC.h"

/* 64 was too few in SMS, 128 enough */
#define NUM_QUERIES 512u

/* The bounding box's four values */
#define NUM_BBOX_VALUES 4

struct active_query
{
   GLuint id;
   uint32_t group; /* enum gfx_query_group */
};

/* Occlusion queries: GL's sample counts, GLES's any-samples-passed, or the GLES NV extension's
 * pixel counts where it has them */
static struct
{
   /* the queries GL has yet to be asked the results of, from first on */
   struct active_query queries[NUM_QUERIES];
   uint32_t first;
   GLenum type;
   bool nv; /* GL_NV_occlusion_query_samples on GLES */
   bool made;
} s_queries;

static GLuint s_bbox_buffer;

/* ---- the queries */

static bool ogl_perf_query_initialize(struct gfx_perf_query *self)
{
   const bool is_gles = ogl_is_gles();
   uint32_t i;
   s_queries.nv    = is_gles && common_gl_extensions_supports("GL_NV_occlusion_query_samples");
   s_queries.type  = is_gles ? GL_ANY_SAMPLES_PASSED : GL_SAMPLES_PASSED;
   s_queries.first = 0;
   for (i = 0; i < NUM_QUERIES; i++)
   {
      if (s_queries.nv)
         glGenOcclusionQueriesNV(1, &s_queries.queries[i].id);
      else
         glGenQueries(1, &s_queries.queries[i].id);
   }
   s_queries.made = true;
   gfx_query_reset(self);
   return true;
}

static void ogl_perf_query_delete(struct gfx_perf_query *self)
{
   uint32_t i;
   for (i = 0; s_queries.made && i < NUM_QUERIES; i++)
   {
      if (s_queries.nv)
         glDeleteOcclusionQueriesNV(1, &s_queries.queries[i].id);
      else
         glDeleteQueries(1, &s_queries.queries[i].id);
   }
   s_queries.made = false;
   gfx_default_ops.perf_query_delete(self);
}

/* The oldest pending query's result, waited for */
static void query_flush_one(struct gfx_perf_query *self)
{
   const struct active_query *entry = &s_queries.queries[s_queries.first];
   GLuint result = 0;
   uint32_t width, height;
   uint64_t native_result;

   if (s_queries.nv)
      glGetOcclusionQueryuivNV(entry->id, GL_OCCLUSION_TEST_RESULT_HP, &result);
   else
      glGetQueryObjectuiv(entry->id, GL_QUERY_RESULT, &result);

   /* as the native EFB would have counted */
   ogl_efb_size(&width, &height);
   native_result = (uint64_t)result * GFX_NATIVE_EFB_WIDTH * GFX_NATIVE_EFB_HEIGHT
      / (width * height);
   /* and of pixels, not samples */
   if (!s_queries.nv && g_ActiveConfig.iMultisamples > 1)
      native_result /= g_ActiveConfig.iMultisamples;

   gfx_query_add_result(self, entry->group, (uint32_t)native_result);
   s_queries.first = (s_queries.first + 1) % NUM_QUERIES;
   retro_atomic_fetch_sub_int(&self->query_count, 1);
}

/* The results that are there already */
static void queries_flush_ready(struct gfx_perf_query *self)
{
   while (gfx_query_count(self) != 0)
   {
      const struct active_query *entry = &s_queries.queries[s_queries.first];
      GLuint available = GL_FALSE;
      if (s_queries.nv)
         glGetOcclusionQueryuivNV(entry->id, GL_PIXEL_COUNT_AVAILABLE_NV, &available);
      else
         glGetQueryObjectuiv(entry->id, GL_QUERY_RESULT_AVAILABLE, &available);
      if (available != GL_TRUE)
         break;
      query_flush_one(self);
   }
}

static void ogl_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   uint32_t count = gfx_query_count(self);
   struct active_query *entry;

   if (count > NUM_QUERIES / 2)
   {
      queries_flush_ready(self);
      count = gfx_query_count(self);
   }
   if (count == NUM_QUERIES)
   {
      query_flush_one(self);
      count = gfx_query_count(self);
   }
   if (!gfx_query_is_drawn(group))
      return;

   entry = &s_queries.queries[(s_queries.first + count) % NUM_QUERIES];
   if (s_queries.nv)
      glBeginOcclusionQueryNV(entry->id);
   else
      glBeginQuery(s_queries.type, entry->id);
   entry->group = group;
   retro_atomic_fetch_add_int(&self->query_count, 1);
}

static void ogl_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   (void)self;
   if (!gfx_query_is_drawn(group))
      return;
   if (s_queries.nv)
      glEndOcclusionQueryNV();
   else
      glEndQuery(s_queries.type);
}

static void ogl_reset_query(struct gfx_perf_query *self)
{
   gfx_query_reset(self);
}

static uint32_t ogl_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   return gfx_query_result(self, type);
}

static void ogl_flush_results(struct gfx_perf_query *self)
{
   while (gfx_query_count(self) != 0)
      query_flush_one(self);
}

static bool ogl_is_flushed(const struct gfx_perf_query *self)
{
   return gfx_query_count(self) == 0;
}

/* ---- the bounding box */

static bool ogl_bounding_box_initialize(struct gfx_bounding_box *self)
{
   static const int32_t initial_values[NUM_BBOX_VALUES] = {0, 0, 0, 0};
   (void)self;
   glGenBuffers(1, &s_bbox_buffer);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_bbox_buffer);
   glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(initial_values), initial_values,
         GL_DYNAMIC_DRAW);
   glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, s_bbox_buffer);
   return true;
}

static void ogl_bounding_box_delete(struct gfx_bounding_box *self)
{
   if (s_bbox_buffer)
      glDeleteBuffers(1, &s_bbox_buffer);
   s_bbox_buffer = 0;
   gfx_default_ops.bounding_box_delete(self);
}

static void ogl_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values)
{
   (void)self;
   memset(values, 0, sizeof(*values) * length);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_bbox_buffer);

   /* Reading the buffer back mapped is very slow on NVIDIA's drivers, more so the higher the
    * internal resolution, and glGetBufferSubData is not. */
   if (!driver_has_bug(DRIVER_BUG_SLOW_GETBUFFERSUBDATA) && !ogl_is_gles()
         && g_ogl_config.bSupportsImageLoadStore)
   {
      /* The CPU must not be given values the GPU has since written, and the buffer is not
       * coherent there: by ARB_debug_report it is moved from video to host memory, which would
       * be why. */
      glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
      glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(*values) * index,
            sizeof(*values) * length, values);
   }
   else
   {
      /* mapping is measurably faster on AMD's cards */
      const void *mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0,
            sizeof(*values) * NUM_BBOX_VALUES, GL_MAP_READ_BIT);
      if (mapped)
      {
         memcpy(values, (const uint8_t*)mapped + sizeof(*values) * index,
               sizeof(*values) * length);
         glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
      }
   }

   glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

static void ogl_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   (void)self;
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_bbox_buffer);
   glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(*values) * index, sizeof(*values) * length,
         values);
   glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

void ogl_queries_fill_ops(struct gfx_backend_ops *ops)
{
   ops->perf_query_initialize   = ogl_perf_query_initialize;
   ops->perf_query_delete       = ogl_perf_query_delete;
   ops->enable_query            = ogl_enable_query;
   ops->disable_query           = ogl_disable_query;
   ops->reset_query             = ogl_reset_query;
   ops->get_query_result        = ogl_get_query_result;
   ops->flush_results           = ogl_flush_results;
   ops->is_flushed              = ogl_is_flushed;
   ops->bounding_box_initialize = ogl_bounding_box_initialize;
   ops->bounding_box_delete     = ogl_bounding_box_delete;
   ops->bounding_box_read       = ogl_bounding_box_read;
   ops->bounding_box_write      = ogl_bounding_box_write;
}
