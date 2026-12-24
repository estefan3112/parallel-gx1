/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * renderer_test - drives the deko3d backend through the backend interface
 * (VideoCommon/GfxBackend.h) on the mock (mock.h), with what a picture alone
 * does not show: textures of every format there and back through each kind of
 * copy, the bounding box, sample counts, texel buffers, the frontend holding
 * pictures, and memory, descriptors and samplers given back or run out of.
 *
 *   renderer_test [seed]
 *
 * Built and run by renderer_test.sh. Exits with 1 where one failed. C89 but
 * for what deko3d.h asks.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Deko3D/DKGfx.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/ShaderText.h"
#include "mock.h"

/* What the backend takes from VideoCommon */

static struct gfx_framebuffer *s_framebuffer;
static const struct gfx_pipeline *s_pipeline;
static uint8_t *s_vertices;
static uint16_t *s_indices;
static bool s_dirty[3];
static bool s_shader_cache;
static uint32_t s_constants[3][64];
static struct gfx_perf_query s_query;
static unsigned s_failed;

const struct gfx_backend_ops *g_gfx_ops;

static void no_delete(struct gfx_device *self)
{
   (void)self;
}

/* The one entry the backend passes on to, device_delete, in its place */
#define NONE_10 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
const struct gfx_backend_ops gfx_default_ops = {
   NONE_10, NONE_10, NONE_10, NONE_10, NONE_10, NONE_10, NONE_10, 0, 0, 0, no_delete,
   NONE_10, 0, 0, 0, 0, 0
};

struct gfx_framebuffer **gfx_device_framebuffer(struct gfx_device *self)
{
   (void)self;
   return &s_framebuffer;
}

const struct gfx_pipeline **gfx_device_pipeline(struct gfx_device *self)
{
   (void)self;
   return &s_pipeline;
}

void gfx_vertex_manager_set_buffer(struct gfx_vertex_manager *self, uint8_t *base, uint8_t *cur,
      uint8_t *end, uint16_t *indices)
{
   (void)self;
   (void)base;
   (void)end;
   s_vertices = cur;
   s_indices  = indices;
}

void gfx_vertex_manager_invalidate_constants(void)
{
   s_dirty[0] = s_dirty[1] = s_dirty[2] = true;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   va_list ap;
   (void)level;
   (void)type;
   fprintf(stderr, "%s:%d: ", file, line);
   va_start(ap, format);
   vfprintf(stderr, format, ap);
   va_end(ap);
   fprintf(stderr, "\n");
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   fprintf(stderr, "%s:%d: alert: %s\n", file, line, format);
   s_failed++;
   return true;
}

/* The frontend: a picture is looked at as late as it may be */

#define SYNCS 3
static DkDevice s_device;
static uint32_t s_index;
static struct
{
   DkImage  image;
   DkFence  fence;
   bool     set;
   unsigned w, h;
   uint8_t  color;
} s_shown[SYNCS];

static void look(uint32_t index)
{
   static uint8_t px[256 * 256 * 4];
   if (!s_shown[index].set)
      return;
   s_shown[index].set = false;
   if (mock_read_image(&s_shown[index].image, &s_shown[index].fence, s_shown[index].w,
            s_shown[index].h, px) || px[0] != s_shown[index].color
         || px[(s_shown[index].w * s_shown[index].h - 1) * 4] != s_shown[index].color)
   {
      printf("a picture of colour %u was %u when it was looked at\n", s_shown[index].color, px[0]);
      s_failed++;
   }
}

static uint8_t s_next_color;

static void fe_set_image(void *h, const struct retro_deko3d_image *image, const DkFence *fence)
{
   (void)h;
   s_shown[s_index].set = false;
   if (!image)
      return;
   s_shown[s_index].image = *image->image;
   s_shown[s_index].fence = *fence;
   s_shown[s_index].w     = image->width;
   s_shown[s_index].h     = image->height;
   s_shown[s_index].color = s_next_color;
   s_shown[s_index].set   = true;
}

static uint32_t fe_index(void *h)
{
   (void)h;
   return s_index;
}

static uint32_t fe_mask(void *h)
{
   (void)h;
   return (1u << SYNCS) - 1;
}

