// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/VideoState.h"

#include "Common/PointerWrap.h"
#include "Core/System.h"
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
#include "VideoCommon/TextureCacheBase.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/Widescreen.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

void VideoCommon_DoState(pointer_wrap_t* p)
{
  bool software = false;
  pointer_wrap_do_bool(p, &software);

  if (pointer_wrap_is_read(p) && software == true)
  {
    // change mode to abort load of incompatible save state.
    p->mode = POINTER_WRAP_VERIFY;
  }

  // BP Memory
  POINTER_WRAP_DO(p, bpmem);
  pointer_wrap_do_marker(p, "BP Memory");

  // CP Memory
  // We don't save g_preprocess_cp_state separately because the GPU should be
  // synced around state save/load.
  POINTER_WRAP_DO(p, g_main_cp_state);
  pointer_wrap_do_marker(p, "CP Memory");
  if (pointer_wrap_is_read(p))
    g_preprocess_cp_state = g_main_cp_state;

  // XF Memory
  POINTER_WRAP_DO(p, xfmem);
  pointer_wrap_do_marker(p, "XF Memory");

  // Texture decoder
  pointer_wrap_do(p, s_tex_mem, sizeof(s_tex_mem));
  pointer_wrap_do_marker(p, "texMem");

  // TMEM
  TMEM::DoState(p);
  pointer_wrap_do_marker(p, "TMEM");

  // FIFO
  auto& system = Core::System::GetInstance();
  fifo_do_state(&system.GetFifo(), p);
  pointer_wrap_do_marker(p, "Fifo");

  cp_do_state(&system.GetCommandProcessor(), p);
  pointer_wrap_do_marker(p, "CommandProcessor");

  pe_do_state(&system.GetPixelEngine(), p);
  pointer_wrap_do_marker(p, "PixelEngine");

  // the old way of replaying current bpmem as writes to push side effects to pixel shader manager
  // doesn't really work.
  psm_do_state(&system.GetPixelShaderManager(), p);
  pointer_wrap_do_marker(p, "PixelShaderManager");

  vsm_do_state(&system.GetVertexShaderManager(), p);
  pointer_wrap_do_marker(p, "VertexShaderManager");

  gsm_do_state(&system.GetGeometryShaderManager(), p);
  pointer_wrap_do_marker(p, "GeometryShaderManager");

  g_vertex_manager->DoState(p);
  pointer_wrap_do_marker(p, "VertexManager");

  g_framebuffer_manager->DoState(p);
  pointer_wrap_do_marker(p, "FramebufferManager");

  g_texture_cache->DoState(p);
  pointer_wrap_do_marker(p, "TextureCache");

  g_presenter->DoState(p);
  pointer_wrap_do_marker(p, "Presenter");

  g_bounding_box->DoState(p);
  pointer_wrap_do_marker(p, "Bounding Box");

  g_widescreen->DoState(p);
  pointer_wrap_do_marker(p, "Widescreen");

  xf_state_do_state(&system.GetXFState(), p);
  pointer_wrap_do_marker(p, "XFStateManager");

  // Refresh state.
  if (pointer_wrap_is_read(p))
  {
    // Inform backend of new state from registers.
    BPReload();
    VertexLoaderManager::MarkAllDirty();
  }
}
