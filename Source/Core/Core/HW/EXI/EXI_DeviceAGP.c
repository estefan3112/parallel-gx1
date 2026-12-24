/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceAGP.h"

#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"

#define AGP_LOG(level) level, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__
/* Compiled out of a release build */
#define AGP_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

#define EE_IGNORE_BITS 0x4
#define EE_DATA_BITS 0x40
#define EE_READ_FALSE 0xa
#define EE_READ_TRUE 0xb

/* The EEPROMs' sizes; a save of another is flash or SRAM */
#define EE_SMALL_SIZE 512u
#define EE_LARGE_SIZE 8192u

#define DUMMY_ROM_SIZE 0x2000u

typedef struct exi_agp
{
   exi_device_t base;
   /* Their sizes are those of the data loaded, which the masks may not cover. An EEPROM is kept as
    * 64-bit words in the host's order. */
   u8 *rom;
   u8 *eeprom;
   u32 rom_buffer_size;
   u32 eeprom_buffer_size;
   /* STATE_TO_SAVE */
   u64 eeprom_data;
   exi_slot_t slot;
   u32 rom_size;
   u32 rom_mask;
   u32 eeprom_size;
   u32 eeprom_mask;
   u32 position;
   u32 address;
   u32 rw_offset;
   u32 eeprom_cmd;
   u32 eeprom_status_mask;
   u32 current_cmd;
   u32 return_pos;
   u16 eeprom_pos;
   u16 eeprom_add_end;
   u16 eeprom_add_mask;
   u16 eeprom_read_mask;
   u8 hash;
   bool eeprom_write_status;
} exi_agp_t;

/* A buffer of size bytes, zeroed, in place of the one at *buffer; it has room for whole words */
static void agp_resize_buffer(u8 **buffer, u32 *buffer_size, u32 size)
{
   free(*buffer);
   *buffer      = size ? (u8*)calloc((size_t)size / 8 + 1, 8) : NULL;
   *buffer_size = *buffer ? size : 0;
}

/* A buffer in a state: its size, then its bytes */
static void agp_do_buffer(struct pointer_wrap *p, u8 **buffer, u32 *buffer_size)
{
   u32 size = *buffer_size;
   POINTER_WRAP_DO(p, size);
   if (pointer_wrap_is_read(p) && size != *buffer_size)
      agp_resize_buffer(buffer, buffer_size, size);
   if (size != *buffer_size)
   {
      p->mode = POINTER_WRAP_MEASURE;
      return;
   }
   pointer_wrap_do(p, *buffer, size);
}

/* The path of the save: the cartridge's with ".sav" for its extension. The caller frees it; NULL
 * where there is no cartridge. */
static char *agp_save_path(const char *cart_path)
{
   const size_t length = strlen(cart_path);
   char *path;

   if (!length)
      return NULL;
   path = (char*)malloc(length + sizeof(".sav"));
   if (!path)
      abort();
   memcpy(path, cart_path, length + 1);
   path_remove_extension(path);
   if (!path[0])
   {
      free(path);
      return NULL;
   }
   strcat(path, ".sav");
   return path;
}

static bool agp_is_eeprom(const exi_agp_t *agp)
{
   return agp->eeprom_size == EE_SMALL_SIZE || agp->eeprom_size == EE_LARGE_SIZE;
}

/* The EEPROM from the file's order to the host's, or back */
static void agp_swap_eeprom(exi_agp_t *agp)
{
   u64 *const words = (u64*)agp->eeprom;
   u32 i;
   for (i = 0; i < agp->eeprom_size / 8; i++)
      words[i] = common_read_be64(&words[i]);
}

/* A file whole into a buffer of its size; its size, 0 where it cannot be had or is empty */
static u32 agp_load_file(const char *path, u8 **buffer, u32 *buffer_size)
{
   RFILE *const file = path ? rfile_open(path, "rb") : NULL;
   u32 size          = 0;
   if (file)
   {
      size = (u32)rfile_size(file);
      agp_resize_buffer(buffer, buffer_size, size);
      size = *buffer_size;
      rfile_read(file, *buffer, size);
      rfile_close(file);
   }
   return size;
}

