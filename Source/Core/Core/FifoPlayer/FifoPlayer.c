/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/FifoPlayer/FifoPlayer.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/VertexLoader.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/XFMemory.h"

/* a log's registers and texture memory are as the GPU has them: a negative array size where not */
typedef char fifop_xf_is_the_logs[
      (FDF_XF_MEM_SIZE + FDF_XF_REGS_SIZE) * sizeof(u32) == sizeof(XFMemory) ? 1 : -1];
typedef char fifop_tmem_is_the_logs[(size_t)TMEM_SIZE == (size_t)FDF_TEX_MEM_SIZE ? 1 : -1];

/* The most that is written at a time: the gather pipe has room for it (GPFifo.h) */
#define FIFOP_BURST_SIZE 256u

bool IsPlayingBackFifologWithBrokenEFBCopies = false;

/* ---- The parts a frame is played back in: its commands change from state to primitive data and
 * back, and it has EFB copies */

/* False when out of memory */
static bool add_part(analyzed_frame_info_t *info, enum frame_part_type type, u32 start, u32 end)
{
   frame_part_t *part;
   if (info->part_count == info->part_capacity)
   {
      const size_t capacity     = info->part_capacity ? info->part_capacity * 2 : 16;
      frame_part_t *const grown = (frame_part_t*)realloc(info->parts, capacity * sizeof(*grown));
      if (!grown)
         return false;
      info->parts         = grown;
      info->part_capacity = capacity;
   }
   part        = &info->parts[info->part_count++];
   part->type  = type;
   part->start = start;
   part->end   = end;
   return true;
}

/* One command: its size, 0 where it is not all there */
static u32 parse_command(CPState *cpmem, const u8 *data, u32 available, opcode_command_t *cmd)
{
   u32 size = opcode_parse(data, available, cmd);
   if (size == 0)
      return 0;
   if (cmd->kind == OPCODE_CP)
      cp_state_load(cpmem, cmd->sub_command, cmd->value);
   else if (cmd->kind == OPCODE_PRIMITIVE)
   {
      const u32 vertices_size = cmd->count * vertex_loader_get_vertex_size(cpmem->vtx_desc,
            &cpmem->vtx_attr[cmd->sub_command]);
      if (available - size < vertices_size)
         return 0;
      size += vertices_size;
   }
   return size;
}

/* False when out of memory. The CP's state goes on from frame to frame. */
static bool analyze_frame(CPState *cpmem, const fdf_frame_t *frame, u32 number,
      analyzed_frame_info_t *info)
{
   bool in_primitives = false;
   u32 offset         = 0;
   u32 part_start     = 0;

   while (offset < frame->fifo_data_size)
   {
      opcode_command_t cmd;
      const u32 size =
            parse_command(cpmem, &frame->fifo_data[offset], frame->fifo_data_size - offset, &cmd);
      if (size == 0)
      {
         /* what follows would be taken for the rest of it */
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "FIFO log: frame %u ends within a command, at %u of %u bytes", (unsigned)number,
               (unsigned)offset, (unsigned)frame->fifo_data_size);
         break;
      }
      if (cmd.kind != OPCODE_NOP)
      {
         const bool is_primitive = cmd.kind == OPCODE_PRIMITIVE;
         if (is_primitive != in_primitives)
         {
            /* an object's primitive data starts, or ends and with it the object */
            if (!add_part(info, is_primitive ? FRAME_PART_COMMANDS : FRAME_PART_PRIMITIVE_DATA,
                     part_start, offset))
               return false;
            part_start    = offset;
            in_primitives = is_primitive;
         }
         if (cmd.kind == OPCODE_BP && cmd.sub_command == BPMEM_TRIGGER_EFB_COPY)
         {
            /* with the command that triggers it */
            if (!add_part(info, FRAME_PART_EFB_COPY, part_start, offset + size))
               return false;
            part_start = offset + size;
         }
      }
      offset += size;
   }
   /* a frame ends with an EFB copy as they are recorded, and otherwise with what is left */
   return part_start == offset
         || add_part(info, in_primitives ? FRAME_PART_PRIMITIVE_DATA : FRAME_PART_COMMANDS,
               part_start, offset);
}

