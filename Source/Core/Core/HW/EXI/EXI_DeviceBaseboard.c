/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceBaseboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/ConfigManager.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/MemmapC.h"

#define BB_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__
#define BB_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
/* Compiled out of a release build */
#define BB_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

/* The commands */
#define BB_BACKUP_OFFSET_SET 0x01
#define BB_BACKUP_WRITE 0x02
#define BB_BACKUP_READ 0x03
#define BB_DMA_OFFSET_LENGTH_SET 0x05
#define BB_READ_ISR 0x82
#define BB_WRITE_ISR 0x83
#define BB_READ_IMR 0x86
#define BB_WRITE_IMR 0x87
#define BB_WRITE_LANCNT 0xff

/* The two copies of the settings at the start of the backup memory, each with its checksum before
 * what that is of */
#define SETTINGS_SIZE 0x200
#define SETTINGS_CHECKSUM 0x0a
#define SETTINGS_DATA 0x0c
#define SETTINGS_FIRMWARE 0x12
#define SETTINGS_DATA_SIZE 0x1f4

typedef struct exi_baseboard
{
   exi_device_t base;
   RFILE *backup;
   u32 position;
   u16 backup_offset;
   u8 command[4];
} exi_baseboard_t;

static u32 s_irq_timer;
static u32 s_irq_status;
static bool s_interrupt_set;

void exi_baseboard_raise_interrupt(core_system_t *system, u32 status)
{
   s_interrupt_set = true;
   s_irq_timer     = 0;
   s_irq_status    = status;
   exi_update_interrupts(core_system_exi(system));
}

static void baseboard_update_firmware(RFILE *backup)
{
   u8 data[2 * SETTINGS_SIZE];
   int copy;

   if (rfile_size(backup) < sizeof(data)
         || !rfile_seek(backup, 0, RETRO_VFS_SEEK_POSITION_START)
         || !rfile_read(backup, data, sizeof(data)))
      return;

   for (copy = 0; copy < 2; copy++)
   {
      u8 *const settings = data + copy * SETTINGS_SIZE;
      u32 checksum       = 0;
      u32 i;
      common_write_be16(settings + SETTINGS_FIRMWARE, 0x0317);
      for (i = 0; i < SETTINGS_DATA_SIZE; i++)
         checksum += settings[SETTINGS_DATA + i];
      common_write_be16(settings + SETTINGS_CHECKSUM, (u16)checksum);
   }

   rfile_seek(backup, 0, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(backup, data, sizeof(data));
   rfile_flush(backup);
}

exi_device_t *exi_baseboard_new(void)
{
   exi_baseboard_t *const bb = (exi_baseboard_t*)calloc(1, sizeof(*bb));
   const char *const folder  = common_file_user_path(D_TRIUSER_IDX);
   const size_t path_size    = PATH_MAX_LENGTH;
   char *const path          = (char*)malloc(path_size);
   char game_id[CORE_GAME_ID_SIZE];
   am_game_type_t game_type;

   if (!bb || !path)
      abort();
   bb->base.device_class = EXI_CLASS_BASEBOARD;

   core_config_game_id(game_id, sizeof(game_id));
   snprintf(path, path_size, "%stribackup_%s.bin", folder, game_id);
   bb->backup = rfile_open(path, "rb+");
   if (!bb->backup)
      bb->backup = rfile_open(path, "wb+");

   /* Some games share the same ID Client/Server */
   if (!bb->backup)
   {
      common_msg_alert(BB_ALERT, "Failed to open %s\nFile might be in use.", path);
      srand((unsigned)frame_clock_time_us());
      snprintf(path, path_size, "%stribackup_tmp_%d%s.bin", folder, rand(), game_id);
      bb->backup = rfile_open(path, "wb+");
   }
   free(path);

   /* These want a higher version of the firmware than the backup memory starts with */
   game_type = am_mediaboard_game_type();
   if (game_type == AM_GAME_VIRTUA_STRIKER_4 || game_type == AM_GAME_GEKITOU_PRO_YAKYUU)
      baseboard_update_firmware(bb->backup);
   return &bb->base;
}

void exi_baseboard_free(exi_device_t *device)
{
   exi_baseboard_t *const bb = (exi_baseboard_t*)device;
   rfile_close(bb->backup);
   free(bb);
}

void exi_baseboard_set_cs(exi_device_t *device, u32 cs)
{
   if (BB_HAS_DEBUG)
      common_log(BB_LOG(COMMON_LOG_LDEBUG), "AM-BB: ChipSelect=%u", cs);
   if (cs)
      ((exi_baseboard_t*)device)->position = 0;
}

bool exi_baseboard_is_interrupt_set(exi_device_t *device)
{
   (void)device;
   if (!s_interrupt_set)
      return false;
   if (BB_HAS_DEBUG)
      common_log(BB_LOG(COMMON_LOG_LDEBUG), "AM-BB: IRQ");
   if (++s_irq_timer > 12)
      s_interrupt_set = false;
   return true;
}

/* The memory a DMA is to or from, or NULL */
static u8 *baseboard_dma_memory(exi_device_t *device, const char *what, u32 address, u32 size)
{
   size_t room;
   u8 *const data = mem_get_pointer_and_size(core_system_memory(device->system), address, &room);
   if (room < size || !data)
   {
      common_log(BB_LOG(COMMON_LOG_LERROR),
            "AM-BB: Backup DMA %s overflow: address=0x%08x, length=%u, span=%lu", what, address,
            size, (unsigned long)room);
      return NULL;
   }
   common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: Backup DMA %s: %08x %x", what, address,
         size);
   return data;
}

