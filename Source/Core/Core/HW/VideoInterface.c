/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/VideoInterface.h"

#include <float.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "DiscIO/Enums.h"
#include "VideoCommon/VideoC.h"

#define VI_WARN COMMON_LOG_LWARNING, COMMON_LOG_VIDEOINTERFACE, __FILE__, __LINE__
#define VI_DEBUG COMMON_LOG_LDEBUG, COMMON_LOG_VIDEOINTERFACE, __FILE__, __LINE__

#define VI_NUM_INTERRUPTS 4

/* How long an SI poll takes, in half-lines */
#define VI_HALF_LINES_FOR_SI_POLL (7 * 2 + 1)

/* A half-line's width before a game sets one, in samples */
#define VI_DEFAULT_HALF_LINE_WIDTH 429

typedef enum vi_field
{
   VI_FIELD_ODD,
   VI_FIELD_EVEN
} vi_field_t;

/* A register of memory, and what a write to it does besides */
typedef struct vi_register
{
   u32 address;
   size_t offset;
   mmio_write16_fn_t write; /* NULL for nothing */
} vi_register_t;

/* The timing the registers set */

static u32 vi_half_lines_per_even_field(const video_interface_t *vi)
{
   return 3u * vi->vertical_timing_register.EQU + vi->vblank_timing_even.PRB
      + 2u * vi->vertical_timing_register.ACV + vi->vblank_timing_even.PSB;
}

static u32 vi_half_lines_per_odd_field(const video_interface_t *vi)
{
   return 3u * vi->vertical_timing_register.EQU + vi->vblank_timing_odd.PRB
      + 2u * vi->vertical_timing_register.ACV + vi->vblank_timing_odd.PSB;
}

static u32 vi_half_lines_per_frame(const video_interface_t *vi)
{
   return vi_half_lines_per_even_field(vi) + vi_half_lines_per_odd_field(vi);
}

static u32 vi_ticks_per_sample(const video_interface_t *vi)
{
   /* 27 or 54 MHz */
   return 2 * st_ticks_per_second(vi->timers) / ((vi->clock & 1) ? 54000000u : 27000000u);
}

u32 vi_ticks_per_half_line(const video_interface_t *vi)
{
   /* time goes on whatever the register says */
   const u32 width = vi->h_timing_0.HLW ? vi->h_timing_0.HLW : VI_DEFAULT_HALF_LINE_WIDTH;
   return (u32)(vi_ticks_per_sample(vi) * width / vi->config_vi_oc_factor);
}

u32 vi_ticks_per_field(const video_interface_t *vi)
{
   const u32 half_lines = vi_half_lines_per_even_field(vi);
   return vi_ticks_per_half_line(vi) * (half_lines ? half_lines : 1);
}

/* The aspect ratio of VI's active area.
 *
 * The picture of a PAL/NTSC TV signal is defined to have a 4:3 aspect ratio, but it's only 4:3 if
 * the picture fills the entire active area. All games configure VideoInterface to add padding in
 * both the horizontal and vertical directions, and most also do a slight horizontal scale, so the
 * XFB never fills the entire active area and is almost never 4:3.
 *
 * To work out the correct aspect ratio of the XFB, we need to know how VideoInterface's currently
 * configured active area compares to the active area of a stock PAL or NTSC signal (which would
 * be 4:3). */
static float vi_registers_aspect_ratio(const video_interface_t *vi)
{
   /* 1. Get our active area in BT.601 samples (more or less pixels) */
   const int active_lines         = vi->vertical_timing_register.ACV;
   const int active_width_samples = (int)vi->h_timing_0.HLW + (int)vi->h_timing_1.HBS640
      - (int)vi->h_timing_1.HBE640;

   /* 2. TVs are analog and don't have pixels. So we convert to seconds. */
   const u32 ticks_per_half_line    = vi_ticks_per_sample(vi) * vi->h_timing_0.HLW;
   const float tick_length          = 1.0f / st_ticks_per_second(vi->timers);
   const float vertical_period      = tick_length * ticks_per_half_line
      * vi_half_lines_per_even_field(vi);
   const float horizontal_period    = tick_length * ticks_per_half_line * 2;
   const float vertical_active_area = active_lines * horizontal_period;
   const float horizontal_active_area = tick_length * vi_ticks_per_sample(vi)
      * active_width_samples;

   /* We are approximating the horizontal/vertical flyback transformers that control the position
    * of the electron beam on the screen. Our flyback transformers create a perfect Sawtooth wave,
    * with a smooth rise and a fall that takes zero time. For more accurate emulation of video
    * signals out of the 525 or 625 line standards, it might be necessary to emulate a less
    * precise flyback transformer with more flaws. But those modes aren't officially supported by
    * TVs anyway and could behave differently on different TVs. */

   /* 3. Calculate the ratio of active time to total time for VI's active area */
   float vertical_active_ratio   = vertical_active_area / vertical_period;
   float horizontal_active_ratio = horizontal_active_area / horizontal_period;
   float ratio;

   /* 4. And then scale the ratios to typical PAL/NTSC signals.
    *    NOTE: With the exception of selecting between PAL-M and NTSC color encoding on Brazilian
    *          GameCubes, the FMT field doesn't actually do anything on real hardware. But
    *          Nintendo's SDK always sets it appropriately to match the number of lines. */
   if (vi->display_control_register.FMT == 1) /* 625 line TV (PAL) */
   {
      /* PAL defines the horizontal active area as 52us of the 64us line.
       * BT.470-6 defines the blanking period as 12.0us +0.0 -0.3 [table on page 5] */
      horizontal_active_ratio *= 64.0f / 52.0f;
      /* PAL defines the vertical active area as 576 of 625 lines. */
      vertical_active_ratio *= 625.0f / 576.0f;
      /* TODO: Should PAL60 games go through the 625 or 525 line codepath?
       *       The resulting aspect ratio is close, but not identical. */
   }
   else /* 525 line TV (NTSC or PAL-M) */
   {
      /* The NTSC standard doesn't define its active area very well. The line is 63.55555..us
       * long, which is derived from 1.001 / (30 * 525), but the blanking area is defined with a
       * large amount of slack in the SMPTE 170M-2004 standard, 10.7us +0.3 -0.2 [derived from
       * table on page 9]. The BT.470-6 standard provides a different number of 10.9us +/- 0.2
       * [table on page 5]. This results in an active area between 52.5555us and 53.05555us.
       * Lots of different numbers float around the Internet including:
       *   * 52.655555.. us --
       *   http://web.archive.org/web/20140218044518/http://lipas.uwasa.fi/~f76998/video/conversion/
       *   * 52.66 us -- http://www.ni.com/white-paper/4750/en/
       *   * 52.6 us -- http://web.mit.edu/6.111/www/f2008/handouts/L12.pdf
       *
       * None of these provide primary sources for their numbers: back in the days of analog, TV
       * signal timings were not that precise to start with, and it never got standardized during
       * the move to digital. We are just going to use 52.655555.. as most other numbers appear to
       * be a simplification of it. It is a blanking period of 10.9us, matching the BT.470-6
       * standard and within tolerance of the SMPTE 170M-2004 standard. */
      horizontal_active_ratio *= 63.555555f / 52.655555f;
      /* Even 486 active lines isn't completely agreed upon. Depending on how you count the two
       * half lines you could get 485 or 484 */
      vertical_active_ratio *= 525.0f / 486.0f;
   }

   /* 5. Calculate the final ratio and scale to 4:3. One that is not sane comes from registers
    *    that are not set up: 4:3 then. */
   ratio = horizontal_active_ratio / vertical_active_ratio;
   if ((ratio >= FLT_MIN && ratio <= FLT_MAX) || (ratio <= -FLT_MIN && ratio >= -FLT_MAX))
      return ratio * (4.0f / 3.0f);
   return 4.0f / 3.0f;
}

