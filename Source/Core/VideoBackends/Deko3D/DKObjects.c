/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's textures, framebuffers, staging textures, shaders,
 * pipelines and vertex formats (DKObjects.h). */

#ifdef DEKO_BAKE
#include <stdio.h>
#endif
#include <stdlib.h>
#include <string.h>

#include "VideoBackends/Deko3D/DKBaked.h"
#include "VideoBackends/Deko3D/DKObjects.h"

#include "Common/Logging/LogC.h"
#include "Common/ObjectPool.h"
#ifdef DEKO_SWITCH2
#include "VideoBackends/Deko3D/spv_drako3d.h"
#else
#include "VideoBackends/Deko3D/MaxwellCompiler.h"
#endif
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/StutterStats.h"

/* Uploads above this take memory of their own, given back after the copy */
#define DEKO_UPLOAD_THRESHOLD (8u * 1024u * 1024u)
#define DEKO_UPLOAD_ALIGN     256u

/* A load lent to its writer: one at a time, as they all go through the
 * upload ring */
static struct
{
   uint32_t offset;
   uint32_t size;
   uint32_t stride;
   uint32_t level;
   uint32_t layer;
   uint32_t width;
   uint32_t height;
} s_lent;

/* Objects made and gone in play, by what they are */
enum
{
   POOL_TEXTURE = 0,
   POOL_FRAMEBUFFER,
   POOL_STAGING,
   POOL_SHADER,
   POOL_MODULE,
   POOL_PIPELINE,
   POOL_VERTEX_FORMAT,
   POOL_COUNT
};

static object_pool_t *s_pools[POOL_COUNT];
static const bool *s_shader_cache;

/* What most specialized shaders' modules fit in: a larger one is malloc's */
#define DEKO_MODULE_SIZE 8192u

void deko_objects_init(const bool *shader_cache)
{
   s_shader_cache = shader_cache;
   s_pools[POOL_TEXTURE]       = object_pool_create(sizeof(struct deko_texture), 256);
   s_pools[POOL_FRAMEBUFFER]   = object_pool_create(sizeof(struct deko_framebuffer), 128);
   s_pools[POOL_STAGING]       = object_pool_create(sizeof(struct deko_staging_texture), 64);
   s_pools[POOL_SHADER]        = object_pool_create(sizeof(struct deko_shader), 256);
   s_pools[POOL_MODULE]        = object_pool_create(DEKO_MODULE_SIZE, 64);
   s_pools[POOL_PIPELINE]      = object_pool_create(sizeof(struct gfx_pipeline), 256);
   s_pools[POOL_VERTEX_FORMAT] = object_pool_create(sizeof(struct deko_vertex_format), 64);
}

void deko_objects_shutdown(void)
{
   unsigned i;
   for (i = 0; i < POOL_COUNT; i++)
   {
      object_pool_destroy(s_pools[i]);
      s_pools[i] = NULL;
   }
   deko_baked_free();
}

/* An object, zeroed */
static void *deko_object(unsigned pool, size_t size)
{
   void *object = object_pool_alloc(s_pools[pool], size);
   if (object)
      memset(object, 0, size);
   return object;
}

static uint32_t deko_align_up(uint32_t value, uint32_t alignment)
{
   return (value + alignment - 1) / alignment * alignment;
}

/* By enum gfx_texture_format */
static DkImageFormat deko_format(uint32_t format)
{
   static const DkImageFormat formats[GFX_TEXFMT_UNDEFINED] = {
      DkImageFormat_RGBA8_Unorm,   DkImageFormat_BGRA8_Unorm,
      DkImageFormat_RGB10A2_Unorm, DkImageFormat_RGBA16_Float,
      DkImageFormat_RGBA_BC1,      DkImageFormat_RGBA_BC2,
      DkImageFormat_RGBA_BC3,      DkImageFormat_RGBA_BC7_Unorm,
      DkImageFormat_R16_Unorm,     DkImageFormat_Z16,
      DkImageFormat_Z24S8,         DkImageFormat_R32_Float,
      DkImageFormat_ZF32,          DkImageFormat_ZF32_X24S8,
      DkImageFormat_RG16_Float
   };
   return format < GFX_TEXFMT_UNDEFINED ? formats[format] : DkImageFormat_None;
}

/* ---- barriers */

void deko_texture_to_sample(struct deko_texture *tex)
{
   if (tex->copied_to == deko.barriers[DEKO_BARRIER_FULL])
      deko_barrier(DEKO_BARRIER_FULL);
   else if (tex->drawn == deko.barriers[DEKO_BARRIER_FRAGMENTS])
      deko_barrier(DEKO_BARRIER_FRAGMENTS);
}

void deko_texture_to_draw(struct deko_texture *tex)
{
   if (tex->copied_to == deko.barriers[DEKO_BARRIER_FULL]
         || tex->copied_from == deko.barriers[DEKO_BARRIER_FULL])
      deko_barrier(DEKO_BARRIER_FULL);
   else if (tex->sampled == deko.barriers[DEKO_BARRIER_FRAGMENTS] || deko_texture_is_bound(tex))
      deko_barrier(DEKO_BARRIER_FRAGMENTS);
}

