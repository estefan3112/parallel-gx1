/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_DSP_HOST_H
#define CORE_DSP_DSP_HOST_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/DSP/DSPAccelerator.h"

RETRO_BEGIN_DECLS

struct dsp_core;
struct sdsp;

/* What the DSP core asks of the environment it runs in (HW/DSPLLE/DSPHost.c) */

/* The instruction ROM, DSP_IROM_SIZE words, which is where the DSP boots from, and the
 * coefficient ROM, DSP_COEF_SIZE words, loaded into the DSP's own memory; false when they could
 * not be */
bool dsp_host_load_roms(u16 *irom, u16 *coef);
/* Gives an accelerator the ARAM */
void dsp_host_init_accelerator(dsp_accelerator_t *acc, struct sdsp *dsp);

void dsp_host_dma_to_dsp(u16 *dst, u32 addr, u32 size);
void dsp_host_dma_from_dsp(const u16 *src, u32 addr, u32 size);
/* Whether the DSP runs on a thread of its own */
bool dsp_host_on_thread(void);
/* The DSP's interrupt, for the CPU */
void dsp_host_interrupt_request(void);
/* The time base, and a look at the control register again in that many CPU cycles */
u64 dsp_host_time_base(void);
void dsp_host_check_again(int cycles);

/* The DSP has new code: size bytes, big endian, at code, or that came from addr in the emulated
 * memory */
void dsp_host_code_loaded(struct dsp_core *core, const u8 *code, size_t size);
void dsp_host_code_loaded_from(struct dsp_core *core, u32 addr, size_t size);

RETRO_END_DECLS

#endif
