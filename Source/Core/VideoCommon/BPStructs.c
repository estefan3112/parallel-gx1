/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Writes to the BP's registers: the rasterizer's (RAS1/2, SU), the textures' (TF), the TEV's, the
 * color and depth's (C/Z) and the pixel engine's (PEC) */

#include "VideoCommon/BPStructs.h"

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/VideoInterface.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/TMEM.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/XFStateManager.h"

#define BP_WARN COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__
#define BP_DEBUG COMMON_LOG_LDEBUG, COMMON_LOG_VIDEO, __FILE__, __LINE__

/* A lookup table goes anywhere in TMEM without a check: it holds the furthest one */
#define TLUT_MAX_END (((1 << BPU_TLUT_TMEM_ADDR_BITS) << 9) \
      + (1 << BPU_TLUT_LINE_COUNT_BITS) * TMEM_LINE_SIZE)
typedef char tlut_fits_tmem[TLUT_MAX_END < TMEM_SIZE ? 1 : -1];

void bp_init(void)
{
   memset(&bpmem, 0, sizeof(bpmem));
   bpmem.bpMask = 0xFFFFFF;
}

static struct pixel_shader_manager *pixel_shader_manager(void)
{
   return core_system_pixel_shader_manager(core_system_instance());
}

static struct geometry_shader_manager *geometry_shader_manager(void)
{
   return core_system_geometry_shader_manager(core_system_instance());
}

#if COMMON_LOG_HAS_DEBUG
/* The register just written */
static void log_register(u8 reg, u32 value)
{
   switch (reg)
   {
      case BPMEM_GENMODE:
         common_log(BP_DEBUG,
               "genmode: texgen=%u, col=%u, multisampling=%u, tev=%u, cull_mode=%u, ind=%u, "
               "zfeeze=%u",
               (unsigned)bpmem.genMode.numtexgens, (unsigned)bpmem.genMode.numcolchans,
               (unsigned)bpmem.genMode.multisampling, (unsigned)bpmem.genMode.numtevstages + 1,
               (unsigned)bpmem.genMode.cull_mode, (unsigned)bpmem.genMode.numindstages,
               (unsigned)bpmem.genMode.zfreeze);
         break;
      case BPMEM_ZMODE:
         common_log(BP_DEBUG, "zmode: test=%u, func=%u, upd=%u", (unsigned)bpmem.zmode.test_enable,
               (unsigned)bpmem.zmode.func, (unsigned)bpmem.zmode.update_enable);
         break;
      case BPMEM_BLENDMODE:
         common_log(BP_DEBUG,
               "blendmode: en=%u, open=%u, colupd=%u, alphaupd=%u, dst=%u, src=%u, sub=%u, "
               "mode=%u",
               (unsigned)bpmem.blendmode.blend_enable, (unsigned)bpmem.blendmode.logic_op_enable,
               (unsigned)bpmem.blendmode.color_update, (unsigned)bpmem.blendmode.alpha_update,
               (unsigned)bpmem.blendmode.dst_factor, (unsigned)bpmem.blendmode.src_factor,
               (unsigned)bpmem.blendmode.subtract, (unsigned)bpmem.blendmode.logic_mode);
         break;
      case BPMEM_CONSTANTALPHA:
         common_log(BP_DEBUG, "constalpha: alp=%u, en=%u", (unsigned)bpmem.dstalpha.alpha,
               (unsigned)bpmem.dstalpha.enable);
         break;
      case BPMEM_SETDRAWDONE:
         common_log(BP_DEBUG, "GXSetDrawDone SetPEFinish (value: %#04X)", (unsigned)value);
         break;
      case BPMEM_PE_TOKEN_ID:
         common_log(BP_DEBUG, "SetPEToken %#06X", (unsigned)(value & 0xFFFF));
         break;
      case BPMEM_PE_TOKEN_INT_ID:
         common_log(BP_DEBUG, "SetPEToken + INT %#06X", (unsigned)(value & 0xFFFF));
         break;
      case BPMEM_ALPHACOMPARE:
         common_log(BP_DEBUG, "alphacmp: ref0=%u, ref1=%u, comp0=%u, comp1=%u, logic=%u",
               (unsigned)bpmem.alpha_test.ref0, (unsigned)bpmem.alpha_test.ref1,
               (unsigned)bpmem.alpha_test.comp0, (unsigned)bpmem.alpha_test.comp1,
               (unsigned)bpmem.alpha_test.logic);
         break;
      case BPMEM_BIAS:
         common_log(BP_DEBUG, "ztex bias=%#x", (unsigned)bpmem.ztex1.bias);
         break;
      case BPMEM_ZTEX2:
         common_log(BP_DEBUG, "ztex op=%u, type=%u", (unsigned)bpmem.ztex2.op,
               (unsigned)bpmem.ztex2.type);
         break;
      default:
         break;
   }
}
#endif