static void free_frame_info(fifo_player_t *fp)
{
   u32 i;
   for (i = 0; i < fp->frame_info_count; i++)
      free(fp->frame_info[i].parts);
   free(fp->frame_info);
   fp->frame_info       = NULL;
   fp->frame_info_count = 0;
}

static bool analyze_frames(fifo_player_t *fp)
{
   const fifo_data_file_t *const file = fp->file;
   CPState cpmem;
   u32 i;

   fp->frame_info = (analyzed_frame_info_t*)calloc(file->num_frames ? file->num_frames : 1,
         sizeof(*fp->frame_info));
   if (!fp->frame_info)
      return false;
   fp->frame_info_count = file->num_frames;
   cp_state_from_registers(&cpmem, file->cp_mem);
   for (i = 0; i < file->num_frames; i++)
   {
      if (!analyze_frame(&cpmem, &file->frames[i], i, &fp->frame_info[i]))
         return false;
   }
   return true;
}

/* ---- The log */

static void fifop_refresh_config(void *user)
{
   fifo_player_t *const fp  = (fifo_player_t*)user;
   fp->loop                 = config_get_bool(&MAIN_FIFOPLAYER_LOOP_REPLAY);
   fp->early_memory_updates = config_get_bool(&MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES);
}

void fifop_construct(fifo_player_t *fp, core_system_t *system)
{
   memset(fp, 0, sizeof(*fp));
   fp->base.kind                  = CPU_CORE_FIFO_PLAYER;
   fp->system                     = system;
   fp->object_range_end           = 0xffffffffu;
   fp->config_changed_callback_id = common_config_add_callback(fifop_refresh_config, fp);
   fifop_refresh_config(fp);
}

void fifop_destroy(fifo_player_t *fp)
{
   common_config_remove_callback(fp->config_changed_callback_id);
   fifop_close(fp);
}

bool fifop_open(fifo_player_t *fp, const char *filename)
{
   const memory_manager_t *const memory = core_system_memory(fp->system);
   fdf_status_t status;

   fifop_close(fp);
   fp->file = fdf_load(filename, memory->ram_size_real, memory->exram_size_real, &status);
   if (!fp->file)
   {
      fdf_alert_load_error(&status, memory->ram_size_real, memory->exram_size_real);
      return false;
   }
   if (!analyze_frames(fp))
   {
      fifop_close(fp);
      return false;
   }
   if (fp->file->num_frames)
      fp->frame_range_end = fp->file->num_frames - 1;
   return true;
}

void fifop_close(fifo_player_t *fp)
{
   fdf_free(fp->file);
   fp->file = NULL;
   free_frame_info(fp);
   fp->frame_range_start = 0;
   fp->frame_range_end   = 0;
}

cpu_core_t *fifop_cpu_core(fifo_player_t *fp)
{
   return fifop_is_running_with_fake_vi_updates(fp) ? &fp->base : NULL;
}

/* ---- To the hardware, as the CPU would write it */

static void write_cp(fifo_player_t *fp, u32 address, u16 value)
{
   mmu_write_u16(core_system_mmu(fp->system), value, 0xCC000000 | address);
}

/* A register of two halves, the lower one first */
static void write_cp_halves(fifo_player_t *fp, u32 address_lo, u32 address_hi, u32 value)
{
   write_cp(fp, address_lo, (u16)value);
   write_cp(fp, address_hi, (u16)(value >> 16));
}

static void write_pi(fifo_player_t *fp, u32 address, u32 value)
{
   mmu_write_u32(core_system_mmu(fp->system), value, 0xCC003000 | address);
}

static cp_status_reg_t read_cp_status(const fifo_player_t *fp)
{
   cp_status_reg_t status;
   status.Hex = mmu_read_u16(core_system_mmu(fp->system), 0xCC000000 | CP_STATUS_REGISTER);
   return status;
}

/* The write gather pipe sends whole blocks: 31 zeros get out what is in it */
static void flush_gather_pipe(fifo_player_t *fp)
{
   gp_fifo_t *const pipe = core_system_gp_fifo(fp->system);
   int i;
   for (i = 0; i < 7; i++)
      gp_fifo_write32(pipe, 0);
   gp_fifo_write16(pipe, 0);
   gp_fifo_write8(pipe, 0);
   gp_fifo_reset_gather_pipe(pipe);
}

