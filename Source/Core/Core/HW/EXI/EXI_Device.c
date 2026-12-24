/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_Device.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/HW/EXI/EXI_DeviceAD16.h"
#include "Core/HW/EXI/EXI_DeviceAGP.h"
#include "Core/HW/EXI/EXI_DeviceBaseboard.h"
#include "Core/HW/EXI/EXI_DeviceEthernet.h"
#include "Core/HW/EXI/EXI_DeviceGecko.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/EXI/EXI_DeviceMic.h"
#include "Core/HW/EXI/EXI_DeviceModem.h"
#include "Core/HW/MemmapC.h"

#define DUMMY_LOG COMMON_LOG_LINFO, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__

/* One that is no more than the struct every device starts with: an empty slot, or the dummy,
 * which is there and logs what is asked of it, for what is not emulated */
static exi_device_t *exi_plain_new(exi_device_class_t device_class)
{
   exi_device_t *const device = (exi_device_t*)calloc(1, sizeof(*device));
   if (!device)
      abort();
   device->device_class = device_class;
   return device;
}

exi_device_t *exi_device_new(core_system_t *system, exi_device_type_t type, int channel_num,
      const struct memcard_header_data *header_data)
{
   /* XXX This holds for A and B, but not for SP1; the devices that care about slots only go in
    * A and B */
   const exi_slot_t slot = (exi_slot_t)channel_num;
   exi_device_t *device;

   if ((type == EXI_DEVICE_MEMORY_CARD || type == EXI_DEVICE_MEMORY_CARD_FOLDER
         || type == EXI_DEVICE_AGP) && !exi_slot_is_memcard(slot))
   {
      /* the settings can say so, but these have files for A and B only */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__,
            "Device %d cannot be on channel %d", (int)type, channel_num);
      type = EXI_DEVICE_NONE;
   }

   switch (type)
   {
      case EXI_DEVICE_DUMMY:
         device = exi_plain_new(EXI_CLASS_DUMMY);
         break;
      case EXI_DEVICE_MEMORY_CARD:
      case EXI_DEVICE_MEMORY_CARD_FOLDER:
         device = exi_memory_card_new(system, slot, type == EXI_DEVICE_MEMORY_CARD_FOLDER,
               header_data);
         break;
      case EXI_DEVICE_MASK_ROM:
         device = exi_ipl_new(system);
         break;
      case EXI_DEVICE_AD16:
         device = exi_ad16_new();
         break;
      case EXI_DEVICE_MICROPHONE:
         device = exi_mic_new(channel_num);
         break;
      case EXI_DEVICE_ETHERNET:
      case EXI_DEVICE_ETHERNET_TAP_SERVER:
      case EXI_DEVICE_ETHERNET_XLINK:
      case EXI_DEVICE_ETHERNET_BUILT_IN:
      case EXI_DEVICE_ETHERNET_IPC:
         device = exi_ethernet_new(system, type);
         break;
      case EXI_DEVICE_MODEM_TAP_SERVER:
         device = exi_modem_new(system);
         break;
      case EXI_DEVICE_GECKO:
         device = exi_gecko_new();
         break;
      case EXI_DEVICE_AGP:
         device = exi_agp_new(slot);
         break;
      case EXI_DEVICE_BASEBOARD:
         device = exi_baseboard_new();
         break;
      case EXI_DEVICE_NONE:
      default:
         device = exi_plain_new(EXI_CLASS_EMPTY);
         break;
   }

   device->system = system;
   device->type   = type;
   return device;
}

void exi_device_free(exi_device_t *device)
{
   if (!device)
      return;
   switch (device->device_class)
   {
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_free(device);
         break;
      case EXI_CLASS_IPL:
         exi_ipl_free(device);
         break;
      case EXI_CLASS_MIC:
         exi_mic_free(device);
         break;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_free(device);
         break;
      case EXI_CLASS_MODEM:
         exi_modem_free(device);
         break;
      case EXI_CLASS_GECKO:
         exi_gecko_free(device);
         break;
      case EXI_CLASS_AGP:
         exi_agp_free(device);
         break;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_free(device);
         break;
      case EXI_CLASS_EMPTY:
      case EXI_CLASS_DUMMY:
      case EXI_CLASS_AD16:
      default:
         free(device);
         break;
   }
}

/* A byte each way at once: *byte is the console's, then the device's */
static void exi_device_transfer_byte(exi_device_t *device, u8 *byte)
{
   switch (device->device_class)
   {
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_transfer_byte(device, byte);
         break;
      case EXI_CLASS_IPL:
         exi_ipl_transfer_byte(device, byte);
         break;
      case EXI_CLASS_AD16:
         exi_ad16_transfer_byte(device, byte);
         break;
      case EXI_CLASS_MIC:
         exi_mic_transfer_byte(device, byte);
         break;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_transfer_byte(device, byte);
         break;
      default:
         break;
   }
}

void exi_device_imm_write(exi_device_t *device, u32 data, u32 size)
{
   switch (device->device_class)
   {
      case EXI_CLASS_DUMMY:
         common_log(DUMMY_LOG, "EXI DUMMY Dummy ImmWrite: %08x", data);
         break;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_imm_write(device, data, size);
         break;
      case EXI_CLASS_MODEM:
         exi_modem_imm_write(device, data, size);
         break;
      case EXI_CLASS_AGP:
         exi_agp_imm_write(device, data, size);
         break;
      default:
         while (size--)
         {
            u8 byte = (u8)(data >> 24);
            exi_device_transfer_byte(device, &byte);
            data <<= 8;
         }
         break;
   }
}

