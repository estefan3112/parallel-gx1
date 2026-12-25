// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexLoader.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"

#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexLoaderUtils.h"
#include "VideoCommon/VertexLoader_Color.h"
#include "VideoCommon/VertexLoader_Normal.h"
#include "VideoCommon/VertexLoader_Position.h"
#include "VideoCommon/VertexLoader_TextCoord.h"
#include "VideoCommon/VideoCommon.h"

// This pointer is used as the source/dst for all fixed function loader calls
const u8* g_video_buffer_read_ptr;
u8* g_vertex_manager_write_ptr;

static void PosMtx_ReadDirect_UByte(VertexLoader* loader)
{
  u32 posmtx = DataRead<u8>() & 0x3f;
  if (loader->m_remaining < 3)
    VertexLoaderManager::position_matrix_index_cache[loader->m_remaining] = posmtx;
  DataWrite<u32>(posmtx);
  DEBUG_LOG(VIDEO, "posmtx: %u, ", posmtx);
}

static void TexMtx_ReadDirect_UByte(VertexLoader* loader)
{
  loader->m_curtexmtx[loader->m_texmtxread] = DataRead<u8>() & 0x3f;

  DEBUG_LOG(VIDEO, "texmtx%d: %u, ", loader->m_texmtxread,
            (unsigned)loader->m_curtexmtx[loader->m_texmtxread]);
  loader->m_texmtxread++;
}

static void TexMtx_Write_Float(VertexLoader* loader)
{
  DataWrite(float(loader->m_curtexmtx[loader->m_texmtxwrite++]));
}

static void TexMtx_Write_Float2(VertexLoader* loader)
{
  DataWrite(0.f);
  DataWrite(float(loader->m_curtexmtx[loader->m_texmtxwrite++]));
}

static void TexMtx_Write_Float3(VertexLoader* loader)
{
  DataWrite(0.f);
  DataWrite(0.f);
  DataWrite(float(loader->m_curtexmtx[loader->m_texmtxwrite++]));
}

static void SkipVertex(VertexLoader* loader)
{
  if (loader->m_vertexSkip)
  {
    // reset the output buffer
    g_vertex_manager_write_ptr -= loader->m_native_vtx_decl.stride;

    loader->m_skippedVertices++;
  }
}

OBJECT_POOL_DEFINE(VertexLoader, 64)

VertexLoader::VertexLoader(const TVtxDesc& vtx_desc, const VAT& vtx_attr)
    : VertexLoaderBase(vtx_desc, vtx_attr, false)
{
  CompileVertexTranslator();

  // generate frac factors
  m_posScale = 1.0f / (1U << m_VtxAttr.g0.PosFrac);
  for (u32 i = 0; i < VTX_DESC_TEX_COORDS; i++)
    m_tcScale[i] = 1.0f / (1U << vat_tex_frac(&m_VtxAttr, i));
}