void exi_baseboard_dma_write(exi_device_t *device, u32 address, u32 size)
{
   exi_baseboard_t *const bb = (exi_baseboard_t*)device;
   const u8 *const data      = baseboard_dma_memory(device, "Write", address, size);
   if (!data)
      return;
   rfile_seek(bb->backup, bb->backup_offset, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(bb->backup, data, size);
   rfile_flush(bb->backup);
}

void exi_baseboard_dma_read(exi_device_t *device, u32 address, u32 size)
{
   exi_baseboard_t *const bb = (exi_baseboard_t*)device;
   u8 *const data            = baseboard_dma_memory(device, "Read", address, size);
   if (!data)
      return;
   rfile_seek(bb->backup, bb->backup_offset, RETRO_VFS_SEEK_POSITION_START);
   rfile_read(bb->backup, data, size);
}

static void baseboard_check_command(const u8 *command)
{
   u32 checksum = ((u32)command[0] << 24) | ((u32)command[1] << 16) | ((u32)command[2] << 8);
   u32 bit      = 0x80000000u;
   u32 check    = 0x8d800000u;

   while (bit >= 0x100)
   {
      if (checksum & bit)
         checksum ^= check;
      check >>= 1;
      bit   >>= 1;
   }

   if (command[3] != (checksum & 0xff))
      common_log(BB_LOG(COMMON_LOG_LDEBUG), "AM-BB: cs: %02x, w: %02x", (unsigned)command[3],
            checksum & 0xff);
}

/* The command is whole: what it does, and the byte that answers it */
static u8 baseboard_run_command(exi_baseboard_t *bb)
{
   const u8 *const command = bb->command;
   const unsigned arg_1    = command[1];
   const unsigned arg_2    = command[2];

   switch (command[0])
   {
      case BB_BACKUP_OFFSET_SET:
         bb->backup_offset = (u16)((arg_1 << 8) | arg_2);
         rfile_seek(bb->backup, bb->backup_offset, RETRO_VFS_SEEK_POSITION_START);
         return 0x01;
      case BB_BACKUP_WRITE:
         rfile_write(bb->backup, &command[1], 1);
         rfile_flush(bb->backup);
         return 0x01;
      case BB_BACKUP_READ:
         return 0x01;
      case BB_DMA_OFFSET_LENGTH_SET:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: DMAOffsetLengthSet :%04x %02x",
               (arg_1 << 8) | arg_2, (unsigned)command[3]);
         return 0x01;
      case BB_READ_ISR:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: ReadISR  :%02x %02x:%02x %02x",
               arg_1, arg_2, 4u, s_irq_status);
         return 0x04;
      case BB_WRITE_ISR:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: WriteISR :%02x %02x", arg_1,
               arg_2);
         s_irq_status &= ~arg_2;
         return 0x04;
      case BB_READ_IMR:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: ReadIMR  :%02x %02x", arg_1,
               arg_2);
         return 0x04;
      case BB_WRITE_IMR:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: WriteIMR :%02x %02x", arg_1,
               arg_2);
         return 0x04;
      case BB_WRITE_LANCNT:
         common_log(BB_LOG(COMMON_LOG_LNOTICE), "AM-BB: COMMAND: WriteLANCNT :%02x %02x", arg_1,
               arg_2);
         if (arg_1 == 0 && arg_2 == 0)
         {
            s_interrupt_set = true;
            s_irq_timer     = 0;
            s_irq_status    = 0x02;
         }
         else if (arg_1 == 2 && arg_2 == 1)
            s_irq_status = 0;
         return 0x08;
      default:
         common_log(BB_LOG(COMMON_LOG_LERROR), "AM-BB: COMMAND: %02x %02x %02x",
               (unsigned)command[0], arg_1, arg_2);
         return 0x04;
   }
}

