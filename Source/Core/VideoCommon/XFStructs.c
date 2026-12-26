/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Writes to XF memory and its registers */

#include "VideoCommon/XFMemory.h"

#include <boolean.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/XFStateManager.h"

#define XF_WARN COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__

/* A register is about to be set: xfmem still has what was there */
static void before_register_write(
      core_system_t *system, xf_state_t *xf_state, u32 address, u32 value)
{
   switch (address)
   {
      case XFMEM_ERROR:
      case XFMEM_DIAG:
      case XFMEM_STATE0:
      case XFMEM_STATE1:
      case XFMEM_CLOCK:
      case XFMEM_SETGPMETRIC:
         /* not implemented */
      case XFMEM_CLIPDISABLE:
         /* hints about clipping, which nothing has to follow */
         break;

      case XFMEM_VTXSPECS:
         vlm_needs_cp_xf_consistency_check = true;
         break;

      case XFMEM_SETNUMCHAN:
         if (xfmem.numChan.numColorChans != (value & 3))
            vertex_manager_flush();
         xf_state->lighting_config_changed = true;
         break;

      case XFMEM_SETCHAN0_AMBCOLOR:
      case XFMEM_SETCHAN1_AMBCOLOR:
      {
         const u32 channel = address - XFMEM_SETCHAN0_AMBCOLOR;
         if (xfmem.ambColor[channel] != value)
         {
            vertex_manager_flush();
            xf_state->materials_changed |= 1u << channel;
         }
         break;
      }

      case XFMEM_SETCHAN0_MATCOLOR:
      case XFMEM_SETCHAN1_MATCOLOR:
      {
         const u32 channel = address - XFMEM_SETCHAN0_MATCOLOR;
         if (xfmem.matColor[channel] != value)
         {
            vertex_manager_flush();
            xf_state->materials_changed |= 1u << (channel + 2);
         }
         break;
      }

      case XFMEM_SETCHAN0_COLOR:
      case XFMEM_SETCHAN1_COLOR:
      case XFMEM_SETCHAN0_ALPHA:
      case XFMEM_SETCHAN1_ALPHA:
         if (((const u32 *)&xfmem)[address] != (value & 0x7fff))
            vertex_manager_flush();
         xf_state->lighting_config_changed = true;
         break;

      case XFMEM_DUALTEX:
         if (xfmem.dualTexTrans.enabled != (value & 1))
            vertex_manager_flush();
         xf_state->tex_mtx_info_changed = true;
         break;

      case XFMEM_SETMATRIXINDA:
         xf_state_set_tex_matrix_changed_a(xf_state, value);
         vlm_needs_cp_xf_consistency_check = true;
         break;
      case XFMEM_SETMATRIXINDB:
         xf_state_set_tex_matrix_changed_b(xf_state, value);
         vlm_needs_cp_xf_consistency_check = true;
         break;

      case XFMEM_SETVIEWPORT:
      case XFMEM_SETVIEWPORT + 1:
      case XFMEM_SETVIEWPORT + 2:
      case XFMEM_SETVIEWPORT + 3:
      case XFMEM_SETVIEWPORT + 4:
      case XFMEM_SETVIEWPORT + 5:
         vertex_manager_flush();
         xf_state->viewport_changed = true;
         psm_set_viewport_changed(core_system_pixel_shader_manager(system));
         core_system_geometry_shader_manager(system)->viewport_changed = true;
         break;

      case XFMEM_SETPROJECTION:
      case XFMEM_SETPROJECTION + 1:
      case XFMEM_SETPROJECTION + 2:
      case XFMEM_SETPROJECTION + 3:
      case XFMEM_SETPROJECTION + 4:
      case XFMEM_SETPROJECTION + 5:
      case XFMEM_SETPROJECTION + 6:
         vertex_manager_flush();
         xf_state->projection_changed = true;
         core_system_geometry_shader_manager(system)->projection_changed = true;
         break;

      case XFMEM_SETNUMTEXGENS:
         if (xfmem.numTexGen.numTexGens != (value & 15))
            vertex_manager_flush();
         break;

      case XFMEM_SETTEXMTXINFO:
      case XFMEM_SETTEXMTXINFO + 1:
      case XFMEM_SETTEXMTXINFO + 2:
      case XFMEM_SETTEXMTXINFO + 3:
      case XFMEM_SETTEXMTXINFO + 4:
      case XFMEM_SETTEXMTXINFO + 5:
      case XFMEM_SETTEXMTXINFO + 6:
      case XFMEM_SETTEXMTXINFO + 7:
      case XFMEM_SETPOSTMTXINFO:
      case XFMEM_SETPOSTMTXINFO + 1:
      case XFMEM_SETPOSTMTXINFO + 2:
      case XFMEM_SETPOSTMTXINFO + 3:
      case XFMEM_SETPOSTMTXINFO + 4:
      case XFMEM_SETPOSTMTXINFO + 5:
      case XFMEM_SETPOSTMTXINFO + 6:
      case XFMEM_SETPOSTMTXINFO + 7:
         vertex_manager_flush();
         xf_state->tex_mtx_info_changed = true;
         break;

      case 0x1048:
      case 0x1049:
      case 0x104a:
      case 0x104b:
      case 0x104c:
      case 0x104d:
      case 0x104e:
      case 0x104f:
         /* maybe the normals' matrices */
#if COMMON_LOG_HAS_DEBUG
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Possible Normal Mtx XF reg?: %x=%x", (unsigned)address, (unsigned)value);
#endif
         break;

      default:
         common_log(XF_WARN, "Unknown XF Reg: %x=%x", (unsigned)address, (unsigned)value);
         break;
   }
}

