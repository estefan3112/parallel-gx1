/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 12 backend's shaders, pipelines and vertex formats: the
 * backend interface's objects (VideoCommon/GfxBackend.h), each laid out
 * with the interface's own struct first. */

#ifndef VIDEOBACKENDS_D3D12_DX12OBJECTS_H
#define VIDEOBACKENDS_D3D12_DX12OBJECTS_H

#include <stddef.h>
#include <stdint.h>

#include <d3d12.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoCommon/GfxBackend.h"

#define DX12_MAX_VERTEX_ATTRIBUTES 16

RETRO_BEGIN_DECLS

/* The root signatures the context made */
enum dx12_root
{
   DX12_ROOT_GX = 0,
   DX12_ROOT_UTILITY,
   DX12_ROOT_COMPUTE
};

ID3D12RootSignature *dx12_root_signature(enum dx12_root which);

/* A stage's code, as ShaderBinary is laid out: the block it lives in,
 * given back with release (free() where NULL), and the code within it */
struct dx12_shader_binary
{
   void          *block;
   const uint8_t *code;
   size_t         size;
   void         (*release)(void *block);
};

struct dx12_shader
{
   struct gfx_shader         base;
   struct dx12_shader_binary bytecode;
   /* a compute stage's own pipeline */
   ID3D12PipelineState      *compute_pipeline;
};

struct dx12_pipeline
{
   struct gfx_pipeline      base;
   ID3D12PipelineState     *pipeline;
   ID3D12RootSignature     *root_signature;
   D3D12_PRIMITIVE_TOPOLOGY primitive_topology;
   /* logic ops write through an integer view of the target */
   bool                     use_integer_rtv;
};

struct dx12_vertex_format
{
   struct gfx_vertex_format base;
   D3D12_INPUT_ELEMENT_DESC attributes[DX12_MAX_VERTEX_ATTRIBUTES];
   uint32_t                 num_attributes;
};

/* A shader of the code in *bytecode, whose block it takes (freed here
 * when no shader is made); NULL where a compute stage's pipeline could
 * not be made */
struct gfx_shader *dx12_shader_from_bytecode(uint32_t stage,
      struct dx12_shader_binary *bytecode, const char *name, size_t name_len);

/* The backend interface's own (struct gfx_backend_ops) */
struct gfx_shader *dx12_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len);
void dx12_shader_delete(struct gfx_shader *shader);
const uint8_t *dx12_shader_get_binary(const struct gfx_shader *shader, size_t *size);
struct gfx_pipeline *dx12_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length);
void dx12_pipeline_delete(struct gfx_pipeline *pipeline);
size_t dx12_pipeline_write_cache_data(const struct gfx_pipeline *pipeline,
      gfx_cache_reserve_fn reserve, void *ctx);
struct gfx_vertex_format *dx12_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl);
void dx12_vertex_format_delete(struct gfx_vertex_format *format);

RETRO_END_DECLS

#endif
