/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The parameter blocks (PBs) of AX's voices, as the game has them, of 16-bit words */

#ifndef CORE_HW_DSPHLE_UCODES_AX_STRUCTS_H
#define CORE_HW_DSPHLE_UCODES_AX_STRUCTS_H

#include "Common/CommonTypes.h"

typedef struct ax_volume
{
   u16 volume;
   u16 volume_delta;
} ax_volume_t;

typedef struct ax_pb_mixer
{
   ax_volume_t main_left, main_right;
   ax_volume_t auxA_left, auxA_right;
   ax_volume_t auxB_left, auxB_right;
   /* This somewhat strange-looking order of surround channels
    * allows the ucode to use the 2-channel IROM function mix_two_add()
    * when mixing (auxb_s and main_s) or (main_s and auxa_s). */
   ax_volume_t auxB_surround;
   ax_volume_t main_surround;
   ax_volume_t auxA_surround;
} ax_pb_mixer_t;

typedef struct ax_pb_mixer_wii
{
   ax_volume_t main_left, main_right;
   ax_volume_t auxA_left, auxA_right;
   ax_volume_t auxB_left, auxB_right;
   /* Note: the following elements usage changes a little in DPL2 mode
    * TODO: implement and comment it in the mixer */
   ax_volume_t auxC_left, auxC_right;
   ax_volume_t main_surround;
   ax_volume_t auxA_surround;
   ax_volume_t auxB_surround;
   ax_volume_t auxC_surround;
} ax_pb_mixer_wii_t;

typedef struct ax_pb_mixer_wm
{
   ax_volume_t main0, aux0;
   ax_volume_t main1, aux1;
   ax_volume_t main2, aux2;
   ax_volume_t main3, aux3;
} ax_pb_mixer_wm_t;

typedef struct ax_pb_initial_time_delay
{
   u16 on;
   u16 addrMemHigh;
   u16 addrMemLow;
   u16 offsetLeft;
   u16 offsetRight;
   u16 targetLeft;
   u16 targetRight;
} ax_pb_initial_time_delay_t;

typedef struct ax_pb_update
{
   u16 pb_offset;
   u16 new_value;
} ax_pb_update_t;
#define PB_UPDATES_MAX 32

/* Update data - read these each 1ms subframe and use them!
 * It seems that to provide higher time precisions for MIDI events, some games
 * use this thing to update the parameter blocks per 1ms sub-block (a block is 5ms).
 * Using this data should fix games that are missing MIDI notes. */
typedef struct ax_pb_updates
{
   u16 num_updates[5];
   u16 data_hi; /* These point to main RAM. */
   u16 data_lo;
} ax_pb_updates_t;

/* Same for Wii, where frames are only 3 ms. */
typedef struct ax_pb_updates_wii
{
   u16 num_updates[3];
   u16 data_hi;
   u16 data_lo;
} ax_pb_updates_wii_t;

/* The DSP stores the final sample values for each voice after every frame of processing.
 * The values are then accumulated for all dropped voices, added to the next frame of audio,
 * and ramped down on a per-sample basis to provide a gentle "roll off." */
typedef struct ax_pb_dpop
{
   s16 main_left;
   s16 auxA_left;
   s16 auxB_left;

   s16 main_right;
   s16 auxA_right;
   s16 auxB_right;

   s16 main_surround;
   s16 auxA_surround;
   s16 auxB_surround;
} ax_pb_dpop_t;

typedef struct ax_pb_dpop_wii
{
   s16 main_left;
   s16 auxA_left;
   s16 auxB_left;
   s16 auxC_left;

   s16 main_right;
   s16 auxA_right;
   s16 auxB_right;
   s16 auxC_right;

   s16 main_surround;
   s16 auxA_surround;
   s16 auxB_surround;
   s16 auxC_surround;
} ax_pb_dpop_wii_t;

typedef struct ax_pb_dpop_wm
{
   s16 main0;
   s16 main1;
   s16 main2;
   s16 main3;

   s16 aux0;
   s16 aux1;
   s16 aux2;
   s16 aux3;
} ax_pb_dpop_wm_t;

typedef struct ax_pb_volume_envelope
{
   s16 cur_volume; /* Volume at start of frame */
   s16 cur_volume_delta; /* Signed per sample delta (96 samples per frame) */
} ax_pb_volume_envelope_t;

typedef struct ax_pb_unknown2
{
   u16 unknown_reserved[3];
} ax_pb_unknown2_t;

typedef struct ax_pb_audio_addr
{
   u16 looping;
   u16 sample_format;
   u16 loop_addr_hi; /* Start of loop: a shared "zero" buffer if one-shot mode is active */
   u16 loop_addr_lo;
   u16 end_addr_hi; /* End of sample (and loop), inclusive */
   u16 end_addr_lo;
   u16 cur_addr_hi;
   u16 cur_addr_lo;
} ax_pb_audio_addr_t;