/* Words from address on are about to be written */
static void before_memory_write(xf_state_t *xf_state, u32 address, u32 count)
{
   vertex_manager_flush();
   xf_state_invalidate_range(xf_state, (int)address, (int)(address + count));
}

void xf_load_registers(u16 base_address, u8 count, const u8 *data)
{
   core_system_t *system;
   xf_state_t *xf_state;
   u32 *const words = (u32 *)&xfmem;
   u32 address = base_address;
   u32 end = address + count;

   if (address > XFMEM_REGISTERS_END)
   {
      common_log(XF_WARN, "XF load base address past end of address space: %x %u bytes",
            (unsigned)address, (unsigned)count);
      return;
   }
   if (end > XFMEM_REGISTERS_END)
   {
      common_log(XF_WARN, "XF load ends past end of address space: %x %u bytes", (unsigned)address,
            (unsigned)count);
      end = XFMEM_REGISTERS_END;
   }

   system = core_system_instance();
   xf_state = core_system_xf_state(system);

   if (address < XFMEM_REGISTERS_START)
   {
      const u32 memory_end = end < XFMEM_REGISTERS_START ? end : XFMEM_REGISTERS_START;
      before_memory_write(xf_state, address, memory_end - address);
      for (; address < memory_end; address++, data += 4)
         words[address] = common_read_be32(data);
   }
   for (; address < end; address++, data += 4)
   {
      const u32 value = common_read_be32(data);
      before_register_write(system, xf_state, address, value);
      words[address] = value;
   }
}

/* TODO - verify that it is correct. Seems to work, though. */
void xf_load_indexed(CPArray array, u32 index, u16 address, u8 count)
{
   core_system_t *const system = core_system_instance();
   fifo_manager_t *const fifo = core_system_fifo(system);
   const u32 size = count * (u32)sizeof(u32);
   u32 *const words = (u32 *)&xfmem + address;
   const u32 *data;
   u32 i;

   if (fifo_use_deterministic_gpu_thread(fifo))
      data = (const u32 *)fifo_pop_aux_buffer(fifo, size);
   else
      data = (const u32 *)mem_get_pointer_for_range(core_system_memory(system),
            g_main_cp_state.array_bases[array] + g_main_cp_state.array_strides[array] * index,
            size);
   /* the range may not be in memory */
   if (!data)
      return;

   /* what is there already changes nothing */
   for (i = 0; i < count && words[i] == common_swap32(data[i]); i++)
   {
   }
   if (i == count)
      return;
   before_memory_write(core_system_xf_state(system), address, count);
   for (; i < count; i++)
      words[i] = common_swap32(data[i]);
}

void xf_preprocess_indexed(CPArray array, u32 index, u8 count)
{
   core_system_t *const system = core_system_instance();
   const u32 size = count * (u32)sizeof(u32);
   const u8 *const data = mem_get_pointer_for_range(core_system_memory(system),
         g_preprocess_cp_state.array_bases[array]
               + g_preprocess_cp_state.array_strides[array] * index,
         size);
   fifo_push_aux_buffer(core_system_fifo(system), data, size);
}
