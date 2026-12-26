/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A display list cannot be compiled ahead of time: the vertex format, which is set outside of it,
 * decides how large its vertices are. */

#include "VideoCommon/OpcodeDecoding.h"

#include <boolean.h>

#include "Common/BitUtils.h"
#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/XFMemory.h"
#include "VideoCommon/XFStateManager.h"

struct opcode_run
{
   u32 cycles;
   bool in_display_list;
};

static u32 run_main(const u8 *data, u32 available, struct opcode_run *run);
static u32 run_preprocess(const u8 *data, u32 available, struct opcode_run *run);

void opcode_bad_xf_size(u32 word)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
             "An error occurred.\n\nXF load of too many words: 0x%08X\n\nIgnore and continue?",
             (unsigned)word))
      Crash();
}

static DOLPHIN_FORCE_INLINE void load_cp(u8 command, u32 value, bool preprocess)
{
   switch (command & CP_COMMAND_MASK)
   {
      case MATINDEX_A:
         if (!preprocess)
         {
            vlm_needs_cp_xf_consistency_check = true;
            xf_state_set_tex_matrix_changed_a(core_system_xf_state(core_system_instance()), value);
         }
         break;
      case MATINDEX_B:
         if (!preprocess)
         {
            vlm_needs_cp_xf_consistency_check = true;
            xf_state_set_tex_matrix_changed_b(core_system_xf_state(core_system_instance()), value);
         }
         break;
      case VCD_LO:
      case VCD_HI:
         if (preprocess)
            vlm_preprocess_vat_dirty = 0xFF;
         else
         {
            vlm_main_vat_dirty = 0xFF;
            vlm_bases_dirty = true;
            vlm_needs_cp_xf_consistency_check = true;
         }
         break;
      case CP_VAT_REG_A:
      case CP_VAT_REG_B:
      case CP_VAT_REG_C:
         if (preprocess)
            vlm_preprocess_vat_dirty |= COMMON_BIT(command & CP_VAT_MASK);
         else
         {
            vlm_main_vat_dirty |= COMMON_BIT(command & CP_VAT_MASK);
            vlm_needs_cp_xf_consistency_check = true;
         }
         break;
      case ARRAY_BASE:
         if (!preprocess)
            vlm_bases_dirty = true;
         break;
      default:
         break;
   }
   cp_state_load(preprocess ? &g_preprocess_cp_state : &g_main_cp_state, command, value);
}

/* Not inlined: it runs the list's commands, which may call another */
static void call_display_list(u32 address, u32 size, bool preprocess, struct opcode_run *run)
{
   core_system_t *const system = core_system_instance();
   fifo_manager_t *const fifo = core_system_fifo(system);
   const u8 *list;

   if (run->in_display_list)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "recursive display list detected");
      return;
   }
   run->in_display_list = true;

   if (!preprocess && fifo_use_deterministic_gpu_thread(fifo))
      list = (const u8 *)fifo_pop_aux_buffer(fifo, size);
   else
      list = mem_get_pointer_for_range(core_system_memory(system), address, size);
   if (preprocess)
      fifo_push_aux_buffer(fifo, list, size);
   /* the range may not be in memory */
   if (list && preprocess)
      run_preprocess(list, size, run);
   else if (list)
      run_main(list, size, run);

   run->in_display_list = false;
}

static void run_unknown(u8 opcode, const u8 *data, bool preprocess, struct opcode_run *run)
{
   /* the first, which one game calls, checking the metrics registers after, is not known; the
    * second invalidates the vertex cache */
   if (opcode == GX_CMD_UNKNOWN_METRICS || opcode == GX_CMD_INVL_VC)
   {
      run->cycles += 6;
      return;
   }
   cp_handle_unknown_opcode(
         core_system_command_processor(core_system_instance()), opcode, data, preprocess);
   run->cycles += 1;
}

/* The commands from data, available bytes there, as far as whole ones go: how many bytes they
 * were. preprocess is a constant in each caller. */
static DOLPHIN_FORCE_INLINE u32 run_commands(
      const u8 *data, u32 available, bool preprocess, struct opcode_run *run)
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
            load_cp(cmd.sub_command, cmd.value, preprocess);
            break;

         case OPCODE_XF:
            run->cycles += 18 + 6 * cmd.count;
            if (!preprocess)
               xf_load_registers(cmd.address, (u8)cmd.count, cmd.data);
            break;

         case OPCODE_INDEXED:
            run->cycles += 6;
            if (preprocess)
               xf_preprocess_indexed(cmd.array, cmd.index, (u8)cmd.count);
            else
               xf_load_indexed(cmd.array, cmd.index, cmd.address, (u8)cmd.count);
            break;

         case OPCODE_DISPLAY_LIST:
            run->cycles += 6;
            call_display_list(cmd.value, cmd.count, preprocess, run);
            break;

         case OPCODE_BP:
            run->cycles += 12;
            if (preprocess)
               bp_preprocess_register(cmd.sub_command, cmd.value, (int)run->cycles);
            else
               bp_load_register(cmd.sub_command, cmd.value, (int)run->cycles);
            break;

         case OPCODE_PRIMITIVE:
         {
            const u8 vat = cmd.sub_command;
            vertex_loader_t *loader = NULL;
            u32 vertices_size;
            if (preprocess)
               vertices_size = vlm_preprocess_vertex_size(vat);
            else
            {
               loader = vlm_refresh_loader(vat);
               vertices_size = loader ? loader->vertex_size :
                                        vertex_loader_get_vertex_size(g_main_cp_state.vtx_desc,
                                              &g_main_cp_state.vtx_attr[vat]);
            }
            vertices_size *= cmd.count;
            if (available - size < command_size + vertices_size)
               return size;
            if (!preprocess)
               vlm_run_vertices(loader, vat, cmd.primitive, cmd.count, cmd.data);
            command_size += vertices_size;
            /* 4 GPU ticks per vertex, 3 CPU ticks per GPU tick */
            run->cycles += cmd.count * 4 * 3 + 6;
            break;
         }

         case OPCODE_UNKNOWN:
            run_unknown(cmd.sub_command, cmd.data, preprocess, run);
            break;
      }

      size += command_size;
   }
   return size;
}

static u32 run_main(const u8 *data, u32 available, struct opcode_run *run)
{
   return run_commands(data, available, false, run);
}

static u32 run_preprocess(const u8 *data, u32 available, struct opcode_run *run)
{
   return run_commands(data, available, true, run);
}

u8 *opcode_decoder_run_fifo(u8 *src, u8 *end, u32 *cycles)
{
   struct opcode_run run;
   u32 size;
   run.cycles = 0;
   run.in_display_list = false;
   size = run_main(src, (u32)(end - src), &run);
   if (cycles)
      *cycles = run.cycles;
   return src + size;
}

u8 *opcode_decoder_preprocess_fifo(u8 *src, u8 *end)
{
   struct opcode_run run;
   run.cycles = 0;
   run.in_display_list = false;
   return src + run_preprocess(src, (u32)(end - src), &run);
}

void opcode_decoder_start_preprocessing(void)
{
   g_preprocess_cp_state = g_main_cp_state;
   vlm_mark_all_dirty();
}