typedef struct ax_pb_adpcm_info
{
   s16 coefs[16];
   u16 gain;
   u16 pred_scale;
   s16 yn1;
   s16 yn2;
} ax_pb_adpcm_info_t;

typedef struct ax_pb_sample_rate_converter
{
   /* ratio = (f32)ratio * 0x10000;
    * valid range is 1/512 to 4.0000 */
   u16 ratio_hi; /* integer part of sampling ratio */
   u16 ratio_lo; /* fraction part of sampling ratio */
   u16 cur_addr_frac;
   s16 last_samples[4];
} ax_pb_sample_rate_converter_t;

typedef struct ax_pb_sample_rate_converter_wm
{
   u16 cur_addr_frac;
   s16 last_samples[4];
} ax_pb_sample_rate_converter_wm_t;

typedef struct ax_pb_adpcm_loop_info
{
   u16 pred_scale;
   u16 yn1;
   u16 yn2;
} ax_pb_adpcm_loop_info_t;

typedef struct ax_pb_low_pass_filter
{
   u16 on;
   s16 yn1;
   u16 a0;
   s16 b0;
} ax_pb_low_pass_filter_t;

typedef struct ax_pb
{
   u16 next_pb_hi;
   u16 next_pb_lo;
   u16 this_pb_hi;
   u16 this_pb_lo;

   u16 src_type; /* Type of sample rate converter (none, ?, linear) */
   u16 coef_select;
   u16 mixer_control;

   u16 running; /* 1 = playing, anything else = stopped */
   u16 is_stream; /* 1 = stream, anything else = one shot */

   ax_pb_mixer_t mixer;
   ax_pb_initial_time_delay_t initial_time_delay;
   ax_pb_updates_t updates;
   ax_pb_dpop_t dpop;
   ax_pb_volume_envelope_t vol_env;
   ax_pb_unknown2_t unknown3;
   ax_pb_audio_addr_t audio_addr;
   ax_pb_adpcm_info_t adpcm;
   ax_pb_sample_rate_converter_t src;
   ax_pb_adpcm_loop_info_t adpcm_loop_info;
   ax_pb_low_pass_filter_t lpf; /* Not in the first version (AX.c) */
   u16 loop_counter;

   u16 padding[24];
} ax_pb_t;

typedef struct ax_pb_high_pass_filter
{
   u16 on;
   u16 unk[3];
} ax_pb_high_pass_filter_t;

typedef struct ax_pb_biquad_filter
{
   u16 on;
   s16 xn1; /* History data */
   s16 xn2;
   s16 yn1;
   s16 yn2;
   s16 b0; /* Filter coefficients */
   s16 b1;
   s16 b2;
   s16 a1;
   s16 a2;
} ax_pb_biquad_filter_t;

typedef union ax_pb_inf_impulse_response_wm
{
   u16 on; /* 0: off, 2: biquad, other: low-pass */
   ax_pb_low_pass_filter_t lpf;
   ax_pb_biquad_filter_t biquad;
} ax_pb_inf_impulse_response_wm_t;

typedef struct ax_pb_wii
{
   u16 next_pb_hi;
   u16 next_pb_lo;
   u16 this_pb_hi;
   u16 this_pb_lo;

   u16 src_type; /* Type of sample rate converter (none, 4-tap, linear) */
   u16 coef_select; /* coef for the 4-tap src */
   u16 mixer_control_hi;
   u16 mixer_control_lo;

   u16 running; /* 1=RUN   0=STOP */
   u16 is_stream; /* 1 = stream, 0 = one shot */

   ax_pb_mixer_wii_t mixer;
   ax_pb_initial_time_delay_t initial_time_delay;
   ax_pb_dpop_wii_t dpop;
   ax_pb_updates_wii_t updates; /* Not present in all versions of the struct. */
   ax_pb_volume_envelope_t vol_env;
   ax_pb_audio_addr_t audio_addr;
   ax_pb_adpcm_info_t adpcm;
   ax_pb_sample_rate_converter_t src;
   ax_pb_adpcm_loop_info_t adpcm_loop_info;
   ax_pb_low_pass_filter_t lpf;
   /* Older versions have the shorter high-pass filter here (ax_pb_high_pass_filter_t) */
   ax_pb_biquad_filter_t biquad;
   /* the Wii Remote's speaker */
   u16 remote;
   u16 remote_mixer_control;

   ax_pb_mixer_wm_t remote_mixer;
   ax_pb_dpop_wm_t remote_dpop;
   ax_pb_sample_rate_converter_wm_t remote_src;
   ax_pb_inf_impulse_response_wm_t remote_iir;

   u16 pad[2]; /* to a multiple of 32 bytes */
} ax_pb_wii_t;

enum
{
   SRCTYPE_POLYPHASE = 0,
   SRCTYPE_LINEAR = 1,
   SRCTYPE_NEAREST = 2
};

#endif
