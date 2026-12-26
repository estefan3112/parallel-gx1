/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/ShaderCache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/DiskCache.h"
#include "Common/FileUtil.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Core/ConfigManager.h"
#include "VideoCommon/AsyncShaderCompiler.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/FramebufferShaderGen.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/TextureConversionShader.h"
#include "VideoCommon/TextureConverterShaderGen.h"
#include "VideoCommon/TextureFormats.h"
#include "VideoCommon/UidTable.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VideoEvents.h"

/* What compiles first: the lower, the sooner. The shader cache is compiled last, as it is the
 * least likely to be required. What a draw asked for always comes before the ubershaders that
 * wait: those are to draw for as few frames as possible, or the framerate may drop. */
#define PRIORITY_ON_DEMAND 100
#define PRIORITY_UBERSHADER 200
#define PRIORITY_SHADER_CACHE 300

/* The files of uids: what they start with, before GX_PIPELINE_UID_VERSION */
#define UID_FILE_MAGIC 0x44495550      /* PUID */
#define UBER_UID_FILE_MAGIC 0x44495555 /* UUID */
#define UID_FILE_HEADER_SIZE (2 * sizeof(u32))

/* The work items made when the cache is: what a draw's compiles take in play, which never grows
 * the pool (alloc_work) */
#define WORK_CHUNK 64
#define WORK_CHUNKS_AT_BOOT 4

#define NUM_EFB_COPY_FORMATS 16
#define NUM_PALETTE_FORMATS 3

/* What compiles: a stage's shaders, by their uid, or a pipeline */
enum work_kind
{
   VERTEX_SHADERS,
   PIXEL_SHADERS,
   UBER_VERTEX_SHADERS,
   UBER_PIXEL_SHADERS,
   GEOMETRY_SHADERS, /* never queued: built with the pipeline that needs one */
   NUM_SHADER_KINDS,
   WORK_PIPELINE = NUM_SHADER_KINDS,
   WORK_UBER_PIPELINE,
   WORK_EFB_COPY_TO_VRAM_PIPELINE,
   WORK_EFB_COPY_TO_RAM_PIPELINE
};

/* The compiler's work items. Each holds the uid of what it compiles and what it compiled; they
 * are taken from chunks kept for the cache's life, so a shader compiled while the game runs
 * allocates no item. */
union work_uid
{
   struct vertex_shader_uid_data vs;
   struct pixel_shader_uid_data ps;
   struct vertex_ubershader_uid_data uber_vs;
   struct pixel_ubershader_uid_data uber_ps;
   struct gx_pipeline_uid pipeline;
   struct gx_uber_pipeline_uid uber_pipeline;
   EFBCopyFormat efb_copy;
};

struct work_item
{
   struct async_shader_work base; /* first */
   struct gfx_shader *shader;     /* the one it compiled, owned until retrieved */
   struct gfx_pipeline *pipeline;
   enum work_kind kind;
   bool stages_ready;
   bool has_config;
   struct gfx_pipeline_config config;
   union work_uid uid;
};

struct work_chunk
{
   struct work_chunk *next;
   struct work_item items[WORK_CHUNK];
};

/* Each uid's struct gfx_shader, owned here, and whether it is compiling, and those on disk */
struct shader_table
{
   struct uid_table map;
   disk_cache_t disk;
};

static const struct shader_kind
{
   u32 stage;
   size_t uid_size;
   const char *file;
   bool per_game;
   const char *name;
} s_shader_kinds[NUM_SHADER_KINDS] = {{GFX_STAGE_VERTEX, sizeof(struct vertex_shader_uid_data),
                                            "specialized-vs", true, "Vertex shader"},
      {GFX_STAGE_PIXEL, sizeof(struct pixel_shader_uid_data), "specialized-ps", true,
            "Pixel shader"},
      {GFX_STAGE_VERTEX, sizeof(struct vertex_ubershader_uid_data), "uber-vs", false,
            "Vertex ubershader"},
      {GFX_STAGE_PIXEL, sizeof(struct pixel_ubershader_uid_data), "uber-ps", false,
            "Pixel ubershader"},
      /* shared by every game, as there aren't many variants */
      {GFX_STAGE_GEOMETRY, sizeof(struct geometry_shader_uid_data), "gs", false,
            "Geometry shader"}};

static struct
{
   bool active;
   api_type_t api_type;
   ShaderHostConfig host_config;
   /* stereo's depth copies are the first eye's */
   bool mono_depth;

   struct shader_table shaders[NUM_SHADER_KINDS];

   /* Each uid's struct gfx_pipeline, owned here, and whether it is compiling. On disk by the
    * serialized uid. */
   struct uid_table pipelines;
   struct uid_table uber_pipelines;
   disk_cache_t pipeline_disk;
   disk_cache_t uber_pipeline_disk;
   /* Those whose cache data is written once their compile, on the driver's threads, is done */
   struct uid_array unwritten_pipelines; /* struct gx_pipeline_uid */

   /* The pipelines a game drew with, compiled while it boots next time, so a draw finds its own
    * ready instead of building it on the spot: the files their uids are in, and those to add when
    * it closes, serialized */
   RFILE *uid_file;
   RFILE *uber_uid_file;
   struct uid_array new_uids;
   struct uid_array new_uber_uids;
   struct uid_table recorded_uber_uids; /* in the file, or to be added */

   struct work_item *free_work;
   struct work_chunk *work_chunks;

   struct gfx_shader *screen_quad_vs;
   struct gfx_shader *texture_copy_vs;
   struct gfx_shader *efb_copy_vs;
   struct gfx_shader *texcoord_gs;
   struct gfx_shader *color_gs;
   struct gfx_shader *texture_copy_ps;
   struct gfx_shader *color_ps;

   struct gfx_pipeline *copy_rgba8;
   struct gfx_pipeline *copy_rgba8_stereo;
   struct gfx_pipeline *efb_copy_to_vram; /* every format */
   /* by EFBCopyFormat: built, and whether one is queued or built */
   struct gfx_pipeline *efb_copy_to_vram_formats[NUM_EFB_COPY_FORMATS];
   bool efb_copy_to_vram_asked[NUM_EFB_COPY_FORMATS];
   struct gfx_pipeline *efb_copy_to_ram[NUM_EFB_COPY_FORMATS];
   struct gfx_pipeline *palette_conversions[NUM_PALETTE_FORMATS];
   struct uid_table reinterprets;     /* by u32 from, to format */
   struct uid_table decoding_shaders; /* by u32 format, palette format */

   event_hook_t frame_end_hook;
} s_cache;

static struct gfx_shader *shader_of(const struct uid_table_value *value)
{
   return (struct gfx_shader *)value->object;
}

static struct gfx_pipeline *pipeline_of(const struct uid_table_value *value)
{
   return (struct gfx_pipeline *)value->object;
}

/* Deletes every pipeline a table holds, keeping their uids as not compiling */
static void drop_pipelines(struct uid_table *pipelines)
{
   size_t cursor = 0;
   const void *key;
   struct uid_table_value *value;
   while ((value = uid_table_next(pipelines, &cursor, &key)))
   {
      gfx_pipeline_delete(pipeline_of(value));
      value->object = NULL;
      value->pending = 0;
   }
}

/* Deletes every shader a table holds, and forgets their uids */
static void drop_shaders(struct uid_table *shaders)
{
   size_t cursor = 0;
   const void *key;
   struct uid_table_value *value;
   while ((value = uid_table_next(shaders, &cursor, &key)))
      gfx_shader_delete(shader_of(value));
   uid_table_clear(shaders);
}

static void drop_shader(struct gfx_shader **shader)
{
   gfx_shader_delete(*shader);
   *shader = NULL;
}

static void drop_pipeline(struct gfx_pipeline **pipeline)
{
   gfx_pipeline_delete(*pipeline);
   *pipeline = NULL;
}

/* Marks a uid as compiling, added if it is new */
static void mark_pending(struct uid_table *table, const void *uid)
{
   struct uid_table_value *const entry = uid_table_get(table, uid);
   if (entry)
      entry->pending = 1;
}

/* Whether the backend sets some of a GX pipeline's state per draw: its pipelines are then kept
 * under the uid as the driver bugs leave it, without that state */
static bool sets_draw_state(void)
{
   return (g_backend_info.uDrawStateRasterizationBits | g_backend_info.uDrawStateDepthBits
                | g_backend_info.uDrawStateBlendingBits)
         != 0;
}

/* Edits the uid in place, for driver bugs and what else the backend is special in */
static void apply_uber_driver_bugs(struct gx_uber_pipeline_uid *uid)
{
   static bool warned_logic_op;
   if (g_backend_info.bSupportsDynamicVertexLoader)
      uid->vertex_format = NULL;

   /* With framebuffer fetch, the pixel shader does logic ops, and there is nothing to
    * approximate */
   if (uid->blending_state.logic_op_enable && !g_backend_info.bSupportsLogicOp
         && !g_backend_info.bSupportsFramebufferFetch)
   {
      if (!warned_logic_op && !blending_state_approximation_is_exact(uid->blending_state))
      {
         warned_logic_op = true;
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Approximating logic op with blending, this will produce incorrect rendering.");
      }
      blending_state_approximate_logic_op(&uid->blending_state);
   }

   if (g_backend_info.bSupportsFramebufferFetch)
   {
      /* Always blend in the shader */
      const u32 color_update = uid->blending_state.color_update;
      const u32 alpha_update = uid->blending_state.alpha_update;
      uid->blending_state.hex = 0;
      uid->blending_state.color_update = color_update;
      uid->blending_state.alpha_update = alpha_update;
      uid->ps_uid.no_dual_src = true;
   }
   else if (!g_backend_info.bSupportsDualSourceBlend
         || (driver_has_bug(DRIVER_BUG_BROKEN_DUAL_SOURCE_BLENDING)
               && !blending_state_requires_dual_src(uid->blending_state)))
   {
      uid->blending_state.use_dual_src = false;
      uid->ps_uid.no_dual_src = true;
   }

   if (video_config_vs_line_point_expand(&g_ActiveConfig))
   {
      /* All primitives are expanded to triangles in the vertex shader */
      const PrimitiveType primitive = g_backend_info.bSupportsPrimitiveRestart ?
            PRIMITIVE_TYPE_TRIANGLE_STRIP :
            PRIMITIVE_TYPE_TRIANGLES;
      uid->rasterization_state.primitive = primitive;
      uid->gs_uid.primitive_type = primitive;
   }
}

