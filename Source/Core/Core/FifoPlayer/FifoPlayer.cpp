// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/FifoPlayer/FifoPlayer.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/VertexLoaderBase.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/XFMemory.h"

// We need to include TextureDecoder.h for the texMem array.
// TODO: Move texMem somewhere else so this isn't an issue.
#include "VideoCommon/TextureDecoder.h"

/* False when out of memory */
static bool AddPart(analyzed_frame_info_t* info, enum frame_part_type type, u32 start, u32 end,
                    const CPState& cpmem)
{
  static_assert(std::is_trivially_copyable_v<FramePart>);
  if (info->part_count == info->part_capacity)
  {
    const size_t capacity = info->part_capacity ? info->part_capacity * 2 : 16;
    FramePart* const grown =
        static_cast<FramePart*>(std::realloc(info->parts, capacity * sizeof(FramePart)));
    if (!grown)
      return false;
    info->parts = grown;
    info->part_capacity = capacity;
  }
  FramePart& part = info->parts[info->part_count++];
  part.m_type = type;
  part.m_start = start;
  part.m_end = end;
  new (&part.m_cpmem) CPState(cpmem);
  return true;
}

/* Where a frame's commands change from state to primitive data and back, and its EFB copies:
 * the parts it is played back in */
typedef struct fifo_playback_analyzer
{
  bool start_of_primitives;
  bool end_of_primitives;
  bool efb_copy;
  bool was_primitive;
  CPState cpmem;
} fifo_playback_analyzer_t;

/* One command: its size, 0 where it is not all there */
static u32 AnalyzeCommand(fifo_playback_analyzer_t* analyzer, const u8* data, u32 available)
{
  opcode_command_t cmd;
  bool is_primitive = false, is_copy = false, is_nop = false;
  u32 size = opcode_parse(data, available, &cmd);
  if (size == 0)
    return 0;

  switch (cmd.kind)
  {
  case OPCODE_CP:
    analyzer->cpmem.LoadCPReg(cmd.sub_command, cmd.value);
    break;
  case OPCODE_BP:
    is_copy = cmd.sub_command == BPMEM_TRIGGER_EFB_COPY;
    break;
  case OPCODE_PRIMITIVE:
  {
    const u32 vertices_size =
        cmd.count * VertexLoaderBase::GetVertexSize(analyzer->cpmem.vtx_desc,
                                                    analyzer->cpmem.vtx_attr[cmd.sub_command]);
    if (available - size < vertices_size)
      return 0;
    size += vertices_size;
    is_primitive = true;
    break;
  }
  case OPCODE_NOP:
    is_nop = true;
    break;
  default:
    break;
  }

  analyzer->start_of_primitives = false;
  analyzer->end_of_primitives = false;
  analyzer->efb_copy = false;
  if (!is_nop)
  {
    if (is_primitive && !analyzer->was_primitive)
      analyzer->start_of_primitives = true;
    else if (analyzer->was_primitive && !is_primitive)
      analyzer->end_of_primitives = true;
    else if (is_copy)
      analyzer->efb_copy = true;
    analyzer->was_primitive = is_primitive;
  }
  return size;
}

