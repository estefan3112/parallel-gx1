/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI.h"

#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "DiscIO/Enums.h"

/* Where the devices are that there is one of */
#define IPL_CHANNEL 0
#define IPL_DEVICE 1

/* A slot's channel, and its device there */
static const u8 slot_channels[EXI_SLOT_COUNT] = { 0, 1, 0, 2 };
static const u8 slot_devices[EXI_SLOT_COUNT]  = { 0, 0, 2, 0 };

void exi_construct(exi_t *exi, core_system_t *system)
{
   memset(exi, 0, sizeof(*exi));
   exi->system = system;
}

void exi_destroy(exi_t *exi)
{
   int i;
   for (i = 0; i < EXI_MAX_CHANNELS; i++)
      exi_channel_shutdown(&exi->channels[i]);
}

/* The header a new raw card has: made from its file's name and nothing of this session, so that a
 * card no game wrote to, which has no file, is the same one in every session, as a state needs */
static void exi_raw_card_header(memcard_header_data_t *header_data, exi_slot_t slot,
      u16 size_mbits, bool shift_jis)
{
   static const CardFlashId no_flash_id;
   char *const path       = main_memcard_path(slot, g_core_config.region, 0);
   const char *const name = path_basename(path);
   const u32 crc          = common_crc32_compute((const u8*)name, strlen(name));
   free(path);
   /* as a format time, in ticks of the time base, it is within some fifty years of 2000 */
   memcard_header_data_init(header_data, no_flash_id, size_mbits, shift_jis, 0, 0,
         (u64)crc << 24);
}

static void exi_change_device_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   exi_t *const exi             = core_system_exi(system);
   const u8 channel             = (u8)(userdata >> 32);
   const exi_device_type_t type = (exi_device_type_t)(u8)(userdata >> 16);
   (void)cycles_late;
   exi_channel_add_device(&exi->channels[channel], type, (u8)userdata);
}

static void exi_update_interrupts_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   (void)userdata;
   (void)cycles_late;
   exi_update_interrupts(core_system_exi(system));
}

static void exi_init_channels(exi_t *exi, const sram_t *sram)
{
   const int size_override = config_get_int(&MAIN_MEMORY_CARD_SIZE);
   const bool shift_jis    =
      disc_region_to_gamecube(g_core_config.region) == DISC_REGION_NTSC_J;
   const u64 format_time   = exi_ipl_emulated_time(exi->system, EXI_IPL_GC_EPOCH);
   u16 size_mbits          = MEMCARD_MBITS_2043;
   u32 i;

   if (size_override >= 0 && size_override <= 4)
      size_mbits = (u16)(MEMCARD_MBITS_59 << size_override);

   for (i = 0; i < EXI_MAX_CHANNELS; i++)
   {
      memcard_header_data_t header_data;
      if (i < EXI_SLOT_MEMCARD_COUNT
            && config_get_int(&MAIN_EXI_DEVICE[i]) == EXI_DEVICE_MEMORY_CARD)
         exi_raw_card_header(&header_data, (exi_slot_t)i, size_mbits, shift_jis);
      else
         memcard_header_data_init(&header_data, sram->settings_ex.flash_id[EXI_SLOT_A],
               size_mbits, shift_jis, sram->settings.rtc_bias, sram->settings.language,
               format_time + i);
      exi_channel_init(&exi->channels[i], exi->system, i, &header_data);
   }
}

static void exi_add_slot_device(exi_t *exi, exi_slot_t slot, exi_device_type_t type)
{
   exi_channel_add_device(&exi->channels[slot_channels[slot]], type, slot_devices[slot]);
}

