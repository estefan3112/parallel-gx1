/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/HW/GCMemcard/GCMemcardRaw.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"

#define CARD_LOG(level) level, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__
/* Compiled out of a release build */
#define CARD_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

#define MC_STATUS_BUSY 0x80
#define MC_STATUS_UNLOCKED 0x40
#define MC_STATUS_SLEEP 0x20
#define MC_STATUS_ERASEERROR 0x10
#define MC_STATUS_PROGRAMEERROR 0x08
#define MC_STATUS_READY 0x01

#define MBIT_SIZE (1024 * 1024 / 8)

/* Bytes a second */
#define MC_TRANSFER_RATE_READ (512 * 1024)
#define MC_TRANSFER_RATE_WRITE 98432 /* 96.125 KiB */

/* The exi IDs of Nintendo's cards are their sizes in megabits, 4 to 128. This is what they answer
 * ReadID with; the 16 Mbit "bigben" card, EXI ID 0x510, has 0xc243. */
#define MC_CARD_ID 0xc221

#define MC_PROGRAM_SIZE 128u
#define MC_PAGE_MASK 0x1ffu

typedef enum mc_command
{
   MC_NINTENDO_ID        = 0x00,
   MC_READ_ARRAY         = 0x52,
   MC_ARRAY_TO_BUFFER    = 0x53,
   MC_SET_INTERRUPT      = 0x81,
   MC_WRITE_BUFFER       = 0x82,
   MC_READ_STATUS        = 0x83,
   MC_READ_ID            = 0x85,
   MC_READ_ERROR_BUFFER  = 0x86,
   MC_WAKE_UP            = 0x87,
   MC_SLEEP              = 0x88,
   MC_CLEAR_STATUS       = 0x89,
   MC_SECTOR_ERASE       = 0xf1,
   MC_PAGE_PROGRAM       = 0xf2,
   MC_EXTRA_BYTE_PROGRAM = 0xf3,
   MC_CHIP_ERASE         = 0xf4
} mc_command_t;

typedef struct exi_memory_card
{
   exi_device_t base;
   /* Raw or a GCI folder; made and freed with this */
   memory_card_t *card;
   u32 card_size;
   exi_slot_t slot;

   /* STATE_TO_SAVE */
   int interrupt_switch;
   mc_command_t command;
   int status;
   u32 position;
   u32 address;
   u8 programming_buffer[MC_PROGRAM_SIZE];
   bool interrupt_set;
} exi_memory_card_t;

/* By slot */
static ct_event_type_t *s_et_cmd_done[EXI_SLOT_MEMCARD_COUNT];
static ct_event_type_t *s_et_transfer_complete[EXI_SLOT_MEMCARD_COUNT];

/* The card in the slot an event is for, or NULL when that has something else */
static exi_memory_card_t *event_card(core_system_t *system, u64 userdata)
{
   exi_device_t *const device = exi_slot_device(core_system_exi(system), (exi_slot_t)userdata);
   return device && device->device_class == EXI_CLASS_MEMORY_CARD
      ? (exi_memory_card_t*)device : NULL;
}

/* A command that takes a while is done */
static void cmd_done_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   exi_memory_card_t *const mc = event_card(system, userdata);
   (void)cycles_late;
   if (!mc)
      return;
   mc->status |= MC_STATUS_READY;
   mc->status &= ~MC_STATUS_BUSY;

   mc->interrupt_set = true;
   exi_update_interrupts(core_system_exi(system));
}

static void transfer_complete_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   exi_memory_card_t *const mc = event_card(system, userdata);
   (void)cycles_late;
   if (mc)
      exi_send_transfer_complete(core_system_exi(system), mc->slot);
}

void exi_memory_card_register_events(struct core_timing *timing)
{
   int slot;
   for (slot = 0; slot < EXI_SLOT_MEMCARD_COUNT; slot++)
   {
      char name[CORE_TIMING_NAME_SIZE];
      snprintf(name, sizeof(name), "memcardDone%c", 'A' + slot);
      s_et_cmd_done[slot] = ct_register_event(timing, name, cmd_done_callback);
      snprintf(name, sizeof(name), "memcardTransferComplete%c", 'A' + slot);
      s_et_transfer_complete[slot] = ct_register_event(timing, name, transfer_complete_callback);
   }
}