/* The bytes after that one */
static void baseboard_answer(exi_baseboard_t *bb, u8 *byte)
{
   switch (bb->command[0])
   {
      /* 1 byte out */
      case BB_BACKUP_READ:
         rfile_read(bb->backup, byte, 1);
         break;
      case BB_DMA_OFFSET_LENGTH_SET:
         *byte = 0x01;
         break;
      /* 2 bytes out */
      case BB_READ_ISR:
         if (bb->position == 6)
         {
            *byte           = (u8)s_irq_status;
            s_interrupt_set = false;
         }
         else
            *byte = 0x04;
         break;
      case BB_READ_IMR:
         if (bb->position == 5)
            *byte = 0xff;
         else if (bb->position == 6)
            *byte = 0x81;
         break;
      default:
         common_log(BB_LOG(COMMON_LOG_LERROR), "Unknown AM-BB command: %02x",
               (unsigned)bb->command[0]);
         break;
   }
}

void exi_baseboard_transfer_byte(exi_device_t *device, u8 *byte)
{
   static const u8 serial_id[4] = { 0x06, 0x04, 0x10, 0x00 };
   exi_baseboard_t *const bb    = (exi_baseboard_t*)device;

   if (BB_HAS_DEBUG)
      common_log(BB_LOG(COMMON_LOG_LDEBUG), "AM-BB: > %02x", (unsigned)*byte);

   if (bb->position < 4)
   {
      bb->command[bb->position] = *byte;
      *byte = 0xff;
   }

   if (bb->position >= 2 && bb->command[0] == 0 && bb->command[1] == 0)
      *byte = serial_id[(bb->position - 2) & 3];
   else if (bb->position == 3)
   {
      if (BB_HAS_DEBUG)
         baseboard_check_command(bb->command);
   }
   else if (bb->position == 4)
      *byte = baseboard_run_command(bb);
   else if (bb->position > 4)
      baseboard_answer(bb, byte);

   if (BB_HAS_DEBUG)
      common_log(BB_LOG(COMMON_LOG_LDEBUG), "AM-BB < %02x", (unsigned)*byte);
   bb->position++;
}

void exi_baseboard_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_baseboard_t *const bb = (exi_baseboard_t*)device;
   POINTER_WRAP_DO(p, bb->position);
   pointer_wrap_do_bool(p, &s_interrupt_set);
   POINTER_WRAP_DO(p, bb->command);
}