void VertexLoader::CompileVertexTranslator()
{
  // Position in pc vertex format.
  int nat_offset = 0;

  // Position Matrix Index
  if (m_VtxDesc.low.PosMatIdx)
  {
    WriteCall(PosMtx_ReadDirect_UByte);
    m_native_vtx_decl.posmtx.components = 4;
    m_native_vtx_decl.posmtx.enable = true;
    m_native_vtx_decl.posmtx.offset = nat_offset;
    m_native_vtx_decl.posmtx.type = COMPONENT_FORMAT_UBYTE;
    m_native_vtx_decl.posmtx.integer = true;
    nat_offset += 4;
  }

  for (size_t i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    if (vtx_desc_tex_matrix_index(m_VtxDesc, i))
      WriteCall(TexMtx_ReadDirect_UByte);
  }

  // Write vertex position loader
  WriteCall(VertexLoader_Position::GetFunction(m_VtxDesc.low.Position, m_VtxAttr.g0.PosFormat,
                                               m_VtxAttr.g0.PosElements));

  int pos_elements = m_VtxAttr.g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;
  m_native_vtx_decl.position.components = pos_elements;
  m_native_vtx_decl.position.enable = true;
  m_native_vtx_decl.position.offset = nat_offset;
  m_native_vtx_decl.position.type = COMPONENT_FORMAT_FLOAT;
  m_native_vtx_decl.position.integer = false;
  nat_offset += pos_elements * sizeof(float);

  // Normals
  if (m_VtxDesc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
  {
    TPipelineFunction pFunc =
        VertexLoader_Normal::GetFunction(m_VtxDesc.low.Normal, m_VtxAttr.g0.NormalFormat,
                                         m_VtxAttr.g0.NormalElements, m_VtxAttr.g0.NormalIndex3);

    if (pFunc == nullptr)
    {
      PanicAlert("VertexLoader_Normal::GetFunction(%u %u %u %s) returned zero!",
                 static_cast<unsigned>(m_VtxDesc.low.Normal),
                 static_cast<unsigned>(m_VtxAttr.g0.NormalFormat),
                 static_cast<unsigned>(m_VtxAttr.g0.NormalElements),
                 m_VtxAttr.g0.NormalIndex3 ? "true" : "false");
    }
    WriteCall(pFunc);

    for (int i = 0; i < (m_VtxAttr.g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB ? 3 : 1); i++)
    {
      m_native_vtx_decl.normals[i].components = 3;
      m_native_vtx_decl.normals[i].enable = true;
      m_native_vtx_decl.normals[i].offset = nat_offset;
      m_native_vtx_decl.normals[i].type = COMPONENT_FORMAT_FLOAT;
      m_native_vtx_decl.normals[i].integer = false;
      nat_offset += 12;
    }
  }

  for (size_t i = 0; i < VTX_DESC_COLORS; i++)
  {
    m_native_vtx_decl.colors[i].components = 4;
    m_native_vtx_decl.colors[i].type = COMPONENT_FORMAT_UBYTE;
    m_native_vtx_decl.colors[i].integer = false;

    TPipelineFunction pFunc = VertexLoader_Color::GetFunction(vtx_desc_color(m_VtxDesc, i),
                                                              vat_color_format(&m_VtxAttr, i));

    if (pFunc != nullptr)
    {
      WriteCall(pFunc);
    }
    else
    {
      ASSERT(vtx_desc_color(m_VtxDesc, i) == VERTEX_COMPONENT_FORMAT_NOT_PRESENT);
      // Keep colIndex in sync if color 0 is absent but color 1 is present
      if (i == 0 && vtx_desc_color(m_VtxDesc, 1) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
        WriteCall(VertexLoader_Color::GetDummyFunction());
    }

    if (vtx_desc_color(m_VtxDesc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      m_native_vtx_decl.colors[i].offset = nat_offset;
      m_native_vtx_decl.colors[i].enable = true;
      nat_offset += 4;
    }
  }

  // Texture matrix indices (remove if corresponding texture coordinate isn't enabled)
  for (size_t i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    m_native_vtx_decl.texcoords[i].offset = nat_offset;
    m_native_vtx_decl.texcoords[i].type = COMPONENT_FORMAT_FLOAT;
    m_native_vtx_decl.texcoords[i].integer = false;

    const auto tc = vtx_desc_tex_coord(m_VtxDesc, i);
    const auto format = vat_tex_format(&m_VtxAttr, i);
    const auto elements = vat_tex_elements(&m_VtxAttr, i);

    if (tc != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      ASSERT_MSG(VIDEO,
                 VERTEX_COMPONENT_FORMAT_DIRECT <= tc && tc <= VERTEX_COMPONENT_FORMAT_INDEX16,
                 "Invalid texture coordinates!\n(tc = %u)", static_cast<unsigned>(tc));
      ASSERT_MSG(VIDEO, COMPONENT_FORMAT_UBYTE <= format && format <= COMPONENT_FORMAT_FLOAT,
                 "Invalid texture coordinates format!\n(format = %u)",
                 static_cast<unsigned>(format));
      ASSERT_MSG(VIDEO, elements == TEX_COMPONENT_COUNT_S || elements == TEX_COMPONENT_COUNT_ST,
                 "Invalid number of texture coordinates elements!\n(elements = %u)",
                 static_cast<unsigned>(elements));

      WriteCall(VertexLoader_TextCoord::GetFunction(tc, format, elements));
    }

    if (vtx_desc_tex_matrix_index(m_VtxDesc, i))
    {
      m_native_vtx_decl.texcoords[i].enable = true;
      m_native_vtx_decl.texcoords[i].components = 3;
      nat_offset += 12;
      if (tc != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
        // if texmtx is included, texcoord will always be 3 floats, z will be the texmtx index
        WriteCall(elements == TEX_COMPONENT_COUNT_ST ? TexMtx_Write_Float : TexMtx_Write_Float2);
      }
      else
      {
        WriteCall(TexMtx_Write_Float3);
      }
    }
    else
    {
      if (tc != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
        m_native_vtx_decl.texcoords[i].enable = true;
        m_native_vtx_decl.texcoords[i].components = elements == TEX_COMPONENT_COUNT_ST ? 2 : 1;
        nat_offset += 4 * (elements == TEX_COMPONENT_COUNT_ST ? 2 : 1);
      }
    }

    if (tc == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    {
      // if there's more tex coords later, have to write a dummy call
      bool has_more = false;
      for (size_t j = i + 1; j < VTX_DESC_TEX_COORDS; ++j)
      {
        if (vtx_desc_tex_coord(m_VtxDesc, j) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
        {
          has_more = true;
          // Keep tcIndex in sync so that the correct array is used later
          WriteCall(VertexLoader_TextCoord::GetDummyFunction());
          break;
        }
        else if (vtx_desc_tex_matrix_index(m_VtxDesc, j))
        {
          has_more = true;
        }
      }
      if (!has_more)
      {
        // no more tex coords and tex matrices, so exit loop
        break;
      }
    }
  }

  // indexed position formats may skip the vertex
  if (vertex_component_is_indexed(m_VtxDesc.low.Position))
  {
    WriteCall(SkipVertex);
  }

  m_native_vtx_decl.stride = nat_offset;
}

void VertexLoader::WriteCall(TPipelineFunction func)
{
  ASSERT(m_num_pipeline_stages < MAX_PIPELINE_STAGES);
  m_PipelineStages[m_num_pipeline_stages++] = func;
}

int VertexLoader::RunVertices(const u8* src, u8* dst, int count)
{
  g_vertex_manager_write_ptr = dst;
  g_video_buffer_read_ptr = src;

  m_numLoadedVertices += count;
  m_skippedVertices = 0;

  const TPipelineFunction* const stages_end = m_PipelineStages + m_num_pipeline_stages;
  for (m_remaining = count - 1; m_remaining >= 0; m_remaining--)
  {
    m_tcIndex = 0;
    m_colIndex = 0;
    m_texmtxwrite = m_texmtxread = 0;
    for (const TPipelineFunction* func = m_PipelineStages; func != stages_end; func++)
      (*func)(this);
    DEBUG_LOG(VIDEO, "\n");
  }

  return count - m_skippedVertices;
}
