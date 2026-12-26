/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/DSP/DSPDisassembler.h"
#include "Core/HW/DSP.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"

/* ---- What they share */

bool dsp_ucode_needs_resume_mail(dsp_ucode_t *ucode)
{
   const bool needs_resume_mail = ucode->needs_resume_mail;
   ucode->needs_resume_mail     = false;
   return needs_resume_mail;
}

void dsp_ucode_update_interrupt(dsp_ucode_t *ucode)
{
   /* This is dubious in general, since some set the interrupt parameter when they push a mail */
   if (dsp_mail_has_pending(ucode->mail_handler))
      dspi_generate_interrupt_from_emu(ucode->mail_handler->dsp, DSP_INT_DSP, 0);
}

void dsp_ucode_dump(const u8 *code, u32 size, u32 crc)
{
   if (config_get_bool(&MAIN_DUMP_UCODE))
      dsp_dump_code(code, size, crc);
}

void dsp_ucode_prepare_boot(dsp_ucode_t *ucode, u32 mail)
{
   dsp_next_ucode_t *const next = &ucode->next_ucode;
   const u8 *code;
   u32 crc;

   switch (ucode->next_ucode_steps)
   {
   case 0:
      next->mram_dest_addr = mail;
      break;
   case 1:
      next->mram_size = mail & 0xffff;
      break;
   case 2:
      next->mram_dram_addr = mail & 0xffff;
      break;
   case 3:
      next->iram_mram_addr = mail;
      break;
   case 4:
      next->iram_size = mail & 0xffff;
      break;
   case 5:
      next->iram_dest = mail & 0xffff;
      break;
   case 6:
      next->iram_startpc = mail & 0xffff;
      break;
   case 7:
      next->dram_mram_addr = mail;
      break;
   case 8:
      next->dram_size = mail & 0xffff;
      break;
   case 9:
      next->dram_dest = mail & 0xffff;
      break;
   }

   if (++ucode->next_ucode_steps != 10)
      return;
   ucode->next_ucode_steps   = 0;
   ucode->needs_resume_mail  = true;
   ucode->upload_in_progress = false;

   code = mem_get_pointer_for_range(ucode->memory, next->iram_mram_addr, next->iram_size);
   /* code that is not in emulated memory is not booted: the current microcode stays */
   if (!code)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "New ucode at %#010x is not in emulated memory", (unsigned)next->iram_mram_addr);
      return;
   }
   crc = common_hash_ector(code, next->iram_size);
   dsp_ucode_dump(code, next->iram_size, crc);

   if (next->mram_size)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "Trying to boot new ucode with DRAM download - not implemented");
   if (next->dram_size)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "Trying to boot new ucode with DRAM upload - not implemented");

   dsp_hle_swap_ucode(ucode->hle, crc);
}

void dsp_ucode_do_state_shared(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   pointer_wrap_do_bool(p, &ucode->upload_in_progress);
   POINTER_WRAP_DO(p, ucode->next_ucode);
   POINTER_WRAP_DO(p, ucode->next_ucode_steps);
   pointer_wrap_do_bool(p, &ucode->needs_resume_mail);
}

/* ---- The DSP's own ROM, which boots the others */

typedef struct rom_ucode
{
   dsp_ucode_t base;
   struct
   {
      u32 ram_address;
      u32 length;
      u32 imem_address;
      u32 dmem_length;
      u32 start_pc;
   } boot; /* saved whole in states */
   int boot_task_num_steps; /* only saved in states */
   u32 next_parameter;
} rom_ucode_t;

static void rom_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, 0x8071FEED, false, 0);
}

static void rom_boot(rom_ucode_t *rom)
{
   const u8 *const code =
         mem_get_pointer_for_range(rom->base.memory, rom->boot.ram_address, rom->boot.length);
   u32 crc;
   /* code that is not in emulated memory is not booted: the ROM microcode stays */
   if (!code)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "Ucode at %#010x is not in emulated memory", (unsigned)rom->boot.ram_address);
      return;
   }
   crc = common_hash_ector(code, rom->boot.length);
   dsp_ucode_dump(code, rom->boot.length, crc);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
         "Booting ucode %08x: %#x bytes at %#010x to %#06x, from %#06x, with %#x of data",
         (unsigned)crc, (unsigned)rom->boot.length, (unsigned)rom->boot.ram_address,
         (unsigned)rom->boot.imem_address, (unsigned)rom->boot.start_pc,
         (unsigned)rom->boot.dmem_length);

   dsp_hle_set_ucode(rom->base.hle, crc);
}