/* frame_info holds one zeroed entry per frame of file */
static void AnalyzeFrames(fifo_data_file_t* file, analyzed_frame_info_t* frame_info)
{
  fifo_playback_analyzer_t analyzer;
  u32 frame_no;

  analyzer.start_of_primitives = false;
  analyzer.end_of_primitives = false;
  analyzer.efb_copy = false;
  analyzer.was_primitive = false;
  new (&analyzer.cpmem) CPState(file->cp_mem);

  for (frame_no = 0; frame_no < file->num_frames; frame_no++)
  {
    const fdf_frame_t& frame = file->frames[frame_no];
    analyzed_frame_info_t* const analyzed = &frame_info[frame_no];
    u32 offset = 0;
    u32 part_start = 0;
    CPState cpmem;

    while (offset < frame.fifo_data_size)
    {
      const u32 cmd_size =
          AnalyzeCommand(&analyzer, &frame.fifo_data[offset], frame.fifo_data_size - offset);

      if (analyzer.start_of_primitives)
      {
        /* the start of an object's primitive data */
        AddPart(analyzed, FRAME_PART_COMMANDS, part_start, offset, analyzer.cpmem);
        part_start = offset;
        /* copied now: the end of the primitives is only seen at the first command after them,
         * which may change it */
        memcpy((void*)&cpmem, (const void*)&analyzer.cpmem, sizeof(CPState));
      }
      if (analyzer.end_of_primitives)
      {
        /* the end of an object's primitive data, and so of the object */
        AddPart(analyzed, FRAME_PART_PRIMITIVE_DATA, part_start, offset, cpmem);
        part_start = offset;
      }

      offset += cmd_size;

      if (analyzer.efb_copy)
      {
        /* after the offset moved on, so that the command that triggers it is in */
        AddPart(analyzed, FRAME_PART_EFB_COPY, part_start, offset, analyzer.cpmem);
        part_start = offset;
      }
    }

    /* a frame ends with an EFB copy, which brought part_start to its end */
    ASSERT(part_start == frame.fifo_data_size);
    ASSERT(offset == frame.fifo_data_size);
  }
}

static_assert((FDF_XF_MEM_SIZE + FDF_XF_REGS_SIZE) * sizeof(u32) == sizeof(XFMemory),
              "a FIFO log's XF memory and registers are the XFMemory");

bool IsPlayingBackFifologWithBrokenEFBCopies = false;

void fifop_alert_load_error(const fdf_status_t* status, u32 mem1_size, u32 mem2_size)
{
  switch (status->error)
  {
  case FDF_ERROR_EMPTY:
    CriticalAlert("DFF file size is 0; corrupt/incomplete file?");
    break;
  case FDF_ERROR_READ:
    CriticalAlert("Failed to read DFF file.");
    break;
  case FDF_ERROR_MAGIC:
    CriticalAlert("DFF file magic number is incorrect: got %08x, expected %08x", status->got,
                  status->expected);
    break;
  case FDF_ERROR_VERSION:
    CriticalAlert(
        "The DFF's minimum loader version (%u) exceeds the version of this FIFO Player (%u)",
        status->got, status->expected);
    break;
  case FDF_ERROR_MEMORY_SIZE:
    CriticalAlert("Emulated memory size mismatch!\n"
                  "Current: MEM1 %08X (%u MiB), MEM2 %08X (%u MiB)\n"
                  "DFF: MEM1 %08X (%u MiB), MEM2 %08X (%u MiB)",
                  mem1_size, mem1_size / 0x100000, mem2_size, mem2_size / 0x100000,
                  status->mem1_size, status->mem1_size / 0x100000, status->mem2_size,
                  status->mem2_size / 0x100000);
    break;
  default:
    break;
  }
}

static void fifop_free_frame_info(fifo_player_t* fp);
static cpu_state_t fifop_advance_frame(fifo_player_t* fp);
static void fifop_refresh_config(fifo_player_t* fp);
static void fifop_write_frame(fifo_player_t* fp, const fdf_frame_t& frame,
                              const analyzed_frame_info_t& info);
static void fifop_write_frame_part(fifo_player_t* fp, const FramePart& part, u32* next_mem_update,
                                   const fdf_frame_t& frame);
static void fifop_write_all_memory_updates(fifo_player_t* fp);
static void fifop_write_memory(fifo_player_t* fp, const fdf_memory_update_t& memUpdate);
static void fifop_write_fifo(fifo_player_t* fp, const u8* data, u32 start, u32 end);
static void fifop_setup_fifo(fifo_player_t* fp);
static void fifop_clear_efb(fifo_player_t* fp);
static void fifop_load_memory(fifo_player_t* fp);
static void fifop_load_registers(fifo_player_t* fp);
static void fifop_load_texture_memory(fifo_player_t* fp);
static void fifop_write_cp(fifo_player_t* fp, u32 address, u16 value);
static void fifop_write_pi(fifo_player_t* fp, u32 address, u32 value);
static void fifop_flush_wgp(fifo_player_t* fp);
static void fifop_wait_for_gpu_inactive(fifo_player_t* fp);
static void fifop_load_bp_reg(fifo_player_t* fp, u8 reg, u32 value);
static void fifop_load_cp_reg(fifo_player_t* fp, u8 reg, u32 value);
static void fifop_load_xf_reg(fifo_player_t* fp, u16 reg, u32 value);
static void fifop_load_xf_mem16(fifo_player_t* fp, u16 address, const u32* data);
static bool ShouldLoadBP(u8 address);
static bool ShouldLoadXF(u8 reg);
static bool fifop_is_idle_set(const fifo_player_t* fp);
static bool fifop_is_high_watermark_set(const fifo_player_t* fp);

