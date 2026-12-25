/* Copyright 2012 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* What the shader generators share: the settings shaders are generated for, and the pieces the
 * stages have in common. A generator is a function that builds its stage by calls (ShaderBuild.h),
 * from the few words that tell its shader from the others (its uid data). */
#ifndef VIDEOCOMMON_SHADER_GEN_COMMON_H
#define VIDEOCOMMON_SHADER_GEN_COMMON_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

/* Host config contains the settings which can influence generated shaders. */
typedef union ShaderHostConfig
{
   u32 bits;

   struct
   {
      u32 msaa : 1;
      u32 ssaa : 1;
      u32 stereo : 1;
      u32 wireframe : 1;
      u32 per_pixel_lighting : 1;
      u32 vertex_rounding : 1;
      u32 fast_depth_calc : 1;
      u32 bounding_box : 1;
      u32 backend_dual_source_blend : 1;
      u32 backend_geometry_shaders : 1;
      u32 backend_early_z : 1;
      u32 backend_bbox : 1;
      u32 backend_gs_instancing : 1;
      u32 backend_clip_control : 1;
      u32 backend_ssaa : 1;
      u32 backend_atomics : 1;
      u32 backend_depth_clamp : 1;
      u32 backend_reversed_depth_range : 1;
      u32 backend_bitfield : 1;
      u32 backend_dynamic_sampler_indexing : 1;
      u32 backend_shader_framebuffer_fetch : 1;
      u32 backend_logic_op : 1;
      u32 backend_palette_conversion : 1;
      u32 enable_validation_layer : 1;
      u32 manual_texture_sampling : 1;
      u32 manual_texture_sampling_custom_texture_sizes : 1;
      u32 backend_sampler_lod_bias : 1;
      u32 backend_dynamic_vertex_loader : 1;
      u32 backend_vs_point_line_expand : 1;
      u32 backend_gl_layer_in_fs : 1;
      /* more pixels drawn than the console has */
      u32 above_native : 1;
      /* drawn for the frontend's temporal upscaler: motion vectors beside the
       * colour (Upscaler.h) */
      u32 motion_vectors : 1;
   };
} ShaderHostConfig;

/* What the settings and the backend make it now */
ShaderHostConfig shader_host_config_current(void);

/* The file a kind of cache object (a vertex shader, a pipeline) is kept in, by the backend whose
 * they are, the game and the host config where asked: into out, of size bytes. */
void shader_cache_file_name(char *out, size_t size, api_type_t api_type, const char *type,
      bool include_game_id, bool include_host_config);

