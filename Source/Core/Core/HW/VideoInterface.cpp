// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/VideoInterface.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

#include "DiscIO/Enums.h"

#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"

using namespace VideoInterface;


static void vi_update_refresh_rate(video_interface_t* vi);

void vi_construct(video_interface_t* vi, Core::System* system)
{
  vi->system = system;
  vi->target_refresh_rate_denominator = 1;
  vi->config_vi_oc_factor = 1.0f;
}

void vi_destroy(video_interface_t* vi)
{
  common_config_remove_callback(vi->config_changed_callback_id);
}

static const u32 CLOCK_FREQUENCIES[2] = {
    27000000,
    54000000,
};

static constexpr u32 NUM_HALF_LINES_FOR_SI_POLL = (7 * 2) + 1;  // this is how long an SI poll takes

void vi_do_state(video_interface_t* vi, pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, vi->vertical_timing_register);
  POINTER_WRAP_DO(p, vi->display_control_register);
  POINTER_WRAP_DO(p, vi->h_timing_0);
  POINTER_WRAP_DO(p, vi->h_timing_1);
  POINTER_WRAP_DO(p, vi->vblank_timing_odd);
  POINTER_WRAP_DO(p, vi->vblank_timing_even);
  POINTER_WRAP_DO(p, vi->burst_blanking_odd);
  POINTER_WRAP_DO(p, vi->burst_blanking_even);
  POINTER_WRAP_DO(p, vi->xfb_info_top);
  POINTER_WRAP_DO(p, vi->xfb_info_bottom);
  POINTER_WRAP_DO(p, vi->xfb_3d_info_top);
  POINTER_WRAP_DO(p, vi->xfb_3d_info_bottom);
  pointer_wrap_do(p, vi->interrupt_register, sizeof(vi->interrupt_register));
  pointer_wrap_do(p, vi->latch_register, sizeof(vi->latch_register));
  POINTER_WRAP_DO(p, vi->picture_configuration);
  POINTER_WRAP_DO(p, vi->horizontal_scaling);
  pointer_wrap_do(p, vi->filter_coef_tables.Tables02, sizeof(vi->filter_coef_tables.Tables02));
  pointer_wrap_do(p, vi->filter_coef_tables.Tables36, sizeof(vi->filter_coef_tables.Tables36));
  POINTER_WRAP_DO(p, vi->unknown_aa_register);
  POINTER_WRAP_DO(p, vi->clock);
  POINTER_WRAP_DO(p, vi->dtv_status);
  POINTER_WRAP_DO(p, vi->fb_width);
  POINTER_WRAP_DO(p, vi->border_hblank);
  POINTER_WRAP_DO(p, vi->target_refresh_rate);
  POINTER_WRAP_DO(p, vi->target_refresh_rate_numerator);
  POINTER_WRAP_DO(p, vi->target_refresh_rate_denominator);
  POINTER_WRAP_DO(p, vi->ticks_last_line_start);
  POINTER_WRAP_DO(p, vi->half_line_count);
  POINTER_WRAP_DO(p, vi->half_line_of_next_si_poll);
  POINTER_WRAP_DO(p, vi->even_field_first_hl);
  POINTER_WRAP_DO(p, vi->odd_field_first_hl);
  POINTER_WRAP_DO(p, vi->even_field_last_hl);
  POINTER_WRAP_DO(p, vi->odd_field_last_hl);
  // A loaded state has the VI event on its very next half-line (PrepareForState), and the
  // refresh rate of this run's fields, not of the run it was made in.
  if (pointer_wrap_is_read(p))
  {
    vi->half_line_clock_known = false;
    vi_update_refresh_rate(vi);
  }
}

// Executed after Init, before game boot
void vi_preset(video_interface_t* vi, bool _bNTSC)
{
  // NOTE: Make sure all registers are set to the correct initial state. The
  //	variables are not going to start zeroed if another game has been run
  //	previously (and mutated everything).

  vi->vertical_timing_register.EQU = 6;
  vi->vertical_timing_register.ACV = 0;

  vi->display_control_register.ENB = 1;
  vi->display_control_register.RST = 0;
  vi->display_control_register.NIN = 0;
  vi->display_control_register.DLR = 0;
  vi->display_control_register.LE0 = 0;
  vi->display_control_register.LE1 = 0;
  vi->display_control_register.FMT = _bNTSC ? 0 : 1;

  vi->h_timing_0.HLW = 429;
  vi->h_timing_0.HCE = 105;
  vi->h_timing_0.HCS = 71;
  vi->h_timing_1.HSY = 64;
  vi->h_timing_1.HBE640 = 162;
  vi->h_timing_1.HBS640 = 373;

  vi->vblank_timing_odd.PRB = 502;
  vi->vblank_timing_odd.PSB = 5;
  vi->vblank_timing_even.PRB = 503;
  vi->vblank_timing_even.PSB = 4;

  vi->burst_blanking_odd.BS0 = 12;
  vi->burst_blanking_odd.BE0 = 520;
  vi->burst_blanking_odd.BS2 = 12;
  vi->burst_blanking_odd.BE2 = 520;
  vi->burst_blanking_even.BS0 = 13;
  vi->burst_blanking_even.BE0 = 519;
  vi->burst_blanking_even.BS2 = 13;
  vi->burst_blanking_even.BE2 = 519;

  vi->xfb_info_top.Hex = 0;
  vi->xfb_info_bottom.Hex = 0;
  vi->xfb_3d_info_top.Hex = 0;
  vi->xfb_3d_info_bottom.Hex = 0;

  vi->interrupt_register[0].HCT = 430;
  vi->interrupt_register[0].VCT = 263;
  vi->interrupt_register[0].IR_MASK = 1;
  vi->interrupt_register[0].IR_INT = 0;
  vi->interrupt_register[1].HCT = 1;
  vi->interrupt_register[1].VCT = 1;
  vi->interrupt_register[1].IR_MASK = 1;
  vi->interrupt_register[1].IR_INT = 0;
  vi->interrupt_register[2].Hex = 0;
  vi->interrupt_register[3].Hex = 0;

  memset(static_cast<void*>(vi->latch_register), 0, sizeof(vi->latch_register));

  vi->picture_configuration.STD = 40;
  vi->picture_configuration.WPL = 40;

  vi->horizontal_scaling.Hex = 0;
  vi->filter_coef_tables = {};
  vi->unknown_aa_register = 0;

  DiscIO::Region region = SConfig::GetInstance().m_region;

  // 54MHz, capable of progressive scan
  vi->clock = DiscIO::IsNTSC(region);

  // Say component cable is plugged
  vi->dtv_status.component_plugged = config_get_bool(&Config::SYSCONF_PROGRESSIVE_SCAN);

  // Triforce IPL requires the DTV NTSC-J flag to be set.
  vi->dtv_status.ntsc_j = vi->system->IsTriforce() || region == DiscIO::Region::NTSC_J;

  vi->fb_width.Hex = 0;
  vi->border_hblank.Hex = 0;

  vi->ticks_last_line_start = 0;
  vi->half_line_count = 0;
  vi->half_line_of_next_si_poll = NUM_HALF_LINES_FOR_SI_POLL;  // first sampling starts at vsync
  vi->half_line_clock_known = false;

  vi_update_parameters(vi);
}

