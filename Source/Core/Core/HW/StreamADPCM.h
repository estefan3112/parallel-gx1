/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Adapted from in_cube by hcs & destop */

#ifndef CORE_HW_STREAM_ADPCM_H
#define CORE_HW_STREAM_ADPCM_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* The disc's streamed audio: blocks of ADPCM, two channels */
#define STREAM_ADPCM_ONE_BLOCK_SIZE 32
#define STREAM_ADPCM_SAMPLES_PER_BLOCK 28

/* The two channels' filter history; a state saves the four in this order */
typedef struct stream_adpcm
{
   int32_t histl1;
   int32_t histl2;
   int32_t histr1;
   int32_t histr2;
} stream_adpcm_t;

void stream_adpcm_reset_filter(stream_adpcm_t *dec);

/* STREAM_ADPCM_SAMPLES_PER_BLOCK stereo samples, interleaved, from one block */
void stream_adpcm_decode_block(stream_adpcm_t *dec, int16_t *pcm, const uint8_t *adpcm);

RETRO_END_DECLS

#endif
