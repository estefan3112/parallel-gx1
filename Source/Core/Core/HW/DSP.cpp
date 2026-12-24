// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// AID / AUDIO_DMA controls pushing audio out to the SRC and then the speakers.
// The audio DMA pushes audio through a small FIFO 32 bytes at a time, as
// needed.

// The SRC behind the fifo eats stereo 16-bit data at a sample rate of 32khz,
// that is, 4 bytes at 32 khz, which is 32 bytes at 4 khz. We thereforce
// schedule an event that runs at 4khz, that eats audio from the fifo. Thus, we
// have homebrew audio.

// The AID interrupt is set when the fifo STARTS a transfer. It latches address
// and count into internal registers and starts copying. This means that the
// interrupt handler can simply set the registers to where the next buffer is,
// and start filling it. When the DMA is complete, it will automatically
// relatch and fire a new interrupt.

// Then there's the DSP... what likely happens is that the
// fifo-latched-interrupt handler kicks off the DSP, requesting it to fill up
// the just used buffer through the AXList (or whatever it might be called in
// Nintendo games).

#include "Core/HW/DSP.h"

#include <string.h>

#include "AudioCommon/FieldAudio.h"

#include "Common/CommonTypes.h"
#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

#include "Core/CoreTiming.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

using DSP::INT_AID;
using DSP::INT_ARAM;
using DSP::INT_DSP;

/* the registers, from the interface's base */
enum
{
  DSP_MAIL_TO_DSP_HI = 0x5000,
  DSP_MAIL_TO_DSP_LO = 0x5002,
  DSP_MAIL_FROM_DSP_HI = 0x5004,
  DSP_MAIL_FROM_DSP_LO = 0x5006,
  DSP_CONTROL = 0x500A,
  DSP_INTERRUPT_CONTROL = 0x5010,
  AR_INFO = 0x5012,  // These names are a good guess at best
  AR_MODE = 0x5016,  //
  AR_REFRESH = 0x501a,
  AR_DMA_MMADDR_H = 0x5020,
  AR_DMA_MMADDR_L = 0x5022,
  AR_DMA_ARADDR_H = 0x5024,
  AR_DMA_ARADDR_L = 0x5026,
  AR_DMA_CNT_H = 0x5028,
  AR_DMA_CNT_L = 0x502A,
  AUDIO_DMA_START_HI = 0x5030,
  AUDIO_DMA_START_LO = 0x5032,
  AUDIO_DMA_BLOCKS_LENGTH = 0x5034,  // Ever used?
  AUDIO_DMA_CONTROL_LEN = 0x5036,
  AUDIO_DMA_BLOCKS_LEFT = 0x503A,
};

#define DSP_MAIL_SLICE 72

/* savestates copy the DMA registers as they are */
static_assert(sizeof(dspi_audio_dma_t) == 16, "the audio DMA's state changed size");
static_assert(sizeof(dspi_aram_dma_t) == 12, "the ARAM DMA's state changed size");

void dspi_construct(dsp_interface_t* dspi, Core::System* system)
{
  dspi->system = system;
  dspi->aram.wii_mode = false;
  dspi->aram.size = DSP::ARAM_SIZE;
  dspi->aram.mask = DSP::ARAM_MASK;
  dspi->aram.ptr = NULL;
  memset(&dspi->audio_dma, 0, sizeof(dspi->audio_dma));
  memset(&dspi->aram_dma, 0, sizeof(dspi->aram_dma));
  dspi->dsp_control = 0;
  dspi->aram_info = 0;
  dspi->aram_mode = 0;
  dspi->aram_refresh = 0;
  dspi->dsp_slice = 0;
  dspi->dsp_emulator = NULL;
  dspi->is_lle = false;
  dspi->event_type_generate_dsp_interrupt = NULL;
  dspi->event_type_complete_aram = NULL;
}

void dspi_destroy(dsp_interface_t* dspi)
{
  dsp_emu_destroy(dspi->dsp_emulator);
}