static void agp_load(exi_agp_t *agp)
{
   char *const cart_path = config_get_string(&MAIN_AGP_CART_PATH[agp->slot]);
   char *const save_path = agp_save_path(cart_path);

   agp->rom_size = agp_load_file(cart_path, &agp->rom, &agp->rom_buffer_size);
   if (agp->rom_size)
      agp->rom_mask = agp->rom_size - 1;
   else
   {
      agp_resize_buffer(&agp->rom, &agp->rom_buffer_size, DUMMY_ROM_SIZE);
      if (!agp->rom)
         abort();
   }

   /* Technically one of EEPROM, Flash, SRAM, FRAM */
   agp->eeprom_size = agp_load_file(save_path, &agp->eeprom, &agp->eeprom_buffer_size);
   if (agp->eeprom_size)
      agp->eeprom_mask = agp->eeprom_size - 1;
   if (agp_is_eeprom(agp))
   {
      const bool is_small       = agp->eeprom_size == EE_SMALL_SIZE;
      agp->eeprom_add_end       = is_small ? 2 + 6 : 2 + 14;
      agp->eeprom_add_mask      = is_small ? 0x3f : 0x3ff;
      agp->eeprom_read_mask     = is_small ? 0x80 : 0x8000;
      agp->eeprom_status_mask   = agp->rom_size == 0x2000000 ? 0x1ffff00 : 0x1000000;
      agp_swap_eeprom(agp);
   }

   common_log(AGP_LOG(COMMON_LOG_LINFO), "GBA cartridge in %s: %s, %u bytes, save %u bytes",
         exi_slot_name(agp->slot), cart_path, agp->rom_size, agp->eeprom_size);
   free(save_path);
   free(cart_path);
}

exi_device_t *exi_agp_new(exi_slot_t slot)
{
   exi_agp_t *const agp = (exi_agp_t*)calloc(1, sizeof(*agp));
   if (!agp)
      abort();
   agp->base.device_class = EXI_CLASS_AGP;
   agp->slot              = slot;
   agp_load(agp);
   return &agp->base;
}

void exi_agp_free(exi_device_t *device)
{
   exi_agp_t *const agp  = (exi_agp_t*)device;
   char *const cart_path = config_get_string(&MAIN_AGP_CART_PATH[agp->slot]);
   char *const save_path = agp_save_path(cart_path);

   if (save_path)
   {
      RFILE *const file = rfile_open(save_path, "wb");
      if (file)
      {
         if (agp_is_eeprom(agp))
            agp_swap_eeprom(agp);
         rfile_write(file, agp->eeprom, agp->eeprom_size);
         rfile_close(file);
      }
   }
   free(save_path);
   free(cart_path);
   free(agp->rom);
   free(agp->eeprom);
   free(agp);
}

static void agp_crc8(exi_agp_t *agp, u32 byte)
{
   /* For each bit of the hash with the byte in it */
   static const u8 terms[8] = { 0x5e, 0xbc, 0x61, 0xc2, 0x9d, 0x23, 0x46, 0x8c };
   const u32 hash = agp->hash ^ (byte & 0xff);
   u8 crc         = 0;
   int bit;
   for (bit = 0; bit < 8; bit++)
      if (hash & (1u << bit))
         crc ^= terms[bit];
   agp->hash = crc;
}

/* A 16-bit word of the ROM, its bytes hashed */
static u32 agp_rom_word(exi_agp_t *agp)
{
   const u32 low  = agp->rom[agp->rw_offset++ & agp->rom_mask];
   const u32 high = agp->rom[agp->rw_offset++ & agp->rom_mask];
   agp_crc8(agp, high);
   agp_crc8(agp, low);
   return (high << 8) | low;
}

static u64 *agp_eeprom_word(exi_agp_t *agp)
{
   return &((u64*)agp->eeprom)[(agp->eeprom_cmd >> 1) & agp->eeprom_add_mask];
}

