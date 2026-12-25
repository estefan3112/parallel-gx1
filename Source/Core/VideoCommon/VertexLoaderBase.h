// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/VertexComponents.h"

class VertexLoaderUID
{
  u32 vid[5]{};
  size_t hash = 0;

public:
  VertexLoaderUID() {}
  VertexLoaderUID(const TVtxDesc& vtx_desc, const VAT& vat)
  {
    vid[0] = vtx_desc.low.Hex;
    vid[1] = vtx_desc.high.Hex;
    vid[2] = vat.g0.Hex;
    vid[3] = vat.g1.Hex;
    vid[4] = vat.g2.Hex;
    hash = CalculateHash();
  }

  bool operator==(const VertexLoaderUID& rh) const
  {
    return vid[0] == rh.vid[0] && vid[1] == rh.vid[1] && vid[2] == rh.vid[2] &&
           vid[3] == rh.vid[3] && vid[4] == rh.vid[4];
  }
  size_t GetHash() const { return hash; }

private:
  size_t CalculateHash() const
  {
    size_t h = SIZE_MAX;

    for (u32 word : vid)
    {
      h = h * 137 + word;
    }

    return h;
  }
};

template <>
struct std::hash<VertexLoaderUID>
{
  size_t operator()(const VertexLoaderUID& uid) const noexcept { return uid.GetHash(); }
};

class VertexLoaderBase
{
public:
  static u32 GetVertexSize(const TVtxDesc& vtx_desc, const VAT& vtx_attr);
  static u32 GetVertexComponents(const TVtxDesc& vtx_desc, const VAT& vtx_attr);
  static VertexLoaderBase* CreateVertexLoader(const TVtxDesc& vtx_desc, const VAT& vtx_attr);
  // Decodes count vertices from src to dst with the loader's own code; how many it kept.
  int RunVertices(const u8* src, u8* dst, int count);

  // per loader public state
  struct gfx_vertex_decl m_native_vtx_decl
  {
  };
  const u32 m_vertex_size;  // number of bytes of a raw GC vertex
  const u32 m_native_components;

  // used by VertexLoaderManager
  /* the next loader of its bucket (VertexLoaderManager), fixed once published, and its uid */
  VertexLoaderBase* m_next_loader = nullptr;
  VertexLoaderUID m_uid;
  struct gfx_vertex_format* m_native_vertex_format = nullptr;
  int m_numLoadedVertices = 0;

  // the generated loader of the host's CPU, or the C one (VertexLoader)
  const bool m_jit;

protected:
  VertexLoaderBase(const TVtxDesc& vtx_desc, const VAT& vtx_attr, bool jit)
      : m_vertex_size{GetVertexSize(vtx_desc, vtx_attr)},
        m_native_components{GetVertexComponents(vtx_desc, vtx_attr)}, m_jit{jit},
        m_VtxAttr{vtx_attr},
        m_VtxDesc{vtx_desc}
  {
  }

  // GC vertex format
  const VAT m_VtxAttr;
  const TVtxDesc m_VtxDesc;
};

/* The loaders' pools: made where the manager starts, freed where it clears (or with the
 * last loader). */
void VertexLoaderPoolsCreate();
void VertexLoaderPoolsDestroy();

/* Deletes a loader as its own class; NULL is let be. */
void VertexLoaderDelete(VertexLoaderBase* loader);