static void rom_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   rom_ucode_t *const rom = (rom_ucode_t*)ucode;

   switch (rom->next_parameter)
   {
   case 0:
      /* the parameters come after the names they have */
      if ((mail & 0xFFFF0000) == 0x80F30000)
         rom->next_parameter = mail;
      else
         dsp_mail_push(ucode->mail_handler, 0xFEEE0000 | (mail & 0xFFFF), false, 0);
      return;
   case 0x80F3A001:
      rom->boot.ram_address = mail;
      break;
   case 0x80F3A002:
      rom->boot.length = mail & 0xffff;
      break;
   case 0x80F3B002:
      rom->boot.dmem_length = mail & 0xffff;
      break;
   case 0x80F3C002:
      rom->boot.imem_address = mail & 0xffff;
      break;
   case 0x80F3D001:
      rom->boot.start_pc = mail & 0xffff;
      /* where it does not boot, this one goes on with the next parameter */
      rom->next_parameter = 0;
      rom_boot(rom);
      return; /* the ucode may be gone */
   }
   rom->next_parameter = 0;
}

static void rom_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   rom_ucode_t *const rom = (rom_ucode_t*)ucode;
   POINTER_WRAP_DO(p, rom->boot);
   POINTER_WRAP_DO(p, rom->boot_task_num_steps);
   POINTER_WRAP_DO(p, rom->next_parameter);
   dsp_ucode_do_state_shared(ucode, p);
}

static const dsp_ucode_ops_t dsp_ucode_rom = {
      sizeof(rom_ucode_t), NULL, rom_initialize, rom_handle_mail, NULL, rom_do_state};

/* ---- The one that initializes the audio system */

static void init_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, 0x80544348, false, 0);
}

static void init_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   (void)ucode;
   (void)mail;
}

static void init_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   /* it launches no other, so there is nothing shared to save */
   (void)ucode;
   (void)p;
}

static const dsp_ucode_ops_t dsp_ucode_init = {
      sizeof(dsp_ucode_t), NULL, init_initialize, init_handle_mail, NULL, init_do_state};

/* ---- The one that unlocks memory cards */

typedef struct card_ucode
{
   dsp_ucode_t base;
   u32 state; /* only saved in states */
} card_ucode_t;

static void card_initialize(dsp_ucode_t *ucode)
{
   dsp_mail_push(ucode->mail_handler, DSP_INIT, false, 0);
}

static void card_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   if (mail != 0xFF000000) /* unlock card */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "CARDUCode - unknown command: %x", (unsigned)mail);

   dsp_mail_push(ucode->mail_handler, DSP_DONE, false, 0);
   dsp_hle_set_ucode(ucode->hle, UCODE_ROM);
}

static void card_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   dsp_ucode_do_state_shared(ucode, p);
   POINTER_WRAP_DO(p, ((card_ucode_t*)ucode)->state);
}

static const dsp_ucode_ops_t dsp_ucode_card = {sizeof(card_ucode_t), NULL, card_initialize,
      card_handle_mail, dsp_ucode_update_interrupt, card_do_state};

/* ---- Which one it is */

typedef struct ucode_version
{
   u32 crc;
   const dsp_ucode_ops_t *ops;
} ucode_version_t;