float vi_aspect_ratio(const video_interface_t *vi)
{
   union
   {
      int bits;
      float ratio;
   } shared;
   /* that of a FIFO log is not known */
   if (core_has_fake_video_mode(vi->system))
      return 4.0f / 3.0f;
   shared.bits = retro_atomic_load_relaxed_int(&vi->shared_aspect_ratio);
   return shared.ratio;
}

/* The CPU thread: what other threads ask for, from the registers */
static void vi_share_mode(video_interface_t *vi)
{
   union
   {
      int bits;
      float ratio;
   } shared;
   shared.ratio = vi_registers_aspect_ratio(vi);
   retro_atomic_store_relaxed_int(&vi->shared_aspect_ratio, shared.bits);
   retro_atomic_store_relaxed_int(&vi->shared_refresh_rate_numerator,
         (int)(st_ticks_per_second(vi->timers) * 2));
   retro_atomic_store_relaxed_int(&vi->shared_refresh_rate_denominator,
         (int)(vi_ticks_per_half_line(vi) * vi_half_lines_per_frame(vi)));
}

u32 vi_target_refresh_rate_numerator(const video_interface_t *vi)
{
   return (u32)retro_atomic_load_relaxed_int(&vi->shared_refresh_rate_numerator);
}

u32 vi_target_refresh_rate_denominator(const video_interface_t *vi)
{
   return (u32)retro_atomic_load_relaxed_int(&vi->shared_refresh_rate_denominator);
}

double vi_target_refresh_rate(const video_interface_t *vi)
{
   return (double)vi_target_refresh_rate_numerator(vi) / vi_target_refresh_rate_denominator(vi);
}

/* The lines the fields' active regions start and end on, and the refresh rate.
 *
 * Each pair of fields is laid out like:
 * [typical values are for NTSC interlaced]
 *
 * <---------- one scanline width ---------->
 * EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE
 * ... lines omitted, 9 total E scanlines
 * ... is typical
 * EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE
 * RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR
 * ... lines omitted, 12 total R scanlines
 * ... is typical
 * RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR
 * AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
 * ... lines omitted, 240 total A scanlines
 * ... is typical
 * AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
 * SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS
 * SSSSSSSSSSSSSSSSSSSSSeeeeeeeeeeeeeeeeeeeee
 * eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee
 * ... lines omitted, 9 total e scanlines
 * ... is typical
 * eeeeeeeeeeeeeeeeeeeeerrrrrrrrrrrrrrrrrrrrr
 * rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr
 * ... lines omitted, 12.5 total r scanlines
 * ... is typical
 * rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr
 * aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
 * ... line omitted, 240 total a scanlines
 * ... is typical
 * aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
 * ssssssssssssssssssssssssssssssssssssssssss
 *
 * Uppercase is field 1, lowercase is field 2
 * E,e = pre-equ/vert-sync/post-equ
 *     = (vertical_timing_register.EQU*3) half-scanlines
 * R,r = preblanking
 *     = (vblank_timing_x.PRB) half-scanlines
 * A,a = active lines
 *     = (vertical_timing_register.ACV*2) half-scanlines
 * S,s = postblanking
 *     = (vblank_timing_x.PSB) half-scanlines
 *
 * NB: for double-strike modes, the second field
 *     does not get offset by half a scanline
 *
 * Some example video line layouts, based on values from titles:
 * LXXX = Video line XXX, 0-based; hlYYYY = Video halfline YYYY, 0-based
 * PAL
 * EQU = 5
 * ACV = 287
 * OddPRB = 35
 * OddPSB = 1
 * EvenPRB = 36
 * EvenPSB = 0
 * L000 [ EQU | EQU ] [hl0000:hl0001]
 * L001 [ EQU | EQU ] [hl0002:hl0003]
 * ...
 * L005 [ EQU | EQU ] [hl0010:hl0011]
 * L006 [ EQU | EQU ] [hl0012:hl0013]
 * L007 [ EQU | oPR ] [hl0014:hl0015]
 * L008 [ oPR | oPR ] [hl0016:hl0017]
 * L009 [ oPR | oPR ] [hl0018:hl0019]
 * ...
 * L023 [ oPR | oPR ] [hl0046:hl0047]
 * L024 [ oPR | oPR ] [hl0048:hl0049]
 * L025 [ ACV | ACV ] [hl0050:hl0051]
 * L026 [ ACV | ACV ] [hl0052:hl0053]
 * ...
 * L310 [ ACV | ACV ] [hl0620:hl0621]
 * L311 [ ACV | ACV ] [hl0622:hl0623]
 * L312 [ oPS | EQU ] [hl0624:hl0625]
 * L313 [ EQU | EQU ] [hl0626:hl0627]
 * L314 [ EQU | EQU ] [hl0628:hl0629]
 * ...
 * L318 [ EQU | EQU ] [hl0636:hl0637]
 * L319 [ EQU | EQU ] [hl0638:hl0639]
 * L320 [ ePR | ePR ] [hl0640:hl0641]
 * L321 [ ePR | ePR ] [hl0642:hl0643]
 * ...
 * L336 [ ePR | ePR ] [hl0672:hl0673]
 * L337 [ ePR | ePR ] [hl0674:hl0675]
 * L338 [ ACV | ACV ] [hl0676:hl0677]
 * L339 [ ACV | ACV ] [hl0678:hl0679]
 * ...
 * L623 [ ACV | ACV ] [hl1246:hl1247]
 * L624 [ ACV | ACV ] [hl1248:hl1249]
 * (no ePS)
 *
 * NTSC
 * EQU=6
 * ACV=240
 * OddPRB=24
 * OddPSB=3
 * EvenPRB=25
 * EvenPSB=2
 * L000 [ EQU | EQU ] [hl0000:hl0001]
 * L001 [ EQU | EQU ] [hl0002:hl0003]
 * ...
 * L007 [ EQU | EQU ] [hl0014:hl0015]
 * L008 [ EQU | EQU ] [hl0016:hl0017]
 * L009 [ oPR | oPR ] [hl0018:hl0019]
 * L010 [ oPR | oPR ] [hl0020:hl0021]
 * ...
 * L019 [ oPR | oPR ] [hl0038:hl0039]
 * L020 [ oPR | oPR ] [hl0040:hl0041]
 * L021 [ ACV | ACV ] [hl0042:hl0043]
 * L022 [ ACV | ACV ] [hl0044:hl0045]
 * ...
 * L259 [ ACV | ACV ] [hl0518:hl0519]
 * L260 [ ACV | ACV ] [hl0520:hl0521]
 * L261 [ oPS | oPS ] [hl0522:hl0523]
 * L262 [ oPS | EQU ] [hl0524:hl0525]
 * L263 [ EQU | EQU ] [hl0526:hl0527]
 * ...
 * L270 [ EQU | EQU ] [hl0540:hl0541]
 * L271 [ EQU | ePR ] [hl0542:hl0543]
 * L272 [ ePR | ePR ] [hl0544:hl0545]
 * L273 [ ePR | ePR ] [hl0546:hl0547]
 * ...
 * L282 [ ePR | ePR ] [hl0564:hl0565]
 * L283 [ ePR | ePR ] [hl0566:hl0567]
 * L284 [ ACV | ACV ] [hl0568:hl0569]
 * L285 [ ACV | ACV ] [hl0570:hl0571]
 * ...
 * L522 [ ACV | ACV ] [hl1044:hl1045]
 * L523 [ ACV | ACV ] [hl1046:hl1047]
 * L524 [ ePS | ePS ] [hl1048:hl1049] */