/* A copy in the command list being recorded waits for the drawing with
 * the texture; copies follow one another in order */
static void deko_texture_to_copy(struct deko_texture *tex, bool written)
{
   if (tex->touched == deko.barriers[DEKO_BARRIER_IDLE] || deko_texture_is_bound(tex))
      deko_barrier(DEKO_BARRIER_IDLE);
   if (written)
      tex->copied_to = deko.barriers[DEKO_BARRIER_FULL];
   else
      tex->copied_from = deko.barriers[DEKO_BARRIER_FULL];
   tex->list   = deko.current;
   deko.copied = true;
   deko_texture_copied(tex);
}

/* ---- textures */

static DkImageType deko_image_type(uint32_t type)
{
   if (type == GFX_TEXTYPE_CUBE_MAP)
      return DkImageType_Cubemap;
   return type == GFX_TEXTYPE_2D ? DkImageType_2D : DkImageType_2DArray;
}

static void deko_texture_delete(struct gfx_texture *texture)
{
   struct deko_texture *tex = (struct deko_texture*)texture;
   if (!tex)
      return;
   deko_texture_forget(tex);
   deko_image_id_free(tex->id);
   deko_free(&tex->mem, deko_texture_held(tex));
   object_pool_free(tex);
}

static struct gfx_texture *deko_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   DkImageLayoutMaker maker;
   DkImageLayout layout;
   DkImageView view;
   struct deko_texture *tex;
   const DkImageFormat format = deko_format(config->format);
   (void)self;
   (void)name;
   (void)name_len;
   if (format == DkImageFormat_None || config->samples > 1)
      return NULL;
   tex = (struct deko_texture*)deko_object(POOL_TEXTURE, sizeof(*tex));
   if (!tex)
      return NULL;
   tex->base.config = *config;

   dkImageLayoutMakerDefaults(&maker, deko.device);
   maker.type          = deko_image_type(config->type);
   maker.format        = format;
   maker.dimensions[0] = config->width;
   maker.dimensions[1] = config->height;
   maker.dimensions[2] = config->type == GFX_TEXTYPE_2D_ARRAY ? config->layers : 0;
   maker.mipLevels     = config->levels;
   if (config->flags & GFX_TEXFLAG_RENDER_TARGET)
      maker.flags |= DkImageFlags_UsageRender;
   /* the frontend blits the picture it is given with the 2D engine */
   if (config->format == GFX_TEXFMT_RGBA8)
      maker.flags |= DkImageFlags_Usage2DEngine;
   dkImageLayoutInitialize(&layout, &maker);

   if (!deko_alloc(&tex->mem, DEKO_POOL_IMAGE, (uint32_t)dkImageLayoutGetSize(&layout),
            dkImageLayoutGetAlignment(&layout)))
   {
      object_pool_free(tex);
      return NULL;
   }
   dkImageInitialize(&tex->image, &layout, tex->mem.block, tex->mem.offset);
   dkImageViewDefaults(&view, &tex->image);
   tex->id = deko_image_id(&view);
   return &tex->base;
}

static void deko_rect(DkImageRect *out, const struct gfx_rect *rc, uint32_t layer)
{
   out->x      = (uint32_t)rc->left;
   out->y      = (uint32_t)rc->top;
   out->z      = layer;
   out->width  = (uint32_t)(rc->right - rc->left);
   out->height = (uint32_t)(rc->bottom - rc->top);
   out->depth  = 1;
}

static void deko_level_view(DkImageView *out, const struct deko_texture *tex, uint32_t level)
{
   dkImageViewDefaults(out, &tex->image);
   out->mipLevelOffset = (uint8_t)level;
}

/* The copy from upload memory: ahead of this command list's drawing,
 * unless some of it used the texture already */
static void deko_texture_copy_in(struct deko_texture *tex, DkGpuAddr address, uint32_t stride,
      uint32_t level, uint32_t layer, uint32_t width, uint32_t height)
{
   const uint32_t block = gfx_format_block_size(tex->base.config.format);
   DkCopyBuf src;
   DkImageView view;
   DkImageRect rect;
   DkCmdBuf cmd;
   if (tex->list == deko.current || deko_texture_is_bound(tex))
   {
      deko_texture_to_copy(tex, true);
      cmd = deko.cmd;
   }
   else
      cmd = deko_upload_cmd(tex->list != 0);
   src.addr        = address;
   src.rowLength   = stride;
   src.imageHeight = 0;
   deko_level_view(&view, tex, level);
   rect.x      = 0;
   rect.y      = 0;
   rect.z      = layer;
   rect.width  = deko_align_up(width, block);
   rect.height = deko_align_up(height, block);
   rect.depth  = 1;
   dkCmdBufCopyBufferToImage(cmd, &src, &view, &rect, 0);
}