static const ucode_version_t s_versions[] = {
      {UCODE_ROM, &dsp_ucode_rom},
      {UCODE_INIT_AUDIO_SYSTEM, &dsp_ucode_init},
      {0x65d6cc6f, &dsp_ucode_card},
      {0xdd7e72d5, &dsp_ucode_gba},

      {0x3ad3b7ac, &dsp_ucode_ax},
      {0x3daf59b9, &dsp_ucode_ax},
      {0x4e8a8b21, &dsp_ucode_ax},
      {0x07f88145, &dsp_ucode_ax},
      {0xe2136399, &dsp_ucode_ax},
      {0x3389a79e, &dsp_ucode_ax}, /* on the Wii */

      /* each with what it does differently in Zelda.c */
      {0x86840740, &dsp_ucode_zelda},
      {0x6ca33a6d, &dsp_ucode_zelda},
      {0xd643001f, &dsp_ucode_zelda},
      {0x6ba3b3ea, &dsp_ucode_zelda},
      {0x24b22038, &dsp_ucode_zelda},
      {0x2fcdf1ec, &dsp_ucode_zelda},
      {0xdf059f68, &dsp_ucode_zelda},
      {0x4be6a5cb, &dsp_ucode_zelda},
      {0x267fd05a, &dsp_ucode_zelda},
      {0x42f64ac4, &dsp_ucode_zelda},
      {0x56d36052, &dsp_ucode_zelda},
      {0x6c3f6f94, &dsp_ucode_zelda},
      {0xb7eb9a9c, &dsp_ucode_zelda},
      {0xeaeb38cc, &dsp_ucode_zelda},

      {0x2ea36ce6, &dsp_ucode_axwii},
      {0x5ef56da3, &dsp_ucode_axwii},
      {0x347112ba, &dsp_ucode_axwii},
      {0xfa450138, &dsp_ucode_axwii},
      {0xadbc06bd, &dsp_ucode_axwii},
      {0x4cc52064, &dsp_ucode_axwii},
      {0xd9c4bf34, &dsp_ucode_axwii},
      {0x7699af32, &dsp_ucode_axwii},

      {ASND_2008, &dsp_ucode_asnd},
      {ASND_2009, &dsp_ucode_asnd},
      {ASND_2011, &dsp_ucode_asnd},
      {ASND_2020, &dsp_ucode_asnd},
      {ASND_2020_PAD, &dsp_ucode_asnd},
      {ASND_DESERT_BUS_2011, &dsp_ucode_asnd},
      {ASND_DESERT_BUS_2012, &dsp_ucode_asnd},
      {ASND_2024, &dsp_ucode_asnd},
      {ASND_2024_PAD, &dsp_ucode_asnd},

      {AESND_2010, &dsp_ucode_aesnd},
      {AESND_2012, &dsp_ucode_aesnd},
      {AESND_EDUKE32, &dsp_ucode_aesnd},
      {AESND_2020, &dsp_ucode_aesnd},
      {AESND_2020_PAD, &dsp_ucode_aesnd},
      {AESND_2022_PAD, &dsp_ucode_aesnd},
      {AESND_2023, &dsp_ucode_aesnd},
};

size_t dsp_ucode_storage_size(void)
{
   size_t size = 0;
   size_t i;
   for (i = 0; i < ARRAY_SIZE(s_versions); i++)
      size = MAX(size, s_versions[i].ops->size);
   /* one behind another, each is as aligned as the first */
   return (size + 15) & ~(size_t)15;
}

dsp_ucode_t *dsp_ucode_build(void *storage, u32 crc, dsp_hle_t *hle, bool wii)
{
   dsp_ucode_t *const ucode   = (dsp_ucode_t*)storage;
   const dsp_ucode_ops_t *ops = NULL;
   size_t i;

   if (crc == UCODE_NULL)
      return NULL;
   for (i = 0; i < ARRAY_SIZE(s_versions) && !ops; i++)
   {
      if (s_versions[i].crc == crc)
         ops = s_versions[i].ops;
   }
   if (!ops)
   {
      ops = wii ? &dsp_ucode_axwii : &dsp_ucode_ax;
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "This title might be incompatible with DSP HLE emulation. Try using LLE if this "
            "is homebrew.\n\n"
            "Unknown ucode (CRC = %08x) - forcing %s.",
            (unsigned)crc, wii ? "AXWii" : "AX");
   }

   memset(ucode, 0, ops->size);
   ucode->ops          = ops;
   ucode->hle          = hle;
   ucode->mail_handler = dsp_hle_mail_handler(hle);
   ucode->memory       = core_system_memory((core_system_t*)hle->system);
   ucode->crc          = crc;
   if (ops->construct)
      ops->construct(ucode);
   return ucode;
}

/* ---- For DSPHLE.c */

void dsp_ucode_initialize(dsp_ucode_t *ucode)
{
   ucode->ops->initialize(ucode);
}

void dsp_ucode_handle_mail(dsp_ucode_t *ucode, u32 mail)
{
   ucode->ops->handle_mail(ucode, mail);
}

void dsp_ucode_update(dsp_ucode_t *ucode)
{
   if (ucode->ops->update)
      ucode->ops->update(ucode);
}

u32 dsp_ucode_crc(const dsp_ucode_t *ucode)
{
   return ucode ? ucode->crc : UCODE_NULL;
}

void dsp_ucode_do_state(dsp_ucode_t *ucode, struct pointer_wrap *p)
{
   ucode->ops->do_state(ucode, p);
}