void exi_memory_card_forget_events(void)
{
   int slot;
   for (slot = 0; slot < EXI_SLOT_MEMCARD_COUNT; slot++)
   {
      s_et_cmd_done[slot]          = NULL;
      s_et_transfer_complete[slot] = NULL;
   }
}

/* What a card that is put in starts with. A loaded state can have brought back a DMA's
 * completion: that is to be expected. */
static void exi_memory_card_reset(exi_memory_card_t *mc)
{
   u8 header[20];

   mc->interrupt_switch = 0;
   mc->interrupt_set    = false;
   mc->command          = MC_NINTENDO_ID;
   mc->status           = MC_STATUS_BUSY | MC_STATUS_UNLOCKED | MC_STATUS_READY;
   mc->position         = 0;
   mc->address          = 0;
   memset(mc->programming_buffer, 0, sizeof(mc->programming_buffer));

   memset(header, 0, sizeof(header));
   memory_card_read(mc->card, 0, sizeof(header), header);
   sram_set_card_flash_id(core_system_sram(mc->base.system), header, mc->slot);
}

static void exi_memory_card_remove_events(exi_memory_card_t *mc)
{
   core_timing_t *const timing = core_system_timing(mc->base.system);
   ct_remove_event(timing, s_et_cmd_done[mc->slot]);
   ct_remove_event(timing, s_et_transfer_complete[mc->slot]);
}

exi_device_t *exi_memory_card_new(core_system_t *system, exi_slot_t slot, bool gci_folder,
      const memcard_header_data_t *header_data)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)calloc(1, sizeof(*mc));
   if (!mc)
      abort();
   mc->base.system       = system;
   mc->base.device_class = EXI_CLASS_MEMORY_CARD;
   mc->slot              = slot;
   mc->card              = gci_folder ? gci_memcard_new(slot, header_data)
                                      : raw_memcard_new(slot, header_data);
   mc->card_size         = mc->card->size_mbits * MBIT_SIZE;
   exi_memory_card_reset(mc);
   return &mc->base;
}

void exi_memory_card_free(exi_device_t *device)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;
   exi_memory_card_remove_events(mc);
   memory_card_free(mc->card);
   free(mc);
}

void exi_memory_card_take_out(exi_device_t *device)
{
   exi_memory_card_remove_events((exi_memory_card_t*)device);
   exi_memory_card_reset((exi_memory_card_t*)device);
}

void exi_memory_card_get_header(exi_device_t *device, memcard_header_data_t *header_data)
{
   memcard_header_data_t data;
   memory_card_read(((exi_memory_card_t*)device)->card, 0, sizeof(data), (u8*)&data);
   /* a card that is not formatted, or as another size, has none to go by */
   if (data.size_mbits.raw == header_data->size_mbits.raw)
      *header_data = data;
}

bool exi_memory_card_take_header(exi_device_t *device, const memcard_header_data_t *header_data)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;
   if (mc->card->is_folder || common_be16_get(header_data->size_mbits) != mc->card->size_mbits)
      return false;
   raw_memcard_take_header(mc->card, header_data);
   exi_memory_card_reset(mc);
   return true;
}

static void exi_memory_card_done_later(exi_memory_card_t *mc)
{
   core_timing_t *const timing = core_system_timing(mc->base.system);
   ct_remove_event(timing, s_et_cmd_done[mc->slot]);
   ct_schedule_event(timing, 5000, s_et_cmd_done[mc->slot], (u64)mc->slot, CT_FROM_CPU);
}

void exi_memory_card_set_cs(exi_device_t *device, u32 cs)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;

   if (cs) /* not selected to selected */
   {
      mc->position = 0;
      return;
   }

   switch (mc->command)
   {
      case MC_SECTOR_ERASE:
         if (mc->position > 2)
         {
            memory_card_clear_block(mc->card, mc->address & (mc->card_size - 1));
            mc->status |= MC_STATUS_BUSY;
            mc->status &= ~MC_STATUS_READY;
            exi_memory_card_done_later(mc);
         }
         break;

      case MC_CHIP_ERASE:
         if (mc->position > 2)
         {
            memory_card_clear_all(mc->card);
            mc->status &= ~MC_STATUS_BUSY;
         }
         break;

      case MC_PAGE_PROGRAM:
         if (mc->position >= 5)
         {
            u32 count = mc->position - 5;
            u32 i     = 0;
            mc->status &= ~MC_STATUS_BUSY;

            /* a run at a time, up to the end of the buffer or of the 512-byte page it wraps in */
            while (count)
            {
               const u32 page_left = MC_PAGE_MASK + 1 - (mc->address & MC_PAGE_MASK);
               u32 run             = MC_PROGRAM_SIZE - i;
               if (run > page_left)
                  run = page_left;
               if (run > count)
                  run = count;
               memory_card_write(mc->card, mc->address, run, &mc->programming_buffer[i]);
               i           = (i + run) & (MC_PROGRAM_SIZE - 1);
               mc->address = (mc->address & ~MC_PAGE_MASK) | ((mc->address + run) & MC_PAGE_MASK);
               count      -= run;
            }

            exi_memory_card_done_later(mc);
         }
         break;

      default:
         break;
   }
}