static void vi_refresh_config(video_interface_t* vi);

static void vi_config_changed(void* user)
{
  vi_refresh_config((video_interface_t*)user);
}

void vi_init(video_interface_t* vi)
{
  vi_preset(vi, true);

  vi->config_changed_callback_id = common_config_add_callback(vi_config_changed, vi);
  vi_refresh_config(vi);
}

static void vi_refresh_config(video_interface_t* vi)
{
  vi->config_early_xfb_output = config_get_bool(&Config::GFX_HACK_EARLY_XFB_OUTPUT);
  vi->config_force_progressive = config_get_bool(&Config::GFX_HACK_FORCE_PROGRESSIVE);
  vi->config_background_input = config_get_bool(&Config::MAIN_INPUT_BACKGROUND_INPUT);
  vi->config_lock_cursor = config_get_bool(&Config::MAIN_LOCK_CURSOR);
  vi->config_vi_oc_factor = config_get_bool(&Config::MAIN_VI_OVERCLOCK_ENABLE) ?
                                config_get_float(&Config::MAIN_VI_OVERCLOCK) :
                                1.0f;
  vi_update_refresh_rate(vi);
}

/* A timing register written: the half-line count and its event made right for it */
static void vi_timing_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi_sync(vi);
  *(u16*)ctx = val;
  vi_update_parameters(vi);
  vi_reschedule(vi);
}

/* An interrupt's horizontal count, which picks the half-line it is raised on */
static void vi_interrupt_lo_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi_sync(vi);
  *(u16*)ctx = val;
  vi_reschedule(vi);
}

/* An interrupt's vertical count and enable */
static void vi_interrupt_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi_sync(vi);
  *(u16*)ctx = val;
  vi_update_interrupts(vi);
  vi_reschedule(vi);
}

/* An XFB's high half: CLRPOFF clears POFF */
static void vi_xfb_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  UVIFBInfoRegister* const xfb = (UVIFBInfoRegister*)ctx;
  xfb->Hi = val;
  if (xfb->CLRPOFF)
    xfb->POFF = 0;
}

static u16 vi_vertical_beam_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi_sync(vi);
  return 1 + (vi->half_line_count) / 2;
}

static void vi_vertical_beam_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  WARN_LOG(VIDEOINTERFACE,
           "Changing vertical beam position to %#06x - not documented or implemented yet",
           (unsigned)val);
}

static u16 vi_horizontal_beam_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  u16 value;
  u16 most;
  vi_sync(vi);
  value = (u16)(1 + vi->h_timing_0.HLW *
                        (ct_ticks(&system->GetCoreTiming()) - vi->ticks_last_line_start) /
                        (vi_ticks_per_half_line(vi)));
  most = (u16)(vi->h_timing_0.HLW * 2);
  if (value < 1)
    return 1;
  return value > most ? most : value;
}

static void vi_horizontal_beam_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  WARN_LOG(VIDEOINTERFACE,
           "Changing horizontal beam position to %#06x - not documented or implemented yet",
           (unsigned)val);
}

static u16 vi_unk_aa_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return system->GetVideoInterface().unknown_aa_register >> 16;
}

static void vi_unk_aa_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi->unknown_aa_register = (vi->unknown_aa_register & 0x0000FFFF) | ((u32)val << 16);
  WARN_LOG(VIDEOINTERFACE, "Writing to the unknown AA register (hi)");
}

static u16 vi_unk_aa_lo_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return system->GetVideoInterface().unknown_aa_register & 0xFFFF;
}

static void vi_unk_aa_lo_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  vi->unknown_aa_register = (vi->unknown_aa_register & 0xFFFF0000) | val;
  WARN_LOG(VIDEOINTERFACE, "Writing to the unknown AA register (lo)");
}

/* Only some bits are written, and a reset asked for clears the interrupts */
static void vi_control_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  video_interface_t* const vi = &system->GetVideoInterface();
  UVIDisplayControlRegister tmpConfig;
  tmpConfig.Hex = val;
  vi_sync(vi);

  vi->display_control_register.ENB = tmpConfig.ENB;
  vi->display_control_register.NIN = tmpConfig.NIN;
  vi->display_control_register.DLR = tmpConfig.DLR;
  vi->display_control_register.LE0 = tmpConfig.LE0;
  vi->display_control_register.LE1 = tmpConfig.LE1;
  vi->display_control_register.FMT = tmpConfig.FMT;

  if (tmpConfig.RST)
  {
    // shuffle2 clear all data, reset to default vals, and enter idle mode
    vi->display_control_register.RST = 0;
    memset((void*)vi->interrupt_register, 0, sizeof(vi->interrupt_register));
    vi_update_interrupts(vi);
  }

  vi_update_parameters(vi);
  vi_reschedule(vi);
}

typedef struct vi_mapped_var
{
  u32 addr;
  u16* ptr;
} vi_mapped_var_t;