void fifop_construct(fifo_player_t* fp, Core::System* system)
{
  fp->base.kind = CPU_CORE_FIFO_PLAYER;
  fp->system = system;
  fp->loop = true;
  fp->early_memory_updates = false;
  fp->current_frame = 0;
  fp->frame_range_start = 0;
  fp->frame_range_end = 0;
  fp->object_range_start = 0;
  fp->object_range_end = 10000;
  fp->cycles_per_frame = 0;
  fp->elapsed_cycles = 0;
  fp->frame_fifo_size = 0;
  fp->file = nullptr;
  fp->frame_info = nullptr;
  fp->frame_info_count = 0;
  fp->config_changed_callback_id = Config::AddConfigChangedCallback(
      [](void* user) { fifop_refresh_config(static_cast<fifo_player_t*>(user)); }, fp);
  fifop_refresh_config(fp);
}

void fifop_destroy(fifo_player_t* fp)
{
  Config::RemoveConfigChangedCallback(fp->config_changed_callback_id);
  fdf_free(fp->file);
  fifop_free_frame_info(fp);
}

static void fifop_free_frame_info(fifo_player_t* fp)
{
  for (u32 i = 0; i < fp->frame_info_count; i++)
    std::free(fp->frame_info[i].parts);
  std::free(fp->frame_info);
  fp->frame_info = nullptr;
  fp->frame_info_count = 0;
}

bool fifop_open(fifo_player_t* fp, const char* filename)
{
  fifop_close(fp);

  {
    auto& memory = fp->system->GetMemory();
    fdf_status_t status;
    fp->file = fdf_load(filename, memory.ram_size_real, memory.exram_size_real, &status);
    if (!fp->file)
      fifop_alert_load_error(&status, memory.ram_size_real, memory.exram_size_real);
  }

  if (fp->file)
  {
    fifop_free_frame_info(fp);
    const u32 frame_count = fp->file->num_frames;
    fp->frame_info = static_cast<analyzed_frame_info_t*>(
        std::calloc(frame_count ? frame_count : 1, sizeof(analyzed_frame_info_t)));
    if (!fp->frame_info)
    {
      fdf_free(fp->file);
      fp->file = nullptr;
      return false;
    }
    fp->frame_info_count = frame_count;
    AnalyzeFrames(fp->file, fp->frame_info);

    fp->frame_range_end = fp->file->num_frames - 1;
  }

  return (fp->file != nullptr);
}

void fifop_close(fifo_player_t* fp)
{
  fdf_free(fp->file);
  fp->file = nullptr;

  fp->frame_range_start = 0;
  fp->frame_range_end = 0;
}

void fifop_core_init(fifo_player_t* fp)
{
  IsPlayingBackFifologWithBrokenEFBCopies = fdf_has_broken_efb_copies(fp->file);
  // Without this call, we deadlock in initialization in dual core, as the FIFO is disabled and
  // thus fifop_clear_efb(fp)'s call to fifop_wait_for_gpu_inactive(fp) never returns
  cpu_set_stepping(&fp->system->GetCPU(), false);

  fp->current_frame = fp->frame_range_start;
  fifop_load_memory(fp);
}

void fifop_core_shutdown(fifo_player_t* fp)
{
  IsPlayingBackFifologWithBrokenEFBCopies = false;
}

void fifop_core_clear_cache(fifo_player_t* fp)
{
}

void fifop_core_single_step(fifo_player_t* fp)
{
  // NOTE: fifop_advance_frame(fp) will get stuck forever in Dual Core because the FIFO
  //   is disabled by cpu_set_stepping(true) so the frame never gets displayed.
  PanicAlert("Cannot SingleStep the FIFO. Use Frame Advance instead.");
}