/* Asks whether to go on where cond does not hold, and stops the core when the answer is no */
#define SHADER_GEN_CHECK(cond)                                                                     \
   do                                                                                              \
   {                                                                                               \
      if (!(cond))                                                                                 \
         shader_gen_check_failed(#cond, __FILE__, __LINE__);                                       \
   } while (0)
void shader_gen_check_failed(const char *condition, const char *file, int line);

/* An expression made afresh each time: var, var[index_var] or var[index]. */
struct sb_place
{
   struct rslc_var *var;
   struct rslc_var *index_var;
   int index; /* -1 for none */
};
static INLINE struct sb_place sb_place_of(struct rslc_var *var)
{
   struct sb_place p;
   p.var = var;
   p.index_var = NULL;
   p.index = -1;
   return p;
}
static INLINE struct sb_place sb_place_at(struct rslc_var *var, int index)
{
   struct sb_place p = sb_place_of(var);
   p.index = index;
   return p;
}
static INLINE struct sb_place sb_place_by(struct rslc_var *var, struct rslc_var *index_var)
{
   struct sb_place p = sb_place_of(var);
   p.index_var = index_var;
   return p;
}
uint32_t sb_place_ref(const struct shader_build *sb, const struct sb_place *p);

/* VS_OUTPUT's members as they are laid out, each with quals (RSLC_B_*);
 * the index of each in it, -1 where absent. */
struct vs_output_layout
{
   const struct rslc_type *types[20];
   const char *names[20];
   unsigned quals[20];
   u32 n;
   u32 texgens;
   int pos, colors_0, colors_1, clipDist0, clipDist1, tex0, clipPos, Normal, WorldPos;
   /* with motion vectors: this frame's and the frame before's positions, in clip space with x
    * and y in pixels of the viewport (y down) */
   int mvCur, mvPrev;
};
void sb_vs_output_layout(const struct shader_build *sb, u32 texgens,
      const ShaderHostConfig *host_config, unsigned quals, struct vs_output_layout *layout);
/* The member quals the stage's varyings take: centroid or sample under MSAA.
 * We use the flag "centroid" to fix some MSAA rendering bugs. With MSAA, the
 * pixel shader will be executed for each pixel which has at least one passed sample.
 * So there may be rendered pixels where the center of the pixel isn't in the primitive.
 * As the pixel shader usually renders at the center of the pixel, this position may be
 * outside the primitive. This will lead to sampling outside the texture, sign changes, ...
 * As a workaround, we interpolate at the centroid of the coveraged pixel, which
 * is always inside the primitive.
 * Without MSAA, this flag is defined to have no effect. */
unsigned sb_interpolation_quals(bool msaa, bool ssaa);
/* a.member = b.member for each member of VS_OUTPUT */
void sb_assign_vs_output(const struct shader_build *sb, const struct vs_output_layout *layout,
      const struct sb_place *a, const struct sb_place *b, const ShaderHostConfig *host_config);
/* The motion vector block (MVBlock), the vertex stage's with motion vectors: mv_scale (xy: half
 * the viewport in pixels, y negated; zw: the jitter in clip space) and mv_prev, the frame before's
 * projection (rows 0-3), position matrix rows (4-6) and, with matrix indices, XF's 64 position
 * matrix rows (7-70): rows of them. Vulkan binding 4 of set 0, Direct3D register b5. mv[0] is
 * mv_scale, mv[1] mv_prev. */
#define MV_BLOCK_SHORT_ROWS 7
#define MV_BLOCK_ROWS (MV_BLOCK_SHORT_ROWS + 64)
void sb_motion_vector_block(const struct shader_build *sb, u32 rows, struct rslc_var **mv);
/* struct Light, the lights' uniforms */
const struct rslc_type *sb_light_struct(const struct shader_build *sb);
/* The GSBlock's members (cstereo, clinept, ctexoffset, vs_expand): their types and names at
 * types + n and names + n; returns n + 4 */
u32 sb_geometry_uniforms(
      const struct shader_build *sb, const struct rslc_type **types, const char **names, u32 n);
/* A line's float2 offset, declared and set; pos_a and pos_b are float4 positions made afresh
 * by the calls, sign a float (NULL for none) */
typedef uint32_t (*sb_expr_fn)(const struct shader_build *sb, const void *ctx);
struct rslc_var *sb_line_offset(const struct shader_build *sb, struct rslc_var *clinept,
      sb_expr_fn pos_a, const void *a_ctx, sb_expr_fn pos_b, const void *b_ctx,
      struct rslc_var *sign);
/* dolphin_isnan: the function Direct3D needs (NULL elsewhere), and a call of it */
struct rslc_func *sb_isnan_function(const struct shader_build *sb, api_type_t api_type);
uint32_t sb_isnan(const struct shader_build *sb, const struct rslc_func *isnan_fn, uint32_t e);

/* The vertex uniforms, in order */
enum shader_uniform
{
   SU_COMPONENTS,
   SU_DUALTEXINFO,
   SU_NUMCOLORCHANS,
   SU_MISSING_COLOR_HEX,
   SU_MISSING_COLOR_VALUE,
   SU_POSNORMALMATRIX,
   SU_PROJECTION,
   SU_MATERIALS,
   SU_LIGHTS,
   SU_TEXMATRICES,
   SU_TRANSFORMMATRICES,
   SU_NORMALMATRICES,
   SU_POSTTRANSFORMMATRICES,
   SU_PIXELCENTERCORRECTION,
   SU_VIEWPORT_SIZE,
   SU_PACK1,
   SU_CACHED_NORMAL,
   SU_CACHED_TANGENT,
   SU_CACHED_BINORMAL,
   SU_VERTEX_STRIDE,
   SU_OFFSET_RAWNORMAL,
   SU_OFFSET_RAWTANGENT,
   SU_OFFSET_RAWBINORMAL,
   SU_OFFSET_RAWPOS,
   SU_OFFSET_POSMTX,
   SU_OFFSET_RAWCOLOR0,
   SU_OFFSET_RAWCOLOR1,
   SU_OFFSET_RAWTEX,
   SU_COUNT
};
/* Their types and names at types + n and names + n, light the struct Light:
 * returns n + SU_COUNT */
u32 sb_vertex_uniforms(const struct shader_build *sb, const struct rslc_type *light,
      const struct rslc_type **types, const char **names, u32 n);

/* What the vertex stage's line and point expansion read and write: o a VS_OUTPUT laid out as
 * layout, the GSBlock's members by name. */
struct vs_expansion
{
   struct rslc_var *o;
   const struct vs_output_layout *layout;
   struct rslc_var *is_right;
   struct rslc_var *is_bottom;
   struct rslc_var *other_pos;
   struct rslc_var *projection;
   struct rslc_var *clinept;
   struct rslc_var *texoffset;
};
void sb_vs_line_expansion(const struct shader_build *sb, const struct vs_expansion *x);
void sb_vs_point_expansion(const struct shader_build *sb, const struct vs_expansion *x);

/* bitfieldExtract's own uint and int forms, where the backend lacks it: NULL where it
 * has it. */
struct sb_bitfield
{
   struct rslc_func *u;
   struct rslc_func *i;
};
void sb_bitfield_functions(
      const struct shader_build *sb, const ShaderHostConfig *host_config, struct sb_bitfield *bf);
/* bitfieldExtract(int(src) or uint(src), start, bits) */
uint32_t sb_bitfield_extract(const struct shader_build *sb, const struct sb_bitfield *bf,
      bool is_signed, uint32_t src, u32 start, u32 bits);

/* Constant variable names */
#define I_COLORS "color"
#define I_KCOLORS "k"
#define I_ALPHA "alphaRef"
#define I_TEXDIMS "texdim"
#define I_ZBIAS "czbias"
#define I_INDTEXSCALE "cindscale"
#define I_INDTEXMTX "cindmtx"
#define I_FOGCOLOR "cfogcolor"
#define I_FOGI "cfogi"
#define I_FOGF "cfogf"
#define I_FOGRANGE "cfogrange"
#define I_ZSLOPE "czslope"
#define I_EFBSCALE "cefbscale"

#define I_POSNORMALMATRIX "cpnmtx"
#define I_PROJECTION "cproj"
#define I_MATERIALS "cmtrl"
#define I_LIGHTS "clights"
#define I_TEXMATRICES "ctexmtx"
#define I_TRANSFORMMATRICES "ctrmtx"
#define I_NORMALMATRICES "cnmtx"
#define I_POSTTRANSFORMMATRICES "cpostmtx"
#define I_PIXELCENTERCORRECTION "cpixelcenter"
#define I_VIEWPORT_SIZE "cviewport"
#define I_CACHED_NORMAL "cnormal"
#define I_CACHED_TANGENT "ctangent"
#define I_CACHED_BINORMAL "cbinormal"

#define I_STEREOPARAMS "cstereo"
#define I_LINEPTPARAMS "clinept"
#define I_TEXOFFSET "ctexoffset"

RETRO_END_DECLS

#endif
