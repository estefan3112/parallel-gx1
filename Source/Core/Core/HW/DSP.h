/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_DSP_H
#define CORE_HW_DSP_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HW/DSPInterface.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct core_timing;
struct ct_event_type;
struct dsp_emulator;
struct hsp;
struct memory_manager;
struct mmio_mapping;
struct pointer_wrap;
struct processor_interface;

#define DSPI_ARAM_SIZE 0x01000000u /* 16 MB */
#define DSPI_ARAM_MASK 0x00FFFFFFu

/* The DSP interface: the mailboxes and control register in front of the DSP emulator, ARAM and
 * its DMA, and the audio DMA. A plain struct and functions on it, as everything here is to be. */

/* The control register: an interrupt's mask is the bit above it (DSP_INT_*) */
#define DSPI_CR_RESET 0x0001u /* write 1 to reset and waits for 0 */
#define DSPI_CR_ASSERT_INT 0x0002u
#define DSPI_CR_HALT 0x0004u
#define DSPI_CR_AID 0x0008u
#define DSPI_CR_AID_MASK 0x0010u
#define DSPI_CR_ARAM 0x0020u
#define DSPI_CR_ARAM_MASK 0x0040u
#define DSPI_CR_DSP 0x0080u
#define DSPI_CR_DSP_MASK 0x0100u
#define DSPI_CR_DMA_STATE 0x0200u /* DSPGetDMAStatus() and __ARWaitForDMA() read it */
#define DSPI_CR_INIT_CODE 0x0400u /* the DSP was initialized? */
#define DSPI_CR_INIT 0x0800u      /* DSPInit() writes it */
#define DSPI_CR_PAD 0xF000u
/* What of it is the DSP emulator's */
#define DSPI_CR_EMULATOR 0x0C07u

/* The ARAM DMA count */
#define DSPI_ARAM_CNT_COUNT 0x7FFFFFFFu
#define DSPI_ARAM_CNT_DIR 0x80000000u /* 0: MRAM -> ARAM 1: ARAM -> MRAM */

/* The audio DMA control */
#define DSPI_AUDIO_DMA_BLOCKS 0x7FFFu
#define DSPI_AUDIO_DMA_ENABLE 0x8000u

/* Laid out as savestates have them */
typedef struct dspi_audio_dma
{
  u32 current_source_address;
  u16 remaining_blocks_count;
  u32 source_address;
  u16 control; /* DSPI_AUDIO_DMA_* */
} dspi_audio_dma_t;

typedef struct dspi_aram_dma
{
  u32 mm_addr;
  u32 ar_addr;
  u32 cnt; /* DSPI_ARAM_CNT_* */
} dspi_aram_dma_t;

typedef struct dspi_aram
{
  /* Wii EXRAM is managed in Memory, so is neither saved nor freed here */
  bool wii_mode;
  u32 size;
  u32 mask;
  u8* ptr; /* aka audio ram, auxiliary ram, MEM2, EXRAM, etc... */
} dspi_aram_t;

struct dsp_interface
{
  core_system_t* system;
  struct core_timing* timing;
  struct memory_manager* memory;
  struct processor_interface* pi;
  struct hsp* hsp;

  dspi_aram_t aram;
  dspi_audio_dma_t audio_dma;
  dspi_aram_dma_t aram_dma;
  u16 dsp_control; /* DSPI_CR_* */
  u16 aram_info;   /* bits 0-5: size, bit 6 unknown */
  u16 aram_mode;
  u16 aram_refresh;
  int dsp_slice;

  struct dsp_emulator* dsp_emulator;
  bool is_lle;

  struct ct_event_type* event_type_generate_dsp_interrupt;
  struct ct_event_type* event_type_complete_aram;
};

/* Made with the system, whose parts it uses; gone with it, the emulator too */
void dspi_construct(dsp_interface_t* dspi, core_system_t* system, struct core_timing* timing,
                    struct memory_manager* memory, struct processor_interface* pi,
                    struct hsp* hsp);
void dspi_destroy(dsp_interface_t* dspi);

void dspi_init(dsp_interface_t* dspi, bool hle);
/* A new DSP emulator, and the interface as at init */
void dspi_reinit(dsp_interface_t* dspi, bool hle);
void dspi_shutdown(dsp_interface_t* dspi);
void dspi_do_state(dsp_interface_t* dspi, struct pointer_wrap* p);
void dspi_register_mmio(dsp_interface_t* dspi, struct mmio_mapping* mmio, u32 base);

/* dspi_generate_interrupt_from_emu, dspi_read_aram and dspi_write_aram: DSPInterface.h */

/* CoreTiming's: a block of audio DMA pushed, and a slice of the DSP's time run */
void dspi_update_audio_dma(dsp_interface_t* dspi);
void dspi_update_dsp_slice(dsp_interface_t* dspi, int cycles);

RETRO_END_DECLS

#endif