void fifop_core_run(fifo_player_t* fp)
{
  cpu_manager_t* const cpu = &fp->system->GetCPU();
  while (cpu_state(cpu) == CPU_STATE_RUNNING)
  {
    switch (fifop_advance_frame(fp))
    {
    case CPU_STATE_POWER_DOWN:
      cpu_break(cpu);
      host_message(HOST_MESSAGE_WM_USER_STOP);
      break;

    case CPU_STATE_STEPPING:
      cpu_break(cpu);
      break;

    case CPU_STATE_RUNNING:
    case CPU_STATE_RUN_JOBS:
      break;
    }
  }
}

static cpu_state_t fifop_advance_frame(fifo_player_t* fp)
{
  if (fp->current_frame > fp->frame_range_end)
  {
    if (!fp->loop)
      return CPU_STATE_POWER_DOWN;

    // When looping, reload the contents of all the BP/CP/CF registers.
    // This ensures that each time the first frame is played back, the state of the
    // GPU is the same for each playback loop.
    fp->current_frame = fp->frame_range_start;
    fifop_load_registers(fp);
    fifop_load_texture_memory(fp);
    fifop_flush_wgp(fp);
  }

  if (fp->early_memory_updates && fp->current_frame == fp->frame_range_start)
    fifop_write_all_memory_updates(fp);

  fifop_write_frame(fp, fp->file->frames[fp->current_frame], fp->frame_info[fp->current_frame]);

  ++fp->current_frame;
  return CPU_STATE_RUNNING;
}

cpu_core_t* fifop_cpu_core(fifo_player_t* fp)
{
  if (!fp->file || fp->file->num_frames == 0)
    return nullptr;

  return &fp->base;
}

static void fifop_refresh_config(fifo_player_t* fp)
{
  fp->loop = Config::Get(Config::MAIN_FIFOPLAYER_LOOP_REPLAY);
  fp->early_memory_updates = Config::Get(Config::MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES);
}

static void fifop_write_frame(fifo_player_t* fp, const fdf_frame_t& frame,
                              const analyzed_frame_info_t& info)
{
  // Core timing information
  video_interface_t* const vi = &fp->system->GetVideoInterface();
  fp->cycles_per_frame = static_cast<u64>(st_ticks_per_second(&fp->system->GetSystemTimers())) *
                         vi_target_refresh_rate_denominator(vi) /
                         vi_target_refresh_rate_numerator(vi);
  fp->elapsed_cycles = 0;
  fp->frame_fifo_size = frame.fifo_data_size;

  u32 memory_update = 0;
  u32 object_num = 0;

  // Skip all memory updates if early memory updates are enabled, as we already wrote them
  if (fp->early_memory_updates)
  {
    memory_update = frame.num_memory_updates;
  }

  for (size_t p = 0; p < info.part_count; p++)
  {
    const FramePart& part = info.parts[p];
    bool show_part;

    if (part.m_type == FRAME_PART_PRIMITIVE_DATA)
    {
      show_part = fp->object_range_start <= object_num && object_num <= fp->object_range_end;
      object_num++;
    }
    else
    {
      // We always include commands and EFB copies, as commands from earlier objects still apply to
      // later ones (games generally do not reconfigure everything for each object)
      show_part = true;
    }

    if (show_part)
      fifop_write_frame_part(fp, part, &memory_update, frame);
  }

  fifop_flush_wgp(fp);
  fifop_wait_for_gpu_inactive(fp);
}

static void fifop_write_frame_part(fifo_player_t* fp, const FramePart& part, u32* next_mem_update,
                                   const fdf_frame_t& frame)
{
  const u8* const data = frame.fifo_data;

  u32 data_start = part.m_start;
  const u32 data_end = part.m_end;

  while (*next_mem_update < frame.num_memory_updates && data_start < data_end)
  {
    const fdf_memory_update_t& memUpdate = frame.memory_updates[*next_mem_update];

    if (memUpdate.fifo_position < data_end)
    {
      if (data_start < memUpdate.fifo_position)
      {
        fifop_write_fifo(fp, data, data_start, memUpdate.fifo_position);
        data_start = memUpdate.fifo_position;
      }

      fifop_write_memory(fp, memUpdate);

      ++*next_mem_update;
    }
    else
    {
      fifop_write_fifo(fp, data, data_start, data_end);
      data_start = data_end;
    }
  }

  if (data_start < data_end)
    fifop_write_fifo(fp, data, data_start, data_end);
}