void dspi_do_state(dsp_interface_t* dspi, pointer_wrap_t* p)
{
  if (!dspi->aram.wii_mode)
    pointer_wrap_do(p, dspi->aram.ptr, dspi->aram.size);
  POINTER_WRAP_DO(p, dspi->dsp_control);
  POINTER_WRAP_DO(p, dspi->audio_dma);
  POINTER_WRAP_DO(p, dspi->aram_dma);
  POINTER_WRAP_DO(p, dspi->aram_info);
  POINTER_WRAP_DO(p, dspi->aram_mode);
  POINTER_WRAP_DO(p, dspi->aram_refresh);
  POINTER_WRAP_DO(p, dspi->dsp_slice);

  dsp_emu_do_state(dspi->dsp_emulator, p);
}

static void dspi_update_interrupts(dsp_interface_t* dspi)
{
  // For each interrupt bit in DSP_CONTROL, the interrupt enablemask is the bit directly
  // to the left of it. By doing:
  // (DSP_CONTROL>>1) & DSP_CONTROL & MASK_OF_ALL_INTERRUPT_BITS
  // We can check if any of the interrupts are enabled and active, all at once.
  const bool ints_set =
      (((dspi->dsp_control >> 1) & dspi->dsp_control & (INT_DSP | INT_ARAM | INT_AID)) != 0);

  pi_set_interrupt(&dspi->system->GetProcessorInterface(), PI_INT_CAUSE_DSP, ints_set);
}

static void dspi_generate_interrupt(dsp_interface_t* dspi, u64 type)
{
  // The INT_* enumeration members have values that reflect their bit positions in
  // DSP_CONTROL - we mask by (INT_DSP | INT_ARAM | INT_AID) just to ensure people
  // don't call this with bogus values.
  dspi->dsp_control |= (u16)(type & (INT_DSP | INT_ARAM | INT_AID));
  dspi_update_interrupts(dspi);
}

static void dspi_generate_interrupt_callback(Core::System& system, u64 type, s64 cycles_late)
{
  dspi_generate_interrupt(&system.GetDSP(), type);
}

static void dspi_complete_aram_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  dsp_interface_t* const dspi = &system.GetDSP();
  dspi->dsp_control &= ~DSPI_CR_DMA_STATE;
  dspi_generate_interrupt(dspi, INT_ARAM);
}

void dspi_init(dsp_interface_t* dspi, bool hle)
{
  core_timing_t& core_timing = dspi->system->GetCoreTiming();
  dspi_reinit(dspi, hle);
  dspi->event_type_generate_dsp_interrupt =
      ct_register_event(&core_timing, "DSPint", dspi_generate_interrupt_callback);
  dspi->event_type_complete_aram =
      ct_register_event(&core_timing, "ARAMint", dspi_complete_aram_callback);
}

void dspi_reinit(dsp_interface_t* dspi, bool hle)
{
  dsp_emu_destroy(dspi->dsp_emulator);
  dspi->dsp_emulator = dsp_emu_create(*dspi->system, hle);
  dspi->is_lle = dspi->dsp_emulator->is_lle;

  if (dspi->system->IsWii())
  {
    memory_manager_t& memory = dspi->system->GetMemory();
    dspi->aram.wii_mode = true;
    dspi->aram.size = memory.exram_size_real;
    dspi->aram.mask = memory.exram_mask;
    dspi->aram.ptr = memory.exram;
  }
  else
  {
    // On the GameCube, ARAM is accessible only through this interface.
    dspi->aram.wii_mode = false;
    dspi->aram.size = DSP::ARAM_SIZE;
    dspi->aram.mask = DSP::ARAM_MASK;
    dspi->aram.ptr = (u8*)common_allocate_memory_pages(dspi->aram.size);
  }

  memset(&dspi->audio_dma, 0, sizeof(dspi->audio_dma));
  memset(&dspi->aram_dma, 0, sizeof(dspi->aram_dma));

  dspi->dsp_control = DSPI_CR_HALT;

  dspi->aram_info = 0;
  dspi->aram_mode = 1;       // ARAM Controller has init'd
  dspi->aram_refresh = 156;  // 156MHz
}