u32 exi_agp_imm_read(exi_device_t *device, u32 size)
{
   exi_agp_t *const agp = (exi_agp_t*)device;
   u32 data             = 0;
   u32 value;
   bool is_done         = true;

   switch (agp->current_cmd)
   {
      case 0xae000000: /* Clock handshake? */
         data = 0x5aaa5517; /* 17 is precalculated hash */
         break;
      case 0xae010000: /* Init? */
         /* F0 is precalculated hash, 020304 is left over */
         data    = agp->return_pos == 0 ? 0x01020304 : 0xf0020304;
         is_done = agp->return_pos == 1;
         if (!is_done)
            agp->return_pos = 1;
         break;
      case 0xae020000: /* Read 2 bytes with 24 bit address */
         if (agp->eeprom_write_status && agp->eeprom_status_mask != 0
               && (agp->rw_offset & agp->eeprom_status_mask) == agp->eeprom_status_mask)
         {
            value = 0x0001;
            agp_crc8(agp, 0);
            agp_crc8(agp, 1);
         }
         else
            value = agp_rom_word(agp);
         data = (value << 16) | ((u32)agp->hash << 8);
         break;
      case 0xae030000: /* read the next 4 bytes out of 0x10000 group */
         if (size == 1)
            data = 0xff000000;
         else
         {
            data    = agp_rom_word(agp) << 16;
            data   |= agp_rom_word(agp);
            is_done = false;
         }
         break;
      case 0xae040000: /* read 1 byte from 16 bit address */
         /* ToDo: Flash special handling */
         value = agp->eeprom_size ? agp->eeprom[agp->eeprom_pos & agp->eeprom_mask] : 0xff;
         agp_crc8(agp, value);
         data = (value << 24) | ((u32)agp->hash << 16);
         break;
      case 0xae0b0000: /* read 1 bit from DMA with 6 or 14 bit address */
         value = EE_READ_FALSE;
         if (agp->eeprom_size != 0 && agp->eeprom_pos >= EE_IGNORE_BITS
               && ((*agp_eeprom_word(agp)
                  >> ((EE_DATA_BITS - 1 - (agp->eeprom_pos - EE_IGNORE_BITS)) & 63)) & 1))
            value = EE_READ_TRUE;
         agp_crc8(agp, 0);
         agp_crc8(agp, value);
         data = (value << 16) | ((u32)agp->hash << 8);
         agp->eeprom_pos++;
         break;
      case 0xae070000: /* complete write 1 byte from 16 bit address */
      case 0xae0c0000: /* complete write 1 bit from dma with 6 or 14 bit address */
         data = (u32)agp->hash << 24;
         break;
      default:
         break;
   }
   if (is_done)
      agp->current_cmd = 0;

   if (AGP_HAS_DEBUG)
      common_log(AGP_LOG(COMMON_LOG_LDEBUG), "AGP read %x", data);
   return data;
}

/* A bit from DMA: of the address, of the data after it, or the one that ends both */
static void agp_write_eeprom_bit(exi_agp_t *agp, bool bit)
{
   const u32 pos      = agp->eeprom_pos;
   const u32 add_end  = agp->eeprom_add_end;
   const u32 last_pos = (agp->eeprom_cmd & agp->eeprom_read_mask) ? add_end
                                                                  : add_end + EE_DATA_BITS;
   if (pos < add_end || pos == last_pos)
   {
      const u32 mask = 1u << (add_end - (pos < add_end ? pos : add_end));
      if (bit)
         agp->eeprom_cmd |= mask;
      else
         agp->eeprom_cmd &= ~mask;
      if (pos == add_end + EE_DATA_BITS)
      {
         if (agp->eeprom_size != 0)
            *agp_eeprom_word(agp) = agp->eeprom_data;
         agp->eeprom_write_status = true;
      }
   }
   else
   {
      const u64 mask = (u64)1 << ((add_end + EE_DATA_BITS - 1 - pos) & 63);
      if (bit)
         agp->eeprom_data |= mask;
      else
         agp->eeprom_data &= ~mask;
   }
   agp->eeprom_pos++;
}