static void fifop_write_all_memory_updates(fifo_player_t* fp)
{
  ASSERT(fp->file);

  for (u32 frameNum = 0; frameNum < fp->file->num_frames; ++frameNum)
  {
    const fdf_frame_t& frame = fp->file->frames[frameNum];
    for (u32 i = 0; i < frame.num_memory_updates; ++i)
      fifop_write_memory(fp, frame.memory_updates[i]);
  }
}

static void fifop_write_memory(fifo_player_t* fp, const fdf_memory_update_t& memUpdate)
{
  auto& memory = fp->system->GetMemory();
  u8* mem = nullptr;

  if (memUpdate.address & 0x10000000)
    mem = &memory.exram[memUpdate.address & memory.exram_mask];
  else
    mem = &memory.ram[memUpdate.address & memory.ram_mask];

  std::memcpy(mem, memUpdate.data, memUpdate.data_size);
}

static void fifop_write_fifo(fifo_player_t* fp, const u8* data, u32 start, u32 end)
{
  u32 written = start;
  u32 lastBurstEnd = end - 1;

  cpu_manager_t* const cpu = &fp->system->GetCPU();
  auto& core_timing = fp->system->GetCoreTiming();
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();
  auto& ppc_state = fp->system->GetPPCState();

  // Write up to 256 bytes at a time
  while (written < end)
  {
    while (fifop_is_high_watermark_set(fp))
    {
      if (cpu_state(cpu) != CPU_STATE_RUNNING)
        break;
      ct_idle(&core_timing);
      ct_advance(&core_timing);
    }

    u32 burstEnd = std::min(written + 255, lastBurstEnd);

    std::copy(data + written, data + burstEnd, ppc_state.gather_pipe_ptr);
    ppc_state.gather_pipe_ptr += burstEnd - written;
    written = burstEnd;

    gp_fifo_write8(gpfifo, data[written++]);

    // Advance core timing
    u32 elapsedCycles = u32(((u64)written * fp->cycles_per_frame) / fp->frame_fifo_size);
    u32 cyclesUsed = elapsedCycles - fp->elapsed_cycles;
    fp->elapsed_cycles = elapsedCycles;

    ppc_state.downcount -= cyclesUsed;
    ct_advance(&core_timing);
  }
}

static void fifop_setup_fifo(fifo_player_t* fp)
{
  fifop_write_cp(fp, CP_CTRL_REGISTER, 0);   // disable read, BP, interrupts
  fifop_write_cp(fp, CP_CLEAR_REGISTER, 7);  // clear overflow, underflow, metrics

  const fdf_frame_t& frame = fp->file->frames[fp->current_frame];

  // Set fifo bounds
  fifop_write_cp(fp, CP_FIFO_BASE_LO, frame.fifo_start);
  fifop_write_cp(fp, CP_FIFO_BASE_HI, frame.fifo_start >> 16);
  fifop_write_cp(fp, CP_FIFO_END_LO, frame.fifo_end);
  fifop_write_cp(fp, CP_FIFO_END_HI, frame.fifo_end >> 16);

  // Set watermarks, high at 75%, low at 0%
  u32 hi_watermark = (frame.fifo_end - frame.fifo_start) * 3 / 4;
  fifop_write_cp(fp, CP_FIFO_HI_WATERMARK_LO, hi_watermark);
  fifop_write_cp(fp, CP_FIFO_HI_WATERMARK_HI, hi_watermark >> 16);
  fifop_write_cp(fp, CP_FIFO_LO_WATERMARK_LO, 0);
  fifop_write_cp(fp, CP_FIFO_LO_WATERMARK_HI, 0);

  // Set R/W pointers to fifo start
  fifop_write_cp(fp, CP_FIFO_RW_DISTANCE_LO, 0);
  fifop_write_cp(fp, CP_FIFO_RW_DISTANCE_HI, 0);
  fifop_write_cp(fp, CP_FIFO_WRITE_POINTER_LO, frame.fifo_start);
  fifop_write_cp(fp, CP_FIFO_WRITE_POINTER_HI, frame.fifo_start >> 16);
  fifop_write_cp(fp, CP_FIFO_READ_POINTER_LO, frame.fifo_start);
  fifop_write_cp(fp, CP_FIFO_READ_POINTER_HI, frame.fifo_start >> 16);

  // Set fifo bounds
  fifop_write_pi(fp, PI_FIFO_BASE, frame.fifo_start);
  fifop_write_pi(fp, PI_FIFO_END, frame.fifo_end);

  // Set write pointer
  fifop_write_pi(fp, PI_FIFO_WPTR, frame.fifo_start);
  fifop_flush_wgp(fp);
  fifop_write_pi(fp, PI_FIFO_WPTR, frame.fifo_start);

  fifop_write_cp(fp, CP_CTRL_REGISTER, 17);  // enable read & GP link
}

