// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

#include "DiscIO/Enums.h"

namespace ExpansionInterface
{
u8 SlotToEXIChannel(exi_slot_t slot)
{
  switch (slot)
  {
  case EXI_SLOT_A:
    return 0;
  case EXI_SLOT_B:
    return 1;
  case EXI_SLOT_SP1:
    return 0;
  case EXI_SLOT_SP2:
    return 2;
  default:
    PanicAlert("Unhandled slot %u", static_cast<unsigned>(slot));
    return 0;
  }
}

u8 SlotToEXIDevice(exi_slot_t slot)
{
  switch (slot)
  {
  case EXI_SLOT_A:
    return 0;
  case EXI_SLOT_B:
    return 0;
  case EXI_SLOT_SP1:
    return 2;
  case EXI_SLOT_SP2:
    return 0;
  default:
    PanicAlert("Unhandled slot %u", static_cast<unsigned>(slot));
    return 0;
  }
}

}  // namespace ExpansionInterface

using ExpansionInterface::CEXIChannel;
using ExpansionInterface::CEXIMemoryCard;
using ExpansionInterface::IEXIDevice;
using ExpansionInterface::MAX_EXI_CHANNELS;
using ExpansionInterface::SlotToEXIChannel;
using ExpansionInterface::SlotToEXIDevice;

void exi_construct(exi_t* exi, Core::System* system)
{
  u32 i;
  exi->system = system;
  exi->event_type_change_device = NULL;
  exi->event_type_update_interrupts = NULL;
  for (i = 0; i < MAX_EXI_CHANNELS; i++)
    exi->channels[i] = NULL;
  exi->using_overridden_sram = false;
}

void exi_destroy(exi_t* exi)
{
  u32 i;
  for (i = 0; i < MAX_EXI_CHANNELS; i++)
    delete exi->channels[i];
}

static void exi_add_memory_card(exi_t* exi, exi_slot_t slot)
{
  const exi_device_type_t memorycard_device =
      static_cast<exi_device_type_t>(config_get_int(&MAIN_EXI_DEVICE[slot]));

  exi->channels[SlotToEXIChannel(slot)]->AddDevice(memorycard_device, SlotToEXIDevice(slot));
}

/* The header a new raw card has: made from its file's name and nothing of this session, so that a
 * card no game wrote to, which has no file, is the same one in every session, as a state needs */
static void exi_raw_card_header(Memcard::HeaderData* header_data, exi_slot_t slot, u16 size_mbits,
                                bool shift_jis)
{
  static const CardFlashId no_flash_id = {};
  char* const path = main_memcard_path(slot, g_core_config.region, 0);
  const char* const name = path_basename(path);
  const u32 crc = common_crc32_compute((const u8*)name, strlen(name));
  free(path);
  /* as a format time, in ticks of the time base, it is within some fifty years of 2000 */
  Memcard::InitializeHeaderData(header_data, no_flash_id, size_mbits, shift_jis, 0, 0,
                                (u64)crc << 24);
}

static void exi_change_device_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  const u8 channel = (u8)(userdata >> 32);
  const u8 type = (u8)(userdata >> 16);
  const u8 num = (u8)userdata;

  system.GetExpansionInterface().channels[channel]->AddDevice((exi_device_type_t)type, num);
}

static void exi_update_interrupts_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  exi_update_interrupts(&system.GetExpansionInterface());
}

