/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * maxwell_test - compares shaders the deko3d backend's compiler makes with
 * the same shaders as deko3d's own compiler, uam, makes them.
 *
 *   maxwell_test [-n runs] [-o directory] shader [reference.dksh] ...
 *
 * A shader is a SPIR-V stage (.spv), or GLSL (.vert, .frag) that rslc makes
 * into one. Each is compiled, its scheduling words are checked, and it is
 * run on a Maxwell interpreter (gm20b.c) with random uniforms, varyings or
 * attributes and textures. With a reference beside it, that is run on the
 * same input, and what both leave is compared: colours, depth, the pixels
 * discarded, positions, varyings and storage buffers. A shader named zero_*
 * checks itself, and leaves zeroes. maxwell_test.sh makes the references. -o
 * keeps the modules. Exits with 1 where one failed. C89.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/shaders/rslc.h>

#include "VideoBackends/Deko3D/MaxwellCompiler.h"
#include "gm20b.h"

#define CB_WORDS 4096
#define SSBO_WORDS 4096
#define SSBO_BASE 0x0000000512340000u

struct world
{
   uint32_t cb[18][CB_WORDS];
   uint32_t ssbo[2][SSBO_WORDS];
   uint32_t attr[GM_LANES][256];     /* by address / 4 */
   uint32_t out[GM_LANES][256];
   unsigned char out_set[GM_LANES][256];
   int fragment;
   uint32_t seed;
};

struct module
{
   unsigned char *data;
   size_t size;
   struct gm_shader *code;
   uint32_t sph[20];
   uint32_t gprs;
   int fragment;
};

static uint32_t rnd(uint32_t *s)
{
   *s = *s * 1664525u + 1013904223u;
   return (*s >> 11) ^ (*s << 7);
}

static uint32_t f2u(float f)
{
   uint32_t v;
   memcpy(&v, &f, 4);
   return v;
}

static float u2f(uint32_t v)
{
   float f;
   memcpy(&f, &v, 4);
   return f;
}

