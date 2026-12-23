// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/BoundingBox.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VideoConfig.h"

BoundingBox* g_bounding_box = nullptr;

void BoundingBox::Enable(pixel_shader_manager_t& pixel_shader_manager)
{
  m_is_active = true;
  psm_set_bounding_box_active(&pixel_shader_manager, m_is_active);
}

void BoundingBox::Disable(pixel_shader_manager_t& pixel_shader_manager)
{
  m_is_active = false;
  psm_set_bounding_box_active(&pixel_shader_manager, m_is_active);
}

void BoundingBox::Flush()
{
  if (!g_ActiveConfig.bBBoxEnable || !g_backend_info.bSupportsBBox)
    return;

  m_is_valid = false;

  u32 dirty = 0;
  for (u32 i = 0; i < NUM_BBOX_VALUES; ++i)
    dirty |= m_dirty[i];
  if (!dirty)
    return;

  // TODO: Does this make any difference over just writing all the values?
  // Games only ever seem to write all 4 values at once anyways.
  for (u32 start = 0; start < NUM_BBOX_VALUES; ++start)
  {
    if (!m_dirty[start])
      continue;

    u32 end = start + 1;
    while (end < NUM_BBOX_VALUES && m_dirty[end])
      ++end;

    for (u32 i = start; i < end; ++i)
      m_dirty[i] = false;

    Write(start, m_values + start, end - start);
  }
}

void BoundingBox::Readback()
{
  if (!g_backend_info.bSupportsBBox)
    return;

  BBoxType read_values[NUM_BBOX_VALUES];
  Read(0, NUM_BBOX_VALUES, read_values);

  // Preserve dirty values, that way we don't need to sync.
  for (u32 i = 0; i < NUM_BBOX_VALUES; i++)
  {
    if (!m_dirty[i])
      m_values[i] = read_values[i];
  }

  m_is_valid = true;
}

u16 BoundingBox::Get(u32 index)
{
  ASSERT(index < NUM_BBOX_VALUES);

  if (!g_ActiveConfig.bBBoxEnable || !g_backend_info.bSupportsBBox)
    return m_bounding_box_fallback[index];

  if (!m_is_valid)
    Readback();

  return static_cast<u16>(m_values[index]);
}

void BoundingBox::Set(u32 index, u16 value)
{
  ASSERT(index < NUM_BBOX_VALUES);

  if (!g_ActiveConfig.bBBoxEnable || !g_backend_info.bSupportsBBox)
  {
    m_bounding_box_fallback[index] = value;
    return;
  }

  if (m_is_valid && m_values[index] == value)
    return;

  m_values[index] = value;
  m_dirty[index] = true;
}

// FIXME: This may not work correctly if we're in the middle of a draw.
// We should probably ensure that state saves only happen on frame boundaries.
// Nonetheless, it has been designed to be as safe as possible.
void BoundingBox::DoState(pointer_wrap_t* p)
{
  pointer_wrap_do(p, m_bounding_box_fallback, sizeof(m_bounding_box_fallback));
  pointer_wrap_do_bool(p, &m_is_active);
  pointer_wrap_do(p, m_values, sizeof(m_values));
  pointer_wrap_do(p, m_dirty, sizeof(m_dirty));
  pointer_wrap_do_bool(p, &m_is_valid);

  // We handle saving the backend values specially rather than using Readback() and Flush() so that
  // we don't mess up the current cache state. Stored as a counted array.
  BBoxType backend_values[NUM_BBOX_VALUES] = {};
  u32 count = NUM_BBOX_VALUES;
  if (!pointer_wrap_is_read(p) && g_backend_info.bSupportsBBox)
    Read(0, NUM_BBOX_VALUES, backend_values);
  POINTER_WRAP_DO(p, count);
  if (count != NUM_BBOX_VALUES)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, backend_values, NUM_BBOX_VALUES * sizeof(*backend_values));
  if (pointer_wrap_is_read(p) && g_backend_info.bSupportsBBox)
    Write(0, backend_values, NUM_BBOX_VALUES);
}