/* Takes the state the backend sets per draw out of a key's, and hands out the whole of it */
static void split_draw_state(RasterizationState *rasterization, DepthState *depth,
      BlendingState *blending, struct gx_draw_state *draw_state)
{
   if (draw_state)
   {
      draw_state->rasterization = *rasterization;
      draw_state->depth = *depth;
      draw_state->blending = *blending;
   }
   rasterization->hex &= ~g_backend_info.uDrawStateRasterizationBits;
   depth->hex &= ~g_backend_info.uDrawStateDepthBits;
   blending->hex &= ~g_backend_info.uDrawStateBlendingBits;
}

/* The key an ubershader pipeline for uid is kept under and built from, padding and all: the uid
 * as the driver bugs leave it, without the pixel shader bits the shader does not read, so those
 * built alike are one. Where the backend sets some of its state per draw, the key is without that
 * state too, and draw_state gets the state the draws are in. */
static void uber_pipeline_key(const struct gx_uber_pipeline_uid *uid,
      struct gx_uber_pipeline_uid *key, struct gx_draw_state *draw_state)
{
   /* copied byte for byte, padding and all, as the key compares */
   memcpy(key, uid, sizeof(*key));
   apply_uber_driver_bugs(key);
   uber_pixel_shader_uid_clear_unused(&key->ps_uid, s_cache.api_type, &s_cache.host_config);
   /* Where ubershaders draw only until the specialized pipeline is built, one sized for every
    * texgen (8) draws them all: the pixel shader reads the draw's count from its uniforms. */
   if (g_ActiveConfig.iShaderCompilationMode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS)
   {
      key->vs_uid.num_texgens = 8;
      key->ps_uid.num_texgens = 8;
      key->gs_uid.numTexGens = 8;
   }
   split_draw_state(&key->rasterization_state, &key->depth_state, &key->blending_state, draw_state);
}

/* The key a specialized pipeline for uid is kept under, as uber_pipeline_key: where the backend
 * sets some of its state per draw, the uid as the driver bugs leave it, without that state and
 * the pixel shader bits the shader does not read, and the state the draws are in */
static void pipeline_key(const struct gx_pipeline_uid *uid, struct gx_pipeline_uid *key,
      struct gx_draw_state *draw_state)
{
   /* copied byte for byte, padding and all, as the key compares */
   memcpy(key, uid, sizeof(*key));
   if (!sets_draw_state())
      return;
   gx_pipeline_uid_apply_driver_bugs(key);
   pixel_shader_uid_clear_unused(&key->ps_uid, s_cache.api_type, &s_cache.host_config);
   split_draw_state(&key->rasterization_state, &key->depth_state, &key->blending_state, draw_state);
}

/* The uid a specialized pipeline kept under key is built from */
static void pipeline_build_uid(const struct gx_pipeline_uid *key, struct gx_pipeline_uid *uid)
{
   memcpy(uid, key, sizeof(*uid));
   if (!sets_draw_state())
      gx_pipeline_uid_apply_driver_bugs(uid);
}

/* The uids as they are on disk, every byte of padding zero */
static void serialize_uid(
      const struct gx_pipeline_uid *uid, struct gx_pipeline_uid_serialized *serialized)
{
   memset(serialized, 0, sizeof(*serialized));
   if (uid->vertex_format)
      serialized->vertex_decl = uid->vertex_format->decl;
   serialized->vs_uid = uid->vs_uid;
   serialized->gs_uid = uid->gs_uid;
   serialized->ps_uid = uid->ps_uid;
   serialized->rasterization_state_bits = uid->rasterization_state.hex;
   serialized->depth_state_bits = uid->depth_state.hex;
   serialized->blending_state_bits = uid->blending_state.hex;
}

static void serialize_uber_uid(
      const struct gx_uber_pipeline_uid *uid, struct gx_uber_pipeline_uid_serialized *serialized)
{
   memset(serialized, 0, sizeof(*serialized));
   /* one may have none: its shader reads the vertices itself */
   if (uid->vertex_format)
      serialized->vertex_decl = uid->vertex_format->decl;
   serialized->vs_uid = uid->vs_uid;
   serialized->gs_uid = uid->gs_uid;
   serialized->ps_uid = uid->ps_uid;
   serialized->rasterization_state_bits = uid->rasterization_state.hex;
   serialized->depth_state_bits = uid->depth_state.hex;
   serialized->blending_state_bits = uid->blending_state.hex;
}

static const struct gfx_vertex_format *serialized_format(const struct gfx_vertex_decl *decl)
{
   return decl->stride ? vlm_get_or_create_matching_format(decl) : NULL;
}

static void unserialize_uid(
      const struct gx_pipeline_uid_serialized *serialized, struct gx_pipeline_uid *uid)
{
   const struct gfx_vertex_decl decl = serialized->vertex_decl;
   memset(uid, 0, sizeof(*uid));
   uid->vertex_format = serialized_format(&decl);
   uid->vs_uid = serialized->vs_uid;
   uid->gs_uid = serialized->gs_uid;
   uid->ps_uid = serialized->ps_uid;
   uid->rasterization_state.hex = serialized->rasterization_state_bits;
   uid->depth_state.hex = serialized->depth_state_bits;
   uid->blending_state.hex = serialized->blending_state_bits;
}

static void unserialize_uber_uid(
      const struct gx_uber_pipeline_uid_serialized *serialized, struct gx_uber_pipeline_uid *uid)
{
   const struct gfx_vertex_decl decl = serialized->vertex_decl;
   memset(uid, 0, sizeof(*uid));
   uid->vertex_format = serialized_format(&decl);
   uid->vs_uid = serialized->vs_uid;
   uid->gs_uid = serialized->gs_uid;
   uid->ps_uid = serialized->ps_uid;
   uid->rasterization_state.hex = serialized->rasterization_state_bits;
   uid->depth_state.hex = serialized->depth_state_bits;
   uid->blending_state.hex = serialized->blending_state_bits;
}

/* Recorded, to be built before the game starts next time. Written when the file closes, which
 * keeps the disk off the draws. */
static void record_pipeline_uid(const struct gx_pipeline_uid *uid)
{
   struct gx_pipeline_uid_serialized serialized;
   if (!s_cache.uid_file)
      return;
   serialize_uid(uid, &serialized);
   uid_array_push(&s_cache.new_uids, &serialized);
}

static void record_uber_pipeline_uid(const struct gx_uber_pipeline_uid *uid)
{
   struct gx_uber_pipeline_uid_serialized serialized;
   serialize_uber_uid(uid, &serialized);
   uid_array_push(&s_cache.new_uber_uids, &serialized);
   uid_table_get(&s_cache.recorded_uber_uids, uid);
}

/* Compiles a shader, on any thread */
static struct gfx_shader *compile_shader(enum work_kind kind, const void *uid)
{
   const struct shader_kind *const info = &s_shader_kinds[kind];
   shader_build_fn build;
   const void *args;
   struct vertex_shader_args vs;
   struct pixel_shader_args ps;
   struct uber_vertex_shader_args uber_vs;
   struct uber_pixel_shader_args uber_ps;
   struct geometry_shader_args gs;

   switch (kind)
   {
      case VERTEX_SHADERS:
         vs.host_config = &s_cache.host_config;
         vs.uid_data = (const struct vertex_shader_uid_data *)uid;
         vs.api_type = s_cache.api_type;
         build = vertex_shader_build;
         args = &vs;
         break;
      case PIXEL_SHADERS:
         ps.host_config = &s_cache.host_config;
         ps.uid_data = (const struct pixel_shader_uid_data *)uid;
         ps.api_type = s_cache.api_type;
         build = pixel_shader_build;
         args = &ps;
         break;
      case UBER_VERTEX_SHADERS:
         uber_vs.host_config = &s_cache.host_config;
         uber_vs.uid_data = (const struct vertex_ubershader_uid_data *)uid;
         uber_vs.api_type = s_cache.api_type;
         build = uber_vertex_shader_build;
         args = &uber_vs;
         break;
      case UBER_PIXEL_SHADERS:
         uber_ps.host_config = &s_cache.host_config;
         uber_ps.uid_data = (const struct pixel_ubershader_uid_data *)uid;
         uber_ps.api_type = s_cache.api_type;
         build = uber_pixel_shader_build;
         args = &uber_ps;
         break;
      case GEOMETRY_SHADERS:
         gs.host_config = &s_cache.host_config;
         gs.uid_data = (const struct geometry_shader_uid_data *)uid;
         gs.api_type = s_cache.api_type;
         build = geometry_shader_build;
         args = &gs;
         break;
      default:
         return NULL;
   }
   return gfx_create_shader_from_build(info->stage, build, args, info->name);
}

/* Keeps a shader, or that it failed, under uid; the table holds it from then on */
static const struct gfx_shader *keep_shader(
      enum work_kind kind, const void *uid, struct gfx_shader *shader)
{
   struct shader_table *const table = &s_cache.shaders[kind];
   struct uid_table_value *const entry = uid_table_get(&table->map, uid);
   if (!entry)
   {
      gfx_shader_delete(shader);
      return NULL;
   }
   entry->pending = 0;

   /* one that is there already stays */
   if (entry->object)
      gfx_shader_delete(shader);
   else if (shader)
   {
      if (g_ActiveConfig.bShaderCache && g_backend_info.bSupportsShaderBinaries)
      {
         size_t size;
         const u8 *const binary = gfx_shader_get_binary(shader, &size);
         if (size)
            disk_cache_append_borrowed(&table->disk, uid, binary, (u32)size);
      }
      entry->object = shader;
   }
   return shader_of(entry);
}

