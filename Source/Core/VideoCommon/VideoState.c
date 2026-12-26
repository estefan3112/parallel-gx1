/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VideoState.h"

#include "Common/PointerWrap.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BPStructs.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/TMEM.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/Widescreen.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

void video_state_do(pointer_wrap_t *p)
{
   core_system_t *const system = core_system_instance();
   bool software = false;

   pointer_wrap_do_bool(p, &software);

   if (pointer_wrap_is_read(p) && software)
   {
      /* a state of another renderer is not loaded */
      p->mode = POINTER_WRAP_VERIFY;
   }

   POINTER_WRAP_DO(p, bpmem);
   pointer_wrap_do_marker(p, "BP Memory");

   /* g_preprocess_cp_state is not saved: the GPU is synced around a state */
   POINTER_WRAP_DO(p, g_main_cp_state);
   pointer_wrap_do_marker(p, "CP Memory");
   if (pointer_wrap_is_read(p))
      g_preprocess_cp_state = g_main_cp_state;

   POINTER_WRAP_DO(p, xfmem);
   pointer_wrap_do_marker(p, "XF Memory");

   pointer_wrap_do(p, s_tex_mem, sizeof(s_tex_mem));
   pointer_wrap_do_marker(p, "texMem");

   tmem_do_state(p);
   pointer_wrap_do_marker(p, "TMEM");

   fifo_do_state(core_system_fifo(system), p);
   pointer_wrap_do_marker(p, "Fifo");

   cp_do_state(core_system_command_processor(system), p);
   pointer_wrap_do_marker(p, "CommandProcessor");

   pe_do_state(core_system_pixel_engine(system), p);
   pointer_wrap_do_marker(p, "PixelEngine");

   psm_do_state(core_system_pixel_shader_manager(system), p);
   pointer_wrap_do_marker(p, "PixelShaderManager");

   vsm_do_state(core_system_vertex_shader_manager(system), p);
   pointer_wrap_do_marker(p, "VertexShaderManager");

   gsm_do_state(core_system_geometry_shader_manager(system), p);
   pointer_wrap_do_marker(p, "GeometryShaderManager");

   vertex_manager_do_state(p);
   pointer_wrap_do_marker(p, "VertexManager");

   fbm_do_state(p);
   pointer_wrap_do_marker(p, "FramebufferManager");

   texture_cache_do_state(p);
   pointer_wrap_do_marker(p, "TextureCache");

   presenter_do_state(p);
   pointer_wrap_do_marker(p, "Presenter");

   bounding_box_do_state(p);
   pointer_wrap_do_marker(p, "Bounding Box");

   widescreen_do_state(p);
   pointer_wrap_do_marker(p, "Widescreen");

   xf_state_do_state(core_system_xf_state(system), p);
   pointer_wrap_do_marker(p, "XFStateManager");

   if (pointer_wrap_is_read(p))
   {
      bp_reload();
      vlm_mark_all_dirty();
   }
}
