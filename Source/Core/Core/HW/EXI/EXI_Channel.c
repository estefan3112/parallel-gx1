/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_Channel.h"

#include <stdint.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/MMIO.h"

/* The registers' offsets */
#define EXI_STATUS 0x00
#define EXI_DMA_ADDRESS 0x04
#define EXI_DMA_LENGTH 0x08
#define EXI_DMA_CONTROL 0x0c
#define EXI_IMM_DATA 0x10

/* The status, "Channel Parameter Register". EXT* are channels 0 and 1's only, ROMDIS and the two
 * higher chip selects 0's only. An interrupt's bit is cleared by a write of 1. */
#define STATUS_EXIINTMASK 0x0001u
#define STATUS_EXIINT 0x0002u
#define STATUS_TCINTMASK 0x0004u
#define STATUS_TCINT 0x0008u
#define STATUS_CLK 0x0070u
#define STATUS_CHIP_SELECT 0x0380u
#define STATUS_CHIP_SELECT_SHIFT 7
#define STATUS_EXTINTMASK 0x0400u
#define STATUS_EXTINT 0x0800u
#define STATUS_EXT 0x1000u    /* an external device is present */
#define STATUS_ROMDIS 0x2000u

#define STATUS_SELECTED(status) (((status) & STATUS_CHIP_SELECT) >> STATUS_CHIP_SELECT_SHIFT)

/* The control */
#define CONTROL_TSTART 0x01u
#define CONTROL_DMA 0x02u
#define CONTROL_RW(control) (((control) >> 2) & 3)
#define CONTROL_SIZE(control) ((((control) >> 4) & 3) + 1)

enum
{
   EXI_READ,
   EXI_WRITE,
   EXI_READWRITE
};

void exi_channel_init(exi_channel_t *channel, core_system_t *system, u32 id,
      const memcard_header_data_t *header_data)
{
   int i;

   channel->system              = system;
   channel->id                  = id;
   channel->status              = 0;
   channel->dma_memory_address  = 0;
   channel->dma_length          = 0;
   channel->control             = 0;
   channel->imm_data            = 0;
   channel->memcard_header_data = *header_data;

   if (id == 0 || id == 1)
      channel->status |= STATUS_EXTINT;
   if (id == 1)
      channel->status |= 1u << STATUS_CHIP_SELECT_SHIFT;

   for (i = 0; i < EXI_CHANNEL_DEVICES; i++)
   {
      channel->devices[i]       = exi_device_new(system, EXI_DEVICE_NONE, (int)id, header_data);
      channel->ready_devices[i] = NULL;
   }
}

void exi_channel_shutdown(exi_channel_t *channel)
{
   int i;
   for (i = 0; i < EXI_CHANNEL_DEVICES; i++)
   {
      exi_device_free(channel->devices[i]);
      channel->devices[i] = NULL;
   }
   for (i = 0; i < EXI_CHANNEL_DEVICES; i++)
   {
      exi_device_free(channel->ready_devices[i]);
      channel->ready_devices[i] = NULL;
   }
}

exi_device_t *exi_channel_device(const exi_channel_t *channel, u32 chip_select)
{
   switch (chip_select)
   {
      case 1:
         return channel->devices[0];
      case 2:
         return channel->devices[1];
      case 4:
         return channel->devices[2];
      default:
         return NULL;
   }
}

/* The registers' accesses, the channel their context */

static uint32_t exi_channel_read_status(core_system_t *system, uintptr_t ctx, uint32_t address)
{
   exi_channel_t *const channel = (exi_channel_t*)ctx;
   (void)system;
   (void)address;

   /* pretty sure it is memory cards only, not entirely sure */
   if (channel->id != 2 && exi_device_is_present(channel->devices[0]))
      channel->status |= STATUS_EXT;
   else
      channel->status &= ~STATUS_EXT;
   return channel->status;
}

static void exi_channel_write_status(core_system_t *system, uintptr_t ctx, uint32_t address,
      uint32_t value)
{
   exi_channel_t *const channel = (exi_channel_t*)ctx;
   exi_device_t *const device   = exi_channel_device(channel,
         STATUS_SELECTED(channel->status ^ value));
   u32 taken  = STATUS_EXIINTMASK | STATUS_TCINTMASK | STATUS_CLK | STATUS_CHIP_SELECT;
   u32 cleared = STATUS_EXIINT | STATUS_TCINT;
   (void)address;

   if (channel->id != 2)
   {
      taken   |= STATUS_EXTINTMASK;
      cleared |= STATUS_EXTINT;
   }
   if (channel->id == 0)
      taken |= STATUS_ROMDIS;

   channel->status = (channel->status & ~taken & ~(value & cleared)) | (value & taken);

   if (device)
      exi_device_set_cs(device, STATUS_SELECTED(channel->status));

   exi_update_interrupts(core_system_exi(system));
}