static void vi_update_parameters(video_interface_t *vi)
{
   const u32 equ_hl = 3u * vi->vertical_timing_register.EQU;
   const u32 acv_hl = 2u * vi->vertical_timing_register.ACV;
   u32 odd_field_end;

   vi->odd_field_first_hl = equ_hl + vi->vblank_timing_odd.PRB;
   odd_field_end          = vi->odd_field_first_hl + acv_hl;
   vi->odd_field_last_hl  = odd_field_end - 1;

   /* Many GC games establish differing PRB/PSB values for odd/even fields. Added together they
    * are equal, but because the field is output *before* PSB that can result in inconsistent
    * pacing between odd/even fields. This adjusts the even field to match the odd field's pacing,
    * accounting for the otherwise-ignored even field's PSB: the odd field's, less the difference
    * of the two. */
   vi->even_field_first_hl = odd_field_end + equ_hl + vi->vblank_timing_even.PRB
      + vi->vblank_timing_even.PSB;
   vi->even_field_last_hl  = vi->even_field_first_hl + acv_hl - 1;

   vi_share_mode(vi);
}

/* The half-lines */

static bool vi_is_interrupt_line(const video_interface_t *vi, const UVIInterruptRegister *reg,
      u32 half_line)
{
   return 1 + half_line / 2 == reg->VCT
      && (half_line & 1) == (reg->HCT > vi->h_timing_0.HLW ? 1u : 0u);
}

static void vi_update_interrupts(video_interface_t *vi)
{
   bool is_raised = false;
   int i;
   for (i = 0; i < VI_NUM_INTERRUPTS; i++)
      is_raised |= vi->interrupt_register[i].IR_INT && vi->interrupt_register[i].IR_MASK;
   pi_set_interrupt(vi->pi, PI_INT_CAUSE_VI, is_raised);
}

/* The visible XFB's address: the bottom one's POFF is the top one's */
static u32 vi_xfb_address(const video_interface_t *vi, vi_field_t field)
{
   const u32 address = field == VI_FIELD_EVEN ? vi->xfb_info_bottom.FBB : vi->xfb_info_top.FBB;
   return vi->xfb_info_top.POFF ? address << 5 : address;
}

static void vi_output_field(video_interface_t *vi, vi_field_t field, u64 ticks)
{
   const u32 wpl = vi->picture_configuration.WPL;
   const u32 std = vi->picture_configuration.STD;
   u32 address   = vi_xfb_address(vi, field);
   u32 stride    = std * 32; /* bytes to the next line */
   u32 height    = vi->vertical_timing_register.ACV;

   /* A second line of data fits in the stride (Datel's Wii FreeLoaders are the only titles known
    * to set WPL to 0), and there is an odd number of half-lines per field, which is what
    * interlaced video is. */
   if (vi->config_force_progressive && wpl && std / wpl == 2
         && (vi_half_lines_per_even_field(vi) & 1))
   {
      /* Strictly speaking, in interlaced mode, we're only supposed to read half of the lines of
       * the XFB, and use that to display a field; the other lines are unspecified junk. However,
       * in practice, we can almost always double the vertical resolution of the output by forcing
       * progressive output: there's usually useful data in the other field. One notable
       * exception: the title screen teaser videos in Metroid Prime don't render correctly using
       * this hack. */
      const int odd_prb  = vi->vblank_timing_odd.PRB;
      const int even_prb = vi->vblank_timing_even.PRB;
      stride /= 2;
      height *= 2;
      /* PRB for the different fields should only ever differ by 1 in interlaced mode, and which is
       * less determines which field has the first line. For the field with the second line, we
       * offset the xfb by (-stride_of_one_line) to get the start address of the full xfb. */
      if (address && (field == VI_FIELD_ODD ? odd_prb == even_prb + 1 : odd_prb == even_prb - 1))
         address -= stride;
   }

#if COMMON_LOG_HAS_DEBUG
   common_log(VI_DEBUG, "Field %s: address %08x, WPL %u, STD %u, EQU %u, ACV %u",
         field == VI_FIELD_EVEN ? "even" : "odd", (unsigned)address, (unsigned)wpl, (unsigned)std,
         (unsigned)vi->vertical_timing_register.EQU, (unsigned)vi->vertical_timing_register.ACV);
#endif

   /* Outputting the entire frame using a single set of VI register values isn't accurate, as games
    * can change the register values during scanout. To correctly emulate the scanout process, we
    * would need to collate all changes to the VI registers during scanout. */
   if (address)
      video_output_xfb(address, wpl * 16, stride, height, ticks);
}