/* The GPU is done with what came before, which the CPU is about to look at */
static void before_interrupt(void)
{
   texture_cache_flush_efb_copies();
   texture_cache_flush_stale_binds();
   fbm_invalidate_peeks(false);
   fbm_refresh_peeks();
}

/* With the deterministic GPU thread the preprocessing pass raises the interrupts */
static bool raises_interrupts(core_system_t *system)
{
   return !fifo_use_deterministic_gpu_thread(core_system_fifo(system));
}

static void set_token(u32 value, bool interrupt, int cycles_into_future)
{
   core_system_t *const system = core_system_instance();
   before_interrupt();
   if (raises_interrupts(system))
      pe_set_token(core_system_pixel_engine(system), (u16)value, interrupt, cycles_into_future);
}

/* The game is done drawing: the CPU is told once the GPU is. Tokens are similar. */
static void set_draw_done(u32 value, int cycles_into_future)
{
   core_system_t *const system = core_system_instance();
   if ((value & 0xFF) != 0x02)
   {
      common_log(BP_WARN, "GXSetDrawDone ??? (value %#04X)", (unsigned)(value & 0xFFFF));
      return;
   }
   before_interrupt();
   if (raises_interrupts(system))
      pe_set_finish(core_system_pixel_engine(system), cycles_into_future);
}

/* The frame's draws end with this copy. A picture from the top-left corner, as tall as drawn,
 * whose motion the clear after clears (with the color, alpha forced where the format has none, or
 * with the depth): its depth and motion vectors are lent with it, and the EFB goes on drawing over
 * others. */
static void end_upscaled_frame(const struct efb_copy *copy, bool clear)
{
   struct tcache_entry *const xfb_copy = texture_cache_take_xfb_copy();
   const PixelFormat format = bpmem.zcontrol.pixel_format;
   const bool alpha = bpmem.blendmode.alpha_update != 0 || format == PIXEL_FORMAT_RGB565_Z16
         || format == PIXEL_FORMAT_RGB8_Z24 || format == PIXEL_FORMAT_Z24;
   const bool depth_cleared = clear && bpmem.zmode.update_enable;
   const bool motion_cleared = depth_cleared || (clear && bpmem.blendmode.color_update && alpha);
   int lend = -1;
   if (xfb_copy && motion_cleared && !copy->is_depth && copy->rect.left == 0 && copy->rect.top == 0
         && copy->y_scale == 1.0f && g_fbm.motion_vectors
         && fbm_lend(&copy->rect, depth_cleared, presenter_lent_busy(), &xfb_copy->lend_slot,
               &xfb_copy->lend_generation))
      lend = xfb_copy->lend_slot;
   upscaler_end_frame(lend);
}