static void deko_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   struct deko_texture *tex = (struct deko_texture*)texture;
   struct deko_ring *ring   = &deko.rings[DEKO_RING_UPLOAD];
   const uint32_t format    = tex->base.config.format;
   const uint32_t block     = gfx_format_block_size(format);
   const uint32_t stride    = gfx_format_stride(format, row_length);
   const uint32_t size      = stride * ((height + block - 1) / block);
   const size_t written     = buffer_size < size ? buffer_size : size;
   if (size > DEKO_UPLOAD_THRESHOLD)
   {
      struct deko_alloc mem;
      if (!deko_alloc(&mem, DEKO_POOL_WRITE, size, DEKO_UPLOAD_ALIGN))
         return;
      memcpy(deko_alloc_cpu(&mem), buffer, written);
      deko_texture_copy_in(tex, deko_alloc_gpu(&mem), stride, level, layer, width, height);
      deko_free(&mem, 0);
      return;
   }
   if (!deko_ring_room(ring, size, DEKO_UPLOAD_ALIGN))
      return;
   memcpy(ring->cpu + ring->offset, buffer, written);
   deko_ring_commit(ring, size);
   deko_texture_copy_in(tex, ring->gpu + ring->offset, stride, level, layer, width, height);
}

static uint8_t *deko_texture_lend_load(struct gfx_texture *texture, uint32_t level,
      uint32_t width, uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   struct deko_ring *ring = &deko.rings[DEKO_RING_UPLOAD];
   if (size > DEKO_UPLOAD_THRESHOLD || !deko_ring_room(ring, (uint32_t)size, DEKO_UPLOAD_ALIGN))
      return NULL;
   s_lent.offset = ring->offset;
   s_lent.size   = (uint32_t)size;
   s_lent.stride = gfx_format_stride(texture->config.format, row_length);
   s_lent.level  = level;
   s_lent.layer  = layer;
   s_lent.width  = width;
   s_lent.height = height;
   return ring->cpu + ring->offset;
}

static void deko_texture_commit_load(struct gfx_texture *texture)
{
   struct deko_ring *ring = &deko.rings[DEKO_RING_UPLOAD];
   deko_ring_commit(ring, s_lent.size);
   deko_texture_copy_in((struct deko_texture*)texture, ring->gpu + s_lent.offset, s_lent.stride,
         s_lent.level, s_lent.layer, s_lent.width, s_lent.height);
}

static void deko_texture_copy_rectangle(struct gfx_texture *texture,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect, uint32_t dst_layer,
      uint32_t dst_level)
{
   struct deko_texture *to   = (struct deko_texture*)texture;
   /* only its stamps are written */
   struct deko_texture *from = (struct deko_texture*)src;
   DkImageView src_view, dst_view;
   DkImageRect src_area, dst_area;
   deko_level_view(&src_view, from, src_level);
   deko_level_view(&dst_view, to, dst_level);
   deko_rect(&src_area, src_rect, src_layer);
   deko_rect(&dst_area, dst_rect, dst_layer);
   deko_texture_to_copy(from, false);
   deko_texture_to_copy(to, true);
   dkCmdBufCopyImage(deko.cmd, &src_view, &src_area, &dst_view, &dst_area, 0);
}

static void deko_texture_finished_rendering(struct gfx_texture *texture)
{
   deko_texture_to_sample((struct deko_texture*)texture);
}

/* ---- framebuffers */

static struct gfx_framebuffer *deko_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   const struct gfx_texture *either = color ? color : depth;
   struct deko_framebuffer *fb;
   (void)self;
   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   fb = (struct deko_framebuffer*)deko_object(POOL_FRAMEBUFFER, sizeof(*fb));
   if (!fb)
      return NULL;
   fb->base.color_attachment = color;
   fb->base.depth_attachment = depth;
   fb->base.color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   fb->base.depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   fb->base.width            = either->config.width;
   fb->base.height           = either->config.height;
   fb->base.layers           = either->config.layers;
   fb->base.samples          = either->config.samples;
   if (color)
      dkImageViewDefaults(&fb->color, &((struct deko_texture*)color)->image);
   if (depth)
      dkImageViewDefaults(&fb->depth, &((struct deko_texture*)depth)->image);
   return &fb->base;
}

static void deko_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   object_pool_free(framebuffer);
}

/* ---- staging textures */

/* The CPU's cache lets go of the rows, written back first */
static void deko_staging_flush_cpu(struct deko_staging_texture *s, uint32_t first, uint32_t end)
{
   if (first < end)
      dkMemBlockFlushCpuCache(s->mem.block,
            s->mem.offset + first * (uint32_t)s->base.map_stride,
            (end - first) * (uint32_t)s->base.map_stride);
}