void dspi_shutdown(dsp_interface_t* dspi)
{
  if (!dspi->aram.wii_mode)
  {
    common_free_memory_pages(dspi->aram.ptr, dspi->aram.size);
    dspi->aram.ptr = NULL;
  }

  dsp_emu_shutdown(dspi->dsp_emulator);
  dsp_emu_destroy(dspi->dsp_emulator);
  dspi->dsp_emulator = NULL;
}

/* In LLE, the DSP is run up to the mail the CPU reads */
static void dspi_catch_up_for_mail(dsp_interface_t* dspi)
{
  if (dspi->dsp_slice > DSP_MAIL_SLICE && dspi->is_lle)
  {
    dsp_emu_update(dspi->dsp_emulator, DSP_MAIL_SLICE);
    dspi->dsp_slice -= DSP_MAIL_SLICE;
  }
}

static u16 dspi_mail_to_dsp_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  dsp_interface_t* const dspi = &system->GetDSP();
  dspi_catch_up_for_mail(dspi);
  return dsp_emu_read_mailbox_high(dspi->dsp_emulator, true);
}

static void dspi_mail_to_dsp_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  dsp_emu_write_mailbox_high(system->GetDSP().dsp_emulator, true, val);
}

static u16 dspi_mail_to_dsp_lo_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return dsp_emu_read_mailbox_low(system->GetDSP().dsp_emulator, true);
}

static void dspi_mail_to_dsp_lo_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  dsp_emu_write_mailbox_low(system->GetDSP().dsp_emulator, true, val);
}

static u16 dspi_mail_from_dsp_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  dsp_interface_t* const dspi = &system->GetDSP();
  dspi_catch_up_for_mail(dspi);
  return dsp_emu_read_mailbox_high(dspi->dsp_emulator, false);
}

static u16 dspi_mail_from_dsp_lo_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return dsp_emu_read_mailbox_low(system->GetDSP().dsp_emulator, false);
}

static u16 dspi_control_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  const dsp_interface_t* const dspi = &system->GetDSP();
  return (dspi->dsp_control & ~DSP::DSP_CONTROL_MASK) |
         (dsp_emu_read_control_register(dspi->dsp_emulator) & DSP::DSP_CONTROL_MASK);
}

static void dspi_control_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  /* what a write sets: the DSP's flags, the interrupt masks and the padding */
  const u16 written = DSPI_CR_RESET | DSPI_CR_ASSERT_INT | DSPI_CR_HALT | DSPI_CR_INIT_CODE |
                      DSPI_CR_INIT | DSPI_CR_AID_MASK | DSPI_CR_ARAM_MASK | DSPI_CR_DSP_MASK |
                      DSPI_CR_PAD;
  dsp_interface_t* const dspi = &system->GetDSP();
  const u16 tmp = (val & ~DSP::DSP_CONTROL_MASK) |
                  (dsp_emu_write_control_register(dspi->dsp_emulator, val) & DSP::DSP_CONTROL_MASK);

  // Not really sure if this is correct, but it works...
  // Kind of a hack because DSP_CONTROL_MASK should make this bit
  // only viewable to DSP emulator
  if (val & DSPI_CR_RESET)
    dspi->audio_dma.control = 0;

  dspi->dsp_control = (dspi->dsp_control & ~written) | (tmp & written);

  /* the interrupts written 1 cleared */
  dspi->dsp_control &= ~(tmp & (DSPI_CR_AID | DSPI_CR_ARAM | DSPI_CR_DSP));

  // unknown
  if (dspi->dsp_control & DSPI_CR_PAD)
  {
    PanicAlert("DSPInterface (w) DSP state (CC00500A) gets a value with junk in the padding %08x",
               (unsigned)val);
  }

  dspi_update_interrupts(dspi);
}

static void dspi_do_aram_dma(dsp_interface_t* dspi);

static void dspi_aram_dma_cnt_lo_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  dsp_interface_t* const dspi = &system->GetDSP();
  dspi->aram_dma.cnt = (dspi->aram_dma.cnt & 0xFFFF0000) | (val & 0xffe0);
  dspi_do_aram_dma(dspi);
}

static void dspi_audio_dma_start_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  /* only bits 0x03ff can be set on GameCube, 0x1fff on Wii */
  *mmio_high_part(&system->GetDSP().audio_dma.source_address) =
      val & (system->IsWii() ? 0x1fff : 0x03ff);
}