static void copy_to_xfb(struct efb_copy *copy, UPE_Copy trigger)
{
   core_system_t *const system = core_system_instance();

   /* The bounding box is of what was drawn until here: maybe there is a better place for it */
   bounding_box_set_active(core_system_pixel_shader_manager(system), false);

   /* the lines copied come of the scale and the source's height */
   copy->y_scale = trigger.scale_invert ? 256.0f / (float)bpmem.dispcopyyscale :
                                          (float)bpmem.dispcopyyscale / 256.0f;
   copy->height = (u32)(1.0f + bpmem.copyTexSrcWH.y * copy->y_scale);
   copy->format = EFB_COPY_FORMAT_XFB;
   copy->is_intensity = false;
   copy->scale_by_half = false;
#if COMMON_LOG_HAS_DEBUG
   common_log(BP_DEBUG,
         "RenderToXFB: destAddr: %08x | srcRect [%d %d %d %d] | fbStride: %u | fbHeight: %u | "
         "yScale: %g",
         (unsigned)copy->address, copy->rect.left, copy->rect.top, copy->rect.right,
         copy->rect.bottom, (unsigned)copy->stride, (unsigned)copy->height, (double)copy->y_scale);
#endif
   texture_cache_copy_efb(copy);
   end_upscaled_frame(copy, trigger.clear);

   /* As close to the end of the frame as there is, which it nearly always is. But some games show
    * an XFB larger than the EFB, more so with the 3xMSAA mode, which cuts the EFB to 640x264: they
    * draw it in parts, copied next to each other in memory. See
    * https://dolphin-emu.org/blog/2017/11/19/hybridxfb/ */
   hookable_event_trigger(&video_events_get()->after_frame_event, NULL);

   /* TODO: the VI's configuration might tell which copy is a frame's last. ImmediateXFB would then
    * work for these games too, and for copies not meant to be shown. */
   if (g_ActiveConfig.bImmediateXFB)
      presenter_immediate_swap(copy->address, copy->stride / 2, copy->stride, copy->height);
   else if (fifop_is_running_with_fake_vi_updates(core_system_fifo_player(system)))
      vi_fake_update(core_system_video_interface(system), copy->address, copy->width, copy->stride,
            copy->height);
}

/* A rectangle of the EFB is copied to memory, as a texture or as an XFB, and cleared after. The
 * registers that say what and where were written before this one. */
static void trigger_efb_copy(void)
{
   static const float gammas[4] = {1.0f, 1.7f, 2.2f, 2.2f};
   const UPE_Copy trigger = bpmem.triggerEFBCopy;
   struct efb_copy copy;

   copy.address = bpmem.copyTexDest << 5;
   copy.stride = bpmem.copyDestStride << 5;
   copy.rect.left = bpmem.copyTexSrcXY.x;
   copy.rect.top = bpmem.copyTexSrcXY.y;
   /* the size is one less than it is */
   copy.rect.right = copy.rect.left + bpmem.copyTexSrcWH.x + 1;
   copy.rect.bottom = copy.rect.top + bpmem.copyTexSrcWH.y + 1;

   /* The coordinates and sizes have 10 bits: up to 1024x1024 can be asked for. The console writes
    * as many bytes as the size says, whatever the stride, past the end of a row. What lies outside
    * of the EFB does not wrap around, but has other colors by the EFB's format, which seem to go by
    * memory addresses. A size that fits at an offset that does not is the same. That would be hard
    * to emulate: such a copy is cut to the EFB, and what is outside is not written at all. Some
    * arcade games ask for these. */
   if (copy.rect.right > (int)EFB_WIDTH || copy.rect.bottom > (int)EFB_HEIGHT)
   {
      common_log(BP_WARN, "Oversized EFB copy: %dx%d (offset %d,%d stride %u)",
            gfx_rect_width(&copy.rect), gfx_rect_height(&copy.rect), copy.rect.left, copy.rect.top,
            (unsigned)copy.stride);
      if (copy.rect.left >= (int)EFB_WIDTH || copy.rect.top >= (int)EFB_HEIGHT)
      {
         /* nothing of it is in the EFB; one game does that. An XFB copy still ends the bounding
          * box. */
         if (trigger.copy_to_xfb)
            bounding_box_set_active(pixel_shader_manager(), false);
         return;
      }
      copy.rect.right = MIN(copy.rect.right, (int)EFB_WIDTH);
      copy.rect.bottom = MIN(copy.rect.bottom, (int)EFB_HEIGHT);
   }

   if (copy.stride != 0)
   {
      copy.width = gfx_rect_width(&copy.rect);
      copy.height = gfx_rect_height(&copy.rect);
      copy.format = efb_copy_format(trigger);
      copy.is_depth = bpmem.zcontrol.pixel_format == PIXEL_FORMAT_Z24;
      copy.is_intensity = trigger.intensity_fmt && trigger.auto_conv;
      copy.scale_by_half = trigger.half_scale;
      copy.clamp_top = trigger.clamp_top;
      copy.clamp_bottom = trigger.clamp_bottom;
      copy.y_scale = 1.0f;
      copy.gamma = gammas[trigger.gamma];
      copy.filter = copy_filter_weights(bpmem.copyfilter);
      if (trigger.copy_to_xfb)
         copy_to_xfb(&copy, trigger);
      else
         texture_cache_copy_efb(&copy);
   }

   if (trigger.clear)
   {
      bp_clear_screen(&copy.rect, bpmem.blendmode.color_update, bpmem.blendmode.alpha_update,
            bpmem.zmode.update_enable, bpmem.zcontrol.pixel_format, bpmem.clearcolorAR,
            bpmem.clearcolorGB, bpmem.clearZValue);
      /* the clear had its own */
      bp_set_scissor_and_viewport();
   }
}