static struct gfx_staging_texture *deko_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   const uint32_t texel_size = gfx_format_texel_size(config->format);
   /* a row's own cache lines, as the CPU lets go of them by rows */
   const uint32_t stride     = deko_align_up(config->width * texel_size, 64);
   struct deko_staging_texture *s;
   (void)self;
   s = (struct deko_staging_texture*)deko_object(POOL_STAGING, sizeof(*s));
   if (!s)
      return NULL;
   if (!deko_alloc(&s->mem, type == GFX_STAGING_UPLOAD ? DEKO_POOL_WRITE : DEKO_POOL_READ,
            stride * config->height, DEKO_UPLOAD_ALIGN))
   {
      object_pool_free(s);
      return NULL;
   }
   s->base.type           = type;
   s->base.config         = *config;
   s->base.texel_size     = texel_size;
   s->base.map_stride     = stride;
   s->base.persistent_map = type == GFX_STAGING_UPLOAD;
   s->first_row           = config->height;
   /* what the CPU wrote there before does not go to memory later */
   if (type != GFX_STAGING_UPLOAD)
      deko_staging_flush_cpu(s, 0, config->height);
   return &s->base;
}

static void deko_staging_delete(struct gfx_staging_texture *staging)
{
   struct deko_staging_texture *s = (struct deko_staging_texture*)staging;
   if (!s)
      return;
   deko_free(&s->mem, 0);
   object_pool_free(s);
}

/* A rectangle of the staging texture as a copy names it */
static void deko_staging_area(const struct deko_staging_texture *s, const struct gfx_rect *rc,
      DkCopyBuf *out)
{
   out->addr = deko_alloc_gpu(&s->mem) + (uint32_t)rc->top * s->base.map_stride
      + (uint32_t)rc->left * s->base.texel_size;
   out->rowLength   = (uint32_t)s->base.map_stride;
   out->imageHeight = 0;
}

static void deko_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   struct deko_staging_texture *s = (struct deko_staging_texture*)staging;
   struct deko_texture *from      = (struct deko_texture*)src;
   DkImageView view;
   DkImageRect area;
   DkCopyBuf buffer;
   /* nothing the CPU wrote is to land on what the copy writes */
   if (staging->type == GFX_STAGING_MUTABLE)
      deko_staging_flush_cpu(s, (uint32_t)dst_rect->top, (uint32_t)dst_rect->bottom);
   deko_level_view(&view, from, src_level);
   deko_rect(&area, src_rect, src_layer);
   deko_staging_area(s, dst_rect, &buffer);
   deko_texture_to_copy(from, false);
   dkCmdBufCopyImageToBuffer(deko.cmd, &view, &area, &buffer, 0);
   if ((uint32_t)dst_rect->top < s->first_row)
      s->first_row = (uint32_t)dst_rect->top;
   if ((uint32_t)dst_rect->bottom > s->end_row)
      s->end_row = (uint32_t)dst_rect->bottom;
   staging->map_pointer    = NULL;
   staging->needs_flush    = true;
   staging->transfer_fence = deko.current;
}

static void deko_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   struct deko_staging_texture *s = (struct deko_staging_texture*)staging;
   struct deko_texture *to        = (struct deko_texture*)dst;
   DkImageView view;
   DkImageRect area;
   DkCopyBuf buffer;
   if (staging->type != GFX_STAGING_UPLOAD)
      deko_staging_flush_cpu(s, (uint32_t)src_rect->top, (uint32_t)src_rect->bottom);
   deko_level_view(&view, to, dst_level);
   deko_rect(&area, dst_rect, dst_layer);
   deko_staging_area(s, src_rect, &buffer);
   deko_texture_to_copy(to, true);
   dkCmdBufCopyBufferToImage(deko.cmd, &buffer, &view, &area, 0);
   staging->needs_flush    = true;
   staging->transfer_fence = deko.current;
}

static bool deko_staging_map(struct gfx_staging_texture *staging)
{
   staging->map_pointer = (char*)deko_alloc_cpu(&((struct deko_staging_texture*)staging)->mem);
   return true;
}

static void deko_staging_unmap(struct gfx_staging_texture *staging)
{
   staging->map_pointer = NULL;
}

static void deko_staging_flush(struct gfx_staging_texture *staging)
{
   struct deko_staging_texture *s = (struct deko_staging_texture*)staging;
   if (!staging->needs_flush)
      return;
   staging->needs_flush = false;
   deko_wait(staging->transfer_fence);
   /* the lines the CPU may have fetched before the GPU wrote them */
   deko_staging_flush_cpu(s, s->first_row, s->end_row);
   s->first_row = staging->config.height;
   s->end_row   = 0;
}

/* ---- shaders */

/* DKSH: a control section, its header first, then the code, each a whole
 * number of code alignments */
enum
{
   DKSH_MAGIC_WORD = 0x48534B44,
   DKSH_HEADER_SIZE = 24
};

/* The scratch memory a warp needs, the sixth word of the program's header */
static uint32_t deko_module_scratch(const uint8_t *module, uint32_t program, uint32_t control)
{
   uint32_t scratch;
   if (control < 24 || program > control - 24)
      return ~0u;
   memcpy(&scratch, module + program + 20, sizeof(scratch));
   return scratch;
}

