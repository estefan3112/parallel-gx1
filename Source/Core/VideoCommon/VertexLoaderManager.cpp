// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VertexLoaderManager.h"

#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"

#include "Core/HW/Memmap.h"
#include "Core/System.h"

#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/DataReader.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/UidTable.h"
#include "VideoCommon/VertexLoaderBase.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/XFMemory.h"

namespace VertexLoaderManager
{
// Used by zfreeze
u32 position_matrix_index_cache[3];
// 3 vertices, 4 floats each to allow SIMD overwrite
alignas(16) float position_cache[3][4];
alignas(16) float normal_cache[4];
alignas(16) float tangent_cache[4];
alignas(16) float binormal_cache[4];

/* each struct gfx_vertex_decl's struct gfx_vertex_format, owned here */
static uid_table s_native_vertex_map;
static struct gfx_vertex_format* s_current_vtx_fmt;
u32 g_current_components;

// Every loader made so far, shared by the main and the preprocessing thread. Entries are only
// ever added while both run, so each bucket is a list pushed at its head with a CAS and read
// without a lock; Clear frees it all once neither thread is decoding.
// A loader is its own list node (m_next_loader).
constexpr size_t LOADER_BUCKETS = 1024;
static retro_atomic_ptr_t s_vertex_loaders[LOADER_BUCKETS];

static VertexLoaderBase* FindLoader(VertexLoaderBase* loader, const VertexLoaderBase* stop,
                                    const VertexLoaderUID& uid)
{
  for (; loader != stop; loader = loader->m_next_loader)
  {
    if (loader->m_uid == uid)
      return loader;
  }
  return nullptr;
}

// The loader for uid, made from desc and attr if this is the first time it is seen.
static VertexLoaderBase* GetOrAddLoader(const VertexLoaderUID& uid, const TVtxDesc& desc,
                                        const VAT& attr)
{
  retro_atomic_ptr_t* bucket = &s_vertex_loaders[uid.GetHash() % LOADER_BUCKETS];
  auto* head = static_cast<VertexLoaderBase*>(retro_atomic_load_acquire_ptr(bucket));
  if (VertexLoaderBase* found = FindLoader(head, nullptr, uid))
    return found;

  VertexLoaderBase* const loader = VertexLoaderBase::CreateVertexLoader(desc, attr);
  loader->m_uid = uid;
  loader->m_next_loader = head;
  while (!retro_atomic_cas_ptr(bucket, loader->m_next_loader, loader))
  {
    // Someone else pushed meanwhile: it may be the same loader, made on the other thread.
    auto* newer = static_cast<VertexLoaderBase*>(retro_atomic_load_acquire_ptr(bucket));
    if (VertexLoaderBase* found = FindLoader(newer, loader->m_next_loader, uid))
    {
      VertexLoaderDelete(loader);
      return found;
    }
    loader->m_next_loader = newer;
  }
  return loader;
}

u8* cached_arraybases[12];

u8 g_main_vat_dirty;
u8 g_preprocess_vat_dirty;
bool g_bases_dirty;  // Main only
VertexLoaderBase* g_main_vertex_loaders[CP_NUM_VAT_REG];
VertexLoaderBase* g_preprocess_vertex_loaders[CP_NUM_VAT_REG];
bool g_needs_cp_xf_consistency_check;

void Init()
{
  /* none left from an earlier game */
  Clear();
  MarkAllDirty();
  memset(g_main_vertex_loaders, 0, sizeof(g_main_vertex_loaders));
  memset(g_preprocess_vertex_loaders, 0, sizeof(g_preprocess_vertex_loaders));
  VertexLoaderPoolsCreate();
}

void ClearNativeFormats()
{
  size_t cursor = 0;
  const void* key;
  uid_table_value* value;
  for (auto& bucket : s_vertex_loaders)
  {
    auto* loader = static_cast<VertexLoaderBase*>(retro_atomic_load_acquire_ptr(&bucket));
    for (; loader; loader = loader->m_next_loader)
      loader->m_native_vertex_format = nullptr;
  }
  while ((value = uid_table_next(&s_native_vertex_map, &cursor, &key)))
    gfx_vertex_format_delete(static_cast<struct gfx_vertex_format*>(value->object));
  uid_table_clear(&s_native_vertex_map);
  s_current_vtx_fmt = nullptr;
  /* each VAT's loader looked up again on its next draw, and given a format there */
  MarkAllDirty();
}

void Clear()
{
  ClearNativeFormats();
  for (auto& bucket : s_vertex_loaders)
  {
    auto* loader = static_cast<VertexLoaderBase*>(retro_atomic_exchange_ptr(&bucket, nullptr));
    while (loader)
    {
      VertexLoaderBase* next = loader->m_next_loader;
      VertexLoaderDelete(loader);
      loader = next;
    }
  }
  memset(g_main_vertex_loaders, 0, sizeof(g_main_vertex_loaders));
  memset(g_preprocess_vertex_loaders, 0, sizeof(g_preprocess_vertex_loaders));
  VertexLoaderPoolsDestroy();
  uid_table_free(&s_native_vertex_map);
}

void UpdateVertexArrayPointers()
{
  // Anything to update?
  if (!g_bases_dirty) [[likely]]
    return;

  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();

  // Some games such as Burnout 2 can put invalid addresses into
  // the array base registers. (see issue 8591)
  // But the vertex arrays with invalid addresses aren't actually enabled.
  // Note: Only array bases 0 through 11 are used by the Vertex loaders.
  //       12 through 15 are used for loading data into xfmem.
  // We also only update the array base if the vertex description states we are going to use it.
  if (vertex_component_is_indexed(g_main_cp_state.vtx_desc.low.Position))
  {
    u8* const base_pointer = mem_get_pointer_for_range(
        &memory, g_main_cp_state.array_bases[u8(CP_ARRAY_POSITION)], sizeof(u32));
    if (base_pointer != nullptr)
      cached_arraybases[u8(CP_ARRAY_POSITION)] = base_pointer;
  }

  if (vertex_component_is_indexed(g_main_cp_state.vtx_desc.low.Normal))
  {
    u8* const base_pointer = mem_get_pointer_for_range(
        &memory, g_main_cp_state.array_bases[u8(CP_ARRAY_NORMAL)], sizeof(u32));
    if (base_pointer != nullptr)
      cached_arraybases[u8(CP_ARRAY_NORMAL)] = base_pointer;
  }

  for (u8 i = 0; i < VTX_DESC_COLORS; i++)
  {
    if (vertex_component_is_indexed(vtx_desc_color(g_main_cp_state.vtx_desc, i)))
    {
      u8* const base_pointer = mem_get_pointer_for_range(
          &memory, g_main_cp_state.array_bases[u8(CP_ARRAY_COLOR0 + i)], sizeof(u32));
      if (base_pointer != nullptr)
        cached_arraybases[u8(CP_ARRAY_COLOR0 + i)] = base_pointer;
    }
  }

  for (u8 i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    if (vertex_component_is_indexed(vtx_desc_tex_coord(g_main_cp_state.vtx_desc, i)))
    {
      u8* const base_pointer = mem_get_pointer_for_range(
          &memory, g_main_cp_state.array_bases[u8(CP_ARRAY_TEXCOORD0 + i)], sizeof(u32));
      if (base_pointer != nullptr)
        cached_arraybases[u8(CP_ARRAY_TEXCOORD0 + i)] = base_pointer;
    }
  }

  g_bases_dirty = false;
}

void MarkAllDirty()
{
  g_bases_dirty = true;
  g_main_vat_dirty = 0xFF;
  g_preprocess_vat_dirty = 0xFF;
  g_needs_cp_xf_consistency_check = true;
}

struct gfx_vertex_format* GetOrCreateMatchingFormat(const struct gfx_vertex_decl& decl)
{
  uid_table_value* value;
  if (!s_native_vertex_map.key_size)
    uid_table_init(&s_native_vertex_map, sizeof(struct gfx_vertex_decl));
  value = uid_table_get(&s_native_vertex_map, &decl);
  if (!value)
    return nullptr;
  /* made once: one that failed stays without */
  if (!value->object && !value->pending)
  {
    value->object = gfx_create_vertex_format(&decl);
    value->pending = 1;
  }
  return static_cast<struct gfx_vertex_format*>(value->object);
}

struct gfx_vertex_format* GetUberVertexFormat(const struct gfx_vertex_decl& decl)
{
  // The padding in the structs can cause the memcmp() in the map to create duplicates.
  // Avoid this by initializing the padding to zero.
  struct gfx_vertex_decl new_decl;
  static_assert(std::is_trivially_copyable_v<struct gfx_vertex_decl>);
  std::memset(static_cast<void*>(&new_decl), 0, sizeof(new_decl));
  new_decl.stride = decl.stride;