/* Outputting the frame at the beginning of scanout reduces latency. This assumes the game isn't
 * going to change the VI registers while a frame is scanning out. */
static void vi_begin_field(video_interface_t *vi, vi_field_t field, u64 ticks)
{
   if (vi->config_early_xfb_output)
      vi_output_field(vi, field, ticks);
}

/* If the game does change VI registers while a frame is scanning out, we can defer output until
 * the end so the last register values are used. This still isn't accurate, but it does produce more
 * acceptable results in some problematic cases. Currently, this is only known to be necessary to
 * eliminate flickering in WWE Crush Hour. */
static void vi_end_field(video_interface_t *vi, vi_field_t field, u64 ticks)
{
   if (!vi->config_early_xfb_output)
      vi_output_field(vi, field, ticks);
   hookable_event_trigger(vi->end_field_event, NULL);
}

/* The count's half-line, at @ticks, and the count on to the next */
static void vi_run_half_line(video_interface_t *vi, u64 ticks)
{
   const u32 half_line = vi->half_line_count;
   const bool is_at_field_boundary = half_line == 0
      || half_line == vi_half_lines_per_odd_field(vi);
   int i;

   if (half_line == vi->odd_field_first_hl)
      vi_begin_field(vi, VI_FIELD_ODD, ticks);
   else if (half_line == vi->even_field_first_hl)
      vi_begin_field(vi, VI_FIELD_EVEN, ticks);
   else if (half_line == vi->odd_field_last_hl)
      vi_end_field(vi, VI_FIELD_ODD, ticks);
   else if (half_line == vi->even_field_last_hl)
      vi_end_field(vi, VI_FIELD_EVEN, ticks);

   /* before the SI poll, but after the swap was asked for */
   if (is_at_field_boundary)
      core_on_new_field(vi->system);

   if (half_line == vi->half_line_of_next_si_poll)
   {
      core_update_input_gate(!vi->config_background_input, vi->config_lock_cursor);
      si_update_devices(vi->si);
      vi->half_line_of_next_si_poll += 2 * si_poll_x_lines(vi->si);
   }
   /* the first results come in a while after vsync */
   if (is_at_field_boundary)
      vi->half_line_of_next_si_poll = half_line + VI_HALF_LINES_FOR_SI_POLL;

   /* a count that a change of the mode left past the frame's end starts the next frame too */
   if (++vi->half_line_count >= vi_half_lines_per_frame(vi))
      vi->half_line_count = 0;
   if (!(vi->half_line_count & 1))
      vi->ticks_last_line_start = ticks;

   for (i = 0; i < VI_NUM_INTERRUPTS; i++)
   {
      if (vi_is_interrupt_line(vi, &vi->interrupt_register[i], vi->half_line_count))
         vi->interrupt_register[i].IR_INT = 1;
   }
   vi_update_interrupts(vi);
}

/* A half-line with work, as a distance from @count, if nearer than @best: the nearer */
static u32 vi_nearer_work(u32 half_line, u32 count, u32 total, u32 best)
{
   u32 distance;
   if (half_line >= total)
      return best;
   distance = half_line >= count ? half_line - count : half_line + total - count;
   return distance < best ? distance : best;
}

/* Half-lines from the count to the next that vi_run_half_line does more on than to count it (0: the
 * count's own): the nearest of a field's first or last lines, the field boundaries, the SI poll,
 * and those before the count moves to one an interrupt is raised on. */
static u32 vi_steps_to_work(const video_interface_t *vi)
{
   const u32 total = vi_half_lines_per_frame(vi);
   const u32 count = vi->half_line_count;
   u32 best        = total;
   int i;
   if (count >= total)
      return 0;
   best = vi_nearer_work(0, count, total, best);
   best = vi_nearer_work(vi_half_lines_per_odd_field(vi), count, total, best);
   best = vi_nearer_work(vi->odd_field_first_hl, count, total, best);
   best = vi_nearer_work(vi->even_field_first_hl, count, total, best);
   best = vi_nearer_work(vi->odd_field_last_hl, count, total, best);
   best = vi_nearer_work(vi->even_field_last_hl, count, total, best);
   best = vi_nearer_work(vi->half_line_of_next_si_poll, count, total, best);
   for (i = 0; i < VI_NUM_INTERRUPTS; i++)
   {
      const UVIInterruptRegister *const reg = &vi->interrupt_register[i];
      u32 next;
      if (!reg->VCT)
         continue;
      next = 2u * (reg->VCT - 1u) + (reg->HCT > vi->h_timing_0.HLW ? 1u : 0u);
      if (next < total)
         best = vi_nearer_work(next ? next - 1 : total - 1, count, total, best);
   }
   return best;
}

/* Every half-line due by @now; without @with_work, short of one with work, which its event runs. A
 * run of ones with none is counted at once, as they would be one by one: the count, and the start
 * of the last full line among them. */