static bool deko_module_sizes(const uint8_t *module, size_t size, uint32_t *control,
      uint32_t *code)
{
   uint32_t words[6];
   if (size < DKSH_HEADER_SIZE)
      return false;
   memcpy(words, module, sizeof(words));
   *control = words[2];
   *code    = words[3];
   return words[0] == DKSH_MAGIC_WORD && words[1] == DKSH_HEADER_SIZE && words[5] == 1
      && *control % DK_SHADER_CODE_ALIGNMENT == 0 && *code % DK_SHADER_CODE_ALIGNMENT == 0
      && words[4] >= DKSH_HEADER_SIZE && words[4] <= *control && *control <= size
      && *code <= size - *control && *code != 0
      && deko_module_scratch(module, words[4], *control) <= DEKO_WARP_SCRATCH;
}

/* A shader keeping its own copy of the module, for its first draw and
 * the disk cache */
static struct gfx_shader *deko_shader_from_module(uint32_t stage, const void *module, size_t size)
{
   struct deko_shader *shader;
   uint32_t control, code;
   if (!deko_module_sizes((const uint8_t*)module, size, &control, &code))
      return NULL;
   shader = (struct deko_shader*)deko_object(POOL_SHADER, sizeof(*shader));
   if (!shader)
      return NULL;
   shader->module = (uint8_t*)object_pool_alloc(s_pools[POOL_MODULE], size);
   if (!shader->module)
   {
      object_pool_free(shader);
      return NULL;
   }
   memcpy(shader->module, module, size);
   retro_atomic_int_init(&shader->refs, 1);
   shader->size       = size;
   shader->base.stage = stage;
   return &shader->base;
}

#ifdef DEKO_BAKE
/* For Tools/deko3d/bake.sh: every stage's SPIR-V into the directory
 * DEKO_BAKE_DIR names, by its key */
static void deko_bake(const uint32_t *words, size_t n)
{
   char path[1024];
   FILE *f;
   const char *dir    = getenv("DEKO_BAKE_DIR");
   const uint64_t key = deko_baked_key(words, n);
   if (!dir)
      return;
   snprintf(path, sizeof(path), "%s/%08x%08x.spv", dir, (unsigned)(key >> 32), (unsigned)key);
   if (!(f = fopen(path, "wb")))
      return;
   fwrite(words, 4, n, f);
   fclose(f);
}
#endif

#ifdef DEKO_SWITCH2
/* The descriptor sets are as MaxwellCompiler.h has them: each holds one kind
 * of binding, whose numbers are drako3d's slots already */
static uint32_t deko_slot(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding)
{
   (void)user;
   (void)kind;
   (void)set;
   return binding;
}

/* The stage of the SPIR-V rslc made, by uam2 */
static struct gfx_shader *deko_shader_compiled(uint32_t stage, const uint32_t *words, size_t n)
{
   char err[256];
   dk2_shader module;
   struct gfx_shader *shader;
   if (!dk2_from_spirv(words, n, deko_slot, NULL, &module, err, sizeof(err)))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Could not compile a stage for the Switch 2: %s", err);
      return NULL;
   }
   shader = deko_shader_from_module(stage, module.dk2_dksh,
         (size_t)module.dk2_control_size + module.dk2_code_size);
   dk2_free(&module);
   return shader;
}
#else
/* The stage of the SPIR-V rslc made. The work block is this thread's,
 * kept between compiles. */
static struct gfx_shader *deko_shader_compiled(uint32_t stage, const uint32_t *words, size_t n)
{
   char err[256];
   struct mxw_module module;
   struct gfx_shader *shader = NULL;
   size_t len                = MXW_WORK_SIZE;
   void *work                = shader_arena_blob_alloc(NULL, len);
   enum mxw_status status    = MXW_NO_ROOM;
   err[0] = '\0';
   while (work)
   {
      status = mxw_compile(words, n, work, len, &module, err, sizeof(err));
      if (status != MXW_NO_ROOM || len >= MXW_WORK_SIZE * 16)
         break;
      shader_arena_blob_release(work);
      len *= 2;
      work = shader_arena_blob_alloc(NULL, len);
   }
   if (status == MXW_OK)
      shader = deko_shader_from_module(stage, module.data, module.size);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Could not compile a stage for Maxwell: %s", err[0] ? err : "out of memory");
   if (work)
      shader_arena_blob_release(work);
   return shader;
}
#endif

/* The stage made ahead, where it is one of those; compiled otherwise */
static struct gfx_shader *deko_shader_from_spirv(uint32_t stage, const uint32_t *words, size_t n)
{
   size_t size;
   const uint8_t *module;
#ifdef DEKO_BAKE
   deko_bake(words, n);
#endif
   module = deko_baked_find(words, n, &size);
   return module ? deko_shader_from_module(stage, module, size) : deko_shader_compiled(stage, words, n);
}