static void dspi_audio_dma_control_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  dsp_interface_t* const dspi = &system->GetDSP();
  dspi_audio_dma_t* const dma = &dspi->audio_dma;
  const bool already_enabled = (dma->control & DSPI_AUDIO_DMA_ENABLE) != 0;
  dma->control = val;

  // Only load new values if we're not already doing a DMA transfer,
  // otherwise just let the new values be autoloaded in when the
  // current transfer ends.
  if (!already_enabled && (dma->control & DSPI_AUDIO_DMA_ENABLE))
  {
    dma->current_source_address = dma->source_address;
    dma->remaining_blocks_count = dma->control & DSPI_AUDIO_DMA_BLOCKS;

    INFO_LOG(AUDIO_INTERFACE, "Audio DMA configured: %u blocks from %#010x",
             (unsigned)(dma->control & DSPI_AUDIO_DMA_BLOCKS), dma->source_address);

    // TODO: need hardware tests for the timing of this interrupt.
    // Sky Crawlers crashes at boot if this is scheduled less than 87 cycles in the future.
    // Other Namco games crash too, see issue 9509. For now we will just push it to 200 cycles
    ct_schedule_event(&system->GetCoreTiming(), 200, dspi->event_type_generate_dsp_interrupt,
                      INT_AID, CT_FROM_CPU);
  }
}

static u16 dspi_audio_dma_blocks_left_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  // remaining_blocks_count is zero-based.  DreamMix World Fighters will hang if it
  // never reaches zero.
  const dspi_audio_dma_t* const dma = &system->GetDSP().audio_dma;
  return (dma->remaining_blocks_count > 0 ? dma->remaining_blocks_count - 1 : 0);
}

typedef struct dspi_direct_mmio
{
  u32 addr;
  u16* ptr;
  u16 wmask;
} dspi_direct_mmio_t;

