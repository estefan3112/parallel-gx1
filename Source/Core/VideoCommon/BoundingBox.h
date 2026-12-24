// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"
#include "VideoCommon/GfxBackend.h"
typedef struct pixel_shader_manager pixel_shader_manager_t;
struct pointer_wrap;

using BBoxType = s32;
constexpr u32 NUM_BBOX_VALUES = 4;

/* The backend's bounding box is called by the backend in use
 * (VideoCommon/GfxBackend.h); with none, nothing is kept on the GPU. */
class BoundingBox
{
public:
  explicit BoundingBox() = default;
  ~BoundingBox() = default;

  bool IsEnabled() const { return m_is_active; }
  void Enable(pixel_shader_manager_t& pixel_shader_manager);
  void Disable(pixel_shader_manager_t& pixel_shader_manager);

  void Flush();

  u16 Get(u32 index);
  void Set(u32 index, u16 value);

  void DoState(struct pointer_wrap* p);

  // Initialize, Read, and Write are only safe to call if the backend supports bounding box,
  // otherwise unexpected exceptions can occur
  bool Initialize();

protected:
  void Read(u32 index, u32 length, BBoxType* values);
  void Write(u32 index, const BBoxType* values, u32 length);

private:
  void Readback();

  bool m_is_active = false;

  BBoxType m_values[NUM_BBOX_VALUES] = {};
  bool m_dirty[NUM_BBOX_VALUES] = {};
  bool m_is_valid = true;

  // Nintendo's SDK seems to write "default" bounding box values before every draw (1023 0 1023 0
  // are the only values encountered so far, which happen to be the extents allowed by the BP
  // registers) to reset the registers for comparison in the pixel engine, and presumably to detect
  // whether GX has updated the registers with real values.
  //
  // We can store these values when Bounding Box emulation is disabled and return them on read,
  // which the game will interpret as "no pixels have been drawn"
  //
  // This produces much better results than just returning garbage, which can cause games like
  // Ultimate Spider-Man to crash
  u16 m_bounding_box_fallback[4] = {};
};

/* Deletes a bounding box as the backend's own class; NULL is let be. */
void BoundingBoxDelete(BoundingBox* bounding_box);

extern BoundingBox* g_bounding_box;

/* What it asks of the backend in use (VideoCommon/GfxBackend.h) */

inline void BoundingBoxDelete(BoundingBox* object)
{
  if (!object)
    return;
  g_gfx_ops->bounding_box_delete(reinterpret_cast<struct gfx_bounding_box*>(object));
}

inline bool BoundingBox::Initialize()
{
  return g_gfx_ops->bounding_box_initialize(reinterpret_cast<struct gfx_bounding_box*>(this));
}

inline void BoundingBox::Read(u32 index, u32 length, BBoxType* values)
{
  g_gfx_ops->bounding_box_read(reinterpret_cast<struct gfx_bounding_box*>(this), index, length,
                               values);
}

inline void BoundingBox::Write(u32 index, const BBoxType* values, u32 length)
{
  g_gfx_ops->bounding_box_write(reinterpret_cast<struct gfx_bounding_box*>(this), index, values,
                                length);
}