static bool deko_rslc_stage(uint32_t stage, enum rslc_stage *out)
{
   *out = stage == GFX_STAGE_VERTEX ? RSLC_STAGE_VERTEX : RSLC_STAGE_FRAGMENT;
   return stage == GFX_STAGE_VERTEX || stage == GFX_STAGE_PIXEL;
}

/* What the shared shaders' text is written against, bound as
 * MaxwellCompiler.h numbers it. In parts, a string literal being at most
 * 509 characters in C89. */
static const char *const s_shader_header[] = {
   "#version 450 core\n"
   "#extension GL_ARB_shading_language_include : enable\n"
   "#define ATTRIBUTE_LOCATION(x) layout(location = x)\n"
   "#define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)\n"
   "#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)\n"
   "#define UBO_BINDING(packing, x) layout(packing, set = 0, binding = (x - 1))\n"
   "#define SAMPLER_BINDING(x) layout(set = 1, binding = x)\n",
   "#define TEXEL_BUFFER_BINDING(x) layout(set = 1, binding = (x + 8))\n"
   "#define SSBO_BINDING(x) layout(std430, set = 2, binding = x)\n"
   "#define VARYING_LOCATION(x) layout(location = x)\n"
   "#define FORCE_EARLY_Z layout(early_fragment_tests) in\n"
   "#define API_VULKAN 1\n"
   "#define float2 vec2\n#define float3 vec3\n#define float4 vec4\n",
   "#define uint2 uvec2\n#define uint3 uvec3\n#define uint4 uvec4\n"
   "#define int2 ivec2\n#define int3 ivec3\n#define int4 ivec4\n"
   "#define frac fract\n#define lerp mix\n"
   "#define gl_VertexID gl_VertexIndex\n#define gl_InstanceID gl_InstanceIndex\n"
};

static struct gfx_shader *deko_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_code *source, const char *name, size_t name_len)
{
   char err[512];
   struct shader_text *code = (struct shader_text*)source;
   struct rslc_opts opts;
   struct rslc_result result;
   struct gfx_shader *shader;
   enum rslc_stage rstage;
   const char *text;
   size_t head_len;
   STUTTER_MARK(t);
   (void)self;
   (void)name;
   (void)name_len;
   if (!deko_rslc_stage(stage, &rstage))
      return NULL;
   text = shader_text_prepend_parts(code, s_shader_header,
         (int)(sizeof(s_shader_header) / sizeof(s_shader_header[0])), &head_len);
   if (!text)
      return NULL;
   memset(&opts, 0, sizeof(opts));
   opts.dst     = RSLC_DST_SPIRV;
   opts.err     = err;
   opts.err_cap = sizeof(err);
   for (;;)
   {
      err[0] = '\0';
      shader_arena_use(&opts);
      if (rslc_compile(text, head_len + shader_text_len(code), rstage, &opts, &result))
         break;
      if (!shader_arena_grow(err))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "rslc could not compile a shader: %s", err);
         return NULL;
      }
   }
   shader = deko_shader_from_spirv(stage, result.spirv, result.spirv_len);
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   shader_arena_blob_release(result.blob);
   return shader;
}

static struct gfx_shader *deko_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   struct gfx_shader *shader;
   enum rslc_stage rstage;
   STUTTER_MARK(t);
   (void)self;
   (void)name;
   (void)name_len;
   if (!deko_rslc_stage(stage, &rstage))
      return NULL;
   memset(&opts, 0, sizeof(opts));
   opts.dst     = RSLC_DST_SPIRV;
   opts.err     = err;
   opts.err_cap = sizeof(err);
   if (!shader_build_compile(fn, arg, rstage, SHADER_BUILD_VULKAN, 0, &opts, &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "rslc could not build a shader: %s", err);
      return NULL;
   }
   shader = deko_shader_from_spirv(stage, result.spirv, result.spirv_len);
   STUTTER_EMIT_SINCE(t, result.spirv_len);
   shader_arena_blob_release(result.blob);
   return shader;
}

static struct gfx_shader *deko_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   (void)self;
   (void)name;
   (void)name_len;
   return deko_shader_from_module(stage, data, length);
}

static void deko_shader_delete(struct gfx_shader *shader)
{
   struct deko_shader *s = (struct deko_shader*)shader;
   if (!s || retro_atomic_fetch_sub_int(&s->refs, 1) != 1)
      return;
   deko_object_forget(s);
   deko_free(&s->code, 0);
   object_pool_free(s->module);
   object_pool_free(s);
}

static const uint8_t *deko_shader_get_binary(const struct gfx_shader *shader, size_t *size)
{
   const struct deko_shader *s = (const struct deko_shader*)shader;
   *size = s->module ? s->size : 0;
   return s->module;
}