void dspi_register_mmio(dsp_interface_t* dspi, mmio_mapping_t* mmio, u32 base)
{
  const u16 WMASK_NONE = 0x0000;
  const u16 WMASK_AR_INFO = 0x007f;
  const u16 WMASK_AR_REFRESH = 0x07ff;
  const u16 WMASK_AR_HI_RESTRICT = 0x03ff;
  const u16 WMASK_AR_CNT_DIR_BIT = 0x8000;
  const u16 WMASK_LO_ALIGN_32BIT = 0xffe0;

  // Declare all the boilerplate direct MMIOs.
  const dspi_direct_mmio_t directly_mapped_vars[] = {
      // This register is read-only
      {AR_MODE, &dspi->aram_mode, WMASK_NONE},

      // For these registers, only some bits can be set
      {AR_INFO, &dspi->aram_info, WMASK_AR_INFO},
      {AR_REFRESH, &dspi->aram_refresh, WMASK_AR_REFRESH},

      // For AR_DMA_*_H registers, only bits 0x03ff can be set
      // For AR_DMA_*_L registers, only bits 0xffe0 can be set
      {AR_DMA_MMADDR_H, mmio_high_part(&dspi->aram_dma.mm_addr), WMASK_AR_HI_RESTRICT},
      {AR_DMA_MMADDR_L, mmio_low_part(&dspi->aram_dma.mm_addr), WMASK_LO_ALIGN_32BIT},
      {AR_DMA_ARADDR_H, mmio_high_part(&dspi->aram_dma.ar_addr), WMASK_AR_HI_RESTRICT},
      {AR_DMA_ARADDR_L, mmio_low_part(&dspi->aram_dma.ar_addr), WMASK_LO_ALIGN_32BIT},
      // For this register, the topmost (dir) bit can also be set
      {AR_DMA_CNT_H, mmio_high_part(&dspi->aram_dma.cnt),
       (u16)(WMASK_AR_HI_RESTRICT | WMASK_AR_CNT_DIR_BIT)},
      // AR_DMA_CNT_L triggers DMA

      // For AUDIO_DMA_START_HI, only bits 0x03ff can be set on GCN and 0x1fff on Wii
      // For AUDIO_DMA_START_LO, only bits 0xffe0 can be set
      // AUDIO_DMA_START_HI requires a complex write handler
      {AUDIO_DMA_START_LO, mmio_low_part(&dspi->audio_dma.source_address), WMASK_LO_ALIGN_32BIT},
  };
  size_t n;
  u32 i;

  for (n = 0; n < sizeof(directly_mapped_vars) / sizeof(directly_mapped_vars[0]); n++)
  {
    const dspi_direct_mmio_t* const var = &directly_mapped_vars[n];
    mmio_register16(mmio, base | var->addr, mmio_direct_read16(var->ptr, 0xFFFFFFFF),
                    var->wmask != WMASK_NONE ? mmio_direct_write16(var->ptr, var->wmask) :
                                               mmio_invalid_write16());
  }

  // DSP mail MMIOs call DSP emulator functions to get results or write data.
  mmio_register16(mmio, base | DSP_MAIL_TO_DSP_HI, mmio_complex_read16(dspi_mail_to_dsp_hi_read, 0),
                  mmio_complex_write16(dspi_mail_to_dsp_hi_write, 0));
  mmio_register16(mmio, base | DSP_MAIL_TO_DSP_LO, mmio_complex_read16(dspi_mail_to_dsp_lo_read, 0),
                  mmio_complex_write16(dspi_mail_to_dsp_lo_write, 0));
  mmio_register16(mmio, base | DSP_MAIL_FROM_DSP_HI,
                  mmio_complex_read16(dspi_mail_from_dsp_hi_read, 0), mmio_invalid_write16());
  mmio_register16(mmio, base | DSP_MAIL_FROM_DSP_LO,
                  mmio_complex_read16(dspi_mail_from_dsp_lo_read, 0), mmio_invalid_write16());

  mmio_register16(mmio, base | DSP_CONTROL, mmio_complex_read16(dspi_control_read, 0),
                  mmio_complex_write16(dspi_control_write, 0));

  // ARAM MMIO controlling the DMA start.
  mmio_register16(mmio, base | AR_DMA_CNT_L,
                  mmio_direct_read16(mmio_low_part(&dspi->aram_dma.cnt), 0xFFFFFFFF),
                  mmio_complex_write16(dspi_aram_dma_cnt_lo_write, 0));

  mmio_register16(mmio, base | AUDIO_DMA_START_HI,
                  mmio_direct_read16(mmio_high_part(&dspi->audio_dma.source_address), 0xFFFFFFFF),
                  mmio_complex_write16(dspi_audio_dma_start_hi_write, 0));

  // Audio DMA MMIO controlling the DMA start.
  mmio_register16(mmio, base | AUDIO_DMA_CONTROL_LEN,
                  mmio_direct_read16(&dspi->audio_dma.control, 0xFFFFFFFF),
                  mmio_complex_write16(dspi_audio_dma_control_write, 0));

  // Audio DMA blocks remaining is invalid to write to, and requires logic on
  // the read side.
  mmio_register16(mmio, base | AUDIO_DMA_BLOCKS_LEFT,
                  mmio_complex_read16(dspi_audio_dma_blocks_left_read, 0), mmio_invalid_write16());

  // 32 bit reads/writes are a combination of two 16 bit accesses.
  for (i = 0; i < 0x1000; i += 4)
  {
    mmio_register32(mmio, base | i, mmio_read_to_smaller32(mmio, base | i, base | (i + 2)),
                    mmio_write_to_smaller32(mmio, base | i, base | (i + 2)));
  }
}

void dspi_generate_interrupt_from_emu(dsp_interface_t* dspi, int type, int cycles_into_future)
{
  ct_schedule_event(&dspi->system->GetCoreTiming(), cycles_into_future,
                    dspi->event_type_generate_dsp_interrupt, type, CT_FROM_ANY);
}

void dspi_update_dsp_slice(dsp_interface_t* dspi, int cycles)
{
  if (dspi->is_lle)
  {
    // use up the rest of the slice(if any)
    dsp_emu_update(dspi->dsp_emulator, dspi->dsp_slice);
    dspi->dsp_slice %= 6;
    // note the new budget
    dspi->dsp_slice += cycles;
  }
  else
  {
    dsp_emu_update(dspi->dsp_emulator, cycles);
  }
}