/* The shader for uid, compiled on the spot where it is not there; NULL when it failed */
static const struct gfx_shader *shader_for(enum work_kind kind, const void *uid)
{
   const struct uid_table_value *const found = uid_table_find(&s_cache.shaders[kind].map, uid);
   if (found && !found->pending)
      return shader_of(found);
   return keep_shader(kind, uid, compile_shader(kind, uid));
}

static bool copies_with_geometry_shader(void)
{
   return s_cache.host_config.backend_geometry_shaders && s_cache.host_config.stereo;
}

/* What the pipelines for the game's draws are built with; false when a shader fails */
static bool fill_gx_config(struct gfx_pipeline_config *config,
      const struct gfx_vertex_format *vertex_format, const struct gfx_shader *vs,
      const struct gfx_shader *ps, const struct geometry_shader_uid_data *gs_uid, u32 usage)
{
   const struct gfx_shader *gs = NULL;
   if (!vs || !ps)
      return false;
   if (s_cache.host_config.backend_geometry_shaders && !geometry_shader_is_passthrough(gs_uid))
   {
      gs = shader_for(GEOMETRY_SHADERS, gs_uid);
      if (!gs)
         return false;
   }
   config->vertex_format = vertex_format;
   config->vertex_shader = vs;
   config->geometry_shader = gs;
   config->pixel_shader = ps;
   config->framebuffer = fbm_framebuffer_state().hex;
   config->usage = usage;
   return true;
}

static bool pipeline_config(const struct gx_pipeline_uid *key, struct gfx_pipeline_config *config)
{
   struct gx_pipeline_uid uid;
   struct pixel_shader_uid_data ps_uid;
   const struct gfx_shader *vs;
   const struct gfx_shader *ps;

   pipeline_build_uid(key, &uid);
   memcpy(&ps_uid, &uid.ps_uid, sizeof(ps_uid));
   pixel_shader_uid_clear_unused(&ps_uid, s_cache.api_type, &s_cache.host_config);

   vs = shader_for(VERTEX_SHADERS, &uid.vs_uid);
   ps = shader_for(PIXEL_SHADERS, &ps_uid);

   config->rasterization = uid.rasterization_state.hex;
   config->depth = uid.depth_state.hex;
   config->blending = uid.blending_state.hex;
   return fill_gx_config(config, uid.vertex_format, vs, ps, &uid.gs_uid, GFX_PIPELINE_GX);
}

static bool uber_pipeline_config(
      const struct gx_uber_pipeline_uid *key, struct gfx_pipeline_config *config)
{
   const struct gfx_shader *const vs = shader_for(UBER_VERTEX_SHADERS, &key->vs_uid);
   const struct gfx_shader *const ps = shader_for(UBER_PIXEL_SHADERS, &key->ps_uid);

   config->rasterization = key->rasterization_state.hex;
   config->depth = key->depth_state.hex;
   config->blending = key->blending_state.hex;
   return fill_gx_config(config, key->vertex_format, vs, ps, &key->gs_uid, GFX_PIPELINE_GX_UBER);
}

/* Room in a pipeline disk cache for a backend to write its cache data into */
static u8 *reserve_cache_data(void *disk, size_t size)
{
   return disk_cache_append_begin((disk_cache_t *)disk, size);
}

static void write_pipeline_cache_data(
      const struct gx_pipeline_uid *key, const struct gfx_pipeline *pipeline)
{
   const size_t size = gfx_pipeline_write_cache_data(
         pipeline, reserve_cache_data, &s_cache.pipeline_disk);
   if (size)
   {
      struct gx_pipeline_uid_serialized serialized;
      serialize_uid(key, &serialized);
      disk_cache_append_end(&s_cache.pipeline_disk, &serialized, (u32)size);
   }
}

static void write_uber_pipeline_cache_data(
      const struct gx_uber_pipeline_uid *key, const struct gfx_pipeline *pipeline)
{
   const size_t size = gfx_pipeline_write_cache_data(
         pipeline, reserve_cache_data, &s_cache.uber_pipeline_disk);
   if (size)
   {
      struct gx_uber_pipeline_uid_serialized serialized;
      serialize_uber_uid(key, &serialized);
      disk_cache_append_end(&s_cache.uber_pipeline_disk, &serialized, (u32)size);
   }
}

/* Keeps a pipeline, or that it failed, under key; the table holds it from then on. Whether it is
 * one to write to disk. */
static bool keep_gx_pipeline(struct uid_table *table, const void *key,
      struct gfx_pipeline *pipeline, const struct gfx_pipeline **kept)
{
   struct uid_table_value *const entry = uid_table_get(table, key);
   *kept = NULL;
   if (!entry)
   {
      gfx_pipeline_delete(pipeline);
      return false;
   }
   entry->pending = 0;
   /* one that is there already stays */
   if (entry->object)
   {
      gfx_pipeline_delete(pipeline);
      pipeline = NULL;
   }
   else
      entry->object = pipeline;
   *kept = pipeline_of(entry);
   return pipeline && g_ActiveConfig.bShaderCache;
}

static const struct gfx_pipeline *keep_pipeline(
      const struct gx_pipeline_uid *key, struct gfx_pipeline *pipeline)
{
   const struct gfx_pipeline *kept;
   if (keep_gx_pipeline(&s_cache.pipelines, key, pipeline, &kept))
   {
      /* its data is there to read once the driver is done with it */
      if (gfx_pipeline_is_building(kept))
         uid_array_push(&s_cache.unwritten_pipelines, key);
      else
         write_pipeline_cache_data(key, kept);
   }
   return kept;
}

static const struct gfx_pipeline *keep_uber_pipeline(
      const struct gx_uber_pipeline_uid *key, struct gfx_pipeline *pipeline)
{
   const struct gfx_pipeline *kept;
   if (keep_gx_pipeline(&s_cache.uber_pipelines, key, pipeline, &kept))
      write_uber_pipeline_cache_data(key, kept);
   return kept;
}

/* What utility drawing's pipelines are built with, to an RGBA8 texture */
static void utility_config(struct gfx_pipeline_config *config, const struct gfx_shader *vs,
      const struct gfx_shader *gs, const struct gfx_shader *ps)
{
   config->vertex_format = NULL;
   config->vertex_shader = vs;
   config->geometry_shader = gs;
   config->pixel_shader = ps;
   config->rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
   config->depth = depth_state_no_test().hex;
   config->blending = blending_state_no_blend().hex;
   config->framebuffer = framebuffer_state_rgba8().hex;
   config->usage = GFX_PIPELINE_UTILITY;
}

/* A pipeline built with a shader of its own, which goes once it is built */
static struct gfx_pipeline *build_pipeline_once(
      const struct gfx_pipeline_config *config, struct gfx_shader *shader)
{
   struct gfx_pipeline *const pipeline = gfx_create_pipeline(config, NULL, 0);
   gfx_shader_delete(shader);
   return pipeline;
}

/* On any thread; format NULL for the pipeline for every format */
static struct gfx_pipeline *compile_efb_copy_to_vram(const EFBCopyFormat *format)
{
   struct efb_copy_args args;
   struct gfx_shader *shader;
   struct gfx_pipeline_config config;
   args.format = format;
   args.mono_depth = s_cache.mono_depth;
   shader = gfx_create_shader_from_build(
         GFX_STAGE_PIXEL, efb_copy_pixel_shader_build, &args, "EFB copy to VRAM pixel shader");
   if (!shader)
      return NULL;
   utility_config(&config, s_cache.efb_copy_vs,
         copies_with_geometry_shader() ? s_cache.texcoord_gs : NULL, shader);
   return build_pipeline_once(&config, shader);
}

/* On any thread */
static struct gfx_pipeline *compile_efb_copy_to_ram(EFBCopyFormat format)
{
   struct efb_encoding_args args;
   struct gfx_shader *shader;
   struct gfx_pipeline_config config;
   args.format = format;
   args.api_type = s_cache.api_type;
   shader = gfx_create_shader_from_build(
         GFX_STAGE_PIXEL, efb_encoding_shader_build, &args, "EFB copy to RAM pixel shader");
   if (!shader)
      return NULL;
   utility_config(&config, s_cache.screen_quad_vs, NULL, shader);
   config.framebuffer = framebuffer_state_color(GFX_TEXFMT_BGRA8).hex;
   return build_pipeline_once(&config, shader);
}

/* Another chunk of free work items; false out of memory */
static bool grow_work(void)
{
   struct work_chunk *const chunk = (struct work_chunk *)calloc(1, sizeof(*chunk));
   size_t i;
   if (!chunk)
      return false;
   chunk->next = s_cache.work_chunks;
   s_cache.work_chunks = chunk;
   for (i = 0; i < WORK_CHUNK; i++)
   {
      chunk->items[i].base.link.next = (mpsc_stack_node_t *)s_cache.free_work;
      s_cache.free_work = &chunk->items[i];
   }
   return true;
}

static void release_work(struct work_item *item)
{
   item->base.link.next = (mpsc_stack_node_t *)s_cache.free_work;
   s_cache.free_work = item;
}

static void queue_shader(enum work_kind kind, const void *uid, u32 priority);

/* Queues an item. A pipeline's stages are queued with it where nothing asked for them yet: until
 * they are there, the item does nothing but come back at the next retrieval. */