void vi_register_mmio(video_interface_t* vi, mmio_mapping_t* mmio, u32 base)
{
  typedef vi_mapped_var_t MappedVar;
  const MappedVar directly_mapped_vars[42] = {
      {VI_VERTICAL_TIMING, &vi->vertical_timing_register.Hex},
      {VI_HORIZONTAL_TIMING_0_HI, &vi->h_timing_0.Hi},
      {VI_HORIZONTAL_TIMING_0_LO, &vi->h_timing_0.Lo},
      {VI_HORIZONTAL_TIMING_1_HI, &vi->h_timing_1.Hi},
      {VI_HORIZONTAL_TIMING_1_LO, &vi->h_timing_1.Lo},
      {VI_VBLANK_TIMING_ODD_HI, &vi->vblank_timing_odd.Hi},
      {VI_VBLANK_TIMING_ODD_LO, &vi->vblank_timing_odd.Lo},
      {VI_VBLANK_TIMING_EVEN_HI, &vi->vblank_timing_even.Hi},
      {VI_VBLANK_TIMING_EVEN_LO, &vi->vblank_timing_even.Lo},
      {VI_BURST_BLANKING_ODD_HI, &vi->burst_blanking_odd.Hi},
      {VI_BURST_BLANKING_ODD_LO, &vi->burst_blanking_odd.Lo},
      {VI_BURST_BLANKING_EVEN_HI, &vi->burst_blanking_even.Hi},
      {VI_BURST_BLANKING_EVEN_LO, &vi->burst_blanking_even.Lo},
      {VI_FB_LEFT_TOP_LO, &vi->xfb_info_top.Lo},
      {VI_FB_RIGHT_TOP_LO, &vi->xfb_3d_info_top.Lo},
      {VI_FB_LEFT_BOTTOM_LO, &vi->xfb_info_bottom.Lo},
      {VI_FB_RIGHT_BOTTOM_LO, &vi->xfb_3d_info_bottom.Lo},
      {VI_DISPLAY_LATCH_0_HI, &vi->latch_register[0].Hi},
      {VI_DISPLAY_LATCH_0_LO, &vi->latch_register[0].Lo},
      {VI_DISPLAY_LATCH_1_HI, &vi->latch_register[1].Hi},
      {VI_DISPLAY_LATCH_1_LO, &vi->latch_register[1].Lo},
      {VI_HSCALEW, &vi->picture_configuration.Hex},
      {VI_HSCALER, &vi->horizontal_scaling.Hex},
      {VI_FILTER_COEF_0_HI, &vi->filter_coef_tables.Tables02[0].Hi},
      {VI_FILTER_COEF_0_LO, &vi->filter_coef_tables.Tables02[0].Lo},
      {VI_FILTER_COEF_1_HI, &vi->filter_coef_tables.Tables02[1].Hi},
      {VI_FILTER_COEF_1_LO, &vi->filter_coef_tables.Tables02[1].Lo},
      {VI_FILTER_COEF_2_HI, &vi->filter_coef_tables.Tables02[2].Hi},
      {VI_FILTER_COEF_2_LO, &vi->filter_coef_tables.Tables02[2].Lo},
      {VI_FILTER_COEF_3_HI, &vi->filter_coef_tables.Tables36[0].Hi},
      {VI_FILTER_COEF_3_LO, &vi->filter_coef_tables.Tables36[0].Lo},
      {VI_FILTER_COEF_4_HI, &vi->filter_coef_tables.Tables36[1].Hi},
      {VI_FILTER_COEF_4_LO, &vi->filter_coef_tables.Tables36[1].Lo},
      {VI_FILTER_COEF_5_HI, &vi->filter_coef_tables.Tables36[2].Hi},
      {VI_FILTER_COEF_5_LO, &vi->filter_coef_tables.Tables36[2].Lo},
      {VI_FILTER_COEF_6_HI, &vi->filter_coef_tables.Tables36[3].Hi},
      {VI_FILTER_COEF_6_LO, &vi->filter_coef_tables.Tables36[3].Lo},
      {VI_CLOCK, &vi->clock},
      {VI_DTV_STATUS, &vi->dtv_status.Hex},
      {VI_FBWIDTH, &vi->fb_width.Hex},
      {VI_BORDER_BLANK_END, &vi->border_hblank.Lo},
      {VI_BORDER_BLANK_START, &vi->border_hblank.Hi},
  };

  const MappedVar update_params_on_read_vars[8] = {
      {VI_VERTICAL_TIMING, &vi->vertical_timing_register.Hex},
      {VI_HORIZONTAL_TIMING_0_HI, &vi->h_timing_0.Hi},
      {VI_HORIZONTAL_TIMING_0_LO, &vi->h_timing_0.Lo},
      {VI_VBLANK_TIMING_ODD_HI, &vi->vblank_timing_odd.Hi},
      {VI_VBLANK_TIMING_ODD_LO, &vi->vblank_timing_odd.Lo},
      {VI_VBLANK_TIMING_EVEN_HI, &vi->vblank_timing_even.Hi},
      {VI_VBLANK_TIMING_EVEN_LO, &vi->vblank_timing_even.Lo},
      {VI_CLOCK, &vi->clock},
  };

  const MappedVar interrupt_lo[4] = {
      {VI_PRERETRACE_LO, &vi->interrupt_register[0].Lo},
      {VI_POSTRETRACE_LO, &vi->interrupt_register[1].Lo},
      {VI_DISPLAY_INTERRUPT_2_LO, &vi->interrupt_register[2].Lo},
      {VI_DISPLAY_INTERRUPT_3_LO, &vi->interrupt_register[3].Lo},
  };


  const MappedVar interrupt_hi[4] = {
      {VI_PRERETRACE_HI, &vi->interrupt_register[0].Hi},
      {VI_POSTRETRACE_HI, &vi->interrupt_register[1].Hi},
      {VI_DISPLAY_INTERRUPT_2_HI, &vi->interrupt_register[2].Hi},
      {VI_DISPLAY_INTERRUPT_3_HI, &vi->interrupt_register[3].Hi},
  };
  const struct
  {
    u32 addr;
    UVIFBInfoRegister* xfb;
  } xfb_hi[4] = {
      {VI_FB_LEFT_TOP_HI, &vi->xfb_info_top},
      {VI_FB_LEFT_BOTTOM_HI, &vi->xfb_info_bottom},
      {VI_FB_RIGHT_TOP_HI, &vi->xfb_3d_info_top},
      {VI_FB_RIGHT_BOTTOM_HI, &vi->xfb_3d_info_bottom},
  };
  size_t n;
  u32 i;

  // Declare all the boilerplate direct MMIOs.
  for (n = 0; n < sizeof(directly_mapped_vars) / sizeof(directly_mapped_vars[0]); n++)
  {
    mmio_register16(mmio, base | directly_mapped_vars[n].addr,
                    mmio_direct_read16(directly_mapped_vars[n].ptr, 0xFFFFFFFF),
                    mmio_direct_write16(directly_mapped_vars[n].ptr, 0xFFFFFFFF));
  }

  // Declare all the MMIOs that update timing params.
  for (n = 0; n < sizeof(update_params_on_read_vars) / sizeof(update_params_on_read_vars[0]); n++)
  {
    u16* const ptr = update_params_on_read_vars[n].ptr;
    mmio_register16(mmio, base | update_params_on_read_vars[n].addr,
                    mmio_direct_read16(ptr, 0xFFFFFFFF),
                    mmio_complex_write16(vi_timing_write, (uintptr_t)ptr));
  }

  // An interrupt's horizontal count picks the half-line it is raised on.
  for (n = 0; n < 4; n++)
  {
    u16* const ptr = interrupt_lo[n].ptr;
    mmio_register16(mmio, base | interrupt_lo[n].addr, mmio_direct_read16(ptr, 0xFFFFFFFF),
                    mmio_complex_write16(vi_interrupt_lo_write, (uintptr_t)ptr));
  }

  // XFB related MMIOs that require special handling on writes.
  for (n = 0; n < 4; n++)
  {
    mmio_register16(mmio, base | xfb_hi[n].addr, mmio_direct_read16(&xfb_hi[n].xfb->Hi, 0xFFFFFFFF),
                    mmio_complex_write16(vi_xfb_hi_write, (uintptr_t)xfb_hi[n].xfb));
  }

  // MMIOs with unimplemented writes that trigger warnings.
  mmio_register16(mmio, base | VI_VERTICAL_BEAM_POSITION,
                  mmio_complex_read16(vi_vertical_beam_read, 0),
                  mmio_complex_write16(vi_vertical_beam_write, 0));
  mmio_register16(mmio, base | VI_HORIZONTAL_BEAM_POSITION,
                  mmio_complex_read16(vi_horizontal_beam_read, 0),
                  mmio_complex_write16(vi_horizontal_beam_write, 0));

  // The following MMIOs are interrupts related and update interrupt status
  // on writes.
  for (n = 0; n < 4; n++)
  {
    u16* const ptr = interrupt_hi[n].ptr;
    mmio_register16(mmio, base | interrupt_hi[n].addr, mmio_direct_read16(ptr, 0xFFFFFFFF),
                    mmio_complex_write16(vi_interrupt_hi_write, (uintptr_t)ptr));
  }

  // Unknown anti-aliasing related MMIO register: puts a warning on log and
  // needs to shift/mask when reading/writing.
  mmio_register16(mmio, base | VI_UNK_AA_REG_HI, mmio_complex_read16(vi_unk_aa_hi_read, 0),
                  mmio_complex_write16(vi_unk_aa_hi_write, 0));
  mmio_register16(mmio, base | VI_UNK_AA_REG_LO, mmio_complex_read16(vi_unk_aa_lo_read, 0),
                  mmio_complex_write16(vi_unk_aa_lo_write, 0));

  // Control register writes only updates some select bits, and additional
  // processing needs to be done if a reset is requested.
  mmio_register16(mmio, base | VI_CONTROL_REGISTER,
                  mmio_direct_read16(&vi->display_control_register.Hex, 0xFFFFFFFF),
                  mmio_complex_write16(vi_control_write, 0));

  // Map 8 bit reads (not writes) to 16 bit reads.
  for (i = 0; i < 0x1000; i += 2)
  {
    mmio_register8(mmio, base | i, mmio_read_to_larger8(mmio, base | i, 8), mmio_invalid_write8());
    mmio_register8(mmio, base | (i + 1), mmio_read_to_larger8(mmio, base | i, 0),
                   mmio_invalid_write8());
  }

  // Map 32 bit reads and writes to 16 bit reads and writes.
  for (i = 0; i < 0x1000; i += 4)
  {
    mmio_register32(mmio, base | i, mmio_read_to_smaller32(mmio, base | i, base | (i + 2)),
                    mmio_write_to_smaller32(mmio, base | i, base | (i + 2)));
  }
}

