/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A vertex loader decodes the vertices of a draw, laid out as one VCD and VAT say, to the
 * native ones a backend reads. It is code made for the layout (VertexLoaderX64.c,
 * VertexLoaderARM64.c), or a list of C functions, one a component (VertexLoaderSoft.c). */

#ifndef VIDEOCOMMON_VERTEX_LOADER_H
#define VIDEOCOMMON_VERTEX_LOADER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

typedef struct vertex_loader vertex_loader_t;

/* Decodes one component of a vertex, from soft.src to soft.dst */
typedef void (*vertex_loader_stage_t)(vertex_loader_t *loader);

/* 1 position matrix + 8 texture matrices + 1 position + 1 normal, or normal, tangent and
 * binormal + 2 colors + 8 texture coordinates or steps past one + 8 texture matrices written
 * behind their coordinates + 1 skip */
#define VERTEX_LOADER_MAX_STAGES 30

/* The generated code: takes its count from 1 up, and @base, what it addresses the arrays by.
 * Returns how many vertices it kept. */
typedef int (*vertex_loader_code_t)(const u8 *src, u8 *dst, int count, const void *base);

/* What tells one layout from another */
typedef struct vertex_loader_uid
{
   u32 vid[5];
} vertex_loader_uid_t;

struct vertex_loader
{
   /* bytes of a vertex as the console has it, and what it has (VB_HAS_*) */
   u32 vertex_size;
   u32 native_components;
   struct gfx_vertex_decl native_vtx_decl;

   VAT vtx_attr;
   TVtxDesc vtx_desc;

   /* the manager's (VertexLoaderManager.c): the next loader of its bucket, what it is found by,
    * and the backend's format for native_vtx_decl, NULL until one is made */
   vertex_loader_t *next;
   vertex_loader_uid_t uid;
   struct gfx_vertex_format *native_vertex_format;

   /* the generated code, or NULL: then the stages of soft */
   vertex_loader_code_t code;

   struct
   {
      vertex_loader_stage_t stages[VERTEX_LOADER_MAX_STAGES];
      u32 num_stages;
      float pos_scale;
      float tc_scale[8];

      /* while it decodes */
      const u8 *src;
      u8 *dst;
      /* the vertices after this one */
      int remaining;
      int skipped;
      int tc_index;
      int color_index;
      /* the texture matrices come before the position, and are written behind the coordinates */
      u8 tex_mtx[8];
      int tex_mtx_write;
      int tex_mtx_read;
      bool skip;
   } soft;
};

/* The bytes of a vertex laid out so, and what it has (VB_HAS_*) */
u32 vertex_loader_get_vertex_size(TVtxDesc vtx_desc, const VAT *vtx_attr);
u32 vertex_loader_get_components(TVtxDesc vtx_desc, const VAT *vtx_attr);

/* The loaders' memory, made when a game starts; the GPU's thread alone makes loaders after that.
 * The code of every loader goes with vertex_loader_pools_free. */
void vertex_loader_pools_init(void);
void vertex_loader_pools_free(void);

/* A loader, or NULL when out of memory; vertex_loader_delete lets a NULL one be. */
vertex_loader_t *vertex_loader_new(TVtxDesc vtx_desc, const VAT *vtx_attr);
void vertex_loader_delete(vertex_loader_t *loader);

/* Decodes @count vertices, at least one, from @src to @dst: how many it kept, as those with an
 * index of all ones for their position are left out. May write 4 bytes past the last. */
int vertex_loader_run(vertex_loader_t *loader, const u8 *src, u8 *dst, int count);

/* The parts: the stages, and the generated code with the memory it is put in. The code stays
 * NULL where there is no memory for it. */
void vertex_loader_soft_init(vertex_loader_t *loader);
int vertex_loader_soft_run(vertex_loader_t *loader, const u8 *src, u8 *dst, int count);
void vertex_loader_code_free(void);
void vertex_loader_code_generate(vertex_loader_t *loader);
extern const void *const vertex_loader_code_base;

RETRO_END_DECLS

#endif
