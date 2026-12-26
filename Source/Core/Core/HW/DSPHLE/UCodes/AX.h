/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* High-level emulation for the AX GameCube UCode, and what the Wii's shares with it.
 *
 * TODO:
 *  * Depop support
 *  * ITD support
 *  * Polyphase sample interpolation support (not very useful)
 *  * Dolby Pro 2 mixing with recent AX versions */

#ifndef CORE_HW_DSPHLE_UCODES_AX_H
#define CORE_HW_DSPHLE_UCODES_AX_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/HW/DSPHLE/UCodes/UCodes.h"

RETRO_BEGIN_DECLS

/* The buffers voices are mixed to: a left, a right and a surround one of each bus. C is the
 * Wii's. */
enum
{
   AX_MAIN = 0,
   AX_AUXA = 3,
   AX_AUXB = 6,
   AX_AUXC = 9,

   AX_LEFT = 0,
   AX_RIGHT = 1,
   AX_SURROUND = 2,

   AX_GC_BUFFERS = 9,
   AX_WII_BUFFERS = 12,
   /* the Wii Remotes' speakers: a main and an aux one of each */
   AX_WM_BUFFERS = 8
};

/* 32 samples per millisecond, 5 of these a frame on the GameCube and 3 on the Wii */
#define AX_SAMPLES_PER_MS 32
#define AX_GC_SAMPLES     (AX_SAMPLES_PER_MS * 5)
#define AX_WII_SAMPLES    (AX_SAMPLES_PER_MS * 3)
#define AX_WM_SAMPLES     (6 * 3)

/* A voice's mixer_control does not mean the same in all AX versions, so it is converted to
 * these: two bits a buffer, in the buffers' order */
#define AX_MIX(buffer)      (1u << (2 * (buffer)))
#define AX_MIX_RAMP(buffer) (2u << (2 * (buffer)))

#define AX_CMDLIST_WORDS 512
#define AX_COEFFS        0x800

typedef struct ax_ucode
{
   dsp_ucode_t base;
   void (*run_commands)(struct ax_ucode *ax);

   s32 samples[AX_GC_BUFFERS][AX_GC_SAMPLES];

   u16 cmdlist[AX_CMDLIST_WORDS];
   u32 cmdlist_size;
   /* where the next word is taken from */
   u32 cmdlist_pos;
   /* how many lists were gone on to from the first */
   u32 cmdlist_count;

   u32 mail_state;

   /* Table of coefficients for polyphase sample rate conversion.
    * The coefficients aren't always available (they are part of the DSP DROM)
    * so we also need to know if they are valid or not. */
   bool coeffs_loaded;
   u32 coeffs_checksum;
   s16 coeffs[AX_COEFFS];

   u16 compressor_pos;

   dsp_accelerator_t accelerator;
} ax_ucode_t;

/* ---- The command list. What is read past its end is 0. */

u16 ax_next_word(ax_ucode_t *ax);
u32 ax_next_address(ax_ucode_t *ax);
/* A list of @size words at @address in place of the one before: false when it is too large, not
 * in emulated memory, or one of too many a frame. */
bool ax_copy_cmdlist(ax_ucode_t *ax, u32 address, u32 size);

/* ---- Samples in emulated memory: @count big endian ones of 32 bits, lent; NULL, and nothing is
 * to be mixed, where they are not all there */

const u8 *ax_lend_samples(ax_ucode_t *ax, u32 address, u32 count);
void ax_upload_samples(ax_ucode_t *ax, u32 address, const s32 *samples, u32 count);
void ax_add_samples(s32 *to, const u8 *from, u32 count);
void ax_sub_samples(s32 *to, const u8 *from, u32 count);
/* Each multiplied by its volume, in 1.15 */
void ax_add_samples_with_ramp(s32 *to, const u8 *from, const u16 *volumes, u32 count);
/* A frame's right and left ones in turn, saturated to 16 bits */
void ax_output_samples(ax_ucode_t *ax, u32 address, const s32 *left, const s32 *right, u32 count);
/* Buffer @index of those told of at @init as each starts: a value, and how it goes on */
void ax_init_buffer(s32 *buffer, const u8 *init, u32 index, u32 count);

/* ---- */

void ax_initialize(dsp_ucode_t *ucode);
void ax_handle_mail(dsp_ucode_t *ucode, u32 mail);
void ax_update(dsp_ucode_t *ucode);
void ax_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p);
void ax_run_compressor(
      ax_ucode_t *ax, u16 threshold, u16 release_frames, u32 table_address, u32 samples);

RETRO_END_DECLS

#endif