void vi_update_interrupts(video_interface_t* vi)
{
  if ((vi->interrupt_register[0].IR_INT && vi->interrupt_register[0].IR_MASK) ||
      (vi->interrupt_register[1].IR_INT && vi->interrupt_register[1].IR_MASK) ||
      (vi->interrupt_register[2].IR_INT && vi->interrupt_register[2].IR_MASK) ||
      (vi->interrupt_register[3].IR_INT && vi->interrupt_register[3].IR_MASK))
  {
    pi_set_interrupt(&vi->system->GetProcessorInterface(), PI_INT_CAUSE_VI, true);
  }
  else
  {
    pi_set_interrupt(&vi->system->GetProcessorInterface(), PI_INT_CAUSE_VI, false);
  }
}

u32 vi_xfb_address_top(const video_interface_t* vi)
{
  if (vi->xfb_info_top.POFF)
    return vi->xfb_info_top.FBB << 5;
  else
    return vi->xfb_info_top.FBB;
}

u32 vi_xfb_address_bottom(const video_interface_t* vi)
{
  // POFF for XFB bottom is connected to POFF for XFB top
  if (vi->xfb_info_top.POFF)
    return vi->xfb_info_bottom.FBB << 5;
  else
    return vi->xfb_info_bottom.FBB;
}

static u32 vi_half_lines_per_even_field(const video_interface_t* vi)
{
  return (3 * vi->vertical_timing_register.EQU + vi->vblank_timing_even.PRB +
          2 * vi->vertical_timing_register.ACV + vi->vblank_timing_even.PSB);
}

static u32 vi_half_lines_per_odd_field(const video_interface_t* vi)
{
  return (3 * vi->vertical_timing_register.EQU + vi->vblank_timing_odd.PRB +
          2 * vi->vertical_timing_register.ACV + vi->vblank_timing_odd.PSB);
}

static u32 vi_ticks_per_even_field(const video_interface_t* vi)
{
  return vi_ticks_per_half_line(vi) * vi_half_lines_per_even_field(vi);
}

static u32 vi_ticks_per_odd_field(const video_interface_t* vi)
{
  return vi_ticks_per_half_line(vi) * vi_half_lines_per_odd_field(vi);
}

// Get the aspect ratio of VI's active area.
float vi_aspect_ratio(const video_interface_t* vi)
{
  // The picture of a PAL/NTSC TV signal is defined to have a 4:3 aspect ratio,
  // but it's only 4:3 if the picture fill the entire active area.
  // All games configure VideoInterface to add padding in both the horizontal and vertical
  // directions and most games also do a slight horizontal scale.
  // This means that XFB never fills the entire active area and is therefore almost never 4:3

  // To work out the correct aspect ratio of the XFB, we need to know how VideoInterface's
  // currently configured active area compares to the active area of a stock PAL or NTSC
  // signal (which would be 4:3)

  // This function only deals with standard aspect ratios. For widescreen aspect ratios,
  // multiply the result by 1.33333... (the ratio between 16:9 and 4:3)

  // 1. Get our active area in BT.601 samples (more or less pixels)
  int active_lines = vi->vertical_timing_register.ACV;
  int active_width_samples = (vi->h_timing_0.HLW + vi->h_timing_1.HBS640 - vi->h_timing_1.HBE640);

  // 2. TVs are analog and don't have pixels. So we convert to seconds.
  const auto ticks_per_halfline = vi_nominal_ticks_per_half_line(vi);
  float tick_length = (1.0f / st_ticks_per_second(&vi->system->GetSystemTimers()));
  float vertical_period = tick_length * ticks_per_halfline * vi_half_lines_per_even_field(vi);
  float horizontal_period = tick_length * ticks_per_halfline * 2;
  float vertical_active_area = active_lines * horizontal_period;
  float horizontal_active_area = tick_length * vi_ticks_per_sample(vi) * active_width_samples;

  // We are approximating the horizontal/vertical flyback transformers that control the
  // position of the electron beam on the screen. Our flyback transformers create a
  // perfect Sawtooth wave, with a smooth rise and a fall that takes zero time.
  // For more accurate emulation of video signals out of the 525 or 625 line standards,
  // it might be necessary to emulate a less precise flyback transformer with more flaws.
  // But those modes aren't officially supported by TVs anyway and could behave differently
  // on different TVs.

  // 3. Calculate the ratio of active time to total time for VI's active area
  float vertical_active_ratio = vertical_active_area / vertical_period;
  float horizontal_active_ratio = horizontal_active_area / horizontal_period;

  // 4. And then scale the ratios to typical PAL/NTSC signals.
  //    NOTE: With the exception of selecting between PAL-M and NTSC color encoding on Brazilian
  //          GameCubes, the FMT field doesn't actually do anything on real hardware. But
  //          Nintendo's SDK always sets it appropriately to match the number of lines.
  if (vi->display_control_register.FMT == 1)  // 625 line TV (PAL)
  {
    // PAL defines the horizontal active area as 52us of the 64us line.
    // BT.470-6 defines the blanking period as 12.0us +0.0 -0.3 [table on page 5]
    horizontal_active_ratio *= 64.0f / 52.0f;
    // PAL defines the vertical active area as 576 of 625 lines.
    vertical_active_ratio *= 625.0f / 576.0f;
    // TODO: Should PAL60 games go through the 625 or 525 line codepath?
    //       The resulting aspect ratio is close, but not identical.
  }
  else  // 525 line TV (NTSC or PAL-M)
  {
    // The NTSC standard doesn't define it's active area very well.
    // The line is 63.55555..us long, which is derived from 1.001 / (30 * 525)
    // but the blanking area is defined with a large amount of slack in the SMPTE 170M-2004
    // standard, 10.7us +0.3 -0.2 [derived from table on page 9]
    // The BT.470-6 standard provides a different number of 10.9us +/- 0.2 [table on page 5]
    // This results in an active area between 52.5555us and 53.05555us
    // Lots of different numbers float around the Internet including:
    //   * 52.655555.. us --
    //   http://web.archive.org/web/20140218044518/http://lipas.uwasa.fi/~f76998/video/conversion/
    //   * 52.66 us -- http://www.ni.com/white-paper/4750/en/
    //   * 52.6 us -- http://web.mit.edu/6.111/www/f2008/handouts/L12.pdf
    //
    // None of these website provide primary sources for their numbers, back in the days of
    // analog, TV signal timings were not that precise to start with and it never got standardized
    // during the move to digital.
    // We are just going to use 52.655555.. as most other numbers on the Internet appear to be a
    // simplification of it. 53.655555.. is a blanking period of 10.9us, matching the BT.470-6
    // standard
    // and within tolerance of the SMPTE 170M-2004 standard.
    horizontal_active_ratio *= 63.555555f / 52.655555f;
    // Even 486 active lines isn't completely agreed upon.
    // Depending on how you count the two half lines you could get 485 or 484
    vertical_active_ratio *= 525.0f / 486.0f;
  }

  // 5. Calculate the final ratio and scale to 4:3
  float ratio = horizontal_active_ratio / vertical_active_ratio;
  const bool running_fifo_log = fifop_is_running_with_fake_vi_updates(vi->system->GetFifoPlayer());
  if (std::isnormal(ratio) &&      // Check we have a sane ratio without any infs/nans/zeros
      !running_fifo_log)           // we don't know the correct ratio for fifos
    return ratio * (4.0f / 3.0f);  // Scale to 4:3
  else
    return (4.0f / 3.0f);  // VI isn't initialized correctly, just return 4:3 instead
}

