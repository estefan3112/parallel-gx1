// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// DL facts:
//  Ikaruga uses (nearly) NO display lists!
//  Zelda WW uses TONS of display lists
//  Zelda TP uses almost 100% display lists except menus (we like this!)
//  Super Mario Galaxy has nearly all geometry and more than half of the state in DLs (great!)

// Note that it IS NOT GENERALLY POSSIBLE to precompile display lists! You can compile them as they
// are while interpreting them, and hope that the vertex format doesn't change, though, if you do
// it right when they are called. The reason is that the vertex format affects the sizes of the
// vertices.

#include "VideoCommon/OpcodeDecoding.h"

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/VertexLoaderBase.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

typedef struct opcode_run
{
  u32 cycles;
  bool in_display_list;
} opcode_run_t;

static u32 opcode_run_main(const u8* data, u32 available, opcode_run_t* run);
static u32 opcode_run_preprocess(const u8* data, u32 available, opcode_run_t* run);

static DOLPHIN_FORCE_INLINE void opcode_cp(u8 command, u32 value, bool preprocess)
{
  const u8 sub_command = command & CP_COMMAND_MASK;
  if (!preprocess)
  {
    if (sub_command == MATINDEX_A)
    {
      VertexLoaderManager::g_needs_cp_xf_consistency_check = true;
      xf_state_set_tex_matrix_changed_a(&Core::System::GetInstance().GetXFState(), value);
    }
    else if (sub_command == MATINDEX_B)
    {
      VertexLoaderManager::g_needs_cp_xf_consistency_check = true;
      xf_state_set_tex_matrix_changed_b(&Core::System::GetInstance().GetXFState(), value);
    }
    else if (sub_command == VCD_LO || sub_command == VCD_HI)
    {
      VertexLoaderManager::g_main_vat_dirty = 0xFF;
      VertexLoaderManager::g_bases_dirty = true;
      VertexLoaderManager::g_needs_cp_xf_consistency_check = true;
    }
    else if (sub_command == CP_VAT_REG_A || sub_command == CP_VAT_REG_B ||
             sub_command == CP_VAT_REG_C)
    {
      VertexLoaderManager::g_main_vat_dirty |= COMMON_BIT(command & CP_VAT_MASK);
      VertexLoaderManager::g_needs_cp_xf_consistency_check = true;
    }
    else if (sub_command == ARRAY_BASE)
    {
      VertexLoaderManager::g_bases_dirty = true;
    }
    cp_state_load(&g_main_cp_state, command, value);
  }
  else
  {
    if (sub_command == VCD_LO || sub_command == VCD_HI)
    {
      VertexLoaderManager::g_preprocess_vat_dirty = 0xFF;
    }
    else if (sub_command == CP_VAT_REG_A || sub_command == CP_VAT_REG_B ||
             sub_command == CP_VAT_REG_C)
    {
      VertexLoaderManager::g_preprocess_vat_dirty |= COMMON_BIT(command & CP_VAT_MASK);
    }
    cp_state_load(&g_preprocess_cp_state, command, value);
  }
}

/* Not inlined: it runs the list's commands, which may call another */
static void opcode_display_list(u32 address, u32 size, bool preprocess, opcode_run_t* run)
{
  Core::System& system = Core::System::GetInstance();
  const u8* start_address;

  if (run->in_display_list)
  {
    WARN_LOG(VIDEO, "recursive display list detected");
    return;
  }
  run->in_display_list = true;

  if (preprocess)
  {
    start_address = mem_get_pointer_for_range(&system.GetMemory(), address, size);
    fifo_push_aux_buffer(&system.GetFifo(), start_address, size);
    if (start_address)
      opcode_run_preprocess(start_address, size, run);
  }
  else
  {
    fifo_manager_t* const fifo = &system.GetFifo();
    if (fifo_use_deterministic_gpu_thread(fifo))
      start_address = (const u8*)fifo_pop_aux_buffer(fifo, size);
    else
      start_address = mem_get_pointer_for_range(&system.GetMemory(), address, size);
    /* the range may not be in memory */
    if (start_address)
      opcode_run_main(start_address, size, run);
  }

  run->in_display_list = false;
}

static void opcode_unknown(u8 opcode, const u8* data, bool preprocess, opcode_run_t* run)
{
  if (opcode == GX_CMD_UNKNOWN_METRICS)
  {
    /* one game calls it and checks the metrics registers after */
    run->cycles += 6;
    DEBUG_LOG(VIDEO, "GX 0x44");
  }
  else if (opcode == GX_CMD_INVL_VC)
  {
    /* invalidates the vertex cache */
    run->cycles += 6;
    DEBUG_LOG(VIDEO, "Invalidate (vertex cache?)");
  }
  else
  {
    cp_handle_unknown_opcode(&Core::System::GetInstance().GetCommandProcessor(), opcode, data,
                             preprocess);
    run->cycles += 1;
  }
}