static void fe_wait(void *h)
{
   (void)h;
   look(s_index);
}

static void fe_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   (void)data;
   (void)w;
   (void)h;
   (void)pitch;
   s_index = (s_index + 1) % SYNCS;
   look(s_index);
}

static void efb_size(uint32_t *w, uint32_t *h)
{
   *w = 640;
   *h = 528;
}

/* The tests */

static struct gfx_device *const s_self = NULL;
static uint32_t s_seed;

static uint32_t rnd(uint32_t below)
{
   s_seed = s_seed * 1664525u + 1013904223u;
   return (s_seed >> 8) % below;
}

static void check(bool ok, const char *what, unsigned n)
{
   if (ok)
      return;
   if (s_failed++ < 20)
      printf("%s: %u\n", what, n);
}

static struct gfx_texture *make_texture(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers,
      uint32_t format, uint32_t flags)
{
   struct gfx_texture_config c;
   memset(&c, 0, sizeof(c));
   c.width   = w;
   c.height  = h;
   c.levels  = levels;
   c.layers  = layers;
   c.samples = 1;
   c.format  = format;
   c.flags   = flags;
   c.type    = layers == 1 && rnd(2) ? GFX_TEXTYPE_2D : GFX_TEXTYPE_2D_ARRAY;
   return g_gfx_ops->create_texture(s_self, &c, NULL, 0);
}

static struct gfx_staging_texture *make_staging(uint32_t w, uint32_t h, uint32_t format,
      uint32_t type)
{
   struct gfx_texture_config c;
   memset(&c, 0, sizeof(c));
   c.width   = w;
   c.height  = h;
   c.levels  = 1;
   c.layers  = 1;
   c.samples = 1;
   c.format  = format;
   return g_gfx_ops->create_staging_texture(s_self, type, &c);
}

static struct gfx_shader *make_shader(uint32_t stage, const char *text)
{
   struct shader_text t;
   struct gfx_shader *s;
   shader_text_init(&t, 4096);
   shader_text_puts(&t, text);
   s = g_gfx_ops->create_shader_from_source(s_self, stage, (struct shader_code*)&t, NULL, 0);
   shader_text_free(&t);
   if (!s)
   {
      printf("a shader did not compile\n");
      exit(1);
   }
   return s;
}

#define BLEND_OFF (3u << 3)

static struct gfx_pipeline *make_pipeline(struct gfx_shader *vs, struct gfx_shader *ps)
{
   struct gfx_pipeline_config c;
   memset(&c, 0, sizeof(c));
   c.vertex_shader = vs;
   c.pixel_shader  = ps;
   c.rasterization = 2u << 3; /* triangles */
   c.blending      = BLEND_OFF;
   c.usage         = GFX_PIPELINE_UTILITY;
   return g_gfx_ops->create_pipeline(s_self, &c, NULL, 0);
}

/* Random texels, rows without a gap */
static uint8_t *noise(uint32_t size)
{
   uint8_t *p = (uint8_t*)malloc(size);
   uint32_t i;
   for (i = 0; i < size; i++)
      p[i] = (uint8_t)rnd(256);
   return p;
}

static struct gfx_shader *s_vs;
static struct gfx_pipeline *s_red;
static struct gfx_framebuffer *s_target;
static struct gfx_texture *s_target_color;

static void draw_all(struct gfx_pipeline *p, struct gfx_framebuffer *fb, const struct gfx_rect *rc)
{
   g_gfx_ops->set_framebuffer(s_self, fb);
   g_gfx_ops->set_pipeline(s_self, p);
   g_gfx_ops->set_viewport(s_self, 0.0f, 0.0f, (float)fb->width, (float)fb->height, 0.0f, 1.0f);
   g_gfx_ops->set_scissor_rect(s_self, rc);
   g_gfx_ops->draw(s_self, 0, 3);
}