void exi_agp_imm_write(exi_device_t *device, u32 data, u32 size)
{
   exi_agp_t *const agp = (exi_agp_t*)device;

   /* 0x00 = Execute current command? */
   if (size == 1 && (data & 0xff000000) == 0)
      return;

   if (AGP_HAS_DEBUG)
      common_log(AGP_LOG(COMMON_LOG_LDEBUG), "AGP command %x", data);

   switch (agp->current_cmd)
   {
      case 0xae020000: /* set up 24 bit address for read 2 bytes */
      case 0xae030000: /* set up 24 bit address for read (0x10000 byte group) */
         /* 25 bit address shifted one bit right = 24 bits */
         agp->rw_offset  = (data & 0xffffff00) >> (8 - 1);
         agp->return_pos = 0;
         agp_crc8(agp, data >> 24);
         agp_crc8(agp, data >> 16);
         agp_crc8(agp, data >> 8);
         break;
      case 0xae040000: /* set up 16 bit address for read 1 byte */
         /* ToDo: Flash special handling */
         agp->eeprom_pos = (u16)((data >> 16) & agp->eeprom_mask);
         agp_crc8(agp, data >> 24);
         agp_crc8(agp, data >> 16);
         break;
      case 0xae070000: /* write 1 byte from 16 bit address */
         /* ToDo: Flash special handling */
         agp->eeprom_pos = (u16)((data >> 16) & agp->eeprom_mask);
         if (agp->eeprom_size != 0)
            agp->eeprom[agp->eeprom_pos] = (u8)(data >> 8);
         agp_crc8(agp, data >> 24);
         agp_crc8(agp, data >> 16);
         agp_crc8(agp, data >> 8);
         break;
      case 0xae0c0000: /* write 1 bit from dma with 6 or 14 bit address */
         agp_write_eeprom_bit(agp, ((data >> 16) & 1) != 0);
         agp->return_pos = 0;
         agp_crc8(agp, data >> 24);
         agp_crc8(agp, data >> 16);
         break;
      case 0xae0b0000:
         agp->eeprom_write_status = false;
         break;
      case 0xae000000:
      case 0xae010000:
      case 0xae090000: /* start DMA */
         /* ToDo: Verify with hardware which commands disable EEPROM CS */
         agp->eeprom_write_status = false;
         /* fall through */
      case 0xae0a0000: /* end DMA */
         agp->eeprom_pos = 0;
         /* fall through */
      default:
         agp->current_cmd = data;
         agp->return_pos  = 0;
         agp->hash        = 0xff;
         agp_crc8(agp, data >> 16);
         break;
   }
}

void exi_agp_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_agp_t *const agp = (exi_agp_t*)device;
   POINTER_WRAP_DO(p, agp->slot);
   POINTER_WRAP_DO(p, agp->address);
   POINTER_WRAP_DO(p, agp->current_cmd);
   agp_do_buffer(p, &agp->eeprom, &agp->eeprom_buffer_size);
   POINTER_WRAP_DO(p, agp->eeprom_cmd);
   POINTER_WRAP_DO(p, agp->eeprom_data);
   POINTER_WRAP_DO(p, agp->eeprom_mask);
   POINTER_WRAP_DO(p, agp->eeprom_pos);
   POINTER_WRAP_DO(p, agp->eeprom_size);
   POINTER_WRAP_DO(p, agp->eeprom_add_end);
   POINTER_WRAP_DO(p, agp->eeprom_add_mask);
   POINTER_WRAP_DO(p, agp->eeprom_read_mask);
   POINTER_WRAP_DO(p, agp->eeprom_status_mask);
   pointer_wrap_do_bool(p, &agp->eeprom_write_status);
   POINTER_WRAP_DO(p, agp->hash);
   POINTER_WRAP_DO(p, agp->position);
   POINTER_WRAP_DO(p, agp->return_pos);
   agp_do_buffer(p, &agp->rom, &agp->rom_buffer_size);
   POINTER_WRAP_DO(p, agp->rom_mask);
   POINTER_WRAP_DO(p, agp->rom_size);
   POINTER_WRAP_DO(p, agp->rw_offset);
}