static void exi_channel_write_control(core_system_t *system, uintptr_t ctx, uint32_t address,
      uint32_t value)
{
   exi_channel_t *const channel = (exi_channel_t*)ctx;
   exi_device_t *device;
   (void)system;
   (void)address;

   channel->control = value;
   if (!(value & CONTROL_TSTART))
      return;
   device = exi_channel_device(channel, STATUS_SELECTED(channel->status));
   if (!device)
      return;

   if (value & CONTROL_DMA)
   {
      if (CONTROL_RW(value) == EXI_READ)
         exi_device_dma_read(device, channel->dma_memory_address, channel->dma_length);
      else if (CONTROL_RW(value) == EXI_WRITE)
         exi_device_dma_write(device, channel->dma_memory_address, channel->dma_length);
   }
   else
   {
      const u32 size = CONTROL_SIZE(value);
      if (CONTROL_RW(value) == EXI_READ)
         channel->imm_data = exi_device_imm_read(device, size);
      else if (CONTROL_RW(value) == EXI_WRITE)
         exi_device_imm_write(device, channel->imm_data, size);
      else if (CONTROL_RW(value) == EXI_READWRITE)
         exi_device_imm_read_write(device, &channel->imm_data, size);
   }

   channel->control &= ~CONTROL_TSTART;

   /* Done at once, unless the device needs its own timing */
   if (!exi_device_delays_completion(device))
      exi_channel_send_transfer_complete(channel);
}

void exi_channel_register_mmio(exi_channel_t *channel, struct mmio_mapping *mmio, u32 base)
{
   /* Warning: the base is not aligned on a page boundary here. We can't use | to select a
    * register address, instead we need to use +. */
   const uintptr_t ctx = (uintptr_t)channel;

   mmio_register32(mmio, base + EXI_STATUS, mmio_complex_read32(exi_channel_read_status, ctx),
         mmio_complex_write32(exi_channel_write_status, ctx));
   mmio_register32(mmio, base + EXI_DMA_ADDRESS,
         mmio_direct_read32(&channel->dma_memory_address, 0xffffffff),
         mmio_direct_write32(&channel->dma_memory_address, 0xffffffff));
   mmio_register32(mmio, base + EXI_DMA_LENGTH,
         mmio_direct_read32(&channel->dma_length, 0xffffffff),
         mmio_direct_write32(&channel->dma_length, 0xffffffff));
   mmio_register32(mmio, base + EXI_DMA_CONTROL, mmio_direct_read32(&channel->control, 0xffffffff),
         mmio_complex_write32(exi_channel_write_control, ctx));
   mmio_register32(mmio, base + EXI_IMM_DATA, mmio_direct_read32(&channel->imm_data, 0xffffffff),
         mmio_direct_write32(&channel->imm_data, 0xffffffff));
}

void exi_channel_send_transfer_complete(exi_channel_t *channel)
{
   channel->status |= STATUS_TCINT;
   exi_update_interrupts(core_system_exi(channel->system));
}

void exi_channel_set_interrupt(exi_channel_t *channel, bool is_set)
{
   if (is_set)
      channel->status |= STATUS_EXIINT;
   else
      channel->status &= ~STATUS_EXIINT;
}

bool exi_channel_is_causing_interrupt(exi_channel_t *channel)
{
   u32 status;

   if (channel->id != 2 && exi_device_is_interrupt_set(channel->devices[0]))
      channel->status |= STATUS_EXIINT; /* Always check memcard slots */
   else
   {
      exi_device_t *const device = exi_channel_device(channel, STATUS_SELECTED(channel->status));
      if (device && exi_device_is_interrupt_set(device))
         channel->status |= STATUS_EXIINT;
   }

   /* each interrupt's bit is the one above its mask's */
   status = channel->status;
   return ((status >> 1) & status
         & (STATUS_EXIINTMASK | STATUS_TCINTMASK | STATUS_EXTINTMASK)) != 0;
}

static bool exi_type_is_memory_card(exi_device_type_t type)
{
   return type == EXI_DEVICE_MEMORY_CARD || type == EXI_DEVICE_MEMORY_CARD_FOLDER;
}

/* A state keeps no card's contents, so a memory card is always of the kind its slot is set to,
 * whichever kind the state was made with: the game saves there. */
static exi_device_type_t exi_channel_card_type(const exi_channel_t *channel,
      exi_device_type_t type)
{
   exi_device_type_t set;
   if (!exi_type_is_memory_card(type))
      return type;
   set = (exi_device_type_t)config_get_int(&MAIN_EXI_DEVICE[channel->id]);
   return exi_type_is_memory_card(set) ? set : type;
}

/* The device that waits for the change to this type, or a new one; the caller's to put in */
static exi_device_t *exi_channel_take_device(exi_channel_t *channel, exi_device_type_t type,
      int device_num)
{
   exi_device_t *const device = channel->ready_devices[device_num];

   if (!device || device->type != type)
      return exi_device_new(channel->system, type, (int)channel->id,
            &channel->memcard_header_data);
   channel->ready_devices[device_num] = NULL;
   return device;
}

/* Takes device, for the one there. A memory card that is taken out is kept, to be put back as it
 * is: there is never a second one that would read or write the same files. */