/* What a part of a texture holds, against rows of it */
static void check_texture(struct gfx_texture *t, const struct gfx_rect *rc, uint32_t layer,
      uint32_t level, const uint8_t *rows, uint32_t pitch, const char *what)
{
   const uint32_t texel           = gfx_format_texel_size(t->config.format);
   const uint32_t w               = (uint32_t)gfx_rect_width(rc);
   const uint32_t h               = (uint32_t)gfx_rect_height(rc);
   const uint32_t x               = rnd(9);
   const uint32_t y               = rnd(9);
   struct gfx_staging_texture *s  = make_staging(w + x, h + y, t->config.format,
         rnd(2) ? GFX_STAGING_READBACK : GFX_STAGING_MUTABLE);
   const struct gfx_rect to       = gfx_rect_make((int)x, (int)y, (int)(x + w), (int)(y + h));
   uint32_t i;
   bool same = true;
   g_gfx_ops->staging_copy_from_texture(s, t, rc, layer, level, &to);
   g_gfx_ops->staging_flush(s);
   check(g_gfx_ops->staging_map(s) && s->map_pointer, "staging map", 0);
   for (i = 0; i < h; i++)
      same &= !memcmp(s->map_pointer + (y + i) * s->map_stride + x * texel, rows + i * pitch,
            w * texel);
   check(same, what, t->config.format);
   g_gfx_ops->staging_unmap(s);
   g_gfx_ops->staging_delete(s);
}

static void test_textures(void)
{
   static const uint32_t formats[] = {
      GFX_TEXFMT_RGBA8, GFX_TEXFMT_BGRA8, GFX_TEXFMT_RGB10_A2, GFX_TEXFMT_RGBA16F, GFX_TEXFMT_R16,
      GFX_TEXFMT_R32F, GFX_TEXFMT_RG16F
   };
   unsigned n;
   for (n = 0; n < 200; n++)
   {
      const uint32_t format = formats[rnd(7)];
      const uint32_t texel  = gfx_format_texel_size(format);
      const uint32_t w      = 1 + rnd(150);
      const uint32_t h      = 1 + rnd(150);
      const uint32_t layers = 1 + rnd(3);
      const uint32_t level  = w > 8 && h > 8 ? rnd(3) : 0;
      const uint32_t layer  = rnd(layers);
      const uint32_t lw     = w >> level ? w >> level : 1;
      const uint32_t lh     = h >> level ? h >> level : 1;
      const uint32_t row    = lw + rnd(9);
      const uint32_t size   = row * lh * texel;
      uint8_t *data         = noise(size);
      struct gfx_texture *a = make_texture(w, h, 3, layers, format, 0);
      struct gfx_texture *b = make_texture(w + 5, h + 3, 3, layers, format, 0);
      struct gfx_rect all   = gfx_rect_make(0, 0, (int)lw, (int)lh);
      struct gfx_rect part, moved;
      unsigned times = 1 + rnd(3);
      /* more than once: the later ones come after a use in the same list */
      while (times--)
      {
         uint8_t *lent;
         data[rnd(size)] ^= 0x55;
         lent = rnd(2) ? g_gfx_ops->texture_lend_load(a, level, lw, lh, row, size, layer) : NULL;
         if (lent)
         {
            memcpy(lent, data, size);
            g_gfx_ops->texture_commit_load(a);
         }
         else
            g_gfx_ops->texture_load(a, level, lw, lh, row, data, size, layer);
         g_gfx_ops->texture_copy_rectangle(b, a, &all, layer, level, &all, layer, level);
         if (rnd(2))
            draw_all(s_red, s_target, &all);
         if (rnd(3) == 0)
            g_gfx_ops->flush(s_self);
      }
      part.left   = (int)rnd(lw);
      part.top    = (int)rnd(lh);
      part.right  = part.left + 1 + (int)rnd(lw - (uint32_t)part.left);
      part.bottom = part.top + 1 + (int)rnd(lh - (uint32_t)part.top);
      check_texture(a, &part, layer, level, data + (uint32_t)part.top * row * texel
            + (uint32_t)part.left * texel, row * texel, "a texture loaded");
      check_texture(b, &all, layer, level, data, row * texel, "a texture copied");
      /* through memory the CPU writes, into another place */
      {
         struct gfx_staging_texture *s = make_staging(lw, lh, format,
               rnd(2) ? GFX_STAGING_UPLOAD : GFX_STAGING_MUTABLE);
         uint32_t y;
         g_gfx_ops->staging_map(s);
         for (y = 0; y < lh; y++)
            memcpy(s->map_pointer + y * s->map_stride, data + y * row * texel, lw * texel);
         if (!s->persistent_map)
            g_gfx_ops->staging_unmap(s);
         moved = part;
         if (part.left)
         {
            moved.left--;
            moved.right--;
         }
         g_gfx_ops->staging_copy_to_texture(s, &part, b, &moved, layer, level);
         check_texture(b, &moved, layer, level, data + (uint32_t)part.top * row * texel
               + (uint32_t)part.left * texel, row * texel, "a texture from staging memory");
         g_gfx_ops->staging_flush(s);
         g_gfx_ops->staging_delete(s);
      }
      g_gfx_ops->texture_delete(a);
      g_gfx_ops->texture_delete(b);
      free(data);
   }
}

