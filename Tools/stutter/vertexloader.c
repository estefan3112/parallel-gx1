/* vertexloader: decodes made-up vertices of made-up layouts by the generated
 * vertex loader and by the one of C functions.
 *
 *    vertexloader [layouts] [seed]
 *
 * It checks that
 *  - both keep the same vertices and write the same native ones, to the bit;
 *  - both leave the same positions, matrix indexes and vectors for what comes
 *    after a draw;
 *  - both read as many bytes a vertex as its layout is said to have, and lay
 *    the native vertices out the same;
 *  - neither writes more than 4 bytes past the last vertex, or before the first;
 *  - a loader is smaller than the room that is kept for it, and those made
 *    before still decode the same once many more are made.
 * On x86-64 it does so for CPUs with and without SSSE3, BMI1 and BMI2.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows, for x86-64 and ARM64. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/JitRegister.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/VertexLoader.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VideoConfigC.h"

#define MAX_COUNT  40
#define MAX_NATIVE 156
#define GUARD      64
#define ARRAY_SIZE_BYTES (65536 * 4 + 256)
#define KEPT       64
/* The code of a loader that is deleted stays until all goes, so it all goes now and then. */
#define ROUND      2000

/* ---- What the loaders use of the rest */

video_config_t g_ActiveConfig;
CPUInfo cpu_info;
CPState g_main_cp_state;
u8 *vlm_cached_arraybases[NUM_VERTEX_COMPONENT_ARRAYS];
u32 vlm_position_matrix_index_cache[3];
float vlm_position_cache[3][4] __attribute__((aligned(16)));
float vlm_normal_cache[4] __attribute__((aligned(16)));
float vlm_tangent_cache[4] __attribute__((aligned(16)));
float vlm_binormal_cache[4] __attribute__((aligned(16)));

static int s_failures;

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   va_list args;
   (void)yes_no;
   (void)style;
   (void)log_type;
   printf("vertexloader: %s:%d: ", file, line);
   va_start(args, format);
   vprintf(format, args);
   va_end(args);
   printf("\n");
   s_failures++;
   return true;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   printf("vertexloader: %s:%d: %s\n", file, line, format);
}

/* the size of the largest loader's code */
static size_t s_code_size;
void common_jit_register(const void *start, const void *end, const char *format, ...)
{
   const size_t size = (size_t)((const u8*)end - (const u8*)start);
   (void)format;
   if (size > s_code_size)
      s_code_size = size;
}

/* ---- */

static u32 s_random = 1;
static u8 *s_arrays[NUM_VERTEX_COMPONENT_ARRAYS];

typedef struct result
{
   u8 out[GUARD + MAX_COUNT * MAX_NATIVE + GUARD];
   u32 matrix[3];
   float position[3][4];
   float normal[4];
   float tangent[4];
   float binormal[4];
   int kept;
} result_t;

static u32 rnd(void)
{
   s_random ^= s_random << 13;
   s_random ^= s_random >> 17;
   s_random ^= s_random << 5;
   return s_random;
}

static u32 below(u32 n)
{
   return (rnd() >> 7) % n;
}

