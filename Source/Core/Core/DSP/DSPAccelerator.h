/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_DSP_ACCELERATOR_H
#define CORE_DSP_DSP_ACCELERATOR_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Core/HW/DSPInterface.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Whose accelerator it is, which decides what its end exceptions do */
enum
{
  DSP_ACCEL_LLE = 0,
  DSP_ACCEL_AESND,
  DSP_ACCEL_AXGC,
  DSP_ACCEL_AXWII
};

/* The sample format register: bits 0-1 the access size, 2-3 the decoding, 4-5 the gain scale (a
 * PCM sample is multiplied by the gain, then divided by it), the rest unknown. */
#define DSP_ACCEL_FORMAT_SIZE(format) ((format) & 3)
#define DSP_ACCEL_FORMAT_DECODE(format) (((format) >> 2) & 3)
#define DSP_ACCEL_FORMAT_GAIN_SCALE(format) (((format) >> 4) & 3)
#define DSP_ACCEL_FORMAT_UNKNOWN(format) ((format) >> 6)

enum
{
  DSP_ACCEL_SIZE_4BIT = 0,
  DSP_ACCEL_SIZE_8BIT = 1,
  DSP_ACCEL_SIZE_16BIT = 2,
  DSP_ACCEL_SIZE_INVALID = 3
};

enum
{
  DSP_ACCEL_DECODE_ADPCM = 0,           /* ADPCM reads from ARAM, ACCA increments */
  DSP_ACCEL_DECODE_MMIO_PCM_NO_INC = 1, /* PCM reads from ACIN, ACCA doesn't increment */
  DSP_ACCEL_DECODE_PCM = 2,             /* PCM reads from ARAM, ACCA increments */
  DSP_ACCEL_DECODE_MMIO_PCM_INC = 3     /* PCM reads from ACIN, ACCA increments */
};

enum
{
  DSP_ACCEL_GAIN_SCALE_2048 = 0,
  DSP_ACCEL_GAIN_SCALE_1 = 1,
  DSP_ACCEL_GAIN_SCALE_65536 = 2,
  DSP_ACCEL_GAIN_SCALE_INVALID = 3
};

#define DSP_ACCEL_START_END_ADDRESS_MASK 0x3fffffff
#define DSP_ACCEL_CURRENT_ADDRESS_MASK 0xbfffffff

struct pointer_wrap;
struct sdsp;

/* The DSP accelerator: its registers, read and written as fields but for the setters below.
 * @aram: where every accelerator reads and writes, LLE's and the HLE microcodes' alike; @dsp: the
 * LLE DSP (DSPCore.h) an exception is raised in; @pb: the AX parameter block of the voice it
 * reads for. */
typedef struct dsp_accelerator
{
  dsp_interface_t* aram;
  struct sdsp* dsp;
  void* pb;

  uint32_t start_address;
  uint32_t end_address;
  uint32_t current_address;
  uint16_t sample_format;
  int16_t gain;
  int16_t yn1;
  int16_t yn2;
  uint16_t pred_scale;
  uint16_t input;

  /* When an ACCOV is triggered, the accelerator stops reading back anything and updating the
   * current address register, unless the YN2 register is written to. This is kept track of
   * internally; this state is not exposed via any register. */
  bool reads_stopped;
  uint8_t kind;
} dsp_accelerator_t;

/* As made anew: its registers cleared */
void dsp_accel_init(dsp_accelerator_t* acc, dsp_interface_t* aram, uint8_t kind,
                    struct sdsp* dsp);

uint16_t dsp_accel_read_sample(dsp_accelerator_t* acc, const int16_t* coefs);
/* Zelda ucode reads ARAM through 0xffd3. */
uint16_t dsp_accel_read_raw(dsp_accelerator_t* acc);
void dsp_accel_write_raw(dsp_accelerator_t* acc, uint16_t value);

/* The registers a write changes more of */
static INLINE void dsp_accel_set_start_address(dsp_accelerator_t* acc, uint32_t address)
{
  acc->start_address = address & DSP_ACCEL_START_END_ADDRESS_MASK;
}
static INLINE void dsp_accel_set_end_address(dsp_accelerator_t* acc, uint32_t address)
{
  acc->end_address = address & DSP_ACCEL_START_END_ADDRESS_MASK;
}
static INLINE void dsp_accel_set_current_address(dsp_accelerator_t* acc, uint32_t address)
{
  acc->current_address = address & DSP_ACCEL_CURRENT_ADDRESS_MASK;
}
/* resumes reads */
static INLINE void dsp_accel_set_yn2(dsp_accelerator_t* acc, int16_t yn2)
{
  acc->yn2 = yn2;
  acc->reads_stopped = false;
}
static INLINE void dsp_accel_set_pred_scale(dsp_accelerator_t* acc, uint16_t pred_scale)
{
  acc->pred_scale = pred_scale & 0x7f;
}

/* An AX voice's sample read end: loops it or stops it. Defined with the AX microcodes, one for
 * the GameCube's parameter blocks and one for the Wii's. */
void dsp_hle_axgc_sample_read_end(dsp_accelerator_t* acc);
void dsp_hle_axwii_sample_read_end(dsp_accelerator_t* acc);

/* DSPCore.c */
void dsp_accel_do_state(dsp_accelerator_t* acc, struct pointer_wrap* p);

#ifdef __cplusplus
}
#endif

#endif