static void test_large(void)
{
   /* larger than an upload's share of the ring, and than a memory block */
   const uint32_t w      = 4096;
   const uint32_t h      = 2560;
   uint8_t *data         = noise(w * h * 4);
   struct gfx_texture *t = make_texture(w, h, 1, 1, GFX_TEXFMT_RGBA8, 0);
   const struct gfx_rect part = gfx_rect_make(3000, 2000, 4096, 2560);
   g_gfx_ops->texture_load(t, 0, w, h, w, data, w * h * 4, 0);
   check_texture(t, &part, 0, 0, data + (2000 * w + 3000) * 4, w * 4, "a large texture");
   g_gfx_ops->texture_delete(t);
   free(data);
}

/* s_vs's triangle is clockwise with y down, the front as Vulkan has it */
/* The alpha blends with a destination factor of its own */
static void test_alpha_factor(void)
{
   static const uint8_t want[4] = {255, 0, 255, 0};
   static const float blue[4]   = {0.0f, 0.0f, 1.0f, 1.0f};
   const struct gfx_rect one    = gfx_rect_make(7, 9, 8, 10);
   struct gfx_pipeline_config c = s_red->config;
   struct gfx_pipeline *p;
   /* the colours added; of the alphas nothing is left */
   c.blending = BLEND_OFF | 1u | (1u << 8) | (1u << 11);
   p          = g_gfx_ops->create_pipeline(s_self, &c, NULL, 0);
   g_gfx_ops->set_and_clear_framebuffer(s_self, s_target, blue, 0.0f);
   draw_all(p, s_target, &one);
   check_texture(s_target_color, &one, 0, 0, want, 4, "an alpha blended");
   g_gfx_ops->pipeline_delete(p);
}

static void test_culling(void)
{
   static const uint8_t texels[2][4] = {{255, 0, 0, 255}, {0, 0, 0, 0}};
   static const float none[4]        = {0.0f, 0.0f, 0.0f, 0.0f};
   const struct gfx_rect one         = gfx_rect_make(7, 9, 8, 10);
   uint32_t cull;
   for (cull = 0; cull < 4; cull++)
   {
      struct gfx_pipeline_config c = s_red->config;
      struct gfx_pipeline *p;
      c.rasterization = cull | (2u << 3);
      p               = g_gfx_ops->create_pipeline(s_self, &c, NULL, 0);
      g_gfx_ops->set_and_clear_framebuffer(s_self, s_target, none, 0.0f);
      draw_all(p, s_target, &one);
      /* none, the back, the front, both */
      check_texture(s_target_color, &one, 0, 0, texels[cull >= 2], 4, "a face culled");
      g_gfx_ops->pipeline_delete(p);
   }
}