static void make_layout(TVtxDesc *desc, VAT *vat)
{
   desc->low.Hex  = rnd() & 0x1FFFF;
   desc->high.Hex = rnd() & 0xFFFF;
   vat->g0.Hex    = rnd();
   vat->g1.Hex    = rnd();
   vat->g2.Hex    = rnd();
   /* fewer things in most, to have each beside every other */
   if (below(2))
      desc->low.Hex &= ~(rnd() & 0x1FE);
   if (below(2))
      desc->high.Hex &= rnd() | (rnd() << 1);
   if (below(4))
      vat->g0.ByteDequant = 1;
   if (below(8) && !vtx_desc_color(*desc, 0) && vat->g0.Color0Comp > COLOR_FORMAT_RGBA8888)
      vat->g0.Color0Comp = COLOR_FORMAT_RGB565;
   /* the hardware always has a position; without one it is what comes next */
   if (below(16) && desc->low.Position == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      desc->low.Position = 1 + below(3);
}

static void run(vertex_loader_t *loader, const u8 *src, int count, result_t *result)
{
   memset(result->out, 0xA5, sizeof(result->out));
   memset(vlm_position_matrix_index_cache, 0x11, sizeof(vlm_position_matrix_index_cache));
   memset(vlm_position_cache, 0x22, sizeof(vlm_position_cache));
   memset(vlm_normal_cache, 0x33, sizeof(vlm_normal_cache));
   memset(vlm_tangent_cache, 0x44, sizeof(vlm_tangent_cache));
   memset(vlm_binormal_cache, 0x55, sizeof(vlm_binormal_cache));
   result->kept = vertex_loader_run(loader, src, result->out + GUARD, count);
   memcpy(result->matrix, vlm_position_matrix_index_cache, sizeof(result->matrix));
   memcpy(result->position, vlm_position_cache, sizeof(result->position));
   memcpy(result->normal, vlm_normal_cache, sizeof(result->normal));
   memcpy(result->tangent, vlm_tangent_cache, sizeof(result->tangent));
   memcpy(result->binormal, vlm_binormal_cache, sizeof(result->binormal));
}

static void fail(const vertex_loader_t *loader, int count, const char *what)
{
   if (s_failures++ < 20)
      printf("vertexloader: %s: VCD %08x %08x VAT %08x %08x %08x, %d vertices, SSSE3 %d BMI %d\n",
            what, (unsigned)loader->vtx_desc.low.Hex, (unsigned)loader->vtx_desc.high.Hex,
            (unsigned)loader->vtx_attr.g0.Hex, (unsigned)loader->vtx_attr.g1.Hex,
            (unsigned)loader->vtx_attr.g2.Hex, count,
#ifdef _M_X86_64
            cpu_info.bSSSE3, cpu_info.bBMI2FastParallelBitOps
#else
            0, 0
#endif
      );
}

static bool same_attribute(const struct gfx_attribute *a, const struct gfx_attribute *b)
{
   if (!a->enable || !b->enable)
      return a->enable == b->enable;
   return a->type == b->type && a->components == b->components && a->offset == b->offset &&
          a->integer == b->integer;
}

static bool same_decl(const struct gfx_vertex_decl *a, const struct gfx_vertex_decl *b)
{
   bool same = a->stride == b->stride && same_attribute(&a->position, &b->position) &&
               same_attribute(&a->posmtx, &b->posmtx);
   u32 i;
   for (i = 0; i < 3; i++)
      same = same && same_attribute(&a->normals[i], &b->normals[i]);
   for (i = 0; i < 2; i++)
      same = same && same_attribute(&a->colors[i], &b->colors[i]);
   for (i = 0; i < 8; i++)
      same = same && same_attribute(&a->texcoords[i], &b->texcoords[i]);
   return same;
}

/* The bytes at the ends that nothing may be written to */
static bool guarded(const result_t *result, int stride)
{
   const size_t end = GUARD + (size_t)(result->kept * stride);
   size_t i;
   for (i = 0; i < GUARD; i++)
   {
      if (result->out[i] != 0xA5)
         return false;
   }
   /* a vertex left out may be partly there still, and so are its first bytes */
   for (i = end + (size_t)stride + 4; i < sizeof(result->out); i++)
   {
      if (result->out[i] != 0xA5)
         return false;
   }
   return true;
}

static void compare(vertex_loader_t *a, vertex_loader_t *b, const u8 *src, int count)
{
   static result_t ra;
   static result_t rb;
   const struct gfx_vertex_decl *const decl = &a->native_vtx_decl;
   const u32 components = (u32)decl->position.components * sizeof(float);
   int i;

   run(a, src, count, &ra);
   run(b, src, count, &rb);

   if (ra.kept != rb.kept)
      fail(a, count, "another number of vertices is kept");
   else if (memcmp(ra.out + GUARD, rb.out + GUARD, (size_t)(ra.kept * decl->stride)))
      fail(a, count, "the vertices differ");
   if (memcmp(ra.matrix, rb.matrix, sizeof(ra.matrix)))
      fail(a, count, "the matrix indexes kept differ");
   for (i = 0; i < 3; i++)
   {
      if (memcmp(ra.position[i], rb.position[i], components))
      {
         fail(a, count, "the positions kept differ");
         break;
      }
   }
   /* the fourth value of each is any */
   if (memcmp(ra.normal, rb.normal, 3 * sizeof(float)))
      fail(a, count, "the normal kept differs");
   if (memcmp(ra.tangent, rb.tangent, 3 * sizeof(float)))
      fail(a, count, "the tangent kept differs");
   if (memcmp(ra.binormal, rb.binormal, 3 * sizeof(float)))
      fail(a, count, "the binormal kept differs");
   if (!guarded(&ra, decl->stride) || !guarded(&rb, decl->stride))
      fail(a, count, "something is written outside of the vertices");
}

/* Bytes a vertex the loader's functions read: the generated code compares with it by its output,
 * as each vertex starts where the last one ended. */
static bool reads_its_size(vertex_loader_t *soft, const u8 *src)
{
   static u8 out[MAX_NATIVE + 16];
   vertex_loader_run(soft, src, out, 1);
   return (u32)(soft->soft.src - src) == soft->vertex_size;
}

static vertex_loader_t *make_loader(TVtxDesc desc, const VAT *vat, vertex_loader_type_t type)
{
   vertex_loader_t *loader;
   g_ActiveConfig.vertex_loader_type = type;
   loader = vertex_loader_new(desc, vat);
   if (!loader || (type == VERTEX_LOADER_NATIVE && !loader->code))
   {
      printf("vertexloader: no memory\n");
      exit(1);
   }
   return loader;
}

int main(int argc, char **argv)
{
   const int layouts = argc > 1 ? atoi(argv[1]) : 20000;
   static u8 src[MAX_COUNT * 256 + 64];
   vertex_loader_t *kept[KEPT];
   vertex_loader_t *kept_soft[KEPT];
   u32 i;
   int n;

   setvbuf(stdout, NULL, _IONBF, 0);
   if (argc > 2)
      s_random = (u32)strtoul(argv[2], NULL, 0) * 2654435761u | 1;

   for (i = 0; i < NUM_VERTEX_COMPONENT_ARRAYS; i++)
   {
      u32 j;
      s_arrays[i] = (u8*)malloc(ARRAY_SIZE_BYTES);
      if (!s_arrays[i])
         return 1;
      for (j = 0; j < ARRAY_SIZE_BYTES; j++)
         s_arrays[i][j] = (u8)(rnd() >> 9);
      /* a load may start one byte before */
      vlm_cached_arraybases[i] = s_arrays[i] + 16;
   }

   for (n = 0; n < layouts; n++)
   {
      const int in_round = n % ROUND;
      vertex_loader_t *code;
      vertex_loader_t *soft;
      TVtxDesc desc;
      VAT vat;
      int count;

      if (!in_round)
         vertex_loader_pools_init();

#ifdef _M_X86_64
      cpu_info.bSSSE3                  = __builtin_cpu_supports("ssse3") && below(3);
      cpu_info.bBMI1                   = __builtin_cpu_supports("bmi") && below(4);
      cpu_info.bBMI2FastParallelBitOps = __builtin_cpu_supports("bmi2") && below(2);
      cpu_info.bBMI2                   = cpu_info.bBMI2FastParallelBitOps;
#endif
      make_layout(&desc, &vat);
      for (i = 0; i < NUM_VERTEX_COMPONENT_ARRAYS; i++)
         g_main_cp_state.array_strides[i] = below(5);
      for (i = 0; i < sizeof(src); i++)
         src[i] = (u8)(rnd() >> 9);

      code = make_loader(desc, &vat, VERTEX_LOADER_NATIVE);
      soft = make_loader(desc, &vat, VERTEX_LOADER_SOFTWARE);

      if (!same_decl(&code->native_vtx_decl, &soft->native_vtx_decl))
         fail(code, 0, "the native vertices are laid out differently");
      if (!reads_its_size(soft, src + 16))
         fail(code, 1, "the vertex is not of the size said");

      count = 1 + (int)below(below(2) ? 5 : MAX_COUNT);
      /* some indexes that leave the vertex out: any byte may be one */
      if (vertex_component_is_indexed(desc.low.Position) && soft->vertex_size)
      {
         u32 at = (desc.low.PosMatIdx ? 1 : 0);
         for (i = 0; i < 8; i++)
            at += vtx_desc_tex_matrix_index(desc, i);
         for (i = 0; i < (u32)count; i++)
         {
            if (!below(4))
               memset(src + 16 + i * soft->vertex_size + at, 0xFF, 2);
         }
      }
      compare(code, soft, src + 16, count);

      if (in_round < KEPT)
      {
         kept[in_round]      = code;
         kept_soft[in_round] = soft;
      }
      else
      {
         compare(kept[n % KEPT], kept_soft[n % KEPT], src + 16, count);
         vertex_loader_delete(code);
         vertex_loader_delete(soft);
      }

      if (in_round == ROUND - 1 || n == layouts - 1)
      {
         for (i = 0; i < KEPT && (int)i <= in_round; i++)
         {
            vertex_loader_delete(kept[i]);
            vertex_loader_delete(kept_soft[i]);
         }
         vertex_loader_pools_free();
      }
   }

   for (i = 0; i < NUM_VERTEX_COMPONENT_ARRAYS; i++)
      free(s_arrays[i]);

   if (s_code_size > 4096)
   {
      printf("vertexloader: a loader's code is of %u bytes\n", (unsigned)s_code_size);
      s_failures++;
   }
   printf("%d layouts, the largest code %u bytes, %d failures\n", layouts, (unsigned)s_code_size,
         s_failures);
   return s_failures != 0;
}