  auto MakeDummyAttribute = [](struct gfx_attribute& attr, ComponentFormat type, int components,
                               bool integer) {
    attr.type = type;
    attr.components = components;
    attr.offset = 0;
    attr.enable = true;
    attr.integer = integer;
  };
  auto CopyAttribute = [](struct gfx_attribute& attr, const struct gfx_attribute& src) {
    attr.type = src.type;
    attr.components = src.components;
    attr.offset = src.offset;
    attr.enable = src.enable;
    attr.integer = src.integer;
  };

  if (decl.position.enable)
    CopyAttribute(new_decl.position, decl.position);
  else
    MakeDummyAttribute(new_decl.position, COMPONENT_FORMAT_FLOAT, 1, false);
  for (size_t i = 0; i < std::size(new_decl.normals); i++)
  {
    if (decl.normals[i].enable)
      CopyAttribute(new_decl.normals[i], decl.normals[i]);
    else
      MakeDummyAttribute(new_decl.normals[i], COMPONENT_FORMAT_FLOAT, 1, false);
  }
  for (size_t i = 0; i < std::size(new_decl.colors); i++)
  {
    if (decl.colors[i].enable)
      CopyAttribute(new_decl.colors[i], decl.colors[i]);
    else
      MakeDummyAttribute(new_decl.colors[i], COMPONENT_FORMAT_UBYTE, 4, false);
  }
  for (size_t i = 0; i < std::size(new_decl.texcoords); i++)
  {
    if (decl.texcoords[i].enable)
      CopyAttribute(new_decl.texcoords[i], decl.texcoords[i]);
    else
      MakeDummyAttribute(new_decl.texcoords[i], COMPONENT_FORMAT_FLOAT, 1, false);
  }
  if (decl.posmtx.enable)
    CopyAttribute(new_decl.posmtx, decl.posmtx);
  else
    MakeDummyAttribute(new_decl.posmtx, COMPONENT_FORMAT_UBYTE, 1, true);