u32 exi_device_imm_read(exi_device_t *device, u32 size)
{
   switch (device->device_class)
   {
      case EXI_CLASS_DUMMY:
         common_log(DUMMY_LOG, "EXI DUMMY Dummy ImmRead");
         return 0;
      case EXI_CLASS_ETHERNET:
         return exi_ethernet_imm_read(device, size);
      case EXI_CLASS_MODEM:
         return exi_modem_imm_read(device, size);
      case EXI_CLASS_AGP:
         return exi_agp_imm_read(device, size);
      default:
      {
         u32 result = 0;
         u32 i;
         u8 rom[4];
         if (device->device_class == EXI_CLASS_IPL && size == 4
               && exi_ipl_read_rom(device, rom, 4))
            return common_read_be32(rom);
         for (i = 0; i < size; i++)
         {
            u8 byte = 0;
            exi_device_transfer_byte(device, &byte);
            result |= (u32)byte << (24 - i * 8);
         }
         return result;
      }
   }
}

void exi_device_imm_read_write(exi_device_t *device, u32 *data, u32 size)
{
   (void)size;
   if (device->device_class == EXI_CLASS_GECKO)
      exi_gecko_imm_read_write(device, data);
}

void exi_device_dma_write(exi_device_t *device, u32 address, u32 size)
{
   switch (device->device_class)
   {
      case EXI_CLASS_DUMMY:
         common_log(DUMMY_LOG, "EXI DUMMY Dummy DMAWrite: %08x bytes, from %08x to device",
               size, address);
         break;
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_dma_write(device, address, size);
         break;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_dma_write(device, address, size);
         break;
      case EXI_CLASS_MODEM:
         exi_modem_dma_write(device, address, size);
         break;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_dma_write(device, address, size);
         break;
      default:
      {
         const memory_manager_t *const memory = core_system_memory(device->system);
         while (size--)
         {
            u8 byte = mem_read_u8(memory, address++);
            exi_device_transfer_byte(device, &byte);
         }
         break;
      }
   }
}

void exi_device_dma_read(exi_device_t *device, u32 address, u32 size)
{
   switch (device->device_class)
   {
      case EXI_CLASS_DUMMY:
         common_log(DUMMY_LOG, "EXI DUMMY Dummy DMARead:  %08x bytes, from device to %08x",
               size, address);
         return;
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_dma_read(device, address, size);
         return;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_dma_read(device, address, size);
         return;
      case EXI_CLASS_MODEM:
         exi_modem_dma_read(device, address, size);
         return;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_dma_read(device, address, size);
         return;
      case EXI_CLASS_IPL:
      {
         size_t room;
         u8 *const dest =
            mem_get_pointer_and_size(core_system_memory(device->system), address, &room);
         if (dest && room >= size && exi_ipl_read_rom(device, dest, size))
            return;
         break;
      }
      default:
         break;
   }

   {
      memory_manager_t *const memory = core_system_memory(device->system);
      while (size--)
      {
         u8 byte = 0;
         exi_device_transfer_byte(device, &byte);
         mem_write_u8(memory, byte, address++);
      }
   }
}

bool exi_device_delays_completion(const exi_device_t *device)
{
   return device->device_class == EXI_CLASS_MEMORY_CARD;
}

bool exi_device_is_present(const exi_device_t *device)
{
   return device->device_class != EXI_CLASS_EMPTY;
}

void exi_device_set_cs(exi_device_t *device, u32 cs)
{
   switch (device->device_class)
   {
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_set_cs(device, cs);
         break;
      case EXI_CLASS_IPL:
         exi_ipl_set_cs(device, cs);
         break;
      case EXI_CLASS_AD16:
         exi_ad16_set_cs(device, cs);
         break;
      case EXI_CLASS_MIC:
         exi_mic_set_cs(device, cs);
         break;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_set_cs(device, cs);
         break;
      case EXI_CLASS_MODEM:
         exi_modem_set_cs(device, cs);
         break;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_set_cs(device, cs);
         break;
      default:
         break;
   }
}

void exi_device_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   switch (device->device_class)
   {
      case EXI_CLASS_MEMORY_CARD:
         exi_memory_card_do_state(device, p);
         break;
      case EXI_CLASS_IPL:
         exi_ipl_do_state(device, p);
         break;
      case EXI_CLASS_MIC:
         exi_mic_do_state(device, p);
         break;
      case EXI_CLASS_AD16:
         exi_ad16_do_state(device, p);
         break;
      case EXI_CLASS_ETHERNET:
         exi_ethernet_do_state(device, p);
         break;
      case EXI_CLASS_MODEM:
         /* There isn't really any state to save. The registers depend on the state of the external
          * connection, which the emulator doesn't have control over. What should happen when the
          * user saves a state during an online session and loads it later? The remote server
          * presumably doesn't support point-in-time snapshots and reloading thereof. */
         break;
      case EXI_CLASS_AGP:
         exi_agp_do_state(device, p);
         break;
      case EXI_CLASS_BASEBOARD:
         exi_baseboard_do_state(device, p);
         break;
      default:
         break;
   }
}

bool exi_device_is_interrupt_set(exi_device_t *device)
{
   switch (device->device_class)
   {
      case EXI_CLASS_MEMORY_CARD:
         return exi_memory_card_is_interrupt_set(device);
      case EXI_CLASS_MIC:
         return exi_mic_is_interrupt_set(device);
      case EXI_CLASS_ETHERNET:
         return exi_ethernet_is_interrupt_set(device);
      case EXI_CLASS_MODEM:
         return exi_modem_is_interrupt_set(device);
      case EXI_CLASS_BASEBOARD:
         return exi_baseboard_is_interrupt_set(device);
      default:
         return false;
   }
}