static void exi_channel_put_device(exi_channel_t *channel, exi_device_t *device, int device_num,
      bool notify)
{
   exi_device_t *const old_device = channel->devices[device_num];

   common_log(COMMON_LOG_LINFO, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__,
         "Changing EXI channel %u, device %d to type %d (notify software: %s)", channel->id,
         device_num, (int)device->type, notify ? "true" : "false");

   if (exi_type_is_memory_card(old_device->type) && !exi_type_is_memory_card(device->type))
   {
      exi_memory_card_take_out(old_device);
      exi_device_free(channel->ready_devices[device_num]);
      channel->ready_devices[device_num] = old_device;
   }
   else
      exi_device_free(old_device);
   channel->devices[device_num] = device;

   /* This means "device presence changed", software has to check EXT to see if it is now present or
    * not */
   if (notify && channel->id != 2)
   {
      channel->status |= STATUS_EXTINT;
      exi_update_interrupts(core_system_exi(channel->system));
   }
}

void exi_channel_add_device(exi_channel_t *channel, exi_device_type_t type, int device_num)
{
   exi_channel_put_device(channel, exi_channel_take_device(channel,
         exi_channel_card_type(channel, type), device_num), device_num, true);
}

/* The memory card that waits, if one does, becomes the one memcard_header_data is of */
static void exi_channel_renew_ready_card(exi_channel_t *channel, int device_num)
{
   exi_device_t *const device = channel->ready_devices[device_num];
   exi_device_type_t type;

   if (!device || !exi_type_is_memory_card(device->type)
         || exi_memory_card_take_header(device, &channel->memcard_header_data))
      return;
   /* The card is made now, with the state: making it reads its files from the disk and builds the
    * whole card, which a second later would be the CPU thread stopping in the middle of a field
    * for it. The change then only puts it in. The old one is done with its files first. */
   type = device->type;
   exi_device_free(device);
   channel->ready_devices[device_num] = exi_device_new(channel->system, type, (int)channel->id,
         &channel->memcard_header_data);
}

void exi_channel_do_state(exi_channel_t *channel, struct pointer_wrap *p)
{
   memcard_header_data_t old_header_data;
   exi_device_t *card;
   bool other_card;
   int i;

   POINTER_WRAP_DO(p, channel->status);
   POINTER_WRAP_DO(p, channel->dma_memory_address);
   POINTER_WRAP_DO(p, channel->dma_length);
   POINTER_WRAP_DO(p, channel->control);
   POINTER_WRAP_DO(p, channel->imm_data);

   /* The header a state has is the one of the card in the slot, or taken out of it for now: a card
    * that has a file has the file's. */
   card = channel->devices[0];
   if (!exi_type_is_memory_card(card->type))
      card = channel->ready_devices[0];
   if (card && exi_type_is_memory_card(card->type))
      exi_memory_card_get_header(card, &channel->memcard_header_data);

   old_header_data = channel->memcard_header_data;
   POINTER_WRAP_DO(p, channel->memcard_header_data);
   other_card = memcmp(&old_header_data, &channel->memcard_header_data,
         sizeof(old_header_data)) != 0;

   for (i = 0; i < EXI_CHANNEL_DEVICES; i++)
   {
      exi_device_t *const device = channel->devices[i];
      exi_device_type_t type     = device->type;
      POINTER_WRAP_DO(p, type);
      if (pointer_wrap_is_read(p))
         type = exi_channel_card_type(channel, type);

      if (type == device->type)
         exi_device_do_state(device, p);
      else
      {
         exi_device_t *const state_device = exi_channel_take_device(channel, type, i);
         exi_device_do_state(state_device, p);
         exi_channel_put_device(channel, state_device, i, false);
      }

      if (exi_type_is_memory_card(type) && other_card)
      {
         /* We have loaded a savestate that has a memcard that is different to the virtual card
          * that is currently active. In order to prevent the game from recognizing this card as a
          * 'different' memory card and preventing saving on it, the card takes the loaded header
          * data here, unless it is a raw card that was written to.
          * It is not switched immediately but after a delay, as if changed by hand. This should
          * prevent games from assuming any stale data about the memory card, such as location of
          * the individual save blocks, which may be different on the reinitialized card.
          * Additionally, the slot is empty at once so that any 'in-flight' writes (if someone
          * managed to savestate while saving...) don't happen to hit the card.
          * TODO: It might actually be enough to just switch to the card and notify the software?
          * Not sure how it behaves if the previous and the new device type are identical in this
          * case. I assume there is a reason we have this grace period. */
         exi_channel_add_device(channel, EXI_DEVICE_NONE, i);
         exi_channel_renew_ready_card(channel, i);
         exi_change_device(core_system_exi(channel->system), (u8)channel->id, (u8)i, type,
               CT_FROM_CPU);
      }
      else if (other_card)
      {
         /* a state made while its card was out puts that one back */
         exi_channel_renew_ready_card(channel, i);
      }
   }
}