static void fifop_clear_efb(fifo_player_t* fp)
{
  // Trigger a bogus EFB copy to clear the screen
  // The target address is 0, and there shouldn't be anything there,
  // but even if there is it should be loaded in by LoadTextureMemory afterwards
  X10Y10 tl = bpmem.copyTexSrcXY;
  tl.x = 0;
  tl.y = 0;
  fifop_load_bp_reg(fp, BPMEM_EFB_TL, tl.hex);
  X10Y10 wh = bpmem.copyTexSrcWH;
  wh.x = EFB_WIDTH - 1;
  wh.y = EFB_HEIGHT - 1;
  fifop_load_bp_reg(fp, BPMEM_EFB_WH, wh.hex);
  fifop_load_bp_reg(fp, BPMEM_EFB_STRIDE, 0x140);
  // The clear color and Z value have already been loaded via fifop_load_registers(fp)
  fifop_load_bp_reg(fp, BPMEM_EFB_ADDR, 0);
  UPE_Copy copy = bpmem.triggerEFBCopy;
  copy.clamp_top = false;
  copy.clamp_bottom = false;
  copy.unknown_bit = false;
  copy.target_pixel_format = static_cast<u32>(EFBCopyFormat::RGBA8) << 1;
  copy.gamma = GammaCorrection::Gamma1_0;
  copy.half_scale = false;
  copy.scale_invert = false;
  copy.clear = true;
  copy.frame_to_field = FrameToField::Progressive;
  copy.copy_to_xfb = false;
  copy.intensity_fmt = false;
  copy.auto_conv = false;
  fifop_load_bp_reg(fp, BPMEM_TRIGGER_EFB_COPY, copy.Hex);
  // Restore existing data - this only works at the start of the fifolog.
  // In practice most fifologs probably explicitly specify the size each time, but this is still
  // probably a good idea.
  fifop_load_bp_reg(fp, BPMEM_EFB_TL, fp->file->bp_mem[BPMEM_EFB_TL]);
  fifop_load_bp_reg(fp, BPMEM_EFB_WH, fp->file->bp_mem[BPMEM_EFB_WH]);
  fifop_load_bp_reg(fp, BPMEM_EFB_STRIDE, fp->file->bp_mem[BPMEM_EFB_STRIDE]);
  fifop_load_bp_reg(fp, BPMEM_EFB_ADDR, fp->file->bp_mem[BPMEM_EFB_ADDR]);
  // Wait for the EFB copy to finish.  That way, the EFB copy (which will be performed at a later
  // time) won't clobber any memory updates.
  fifop_flush_wgp(fp);
  fifop_wait_for_gpu_inactive(fp);
}