static void test_bounding_box(void)
{
   struct gfx_shader *ps = make_shader(GFX_STAGE_PIXEL,
         "FRAGMENT_OUTPUT_LOCATION(0) out vec4 c;\n"
         "SSBO_BINDING(0) coherent buffer B { int b[4]; };\n"
         "void main() { ivec2 p = ivec2(gl_FragCoord.xy);\n"
         "  atomicMin(b[0], p.x); atomicMax(b[1], p.x);\n"
         "  atomicMin(b[2], p.y); atomicMax(b[3], p.y);\n"
         "  c = vec4(1.0); }\n");
   struct gfx_pipeline *p = make_pipeline(s_vs, ps);
   static const int32_t start[4] = {9999, -1, 9999, -1};
   int32_t got[4];
   unsigned n;
   g_gfx_ops->shader_delete(ps);
   check(g_gfx_ops->bounding_box_initialize(NULL), "the bounding box", 0);
   for (n = 0; n < 40; n++)
   {
      struct gfx_rect rc;
      rc.left   = (int)rnd(100);
      rc.top    = (int)rnd(100);
      rc.right  = rc.left + 1 + (int)rnd(100);
      rc.bottom = rc.top + 1 + (int)rnd(100);
      g_gfx_ops->bounding_box_write(NULL, 0, start, 4);
      draw_all(p, s_target, &rc);
      if (rnd(2))
      {
         /* two of them again, after the draw and before the next */
         g_gfx_ops->bounding_box_write(NULL, 1, start + 1, 2);
         rc.right  = rc.left + 1 + (int)rnd(20);
         rc.bottom = rc.top + 1 + (int)rnd(20);
         draw_all(p, s_target, &rc);
         g_gfx_ops->bounding_box_read(NULL, 0, 4, got);
         check(got[0] == rc.left && got[1] == rc.right - 1 && got[2] == rc.top,
               "a bounding box written again", n);
         continue;
      }
      g_gfx_ops->bounding_box_read(NULL, 0, 4, got);
      check(got[0] == rc.left && got[1] == rc.right - 1 && got[2] == rc.top
            && got[3] == rc.bottom - 1, "a bounding box", n);
      g_gfx_ops->bounding_box_read(NULL, 2, 1, got);
      check(got[0] == rc.top, "a bounding box's side", n);
   }
   g_gfx_ops->pipeline_delete(p);
}

static void test_queries(void)
{
   uint32_t want = 0;
   unsigned n;
   check(g_gfx_ops->perf_query_initialize(&s_query), "the queries", 0);
   g_gfx_ops->reset_query(&s_query);
   for (n = 0; n < 1300; n++)
   {
      const uint32_t w         = 1 + rnd(12);
      const uint32_t h         = 1 + rnd(12);
      const struct gfx_rect rc = gfx_rect_make(3, 5, (int)(3 + w), (int)(5 + h));
      const uint32_t group     = rnd(2);
      if (group == 1)
         want += w * h;
      g_gfx_ops->enable_query(&s_query, group);
      draw_all(s_red, s_target, &rc);
      g_gfx_ops->disable_query(&s_query, group);
      if (rnd(200) == 0)
         g_gfx_ops->flush(s_self);
   }
   g_gfx_ops->flush_results(&s_query);
   check(g_gfx_ops->is_flushed(&s_query), "queries flushed", 0);
   check(g_gfx_ops->get_query_result(&s_query, 2) == want / 4, "samples counted", want / 4);
}

static void test_texel_buffers(void)
{
   struct gfx_shader *ps = make_shader(GFX_STAGE_PIXEL,
         "FRAGMENT_OUTPUT_LOCATION(0) out vec4 c;\n"
         "UBO_BINDING(std140, 1) uniform U { uint at; uint pal; };\n"
         "TEXEL_BUFFER_BINDING(0) uniform usamplerBuffer t;\n"
         "TEXEL_BUFFER_BINDING(1) uniform usamplerBuffer q;\n"
         "void main() { uint i = texelFetch(t, int(at) + int(gl_FragCoord.x)).x;\n"
         "  c = vec4(float(texelFetch(q, int(pal + i)).x & 255u) / 255.0, 0.0, 0.0, 1.0); }\n");
   struct gfx_pipeline *p   = make_pipeline(s_vs, ps);
   const struct gfx_rect rc = gfx_rect_make(0, 0, 64, 1);
   unsigned n, x;
   g_gfx_ops->shader_delete(ps);
   for (n = 0; n < 40; n++)
   {
      uint8_t *data    = noise(64);
      uint8_t *palette = noise(512);
      uint32_t uniforms[4], row[64];
      check(g_gfx_ops->upload_texel_buffer_palette(NULL, data, 64, 0, &uniforms[0], palette, 512, 1,
               &uniforms[1]), "texels uploaded", n);
      g_gfx_ops->upload_utility_uniforms(NULL, uniforms, sizeof(uniforms));
      draw_all(p, s_target, &rc);
      for (x = 0; x < 64; x++)
         row[x] = palette[data[x] * 2] | 0xFF000000u;
      check_texture(s_target_color, &rc, 0, 0, (const uint8_t*)row, 256, "palette texels");
      free(data);
      free(palette);
   }
   g_gfx_ops->pipeline_delete(p);
}