void exi_init(exi_t *exi, const sram_t *override_sram)
{
   core_timing_t *const timing = core_system_timing(exi->system);
   sram_t *const sram          = core_system_sram(exi->system);

   exi->using_overridden_sram = override_sram != NULL;
   if (override_sram)
      *sram = *override_sram;
   else
      sram_init(sram, common_file_user_path(F_GCSRAM_IDX));

   exi_memory_card_register_events(timing);
   exi_init_channels(exi, sram);

   exi_add_slot_device(exi, EXI_SLOT_A,
         (exi_device_type_t)config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_A]));
   exi_add_slot_device(exi, EXI_SLOT_B,
         (exi_device_type_t)config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_B]));
   exi_channel_add_device(&exi->channels[IPL_CHANNEL], EXI_DEVICE_MASK_ROM, IPL_DEVICE);
   /* A Triforce has its baseboard there */
   exi_add_slot_device(exi, EXI_SLOT_SP1, core_system_is_triforce() ? EXI_DEVICE_BASEBOARD
         : (exi_device_type_t)config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_SP1]));
   exi_add_slot_device(exi, EXI_SLOT_SP2,
         (exi_device_type_t)config_get_int(&MAIN_EXI_DEVICE[EXI_SLOT_SP2]));

   exi->event_type_change_device     =
      ct_register_event(timing, "ChangeEXIDevice", exi_change_device_callback);
   exi->event_type_update_interrupts =
      ct_register_event(timing, "EXIUpdateInterrupts", exi_update_interrupts_callback);
}

void exi_shutdown(exi_t *exi)
{
   exi_destroy(exi);
   exi_memory_card_forget_events();

   if (!exi->using_overridden_sram)
      filestream_write_file(common_file_user_path(F_GCSRAM_IDX), core_system_sram(exi->system),
            sizeof(sram_t));
}

void exi_do_state(exi_t *exi, struct pointer_wrap *p)
{
   int i;
   for (i = 0; i < EXI_MAX_CHANNELS; i++)
      exi_channel_do_state(&exi->channels[i], p);
}

void exi_register_mmio(exi_t *exi, struct mmio_mapping *mmio, u32 base)
{
   u32 i;
   /* Each channel has five 32-bit registers, which begin at a base of their own: that is not
    * aligned on a page boundary, and "base | FOO" is not valid with it */
   for (i = 0; i < EXI_MAX_CHANNELS; i++)
      exi_channel_register_mmio(&exi->channels[i], mmio, base + 5 * 4 * i);
}

void exi_change_device(exi_t *exi, u8 channel, u8 device_num, exi_device_type_t type,
      ct_from_t from)
{
   core_timing_t *const timing = core_system_timing(exi->system);
   const u64 userdata          = ((u64)channel << 32) | device_num;
   /* The hardware sees no device for 1 second */
   ct_schedule_event(timing, 0, exi->event_type_change_device,
         userdata | ((u64)EXI_DEVICE_NONE << 16), from);
   ct_schedule_event(timing, st_ticks_per_second(core_system_timers(exi->system)),
         exi->event_type_change_device, userdata | ((u64)type << 16), from);
}

exi_device_t *exi_slot_device(const exi_t *exi, exi_slot_t slot)
{
   return exi->channels[slot_channels[slot]].devices[slot_devices[slot]];
}

void exi_send_transfer_complete(exi_t *exi, exi_slot_t slot)
{
   exi_channel_send_transfer_complete(&exi->channels[slot_channels[slot]]);
}

void exi_update_interrupts(exi_t *exi)
{
   bool cause_interrupt = false;
   int i;

   /* The devices' are mapped a bit strangely: channel 0's device 0 is on channel 0 and channel 1's
    * on 1, but channel 0's device 2 is on channel 2 */
   exi_channel_set_interrupt(&exi->channels[2],
         exi_device_is_interrupt_set(exi->channels[0].devices[2]));

   for (i = 0; i < EXI_MAX_CHANNELS; i++)
      cause_interrupt |= exi_channel_is_causing_interrupt(&exi->channels[i]);

   pi_set_interrupt(core_system_processor_interface(exi->system), PI_INT_CAUSE_EXI,
         cause_interrupt);
}

void exi_schedule_update_interrupts(exi_t *exi, ct_from_t from, int cycles_late)
{
   ct_schedule_event(core_system_timing(exi->system), cycles_late,
         exi->event_type_update_interrupts, 0, from);
}