static void queue_work(struct work_item *item)
{
   const u32 priority = item->base.priority;
   enum work_kind vs_kind;
   enum work_kind ps_kind;
   const void *vs_uid;
   const void *ps_uid;
   struct gx_pipeline_uid built;

   if (item->kind == WORK_PIPELINE)
   {
      pipeline_build_uid(&item->uid.pipeline, &built);
      pixel_shader_uid_clear_unused(&built.ps_uid, s_cache.api_type, &s_cache.host_config);
      vs_kind = VERTEX_SHADERS;
      ps_kind = PIXEL_SHADERS;
      vs_uid = &built.vs_uid;
      ps_uid = &built.ps_uid;
   }
   else if (item->kind == WORK_UBER_PIPELINE)
   {
      vs_kind = UBER_VERTEX_SHADERS;
      ps_kind = UBER_PIXEL_SHADERS;
      vs_uid = &item->uid.uber_pipeline.vs_uid;
      ps_uid = &item->uid.uber_pipeline.ps_uid;
   }
   else
   {
      async_shader_compiler_queue(&item->base, priority);
      return;
   }

   {
      const struct uid_table_value *const vs = uid_table_find(
            &s_cache.shaders[vs_kind].map, vs_uid);
      const struct uid_table_value *const ps = uid_table_find(
            &s_cache.shaders[ps_kind].map, ps_uid);
      item->stages_ready = vs && !vs->pending && ps && !ps->pending;
      item->has_config = false;
      if (!vs)
         queue_shader(vs_kind, vs_uid, priority);
      if (!ps)
         queue_shader(ps_kind, ps_uid, priority);
   }
   if (item->stages_ready)
   {
      item->has_config = item->kind == WORK_PIPELINE ?
            pipeline_config(&item->uid.pipeline, &item->config) :
            uber_pipeline_config(&item->uid.uber_pipeline, &item->config);
   }
   async_shader_compiler_queue(&item->base, priority);
}

/* On a worker, or on the video thread */
static void work_compile(struct async_shader_work *work)
{
   struct work_item *const item = (struct work_item *)work;
   switch (item->kind)
   {
      case WORK_PIPELINE:
      case WORK_UBER_PIPELINE:
         if (item->has_config)
            item->pipeline = gfx_create_pipeline(&item->config, NULL, 0);
         break;
      case WORK_EFB_COPY_TO_VRAM_PIPELINE:
         item->pipeline = compile_efb_copy_to_vram(&item->uid.efb_copy);
         break;
      case WORK_EFB_COPY_TO_RAM_PIPELINE:
         item->pipeline = compile_efb_copy_to_ram(item->uid.efb_copy);
         break;
      default:
         item->shader = compile_shader(item->kind, &item->uid);
         break;
   }
}

static void work_retrieve(struct async_shader_work *work)
{
   struct work_item *const item = (struct work_item *)work;
   struct gfx_pipeline *const pipeline = item->pipeline;
   struct gfx_shader *const shader = item->shader;
   item->pipeline = NULL;
   item->shader = NULL;
   if (!item->stages_ready)
   {
      /* Queued again, with the stages compiled since */
      queue_work(item);
      return;
   }
   switch (item->kind)
   {
      case WORK_PIPELINE:
         keep_pipeline(&item->uid.pipeline, pipeline);
         break;
      case WORK_UBER_PIPELINE:
         keep_uber_pipeline(&item->uid.uber_pipeline, pipeline);
         break;
      case WORK_EFB_COPY_TO_VRAM_PIPELINE:
         /* one that failed leaves the one for every format drawing */
         s_cache.efb_copy_to_vram_formats[item->uid.efb_copy % NUM_EFB_COPY_FORMATS] = pipeline;
         break;
      case WORK_EFB_COPY_TO_RAM_PIPELINE:
      {
         /* a copy may have built it first, on the spot */
         struct gfx_pipeline **const slot =
               &s_cache.efb_copy_to_ram[item->uid.efb_copy % NUM_EFB_COPY_FORMATS];
         if (*slot)
            gfx_pipeline_delete(pipeline);
         else
            *slot = pipeline;
         break;
      }
      default:
         keep_shader(item->kind, &item->uid, shader);
         break;
   }
   release_work(item);
}

static void work_discard(struct async_shader_work *work)
{
   struct work_item *const item = (struct work_item *)work;
   drop_pipeline(&item->pipeline);
   drop_shader(&item->shader);
   release_work(item);
}

/* A free work item for a uid; NULL when there is none to give. A draw's compiles (those on demand,
 * and the stages their pipelines need) never grow the pool: with every item in flight, the draw
 * goes on with the pipeline it has and asks again on a later one. Precompiling grows it. */
static struct work_item *alloc_work(
      enum work_kind kind, const void *uid, size_t uid_size, u32 priority)
{
   struct work_item *item;
   if (!s_cache.free_work && (priority == PRIORITY_ON_DEMAND || !grow_work()))
      return NULL;
   item = s_cache.free_work;
   s_cache.free_work = (struct work_item *)item->base.link.next;
   item->base.compile = work_compile;
   item->base.retrieve = work_retrieve;
   item->base.discard = work_discard;
   item->base.priority = priority;
   item->shader = NULL;
   item->pipeline = NULL;
   item->kind = kind;
   item->stages_ready = true;
   item->has_config = false;
   memcpy(&item->uid, uid, uid_size);
   return item;
}

static void queue_shader(enum work_kind kind, const void *uid, u32 priority)
{
   struct work_item *const item = alloc_work(kind, uid, s_shader_kinds[kind].uid_size, priority);
   if (!item)
      return;
   mark_pending(&s_cache.shaders[kind].map, uid);
   queue_work(item);
}

/* false when no work item was free to queue it with */
static bool queue_pipeline(const struct gx_pipeline_uid *key, u32 priority)
{
   struct work_item *const item = alloc_work(WORK_PIPELINE, key, sizeof(*key), priority);
   if (!item)
      return false;
   mark_pending(&s_cache.pipelines, key);
   queue_work(item);
   return true;
}

static void queue_uber_pipeline(const struct gx_uber_pipeline_uid *key, u32 priority)
{
   struct work_item *const item = alloc_work(WORK_UBER_PIPELINE, key, sizeof(*key), priority);
   if (!item)
      return;
   mark_pending(&s_cache.uber_pipelines, key);
   queue_work(item);
}

/* Where copies to RAM may be made, every format's encoder is built on the workers before the
 * game starts: a copy to RAM has no other pipeline to draw with while one builds. Whether any was
 * queued, to wait for. */
static bool queue_efb_copy_to_ram_pipelines(void)
{
   static const EFBCopyFormat formats[] = {EFB_COPY_FORMAT_R4, EFB_COPY_FORMAT_R8_0X1,
         EFB_COPY_FORMAT_RA4, EFB_COPY_FORMAT_RA8, EFB_COPY_FORMAT_RGB565, EFB_COPY_FORMAT_RGB5A3,
         EFB_COPY_FORMAT_RGBA8, EFB_COPY_FORMAT_A8, EFB_COPY_FORMAT_R8, EFB_COPY_FORMAT_G8,
         EFB_COPY_FORMAT_B8, EFB_COPY_FORMAT_RG8, EFB_COPY_FORMAT_GB8, EFB_COPY_FORMAT_XFB};
   bool queued = false;
   size_t i;

   if ((g_ActiveConfig.bSkipEFBCopyToRam && g_ActiveConfig.bSkipXFBCopyToRam)
         || !async_shader_compiler_has_workers())
      return false;
   for (i = 0; i < ARRAY_SIZE(formats); i++)
   {
      struct work_item *item;
      if (s_cache.efb_copy_to_ram[formats[i] % NUM_EFB_COPY_FORMATS])
         continue;
      item = alloc_work(
            WORK_EFB_COPY_TO_RAM_PIPELINE, &formats[i], sizeof(formats[i]), PRIORITY_SHADER_CACHE);
      if (!item)
         break;
      queue_work(item);
      queued = true;
   }
   return queued;
}

/* The ubershader pipelines known and neither built nor being built. Queuing one marks it: no uid
 * is added meanwhile. */
static void queue_missing_uber_pipelines(void)
{
   size_t cursor = 0;
   const void *key;
   struct uid_table_value *value;
   while ((value = uid_table_next(&s_cache.uber_pipelines, &cursor, &key)))
   {
      if (!value->object && !value->pending)
         queue_uber_pipeline((const struct gx_uber_pipeline_uid *)key, PRIORITY_UBERSHADER);
   }
}

/* Every pipeline known and not built */
static void queue_missing_pipelines(void)
{
   size_t cursor = 0;
   const void *key;
   struct uid_table_value *value;
   while ((value = uid_table_next(&s_cache.pipelines, &cursor, &key)))
   {
      if (!value->object)
         queue_pipeline((const struct gx_pipeline_uid *)key, PRIORITY_SHADER_CACHE);
   }
   cursor = 0;
   while ((value = uid_table_next(&s_cache.uber_pipelines, &cursor, &key)))
   {
      if (!value->object)
         queue_uber_pipeline((const struct gx_uber_pipeline_uid *)key, PRIORITY_UBERSHADER);
   }
}

/* A shader read from disk */
static void read_shader(void *user, const void *key, const u8 *value, u32 value_size)
{
   const enum work_kind kind = *(const enum work_kind *)user;
   union work_uid uid; /* the key is aligned for nothing */
   struct uid_table_value *entry;
   struct gfx_shader *const shader = gfx_create_shader_from_binary(
         s_shader_kinds[kind].stage, value, value_size, NULL);
   if (!shader)
      return;
   memcpy(&uid, key, s_shader_kinds[kind].uid_size);
   entry = uid_table_get(&s_cache.shaders[kind].map, &uid);
   if (!entry)
   {
      gfx_shader_delete(shader);
      return;
   }
   gfx_shader_delete(shader_of(entry));
   entry->object = shader;
   entry->pending = 0;
}

static void load_shaders(enum work_kind kind)
{
   char filename[PATH_MAX_LENGTH];
   u32 count;
   shader_cache_file_name(filename, sizeof(filename), s_cache.api_type, s_shader_kinds[kind].file,
         s_shader_kinds[kind].per_game, true);
   count = disk_cache_open(&s_cache.shaders[kind].disk, filename, read_shader, &kind);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Loaded %u cached shaders from %s", count, filename);
}