/* Indexed, with vertices of their own, constants and a sampled texture */
static void test_vertices(void)
{
   struct gfx_shader *vs = make_shader(GFX_STAGE_VERTEX,
         "ATTRIBUTE_LOCATION(0) in vec2 p; ATTRIBUTE_LOCATION(5) in vec4 c;\n"
         "UBO_BINDING(std140, 2) uniform V { vec4 move; };\n"
         "VARYING_LOCATION(0) out vec4 o;\n"
         "void main() { o = c; gl_Position = vec4(p + move.xy, 0.0, 1.0); }\n");
   struct gfx_shader *ps = make_shader(GFX_STAGE_PIXEL,
         "VARYING_LOCATION(0) in vec4 o; FRAGMENT_OUTPUT_LOCATION(0) out vec4 c;\n"
         "SAMPLER_BINDING(3) uniform sampler2DArray s;\n"
         "UBO_BINDING(std140, 1) uniform P { vec4 add; };\n"
         "void main() { c = o * texture(s, vec3(0.5, 0.5, 0.0)) + add; }\n");
   struct gfx_vertex_decl decl;
   struct gfx_vertex_format *vf;
   struct gfx_pipeline_config c;
   struct gfx_pipeline *p;
   struct gfx_texture *t = NULL;
   unsigned n;
   memset(&decl, 0, sizeof(decl));
   decl.stride               = 12;
   decl.position.type        = 4;
   decl.position.components  = 2;
   decl.position.enable      = true;
   decl.colors[0].components = 4;
   decl.colors[0].offset     = 8;
   decl.colors[0].enable     = true;
   vf = g_gfx_ops->create_vertex_format(s_self, &decl);
   memset(&c, 0, sizeof(c));
   c.vertex_format = vf;
   c.vertex_shader = vs;
   c.pixel_shader  = ps;
   c.rasterization = 3u << 3; /* strips */
   c.blending      = BLEND_OFF;
   p = g_gfx_ops->create_pipeline(s_self, &c, NULL, 0);
   while (!t || t->config.type != GFX_TEXTYPE_2D_ARRAY)
   {
      if (t)
         g_gfx_ops->texture_delete(t);
      t = make_texture(4, 4, 1, 1, GFX_TEXFMT_RGBA8, 0);
   }
   for (n = 0; n < 60; n++)
   {
      static const float corners[4][2] = {{-1, -1}, {0, -1}, {-1, 0}, {0, 0}};
      const struct gfx_rect all  = gfx_rect_make(0, 0, 256, 256);
      const struct gfx_rect one  = gfx_rect_make(130, 130, 131, 131);
      const uint32_t colour      = 0xFF000000u | rnd(200);
      const uint32_t white       = 0xFFFFFFFFu;
      const float constants[2][4] = {{1.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}};
      const uint32_t want        = colour | 0xFF00u;
      uint32_t texels[16], base_vertex, base_index, i;
      for (i = 0; i < 16; i++)
         texels[i] = white;
      if (n % 7 == 0)
         g_gfx_ops->texture_load(t, 0, 4, 4, 4, (const uint8_t*)texels, 64, 0);
      memcpy(s_constants[1], constants[0], 16);
      memcpy(s_constants[0], constants[1], 16);
      s_dirty[0] = s_dirty[1] = true;
      g_gfx_ops->upload_uniforms(NULL);
      g_gfx_ops->reset_buffer(NULL, 12);
      for (i = 0; i < 4; i++)
      {
         memcpy(s_vertices + i * 12, corners[i], 8);
         memcpy(s_vertices + i * 12 + 8, &colour, 4);
         /* a strip cut in front of the one that counts */
         s_indices[i] = (uint16_t)(i & 1);
         s_indices[5 + i] = (uint16_t)i;
      }
      s_indices[4] = 0xFFFF;
      g_gfx_ops->set_texture(s_self, 3, t);
      g_gfx_ops->set_framebuffer(s_self, s_target);
      g_gfx_ops->set_pipeline(s_self, p);
      g_gfx_ops->set_viewport(s_self, 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f);
      g_gfx_ops->set_scissor_rect(s_self, &all);
      g_gfx_ops->commit_buffer(NULL, 4, 12, 9, &base_vertex, &base_index);
      g_gfx_ops->draw_indexed(s_self, base_index, 9, base_vertex);
      check_texture(s_target_color, &one, 0, 0, (const uint8_t*)&want, 4, "a pixel drawn");
      g_gfx_ops->clear_region(s_self, &all, rnd(2) != 0, true, false, rnd(1u << 24), 0);
   }
   g_gfx_ops->pipeline_delete(p);
   g_gfx_ops->shader_delete(vs);
   g_gfx_ops->shader_delete(ps);
   g_gfx_ops->vertex_format_delete(vf);
   g_gfx_ops->texture_delete(t);
}

