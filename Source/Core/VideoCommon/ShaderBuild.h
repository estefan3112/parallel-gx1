/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_SHADER_BUILD_H
#define VIDEOCOMMON_SHADER_BUILD_H

#include <stdint.h>

#include <boolean.h>
#include <gfx/shaders/rslc.h>
#include <gfx/shaders/rslc_build.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whose resource layout a stage is built for. */
enum shader_build_api
{
   SHADER_BUILD_VULKAN = 0,
   SHADER_BUILD_D3D,
   SHADER_BUILD_OPENGL
};

/* What the backend's shaders can do: the OpenGL context's GLSL in layouts,
 * and the subgroup reduction the bounding box uses where there is one. */
#define SHADER_BUILD_GL_BINDINGS            1u   /* binding = on blocks, samplers, images */
#define SHADER_BUILD_GL_LOCATIONS           2u   /* location = on attributes and outputs */
#define SHADER_BUILD_SUBGROUP               4u   /* subgroupMin, subgroupMax, subgroupElect */
#define SHADER_BUILD_INVERTED_HELPER        8u   /* gl_HelperInvocation reads inverted */
#define SHADER_BUILD_SUBGROUP_BROKEN_DISCARD 16u /* subgroup operations break after discard */

/* A stage being built: the builder, the layout it binds its resources
 * by, and the scalar and vector types by base and width (index 1-4). */
struct shader_build
{
   struct rslc_builder    *b;
   const struct rslc_type *f[5];
   const struct rslc_type *i[5];
   const struct rslc_type *u[5];
   const struct rslc_type *bl;
   const struct rslc_type *v;
   unsigned                api;     /* enum shader_build_api */
   unsigned                flags;   /* SHADER_BUILD_* */
   bool                    compute;
};

/* Builds one stage into sb; false where something could not be built
 * (the builder holds the reason). Run again from the start when the
 * compile's memory had to grow. */
typedef bool (*shader_build_fn)(struct shader_build *sb, const void *arg);

void shader_build_init(struct shader_build *sb, struct rslc_builder *b, unsigned api,
      unsigned flags, bool compute);

/* fn's stage compiled for opts (dst, version, err) in this thread's
 * shader arena: built again from the start where the arena had to grow.
 * The result is released with shader_arena_blob_release(result->blob). */
bool shader_build_compile(shader_build_fn fn, const void *arg, enum rslc_stage stage,
      unsigned api, unsigned flags, struct rslc_opts *opts, struct rslc_result *result);

/* Resource layouts: what the shader headers' UBO_BINDING, SAMPLER_BINDING,
 * TEXEL_BUFFER_BINDING, SSBO_BINDING and IMAGE_BINDING said. */
/* A vertex attribute's, a fragment output's and a varying's location:
 * ATTRIBUTE_LOCATION, FRAGMENT_OUTPUT_LOCATION and VARYING_LOCATION. */
uint32_t sb_attribute_location(const struct shader_build *sb, unsigned x);
uint32_t sb_output_location(const struct shader_build *sb, unsigned x);
uint32_t sb_varying_location(const struct shader_build *sb, unsigned x);
void sb_ubo(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x);
void sb_sampler(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x);
void sb_ssbo(const struct shader_build *sb, struct rslc_b_quals *q, unsigned x);

/* Expressions, shorter. */
uint32_t sb_f(const struct shader_build *sb, double v);
uint32_t sb_i(const struct shader_build *sb, int32_t v);
uint32_t sb_u(const struct shader_build *sb, uint32_t v);
uint32_t sb_ref(const struct shader_build *sb, const struct rslc_var *v);
uint32_t sb_bi(const struct shader_build *sb, const char *name);
uint32_t sb_swz(const struct shader_build *sb, uint32_t e, const char *s);
uint32_t sb_mem(const struct shader_build *sb, uint32_t e, uint32_t field);
uint32_t sb_idx(const struct shader_build *sb, uint32_t e, uint32_t idx);
uint32_t sb_bin(const struct shader_build *sb, enum rslc_b_binop op, uint32_t l, uint32_t r);
uint32_t sb_un(const struct shader_build *sb, enum rslc_b_unop op, uint32_t e);
/* type(args...), name(args...): n arguments follow */
uint32_t sb_con(const struct shader_build *sb, const struct rslc_type *type, unsigned n, ...);
uint32_t sb_call(const struct shader_build *sb, const char *name, unsigned n, ...);
/* l = r;  l op= r; as a statement of the open block */
bool sb_set(const struct shader_build *sb, uint32_t l, uint32_t r);
bool sb_op_set(const struct shader_build *sb, enum rslc_b_binop op, uint32_t l, uint32_t r);
bool sb_do(const struct shader_build *sb, uint32_t e);

/* The coordinate an indirect texture is read at. `coord` is the stage's fixed-point one, a
 * 128th of a texel, `shift` what the stage's scale shifts it right by, `efb_scale` the
 * console's pixels per pixel drawn, all int2 or float2 variables read through .xy. A texture
 * of offsets drawn smaller than it is gives each of the console's pixels one texel, and the
 * picture is made of that: with more pixels drawn than the console has, each reads the
 * coordinate at the center of the console's pixel it is in. A texture drawn larger than it is,
 * and any drawn at the console's size, is read at `coord`; so is one `surface` says holds the
 * lie of a surface, a bool expression or 0 for none: its pattern is the model's, as fine as
 * the pixels drawn. `n` names the locals: 0 to 9. */
uint32_t sb_ind_coord(const struct shader_build *sb, const struct rslc_var *coord,
      const struct rslc_var *shift, const struct rslc_var *efb_scale, uint32_t surface,
      unsigned n);

RETRO_END_DECLS

#endif