bool exi_memory_card_is_interrupt_set(exi_device_t *device)
{
   const exi_memory_card_t *const mc = (const exi_memory_card_t*)device;
   return mc->interrupt_switch && mc->interrupt_set;
}

static void exi_memory_card_first_byte(exi_memory_card_t *mc, u8 command)
{
   mc->command = (mc_command_t)command;

   switch (mc->command)
   {
      case MC_CLEAR_STATUS:
         mc->status &= ~(MC_STATUS_PROGRAMEERROR | MC_STATUS_ERASEERROR);
         mc->status |= MC_STATUS_READY;
         mc->interrupt_set = false;
         break;
      case MC_NINTENDO_ID:
      case MC_READ_ARRAY:
      case MC_ARRAY_TO_BUFFER:
      case MC_SET_INTERRUPT:
      case MC_WRITE_BUFFER:
      case MC_READ_STATUS:
      case MC_READ_ID:
      case MC_READ_ERROR_BUFFER:
      case MC_WAKE_UP:
      case MC_SLEEP:
      case MC_SECTOR_ERASE:
      case MC_PAGE_PROGRAM:
      case MC_EXTRA_BYTE_PROGRAM:
      case MC_CHIP_ERASE:
         break;
      default:
         common_log(CARD_LOG(COMMON_LOG_LWARNING), "EXI MEMCARD: command %02x at position 0",
               (unsigned)command);
         break;
   }
}

/* The bytes of the address, from the command's second on */
static void exi_memory_card_address_byte(exi_memory_card_t *mc, u8 byte)
{
   switch (mc->position)
   {
      case 1:
         mc->address = (u32)byte << 17;
         break;
      case 2:
         mc->address |= (u32)byte << 9;
         break;
      case 3:
         mc->address |= (byte & 3u) << 7;
         break;
      case 4:
         mc->address |= byte & 0x7fu;
         break;
      default:
         break;
   }
}

void exi_memory_card_transfer_byte(exi_device_t *device, u8 *byte)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;

   if (CARD_HAS_DEBUG)
      common_log(CARD_LOG(COMMON_LOG_LDEBUG), "EXI MEMCARD: > %02x", (unsigned)*byte);

   if (mc->position == 0)
   {
      exi_memory_card_first_byte(mc, *byte);
      *byte = 0xff; /* would be tristate, but we don't care */
   }
   else
   {
      switch (mc->command)
      {
         case MC_NINTENDO_ID:
            /* Nintendo's cards: 00 | 80 00 00 00 10 00 00 00
             * "bigben" card:    00 | ff 00 00 05 10 00 00 00 00 00 00 00 00 00 00
             * we do it the Nintendo way. */
            if (mc->position == 1)
               *byte = 0x80; /* dummy cycle */
            else
               *byte = (u8)(mc->card->size_mbits >> (24 - ((mc->position - 2) & 3) * 8));
            break;

         case MC_READ_ARRAY:
            exi_memory_card_address_byte(mc, *byte);
            if (mc->position == 1)
               *byte = 0xff;
            else /* not specified for 1..8, anyway */
            {
               memory_card_read(mc->card, mc->address & (mc->card_size - 1), 1, byte);
               /* after 9 bytes the address goes up, but only in its page, where it wraps */
               if (mc->position >= 9)
                  mc->address = (mc->address & ~MC_PAGE_MASK) | ((mc->address + 1) & MC_PAGE_MASK);
            }
            break;

         case MC_READ_STATUS: /* (unspecified for byte 1) */
            *byte = (u8)mc->status;
            break;

         case MC_READ_ID:
            if (mc->position == 1 || !(mc->position & 1)) /* (the first is unspecified) */
               *byte = MC_CARD_ID >> 8;
            else
               *byte = MC_CARD_ID & 0xff;
            break;

         case MC_SECTOR_ERASE:
            if (mc->position <= 2)
               exi_memory_card_address_byte(mc, *byte);
            *byte = 0xff;
            break;

         case MC_SET_INTERRUPT:
            if (mc->position == 1)
               mc->interrupt_switch = *byte;
            *byte = 0xff;
            break;

         case MC_CHIP_ERASE:
            *byte = 0xff;
            break;

         case MC_PAGE_PROGRAM:
            if (mc->position >= 5)
               mc->programming_buffer[(mc->position - 5) & (MC_PROGRAM_SIZE - 1)] = *byte;
            else
               exi_memory_card_address_byte(mc, *byte);
            *byte = 0xff;
            break;

         default:
            common_log(CARD_LOG(COMMON_LOG_LWARNING), "EXI MEMCARD: unknown command byte %02x",
                  (unsigned)*byte);
            *byte = 0xff;
            break;
      }
   }
   mc->position++;

   if (CARD_HAS_DEBUG)
      common_log(CARD_LOG(COMMON_LOG_LDEBUG), "EXI MEMCARD: < %02x", (unsigned)*byte);
}