static void vi_catch_up(video_interface_t *vi, u64 now, bool with_work)
{
   if (!vi->half_line_clock_known)
      return;
   while (vi->next_half_line_ticks <= now)
   {
      const u32 ticks_per_half_line = vi_ticks_per_half_line(vi);
      const u32 steps               = vi_steps_to_work(vi);
      const u64 ticks               = vi->next_half_line_ticks;
      if (!steps)
      {
         if (!with_work)
            return;
         vi_run_half_line(vi, ticks);
         /* which may have changed the mode */
         vi->next_half_line_ticks = ticks + vi_ticks_per_half_line(vi);
      }
      else
      {
         const u64 due   = (now - ticks) / ticks_per_half_line + 1;
         const u32 run   = due < steps ? (u32)due : steps;
         const u32 after = vi->half_line_count + run;
         /* the last of them whose count is even starts a line: the last, or the one before */
         const u32 even_step = (after & 1) ? run - 1 : run;
         if (even_step)
            vi->ticks_last_line_start = ticks + (u64)(even_step - 1) * ticks_per_half_line;
         vi->half_line_count      = after == vi_half_lines_per_frame(vi) ? 0 : after;
         vi->next_half_line_ticks = ticks + (u64)run * ticks_per_half_line;
      }
   }
}

/* The VI event */

/* From where the event is not the one running: to @ticks, or now */
static void vi_move_event(video_interface_t *vi, u64 ticks)
{
   const s64 until = (s64)(ticks - ct_ticks(vi->timing));
   ct_remove_event(vi->timing, vi->timers->event_type_vi);
   ct_schedule_event(vi->timing, until > 0 ? until : 0, vi->timers->event_type_vi, 0, CT_FROM_CPU);
}

/* When the next half-line with work is due */
static u64 vi_next_work_ticks(const video_interface_t *vi)
{
   return vi->next_half_line_ticks + (u64)vi_steps_to_work(vi) * vi_ticks_per_half_line(vi);
}

void vi_on_event(video_interface_t *vi, u64 event_ticks)
{
   if (!vi->half_line_clock_known)
   {
      /* the first event after boot or a load is on the very next half-line */
      vi->next_half_line_ticks  = event_ticks;
      vi->half_line_clock_known = true;
   }
   vi_catch_up(vi, event_ticks, true);
   /* less than 0 where the event ran late and there is more to catch up on */
   ct_schedule_event(vi->timing, (s64)(vi_next_work_ticks(vi) - ct_ticks(vi->timing)),
         vi->timers->event_type_vi, 0, CT_FROM_CPU);
}

/* The half-line count up to now, for whatever reads or changes it, short of a half-line with work,
 * which stays its event's */
static void vi_sync(video_interface_t *vi)
{
   vi_catch_up(vi, ct_processed_ticks(vi->timing), false);
}

/* After a write that changes where the next half-line with work is */
static void vi_reschedule(video_interface_t *vi)
{
   if (!vi->half_line_clock_known || !vi->timers->event_type_vi)
      return;
   vi_move_event(vi, vi_next_work_ticks(vi));
}

void vi_prepare_for_state(video_interface_t *vi)
{
   if (!vi->half_line_clock_known || !vi->timers->event_type_vi)
      return;
   vi_sync(vi);
   vi_move_event(vi, vi->next_half_line_ticks);
   /* the event is the very next half-line's again: the next one picks the clock up from it */
   vi->half_line_clock_known = false;
}

/* The registers. @ctx is the one written, or the VI. */

/* A timing register: the half-line count and its event made right for it */
static void vi_timing_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   video_interface_t *const vi = core_system_video_interface(system);
   (void)addr;
   vi_sync(vi);
   *(u16*)ctx = val;
   vi_update_parameters(vi);
   vi_reschedule(vi);
}

/* The blanking's edges in a line, which only the aspect ratio is from */
static void vi_blanking_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)addr;
   *(u16*)ctx = val;
   vi_share_mode(core_system_video_interface(system));
}

/* An interrupt's horizontal count, which picks the half-line it is raised on */
static void vi_interrupt_lo_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   video_interface_t *const vi = core_system_video_interface(system);
   (void)addr;
   vi_sync(vi);
   *(u16*)ctx = val;
   vi_reschedule(vi);
}

/* An interrupt's vertical count and enable */
static void vi_interrupt_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   video_interface_t *const vi = core_system_video_interface(system);
   (void)addr;
   vi_sync(vi);
   *(u16*)ctx = val;
   vi_update_interrupts(vi);
   vi_reschedule(vi);
}

/* An XFB's high half: CLRPOFF, its top 3 bits, clears POFF, the one below */
static void vi_xfb_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   (void)addr;
   *(u16*)ctx = (val & 0xe000) ? (u16)(val & ~0x1000) : val;
}

static u16 vi_vertical_beam_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   video_interface_t *const vi = (video_interface_t*)ctx;
   (void)system;
   (void)addr;
   vi_sync(vi);
   return (u16)(1 + vi->half_line_count / 2);
}

static u16 vi_horizontal_beam_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   video_interface_t *const vi = (video_interface_t*)ctx;
   u16 value, most;
   (void)system;
   (void)addr;
   vi_sync(vi);
   value = (u16)(1 + vi->h_timing_0.HLW * (ct_ticks(vi->timing) - vi->ticks_last_line_start)
         / vi_ticks_per_half_line(vi));
   most  = (u16)(vi->h_timing_0.HLW * 2);
   if (value < 1)
      return 1;
   return value > most ? most : value;
}

static void vi_beam_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   (void)ctx;
   common_log(VI_WARN,
         "Changing the beam position (%08x) to %#06x - not documented or implemented yet",
         (unsigned)addr, (unsigned)val);
}

static void vi_unk_aa_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   (void)system;
   *(u16*)ctx = val;
   common_log(VI_WARN, "Writing to the unknown AA register (%08x)", (unsigned)addr);
}

/* Only some bits are written, and a reset asked for clears the interrupts */
static void vi_control_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   video_interface_t *const vi = (video_interface_t*)ctx;
   UVIDisplayControlRegister asked;
   (void)system;
   (void)addr;
   asked.Hex = val;
   vi_sync(vi);

   vi->display_control_register.ENB = asked.ENB;
   vi->display_control_register.NIN = asked.NIN;
   vi->display_control_register.DLR = asked.DLR;
   vi->display_control_register.LE0 = asked.LE0;
   vi->display_control_register.LE1 = asked.LE1;
   vi->display_control_register.FMT = asked.FMT;

   if (asked.RST)
   {
      /* clears all data, and enters idle mode */
      vi->display_control_register.RST = 0;
      memset(vi->interrupt_register, 0, sizeof(vi->interrupt_register));
      vi_update_interrupts(vi);
   }

   vi_update_parameters(vi);
   vi_reschedule(vi);
}