bool deko_shader_upload(struct deko_shader *shader)
{
   DkShaderMaker maker;
   uint32_t control, code;
   if (shader->code.block)
      return true;
   if (!deko_module_sizes(shader->module, shader->size, &control, &code)
         || !deko_alloc(&shader->code, DEKO_POOL_CODE, code, DK_SHADER_CODE_ALIGNMENT))
      return false;
   memcpy(deko_alloc_cpu(&shader->code), shader->module + control, code);
   dkShaderMakerDefaults(&maker, shader->code.block, shader->code.offset);
   maker.control = shader->module;
   dkShaderInitialize(&shader->shader, &maker);
   if (!*s_shader_cache)
   {
      object_pool_free(shader->module);
      shader->module = NULL;
   }
   return true;
}

/* ---- pipelines */

static DkBlendFactor deko_blend_factor(uint32_t factor, bool source, bool dual)
{
   static const DkBlendFactor alphas[8] = {
      DkBlendFactor_Zero,     DkBlendFactor_One,         DkBlendFactor_Zero,
      DkBlendFactor_Zero,     DkBlendFactor_SrcAlpha,    DkBlendFactor_InvSrcAlpha,
      DkBlendFactor_DstAlpha, DkBlendFactor_InvDstAlpha
   };
   /* the colour is the other side's */
   if (factor == 2)
      return source ? DkBlendFactor_DstColor : DkBlendFactor_SrcColor;
   if (factor == 3)
      return source ? DkBlendFactor_InvDstColor : DkBlendFactor_InvSrcColor;
   if (dual && factor == 4)
      return DkBlendFactor_Src1Alpha;
   if (dual && factor == 5)
      return DkBlendFactor_InvSrc1Alpha;
   return alphas[factor];
}

void deko_translate_state(struct deko_draw_state *out, uint32_t rs, uint32_t ds, uint32_t bs)
{
   static const DkCompareOp compare_ops[8] = {
      DkCompareOp_Never,   DkCompareOp_Less,     DkCompareOp_Equal,  DkCompareOp_Lequal,
      DkCompareOp_Greater, DkCompareOp_NotEqual, DkCompareOp_Gequal, DkCompareOp_Always
   };
   static const DkFace cull[4] = {
      DkFace_None, DkFace_Back, DkFace_Front, DkFace_FrontAndBack
   };
   static const DkPrimitive primitives[4] = {
      DkPrimitive_Points, DkPrimitive_Lines, DkPrimitive_Triangles, DkPrimitive_TriangleStrip
   };
   const bool blend = BS_BLEND(bs) != 0;
   const bool dual  = BS_DUAL_SRC(bs) != 0;
   /* padding too, as the states are compared whole */
   memset(out, 0, sizeof(*out));

   dkRasterizerStateDefaults(&out->rasterizer);
   out->rasterizer.depthClampEnable = 1;
   out->rasterizer.cullMode         = cull[RS_CULL(rs)];
   /* clockwise with y down, as the device has it */
   out->rasterizer.frontFace        = DkFrontFace_CW;
   out->primitive                   = primitives[RS_PRIMITIVE(rs)];

   dkDepthStencilStateDefaults(&out->depth);
   out->depth.depthTestEnable  = DS_TEST(ds);
   out->depth.depthWriteEnable = DS_TEST(ds) & DS_UPDATE(ds);
   out->depth.depthCompareOp   = compare_ops[DS_FUNC(ds)];

   /* blending before the logic op */
   dkColorStateDefaults(&out->color);
   out->color.blendEnableMask = blend;
   if (!blend && BS_LOGIC_OP(bs))
      out->color.logicOp = (DkLogicOp)BS_LOGIC_MODE(bs);

   out->write.masks = (BS_COLOR_UPDATE(bs) ? DkColorMask_RGB : 0u)
      | (BS_ALPHA_UPDATE(bs) ? DkColorMask_A : 0u);

   dkBlendStateDefaults(&out->blend);
   if (blend)
   {
      dkBlendStateSetOps(&out->blend, BS_SUBTRACT(bs) ? DkBlendOp_RevSub : DkBlendOp_Add,
            BS_SUBTRACT_A(bs) ? DkBlendOp_RevSub : DkBlendOp_Add);
      dkBlendStateSetFactors(&out->blend, deko_blend_factor(BS_SRC(bs), true, dual),
            deko_blend_factor(BS_DST(bs), false, dual),
            deko_blend_factor(BS_SRC_A(bs), true, dual),
            deko_blend_factor(BS_DST_A(bs), false, dual));
   }
}

static struct gfx_pipeline *deko_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length)
{
   struct gfx_pipeline *pipeline;
   (void)self;
   (void)cache_data;
   (void)cache_data_length;
   if (!config->vertex_shader || !config->pixel_shader || config->geometry_shader)
      return NULL;
   pipeline = (struct gfx_pipeline*)deko_object(POOL_PIPELINE, sizeof(*pipeline));
   if (!pipeline)
      return NULL;
   pipeline->config = *config;
   retro_atomic_fetch_add_int(&((struct deko_shader*)config->vertex_shader)->refs, 1);
   retro_atomic_fetch_add_int(&((struct deko_shader*)config->pixel_shader)->refs, 1);
   return pipeline;
}