// This function updates:
// a) the scanlines that are considered the 'active region' of each field
// b) the equivalent refresh rate for the current timing configuration
//
// Each pair of fields is laid out like:
// [typical values are for NTSC interlaced]
//
// <---------- one scanline width ---------->
// EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE
// ... lines omitted, 9 total E scanlines
// ... is typical
// EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE
// RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR
// ... lines omitted, 12 total R scanlines
// ... is typical
// RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR
// AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
// ... lines omitted, 240 total A scanlines
// ... is typical
// AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
// SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS
// SSSSSSSSSSSSSSSSSSSSSeeeeeeeeeeeeeeeeeeeee
// eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee
// ... lines omitted, 9 total e scanlines
// ... is typical
// eeeeeeeeeeeeeeeeeeeeerrrrrrrrrrrrrrrrrrrrr
// rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr
// ... lines omitted, 12.5 total r scanlines
// ... is typical
// rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr
// aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
// ... line omitted, 240 total a scanlines
// ... is typical
// aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
// ssssssssssssssssssssssssssssssssssssssssss
//
// Uppercase is field 1, lowercase is field 2
// E,e = pre-equ/vert-sync/post-equ
//     = (vertical_timing_register.EQU*3) half-scanlines
// R,r = preblanking
//     = (vblank_timing_x.PRB) half-scanlines
// A,a = active lines
//     = (vertical_timing_register.ACV*2) half-scanlines
// S,s = postblanking
//     = (vblank_timing_x.PSB) half-scanlines
//
// NB: for double-strike modes, the second field
//     does not get offset by half a scanline
//
// Some example video line layouts, based on values from titles:
// LXXX = Video line XXX, 0-based; hlYYYY = Video halfline YYYY, 0-based
// PAL
// EQU = 5
// ACV = 287
// OddPRB = 35
// OddPSB = 1
// EvenPRB = 36
// EvenPSB = 0
// L000 [ EQU | EQU ] [hl0000:hl0001]
// L001 [ EQU | EQU ] [hl0002:hl0003]
// ...
// L005 [ EQU | EQU ] [hl0010:hl0011]
// L006 [ EQU | EQU ] [hl0012:hl0013]
// L007 [ EQU | oPR ] [hl0014:hl0015]
// L008 [ oPR | oPR ] [hl0016:hl0017]
// L009 [ oPR | oPR ] [hl0018:hl0019]
// ...
// L023 [ oPR | oPR ] [hl0046:hl0047]
// L024 [ oPR | oPR ] [hl0048:hl0049]
// L025 [ ACV | ACV ] [hl0050:hl0051]
// L026 [ ACV | ACV ] [hl0052:hl0053]
// ...
// L310 [ ACV | ACV ] [hl0620:hl0621]
// L311 [ ACV | ACV ] [hl0622:hl0623]
// L312 [ oPS | EQU ] [hl0624:hl0625]
// L313 [ EQU | EQU ] [hl0626:hl0627]
// L314 [ EQU | EQU ] [hl0628:hl0629]
// ...
// L318 [ EQU | EQU ] [hl0636:hl0637]
// L319 [ EQU | EQU ] [hl0638:hl0639]
// L320 [ ePR | ePR ] [hl0640:hl0641]
// L321 [ ePR | ePR ] [hl0642:hl0643]
// ...
// L336 [ ePR | ePR ] [hl0672:hl0673]
// L337 [ ePR | ePR ] [hl0674:hl0675]
// L338 [ ACV | ACV ] [hl0676:hl0677]
// L339 [ ACV | ACV ] [hl0678:hl0679]
// ...
// L623 [ ACV | ACV ] [hl1246:hl1247]
// L624 [ ACV | ACV ] [hl1248:hl1249]
// (no ePS)
//
// NTSC
// EQU=6
// ACV=240
// OddPRB=24
// OddPSB=3
// EvenPRB=25
// EvenPSB=2
// L000 [ EQU | EQU ] [hl0000:hl0001]
// L001 [ EQU | EQU ] [hl0002:hl0003]
// ...
// L007 [ EQU | EQU ] [hl0014:hl0015]
// L008 [ EQU | EQU ] [hl0016:hl0017]
// L009 [ oPR | oPR ] [hl0018:hl0019]
// L010 [ oPR | oPR ] [hl0020:hl0021]
// ...
// L019 [ oPR | oPR ] [hl0038:hl0039]
// L020 [ oPR | oPR ] [hl0040:hl0041]
// L021 [ ACV | ACV ] [hl0042:hl0043]
// L022 [ ACV | ACV ] [hl0044:hl0045]
// ...
// L259 [ ACV | ACV ] [hl0518:hl0519]
// L260 [ ACV | ACV ] [hl0520:hl0521]
// L261 [ oPS | oPS ] [hl0522:hl0523]
// L262 [ oPS | EQU ] [hl0524:hl0525]
// L263 [ EQU | EQU ] [hl0526:hl0527]
// ...
// L270 [ EQU | EQU ] [hl0540:hl0541]
// L271 [ EQU | ePR ] [hl0542:hl0543]
// L272 [ ePR | ePR ] [hl0544:hl0545]
// L273 [ ePR | ePR ] [hl0546:hl0547]
// ...
// L282 [ ePR | ePR ] [hl0564:hl0565]
// L283 [ ePR | ePR ] [hl0566:hl0567]
// L284 [ ACV | ACV ] [hl0568:hl0569]
// L285 [ ACV | ACV ] [hl0570:hl0571]
// ...
// L522 [ ACV | ACV ] [hl1044:hl1045]
// L523 [ ACV | ACV ] [hl1046:hl1047]
// L524 [ ePS | ePS ] [hl1048:hl1049]