/* Keeps a pipeline built with what was read from disk; false when it failed, which it all does
 * where the driver or the system changed */
static bool keep_read_pipeline(struct uid_table *table, const void *uid,
      const struct gfx_pipeline_config *config, const u8 *value, u32 value_size)
{
   struct uid_table_value *entry;
   struct gfx_pipeline *const pipeline = gfx_create_pipeline(config, value, value_size);
   if (!pipeline)
      return false;
   entry = uid_table_get(table, uid);
   if (!entry)
   {
      gfx_pipeline_delete(pipeline);
      return true;
   }
   entry->object = pipeline;
   entry->pending = 0;
   return true;
}

static void read_pipeline(void *user, const void *key, const u8 *value, u32 value_size)
{
   bool *const failed = (bool *)user;
   struct gx_pipeline_uid uid;
   struct gfx_pipeline_config config;
   /* one byte aligned, as its key in the file */
   unserialize_uid((const struct gx_pipeline_uid_serialized *)key, &uid);
   if (*failed || uid_table_find(&s_cache.pipelines, &uid) || !pipeline_config(&uid, &config))
      return;
   *failed = !keep_read_pipeline(&s_cache.pipelines, &uid, &config, value, value_size);
}

static void read_uber_pipeline(void *user, const void *key, const u8 *value, u32 value_size)
{
   bool *const failed = (bool *)user;
   struct gx_uber_pipeline_uid uid;
   struct gfx_pipeline_config config;
   unserialize_uber_uid((const struct gx_uber_pipeline_uid_serialized *)key, &uid);
   if (*failed || uid_table_find(&s_cache.uber_pipelines, &uid)
         || !uber_pipeline_config(&uid, &config))
      return;
   *failed = !keep_read_pipeline(&s_cache.uber_pipelines, &uid, &config, value, value_size);
}

static void load_pipelines(
      disk_cache_t *disk, disk_cache_read_fn read, const char *type, bool per_game)
{
   char filename[PATH_MAX_LENGTH];
   u32 count;
   bool failed = false;
   shader_cache_file_name(filename, sizeof(filename), s_cache.api_type, type, per_game, true);
   count = disk_cache_open(disk, filename, read, &failed);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Loaded %u cached pipelines from %s", count, filename);

   /* One that fails is likely the doing of another driver version or system configuration. When
    * the uid cache comes to the pipeline later on, it is written again, and there is no use in
    * the old data: the file is made anew. */
   if (failed)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to load one or more pipelines from cache '%s'. Discarding.", filename);
      disk_cache_close(disk);
      common_file_delete(filename);
      disk_cache_open(disk, filename, read, &failed);
   }
}

static void load_caches(void)
{
   if (g_backend_info.bSupportsShaderBinaries)
   {
      load_shaders(UBER_VERTEX_SHADERS);
      load_shaders(UBER_PIXEL_SHADERS);
      if (s_cache.host_config.backend_geometry_shaders)
         load_shaders(GEOMETRY_SHADERS);
      load_shaders(VERTEX_SHADERS);
      load_shaders(PIXEL_SHADERS);
   }

   if (g_backend_info.bSupportsPipelineCacheData)
   {
      load_pipelines(&s_cache.pipeline_disk, read_pipeline, "specialized-pipeline", true);
      load_pipelines(&s_cache.uber_pipeline_disk, read_uber_pipeline, "uber-pipeline", false);
   }
}

static void clear_caches(void)
{
   size_t i;

   uid_array_clear(&s_cache.unwritten_pipelines);
   disk_cache_close(&s_cache.pipeline_disk);
   drop_pipelines(&s_cache.pipelines);
   disk_cache_close(&s_cache.uber_pipeline_disk);
   drop_pipelines(&s_cache.uber_pipelines);
   for (i = 0; i < NUM_SHADER_KINDS; i++)
   {
      /* first: it writes binaries the shaders own */
      disk_cache_close(&s_cache.shaders[i].disk);
      drop_shaders(&s_cache.shaders[i].map);
   }

   drop_shader(&s_cache.screen_quad_vs);
   drop_shader(&s_cache.texture_copy_vs);
   drop_shader(&s_cache.efb_copy_vs);
   drop_shader(&s_cache.texcoord_gs);
   drop_shader(&s_cache.color_gs);
   drop_shader(&s_cache.texture_copy_ps);
   drop_shader(&s_cache.color_ps);

   drop_pipeline(&s_cache.copy_rgba8);
   drop_pipeline(&s_cache.copy_rgba8_stereo);
   drop_pipeline(&s_cache.efb_copy_to_vram);
   for (i = 0; i < NUM_EFB_COPY_FORMATS; i++)
   {
      drop_pipeline(&s_cache.efb_copy_to_vram_formats[i]);
      s_cache.efb_copy_to_vram_asked[i] = false;
      drop_pipeline(&s_cache.efb_copy_to_ram[i]);
   }
   for (i = 0; i < NUM_PALETTE_FORMATS; i++)
      drop_pipeline(&s_cache.palette_conversions[i]);
   drop_pipelines(&s_cache.reinterprets);
   uid_table_clear(&s_cache.reinterprets);
   drop_shaders(&s_cache.decoding_shaders);
}

/* A uid read from its file: the pipeline is known, and compiled later */
static void add_uid(const void *data)
{
   struct gx_pipeline_uid uid;
   struct gx_pipeline_uid key;
   unserialize_uid((const struct gx_pipeline_uid_serialized *)data, &uid);
   pipeline_key(&uid, &key, NULL);
   uid_table_get(&s_cache.pipelines, &key);
}

static void add_uber_uid(const void *data)
{
   struct gx_uber_pipeline_uid uid;
   struct gx_uber_pipeline_uid key;
   unserialize_uber_uid((const struct gx_uber_pipeline_uid_serialized *)data, &uid);
   uber_pipeline_key(&uid, &key, NULL);
   uid_table_get(&s_cache.uber_pipelines, &key);
   uid_table_get(&s_cache.recorded_uber_uids, &uid);
}

static void uid_file_name(char *out, size_t size, const char *extension)
{
   char game_id[CORE_GAME_ID_SIZE];
   core_config_game_id(game_id, sizeof(game_id));
   snprintf(out, size, "%s%s%s", common_file_user_path(D_CACHE_IDX), game_id, extension);
}

/* Reads the uids of a file, and leaves it open to add to; NULL where it is not there or not whole.
 * A size that does not fit means that it is corrupted, and its uids may be garbage. */
static RFILE *read_uid_file(
      const char *filename, u32 magic, size_t uid_size, void (*add)(const void *uid))
{
   RFILE *const file = rfile_open(filename, "rb+");
   u32 header[2];
   union
   {
      struct gx_pipeline_uid_serialized specialized;
      struct gx_uber_pipeline_uid_serialized uber;
   } uid;

   if (rfile_read(file, header, sizeof(header)) && header[0] == magic
         && header[1] == GX_PIPELINE_UID_VERSION)
   {
      const u64 size = rfile_size(file);
      const u64 count = (size - UID_FILE_HEADER_SIZE) / uid_size;
      u64 i = 0;
      if (size == count * uid_size + UID_FILE_HEADER_SIZE)
      {
         while (i < count && rfile_read(file, &uid, uid_size))
         {
            add(&uid);
            i++;
         }
         /* open for reading and writing, it has to be told where to write */
         if (i == count && rfile_seek(file, (s64)size, RETRO_VFS_SEEK_POSITION_START))
            return file;
      }
   }
   rfile_close(file);
   return NULL;
}

static RFILE *make_uid_file(const char *filename, u32 magic)
{
   RFILE *const file = rfile_open(filename, "wb");
   u32 header[2];
   header[0] = magic;
   header[1] = GX_PIPELINE_UID_VERSION;
   rfile_write(file, header, sizeof(header));
   return file;
}