  return GetOrCreateMatchingFormat(new_decl);
}

namespace detail
{
template <bool IsPreprocess>
VertexLoaderBase* GetOrCreateLoader(int vtx_attr_group)
{
  constexpr CPState* state = IsPreprocess ? &g_preprocess_cp_state : &g_main_cp_state;
  constexpr u8& attr_dirty = IsPreprocess ? g_preprocess_vat_dirty : g_main_vat_dirty;
  constexpr auto& vertex_loaders =
      IsPreprocess ? g_preprocess_vertex_loaders : g_main_vertex_loaders;

  VertexLoaderBase* loader;

  // We are not allowed to create a native vertex format on preprocessing as this is on the wrong
  // thread
  bool check_for_native_format = !IsPreprocess;

  VertexLoaderUID uid(state->vtx_desc, state->vtx_attr[vtx_attr_group]);
  loader = GetOrAddLoader(uid, state->vtx_desc, state->vtx_attr[vtx_attr_group]);
  // Only the main thread sets the native format, so it alone reads it.
  check_for_native_format &= !loader->m_native_vertex_format;
  if (check_for_native_format)
  {
    // search for a cached native vertex format
    loader->m_native_vertex_format = GetOrCreateMatchingFormat(loader->m_native_vtx_decl);
  }
  vertex_loaders[vtx_attr_group] = loader;
  attr_dirty &= ~COMMON_BIT(vtx_attr_group);
  return loader;
}

/* RefreshLoader, in the header, calls both from other files */
template VertexLoaderBase* GetOrCreateLoader<false>(int vtx_attr_group);
template VertexLoaderBase* GetOrCreateLoader<true>(int vtx_attr_group);
}  // namespace detail

static void CheckCPConfiguration(int vtx_attr_group)
{
  // Validate that the XF input configuration matches the CP configuration
  u32 num_cp_colors = 0;
  for (u32 i = 0; i < VTX_DESC_COLORS; i++)
    num_cp_colors +=
        vtx_desc_color(g_main_cp_state.vtx_desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;
  u32 num_cp_tex_coords = 0;
  for (u32 i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    num_cp_tex_coords +=
        vtx_desc_tex_coord(g_main_cp_state.vtx_desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;
  }

  u32 num_cp_normals;
  if (g_main_cp_state.vtx_desc.low.Normal == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
    num_cp_normals = 0;
  else if (g_main_cp_state.vtx_attr[vtx_attr_group].g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB)
    num_cp_normals = 3;
  else
    num_cp_normals = 1;

  // NO_NORMAL_COUNT when XF names none of the counts
  constexpr u32 NO_NORMAL_COUNT = 0xFFFFFFFFu;
  u32 num_xf_normals = NO_NORMAL_COUNT;
  switch (xfmem.invtxspec.numnormals)
  {
  case NORMAL_COUNT_NONE:
    num_xf_normals = 0;
    break;
  case NORMAL_COUNT_NORMAL:
    num_xf_normals = 1;
    break;
  case NORMAL_COUNT_NORMAL_TANGENT_BINORMAL:
  case NORMAL_COUNT_INVALID:  // see https://bugs.dolphin-emu.org/issues/13070
    num_xf_normals = 3;
    break;
  }

  if (num_cp_colors != xfmem.invtxspec.numcolors || num_cp_normals != num_xf_normals ||
      num_cp_tex_coords != xfmem.invtxspec.numtextures) [[unlikely]]
  {
    char xf_normals[16];
    if (num_xf_normals != NO_NORMAL_COUNT)
      snprintf(xf_normals, sizeof(xf_normals), "%u", num_xf_normals);
    else
      snprintf(xf_normals, sizeof(xf_normals), "invalid");
    PanicAlert("Mismatched configuration between CP and XF stages - %u/%u colors, %u/%s "
               "normals, %u/%u texture coordinates. Please report on the issue tracker.\n\n"
               "VCD: %08x %08x\nVAT %d: %08x %08x %08x\nXF vertex spec: %08x",
               num_cp_colors, xfmem.invtxspec.numcolors, num_cp_normals, xf_normals,
               num_cp_tex_coords, xfmem.invtxspec.numtextures, g_main_cp_state.vtx_desc.low.Hex,
               g_main_cp_state.vtx_desc.high.Hex, vtx_attr_group,
               g_main_cp_state.vtx_attr[vtx_attr_group].g0.Hex,
               g_main_cp_state.vtx_attr[vtx_attr_group].g1.Hex,
               g_main_cp_state.vtx_attr[vtx_attr_group].g2.Hex, xfmem.invtxspec.hex);

    // Don't bail out, though; we can still render something successfully
    // (real hardware seems to hang in this case, though)
  }

  if (g_main_cp_state.matrix_index_a.Hex != xfmem.MatrixIndexA.Hex ||
      g_main_cp_state.matrix_index_b.Hex != xfmem.MatrixIndexB.Hex) [[unlikely]]
  {
    WARN_LOG(VIDEO,
             "Mismatched matrix index configuration between CP and XF stages - "
             "index A: %08x/%08x, index B %08x/%08x.",
             g_main_cp_state.matrix_index_a.Hex, xfmem.MatrixIndexA.Hex,
             g_main_cp_state.matrix_index_b.Hex, xfmem.MatrixIndexB.Hex);
  }

  if (g_main_cp_state.vtx_attr[vtx_attr_group].g0.PosFormat >= COMPONENT_FORMAT_INVALID_FLOAT5)
  {
    WARN_LOG(VIDEO, "Invalid position format %u for VAT %d - %08x %08x %08x",
             static_cast<unsigned>(g_main_cp_state.vtx_attr[vtx_attr_group].g0.PosFormat),
             vtx_attr_group, g_main_cp_state.vtx_attr[vtx_attr_group].g0.Hex,
             g_main_cp_state.vtx_attr[vtx_attr_group].g1.Hex,
             g_main_cp_state.vtx_attr[vtx_attr_group].g2.Hex);
  }
  if (g_main_cp_state.vtx_attr[vtx_attr_group].g0.NormalFormat >= COMPONENT_FORMAT_INVALID_FLOAT5)
  {
    WARN_LOG(VIDEO, "Invalid normal format %u for VAT %d - %08x %08x %08x",
             static_cast<unsigned>(g_main_cp_state.vtx_attr[vtx_attr_group].g0.NormalFormat),
             vtx_attr_group, g_main_cp_state.vtx_attr[vtx_attr_group].g0.Hex,
             g_main_cp_state.vtx_attr[vtx_attr_group].g1.Hex,
             g_main_cp_state.vtx_attr[vtx_attr_group].g2.Hex);
  }
  for (size_t i = 0; i < VTX_DESC_TEX_COORDS; i++)
  {
    if (vat_tex_format(&g_main_cp_state.vtx_attr[vtx_attr_group], i) >=
        COMPONENT_FORMAT_INVALID_FLOAT5)
    {
      WARN_LOG(VIDEO,
               "Invalid texture coordinate %" PRIu64 " format %u for VAT %d - %08x %08x %08x",
               (u64)i,
               static_cast<unsigned>(vat_tex_format(&g_main_cp_state.vtx_attr[vtx_attr_group], i)),
               vtx_attr_group, g_main_cp_state.vtx_attr[vtx_attr_group].g0.Hex,
               g_main_cp_state.vtx_attr[vtx_attr_group].g1.Hex,
               g_main_cp_state.vtx_attr[vtx_attr_group].g2.Hex);
    }
  }
  for (size_t i = 0; i < VTX_DESC_COLORS; i++)
  {
    if (vat_color_format(&g_main_cp_state.vtx_attr[vtx_attr_group], i) > COLOR_FORMAT_RGBA8888)
    {
      WARN_LOG(
          VIDEO, "Invalid color %" PRIu64 " format %u for VAT %d - %08x %08x %08x", (u64)i,
          static_cast<unsigned>(vat_color_format(&g_main_cp_state.vtx_attr[vtx_attr_group], i)),
          vtx_attr_group, g_main_cp_state.vtx_attr[vtx_attr_group].g0.Hex,
          g_main_cp_state.vtx_attr[vtx_attr_group].g1.Hex,
          g_main_cp_state.vtx_attr[vtx_attr_group].g2.Hex);
    }
  }
}

static bool CanSplit(OpcodeDecoder::Primitive primitive)
{
  // Splitting is currently only implemented for the easy cases (individual lines/points/triangles)
  switch (primitive)
  {
  case OpcodeDecoder::Primitive::GX_DRAW_QUADS:
  case OpcodeDecoder::Primitive::GX_DRAW_QUADS_2:
  case OpcodeDecoder::Primitive::GX_DRAW_TRIANGLES:
  case OpcodeDecoder::Primitive::GX_DRAW_LINES:
  case OpcodeDecoder::Primitive::GX_DRAW_POINTS:
    return true;
  default:
    return false;
  }
}

template <bool IsPreprocess>
int RunVertices(int vtx_attr_group, OpcodeDecoder::Primitive primitive, int count, const u8* src)
{
  if (count == 0) [[unlikely]]
    return 0;
  ASSERT(count > 0);

  VertexLoaderBase* loader = RefreshLoader<IsPreprocess>(vtx_attr_group);

  int size = count * loader->m_vertex_size;

  if constexpr (!IsPreprocess)
  {
    // Doing early return for the opposite case would be cleaner
    // but triggers a false unreachable code warning in MSVC debug builds.

    if (g_needs_cp_xf_consistency_check) [[unlikely]]
    {
      CheckCPConfiguration(vtx_attr_group);
      g_needs_cp_xf_consistency_check = false;
    }

    // If the native vertex format changed, force a flush.
    if (loader->m_native_vertex_format != s_current_vtx_fmt ||
        loader->m_native_components != g_current_components) [[unlikely]]
    {
      g_vertex_manager->Flush();

      s_current_vtx_fmt = loader->m_native_vertex_format;
      g_current_components = loader->m_native_components;
      auto& system = Core::System::GetInstance();
      auto& vertex_shader_manager = system.GetVertexShaderManager();
      vsm_set_vertex_format(&vertex_shader_manager, loader->m_native_components,
                            &loader->m_native_vertex_format->decl);
    }

    // CPUCull's performance increase comes from encoding fewer GPU commands, not sending less data
    // Therefore it's only useful to check if culling could remove a flush
    bool can_cpu_cull = g_ActiveConfig.bCPUCull &&
                        primitive < OpcodeDecoder::Primitive::GX_DRAW_LINES &&
                        !g_vertex_manager->HasSendableVertices();

    // if cull mode is CULL_ALL, tell VertexManager to skip triangles and quads.
    // They still need to go through vertex loading, because we need to calculate a zfreeze
    // reference slope.
    const bool cullall = (bpmem.genMode.cull_mode == CULL_MODE_ALL &&
                          primitive < OpcodeDecoder::Primitive::GX_DRAW_LINES);

    const int stride = loader->m_native_vtx_decl.stride;
    do
    {
      const int max_vertices = 16380;  // Max is 16383, but 16380 is divisible by both 4 and 3
      const int run = CanSplit(primitive) && count > max_vertices ? max_vertices : count;
      count -= run;
      DataReader dst = g_vertex_manager->PrepareForAdditionalData(primitive, run, stride,
                                                                  cullall || can_cpu_cull);

      const int num_loaded = loader->RunVertices(src, dst.GetPointer(), run);
      src += loader->m_vertex_size * max_vertices;

      if (can_cpu_cull && !cullall)
      {
        const bool all_culled =
            g_vertex_manager->AreAllVerticesCulled(loader, primitive, dst.GetPointer(), num_loaded);
        if (!all_culled)
        {
          DataReader new_dst = g_vertex_manager->DisableCullAll(stride);
          memmove(new_dst.GetPointer(), dst.GetPointer(), num_loaded * stride);
          can_cpu_cull = false;
        }
      }

      g_vertex_manager->AddIndices(primitive, num_loaded);
      g_vertex_manager->FlushData(num_loaded, stride);
    } while (count);
  }
  return size;
}

template int RunVertices<false>(int vtx_attr_group, OpcodeDecoder::Primitive primitive, int count,
                                const u8* src);
template int RunVertices<true>(int vtx_attr_group, OpcodeDecoder::Primitive primitive, int count,
                               const u8* src);

struct gfx_vertex_format* GetCurrentVertexFormat()
{
  return s_current_vtx_fmt;
}
}  // namespace VertexLoaderManager

/* For C (VideoCommon/VideoC.h) */
const struct gfx_vertex_format* vertex_loader_current_format(void)
{
  return VertexLoaderManager::GetCurrentVertexFormat();
}