static void deko_pipeline_delete(struct gfx_pipeline *pipeline)
{
   if (!pipeline)
      return;
   deko_object_forget(pipeline);
   deko_shader_delete((struct gfx_shader*)pipeline->config.vertex_shader);
   deko_shader_delete((struct gfx_shader*)pipeline->config.pixel_shader);
   object_pool_free(pipeline);
}

/* ---- vertex formats */

/* An attribute, if enabled, at a shader location (ShaderAttrib): its type
 * is a ComponentFormat (UByte, Byte, UShort, Short, Float, then three
 * read as float) */
static void deko_add_attribute(struct deko_vertex_format *vf, const struct gfx_attribute *attr,
      uint32_t location)
{
   static const DkVtxAttribSize sizes[3][4] = {
      {DkVtxAttribSize_1x8, DkVtxAttribSize_2x8, DkVtxAttribSize_4x8, DkVtxAttribSize_4x8},
      {DkVtxAttribSize_1x16, DkVtxAttribSize_2x16, DkVtxAttribSize_4x16, DkVtxAttribSize_4x16},
      {DkVtxAttribSize_1x32, DkVtxAttribSize_2x32, DkVtxAttribSize_3x32, DkVtxAttribSize_4x32}
   };
   static const DkVtxAttribType types[2][2] = {
      {DkVtxAttribType_Unorm, DkVtxAttribType_Snorm}, {DkVtxAttribType_Uint, DkVtxAttribType_Sint}
   };
   const uint32_t type = attr->type < 4 ? attr->type : 4;
   DkVtxAttribState *a = &vf->attributes[location];
   if (!attr->enable)
      return;
   a->bufferId = 0;
   a->isFixed  = 0;
   a->offset   = (uint32_t)attr->offset;
   a->size     = sizes[type >> 1][attr->components - 1];
   a->type     = type == 4 ? DkVtxAttribType_Float : types[attr->integer ? 1 : 0][type & 1];
}

static struct gfx_vertex_format *deko_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   struct deko_vertex_format *vf =
      (struct deko_vertex_format*)deko_object(POOL_VERTEX_FORMAT, sizeof(*vf));
   uint32_t i;
   (void)self;
   if (!vf)
      return NULL;
   vf->base.decl = *decl;
   for (i = 0; i < DEKO_VERTEX_ATTRIBUTES; i++)
   {
      vf->attributes[i].isFixed = 1;
      vf->attributes[i].size    = DkVtxAttribSize_1x32;
      vf->attributes[i].type    = DkVtxAttribType_Float;
   }
   deko_add_attribute(vf, &decl->position, 0);
   deko_add_attribute(vf, &decl->posmtx, 1);
   for (i = 0; i < 3; i++)
      deko_add_attribute(vf, &decl->normals[i], 2 + i);
   for (i = 0; i < 2; i++)
      deko_add_attribute(vf, &decl->colors[i], 5 + i);
   for (i = 0; i < 8; i++)
      deko_add_attribute(vf, &decl->texcoords[i], 8 + i);
   return &vf->base;
}

static void deko_vertex_format_delete(struct gfx_vertex_format *format)
{
   deko_object_forget(format);
   object_pool_free(format);
}

void deko_objects_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture             = deko_create_texture;
   ops->create_staging_texture     = deko_create_staging_texture;
   ops->create_framebuffer         = deko_create_framebuffer;
   ops->create_shader_from_source  = deko_create_shader_from_source;
   ops->create_shader_from_build   = deko_create_shader_from_build;
   ops->create_shader_from_binary  = deko_create_shader_from_binary;
   ops->create_vertex_format       = deko_create_vertex_format;
   ops->create_pipeline            = deko_create_pipeline;
   ops->texture_delete             = deko_texture_delete;
   ops->texture_copy_rectangle     = deko_texture_copy_rectangle;
   ops->texture_load               = deko_texture_load;
   ops->texture_lend_load          = deko_texture_lend_load;
   ops->texture_commit_load        = deko_texture_commit_load;
   ops->texture_finished_rendering = deko_texture_finished_rendering;
   ops->staging_delete             = deko_staging_delete;
   ops->staging_copy_from_texture  = deko_staging_copy_from_texture;
   ops->staging_copy_to_texture    = deko_staging_copy_to_texture;
   ops->staging_map                = deko_staging_map;
   ops->staging_unmap              = deko_staging_unmap;
   ops->staging_flush              = deko_staging_flush;
   ops->framebuffer_delete         = deko_framebuffer_delete;
   ops->shader_delete              = deko_shader_delete;
   ops->shader_get_binary          = deko_shader_get_binary;
   ops->pipeline_delete            = deko_pipeline_delete;
   ops->vertex_format_delete       = deko_vertex_format_delete;
}