/* Idles while the GPU is active, but not once the CPU is asked to stop running: a pause (a
 * savestate, say) waits for this thread while the GPU loop it would wait for is held with it. */
static void wait_for_gpu(fifo_player_t *fp)
{
   core_timing_t *const timing = core_system_timing(fp->system);
   cpu_manager_t *const cpu    = core_system_cpu(fp->system);
   while (!read_cp_status(fp).CommandIdle && cpu_state(cpu) == CPU_STATE_RUNNING)
   {
      ct_idle(timing);
      ct_advance(timing);
   }
}

static void load_bp_reg(gp_fifo_t *pipe, u32 reg, u32 value)
{
   gp_fifo_write8(pipe, GX_LOAD_BP_REG);
   gp_fifo_write32(pipe, reg << 24 | (value & 0x00ffffff));
}

static void load_cp_reg(gp_fifo_t *pipe, const u32 *regs, u32 reg)
{
   gp_fifo_write8(pipe, GX_LOAD_CP_REG);
   gp_fifo_write8(pipe, (u8)reg);
   gp_fifo_write32(pipe, regs[reg]);
}

/* count words from address on */
static void load_xf(gp_fifo_t *pipe, u32 address, const u32 *data, u32 count)
{
   u32 i;
   gp_fifo_write8(pipe, GX_LOAD_XF_REG);
   gp_fifo_write32(pipe, (count - 1) << 16 | address);
   for (i = 0; i < count; i++)
      gp_fifo_write32(pipe, data[i]);
}

/* ---- The state a log starts from */

