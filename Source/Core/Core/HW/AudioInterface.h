// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// See CPP file for comments.

#pragma once

/* The audio interface: the disc's streamed audio, its sample counter and interrupt, and the rate
 * of the DSP's audio DMA. A plain struct and functions on it, as everything here is to be. */

#include "Common/CommonTypes.h"

struct pointer_wrap;
namespace Core
{
class System;
}
typedef struct ct_event_type ct_event_type_t;
typedef struct mmio_mapping mmio_mapping_t;

/* The control register */
#define AI_CR_PSTAT (1u << 0)    /* sample counter/playback enable */
#define AI_CR_AISFR (1u << 1)    /* AIS frequency (0=32khz 1=48khz) */
#define AI_CR_AIINTMSK (1u << 2) /* 0=interrupt masked 1=interrupt enabled */
#define AI_CR_AIINT (1u << 3)    /* audio interrupt status */
/* Whether AIINT is affected by the interrupt timing register matching the sample counter.
 * Once set, AIINT will hold its last value */
#define AI_CR_AIINTVLD (1u << 4)
#define AI_CR_SCRESET (1u << 5) /* write to reset counter */
#define AI_CR_AIDFR (1u << 6)   /* AID frequency (0=48khz 1=32khz) */

typedef struct audio_interface
{
  Core::System* system;

  /* the registers */
  u32 control; /* AI_CR_* */
  u32 volume;  /* left in bits 0-7, right in 8-15 */
  u32 sample_counter;
  u32 interrupt_timing;

  u64 last_cpu_time;
  u64 cpu_cycles_per_sample;

  u32 ais_sample_rate_divisor;
  u32 aid_sample_rate_divisor;

  ct_event_type_t* event_type_ai;
} audio_interface_t;

/* Made with the system */
void ai_construct(audio_interface_t* ai, Core::System* system);

void ai_init(audio_interface_t* ai);
void ai_do_state(audio_interface_t* ai, struct pointer_wrap* p);
void ai_register_mmio(audio_interface_t* ai, mmio_mapping_t* mmio, u32 base);

static inline bool ai_is_playing(const audio_interface_t* ai)
{
  return (ai->control & AI_CR_PSTAT) != 0;
}

/* The audio rate divisors, of FIELD_AUDIO_RATE_DIVIDEND: of the DSP's DMA, and of the stream */
static inline u32 ai_aid_sample_rate_divisor(const audio_interface_t* ai)
{
  return ai->aid_sample_rate_divisor;
}

static inline u32 ai_ais_sample_rate_divisor(const audio_interface_t* ai)
{
  return ai->ais_sample_rate_divisor;
}

/* Whether the stream is at 32 kHz, else 48. On GameCube the named rates are slightly higher than
 * the names, a hardware bug. */
static inline bool ai_ais_is_32khz(const audio_interface_t* ai)
{
  return (ai->control & AI_CR_AISFR) == 0;
}