void vi_update_parameters(video_interface_t* vi)
{
  const u32 equ_hl = 3 * vi->vertical_timing_register.EQU;
  const u32 acv_hl = 2 * vi->vertical_timing_register.ACV;

  // Odd field:
  vi->odd_field_first_hl = equ_hl + vi->vblank_timing_odd.PRB;
  const u32 odd_field_end = vi->odd_field_first_hl + acv_hl;
  vi->odd_field_last_hl = odd_field_end - 1;

  // Many GC games establish differing PRB/PSB values for odd/even fields.
  // Added together they are equal, but because we OutputField *before* PSB
  //  that can result in inconsistent pacing between odd/even fields.
  // This will adjust the even-field to match the odd-field pacing,
  //  accounting for the otherwise-ignored even-field PSB.
  const s32 odd_even_psb_diff = vi->vblank_timing_odd.PSB - vi->vblank_timing_even.PSB;

  // Even field:
  vi->even_field_first_hl = odd_field_end + vi->vblank_timing_odd.PSB + equ_hl +
                          vi->vblank_timing_even.PRB - odd_even_psb_diff;
  vi->even_field_last_hl = vi->even_field_first_hl + acv_hl - 1;

  vi_update_refresh_rate(vi);
}

static void vi_update_refresh_rate(video_interface_t* vi)
{
  vi->target_refresh_rate_numerator = st_ticks_per_second(&vi->system->GetSystemTimers()) * 2;
  vi->target_refresh_rate_denominator = vi_ticks_per_even_field(vi) + vi_ticks_per_odd_field(vi);
  vi->target_refresh_rate =
      static_cast<double>(vi->target_refresh_rate_numerator) / vi->target_refresh_rate_denominator;
}

double vi_target_refresh_rate(const video_interface_t* vi)
{
  return vi->target_refresh_rate;
}

u32 vi_target_refresh_rate_numerator(const video_interface_t* vi)
{
  return vi->target_refresh_rate_numerator;
}

u32 vi_target_refresh_rate_denominator(const video_interface_t* vi)
{
  return vi->target_refresh_rate_denominator;
}

u32 vi_ticks_per_sample(const video_interface_t* vi)
{
  return 2 * st_ticks_per_second(&vi->system->GetSystemTimers()) / CLOCK_FREQUENCIES[vi->clock & 1];
}

u32 vi_nominal_ticks_per_half_line(const video_interface_t* vi)
{
  return vi_ticks_per_sample(vi) * vi->h_timing_0.HLW;
}

u32 vi_ticks_per_half_line(const video_interface_t* vi)
{
  return vi_nominal_ticks_per_half_line(vi) / vi->config_vi_oc_factor;
}

u32 vi_ticks_per_field(const video_interface_t* vi)
{
  return vi_ticks_per_even_field(vi);
}

static void vi_log_field(const video_interface_t* vi, FieldType field, u32 xfb_address)
{
  static const char* const field_type_names[2] = {"Odd", "Even"};

  const UVIVBlankTimingRegister* const vert_timing[2] = {
      &vi->vblank_timing_odd,
      &vi->vblank_timing_even,
  };

  const auto field_index = static_cast<size_t>(field);

  DEBUG_LOG(VIDEOINTERFACE,
            "(VI->BeginField): Address: %08X | WPL %u | STD %u | EQ %u | PRB %u | "
            "ACV %u | PSB %u | Field %s",
            xfb_address, (unsigned)vi->picture_configuration.WPL,
            (unsigned)vi->picture_configuration.STD, (unsigned)vi->vertical_timing_register.EQU,
            vert_timing[field_index]->PRB, (unsigned)vi->vertical_timing_register.ACV,
            vert_timing[field_index]->PSB, field_type_names[field_index]);

  DEBUG_LOG(VIDEOINTERFACE, "HorizScaling: %04x | fbwidth %u | %u | %u",
            (unsigned)vi->horizontal_scaling.Hex, (unsigned)vi->fb_width.Hex,
            vi_ticks_per_even_field(vi), vi_ticks_per_odd_field(vi));
}

static void vi_output_field(video_interface_t* vi, FieldType field, u64 ticks)
{
  // Could we fit a second line of data in the stride?
  // (Datel's Wii FreeLoaders are the only titles known to set WPL to 0)
  bool potentially_interlaced_xfb =
      vi->picture_configuration.WPL != 0 &&
      ((vi->picture_configuration.STD / vi->picture_configuration.WPL) == 2);
  // Are there an odd number of half-lines per field (definition of interlaced video)
  bool interlaced_video_mode = (vi_half_lines_per_even_field(vi) & 1) == 1;

  u32 fbStride = vi->picture_configuration.STD * 16;
  u32 fbWidth = vi->picture_configuration.WPL * 16;
  u32 fbHeight = vi->vertical_timing_register.ACV;

  u32 xfbAddr;

  if (field == FieldType::Even)
  {
    xfbAddr = vi_xfb_address_bottom(vi);
  }
  else
  {
    xfbAddr = vi_xfb_address_top(vi);
  }

  // Multiply the stride by 2 to get the byte offset for each subsequent line.
  fbStride *= 2;

  if (potentially_interlaced_xfb && interlaced_video_mode &&
      vi->config_force_progressive)
  {
    // Strictly speaking, in interlaced mode, we're only supposed to read
    // half of the lines of the XFB, and use that to display a field; the
    // other lines are unspecified junk.  However, in practice, we can
    // almost always double the vertical resolution of the output by
    // forcing progressive output: there's usually useful data in the
    // other field.  One notable exception: the title screen teaser
    // videos in Metroid Prime don't render correctly using this hack.
    fbStride /= 2;
    fbHeight *= 2;

    // PRB for the different fields should only ever differ by 1 in
    // interlaced mode, and which is less determines which field
    // has the first line. For the field with the second line, we
    // offset the xfb by (-stride_of_one_line) to get the start
    // address of the full xfb.
    if (field == FieldType::Odd && vi->vblank_timing_odd.PRB == vi->vblank_timing_even.PRB + 1 &&
        xfbAddr)
    {
      xfbAddr -= fbStride;
    }

    if (field == FieldType::Even && vi->vblank_timing_odd.PRB == vi->vblank_timing_even.PRB - 1 &&
        xfbAddr)
    {
      xfbAddr -= fbStride;
    }
  }

  vi_log_field(vi, field, xfbAddr);

  // Outputting the entire frame using a single set of VI register values isn't accurate, as games
  // can change the register values during scanout. To correctly emulate the scanout process, we
  // would need to collate all changes to the VI registers during scanout.
  if (xfbAddr)
    g_video_backend->Video_OutputXFB(xfbAddr, fbWidth, fbStride, fbHeight, ticks);
}