#define VI_REGISTER(address, member, write) \
   { address, offsetof(video_interface_t, member), write }
/* A 32-bit one, at its high half's address */
#define VI_REGISTER_32(address, member, write) \
   VI_REGISTER(address, member.Hi, write), VI_REGISTER((address) + 2, member.Lo, write)

void vi_register_mmio(video_interface_t *vi, mmio_mapping_t *mmio, u32 base)
{
   static const vi_register_t registers[] = {
      VI_REGISTER(VI_VERTICAL_TIMING, vertical_timing_register.Hex, vi_timing_write),
      VI_REGISTER_32(VI_HORIZONTAL_TIMING_0_HI, h_timing_0, vi_timing_write),
      VI_REGISTER_32(VI_HORIZONTAL_TIMING_1_HI, h_timing_1, vi_blanking_write),
      VI_REGISTER_32(VI_VBLANK_TIMING_ODD_HI, vblank_timing_odd, vi_timing_write),
      VI_REGISTER_32(VI_VBLANK_TIMING_EVEN_HI, vblank_timing_even, vi_timing_write),
      VI_REGISTER_32(VI_BURST_BLANKING_ODD_HI, burst_blanking_odd, NULL),
      VI_REGISTER_32(VI_BURST_BLANKING_EVEN_HI, burst_blanking_even, NULL),
      VI_REGISTER(VI_FB_LEFT_TOP_HI, xfb_info_top.Hi, vi_xfb_hi_write),
      VI_REGISTER(VI_FB_LEFT_TOP_LO, xfb_info_top.Lo, NULL),
      VI_REGISTER(VI_FB_RIGHT_TOP_HI, xfb_3d_info_top.Hi, vi_xfb_hi_write),
      VI_REGISTER(VI_FB_RIGHT_TOP_LO, xfb_3d_info_top.Lo, NULL),
      VI_REGISTER(VI_FB_LEFT_BOTTOM_HI, xfb_info_bottom.Hi, vi_xfb_hi_write),
      VI_REGISTER(VI_FB_LEFT_BOTTOM_LO, xfb_info_bottom.Lo, NULL),
      VI_REGISTER(VI_FB_RIGHT_BOTTOM_HI, xfb_3d_info_bottom.Hi, vi_xfb_hi_write),
      VI_REGISTER(VI_FB_RIGHT_BOTTOM_LO, xfb_3d_info_bottom.Lo, NULL),
      VI_REGISTER(VI_PRERETRACE_HI, interrupt_register[0].Hi, vi_interrupt_hi_write),
      VI_REGISTER(VI_PRERETRACE_LO, interrupt_register[0].Lo, vi_interrupt_lo_write),
      VI_REGISTER(VI_POSTRETRACE_HI, interrupt_register[1].Hi, vi_interrupt_hi_write),
      VI_REGISTER(VI_POSTRETRACE_LO, interrupt_register[1].Lo, vi_interrupt_lo_write),
      VI_REGISTER(VI_DISPLAY_INTERRUPT_2_HI, interrupt_register[2].Hi, vi_interrupt_hi_write),
      VI_REGISTER(VI_DISPLAY_INTERRUPT_2_LO, interrupt_register[2].Lo, vi_interrupt_lo_write),
      VI_REGISTER(VI_DISPLAY_INTERRUPT_3_HI, interrupt_register[3].Hi, vi_interrupt_hi_write),
      VI_REGISTER(VI_DISPLAY_INTERRUPT_3_LO, interrupt_register[3].Lo, vi_interrupt_lo_write),
      VI_REGISTER_32(VI_DISPLAY_LATCH_0_HI, latch_register[0], NULL),
      VI_REGISTER_32(VI_DISPLAY_LATCH_1_HI, latch_register[1], NULL),
      VI_REGISTER(VI_HSCALEW, picture_configuration.Hex, NULL),
      VI_REGISTER(VI_HSCALER, horizontal_scaling.Hex, NULL),
      VI_REGISTER_32(VI_FILTER_COEF_0_HI, filter_coef_tables.Tables02[0], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_1_HI, filter_coef_tables.Tables02[1], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_2_HI, filter_coef_tables.Tables02[2], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_3_HI, filter_coef_tables.Tables36[0], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_4_HI, filter_coef_tables.Tables36[1], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_5_HI, filter_coef_tables.Tables36[2], NULL),
      VI_REGISTER_32(VI_FILTER_COEF_6_HI, filter_coef_tables.Tables36[3], NULL),
      VI_REGISTER_32(VI_UNK_AA_REG_HI, unknown_aa_register, vi_unk_aa_write),
      VI_REGISTER(VI_CLOCK, clock, vi_timing_write),
      VI_REGISTER(VI_DTV_STATUS, dtv_status.Hex, NULL),
      VI_REGISTER(VI_FBWIDTH, fb_width.Hex, NULL),
      VI_REGISTER(VI_BORDER_BLANK_END, border_hblank.Lo, NULL),
      VI_REGISTER(VI_BORDER_BLANK_START, border_hblank.Hi, NULL)
   };
   const uintptr_t ctx = (uintptr_t)vi;
   size_t n;
   u32 i;

   for (n = 0; n < sizeof(registers) / sizeof(registers[0]); n++)
   {
      u16 *const reg = (u16*)((u8*)vi + registers[n].offset);
      mmio_register16(mmio, base | registers[n].address, mmio_direct_read16(reg, 0xFFFFFFFF),
            registers[n].write ? mmio_complex_write16(registers[n].write, (uintptr_t)reg)
               : mmio_direct_write16(reg, 0xFFFFFFFF));
   }

   mmio_register16(mmio, base | VI_CONTROL_REGISTER,
         mmio_direct_read16(&vi->display_control_register.Hex, 0xFFFFFFFF),
         mmio_complex_write16(vi_control_write, ctx));
   mmio_register16(mmio, base | VI_VERTICAL_BEAM_POSITION,
         mmio_complex_read16(vi_vertical_beam_read, ctx), mmio_complex_write16(vi_beam_write, 0));
   mmio_register16(mmio, base | VI_HORIZONTAL_BEAM_POSITION,
         mmio_complex_read16(vi_horizontal_beam_read, ctx),
         mmio_complex_write16(vi_beam_write, 0));

   /* 8-bit reads (not writes) and 32-bit accesses are made of 16-bit ones */
   for (i = 0; i < 0x1000; i += 2)
   {
      mmio_register8(mmio, base | i, mmio_read_to_larger8(mmio, base | i, 8),
            mmio_invalid_write8());
      mmio_register8(mmio, base | (i + 1), mmio_read_to_larger8(mmio, base | i, 0),
            mmio_invalid_write8());
   }
   for (i = 0; i < 0x1000; i += 4)
      mmio_register32(mmio, base | i, mmio_read_to_smaller32(mmio, base | i, base | (i + 2)),
            mmio_write_to_smaller32(mmio, base | i, base | (i + 2)));
}