/* Pictures handed on where they are, some deleted while the frontend still
 * reads them */
static void test_presentation(void)
{
   unsigned n;
   for (n = 0; n < 60; n++)
   {
      const float shade = (float)(n + 1) / 255.0f;
      float color[4];
      color[0] = color[1] = color[2] = shade;
      color[3] = 1.0f;
      s_next_color = (uint8_t)(n + 1);
      if (rnd(2))
      {
         struct gfx_texture *t       = make_texture(200, 100, 1, 1, GFX_TEXFMT_RGBA8,
               GFX_TEXFLAG_RENDER_TARGET);
         struct gfx_framebuffer *fb = g_gfx_ops->create_framebuffer(s_self, t, NULL);
         g_gfx_ops->set_and_clear_framebuffer(s_self, fb, color, 0.0f);
         check(g_gfx_ops->present_texture(s_self, t, 200, 100), "a texture handed on", n);
         check(g_gfx_ops->is_texture_held(s_self, t), "a texture held", n);
         g_gfx_ops->set_framebuffer(s_self, NULL);
         g_gfx_ops->framebuffer_delete(fb);
         g_gfx_ops->texture_delete(t);
      }
      else
      {
         check(g_gfx_ops->bind_backbuffer(s_self, color), "a picture begun", n);
         g_gfx_ops->present_backbuffer(s_self);
      }
      /* others where the deleted ones were, were they given back early */
      {
         struct gfx_texture *t = make_texture(200, 100, 1, 1, GFX_TEXFMT_RGBA8, 0);
         uint8_t *data         = noise(200 * 100 * 4);
         g_gfx_ops->texture_load(t, 0, 200, 100, 200, data, 200 * 100 * 4, 0);
         if (rnd(2))
            g_gfx_ops->wait_for_gpu_idle(s_self);
         g_gfx_ops->texture_delete(t);
         free(data);
      }
   }
}

static void test_limits(void)
{
   struct gfx_sampler_state state;
   struct gfx_texture **many;
   struct gfx_shader *copy;
   const uint8_t *binary;
   size_t size;
   unsigned n;
   /* more samplers than there are descriptors */
   for (n = 0; n < 9000; n++)
   {
      state.tm0 = n << 8;
      state.tm1 = 0x4000;
      g_gfx_ops->set_sampler_state(s_self, n % 8, &state);
   }
   /* image descriptors, given back and used again */
   many = (struct gfx_texture**)calloc(12000, sizeof(*many));
   for (n = 0; n < 40000; n++)
   {
      const uint32_t i = rnd(12000);
      if (many[i])
         g_gfx_ops->texture_delete(many[i]);
      many[i] = make_texture(1 + rnd(16), 1 + rnd(16), 1, 1, GFX_TEXFMT_RGBA8, 0);
      check(many[i] != NULL, "a small texture", n);
      if (rnd(500) == 0)
         g_gfx_ops->flush(s_self);
   }
   for (n = 0; n < 12000; n++)
      if (many[n])
         g_gfx_ops->texture_delete(many[n]);
   free(many);
   /* a shader from what the cache keeps of it, and from less */
   binary = g_gfx_ops->shader_get_binary(s_vs, &size);
   copy   = g_gfx_ops->create_shader_from_binary(s_self, GFX_STAGE_VERTEX, binary, size, NULL, 0);
   check(copy != NULL, "a shader from its binary", 0);
   g_gfx_ops->shader_delete(copy);
   for (n = 0; n < size; n += 1 + n / 8)
      check(!g_gfx_ops->create_shader_from_binary(s_self, GFX_STAGE_VERTEX, binary, n, NULL, 0),
            "a shader from part of a binary", n);
}