static void load_tlut(void)
{
   core_system_t *const system = core_system_instance();
   const u32 dest = bpmem.tmem_config.tlut_dest.tmem_addr << 9;
   const u32 size = bpmem.tmem_config.tlut_dest.tmem_line_count * TMEM_LINE_SIZE;
   u32 address = bpmem.tmem_config.tlut_src << 5;
   /* The GameCube ignores the address's upper bits, which some games set */
   if (!core_system_is_wii())
      address &= 0x01FFFFFF;
   mem_copy_from_emu(core_system_memory(system), s_tex_mem + dest, address, size);
   tmem_invalidate();
}

/* The game manages TMEM itself (GX_PreloadEntireTexture).
 * TODO: this is likely not all of it. libogc has it wrong too, it seems. */
static void preload_texture(void)
{
   const struct memory_manager *const memory = core_system_memory(core_system_instance());
   const BPS_TmemConfig *const config = &bpmem.tmem_config;
   /* TODO: masked on the GameCube as a lookup table's? */
   u32 address = config->preload_addr << 5;
   u32 even = config->preload_tmem_even * TMEM_LINE_SIZE;

   if (config->preload_tile_info.type != 3)
   {
      if (even < TMEM_SIZE)
      {
         const u32 size = config->preload_tile_info.count * TMEM_LINE_SIZE;
         mem_copy_from_emu(memory, s_tex_mem + even, address, MIN(size, (u32)TMEM_SIZE - even));
      }
   }
   else
   {
      /* RGBA8 tiles, and CI14, but that might be libogc: the AR and GB halves of each are in banks
       * of their own */
      u32 odd = config->preload_tmem_odd * TMEM_LINE_SIZE;
      u32 i;
      for (i = 0; i < config->preload_tile_info.count; i++)
      {
         if (even + TMEM_LINE_SIZE > TMEM_SIZE || odd + TMEM_LINE_SIZE > TMEM_SIZE)
            break;
         mem_copy_from_emu(memory, s_tex_mem + even, address, TMEM_LINE_SIZE);
         mem_copy_from_emu(memory, s_tex_mem + odd, address + TMEM_LINE_SIZE, TMEM_LINE_SIZE);
         even += TMEM_LINE_SIZE;
         odd += TMEM_LINE_SIZE;
         address += TMEM_LINE_SIZE * 2;
      }
   }
   tmem_invalidate();
}

/* Two components of a TEV color, or of a constant one: the register has a bit that says which.
 * Some games write only one half of them, and the other is not to be taken as valid. */
static void set_tev_color(int index, u32 constant, int first, s32 a, int second, s32 b)
{
   struct pixel_shader_manager *const psm = pixel_shader_manager();
   if (constant == TEV_REG_TYPE_CONSTANT)
   {
      psm_set_tev_konst_color(psm, index, first, a);
      psm_set_tev_konst_color(psm, index, second, b);
   }
   else
   {
      psm_set_tev_color(psm, index, first, a);
      psm_set_tev_color(psm, index, second, b);
   }
}

/* Whether writing a register does something even where it has the value already */
static bool is_trigger(u8 reg)
{
   switch (reg)
   {
      case BPMEM_TRIGGER_EFB_COPY:
      case BPMEM_CLEARBBOX1:
      case BPMEM_CLEARBBOX2:
      case BPMEM_SETDRAWDONE:
      case BPMEM_PE_TOKEN_ID:
      case BPMEM_PE_TOKEN_INT_ID:
      case BPMEM_LOADTLUT0:
      case BPMEM_LOADTLUT1:
      case BPMEM_TEXINVALIDATE:
      case BPMEM_PRELOAD_MODE:
      case BPMEM_CLEAR_PIXEL_PERF:
         return true;
      default:
         return false;
   }
}