static void fifop_load_memory(fifo_player_t* fp)
{
  auto& ppc_state = fp->system->GetPPCState();

  UReg_MSR newMSR;
  newMSR.DR = 1;
  newMSR.IR = 1;
  ppc_state.msr.Hex = newMSR.Hex;
  ppc_state.spr[SPR_IBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_IBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT0U] = 0x80001fff;
  ppc_state.spr[SPR_DBAT0L] = 0x00000002;
  ppc_state.spr[SPR_DBAT1U] = 0xc0001fff;
  ppc_state.spr[SPR_DBAT1L] = 0x0000002a;
  if (fdf_is_wii(fp->file))
  {
    ppc_state.spr[SPR_IBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_IBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT4U] = 0x90001fff;
    ppc_state.spr[SPR_DBAT4L] = 0x10000002;
    ppc_state.spr[SPR_DBAT5U] = 0xd0001fff;
    ppc_state.spr[SPR_DBAT5L] = 0x1000002a;
    HID4(ppc_state).SBE = 1;
  }

  ppc_msr_updated(fp->system->GetPowerPC());

  auto& mmu = fp->system->GetMMU();
  mmu_dbat_updated(&mmu, true);
  mmu_ibat_updated(&mmu, true);

  fifop_setup_fifo(fp);
  fifop_load_registers(fp);
  fifop_clear_efb(fp);
  fifop_load_texture_memory(fp);
  fifop_flush_wgp(fp);
}

static void fifop_load_registers(fifo_player_t* fp)
{
  const u32* regs = fp->file->bp_mem;
  for (int i = 0; i < FDF_BP_MEM_SIZE; ++i)
  {
    if (ShouldLoadBP(i))
      fifop_load_bp_reg(fp, i, regs[i]);
  }

  regs = fp->file->cp_mem;
  fifop_load_cp_reg(fp, MATINDEX_A, regs[MATINDEX_A]);
  fifop_load_cp_reg(fp, MATINDEX_B, regs[MATINDEX_B]);
  fifop_load_cp_reg(fp, VCD_LO, regs[VCD_LO]);
  fifop_load_cp_reg(fp, VCD_HI, regs[VCD_HI]);

  for (int i = 0; i < CP_NUM_VAT_REG; ++i)
  {
    fifop_load_cp_reg(fp, CP_VAT_REG_A + i, regs[CP_VAT_REG_A + i]);
    fifop_load_cp_reg(fp, CP_VAT_REG_B + i, regs[CP_VAT_REG_B + i]);
    fifop_load_cp_reg(fp, CP_VAT_REG_C + i, regs[CP_VAT_REG_C + i]);
  }

  for (int i = 0; i < CP_NUM_ARRAYS; ++i)
  {
    fifop_load_cp_reg(fp, ARRAY_BASE + i, regs[ARRAY_BASE + i]);
    fifop_load_cp_reg(fp, ARRAY_STRIDE + i, regs[ARRAY_STRIDE + i]);
  }

  regs = fp->file->xf_mem;
  for (int i = 0; i < FDF_XF_MEM_SIZE; i += 16)
    fifop_load_xf_mem16(fp, i, &regs[i]);

  regs = fp->file->xf_regs;
  for (int i = 0; i < FDF_XF_REGS_SIZE; ++i)
  {
    if (ShouldLoadXF(i))
      fifop_load_xf_reg(fp, i, regs[i]);
  }
}

static void fifop_load_texture_memory(fifo_player_t* fp)
{
  static_assert(static_cast<size_t>(TMEM_SIZE) == static_cast<size_t>(FDF_TEX_MEM_SIZE),
                "TMEM_SIZE matches the size of texture memory in a FIFO log");
  /* what the file has of it, the rest zero */
  if (fp->file->tex_mem_size)
    std::memcpy(s_tex_mem, fp->file->tex_mem, fp->file->tex_mem_size);
  std::memset(s_tex_mem + fp->file->tex_mem_size, 0, FDF_TEX_MEM_SIZE - fp->file->tex_mem_size);
}

static void fifop_write_cp(fifo_player_t* fp, u32 address, u16 value)
{
  mmu_write_u16(&fp->system->GetMMU(), value, 0xCC000000 | address);
}

static void fifop_write_pi(fifo_player_t* fp, u32 address, u32 value)
{
  mmu_write_u32(&fp->system->GetMMU(), value, 0xCC003000 | address);
}