void dspi_update_audio_dma(dsp_interface_t* dspi)
{
  static const s16 zero_samples[8 * 2] = {0};
  dspi_audio_dma_t* const dma = &dspi->audio_dma;
  if (dma->control & DSPI_AUDIO_DMA_ENABLE)
  {
    // Read audio at g_audioDMA.current_source_address in RAM and push onto an
    // external audio fifo in the emulator, to be mixed with the disc
    // streaming output.
    const void* const address =
        mem_get_pointer_for_range(&dspi->system->GetMemory(), dma->current_source_address, 32);
    // a block that is not in emulated memory plays as silence
    field_audio_push_dma(address ? (const s16*)address : zero_samples, 8);

    if (dma->remaining_blocks_count != 0)
    {
      dma->remaining_blocks_count--;
      dma->current_source_address += 32;
    }

    if (dma->remaining_blocks_count == 0)
    {
      dma->current_source_address = dma->source_address;
      dma->remaining_blocks_count = dma->control & DSPI_AUDIO_DMA_BLOCKS;

      dspi_generate_interrupt(dspi, INT_AID);
    }
  }
  else
  {
    field_audio_push_dma(zero_samples, 8);
  }
}

static u32 dspi_aram_dma_count(const dsp_interface_t* dspi)
{
  return dspi->aram_dma.cnt & DSPI_ARAM_CNT_COUNT;
}

/* The count, @bytes less; the direction kept */
static void dspi_aram_dma_counted(dsp_interface_t* dspi, u32 bytes)
{
  dspi->aram_dma.cnt = (dspi->aram_dma.cnt & DSPI_ARAM_CNT_DIR) |
                       ((dspi->aram_dma.cnt - bytes) & DSPI_ARAM_CNT_COUNT);
}

/* The whole transfer in one copy, where both sides are in one piece; false when they are not */
static bool dspi_aram_dma_copy(dsp_interface_t* dspi, memory_manager_t* memory)
{
  dspi_aram_dma_t* const dma = &dspi->aram_dma;
  const dspi_aram_t* const aram = &dspi->aram;
  const bool to_mram = (dma->cnt & DSPI_ARAM_CNT_DIR) != 0;
  const u32 bytes = dspi_aram_dma_count(dspi);
  const u32 offset = dma->ar_addr & aram->mask;
  size_t available = 0;
  u8* mram;

  if (!bytes || offset >= aram->size || bytes > aram->size - offset)
    return false;
  /* memory map 4 also writes the first 4MB to the next */
  if (!to_mram && (dspi->aram_info & 0xf) == 4 && dma->ar_addr < 0x400000)
    return false;

  mram = mem_get_pointer_and_size(memory, dma->mm_addr, &available);
  if (!mram || available < bytes)
    return false;

  if (to_mram)
    memcpy(mram, aram->ptr + offset, bytes);
  else
    memcpy(aram->ptr + offset, mram, bytes);

  dma->mm_addr += bytes;
  dma->ar_addr += bytes;
  dspi_aram_dma_counted(dspi, bytes);
  return true;
}

