/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vertex loaders of the layouts the game used, one for each, and the draws run through
 * them. All of it is the thread's that draws, but for what is marked as the preprocessing
 * one's. */

#ifndef VIDEOCOMMON_VERTEX_LOADER_MANAGER_H
#define VIDEOCOMMON_VERTEX_LOADER_MANAGER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/Inline.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/VertexLoader.h"

RETRO_BEGIN_DECLS

struct gfx_vertex_decl;
struct gfx_vertex_format;

/* A game starts */
void vlm_init(void);
/* The native vertex formats are the backend's, and go with its context; the loaders, the CPU's,
 * stay, and each is given a format again on its next draw. */
void vlm_clear_native_formats(void);
/* Every loader and format: the emulation is over. */
void vlm_clear(void);

void vlm_mark_all_dirty(void);

/* The backend's format for @decl, made the first time it is asked for and lent from then on;
 * NULL where it cannot be made */
struct gfx_vertex_format *vlm_get_or_create_matching_format(const struct gfx_vertex_decl *decl);
/* For the vertex ubershaders, which want every attribute: those not in @decl are made up, at
 * offset 0 */
struct gfx_vertex_format *vlm_get_uber_vertex_format(const struct gfx_vertex_decl *decl);
/* That of the vertices being gathered, NULL before any */
struct gfx_vertex_format *vlm_get_current_vertex_format(void);

/* Where each array starts, by CPArray. An address outside of memory leaves the one before. */
extern u8 *vlm_cached_arraybases[NUM_VERTEX_COMPONENT_ARRAYS];
void vlm_update_vertex_array_pointers(void);

/* What the last vertices had, the last one first. 4 floats each, as the loaders write that many. */

/* Position cache for zfreeze */
extern float vlm_position_cache[3][4];
extern u32 vlm_position_matrix_index_cache[3];
/* One game has lit text without normals, which takes those of the last object drawn.
 * See https://bugs.dolphin-emu.org/issues/13635 */
extern float vlm_normal_cache[4];
/* And some use emboss texgens with no tangents and binormals in the vertices. */
extern float vlm_tangent_cache[4];
extern float vlm_binormal_cache[4];

/* What the vertices being gathered have (VB_HAS_*) */
extern u32 vlm_current_components;

/* The VATs whose layout changed, a bit each, and whether an array moved */
extern u8 vlm_main_vat_dirty;
extern u8 vlm_preprocess_vat_dirty; /* the preprocessing thread's */
extern bool vlm_bases_dirty;
extern bool vlm_needs_cp_xf_consistency_check;

extern vertex_loader_t *vlm_main_loaders[CP_NUM_VAT_REG];
extern u32 vlm_preprocess_vertex_sizes[CP_NUM_VAT_REG]; /* the preprocessing thread's */

/* The loader for a VAT whose layout changed, NULL when out of memory */
vertex_loader_t *vlm_find_loader(u32 vtx_attr_group);
u32 vlm_find_preprocess_vertex_size(u32 vtx_attr_group);

/* The loader for vertices of a VAT, NULL when out of memory */
static DOLPHIN_FORCE_INLINE vertex_loader_t *vlm_refresh_loader(u32 vtx_attr_group)
{
   vertex_loader_t *const loader = (vlm_main_vat_dirty & COMMON_BIT(vtx_attr_group)) ?
         vlm_find_loader(vtx_attr_group) : vlm_main_loaders[vtx_attr_group];
   if (vlm_bases_dirty)
      vlm_update_vertex_array_pointers();
   return loader;
}

/* The preprocessing thread draws nothing: it only has to know where the vertices end. */
static DOLPHIN_FORCE_INLINE u32 vlm_preprocess_vertex_size(u32 vtx_attr_group)
{
   if (vlm_preprocess_vat_dirty & COMMON_BIT(vtx_attr_group))
      return vlm_find_preprocess_vertex_size(vtx_attr_group);
   return vlm_preprocess_vertex_sizes[vtx_attr_group];
}

/* Decodes the @count vertices at @src, of a VAT whose loader is @loader, into the vertex
 * manager's buffer, with the indices of their primitive (0 to 7, as in its opcode) */
void vlm_run_vertices(
      vertex_loader_t *loader, u32 vtx_attr_group, u32 primitive, u32 count, const u8 *src);

RETRO_END_DECLS

#endif
