/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_PIXEL_ENGINE_H
#define VIDEOCOMMON_PIXEL_ENGINE_H

/* The pixel engine's registers, as the CPU sees them: the configuration the GPU keeps in BP
 * memory read back, the token and finish interrupts the GPU raises, and the bounding box and
 * performance counters. A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct ct_event_type;
struct mmio_mapping;
struct pointer_wrap;

/* Register addresses */
enum
{
  PE_ZCONF = 0x00,         /* Z config */
  PE_ALPHACONF = 0x02,     /* alpha config */
  PE_DSTALPHACONF = 0x04,  /* destination alpha config */
  PE_ALPHAMODE = 0x06,     /* alpha mode config */
  PE_ALPHAREAD = 0x08,     /* alpha read */
  PE_CTRL_REGISTER = 0x0a, /* control */
  PE_TOKEN_REG = 0x0e,     /* token */
  PE_BBOX_LEFT = 0x10,     /* bounding box left pixel */
  PE_BBOX_RIGHT = 0x12,    /* bounding box right pixel */
  PE_BBOX_TOP = 0x14,      /* bounding box top pixel */
  PE_BBOX_BOTTOM = 0x16,   /* bounding box bottom pixel */

  PE_PERF_ZCOMP_INPUT_ZCOMPLOC_L = 0x18,
  PE_PERF_ZCOMP_INPUT_ZCOMPLOC_H = 0x1a,
  PE_PERF_ZCOMP_OUTPUT_ZCOMPLOC_L = 0x1c,
  PE_PERF_ZCOMP_OUTPUT_ZCOMPLOC_H = 0x1e,
  PE_PERF_ZCOMP_INPUT_L = 0x20,
  PE_PERF_ZCOMP_INPUT_H = 0x22,
  PE_PERF_ZCOMP_OUTPUT_L = 0x24,
  PE_PERF_ZCOMP_OUTPUT_H = 0x26,
  PE_PERF_BLEND_INPUT_L = 0x28,
  PE_PERF_BLEND_INPUT_H = 0x2a,
  PE_PERF_EFB_COPY_CLOCKS_L = 0x2c,
  PE_PERF_EFB_COPY_CLOCKS_H = 0x2e
};

/* What an EFB peek reads as alpha: the alpha read register's low two bits */
enum pe_alpha_read_mode
{
  PE_ALPHA_READ_00 = 0,  /* always 0x00 */
  PE_ALPHA_READ_FF = 1,  /* always 0xFF */
  PE_ALPHA_READ_NONE = 2 /* the real alpha */
};

/* The control register */
#define PE_CTRL_TOKEN_ENABLE 0x1
#define PE_CTRL_FINISH_ENABLE 0x2
#define PE_CTRL_TOKEN 0x4  /* write only: clears the token interrupt */
#define PE_CTRL_FINISH 0x8 /* write only: clears the finish interrupt */

typedef struct pixel_engine
{
  core_system_t* system;

  /* the registers as the CPU wrote them: only the control register and the alpha read mode
   * matter here */
  u16 z_conf;
  u16 alpha_conf;
  u16 dst_alpha_conf;
  u16 alpha_mode_conf;
  u16 alpha_read;
  u16 control;

  /* what the video thread raised for the CPU thread: the token in the low 16 bits, the
   * PE_PENDING_* flags above them */
  retro_atomic_int_t pending;
  u16 token;

  bool signal_token_interrupt;
  bool signal_finish_interrupt;

  struct ct_event_type* event_type_set_token_finish;
} pixel_engine_t;

/* Made with the system, before Init */
void pe_construct(pixel_engine_t* pe, core_system_t* system);

void pe_init(pixel_engine_t* pe);
void pe_do_state(pixel_engine_t* pe, struct pointer_wrap* p);

void pe_register_mmio(pixel_engine_t* pe, struct mmio_mapping* mmio, u32 base);

/* The video thread */
void pe_set_token(pixel_engine_t* pe, u16 token, bool interrupt, int cycles_into_future);
void pe_set_finish(pixel_engine_t* pe, int cycles_into_future);

static INLINE enum pe_alpha_read_mode pe_alpha_read_mode(const pixel_engine_t* pe)
{
  return (enum pe_alpha_read_mode)(pe->alpha_read & 3);
}

RETRO_END_DECLS

#endif