static void dspi_do_aram_dma(dsp_interface_t* dspi)
{
  Core::System& system = *dspi->system;
  memory_manager_t& memory = system.GetMemory();
  dspi_aram_dma_t* const dma = &dspi->aram_dma;
  const dspi_aram_t* const aram = &dspi->aram;
  // ARAM DMA transfer rate has been measured on real hw
  const int ticks_to_transfer = (dspi_aram_dma_count(dspi) / 32) * 246;

  dspi->dsp_control |= DSPI_CR_DMA_STATE;

  ct_schedule_event(&system.GetCoreTiming(), ticks_to_transfer, dspi->event_type_complete_aram, 0,
                    CT_FROM_CPU);

  // Real hardware DMAs in 32byte chunks, but we can get by with 8byte chunks
  if (dma->cnt & DSPI_ARAM_CNT_DIR)
  {
    // ARAM -> MRAM
    DEBUG_LOG(DSPINTERFACE, "DMA %08x bytes from ARAM %08x to MRAM %08x PC: %08x",
              dspi_aram_dma_count(dspi), dma->ar_addr, dma->mm_addr, system.GetPPCState().pc);

    // Outgoing data from ARAM is mirrored every 64MB (verified on real HW)
    dma->ar_addr &= 0x3ffffff;
    dma->mm_addr &= 0x3ffffff;

    if (dma->ar_addr < aram->size)
    {
      if (dspi_aram_dma_copy(dspi, &memory))
        return;

      while (dspi_aram_dma_count(dspi))
      {
        /* the ARAM info's memory maps 3 and 4 read the same */
        mem_write_u64_swap(&memory, *(u64*)&aram->ptr[dma->ar_addr & aram->mask], dma->mm_addr);

        dma->mm_addr += 8;
        dma->ar_addr += 8;
        dspi_aram_dma_counted(dspi, 8);
      }
    }
    else if (!aram->wii_mode)
    {
      u8* mm_ptr = mem_get_pointer_for_range(&memory, dma->mm_addr, dspi_aram_dma_count(dspi));
      if (mm_ptr != NULL)
      {
        hsp_t* const hsp = &system.GetHSP();
        while (dspi_aram_dma_count(dspi))
        {
          hsp_read(hsp, dma->ar_addr, mm_ptr);

          dma->mm_addr += HSP_TRANSFER_SIZE;
          dma->ar_addr += HSP_TRANSFER_SIZE;
          dspi_aram_dma_counted(dspi, HSP_TRANSFER_SIZE);
          mm_ptr += HSP_TRANSFER_SIZE;
        }
      }
    }
  }
  else
  {
    // MRAM -> ARAM
    DEBUG_LOG(DSPINTERFACE, "DMA %08x bytes from MRAM %08x to ARAM %08x PC: %08x",
              dspi_aram_dma_count(dspi), dma->mm_addr, dma->ar_addr, system.GetPPCState().pc);

    // Incoming data into ARAM is mirrored every 64MB (verified on real HW)
    dma->ar_addr &= 0x3ffffff;
    dma->mm_addr &= 0x3ffffff;

    if (dma->ar_addr < aram->size)
    {
      if (dspi_aram_dma_copy(dspi, &memory))
        return;

      while (dspi_aram_dma_count(dspi))
      {
        /* memory map 4 also writes the first 4MB to the next */
        if ((dspi->aram_info & 0xf) == 4 && dma->ar_addr < 0x400000)
        {
          *(u64*)&aram->ptr[(dma->ar_addr + 0x400000) & aram->mask] =
              common_swap64(mem_read_u64(&memory, dma->mm_addr));
        }
        *(u64*)&aram->ptr[dma->ar_addr & aram->mask] =
            common_swap64(mem_read_u64(&memory, dma->mm_addr));

        dma->mm_addr += 8;
        dma->ar_addr += 8;
        dspi_aram_dma_counted(dspi, 8);
      }
    }
    else if (!aram->wii_mode)
    {
      u8* mm_ptr = mem_get_pointer_for_range(&memory, dma->mm_addr, dspi_aram_dma_count(dspi));
      if (mm_ptr != NULL)
      {
        hsp_t* const hsp = &system.GetHSP();
        while (dspi_aram_dma_count(dspi))
        {
          hsp_write(hsp, dma->ar_addr, mm_ptr);

          dma->mm_addr += HSP_TRANSFER_SIZE;
          dma->ar_addr += HSP_TRANSFER_SIZE;
          dspi_aram_dma_counted(dspi, HSP_TRANSFER_SIZE);
          mm_ptr += HSP_TRANSFER_SIZE;
        }
      }
    }
  }
}

u8 dspi_read_aram(const dsp_interface_t* dspi, u32 address)
{
  if (dspi->aram.wii_mode && !(address & 0x10000000))
  {
    const memory_manager_t& memory = dspi->system->GetMemory();
    return mem_read_u8(&memory, address & memory.ram_mask);
  }
  return dspi->aram.ptr[address & dspi->aram.mask];
}

void dspi_write_aram(dsp_interface_t* dspi, u8 value, u32 address)
{
  // TODO: verify this on Wii
  dspi->aram.ptr[address & dspi->aram.mask] = value;
}