/* A video mode for a FIFO log, which has none: from each copy to the XFB, whose size and place are
 * packed into an event's userdata, so that the CPU thread sets the registers wherever the GPU
 * runs. */

#define VI_FAKE_HEIGHT_BITS 18 /* the EFB's, scaled up by at most 256 */
#define VI_FAKE_STRIDE_BITS 10 /* in 32 bytes, as the GPU's register is */
#define VI_FAKE_WIDTH_BITS 7   /* in 16 pixels */
#define VI_FAKE_STRIDE_SHIFT VI_FAKE_HEIGHT_BITS
#define VI_FAKE_WIDTH_SHIFT (VI_FAKE_STRIDE_SHIFT + VI_FAKE_STRIDE_BITS)
#define VI_FAKE_ADDRESS_SHIFT (VI_FAKE_WIDTH_SHIFT + VI_FAKE_WIDTH_BITS)
#define VI_FAKE_FIELD(mode, shift, bits) ((u32)((mode) >> (shift)) & ((1u << (bits)) - 1u))

static void vi_fake_mode_event(core_system_t *system, u64 mode, s64 cycles_late)
{
   video_interface_t *const vi = core_system_video_interface(system);
   const u32 address           = (u32)(mode >> VI_FAKE_ADDRESS_SHIFT); /* in 32 bytes */
   const u32 width             = VI_FAKE_FIELD(mode, VI_FAKE_WIDTH_SHIFT, VI_FAKE_WIDTH_BITS);
   u32 stride                  = VI_FAKE_FIELD(mode, VI_FAKE_STRIDE_SHIFT, VI_FAKE_STRIDE_BITS);
   u32 height                  = VI_FAKE_FIELD(mode, 0, VI_FAKE_HEIGHT_BITS);
   const bool is_interlaced    = height > 480 / 2;
   u32 total;
   (void)cycles_late;

   vi_sync(vi);
   if (is_interlaced)
   {
      height /= 2;
      stride *= 2;
   }

   vi->xfb_info_top.POFF            = 1;
   vi->xfb_info_bottom.POFF         = 1;
   vi->vertical_timing_register.ACV = height;
   vi->vertical_timing_register.EQU = 6;
   vi->vblank_timing_odd.PRB        = 502 - height * 2;
   vi->vblank_timing_odd.PSB        = 5;
   vi->vblank_timing_even.PRB       = 503 - height * 2;
   vi->vblank_timing_even.PSB       = 4;
   vi->picture_configuration.WPL    = width;
   vi->picture_configuration.STD    = stride;
   vi_update_parameters(vi);

   /* into the field that comes next */
   total = vi_half_lines_per_frame(vi);
   if ((vi->half_line_count - vi->even_field_first_hl) % total
         < (vi->half_line_count - vi->odd_field_first_hl) % total)
      vi->xfb_info_bottom.FBB = address + (is_interlaced ? width : 0);
   else
      vi->xfb_info_top.FBB = address;

   vi_reschedule(vi);
}

void vi_fake_update(video_interface_t *vi, u32 xfb_address, u32 fb_width, u32 fb_stride,
      u32 fb_height)
{
   const u64 mode = (u64)(xfb_address >> 5) << VI_FAKE_ADDRESS_SHIFT
      | (u64)((fb_width / 16) & ((1u << VI_FAKE_WIDTH_BITS) - 1u)) << VI_FAKE_WIDTH_SHIFT
      | (u64)((fb_stride / 32) & ((1u << VI_FAKE_STRIDE_BITS) - 1u)) << VI_FAKE_STRIDE_SHIFT
      | (fb_height & ((1u << VI_FAKE_HEIGHT_BITS) - 1u));
   if (core_is_cpu_thread())
      vi_fake_mode_event(vi->system, mode, 0);
   else
      ct_schedule_event(vi->timing, 0, vi->event_type_fake_mode, mode, CT_FROM_NON_CPU);
}

/* Setup and state */

static void vi_refresh_config(void *user)
{
   video_interface_t *const vi  = (video_interface_t*)user;
   vi->config_early_xfb_output  = config_get_bool(&GFX_HACK_EARLY_XFB_OUTPUT);
   vi->config_force_progressive = config_get_bool(&GFX_HACK_FORCE_PROGRESSIVE);
   vi->config_background_input  = config_get_bool(&MAIN_INPUT_BACKGROUND_INPUT);
   vi->config_lock_cursor       = config_get_bool(&MAIN_LOCK_CURSOR);
   vi->config_vi_oc_factor      = config_get_bool(&MAIN_VI_OVERCLOCK_ENABLE)
      ? config_get_float(&MAIN_VI_OVERCLOCK) : 1.0f;
   vi_share_mode(vi);
}

void vi_construct(video_interface_t *vi, core_system_t *system, struct core_timing *timing,
      struct system_timers *timers, struct processor_interface *pi, struct serial_interface *si,
      struct hookable_event *end_field_event)
{
   memset(vi, 0, sizeof(*vi));
   vi->system                     = system;
   vi->timing                     = timing;
   vi->timers                     = timers;
   vi->pi                         = pi;
   vi->si                         = si;
   vi->end_field_event            = end_field_event;
   vi->config_vi_oc_factor        = 1.0f;
   vi->config_changed_callback_id = COMMON_CONFIG_NO_CALLBACK;
   retro_atomic_int_init(&vi->shared_aspect_ratio, 0);
   retro_atomic_int_init(&vi->shared_refresh_rate_numerator, 0);
   retro_atomic_int_init(&vi->shared_refresh_rate_denominator, 1);
}