/* The commands from @data, @available bytes there, as far as whole ones go: how many bytes they
 * were. @preprocess is a constant in each caller. */
static DOLPHIN_FORCE_INLINE u32 opcode_run_body(const u8* data, u32 available, bool preprocess,
                                                opcode_run_t* run)
{
  u32 size = 0;
  while (size < available)
  {
    opcode_command_t cmd;
    u32 command_size = opcode_parse(&data[size], available - size, &cmd);
    if (command_size == 0)
      break;

    switch (cmd.kind)
    {
    case OPCODE_NOP:
      /* nop streams are scanned over slowly */
      run->cycles += 6 * cmd.count;
      break;

    case OPCODE_CP:
      run->cycles += 12;
      opcode_cp(cmd.sub_command, cmd.value, preprocess);
      break;

    case OPCODE_XF:
      run->cycles += 18 + 6 * cmd.count;
      if (!preprocess)
        LoadXFReg(cmd.address, (u8)cmd.count, cmd.data);
      break;

    case OPCODE_INDEXED:
      run->cycles += 6;
      if (preprocess)
        PreprocessIndexedXF((CPArray)cmd.array, cmd.index, cmd.address, (u8)cmd.count);
      else
        LoadIndexedXF((CPArray)cmd.array, cmd.index, cmd.address, (u8)cmd.count);
      break;

    case OPCODE_DISPLAY_LIST:
      run->cycles += 6;
      opcode_display_list(cmd.value, cmd.count, preprocess, run);
      break;

    case OPCODE_BP:
      run->cycles += 12;
      if (preprocess)
        LoadBPRegPreprocess(cmd.sub_command, cmd.value, run->cycles);
      else
        LoadBPReg(cmd.sub_command, cmd.value, run->cycles);
      break;

    case OPCODE_PRIMITIVE:
    {
      const VertexLoaderBase* const loader =
          preprocess ? VertexLoaderManager::RefreshLoader<true>(cmd.sub_command) :
                       VertexLoaderManager::RefreshLoader<false>(cmd.sub_command);
      const u32 vertex_size = loader->m_vertex_size;
      const u32 vertices_size = cmd.count * vertex_size;
      const OpcodeDecoder::Primitive primitive = (OpcodeDecoder::Primitive)cmd.primitive;
      u32 bytes;
      if (available - size < command_size + vertices_size)
        return size;
      bytes = preprocess ?
                  VertexLoaderManager::RunVertices<true>(cmd.sub_command, primitive, cmd.count,
                                                         cmd.data) :
                  VertexLoaderManager::RunVertices<false>(cmd.sub_command, primitive, cmd.count,
                                                          cmd.data);
      ASSERT(bytes == vertices_size);
      (void)bytes;
      command_size += vertices_size;
      /* 4 GPU ticks per vertex, 3 CPU ticks per GPU tick */
      run->cycles += cmd.count * 4 * 3 + 6;
      break;
    }

    case OPCODE_UNKNOWN:
      opcode_unknown(cmd.sub_command, cmd.data, preprocess, run);
      break;
    }

    size += command_size;
  }
  return size;
}

static u32 opcode_run_main(const u8* data, u32 available, opcode_run_t* run)
{
  return opcode_run_body(data, available, false, run);
}

static u32 opcode_run_preprocess(const u8* data, u32 available, opcode_run_t* run)
{
  return opcode_run_body(data, available, true, run);
}

u8* opcode_decoder_run_fifo(u8* src, u8* end, u32* cycles)
{
  opcode_run_t run;
  u32 size;
  run.cycles = 0;
  run.in_display_list = false;
  size = opcode_run_main(src, (u32)(end - src), &run);
  if (cycles)
    *cycles = run.cycles;
  return src + size;
}

u8* opcode_decoder_preprocess_fifo(u8* src, u8* end)
{
  opcode_run_t run;
  u32 size;
  run.cycles = 0;
  run.in_display_list = false;
  size = opcode_run_preprocess(src, (u32)(end - src), &run);
  return src + size;
}

void opcode_decoder_start_preprocessing(void)
{
  g_preprocess_cp_state = g_main_cp_state;
  VertexLoaderManager::MarkAllDirty();
}

void video_fifo_ran_dry(void)
{
  g_vertex_manager->Flush();
  g_framebuffer_manager->RefreshPeekCache();
}