static uint32_t get32(const unsigned char *p)
{
   return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t w_attr(void *ud, unsigned lane, uint32_t addr, unsigned mode)
{
   struct world *w = (struct world*)ud;
   uint32_t v      = w->attr[lane][(addr / 4) & 255];
   /* what is interpolated is over w */
   if (mode == 1)
      return f2u(u2f(v) * u2f(w->attr[lane][0x7C / 4]));
   if (mode == 2)
      return w->attr[0][(addr / 4) & 255];
   return v;
}

static void w_out(void *ud, unsigned lane, uint32_t addr, uint32_t value)
{
   struct world *w = (struct world*)ud;
   w->out[lane][(addr / 4) & 255]     = value;
   w->out_set[lane][(addr / 4) & 255] = 1;
}

static uint32_t mix(uint32_t h, uint32_t v)
{
   h ^= v;
   h *= 0x01000193u;
   return h ^ (h >> 13);
}

/* A texture is noise by its handle, level and texel, a little smooth */
static void w_tex(void *ud, struct gm_tex *t)
{
   unsigned l, k;
   float du = 0, dv = 0;
   (void)ud;
   if (t->kind == GM_TEX_SAMPLE && t->lod_mode <= GM_LOD_BIAS && t->mask == 15)
   {
      du = (float)fabs(u2f(t->coord[1][0]) - u2f(t->coord[0][0]));
      dv = (float)fabs(u2f(t->coord[2][1]) - u2f(t->coord[0][1]));
   }
   for (l = 0; l < GM_LANES; l++)
   {
      uint32_t h = mix(0x811C9DC5u, t->handle[l]);
      int x, y;
      if (t->kind == GM_TEX_SIZE)
      {
         t->out[l][0] = 64u >> (t->lod[l] & 7);
         t->out[l][1] = 32u >> (t->lod[l] & 7);
         t->out[l][2] = 1;
         t->out[l][3] = 4;
         continue;
      }
      if (t->array)
         h = mix(h, t->layer[l]);
      if (t->kind == GM_TEX_FETCH)
      {
         x = (int)t->coord[l][0];
         y = t->dims == 2 ? (int)t->coord[l][1] : 0;
         h = mix(h, t->lod_mode == GM_LOD_GIVEN ? t->lod[l] : 0);
      }
      else
      {
         x = (int)floor(u2f(t->coord[l][0]) * 64.0f);
         y = (int)floor(u2f(t->coord[l][1]) * 64.0f);
         if (t->lod_mode == GM_LOD_AUTO || t->lod_mode == GM_LOD_BIAS)
            h = mix(h, (uint32_t)floor((du + dv) * 0.5f +
                  (t->lod_mode == GM_LOD_BIAS ? u2f(t->lod[l]) : 0.0f)));
         else if (t->lod_mode == GM_LOD_GIVEN)
            h = mix(h, (uint32_t)(int)floor(u2f(t->lod[l])));
      }
      h = mix(h, (uint32_t)(x + t->offset[l][0]));
      h = mix(h, (uint32_t)(y + t->offset[l][1]));
      for (k = 0; k < 4; k++)
      {
         h = mix(h, k);
         t->out[l][k] = f2u((float)(h & 255) / 255.0f);
      }
   }
}

static uint8_t *w_mem(void *ud, uint64_t addr, uint32_t size)
{
   /* offsets are random too: any address is in one buffer or the other */
   struct world *w   = (struct world*)ud;
   const uint32_t at = (uint32_t)addr & (SSBO_WORDS * 4 - 1);
   if ((addr & 3) || at + size > SSBO_WORDS * 4)
      return NULL;
   return (uint8_t*)w->ssbo[((addr - SSBO_BASE) >> 20) & 1] + at;
}

/* Uniforms of every kind: small integers, floats, bit fields */
static uint32_t any_value(uint32_t *s, unsigned n)
{
   const uint32_t v = rnd(s);
   switch ((v >> 28) + n % 3)
   {
      case 0: case 1: case 2:    return 0;
      case 3: case 4: case 5:    return v & 0xFF;
      case 6: case 7: case 8:    return v & 0x3FF;
      case 9: case 10:           return v & 0xFFFFFF;
      case 11: case 12: case 13: return f2u((float)((int)(v & 0xFFF) - 1024) / 256.0f);
      default:                   return v & 0xF;
   }
}

static void make_world(struct world *w, uint32_t seed, int fragment)
{
   unsigned i, k, l;
   uint32_t s = seed * 2654435761u + 7u;
   memset(w, 0, sizeof(*w));
   w->fragment = fragment;
   for (i = 2; i < 18; i++)
      for (k = 0; k < CB_WORDS; k++)
         w->cb[i][k] = any_value(&s, k / 4);
   for (i = 0; i < 2; i++)
      for (k = 0; k < SSBO_WORDS; k++)
         w->ssbo[i][k] = any_value(&s, k);
   /* the driver's: handles and storage buffers for both stages */
   for (i = 0; i < 2; i++)
   {
      const unsigned at = (i ? 0x690u : 0x010u) / 4;
      for (k = 0; k < 40; k++)
         w->cb[0][at + k] = 1000 + k;
      for (k = 0; k < 16; k++)
      {
         w->cb[0][at + 40 + k * 4]     = (uint32_t)((uint64_t)SSBO_BASE + (k & 1) * 0x100000u);
         w->cb[0][at + 40 + k * 4 + 1] = (uint32_t)((uint64_t)SSBO_BASE >> 32);
         w->cb[0][at + 40 + k * 4 + 2] = SSBO_WORDS * 4;
      }
   }
   for (k = 0x20; k < 0xA0; k++)
   {
      /* varyings run evenly over the quad; attributes are anything */
      const float at = (float)((int)(rnd(&s) & 0xFFF) - 512) / 1024.0f;
      const float dx = (float)((int)(rnd(&s) & 0xFF) - 128) / 4096.0f;
      const float dy = (float)((int)(rnd(&s) & 0xFF) - 128) / 4096.0f;
      for (l = 0; l < GM_LANES; l++)
         w->attr[l][k] = fragment ? f2u(at + (l & 1) * dx + (l >> 1) * dy) :
               (rnd(&s) & 3) ? f2u((float)((int)(rnd(&s) & 0xFFF) - 2048) / 128.0f) :
               rnd(&s) & 0x3F;
   }
   i = rnd(&s);
   for (l = 0; l < GM_LANES; l++)
   {
      w->attr[l][0x70 / 4]  = f2u((float)((i & 0x1FF) * 2 + (l & 1)) + 0.5f);
      w->attr[l][0x74 / 4]  = f2u((float)(((i >> 9) & 0xFF) * 2 + (l >> 1)) + 0.5f);
      w->attr[l][0x78 / 4]  = f2u((float)((i >> 17) & 0xFFF) / 4096.0f);
      w->attr[l][0x7C / 4]  = f2u(1.0f / (1.0f + (float)(i >> 29) + (float)l / 16.0f));
      w->attr[l][0x2FC / 4] = (rnd(&s) & 0x3F);
      w->attr[l][0x2F8 / 4] = 0;
   }
}

static int load_module(struct module *m, unsigned char *data, size_t size, char *err)
{
   uint32_t control, entry, i;
   memset(m, 0, sizeof(*m));
   if (size < 0x180 || get32(data) != 0x48534B44u)
   {
      sprintf(err, "not a DKSH");
      return -1;
   }
   control     = get32(data + 8);
   entry       = get32(data + 28);
   m->fragment = get32(data + 24) == 1;
   m->gprs     = get32(data + 32);
   m->data     = data;
   m->size     = size;
   if (control + get32(data + 12) != size || (control & 255) || (size & 255))
   {
      sprintf(err, "sections that do not add up");
      return -1;
   }
   for (i = 0; i < 20; i++)
      m->sph[i] = get32(data + control + entry + 4 * i);
   m->code = gm_load(data + control + entry + 80, size - control - entry - 80, err, 256);
   return m->code ? 0 : -1;
}

/* What the header says against what the code does: outputs and inputs it
 * leaves out would be dropped by the GPU, and registers past its count fault */
static int check_header(const struct module *m, char *err)
{
   uint32_t i;
   for (i = 0; i < m->code->n; i++)
   {
      const struct gm_ins *x = &m->code->ins[i];
      const uint32_t hi      = (uint32_t)(x->w >> 32);
      unsigned k;
      for (k = 0; x->reads[k] >= 0; k++)
         if ((uint32_t)x->reads[k] >= m->gprs)
            goto regs;
      for (k = 0; x->writes[k] >= 0; k++)
         if ((uint32_t)x->writes[k] >= m->gprs)
            goto regs;
      if ((hi & 0xFFF80000u) == 0xEFF00000u && !m->fragment)
      {
         const uint32_t at = (uint32_t)(x->w >> 20) & 0x3FF;
         const uint32_t c  = (at - 0x80) / 4;
         int ok;
         if (at < 0x80)
            ok = (m->sph[12] >> 16 | m->sph[13] << 16) >> (24 + (at - 0x60) / 4) & 1;
         else if (at < 0x280)
            ok = (((const unsigned char*)m->sph)[54 + c / 8] >> (c & 7)) & 1;
         else
            ok = (m->sph[18] >> ((at - 0x2C0) / 4)) & 1;
         if (!ok)
         {
            sprintf(err, "output %x is not in the header", (unsigned)at);
            return -1;
         }
      }
      if ((hi & 0xFFF80000u) == 0xEFD80000u && !m->fragment)
      {
         const uint32_t at = (uint32_t)(x->w >> 20) & 0x3FF;
         const uint32_t c  = (at - 0x80) / 4;
         const int ok = at < 0x280 ? (((const unsigned char*)m->sph)[24 + c / 8] >> (c & 7)) & 1 :
               (((const unsigned char*)m->sph)[42 + (at >= 0x2E0)] >> (((at - 0x2C0) / 4) & 7)) & 1;
         if (!ok)
         {
            sprintf(err, "input %x is not in the header", (unsigned)at);
            return -1;
         }
      }
      if ((hi & 0xFF000000u) == 0xE0000000u)
      {
         const uint32_t at = (uint32_t)(x->w >> 28) & 0x3FF;
         const uint32_t c  = (at - 0x80) / 4;
         const uint32_t im = hi >> 22 & 3;
         const int ok = at < 0x80 ? (m->sph[5] >> (24 + (at - 0x60) / 4)) & 1 :
               ((((const unsigned char*)m->sph)[24 + c / 4] >> (2 * (c & 3))) & 3) ==
               (im == 2 ? 1u : im == 1 ? 2u : 3u);
         if (!ok)
         {
            sprintf(err, "varying %x is not in the header as it is read", (unsigned)at);
            return -1;
         }
      }
   }
   return 0;
regs:
   sprintf(err, "instruction %u is past the %u registers", (unsigned)i, (unsigned)m->gprs);
   return -1;
}

static int run(const struct module *m, struct world *w, struct gm_quad *q, char *err)
{
   struct gm_env env;
   unsigned i;
   memset(&env, 0, sizeof(env));
   memset(q, 0, sizeof(*q));
   env.ud   = w;
   env.attr = w_attr;
   env.out  = w_out;
   env.tex  = w_tex;
   env.mem  = w_mem;
   for (i = 0; i < 18; i++)
   {
      env.cb[i]      = (const uint8_t*)w->cb[i];
      env.cb_size[i] = CB_WORDS * 4;
   }
   /* the reference's own constants */
   if (get32(m->data + 40))
   {
      env.cb[1]      = m->data + get32(m->data + 8) + get32(m->data + 36);
      env.cb_size[1] = get32(m->data + 40);
   }
   return gm_run(m->code, &env, q, 15, err, 256);
}

/* Near enough: the two do not multiply and add in the same order */
static int near_value(uint32_t a, uint32_t b)
{
   const float x = u2f(a);
   const float y = u2f(b);
   float big;
   if (a == b || (x != x && y != y))
      return 1;
   big = (float)(fabs(x) > fabs(y) ? fabs(x) : fabs(y));
   return fabs(x - y) <= big * 4e-4f + 2e-4f;
}

static int compare(const struct module *a, const struct module *b, const struct gm_quad *qa,
      const struct gm_quad *qb, const struct world *wa, const struct world *wb, char *err)
{
   unsigned l, k;
   if (a->fragment)
   {
      const uint32_t targets = a->sph[18] & b->sph[18];
      const int depth        = (int)((a->sph[19] >> 1) & 1);
      if (a->sph[19] != b->sph[19] || (qa->killed & 15) != (qb->killed & 15))
      {
         sprintf(err, "depth or discard: %x %x, %x %x", (unsigned)a->sph[19],
               (unsigned)b->sph[19], qa->killed, qb->killed);
         return -1;
      }
      for (l = 0; l < GM_LANES; l++)
      {
         if ((qa->killed >> l) & 1)
            continue;
         for (k = 0; k < 8; k++)
            if (((targets >> k) & 1) && !near_value(qa->r[l][k], qb->r[l][k]))
            {
               sprintf(err, "pixel %u colour %u: %g %g", l, k, u2f(qa->r[l][k]),
                     u2f(qb->r[l][k]));
               return -1;
            }
         if (depth)
         {
            unsigned ka = 0, kb = 0;
            for (k = 0; k < 32; k++)
            {
               ka += (a->sph[18] >> k) & 1;
               kb += (b->sph[18] >> k) & 1;
            }
            if (!near_value(qa->r[l][ka + 1], qb->r[l][kb + 1]))
            {
               sprintf(err, "pixel %u depth: %g %g", l, u2f(qa->r[l][ka + 1]),
                     u2f(qb->r[l][kb + 1]));
               return -1;
            }
         }
      }
   }
   else
      for (l = 0; l < GM_LANES; l++)
         for (k = 0; k < 256; k++)
            if (wa->out_set[l][k] && wb->out_set[l][k] &&
                  !near_value(wa->out[l][k], wb->out[l][k]))
            {
               sprintf(err, "vertex %u output %x: %g %g", l, k * 4, u2f(wa->out[l][k]),
                     u2f(wb->out[l][k]));
               return -1;
            }
   if (memcmp(wa->ssbo, wb->ssbo, sizeof(wa->ssbo)))
   {
      sprintf(err, "storage buffers");
      return -1;
   }
   return 0;
}

static unsigned char *slurp(const char *path, size_t *size)
{
   FILE *f = fopen(path, "rb");
   unsigned char *p;
   long n;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   p = (unsigned char*)malloc((size_t)n + 1);
   *size = fread(p, 1, (size_t)n, f);
   fclose(f);
   return p;
}

static int ends_with(const char *s, const char *end)
{
   const size_t n = strlen(s);
   const size_t m = strlen(end);
   return n >= m && !strcmp(s + n - m, end);
}

/* GLSL in place of the SPIR-V it makes */
static int from_glsl(unsigned char **text, size_t *size, int vertex, char *err)
{
   struct rslc_opts opts;
   struct rslc_result result;
   unsigned char *words;
   memset(&opts, 0, sizeof(opts));
   opts.dst     = RSLC_DST_SPIRV;
   opts.err     = err;
   opts.err_cap = 256;
   if (!rslc_compile((const char*)*text, *size, vertex ? RSLC_STAGE_VERTEX : RSLC_STAGE_FRAGMENT,
         &opts, &result))
      return -1;
   *size = result.spirv_len * 4;
   words = (unsigned char*)malloc(*size);
   memcpy(words, result.spirv, *size);
   rslc_result_free(&result, &opts);
   free(*text);
   *text = words;
   return 0;
}

static void keep(const char *dir, const char *name, const struct mxw_module *m)
{
   char path[512];
   const char *base = strrchr(name, '/');
   FILE *f;
   sprintf(path, "%.200s/%.200s.dksh", dir, base ? base + 1 : name);
   f = fopen(path, "wb");
   if (!f)
      return;
   fwrite(m->data, 1, m->size, f);
   fclose(f);
}

int main(int argc, char **argv)
{
   static struct world wa, wb;
   static struct gm_quad qa, qb;
   size_t room = MXW_WORK_SIZE;
   void *work  = malloc(room);
   const char *out = NULL;
   unsigned runs = 50;
   unsigned refs = 0;
   unsigned tested = 0;
   int failed  = 0;
   int i       = 1;

   for (; i + 1 < argc && argv[i][0] == '-'; i += 2)
   {
      if (argv[i][1] == 'n')
         runs = (unsigned)atoi(argv[i + 1]);
      else if (argv[i][1] == 'o')
         out = argv[i + 1];
   }
   for (; i < argc; i++)
   {
      const char *name = argv[i];
      struct module a, b;
      struct mxw_module m;
      enum mxw_status st;
      char err[256];
      size_t size = 0, rsize = 0;
      unsigned char *spv = slurp(name, &size);
      unsigned char *ref = NULL;
      const int zero = strstr(name, "/zero_") != NULL;
      unsigned n;
      unsigned long long sa = 0, sb = 0;

      err[0] = '\0';
      a.code = b.code = NULL;
      tested++;
      if (!spv)
      {
         printf("%s: cannot be read\n", name);
         failed++;
         continue;
      }
      if ((ends_with(name, ".vert") || ends_with(name, ".frag")) &&
            from_glsl(&spv, &size, ends_with(name, ".vert"), err))
         goto bad;
      while ((st = mxw_compile((const uint32_t*)(void*)spv, size / 4, work, room, &m, err,
            sizeof(err))) == MXW_NO_ROOM)
      {
         room *= 2;
         free(work);
         work  = malloc(room);
      }
      if (st == MXW_OK && out)
         keep(out, name, &m);
      if (st != MXW_OK || load_module(&a, m.data, m.size, err) || check_header(&a, err))
         goto bad;
      if (gm_check_sched(a.code, err, sizeof(err)))
         goto bad;
      if (i + 1 < argc && ends_with(argv[i + 1], ".dksh"))
      {
         ref = slurp(argv[++i], &rsize);
         if (!ref || load_module(&b, ref, rsize, err) || check_header(&b, err))
            goto bad;
         refs++;
      }
      for (n = 0; n < runs; n++)
      {
         make_world(&wa, n + 1, a.fragment);
         if (ref)
            memcpy(&wb, &wa, sizeof(wb));
         if (run(&a, &wa, &qa, err))
            goto bad;
         sa += qa.steps;
         if (zero && ((qa.r[n & 3][0] | qa.r[n & 3][1] | qa.r[n & 3][2] | qa.r[n & 3][3])
                  & 0x7FFFFFFFu))
         {
            sprintf(err, "run %u: %g %g %g %g", n, u2f(qa.r[n & 3][0]), u2f(qa.r[n & 3][1]),
                  u2f(qa.r[n & 3][2]), u2f(qa.r[n & 3][3]));
            goto bad;
         }
         if (!ref)
            continue;
         if (run(&b, &wb, &qb, err))
            goto bad;
         sb += qb.steps;
         if (compare(&a, &b, &qa, &qb, &wa, &wb, err))
         {
            char why[256];
            memcpy(why, err, sizeof(why));
            sprintf(err, "run %u: %.200s", n, why);
            goto bad;
         }
      }
      printf("%s: ok, %u instructions (%u) %u registers (%u) %llu steps a run (%llu)\n", name,
            (unsigned)m.num_ins, ref ? (unsigned)b.code->n : 0, (unsigned)m.num_gprs,
            ref ? (unsigned)b.gprs : 0, sa / runs, sb / runs);
      goto next;
bad:
      printf("%s: FAILED: %s\n", name, err);
      failed++;
next:
      gm_free(a.code);
      if (ref)
         gm_free(b.code);
      free(ref);
      free(spv);
   }
   printf("%u shaders, %u with a reference, %d failed\n", tested, refs, failed);
   free(work);
   return failed != 0;
}