void exi_init(exi_t* exi, const sram_t* override_sram)
{
  Core::System& system = *exi->system;
  sram_t& sram = system.GetSRAM();
  core_timing_t& core_timing = system.GetCoreTiming();
  exi_device_type_t sp1_device;

  if (override_sram)
  {
    sram = *override_sram;
    exi->using_overridden_sram = true;
  }
  else
  {
    sram_init(&sram, common_file_user_path(F_GCSRAM_IDX));
    exi->using_overridden_sram = false;
  }

  CEXIMemoryCard::Init(core_timing);

  {
    u16 size_mbits = Memcard::MBIT_SIZE_MEMORY_CARD_2043;
    const int size_override = config_get_int(&MAIN_MEMORY_CARD_SIZE);
    const bool shift_jis = disc_region_to_gamecube(g_core_config.region) == DISC_REGION_NTSC_J;
    const CardFlashId& flash_id = sram.settings_ex.flash_id[Memcard::SLOT_A];
    const u32 rtc_bias = sram.settings.rtc_bias;
    const u32 sram_language = (u32)sram.settings.language;
    const u64 format_time = ExpansionInterface::CEXIIPL::GetEmulatedTime(
        *exi->system, ExpansionInterface::CEXIIPL::GC_EPOCH);
    u32 i;

    if (size_override >= 0 && size_override <= 4)
      size_mbits = Memcard::MBIT_SIZE_MEMORY_CARD_59 << size_override;

    for (i = 0; i < MAX_EXI_CHANNELS; i++)
    {
      Memcard::HeaderData header_data;
      if (i < EXI_SLOT_MEMCARD_COUNT &&
          config_get_int(&MAIN_EXI_DEVICE[i]) == EXI_DEVICE_MEMORY_CARD)
      {
        exi_raw_card_header(&header_data, static_cast<exi_slot_t>(i), size_mbits, shift_jis);
      }
      else
      {
        Memcard::InitializeHeaderData(&header_data, flash_id, size_mbits, shift_jis, rtc_bias,
                                      sram_language, format_time + i);
      }
      exi->channels[i] = new CEXIChannel(system, i, header_data);
    }
  }

  exi_add_memory_card(exi, EXI_SLOT_A);
  exi_add_memory_card(exi, EXI_SLOT_B);

  exi->channels[0]->AddDevice(EXI_DEVICE_MASK_ROM, 1);

  // Automatically connect the Triforce Baseboard in Triforce mode
  sp1_device = static_cast<exi_device_type_t>(config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_SP1]));
  if (system.IsTriforce())
    sp1_device = EXI_DEVICE_BASEBOARD;

  exi->channels[SlotToEXIChannel(EXI_SLOT_SP1)]->AddDevice(sp1_device,
                                                           SlotToEXIDevice(EXI_SLOT_SP1));
  exi->channels[SlotToEXIChannel(EXI_SLOT_SP2)]->AddDevice(
      static_cast<exi_device_type_t>(config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_SP2])),
      SlotToEXIDevice(EXI_SLOT_SP2));

  exi->event_type_change_device =
      ct_register_event(&core_timing, "ChangeEXIDevice", exi_change_device_callback);
  exi->event_type_update_interrupts =
      ct_register_event(&core_timing, "EXIUpdateInterrupts", exi_update_interrupts_callback);
}

void exi_shutdown(exi_t* exi)
{
  u32 i;
  for (i = 0; i < MAX_EXI_CHANNELS; i++)
  {
    delete exi->channels[i];
    exi->channels[i] = NULL;
  }

  CEXIMemoryCard::Shutdown();

  if (!exi->using_overridden_sram)
  {
    filestream_write_file(common_file_user_path(F_GCSRAM_IDX), &exi->system->GetSRAM(),
                          sizeof(sram_t));
  }
}

void exi_do_state(exi_t* exi, pointer_wrap_t* p)
{
  u32 i;
  for (i = 0; i < MAX_EXI_CHANNELS; i++)
    exi->channels[i]->DoState(p);
}

void exi_register_mmio(exi_t* exi, mmio_mapping_t* mmio, u32 base)
{
  u32 i;
  for (i = 0; i < MAX_EXI_CHANNELS; ++i)
  {
    DEBUG_ASSERT(exi->channels[i] != NULL);
    // Each channel has 5 32 bit registers assigned to it. We offset the
    // base that we give to each channel for registration.
    //
    // Be careful: this means the base is no longer aligned on a page
    // boundary and using "base | FOO" is not valid!
    exi->channels[i]->RegisterMMIO(mmio, base + 5 * 4 * i);
  }
}

void exi_change_device(exi_t* exi, u8 channel, u8 device_num, exi_device_type_t device_type,
                       ct_from_t from_thread)
{
  // Let the hardware see no device for 1 second
  core_timing_t& core_timing = exi->system->GetCoreTiming();
  ct_schedule_event(&core_timing, 0, exi->event_type_change_device,
                    ((u64)channel << 32) | ((u64)EXI_DEVICE_NONE << 16) | device_num, from_thread);
  ct_schedule_event(&core_timing, st_ticks_per_second(&exi->system->GetSystemTimers()),
                    exi->event_type_change_device,
                    ((u64)channel << 32) | ((u64)device_type << 16) | device_num, from_thread);
}

IEXIDevice* exi_device(const exi_t* exi, exi_slot_t slot)
{
  return exi->channels[SlotToEXIChannel(slot)]->GetDevice(1 << SlotToEXIDevice(slot));
}

void exi_update_interrupts(exi_t* exi)
{
  bool cause_int = false;
  u32 i;

  // Interrupts are mapped a bit strangely:
  // Channel 0 Device 0 generates interrupt on channel 0
  // Channel 0 Device 2 generates interrupt on channel 2
  // Channel 1 Device 0 generates interrupt on channel 1
  exi->channels[2]->SetEXIINT(exi->channels[0]->GetDevice(4)->IsInterruptSet());

  for (i = 0; i < MAX_EXI_CHANNELS; i++)
    cause_int |= exi->channels[i]->IsCausingInterrupt();

  pi_set_interrupt(&exi->system->GetProcessorInterface(), PI_INT_CAUSE_EXI, cause_int);
}

void exi_schedule_update_interrupts(exi_t* exi, ct_from_t from, int cycles_late)
{
  ct_schedule_event(&exi->system->GetCoreTiming(), cycles_late, exi->event_type_update_interrupts,
                    0, from);
}