static void fifop_flush_wgp(fifo_player_t* fp)
{
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();

  // Send 31 0s through the WGP
  for (int i = 0; i < 7; ++i)
    gp_fifo_write32(gpfifo, 0);
  gp_fifo_write16(gpfifo, 0);
  gp_fifo_write8(gpfifo, 0);

  gp_fifo_reset_gather_pipe(gpfifo);
}

static void fifop_wait_for_gpu_inactive(fifo_player_t* fp)
{
  auto& core_timing = fp->system->GetCoreTiming();
  cpu_manager_t* const cpu = &fp->system->GetCPU();

  // Idle while the GPU is active, and not once the CPU is asked to stop running: a pause (a
  // savestate, say) waits for this thread while the GPU loop it would wait for is held with it.
  while (!fifop_is_idle_set(fp) && cpu_state(cpu) == CPU_STATE_RUNNING)
  {
    ct_idle(&core_timing);
    ct_advance(&core_timing);
  }
}

static void fifop_load_bp_reg(fifo_player_t* fp, u8 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();

  gp_fifo_write8(gpfifo, 0x61);  // load BP reg

  u32 cmd = (reg << 24) & 0xff000000;
  cmd |= (value & 0x00ffffff);
  gp_fifo_write32(gpfifo, cmd);
}

static void fifop_load_cp_reg(fifo_player_t* fp, u8 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();

  gp_fifo_write8(gpfifo, 0x08);  // load CP reg
  gp_fifo_write8(gpfifo, reg);
  gp_fifo_write32(gpfifo, value);
}

static void fifop_load_xf_reg(fifo_player_t* fp, u16 reg, u32 value)
{
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();

  gp_fifo_write8(gpfifo, 0x10);                      // load XF reg
  gp_fifo_write32(gpfifo, (reg & 0x0fff) | 0x1000);  // load 4 bytes into reg
  gp_fifo_write32(gpfifo, value);
}

static void fifop_load_xf_mem16(fifo_player_t* fp, u16 address, const u32* data)
{
  gp_fifo_t* const gpfifo = &fp->system->GetGPFifo();

  // Loads 16 * 4 bytes in xf memory starting at address
  gp_fifo_write8(gpfifo, 0x10);                              // load XF reg
  gp_fifo_write32(gpfifo, 0x000f0000 | (address & 0xffff));  // load 16 * 4 bytes into address
  for (int i = 0; i < 16; ++i)
    gp_fifo_write32(gpfifo, data[i]);
}

static bool ShouldLoadBP(u8 address)
{
  switch (address)
  {
  case BPMEM_SETDRAWDONE:
  case BPMEM_PE_TOKEN_ID:
  case BPMEM_PE_TOKEN_INT_ID:
  case BPMEM_TRIGGER_EFB_COPY:
  case BPMEM_LOADTLUT1:
  case BPMEM_PRELOAD_MODE:
  case BPMEM_PERF1:
    return false;
  default:
    return true;
  }
}

static bool ShouldLoadXF(u8 reg)
{
  // Ignore unknown addresses
  u16 address = reg + 0x1000;
  return !(address == XFMEM_UNKNOWN_1007 ||
           (address >= XFMEM_UNKNOWN_GROUP_1_START && address <= XFMEM_UNKNOWN_GROUP_1_END) ||
           (address >= XFMEM_UNKNOWN_GROUP_2_START && address <= XFMEM_UNKNOWN_GROUP_2_END) ||
           (address >= XFMEM_UNKNOWN_GROUP_3_START && address <= XFMEM_UNKNOWN_GROUP_3_END));
}

static bool fifop_is_idle_set(const fifo_player_t* fp)
{
  cp_status_reg_t status;
  status.Hex = mmu_read_u16(&fp->system->GetMMU(), 0xCC000000 | CP_STATUS_REGISTER);
  return status.CommandIdle;
}

static bool fifop_is_high_watermark_set(const fifo_player_t* fp)
{
  cp_status_reg_t status;
  status.Hex = mmu_read_u16(&fp->system->GetMMU(), 0xCC000000 | CP_STATUS_REGISTER);
  return status.OverflowHiWatermark;
}