void vi_destroy(video_interface_t *vi)
{
   if (vi->config_changed_callback_id != COMMON_CONFIG_NO_CALLBACK)
      cpu_config_remove_callback(vi->config_changed_callback_id);
}

/* Executed after vi_init, before a game boots: every register, as another game may have run */
void vi_preset(video_interface_t *vi, bool is_ntsc)
{
   const disc_region_t region = g_core_config.region;

   vi->vertical_timing_register.EQU = 6;
   vi->vertical_timing_register.ACV = 0;

   vi->display_control_register.ENB = 1;
   vi->display_control_register.RST = 0;
   vi->display_control_register.NIN = 0;
   vi->display_control_register.DLR = 0;
   vi->display_control_register.LE0 = 0;
   vi->display_control_register.LE1 = 0;
   vi->display_control_register.FMT = is_ntsc ? 0 : 1;

   vi->h_timing_0.HLW    = VI_DEFAULT_HALF_LINE_WIDTH;
   vi->h_timing_0.HCE    = 105;
   vi->h_timing_0.HCS    = 71;
   vi->h_timing_1.HSY    = 64;
   vi->h_timing_1.HBE640 = 162;
   vi->h_timing_1.HBS640 = 373;

   vi->vblank_timing_odd.PRB  = 502;
   vi->vblank_timing_odd.PSB  = 5;
   vi->vblank_timing_even.PRB = 503;
   vi->vblank_timing_even.PSB = 4;

   vi->burst_blanking_odd.BS0  = 12;
   vi->burst_blanking_odd.BE0  = 520;
   vi->burst_blanking_odd.BS2  = 12;
   vi->burst_blanking_odd.BE2  = 520;
   vi->burst_blanking_even.BS0 = 13;
   vi->burst_blanking_even.BE0 = 519;
   vi->burst_blanking_even.BS2 = 13;
   vi->burst_blanking_even.BE2 = 519;

   vi->xfb_info_top.Hex       = 0;
   vi->xfb_info_bottom.Hex    = 0;
   vi->xfb_3d_info_top.Hex    = 0;
   vi->xfb_3d_info_bottom.Hex = 0;

   vi->interrupt_register[0].HCT     = 430;
   vi->interrupt_register[0].VCT     = 263;
   vi->interrupt_register[0].IR_MASK = 1;
   vi->interrupt_register[0].IR_INT  = 0;
   vi->interrupt_register[1].HCT     = 1;
   vi->interrupt_register[1].VCT     = 1;
   vi->interrupt_register[1].IR_MASK = 1;
   vi->interrupt_register[1].IR_INT  = 0;
   vi->interrupt_register[2].Hex     = 0;
   vi->interrupt_register[3].Hex     = 0;

   memset(vi->latch_register, 0, sizeof(vi->latch_register));

   vi->picture_configuration.STD = 40;
   vi->picture_configuration.WPL = 40;

   vi->horizontal_scaling.Hex = 0;
   memset(&vi->filter_coef_tables, 0, sizeof(vi->filter_coef_tables));
   vi->unknown_aa_register.Hex = 0;

   /* 54MHz, capable of progressive scan */
   vi->clock = disc_region_is_ntsc(region);

   /* Say component cable is plugged */
   vi->dtv_status.component_plugged = config_get_bool(&SYSCONF_PROGRESSIVE_SCAN);
   /* Triforce IPL requires the DTV NTSC-J flag to be set. */
   vi->dtv_status.ntsc_j = core_system_is_triforce() || region == DISC_REGION_NTSC_J;

   vi->fb_width.Hex      = 0;
   vi->border_hblank.Hex = 0;

   vi->ticks_last_line_start     = 0;
   vi->half_line_count           = 0;
   vi->half_line_of_next_si_poll = VI_HALF_LINES_FOR_SI_POLL; /* the first is at vsync */
   vi->half_line_clock_known     = false;

   vi_update_parameters(vi);
}

void vi_init(video_interface_t *vi)
{
   vi_preset(vi, true);
   vi->event_type_fake_mode = ct_register_event(vi->timing, "FakeVideoMode", vi_fake_mode_event);
   if (vi->config_changed_callback_id == COMMON_CONFIG_NO_CALLBACK)
      vi->config_changed_callback_id = cpu_config_add_callback(vi_refresh_config, vi);
   vi_refresh_config(vi);
}

void vi_do_state(video_interface_t *vi, pointer_wrap_t *p)
{
   double refresh_rate          = vi_target_refresh_rate(vi);
   u32 refresh_rate_numerator   = vi_target_refresh_rate_numerator(vi);
   u32 refresh_rate_denominator = vi_target_refresh_rate_denominator(vi);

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
   POINTER_WRAP_DO(p, vi->filter_coef_tables);
   POINTER_WRAP_DO(p, vi->unknown_aa_register);
   POINTER_WRAP_DO(p, vi->clock);
   POINTER_WRAP_DO(p, vi->dtv_status);
   POINTER_WRAP_DO(p, vi->fb_width);
   POINTER_WRAP_DO(p, vi->border_hblank);
   POINTER_WRAP_DO(p, refresh_rate);
   POINTER_WRAP_DO(p, refresh_rate_numerator);
   POINTER_WRAP_DO(p, refresh_rate_denominator);
   POINTER_WRAP_DO(p, vi->ticks_last_line_start);
   POINTER_WRAP_DO(p, vi->half_line_count);
   POINTER_WRAP_DO(p, vi->half_line_of_next_si_poll);
   POINTER_WRAP_DO(p, vi->even_field_first_hl);
   POINTER_WRAP_DO(p, vi->odd_field_first_hl);
   POINTER_WRAP_DO(p, vi->even_field_last_hl);
   POINTER_WRAP_DO(p, vi->odd_field_last_hl);
   /* A loaded state has the VI event on its very next half-line (vi_prepare_for_state), and the
    * refresh rate of this run's fields, not of the run it was made in. */
   if (pointer_wrap_is_read(p))
   {
      vi->half_line_clock_known = false;
      vi_share_mode(vi);
   }
}