static void load_uids(void)
{
   char filename[PATH_MAX_LENGTH];
   /* what a session adds is written when the cache closes: room enough that adding is no
    * allocation in the middle of a game */
   uid_array_reserve(&s_cache.new_uids, 1024);
   uid_array_reserve(&s_cache.unwritten_pipelines, 256);
   uid_file_name(filename, sizeof(filename), ".uidcache");
   rfile_close(s_cache.uid_file);
   s_cache.uid_file = read_uid_file(
         filename, UID_FILE_MAGIC, sizeof(struct gx_pipeline_uid_serialized), add_uid);
   if (!s_cache.uid_file)
   {
      size_t cursor = 0;
      const void *key;
      s_cache.uid_file = make_uid_file(filename, UID_FILE_MAGIC);
      /* The uids there are go to the file: of one that was not whole, such as after a crash,
       * those at its start are kept. Keys without the state set per draw are no uids to write. */
      while (!sets_draw_state() && uid_table_next(&s_cache.pipelines, &cursor, &key))
         record_pipeline_uid((const struct gx_pipeline_uid *)key);
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Read %u pipeline UIDs from %s", (unsigned)s_cache.pipelines.count, filename);
}

static void load_uber_uids(void)
{
   char filename[PATH_MAX_LENGTH];
   uid_array_reserve(&s_cache.new_uber_uids, 1024);
   uid_file_name(filename, sizeof(filename), ".uberuidcache");
   rfile_close(s_cache.uber_uid_file);
   s_cache.uber_uid_file = read_uid_file(filename, UBER_UID_FILE_MAGIC,
         sizeof(struct gx_uber_pipeline_uid_serialized), add_uber_uid);
   if (!s_cache.uber_uid_file)
      s_cache.uber_uid_file = make_uid_file(filename, UBER_UID_FILE_MAGIC);
}

static void close_uid_file(RFILE **file, struct uid_array *added)
{
   if (*file && added->count
         && !rfile_write(*file, uid_array_at(added, 0), added->count * added->elem_size))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Writing pipeline UIDs to cache failed.");
   uid_array_clear(added);
   rfile_close(*file);
   *file = NULL;
}

static void close_uid_files(void)
{
   close_uid_file(&s_cache.uid_file, &s_cache.new_uids);
   close_uid_file(&s_cache.uber_uid_file, &s_cache.new_uber_uids);
   uid_table_clear(&s_cache.recorded_uber_uids);
}

/* Makes the ubershader pipeline known, to be compiled later */
static void add_uber_pipeline(const struct gfx_vertex_format *vertex_format,
      const struct vertex_ubershader_uid_data *vs_uid,
      const struct geometry_shader_uid_data *gs_uid, const struct pixel_ubershader_uid_data *ps_uid,
      BlendingState blend)
{
   struct gx_uber_pipeline_uid uid;
   struct gx_uber_pipeline_uid key;
   memset(&uid, 0, sizeof(uid));
   uid.vertex_format = vertex_format;
   memcpy(&uid.vs_uid, vs_uid, sizeof(uid.vs_uid));
   memcpy(&uid.gs_uid, gs_uid, sizeof(uid.gs_uid));
   memcpy(&uid.ps_uid, ps_uid, sizeof(uid.ps_uid));
   uid.rasterization_state = rasterization_state_cull_back(gs_uid->primitive_type);
   uid.depth_state = depth_state_no_test();
   uid.blending_state = blend;
   if (ps_uid->uint_output)
   {
      /* only ever set when logic ops are enabled */
      uid.blending_state.logic_op_enable = true;
      uid.blending_state.logic_mode = LOGIC_OP_AND;
   }
   uber_pipeline_key(&uid, &key, NULL);
   uid_table_get(&s_cache.uber_pipelines, &key);
}

/* The ones for a combination of stages, in the states a driver may compile them anew for */
static void add_uber_pipelines_of(const struct gfx_vertex_format *vertex_format,
      const struct vertex_ubershader_uid_data *vs_uid,
      const struct geometry_shader_uid_data *gs_uid, const struct pixel_ubershader_uid_data *ps_uid)
{
   BlendingState blend = blending_state_no_blend();
   add_uber_pipeline(vertex_format, vs_uid, gs_uid, ps_uid, blend);
   /* a logic op draws with dual-source output still asked for, as blending_state_from_bp leaves
    * it */
   if (ps_uid->uint_output && !ps_uid->no_dual_src)
   {
      blend.use_dual_src = true;
      add_uber_pipeline(vertex_format, vs_uid, gs_uid, ps_uid, blend);
      blend.use_dual_src = false;
   }
   if (!g_backend_info.bSupportsDynamicVertexLoader)
      return;

   /* Not all GPUs need all the pipeline state compiled into shaders, so they tend to key compiled
    * shaders based on some subset of the pipeline state.
    * Some test results:
    *   (GPUs tested: AMD Radeon Pro 5600M, Nvidia GT 750M, Intel UHD 630, Intel Iris Pro 5200,
    *    Apple M1)
    * MacOS Metal:
    *  - AMD, Nvidia, Intel GPUs: Shaders are keyed on vertex layout and whether or not dual source
    *    blend is enabled.  That's it.
    *  - Apple GPUs: Shaders are keyed on vertex layout and all blending settings.  We use
    *    framebuffer fetch here, so the only blending settings used by ubershaders are the
    *    alpha_update and color_update ones.  Also keyed on primitive type, but Metal supports
    *    setting it to "unknown" and we do for ubershaders (but MoltenVK won't).
    * Windows Vulkan:
    *  - AMD, Nvidia: Definitely keyed on dual source blend, but the others seem more random
    *    Changing a setting on one shader will require a recompile, but changing the same setting
    *    on another won't.  Compiling a copy with alpha_update off, color_update off, and one with
    *    DSB on seems to get pretty good coverage though.
    * Windows D3D12:
    *  - AMD: Keyed on dual source blend and vertex layout
    *  - Nvidia Kepler: No recompiles for changes to vertex layout or blend
    * So the write masks are not worth a pipeline each there. */
   if (s_cache.api_type != API_TYPE_D3D)
   {
      blend.alpha_update = false;
      add_uber_pipeline(vertex_format, vs_uid, gs_uid, ps_uid, blend);
      blend.alpha_update = true;
      blend.color_update = false;
      add_uber_pipeline(vertex_format, vs_uid, gs_uid, ps_uid, blend);
      blend.color_update = true;
   }
   if (!ps_uid->no_dual_src && !ps_uid->uint_output)
   {
      blend.blend_enable = true;
      blend.use_dual_src = true;
      blend.src_factor = SRC_BLEND_FACTOR_SRC_ALPHA;
      blend.dst_factor = DST_BLEND_FACTOR_INV_SRC_ALPHA;
      add_uber_pipeline(vertex_format, vs_uid, gs_uid, ps_uid, blend);
   }
}

/* Every ubershader pipeline there can be */
static void add_all_uber_pipelines(void)
{
   struct vertex_ubershader_uid_data vs_uids[VERTEX_UBERSHADER_UIDS];
   struct pixel_ubershader_uid_data ps_uids[PIXEL_UBERSHADER_UIDS];
   struct geometry_shader_uid_data gs_uids[GEOMETRY_SHADER_UIDS];
   const struct gfx_vertex_format *vertex_format;
   struct gfx_vertex_decl decl;
   u32 num_vs, num_ps, num_gs;
   u32 v, p, g;

   /* With a position alone: the format for ubershaders has every attribute */
   memset(&decl, 0, sizeof(decl));
   decl.position.components = 4;
   decl.position.type = COMPONENT_FORMAT_FLOAT;
   decl.position.enable = true;
   decl.stride = sizeof(float) * 4;
   vertex_format = vlm_get_uber_vertex_format(&decl);

   memset(vs_uids, 0, sizeof(vs_uids));
   memset(ps_uids, 0, sizeof(ps_uids));
   memset(gs_uids, 0, sizeof(gs_uids));
   num_vs = uber_vertex_shader_uids(vs_uids);
   num_ps = uber_pixel_shader_uids(ps_uids);
   num_gs = geometry_shader_uids(gs_uids);
   for (p = 0; p < num_ps; p++)
      uber_pixel_shader_uid_clear_unused(&ps_uids[p], s_cache.api_type, &s_cache.host_config);
   for (v = 0; v < num_vs; v++)
   {
      for (p = 0; p < num_ps; p++)
      {
         /* a mismatching combination is never asked for */
         if (ps_uids[p].num_texgens != vs_uids[v].num_texgens)
            continue;
         for (g = 0; g < num_gs; g++)
         {
            if (gs_uids[g].numTexGens == vs_uids[v].num_texgens
                  && (s_cache.host_config.backend_geometry_shaders
                        || geometry_shader_is_passthrough(&gs_uids[g])))
               add_uber_pipelines_of(vertex_format, &vs_uids[v], &gs_uids[g], &ps_uids[p]);
         }
      }
   }
}

/* Keeps the pipeline reinterpreting one format as another, or that there is none */
static const struct gfx_pipeline *build_reinterpret_pipeline(const TextureFormat *formats)
{
   struct gfx_pipeline *pipeline = NULL;
   struct uid_table_value *entry;
   struct gfx_shader *const shader = gfx_create_shader_from_build(GFX_STAGE_PIXEL,
         fb_texture_reinterpret_build, formats, "Texture reinterpret pixel shader");
   if (shader)
   {
      struct gfx_pipeline_config config;
      utility_config(&config, s_cache.screen_quad_vs, NULL, shader);
      pipeline = build_pipeline_once(&config, shader);
   }
   entry = uid_table_get(&s_cache.reinterprets, formats);
   if (!entry)
   {
      gfx_pipeline_delete(pipeline);
      return NULL;
   }
   entry->object = pipeline;
   return pipeline;
}

static void decoding_shader_key(u32 *key, TextureFormat format, const TLUTFormat *palette_format)
{
   key[0] = format;
   key[1] = palette_format ? *palette_format : TLUT_FORMAT_IA8;
}

/* Keeps the shader decoding a format, with its palette's format, or that there is none */
static const struct gfx_shader *build_decoding_shader(
      TextureFormat format, const TLUTFormat *palette_format)
{
   u32 key[2];
   struct shader_text text;
   struct uid_table_value *entry;
   decoding_shader_key(key, format, palette_format);
   entry = uid_table_get(&s_cache.decoding_shaders, key);
   if (!entry)
      return NULL;

   shader_text_init(&text, SHADER_TEXT_FIRST_CAP);
   if (decoding_shader_text(&text, format, palette_format))
      entry->object = gfx_create_shader_from_source(
            GFX_STAGE_COMPUTE, &text, "Texture decoding compute shader");
   shader_text_free(&text);
   return shader_of(entry);
}

/* Every texture reinterpretation there is (texture_format_can_reinterpret), and with GPU texture
 * decoding every decoding shader. One that fails to build is kept as failed, as it would be on a
 * draw. */
static void compile_texture_conversions(void)
{
   static const TextureFormat reinterpretable[] = {TEXTURE_FORMAT_I8, TEXTURE_FORMAT_IA4,
         TEXTURE_FORMAT_IA8, TEXTURE_FORMAT_RGB565, TEXTURE_FORMAT_RGB5A3};
   static const TextureFormat decodable[] = {TEXTURE_FORMAT_I4, TEXTURE_FORMAT_I8,
         TEXTURE_FORMAT_IA4, TEXTURE_FORMAT_IA8, TEXTURE_FORMAT_RGB565, TEXTURE_FORMAT_RGB5A3,
         TEXTURE_FORMAT_RGBA8, TEXTURE_FORMAT_C4, TEXTURE_FORMAT_C8, TEXTURE_FORMAT_C14X2,
         TEXTURE_FORMAT_CMPR, TEXTURE_FORMAT_XFB};
   static const TLUTFormat palettes[] = {TLUT_FORMAT_IA8, TLUT_FORMAT_RGB565, TLUT_FORMAT_RGB5A3};
   size_t i, j;

   for (i = 0; i < ARRAY_SIZE(reinterpretable); i++)
   {
      for (j = 0; j < ARRAY_SIZE(reinterpretable); j++)
      {
         TextureFormat formats[2];
         formats[0] = reinterpretable[i];
         formats[1] = reinterpretable[j];
         if (i != j && texture_format_can_reinterpret(formats[0], formats[1]))
            build_reinterpret_pipeline(formats);
      }
   }

   if (!video_config_gpu_texture_decoding(&g_ActiveConfig))
      return;
   for (i = 0; i < ARRAY_SIZE(decodable); i++)
   {
      const struct decoding_shader_info *const info = decoding_shader_find(decodable[i]);
      if (!info)
         continue;
      if (!info->palette_size)
         build_decoding_shader(decodable[i], NULL);
      else
      {
         for (j = 0; j < ARRAY_SIZE(palettes); j++)
            build_decoding_shader(decodable[i], &palettes[j]);
      }
   }
}

/* The shaders and pipelines for utility drawing: false when one it cannot do without fails */
static bool compile_shared_pipelines(void)
{
   static const u32 texcoord_varyings[2] = {1, 0};
   static const u32 color_varyings[2] = {0, 1};
   struct gfx_pipeline_config config;
   size_t i;

   s_cache.screen_quad_vs = gfx_create_shader_from_build(
         GFX_STAGE_VERTEX, fb_screen_quad_vertex_build, NULL, "Screen quad vertex shader");
   s_cache.texture_copy_vs = gfx_create_shader_from_build(
         GFX_STAGE_VERTEX, fb_texture_copy_vertex_build, NULL, "Texture copy vertex shader");
   s_cache.efb_copy_vs = gfx_create_shader_from_build(
         GFX_STAGE_VERTEX, efb_copy_vertex_shader_build, NULL, "EFB copy vertex shader");
   if (!s_cache.screen_quad_vs || !s_cache.texture_copy_vs || !s_cache.efb_copy_vs)
      return false;

   if (copies_with_geometry_shader())
   {
      s_cache.texcoord_gs = gfx_create_shader_from_build(GFX_STAGE_GEOMETRY,
            fb_passthrough_geometry_build, texcoord_varyings,
            "Texcoord passthrough geometry shader");
      s_cache.color_gs = gfx_create_shader_from_build(GFX_STAGE_GEOMETRY,
            fb_passthrough_geometry_build, color_varyings, "Color passthrough geometry shader");
      if (!s_cache.texcoord_gs || !s_cache.color_gs)
         return false;
   }

   s_cache.texture_copy_ps = gfx_create_shader_from_build(
         GFX_STAGE_PIXEL, fb_texture_copy_pixel_build, NULL, "Texture copy pixel shader");
   s_cache.color_ps = gfx_create_shader_from_build(
         GFX_STAGE_PIXEL, fb_color_pixel_build, NULL, "Color pixel shader");
   if (!s_cache.texture_copy_ps || !s_cache.color_ps)
      return false;

   utility_config(&config, s_cache.texture_copy_vs, NULL, s_cache.texture_copy_ps);
   s_cache.copy_rgba8 = gfx_create_pipeline(&config, NULL, 0);
   if (!s_cache.copy_rgba8)
      return false;

   s_cache.efb_copy_to_vram = compile_efb_copy_to_vram(NULL);
   if (!s_cache.efb_copy_to_vram)
      return false;

   if (copies_with_geometry_shader())
   {
      config.geometry_shader = s_cache.texcoord_gs;
      s_cache.copy_rgba8_stereo = gfx_create_pipeline(&config, NULL, 0);
      if (!s_cache.copy_rgba8_stereo)
         return false;
   }

   if (s_cache.host_config.backend_palette_conversion)
   {
      for (i = 0; i < NUM_PALETTE_FORMATS; i++)
      {
         struct shader_text text;
         struct gfx_shader *shader;
         shader_text_init(&text, SHADER_TEXT_FIRST_CAP);
         palette_shader_text(&text, (TLUTFormat)i, s_cache.api_type);
         shader = gfx_create_shader_from_source(
               GFX_STAGE_PIXEL, &text, "Palette conversion pixel shader");
         shader_text_free(&text);
         if (!shader)
            return false;

         utility_config(&config, s_cache.screen_quad_vs, NULL, shader);
         s_cache.palette_conversions[i] = build_pipeline_once(&config, shader);
         if (!s_cache.palette_conversions[i])
            return false;
      }
   }

   compile_texture_conversions();
   return true;
}

/* At the end of a frame: what compiled since goes into the cache */
static void retrieve_compiled(void *user, void *data)
{
   size_t i = 0;
   (void)user;
   (void)data;
   async_shader_compiler_retrieve();

   /* the cache data of those the driver has finished */
   while (i < s_cache.unwritten_pipelines.count)
   {
      const struct gx_pipeline_uid *const key = (const struct gx_pipeline_uid *)uid_array_at(
            &s_cache.unwritten_pipelines, i);
      const struct uid_table_value *const entry = uid_table_find(&s_cache.pipelines, key);
      if (entry && entry->object)
      {
         const struct gfx_pipeline *const pipeline = pipeline_of(entry);
         if (gfx_pipeline_is_building(pipeline))
         {
            i++;
            continue;
         }
         if (gfx_pipeline_is_ready(pipeline))
            write_pipeline_cache_data(key, pipeline);
      }
      uid_array_swap_remove(&s_cache.unwritten_pipelines, i);
   }
}

bool shader_cache_init(void)
{
   size_t i;

   memset(&s_cache, 0, sizeof(s_cache));
   s_cache.active = true;
   async_shader_compiler_init();
   for (i = 0; i < NUM_SHADER_KINDS; i++)
   {
      uid_table_init(&s_cache.shaders[i].map, s_shader_kinds[i].uid_size);
      disk_cache_init(&s_cache.shaders[i].disk, s_shader_kinds[i].uid_size);
   }
   disk_cache_init(&s_cache.pipeline_disk, sizeof(struct gx_pipeline_uid_serialized));
   disk_cache_init(&s_cache.uber_pipeline_disk, sizeof(struct gx_uber_pipeline_uid_serialized));
   uid_table_init(&s_cache.pipelines, sizeof(struct gx_pipeline_uid));
   uid_table_init(&s_cache.uber_pipelines, sizeof(struct gx_uber_pipeline_uid));
   uid_table_init(&s_cache.recorded_uber_uids, sizeof(struct gx_uber_pipeline_uid));
   uid_table_init(&s_cache.reinterprets, sizeof(u32) * 2);
   uid_table_init(&s_cache.decoding_shaders, sizeof(u32) * 2);
   uid_array_init(&s_cache.new_uids, sizeof(struct gx_pipeline_uid_serialized));
   uid_array_init(&s_cache.new_uber_uids, sizeof(struct gx_uber_pipeline_uid_serialized));
   uid_array_init(&s_cache.unwritten_pipelines, sizeof(struct gx_pipeline_uid));
   /* Room from the start for the pipelines and shaders the heaviest games reach: growing moves
    * every entry, megabytes for pipelines, in the frame that adds one */
   uid_table_reserve(&s_cache.pipelines, 1024);
   uid_table_reserve(&s_cache.shaders[VERTEX_SHADERS].map, 512);
   uid_table_reserve(&s_cache.shaders[PIXEL_SHADERS].map, 512);

   s_cache.api_type = g_backend_info.api_type;
   s_cache.host_config = shader_host_config_current();
   s_cache.mono_depth = g_ActiveConfig.bStereoEFBMonoDepth;
   if (!compile_shared_pipelines())
      return false;
   for (i = 0; i < WORK_CHUNKS_AT_BOOT; i++)
   {
      if (!grow_work())
         return false;
   }

   /* where the driver compiles on threads of its own, programs are started a few a frame and
    * drawn with once linked */
   async_shader_compiler_set_deferred(gfx_compiles_shaders_on_its_own_threads());
   event_hook_register(
         &s_cache.frame_end_hook, &video_events_get()->after_frame_event, retrieve_compiled, NULL);
   return true;
}

void shader_cache_free(void)
{
   size_t i;
   if (!s_cache.active)
      return;
   s_cache.active = false;
   event_hook_remove(&s_cache.frame_end_hook);
   /* The compiler hands back what it still holds before the items go */
   async_shader_compiler_stop();
   async_shader_compiler_free();
   clear_caches();
   for (i = 0; i < NUM_SHADER_KINDS; i++)
   {
      disk_cache_free(&s_cache.shaders[i].disk);
      uid_table_free(&s_cache.shaders[i].map);
   }
   disk_cache_free(&s_cache.pipeline_disk);
   disk_cache_free(&s_cache.uber_pipeline_disk);
   uid_table_free(&s_cache.pipelines);
   uid_table_free(&s_cache.uber_pipelines);
   uid_table_free(&s_cache.recorded_uber_uids);
   uid_table_free(&s_cache.reinterprets);
   uid_table_free(&s_cache.decoding_shaders);
   uid_array_free(&s_cache.new_uids);
   uid_array_free(&s_cache.new_uber_uids);
   uid_array_free(&s_cache.unwritten_pipelines);
   rfile_close(s_cache.uid_file);
   rfile_close(s_cache.uber_uid_file);
   s_cache.uid_file = NULL;
   s_cache.uber_uid_file = NULL;
   while (s_cache.work_chunks)
   {
      struct work_chunk *const next = s_cache.work_chunks->next;
      free(s_cache.work_chunks);
      s_cache.work_chunks = next;
   }
   s_cache.free_work = NULL;
}

void shader_cache_load(void)
{
   const bool uber_shaders = video_config_using_uber_shaders(&g_ActiveConfig);
   bool ram_copy_encoders;

   async_shader_compiler_resize(video_config_shader_precompiler_threads(&g_ActiveConfig));

   if (g_ActiveConfig.bShaderCache && s_cache.api_type != API_TYPE_NOTHING)
   {
      load_caches();
      load_uids();
      if (uber_shaders)
         load_uber_uids();
   }

   /* With ubershaders, every draw without its specialized pipeline yet is drawn with an ubershader
    * one, which a draw would otherwise build on the spot: every one there can be is built before
    * the game starts, the ones this game drew with before first. Most share what the driver
    * compiles, which is set per draw. The specialized ones known go on building in the background
    * while it runs. Without threads to build on, the asynchronous modes draw as Synchronous does
    * (the vertex manager), and nothing more is built before the game starts than that would. Where
    * the driver compiles on threads of its own instead, a few a frame (deferred), every ubershader
    * pipeline there can be is not built: each still costs the frontend's thread the start of its
    * compile. */
   ram_copy_encoders = queue_efb_copy_to_ram_pipelines();
   if (uber_shaders && shader_cache_can_compile_in_background())
   {
      queue_missing_uber_pipelines();
      if (async_shader_compiler_has_workers())
      {
         add_all_uber_pipelines();
         queue_missing_uber_pipelines();
      }
      shader_cache_wait();
   }
   else if (ram_copy_encoders)
      shader_cache_wait();

   queue_missing_pipelines();
   if (g_ActiveConfig.bWaitForShadersBeforeStarting)
      shader_cache_wait();

   /* As many as are to compile while the game runs */
   async_shader_compiler_resize(video_config_shader_compiler_threads(&g_ActiveConfig));
}

void shader_cache_shutdown(void)
{
   if (!s_cache.active)
      return;
   async_shader_compiler_stop();
   async_shader_compiler_clear();
   close_uid_files();
}

void shader_cache_set_host_config(const ShaderHostConfig *host_config)
{
   s_cache.host_config = *host_config;
   s_cache.mono_depth = g_ActiveConfig.bStereoEFBMonoDepth;
}

void shader_cache_reload(void)
{
   const bool uber_shaders = video_config_using_uber_shaders(&g_ActiveConfig);

   shader_cache_wait();
   close_uid_files();
   clear_caches();

   if (!compile_shared_pipelines())
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to compile shared pipelines after reload.");

   if (g_ActiveConfig.bShaderCache)
      load_caches();

   async_shader_compiler_resize(video_config_shader_precompiler_threads(&g_ActiveConfig));

   /* The pipelines' uids are still known, and the ubershaders compile with the pipelines that have
    * them. Copies' to RAM encoders, and the ubershader pipelines, are ready again before a draw
    * needs one. */
   if (queue_efb_copy_to_ram_pipelines() && !uber_shaders)
      shader_cache_wait();
   queue_missing_pipelines();
   if (g_ActiveConfig.bWaitForShadersBeforeStarting || uber_shaders)
      shader_cache_wait();
   async_shader_compiler_resize(video_config_shader_compiler_threads(&g_ActiveConfig));
}

/* Compiled while the frontend waits: nothing is drawn meanwhile */
void shader_cache_wait(void)
{
   bool running = true;
   STUTTER_MARK(t);
   while (running && (async_shader_compiler_has_pending() || async_shader_compiler_has_completed()))
   {
      running = async_shader_compiler_wait();
      async_shader_compiler_retrieve();
   }
   STUTTER_SINCE(STUTTER_DRAW_WAIT, t);
}

bool shader_cache_can_compile_in_background(void)
{
   return async_shader_compiler_has_workers() || async_shader_compiler_is_deferred();
}

const struct gfx_pipeline *shader_cache_pipeline(
      const struct gx_pipeline_uid *uid, struct gx_draw_state *draw_state)
{
   struct gx_pipeline_uid key;
   struct gfx_pipeline_config config;
   struct gfx_pipeline *pipeline = NULL;
   const struct gfx_pipeline *kept;
   const struct uid_table_value *found;
   pipeline_key(uid, &key, draw_state);
   found = uid_table_find(&s_cache.pipelines, &key);
   if (found && !found->pending)
      return pipeline_of(found);

   {
      STUTTER_DRAW_MARK(t);
      if (pipeline_config(&key, &config))
         pipeline = gfx_create_pipeline(&config, NULL, 0);
      if (g_ActiveConfig.bShaderCache && !found)
         record_pipeline_uid(uid);
      kept = keep_pipeline(&key, pipeline);
      STUTTER_DRAW_SINCE(STUTTER_DRAW_GX_PIPELINE, t);
   }
   return kept;
}

bool shader_cache_pipeline_async(const struct gx_pipeline_uid *uid,
      struct gx_draw_state *draw_state, const struct gfx_pipeline **pipeline)
{
   struct gx_pipeline_uid key;
   const struct uid_table_value *found;
   pipeline_key(uid, &key, draw_state);
   found = uid_table_find(&s_cache.pipelines, &key);
   if (found)
   {
      /* compiling in the background, or not */
      if (found->pending)
         return false;
      *pipeline = pipeline_of(found);
      return true;
   }

   /* recorded once, when it is queued: one refused is asked for again on a later draw */
   if (queue_pipeline(&key, PRIORITY_ON_DEMAND))
      record_pipeline_uid(uid);
   return false;
}

const struct gfx_pipeline *shader_cache_uber_pipeline(
      const struct gx_uber_pipeline_uid *uid, struct gx_draw_state *draw_state)
{
   struct gx_uber_pipeline_uid key;
   struct gfx_pipeline_config config;
   struct gfx_pipeline *pipeline = NULL;
   const struct gfx_pipeline *kept;
   const struct uid_table_value *found;
   /* every one a draw uses is recorded, to be built before the game starts next time */
   if (s_cache.uber_uid_file && !uid_table_find(&s_cache.recorded_uber_uids, uid))
      record_uber_pipeline_uid(uid);
   uber_pipeline_key(uid, &key, draw_state);
   found = uid_table_find(&s_cache.uber_pipelines, &key);
   if (found && !found->pending)
      return pipeline_of(found);

   {
      STUTTER_DRAW_MARK(t);
      if (uber_pipeline_config(&key, &config))
         pipeline = gfx_create_pipeline(&config, NULL, 0);
      kept = keep_uber_pipeline(&key, pipeline);
      STUTTER_DRAW_SINCE(STUTTER_DRAW_UBER_PIPELINE, t);
   }
   return kept;
}

const struct gfx_shader *shader_cache_screen_quad_vertex_shader(void)
{
   return s_cache.screen_quad_vs;
}

const struct gfx_shader *shader_cache_texture_copy_vertex_shader(void)
{
   return s_cache.texture_copy_vs;
}

const struct gfx_shader *shader_cache_texture_copy_pixel_shader(void)
{
   return s_cache.texture_copy_ps;
}

const struct gfx_shader *shader_cache_color_pixel_shader(void)
{
   return s_cache.color_ps;
}

const struct gfx_shader *shader_cache_texcoord_geometry_shader(void)
{
   return s_cache.texcoord_gs;
}

const struct gfx_shader *shader_cache_color_geometry_shader(void)
{
   return s_cache.color_gs;
}

const struct gfx_pipeline *shader_cache_copy_rgba8_pipeline(bool stereo)
{
   return stereo ? s_cache.copy_rgba8_stereo : s_cache.copy_rgba8;
}

const struct gfx_pipeline *shader_cache_efb_copy_to_vram_pipeline(EFBCopyFormat format)
{
   const u32 i = format % NUM_EFB_COPY_FORMATS;
   if (s_cache.efb_copy_to_vram_formats[i])
      return s_cache.efb_copy_to_vram_formats[i];
   /* built on a worker, while the one for every format draws */
   if (!s_cache.efb_copy_to_vram_asked[i] && async_shader_compiler_has_workers())
   {
      struct work_item *const item = alloc_work(
            WORK_EFB_COPY_TO_VRAM_PIPELINE, &format, sizeof(format), PRIORITY_ON_DEMAND);
      if (item)
      {
         s_cache.efb_copy_to_vram_asked[i] = true;
         queue_work(item);
      }
   }
   return s_cache.efb_copy_to_vram;
}

const struct gfx_pipeline *shader_cache_efb_copy_to_ram_pipeline(EFBCopyFormat format)
{
   struct gfx_pipeline **const slot = &s_cache.efb_copy_to_ram[format % NUM_EFB_COPY_FORMATS];
   if (!*slot)
   {
      STUTTER_MARK(t);
      *slot = compile_efb_copy_to_ram(format);
      STUTTER_SINCE(STUTTER_DRAW_EFB_COPY_TO_RAM, t);
   }
   return *slot;
}

const struct gfx_pipeline *shader_cache_palette_conversion_pipeline(TLUTFormat format)
{
   return format < NUM_PALETTE_FORMATS ? s_cache.palette_conversions[format] : NULL;
}

const struct gfx_pipeline *shader_cache_texture_reinterpret_pipeline(
      TextureFormat from, TextureFormat to)
{
   const struct uid_table_value *found;
   const struct gfx_pipeline *kept;
   TextureFormat formats[2];
   formats[0] = from;
   formats[1] = to;
   found = uid_table_find(&s_cache.reinterprets, formats);
   if (found)
      return pipeline_of(found);
   /* every pair there is was built with the shared pipelines: this one is not one */
   {
      STUTTER_MARK(t);
      kept = build_reinterpret_pipeline(formats);
      STUTTER_SINCE(STUTTER_DRAW_REINTERPRET, t);
   }
   return kept;
}

const struct gfx_shader *shader_cache_texture_decoding_shader(
      TextureFormat format, const TLUTFormat *palette_format)
{
   const struct uid_table_value *found;
   const struct gfx_shader *kept;
   u32 key[2];
   decoding_shader_key(key, format, palette_format);
   found = uid_table_find(&s_cache.decoding_shaders, key);
   if (found)
      return shader_of(found);
   /* with GPU texture decoding, every one there is was built with the shared pipelines */
   {
      STUTTER_MARK(t);
      kept = build_decoding_shader(format, palette_format);
      STUTTER_SINCE(STUTTER_DRAW_DECODE, t);
   }
   return kept;
}