int main(int argc, char **argv)
{
   struct retro_hw_render_interface_deko3d iface;
   struct deko_gfx_links links;
   struct gfx_shader *ps;
   DkDeviceMaker maker;
   unsigned i;
   s_seed = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 1;

   dkDeviceMakerDefaults(&maker);
   maker.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
   s_device    = dkDeviceCreate(&maker);
   memset(&iface, 0, sizeof(iface));
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   iface.device              = s_device;
   iface.set_image           = fe_set_image;
   iface.get_sync_index      = fe_index;
   iface.get_sync_index_mask = fe_mask;
   iface.wait_sync_index     = fe_wait;
   memset(&links, 0, sizeof(links));
   links.common.pixel.data       = s_constants[0];
   links.common.vertex.data      = s_constants[1];
   links.common.geometry.data    = s_constants[2];
   links.common.pixel.dirty      = &s_dirty[0];
   links.common.vertex.dirty     = &s_dirty[1];
   links.common.geometry.dirty   = &s_dirty[2];
   links.common.pixel.size       = sizeof(s_constants[0]);
   links.common.vertex.size      = sizeof(s_constants[1]);
   links.common.geometry.size    = sizeof(s_constants[2]);
   links.common.max_vertex_bytes = 1u << 24;
   links.common.max_indices      = 1u << 18;
   links.common.efb_size         = efb_size;
   links.video_refresh           = fe_refresh;
   links.shader_cache            = &s_shader_cache;
   for (i = 0; i < 2; i++)
   {
      /* twice: the second time after everything went */
      if (!deko_gfx_create(s_self, &iface, 256, 256, 1.0f, &links))
         return 1;
      s_shader_cache = true;
      s_vs           = make_shader(GFX_STAGE_VERTEX,
            "void main() { gl_Position = vec4(float((gl_VertexID & 1) * 4) - 1.0,\n"
            "  float((gl_VertexID & 2) * 2) - 1.0, 0.0, 1.0); }\n");
      ps = make_shader(GFX_STAGE_PIXEL, "FRAGMENT_OUTPUT_LOCATION(0) out vec4 c;\n"
            "void main() { c = vec4(1.0, 0.0, 0.0, 1.0); }\n");
      s_red = make_pipeline(s_vs, ps);
      g_gfx_ops->shader_delete(ps);
      s_target_color = make_texture(256, 256, 1, 1, GFX_TEXFMT_RGBA8, GFX_TEXFLAG_RENDER_TARGET);
      s_target       = g_gfx_ops->create_framebuffer(s_self, s_target_color, NULL);
      test_textures();
      test_large();
      test_culling();
      test_alpha_factor();
      test_bounding_box();
      test_queries();
      test_texel_buffers();
      test_vertices();
      test_presentation();
      test_limits();
      g_gfx_ops->set_framebuffer(s_self, NULL);
      g_gfx_ops->framebuffer_delete(s_target);
      g_gfx_ops->texture_delete(s_target_color);
      g_gfx_ops->pipeline_delete(s_red);
      g_gfx_ops->shader_delete(s_vs);
      s_index = 0;
      memset(s_shown, 0, sizeof(s_shown));
      g_gfx_ops->device_delete(s_self);
   }
   dkDeviceDestroy(s_device);
   mock_print_counts();
   printf("renderer_test: %u failed\n", s_failed + mock_errors());
   return s_failed || mock_errors();
}