static void vi_begin_field(video_interface_t* vi, FieldType field, u64 ticks)
{
  // Outputting the frame at the beginning of scanout reduces latency. This assumes the game isn't
  // going to change the VI registers while a frame is scanning out.
  if (vi->config_early_xfb_output)
    vi_output_field(vi, field, ticks);
}

static void vi_end_field(video_interface_t* vi, FieldType field, u64 ticks)
{
  // If the game does change VI registers while a frame is scanning out, we can defer output
  // until the end so the last register values are used. This still isn't accurate, but it does
  // produce more acceptable results in some problematic cases.
  // Currently, this is only known to be necessary to eliminate flickering in WWE Crush Hour.
  if (!vi->config_early_xfb_output)
    vi_output_field(vi, field, ticks);

  hookable_event_trigger(&vi->system->GetVideoEvents().vi_end_field_event, nullptr);
}

// Purpose: Send VI interrupt when triggered
// Run when: When a frame is scanned (progressive/interlace)
void vi_update(video_interface_t* vi, u64 ticks)
{
  u32 i;
  constexpr u32 odd_field_begin = 0;
  // Even-field begins where the odd-field ends.
  const u32 even_field_begin = vi_half_lines_per_odd_field(vi);

  const bool is_at_field_boundary =
      vi->half_line_count == odd_field_begin || vi->half_line_count == even_field_begin;

  // If this half-line is at some boundary of the "active video lines" in either field, we either
  // need to (a) send a request to the GPU thread to actually render the XFB, or (b) increment
  // the number of frames we've actually drawn

  if (vi->half_line_count == vi->odd_field_first_hl)
  {
    vi_begin_field(vi, FieldType::Odd, ticks);
  }
  else if (vi->half_line_count == vi->even_field_first_hl)
  {
    vi_begin_field(vi, FieldType::Even, ticks);
  }
  else if (vi->half_line_count == vi->odd_field_last_hl)
  {
    vi_end_field(vi, FieldType::Odd, ticks);
  }
  else if (vi->half_line_count == vi->even_field_last_hl)
  {
    vi_end_field(vi, FieldType::Even, ticks);
  }

  // If this half-line is at a field boundary, deal with frame stepping before potentially
  // dealing with SI polls, but after potentially sending a swap request to the GPU thread

  if (is_at_field_boundary)
    Core::Callback_NewField(*vi->system);

  // If an SI poll is scheduled to happen on this half-line, do it!
  if (vi->half_line_count == vi->half_line_of_next_si_poll)
  {
    Core::UpdateInputGate(!vi->config_background_input, vi->config_lock_cursor);
    serial_interface_t* const si = &vi->system->GetSerialInterface();
    si_update_devices(si);
    vi->half_line_of_next_si_poll += 2 * si_poll_x_lines(si);
  }

  // If this half-line is at the actual boundary of either field, schedule an SI poll to happen
  // some number of half-lines in the future

  if (is_at_field_boundary)
  {
    // first results start at vsync
    vi->half_line_of_next_si_poll = vi->half_line_count + NUM_HALF_LINES_FOR_SI_POLL;
  }

  // Move to the next half-line and potentially roll-over the count to zero. If we've reached
  // the beginning of a new full-line, update the timer

  ++vi->half_line_count;
  if (vi->half_line_count == vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi))
  {
    vi->half_line_count = 0;
  }

  if (!(vi->half_line_count & 1))
  {
    vi->ticks_last_line_start = ticks;
  }

  // Check if we need to assert IR_INT. Note that the granularity of our current horizontal
  // position is limited to half-lines.

  for (i = 0; i < 4; i++)
  {
    UVIInterruptRegister* const reg = &vi->interrupt_register[i];
    u32 target_halfline = (reg->HCT > vi->h_timing_0.HLW) ? 1 : 0;
    if ((1 + (vi->half_line_count) / 2 == reg->VCT) &&
        ((vi->half_line_count & 1) == target_halfline))
    {
      reg->IR_INT = 1;
    }
  }

  vi_update_interrupts(vi);
}

/* What Update does on a half-line besides counting it: a field's first
 * or last line, a field boundary, the SI poll, or an interrupt raised on
 * the half-line the count moves to. */
static bool vi_half_line_has_work(const video_interface_t* vi, u32 half_line)
{
  u32 i;
  const u32 total = vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);
  const u32 next = half_line + 1 == total ? 0 : half_line + 1;
  if (half_line == 0 || half_line == vi_half_lines_per_odd_field(vi) ||
      half_line == vi->odd_field_first_hl || half_line == vi->even_field_first_hl ||
      half_line == vi->odd_field_last_hl || half_line == vi->even_field_last_hl ||
      half_line == vi->half_line_of_next_si_poll)
  {
    return true;
  }
  for (i = 0; i < 4; i++)
  {
    const UVIInterruptRegister* const reg = &vi->interrupt_register[i];
    const u32 target_halfline = (reg->HCT > vi->h_timing_0.HLW) ? 1 : 0;
    if (1 + next / 2 == reg->VCT && (next & 1) == target_halfline)
      return true;
  }
  return false;
}

/* A half-line with work, as a distance from count, if nearer than *best. */
static void NearerWork(u32 half_line, u32 count, u32 total, u32* best)
{
  if (half_line < total)
  {
    const u32 distance = half_line >= count ? half_line - count : half_line + total - count;
    if (distance < *best)
      *best = distance;
  }
}

/* Half-lines from the count to the next with work (0: the count's own),
 * as HalfLineHasWork would find them one by one: the nearest of the few
 * that can have any. */
static u32 vi_steps_to_work(const video_interface_t* vi)
{
  u32 i;
  const u32 total = vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);
  const u32 count = vi->half_line_count;
  u32 best = total;
  if (count >= total)
  {
    /* past the frame's end the count only grows, as Update has it: one by one */
    u32 half_line = count;
    u32 ahead = 0;
    while (ahead < 2 * total + 2 && !vi_half_line_has_work(vi, half_line))
    {
      half_line = half_line + 1 == total ? 0 : half_line + 1;
      ahead++;
    }
    return ahead;
  }
  NearerWork(0, count, total, &best);
  NearerWork(vi_half_lines_per_odd_field(vi), count, total, &best);
  NearerWork(vi->odd_field_first_hl, count, total, &best);
  NearerWork(vi->even_field_first_hl, count, total, &best);
  NearerWork(vi->odd_field_last_hl, count, total, &best);
  NearerWork(vi->even_field_last_hl, count, total, &best);
  NearerWork(vi->half_line_of_next_si_poll, count, total, &best);
  for (i = 0; i < 4; i++)
  {
    const UVIInterruptRegister* const reg = &vi->interrupt_register[i];
    /* raised as the count moves to 2 * (VCT - 1) + target: from the half-line before */
    const u32 target_halfline = (reg->HCT > vi->h_timing_0.HLW) ? 1 : 0;
    if (reg->VCT >= 1)
    {
      const u32 next = 2 * (reg->VCT - 1) + target_halfline;
      if (next < total)
        NearerWork(next == 0 ? total - 1 : next - 1, count, total, &best);
    }
  }
  return best;
}

