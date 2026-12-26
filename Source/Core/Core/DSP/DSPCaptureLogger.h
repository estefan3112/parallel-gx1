/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DSP_DSPCAPTURELOGGER_H
#define DSP_DSPCAPTURELOGGER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/PcapFile.h"

RETRO_BEGIN_DECLS

/* Structured records of the DSP's internal data transfers, appended to a PCAP capture in a
 * custom packet format. These are called from the DSP emulator's critical paths, only while a
 * capture is open. */

/* An access (read or write) to a memory mapped register of the external interface (IFX); these
 * are always 16 bits. */
void dsp_capture_ifx_access(common_pcap_t *pcap, bool read, uint16_t address, uint16_t value);

/* A DMA between main memory and DSP memory, either way, DRAM or IRAM; the control field is kept
 * as the register had it, for whatever reads the capture. length is in bytes, not DSP words. */
void dsp_capture_dma(common_pcap_t *pcap, uint16_t control, uint32_t gc_address,
      uint16_t dsp_address, uint16_t length, const uint8_t *data);

RETRO_END_DECLS

#endif