void exi_memory_card_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;
   /* What is on the card is kept out of states (only movie sync stored it); a loaded one that has
    * it still decides, to stay aligned with it */
   bool store_contents = false;
   pointer_wrap_do_bool(p, &store_contents);

   if (store_contents)
   {
      exi_slot_t slot = mc->slot;
      POINTER_WRAP_DO(p, mc->interrupt_switch);
      pointer_wrap_do_bool(p, &mc->interrupt_set);
      POINTER_WRAP_DO(p, mc->command);
      POINTER_WRAP_DO(p, mc->status);
      POINTER_WRAP_DO(p, mc->position);
      POINTER_WRAP_DO(p, mc->programming_buffer);
      POINTER_WRAP_DO(p, mc->address);
      memory_card_do_state(mc->card, p);
      POINTER_WRAP_DO(p, slot);
   }
}

/* The transfer is complete once the bytes could have been moved */
static void exi_memory_card_complete_later(exi_memory_card_t *mc, u32 size, u32 rate)
{
   core_system_t *const system = mc->base.system;
   ct_schedule_event(core_system_timing(system),
         size * (st_ticks_per_second(core_system_timers(system)) / rate),
         s_et_transfer_complete[mc->slot], (u64)mc->slot, CT_FROM_CPU);
}

void exi_memory_card_dma_read(exi_device_t *device, u32 address, u32 size)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;
   /* a buffer that is not in emulated memory is not read into; the transfer still completes */
   u8 *const dest = mem_get_pointer_for_range(core_system_memory(device->system), address, size);
   if (dest)
      memory_card_read(mc->card, mc->address, size, dest);
   else
      common_log(CARD_LOG(COMMON_LOG_LERROR),
            "Memory card DMA read into %#010x, not in emulated memory", address);

   if ((mc->address + size) % MEMCARD_BLOCK_SIZE == 0)
      common_log(CARD_LOG(COMMON_LOG_LINFO), "reading from block: %x",
            mc->address / MEMCARD_BLOCK_SIZE);

   exi_memory_card_complete_later(mc, size, MC_TRANSFER_RATE_READ);
}

void exi_memory_card_dma_write(exi_device_t *device, u32 address, u32 size)
{
   exi_memory_card_t *const mc = (exi_memory_card_t*)device;
   /* a buffer that is not in emulated memory is not written from; the transfer still completes */
   const u8 *const src =
      mem_get_pointer_for_range(core_system_memory(device->system), address, size);
   if (src)
      memory_card_write(mc->card, mc->address, size, src);
   else
      common_log(CARD_LOG(COMMON_LOG_LERROR),
            "Memory card DMA write from %#010x, not in emulated memory", address);

   if ((mc->address + size) % MEMCARD_BLOCK_SIZE == 0)
      common_log(CARD_LOG(COMMON_LOG_LINFO), "writing to block: %x",
            mc->address / MEMCARD_BLOCK_SIZE);

   exi_memory_card_complete_later(mc, size, MC_TRANSFER_RATE_WRITE);
}