/* The count after steps half-lines with no work, as Update counts them:
 * it wraps only on reaching the frame's end exactly. */
static u32 CountAfter(u32 count, u32 steps, u32 total)
{
  return count + steps == total ? 0 : count + steps;
}

/* Every half-line due by now; with_work false stops at one with work,
 * which its event runs. A run of ones with none is counted at once, as
 * Update would count them one by one: the count, and the start of the
 * last full line among them. */
static void vi_catch_up(video_interface_t* vi, u64 now, bool with_work)
{
  if (!vi->half_line_clock_known)
    return;
  while (vi->next_half_line_ticks <= now)
  {
    const u32 ticks_per_half_line = vi_ticks_per_half_line(vi);
    const u32 steps = vi_steps_to_work(vi);
    if (steps == 0)
    {
      const u64 ticks = vi->next_half_line_ticks;
      if (!with_work)
        return;
      vi_update(vi, ticks);
      vi->next_half_line_ticks = ticks + vi_ticks_per_half_line(vi);
      continue;
    }
    {
      const u32 total = vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);
      const u64 due = ticks_per_half_line ?
                          (now - vi->next_half_line_ticks) / ticks_per_half_line + 1 :
                          steps;
      const u32 k = due < steps ? static_cast<u32>(due) : steps;
      const u32 after = CountAfter(vi->half_line_count, k, total);
      /* the last of the k whose count is even starts a line: the k-th, or the one before */
      u32 even_step = 0;
      if (!(after & 1))
        even_step = k;
      else if (k >= 2)
        even_step = k - 1;
      if (even_step)
      {
        vi->ticks_last_line_start =
            vi->next_half_line_ticks + static_cast<u64>(even_step - 1) * ticks_per_half_line;
      }
      vi->half_line_count = after;
      vi->next_half_line_ticks += static_cast<u64>(k) * ticks_per_half_line;
    }
  }
}

/* When the next half-line with work is due, counting as Update would. */
static u64 vi_next_work_ticks(const video_interface_t* vi)
{
  return vi->next_half_line_ticks +
         static_cast<u64>(vi_steps_to_work(vi)) * vi_ticks_per_half_line(vi);
}

void vi_on_event(video_interface_t* vi, u64 event_ticks)
{
  auto& core_timing = vi->system->GetCoreTiming();
  if (!vi->half_line_clock_known)
  {
    /* the first event after boot or a load is on the very next half-line */
    vi->next_half_line_ticks = event_ticks;
    vi->half_line_clock_known = true;
  }
  vi_catch_up(vi, event_ticks, true);
  ct_schedule_event(&core_timing, static_cast<s64>(vi_next_work_ticks(vi) - ct_ticks(&core_timing)),
                    vi->system->GetSystemTimers().event_type_vi, 0, CT_FROM_CPU);
}

void vi_sync(video_interface_t* vi)
{
  vi_catch_up(vi, ct_processed_ticks(&vi->system->GetCoreTiming()), false);
}

/* The half-line count as it would be at ticks, counting without changing
 * anything: for a thread that reads it but does not own it. */
static u32 vi_half_line_at(const video_interface_t* vi, u64 ticks)
{
  const u32 total = vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);
  const u32 ticks_per_half_line = vi_ticks_per_half_line(vi);
  u32 steps;
  u64 due;
  if (!vi->half_line_clock_known || vi->next_half_line_ticks > ticks || !ticks_per_half_line)
    return vi->half_line_count;
  steps = vi_steps_to_work(vi);
  due = (ticks - vi->next_half_line_ticks) / ticks_per_half_line + 1;
  return CountAfter(vi->half_line_count, due < steps ? static_cast<u32>(due) : steps, total);
}

void vi_reschedule(video_interface_t* vi)
{
  auto& core_timing = vi->system->GetCoreTiming();
  ct_event_type_t* const event = vi->system->GetSystemTimers().event_type_vi;
  if (!vi->half_line_clock_known || !event)
    return;
  const s64 until = static_cast<s64>(vi_next_work_ticks(vi) - ct_ticks(&core_timing));
  ct_remove_event(&core_timing, event);
  ct_schedule_event(&core_timing, until > 0 ? until : 0, event, 0, CT_FROM_CPU);
}

void vi_prepare_for_state(video_interface_t* vi)
{
  auto& core_timing = vi->system->GetCoreTiming();
  ct_event_type_t* const event = vi->system->GetSystemTimers().event_type_vi;
  if (!vi->half_line_clock_known || !event)
    return;
  vi_sync(vi);
  const s64 until = static_cast<s64>(vi->next_half_line_ticks - ct_ticks(&core_timing));
  ct_remove_event(&core_timing, event);
  ct_schedule_event(&core_timing, until > 0 ? until : 0, event, 0, CT_FROM_CPU);
  /* the event is the very next half-line's again: the next one picks the clock up from it */
  vi->half_line_clock_known = false;
}

// Create a fake VI mode for a fifolog
void vi_fake_update(video_interface_t* vi, u32 xfb_address, u32 fb_width, u32 fb_stride,
                                         u32 fb_height)
{
  /* Called where the GPU runs: the CPU thread in single core, which owns the
   * count, and the GPU thread in dual core, which only reads it. */
  const bool cpu_thread = Core::IsCPUThread();
  if (cpu_thread)
    vi_sync(vi);
  bool interlaced = fb_height > 480 / 2;
  if (interlaced)
  {
    fb_height = fb_height / 2;
    fb_stride = fb_stride * 2;
  }

  vi->xfb_info_top.POFF = 1;
  vi->xfb_info_bottom.POFF = 1;
  vi->vertical_timing_register.ACV = fb_height;
  vi->vertical_timing_register.EQU = 6;
  vi->vblank_timing_odd.PRB = 502 - fb_height * 2;
  vi->vblank_timing_odd.PSB = 5;
  vi->vblank_timing_even.PRB = 503 - fb_height * 2;
  vi->vblank_timing_even.PSB = 4;
  vi->picture_configuration.WPL = fb_width / 16;
  vi->picture_configuration.STD = (fb_stride / 2) / 16;

  vi_update_parameters(vi);

  u32 total_halflines = vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);

  const u32 half_line = cpu_thread ?
                            vi->half_line_count :
                            vi_half_line_at(vi, ct_processed_ticks(&vi->system->GetCoreTiming()));
  if ((half_line - vi->even_field_first_hl) % total_halflines <
      (half_line - vi->odd_field_first_hl) % total_halflines)
  {
    // Even/Bottom field is next.
    vi->xfb_info_bottom.FBB = interlaced ? (xfb_address + fb_width * 2) >> 5 : xfb_address >> 5;
  }
  else
  {
    // Odd/Top field is next
    vi->xfb_info_top.FBB = (xfb_address >> 5);
  }

  if (cpu_thread)
    vi_reschedule(vi);
}