/* What is to follow a register just written; changes are the bits that are not as before */
static void register_written(u8 reg, u32 value, u32 changes, int cycles_into_future)
{
   switch (reg)
   {
      case BPMEM_GENMODE:
         if (changes)
            psm_set_gen_mode_changed(pixel_shader_manager());
         /* the cull mode */
         if (changes & 0xC000)
            vertex_manager_rasterization_changed();
         return;

      case BPMEM_IND_MTXA:
      case BPMEM_IND_MTXB:
      case BPMEM_IND_MTXC:
      case BPMEM_IND_MTXA + 3:
      case BPMEM_IND_MTXB + 3:
      case BPMEM_IND_MTXC + 3:
      case BPMEM_IND_MTXA + 6:
      case BPMEM_IND_MTXB + 6:
      case BPMEM_IND_MTXC + 6:
         if (changes)
            psm_set_ind_matrix_changed(pixel_shader_manager(), (reg - BPMEM_IND_MTXA) / 3);
         return;
      case BPMEM_RAS1_SS0:
      case BPMEM_RAS1_SS1:
         if (changes)
            psm_set_ind_tex_scale_changed(pixel_shader_manager(), reg == BPMEM_RAS1_SS1);
         return;

      case BPMEM_SCISSORTL:
      case BPMEM_SCISSORBR:
      case BPMEM_SCISSOROFFSET:
         core_system_xf_state(core_system_instance())->viewport_changed = true;
         geometry_shader_manager()->viewport_changed = true;
         return;
      case BPMEM_LINEPTWIDTH:
         gsm_set_line_pt_width_changed(geometry_shader_manager());
         return;

      case BPMEM_ZMODE:
         vertex_manager_depth_changed();
         psm_set_zmode_control(pixel_shader_manager());
         return;
      case BPMEM_BLENDMODE:
         if (changes & 0xFFFF)
         {
            vertex_manager_blending_changed();
            psm_set_blend_mode_changed(pixel_shader_manager());
         }
         return;
      case BPMEM_CONSTANTALPHA:
         if (changes)
         {
            struct pixel_shader_manager *const psm = pixel_shader_manager();
            psm_set_alpha(psm);
            psm->dest_alpha_dirty = true;
         }
         if (changes & 0x100)
            vertex_manager_blending_changed();
         return;

      case BPMEM_SETDRAWDONE:
         set_draw_done(value, cycles_into_future);
         return;
      case BPMEM_PE_TOKEN_ID:
         set_token(value, false, cycles_into_future);
         return;
      case BPMEM_PE_TOKEN_INT_ID:
         set_token(value, true, cycles_into_future);
         return;

      case BPMEM_TRIGGER_EFB_COPY:
         trigger_efb_copy();
         return;
      case BPMEM_LOADTLUT0:
         /* the address for the next one */
         return;
      case BPMEM_LOADTLUT1:
         load_tlut();
         return;

      case BPMEM_FOGRANGE:
      case BPMEM_FOGRANGE + 1:
      case BPMEM_FOGRANGE + 2:
      case BPMEM_FOGRANGE + 3:
      case BPMEM_FOGRANGE + 4:
      case BPMEM_FOGRANGE + 5:
         if (changes)
            psm_set_fog_range_adjust_changed(pixel_shader_manager());
         return;
      case BPMEM_FOGPARAM0:
      case BPMEM_FOGBMAGNITUDE:
      case BPMEM_FOGBEXPONENT:
      case BPMEM_FOGPARAM3:
         if (changes)
            psm_set_fog_param_changed(pixel_shader_manager());
         return;
      case BPMEM_FOGCOLOR:
         if (changes)
            psm_set_fog_color_changed(pixel_shader_manager());
         return;

      case BPMEM_ALPHACOMPARE:
         if (changes)
         {
            struct pixel_shader_manager *const psm = pixel_shader_manager();
            if (changes & 0xFFFF)
               psm_set_alpha(psm);
            psm_set_alpha_test_changed(psm);
            vertex_manager_blending_changed();
         }
         return;
      case BPMEM_BIAS:
         if (changes)
            psm_set_ztexture_bias(pixel_shader_manager());
         return;
      case BPMEM_ZTEX2:
         if (changes & 3)
            psm_set_ztexture_type_changed(pixel_shader_manager());
         if (changes & 12)
            psm_set_ztexture_op_changed(pixel_shader_manager());
         return;

      /* what a copy reads: the sample pattern and the vertical filter (GX_SetCopyFilter), the
       * source, the destination, the scale and what it clears to */
      case BPMEM_DISPLAYCOPYFILTER:
      case BPMEM_DISPLAYCOPYFILTER + 1:
      case BPMEM_DISPLAYCOPYFILTER + 2:
      case BPMEM_DISPLAYCOPYFILTER + 3:
      case BPMEM_COPYFILTER0:
      case BPMEM_COPYFILTER1:
      case BPMEM_EFB_TL:
      case BPMEM_EFB_WH:
      case BPMEM_EFB_ADDR:
      case BPMEM_EFB_STRIDE:
      case BPMEM_COPYYSCALE:
      case BPMEM_CLEAR_AR:
      case BPMEM_CLEAR_GB:
      case BPMEM_CLEAR_Z:
      /* TODO: interlacing (GX_SetFieldMask, GX_SetFieldMode) */
      case BPMEM_FIELDMASK:
      case BPMEM_FIELDMODE:
      /* clocks and counters */
      case BPMEM_BUSCLOCK0:
      case BPMEM_BUSCLOCK1:
      case BPMEM_PERF0_TRI:
      case BPMEM_PERF0_QUAD:
      case BPMEM_PERF1:
      /* The bits the next write is of (bp_load_register) */
      case BPMEM_BP_MASK:
      /* maybe an index mask */
      case BPMEM_IND_IMASK:
      /* GX_InitRevBits writes 0x0F */
      case BPMEM_REVBITS:
      /* for BPMEM_PRELOAD_MODE */
      case BPMEM_PRELOAD_ADDR:
      case BPMEM_PRELOAD_TMEMEVEN:
      case BPMEM_PRELOAD_TMEMODD:
         return;

      case BPMEM_CLEARBBOX1:
      case BPMEM_CLEARBBOX2:
      {
         const u32 side = reg & 2;
         bounding_box_set_active(pixel_shader_manager(), true);
         bounding_box_set(side, (u16)(value & 0x3ff));
         bounding_box_set(side + 1, (u16)(value >> 10));
         return;
      }
      case BPMEM_CLEAR_PIXEL_PERF:
         /* GXClearPixMetric writes 0xAAA; one game goes back and forth between that and 0 */
         if (g_ActiveConfig.bPerfQueriesEnable)
            gfx_reset_query();
         return;

      case BPMEM_TEXINVALIDATE:
         tmem_invalidate();
         return;
      case BPMEM_PRELOAD_MODE:
         /* 0 from GX_TexModeSync */
         if (value != 0)
            preload_texture();
         return;

      case BPMEM_ZCOMPARE:
         bp_on_pixel_format_change();
         /* another EFB format can turn dual source blending on */
         if (changes & 7)
            vertex_manager_blending_changed();
         psm_set_zmode_control(pixel_shader_manager());
         return;

      /* the texture and coordinate of each indirect stage */
      case BPMEM_IREF:
         if (changes)
            pixel_shader_manager()->indirect_dirty = true;
         return;

      case BPMEM_TEV_KSEL:
      case BPMEM_TEV_KSEL + 1:
      case BPMEM_TEV_KSEL + 2:
      case BPMEM_TEV_KSEL + 3:
      case BPMEM_TEV_KSEL + 4:
      case BPMEM_TEV_KSEL + 5:
      case BPMEM_TEV_KSEL + 6:
      case BPMEM_TEV_KSEL + 7:
         psm_set_tev_ksel(pixel_shader_manager(), reg - BPMEM_TEV_KSEL, value);
         return;

      case BPMEM_TEV_COLOR_RA:
      case BPMEM_TEV_COLOR_RA + 2:
      case BPMEM_TEV_COLOR_RA + 4:
      case BPMEM_TEV_COLOR_RA + 6:
      {
         const int index = (reg >> 1) & 3;
         set_tev_color(index, bpmem.tevregs[index].ra.type, 0, bpmem.tevregs[index].ra.red, 3,
               bpmem.tevregs[index].ra.alpha);
         return;
      }
      case BPMEM_TEV_COLOR_BG:
      case BPMEM_TEV_COLOR_BG + 2:
      case BPMEM_TEV_COLOR_BG + 4:
      case BPMEM_TEV_COLOR_BG + 6:
      {
         const int index = (reg >> 1) & 3;
         set_tev_color(index, bpmem.tevregs[index].bg.type, 1, bpmem.tevregs[index].bg.green, 2,
               bpmem.tevregs[index].bg.blue);
         return;
      }

      default:
         break;
   }

   /* the texture units: how each is filtered and wrapped, its size, format and place in memory
    * and TMEM, and its lookup table */
   if ((reg & 0xC0) == 0x80 && TEX_UNIT_REGISTER(reg) != TEX_UNIT_UNKNOWN)
   {
      tmem_configuration_changed(reg, value);
      return;
   }

   switch (reg & 0xF0)
   {
      case BPMEM_IND_CMD:
         pixel_shader_manager()->indirect_dirty = true;
         return;
      /* the textures and coordinates of the TEV's stages */
      case BPMEM_TREF & 0xF0:
         if (reg >= BPMEM_TREF && reg < BPMEM_TREF + 8)
         {
            psm_set_tev_order(pixel_shader_manager(), reg - BPMEM_TREF, value);
            return;
         }
         break;
      /* the coordinates' scales, S and T by turns */
      case BPMEM_SU_SSIZE:
         if (changes)
         {
            const u8 coordinate = (u8)((reg - BPMEM_SU_SSIZE) >> 1);
            psm_set_tex_coord_changed(pixel_shader_manager(), coordinate);
            gsm_set_tex_coord_changed(geometry_shader_manager(), coordinate);
         }
         return;
      /* the color and the alpha combiner of a stage by turns */
      case BPMEM_TEV_COLOR_ENV:
      case BPMEM_TEV_COLOR_ENV + 16:
         psm_set_tev_combiner(pixel_shader_manager(), (reg - BPMEM_TEV_COLOR_ENV) >> 1,
               (reg - BPMEM_TEV_COLOR_ENV) & 1, value);
         return;
      default:
         break;
   }
   common_log(BP_WARN, "Unknown BP opcode: address = %#010x value = %#010x", (unsigned)reg,
         (unsigned)value);
}