/* Those that do something when they are written, and are no state */
static bool is_bp_state(u32 reg)
{
   switch (reg)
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

static bool is_known_xf_reg(u32 address)
{
   return address != XFMEM_UNKNOWN_1007
         && !(address >= XFMEM_UNKNOWN_GROUP_1_START && address <= XFMEM_UNKNOWN_GROUP_1_END)
         && !(address >= XFMEM_UNKNOWN_GROUP_2_START && address <= XFMEM_UNKNOWN_GROUP_2_END)
         && !(address >= XFMEM_UNKNOWN_GROUP_3_START && address <= XFMEM_UNKNOWN_GROUP_3_END);
}

static void load_registers(fifo_player_t *fp)
{
   const fifo_data_file_t *const file = fp->file;
   gp_fifo_t *const pipe              = core_system_gp_fifo(fp->system);
   u32 i;

   for (i = 0; i < FDF_BP_MEM_SIZE; i++)
   {
      if (is_bp_state(i))
         load_bp_reg(pipe, i, file->bp_mem[i]);
   }

   load_cp_reg(pipe, file->cp_mem, MATINDEX_A);
   load_cp_reg(pipe, file->cp_mem, MATINDEX_B);
   load_cp_reg(pipe, file->cp_mem, VCD_LO);
   load_cp_reg(pipe, file->cp_mem, VCD_HI);
   for (i = 0; i < CP_NUM_VAT_REG; i++)
   {
      load_cp_reg(pipe, file->cp_mem, CP_VAT_REG_A + i);
      load_cp_reg(pipe, file->cp_mem, CP_VAT_REG_B + i);
      load_cp_reg(pipe, file->cp_mem, CP_VAT_REG_C + i);
   }
   for (i = 0; i < CP_NUM_ARRAYS; i++)
   {
      load_cp_reg(pipe, file->cp_mem, ARRAY_BASE + i);
      load_cp_reg(pipe, file->cp_mem, ARRAY_STRIDE + i);
   }

   for (i = 0; i < FDF_XF_MEM_SIZE; i += 16)
      load_xf(pipe, i, &file->xf_mem[i], 16);
   for (i = 0; i < FDF_XF_REGS_SIZE; i++)
   {
      if (is_known_xf_reg(0x1000 + i))
         load_xf(pipe, 0x1000 + i, &file->xf_regs[i], 1);
   }
}

/* What the file has of it, the rest zero */
static void load_texture_memory(const fifo_data_file_t *file)
{
   if (file->tex_mem_size)
      memcpy(s_tex_mem, file->tex_mem, file->tex_mem_size);
   memset(s_tex_mem + file->tex_mem_size, 0, FDF_TEX_MEM_SIZE - file->tex_mem_size);
}

static void setup_fifo(fifo_player_t *fp, const fdf_frame_t *frame)
{
   write_cp(fp, CP_CTRL_REGISTER, 0);  /* reading, the breakpoint and interrupts off */
   write_cp(fp, CP_CLEAR_REGISTER, 7); /* overflow, underflow and the metrics */

   write_cp_halves(fp, CP_FIFO_BASE_LO, CP_FIFO_BASE_HI, frame->fifo_start);
   write_cp_halves(fp, CP_FIFO_END_LO, CP_FIFO_END_HI, frame->fifo_end);
   /* the high one at 75%, the low one at 0% */
   write_cp_halves(fp, CP_FIFO_HI_WATERMARK_LO, CP_FIFO_HI_WATERMARK_HI,
         (frame->fifo_end - frame->fifo_start) * 3 / 4);
   write_cp_halves(fp, CP_FIFO_LO_WATERMARK_LO, CP_FIFO_LO_WATERMARK_HI, 0);
   write_cp_halves(fp, CP_FIFO_RW_DISTANCE_LO, CP_FIFO_RW_DISTANCE_HI, 0);
   write_cp_halves(fp, CP_FIFO_WRITE_POINTER_LO, CP_FIFO_WRITE_POINTER_HI, frame->fifo_start);
   write_cp_halves(fp, CP_FIFO_READ_POINTER_LO, CP_FIFO_READ_POINTER_HI, frame->fifo_start);

   write_pi(fp, PI_FIFO_BASE, frame->fifo_start);
   write_pi(fp, PI_FIFO_END, frame->fifo_end);
   write_pi(fp, PI_FIFO_WPTR, frame->fifo_start);
   flush_gather_pipe(fp);
   write_pi(fp, PI_FIFO_WPTR, frame->fifo_start);

   write_cp(fp, CP_CTRL_REGISTER, 17); /* reading on, linked to the CPU's FIFO */
}

/* Triggers a made-up EFB copy to clear the screen. It goes to address 0, where nothing should be,
 * and if something is, load_texture_memory loads it after that. */
static void clear_efb(fifo_player_t *fp)
{
   const u32 *const regs = fp->file->bp_mem;
   gp_fifo_t *const pipe = core_system_gp_fifo(fp->system);
   X10Y10 corner         = bpmem.copyTexSrcXY;
   X10Y10 size           = bpmem.copyTexSrcWH;
   UPE_Copy copy         = bpmem.triggerEFBCopy;

   corner.x = 0;
   corner.y = 0;
   size.x   = EFB_WIDTH - 1;
   size.y   = EFB_HEIGHT - 1;
   load_bp_reg(pipe, BPMEM_EFB_TL, corner.hex);
   load_bp_reg(pipe, BPMEM_EFB_WH, size.hex);
   load_bp_reg(pipe, BPMEM_EFB_STRIDE, 0x140);
   load_bp_reg(pipe, BPMEM_EFB_ADDR, 0);

   /* the clear color and Z value were loaded with the registers */
   copy.clamp_top           = 0;
   copy.clamp_bottom        = 0;
   copy.unknown_bit         = 0;
   copy.target_pixel_format = EFB_COPY_FORMAT_RGBA8 << 1;
   copy.gamma               = GAMMA_CORRECTION_1_0;
   copy.half_scale          = 0;
   copy.scale_invert        = 0;
   copy.clear               = 1;
   copy.frame_to_field      = FRAME_TO_FIELD_PROGRESSIVE;
   copy.copy_to_xfb         = 0;
   copy.intensity_fmt       = 0;
   copy.auto_conv           = 0;
   load_bp_reg(pipe, BPMEM_TRIGGER_EFB_COPY, copy.Hex);

   /* As they were: that is right at the start of a log only. Most logs set the size each time. */
   load_bp_reg(pipe, BPMEM_EFB_TL, regs[BPMEM_EFB_TL]);
   load_bp_reg(pipe, BPMEM_EFB_WH, regs[BPMEM_EFB_WH]);
   load_bp_reg(pipe, BPMEM_EFB_STRIDE, regs[BPMEM_EFB_STRIDE]);
   load_bp_reg(pipe, BPMEM_EFB_ADDR, regs[BPMEM_EFB_ADDR]);

   /* The copy is done before any memory update, which it could otherwise write over */
   flush_gather_pipe(fp);
   wait_for_gpu(fp);
}

static void load_address_translation(fifo_player_t *fp)
{
   power_pc_t *const ppc    = core_system_ppc(fp->system);
   mmu_t *const mmu         = core_system_mmu(fp->system);
   ppc_state_t *const state = &ppc->ppc_state;
   UReg_MSR msr;

   msr.Hex        = 0;
   msr.DR         = 1;
   msr.IR         = 1;
   state->msr.Hex = msr.Hex;

   state->spr[SPR_IBAT0U] = 0x80001fff;
   state->spr[SPR_IBAT0L] = 0x00000002;
   state->spr[SPR_DBAT0U] = 0x80001fff;
   state->spr[SPR_DBAT0L] = 0x00000002;
   state->spr[SPR_DBAT1U] = 0xc0001fff;
   state->spr[SPR_DBAT1L] = 0x0000002a;
   if (fdf_is_wii(fp->file))
   {
      state->spr[SPR_IBAT4U] = 0x90001fff;
      state->spr[SPR_IBAT4L] = 0x10000002;
      state->spr[SPR_DBAT4U] = 0x90001fff;
      state->spr[SPR_DBAT4L] = 0x10000002;
      state->spr[SPR_DBAT5U] = 0xd0001fff;
      state->spr[SPR_DBAT5L] = 0x1000002a;
      HID4(*state).SBE       = 1;
   }

   ppc_msr_updated(ppc);
   mmu_dbat_updated(mmu, true);
   mmu_ibat_updated(mmu, true);
}

/* ---- A frame */

/* Clipped to the memory: address and size are the file's */
static void write_memory(fifo_player_t *fp, const fdf_memory_update_t *update)
{
   const memory_manager_t *const memory = core_system_memory(fp->system);
   const bool is_exram                  = (update->address & 0x10000000) != 0;
   u8 *const ram                        = is_exram ? memory->exram : memory->ram;
   const u32 ram_size                   = is_exram ? memory->exram_size : memory->ram_size;
   const u32 offset = update->address & (is_exram ? memory->exram_mask : memory->ram_mask);
   u32 size         = update->data_size;

   if (!ram || offset >= ram_size)
      return;
   if (size > ram_size - offset)
      size = ram_size - offset;
   memcpy(ram + offset, update->data, size);
}

static void write_all_memory_updates(fifo_player_t *fp)
{
   u32 i, j;
   for (i = 0; i < fp->file->num_frames; i++)
   {
      const fdf_frame_t *const frame = &fp->file->frames[i];
      for (j = 0; j < frame->num_memory_updates; j++)
         write_memory(fp, &frame->memory_updates[j]);
   }
}

/* The time from the frame's start to elapsed cycles after it passes */
static void advance_to(fifo_player_t *fp, u32 elapsed)
{
   core_system_ppc(fp->system)->ppc_state.downcount -= elapsed - fp->elapsed_cycles;
   fp->elapsed_cycles = elapsed;
   ct_advance(core_system_timing(fp->system));
}

/* The frame's data from start up to end, over as much of its time */
static void write_fifo(fifo_player_t *fp, const u8 *data, u32 start, u32 end)
{
   cpu_manager_t *const cpu    = core_system_cpu(fp->system);
   core_timing_t *const timing = core_system_timing(fp->system);
   gp_fifo_t *const pipe       = core_system_gp_fifo(fp->system);
   ppc_state_t *const ppc      = &core_system_ppc(fp->system)->ppc_state;

   while (start < end)
   {
      const u32 size = end - start < FIFOP_BURST_SIZE ? end - start : FIFOP_BURST_SIZE;
      while (read_cp_status(fp).OverflowHiWatermark && cpu_state(cpu) == CPU_STATE_RUNNING)
      {
         ct_idle(timing);
         ct_advance(timing);
      }
      /* all but the last byte straight into the pipe, and that one sends what is whole of it */
      memcpy(ppc->gather_pipe_ptr, data + start, size - 1);
      ppc->gather_pipe_ptr += size - 1;
      gp_fifo_write8(pipe, data[start + size - 1]);
      start += size;
      advance_to(fp, (u32)((u64)start * fp->cycles_per_frame / fp->frame_fifo_size));
   }
}

/* A part, and the memory updates from *next_update on that come in it */
static void write_part(fifo_player_t *fp, const frame_part_t *part, const fdf_frame_t *frame,
      u32 *next_update)
{
   u32 start = part->start;
   if (start >= part->end)
      return;
   for (; *next_update < frame->num_memory_updates; ++*next_update)
   {
      const fdf_memory_update_t *const update = &frame->memory_updates[*next_update];
      if (update->fifo_position >= part->end)
         break;
      if (start < update->fifo_position)
      {
         write_fifo(fp, frame->fifo_data, start, update->fifo_position);
         start = update->fifo_position;
      }
      write_memory(fp, update);
   }
   write_fifo(fp, frame->fifo_data, start, part->end);
}

static void write_frame(fifo_player_t *fp, const fdf_frame_t *frame,
      const analyzed_frame_info_t *info)
{
   const video_interface_t *const vi = core_system_video_interface(fp->system);
   /* those that were written before the first frame are not written again */
   u32 next_update = fp->early_memory_updates ? frame->num_memory_updates : 0;
   u32 object      = 0;
   size_t i;

   fp->cycles_per_frame = (u64)st_ticks_per_second(core_system_timers(fp->system)) *
         vi_target_refresh_rate_denominator(vi) / vi_target_refresh_rate_numerator(vi);
   fp->elapsed_cycles  = 0;
   fp->frame_fifo_size = frame->fifo_data_size;

   for (i = 0; i < info->part_count; i++)
   {
      const frame_part_t *const part = &info->parts[i];
      if (part->type == FRAME_PART_PRIMITIVE_DATA)
      {
         const u32 number = object++;
         if (number < fp->object_range_start || number > fp->object_range_end)
            continue;
      }
      /* The commands and EFB copies are always there: later objects depend on them too, as games
       * do not set up everything for each */
      write_part(fp, part, frame, &next_update);
   }
   /* The rest of a frame that was not written whole. One with nothing in it takes its time as
    * well: without, no field would ever end. */
   if (fp->elapsed_cycles < fp->cycles_per_frame)
      advance_to(fp, (u32)fp->cycles_per_frame);

   flush_gather_pipe(fp);
   wait_for_gpu(fp);
}

/* ---- The CPU core */

void fifop_core_init(fifo_player_t *fp)
{
   IsPlayingBackFifologWithBrokenEFBCopies = fdf_has_broken_efb_copies(fp->file);
   /* The FIFO is off while the CPU steps: in dual core clear_efb would wait for the GPU for good */
   cpu_set_stepping(core_system_cpu(fp->system), false);

   fp->current_frame = fp->frame_range_start;
   load_address_translation(fp);
   setup_fifo(fp, &fp->file->frames[fp->current_frame]);
   load_registers(fp);
   clear_efb(fp);
   load_texture_memory(fp->file);
   flush_gather_pipe(fp);
}

void fifop_core_shutdown(fifo_player_t *fp)
{
   (void)fp;
   IsPlayingBackFifologWithBrokenEFBCopies = false;
}

void fifop_core_clear_cache(fifo_player_t *fp)
{
   (void)fp;
}

void fifop_core_single_step(fifo_player_t *fp)
{
   (void)fp;
   /* With the FIFO off, in dual core the frame would never be done */
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Cannot SingleStep the FIFO. Use Frame Advance instead.");
}

void fifop_core_run(fifo_player_t *fp)
{
   cpu_manager_t *const cpu = core_system_cpu(fp->system);
   while (cpu_state(cpu) == CPU_STATE_RUNNING)
   {
      if (fp->current_frame > fp->frame_range_end)
      {
         if (!fp->loop)
         {
            cpu_break(cpu);
            host_stop();
            break;
         }
         /* The GPU is in the same state each time the first frame is played */
         fp->current_frame = fp->frame_range_start;
         load_registers(fp);
         load_texture_memory(fp->file);
         flush_gather_pipe(fp);
      }
      if (fp->early_memory_updates && fp->current_frame == fp->frame_range_start)
         write_all_memory_updates(fp);
      write_frame(fp, &fp->file->frames[fp->current_frame], &fp->frame_info[fp->current_frame]);
      fp->current_frame++;
   }
}