void bp_load_register(u8 reg, u32 value, int cycles_into_future)
{
   u32 *const word = &((u32 *)&bpmem)[reg];
   const u32 old = *word;
   const u32 mask = bpmem.bpMask;
   const u32 now = (old & ~mask) | (value & mask);

   /* the mask is for the next write alone */
   if (reg != BPMEM_BP_MASK)
      bpmem.bpMask = 0xFFFFFF;

   if (now == old && !is_trigger(reg))
      return;

   vertex_manager_flush();
   *word = now;
#if COMMON_LOG_HAS_DEBUG
   log_register(reg, now);
#endif
   register_written(reg, now, (old ^ now) & 0xFFFFFF, cycles_into_future);
}

void bp_preprocess_register(u8 reg, u32 value, int cycles_into_future)
{
   struct pixel_engine *pe;
   if (reg != BPMEM_SETDRAWDONE && reg != BPMEM_PE_TOKEN_ID && reg != BPMEM_PE_TOKEN_INT_ID)
      return;
   /* the mask could be a problem, in theory */
   pe = core_system_pixel_engine(core_system_instance());
   if (reg != BPMEM_SETDRAWDONE)
      pe_set_token(pe, (u16)value, reg == BPMEM_PE_TOKEN_INT_ID, cycles_into_future);
   else if ((value & 0xff) == 0x02)
      pe_set_finish(pe, cycles_into_future);
}

/* The registers whose writes go straight to the backend; the pixel shader manager's own state
 * is in the savestate */
void bp_reload(void)
{
   vertex_manager_rasterization_changed();
   bp_set_scissor_and_viewport();
   vertex_manager_depth_changed();
   vertex_manager_blending_changed();
   bp_on_pixel_format_change();
}
