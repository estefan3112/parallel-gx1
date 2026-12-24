/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCMEMCARD_GCMEMCARD_H
#define CORE_HW_GCMEMCARD_GCMEMCARD_H

/* What is on a GameCube memory card, and the cards that can be in a slot */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Swap.h"
#include "Core/HW/EXI/EXI_Types.h"
#include "Core/HW/Sram.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* A block, what is erased at a time, in bytes */
#define MEMCARD_BLOCK_SIZE 0x2000u
/* The blocks in a megabit of data */
#define MEMCARD_MBIT_BLOCKS 16u
/* The first blocks are the system's: the header, two directories, two block maps */
#define MEMCARD_SYSTEM_BLOCKS 5u
/* The blocks of the largest card */
#define MEMCARD_MAX_BLOCKS 2048u
/* The most saves on a card */
#define MEMCARD_DIRLEN 127u
/* An entry of the directory, in bytes, and the most of a save's name and of a comment */
#define MEMCARD_DENTRY_SIZE 0x40u
#define MEMCARD_DENTRY_STRLEN 0x20u
/* The entries of a block map */
#define MEMCARD_BAT_SIZE 0xffbu

/* The sizes a card can have, in megabits, by their free blocks */
#define MEMCARD_MBITS_59 0x04u
#define MEMCARD_MBITS_123 0x08u
#define MEMCARD_MBITS_251 0x10u
#define MEMCARD_MBITS_507 0x20u
#define MEMCARD_MBITS_1019 0x40u
#define MEMCARD_MBITS_2043 0x80u

#define MEMCARD_FREE_BLOCKS(size_mbits) \
   ((u32)(size_mbits) * MEMCARD_MBIT_BLOCKS - MEMCARD_SYSTEM_BLOCKS)

#pragma pack(push, 1)

/* All that a header is made from. What libogc calls the serial are the first 0x20 bytes, up to
 * and with dtv_status. */
typedef struct memcard_header_data
{
   u8 serial[12];
   common_be64_t format_time;    /* 0x0c: an OSTime */
   u32 sram_bias;                /* 0x14: at the time of the format, as the language */
   common_be32_t sram_language;  /* 0x18 */
   u32 dtv_status;               /* 0x1c: the VI's register 0xCC00206E */
   common_be16_t device_id;      /* 0x20: 0 if formatted in slot A, 1 in slot B */
   common_be16_t size_mbits;     /* 0x22 */
   common_be16_t encoding;       /* 0x24: 0 Windows-1252, 1 Shift JIS */
} memcard_header_data_t;

typedef struct memcard_header
{
   memcard_header_data_t data;
   u8 unused_1[468];             /* 0x26: 0xff, as all that is unused */
   u16 update_counter;           /* 0x1fa: probably unused */
   u16 checksum;                 /* 0x1fc */
   u16 checksum_inv;             /* 0x1fe */
   u8 unused_2[7680];            /* 0x200 */
} memcard_header_t;

/* A save, as the directory has it; it starts a .gci file too */
typedef struct memcard_dentry
{
   u8 gamecode[4];               /* 0xff in all of it where there is no save */
   u8 makercode[2];
   u8 unused_1;                  /* 0x06: 0xff */
   /* 0x07: the banner's format in the first two bits (1 is CI8, 2 is RGB5A3, else there is
    * none), and in the third whether the icon's frames go back and forth */
   u8 banner_and_icon_flags;
   u8 filename[MEMCARD_DENTRY_STRLEN]; /* 0x08 */
   common_be32_t modification_time; /* 0x28: in seconds since 2000 */
   common_be32_t image_offset;   /* 0x2c */
   /* 0x30: two bits for each of the icon's frames: 0 none, 1 CI8 with the palette they share after
    * the last, 2 RGB5A3, 3 CI8 with its own palette after it */
   common_be16_t icon_format;
   /* 0x32: two bits for each: 0 none, 1 to 3 for 4, 8 and 12 frames */
   common_be16_t animation_speed;
   u8 file_permissions;          /* 0x34: bit 4 no move, 3 no copy, 2 public */
   u8 copy_counter;
   common_be16_t first_block;    /* 0x36: 0 is the card's first */
   common_be16_t block_count;    /* 0x38 */
   u8 unused_2[2];               /* 0x3a: 0xff */
   common_be32_t comments_address; /* 0x3c: in the save's data */
} memcard_dentry_t;

/* The card has two of these and two of the block maps, and the one with the higher update counter,
 * as a signed number, counts */
typedef struct memcard_directory
{
   memcard_dentry_t entries[MEMCARD_DIRLEN];
   u8 padding[0x3a];             /* 0x1fc0: 0xff */
   common_be16_t update_counter; /* 0x1ffa */
   u16 checksum;
   u16 checksum_inv;
} memcard_directory_t;

typedef struct memcard_bat
{
   u16 checksum;
   u16 checksum_inv;
   common_be16_t update_counter;
   common_be16_t free_blocks;
   common_be16_t last_allocated_block;
   /* For each block after the system's the one that follows it in its save, 0xffff for a last one,
    * 0 for a free one */
   common_be16_t map[MEMCARD_BAT_SIZE];
} memcard_bat_t;

#pragma pack(pop)

#define MEMCARD_DENTRY_IS_FREE(entry) \
   (((entry)->gamecode[0] & (entry)->gamecode[1] & (entry)->gamecode[2] & (entry)->gamecode[3]) \
      == 0xff)

/* As a card's update counters compare */
#define MEMCARD_COUNTER(block) ((s16)common_be16_get((block)->update_counter))

/* By the console's own way to format a card: what it checks the header with */
void memcard_header_data_init(memcard_header_data_t *data, const CardFlashId flash_id,
      u16 size_mbits, bool shift_jis, u32 rtc_bias, u32 sram_language, u64 format_time);

/* A block of a card without saves, made where it is */
void memcard_header_format(memcard_header_t *header, const memcard_header_data_t *data);
void memcard_directory_format(memcard_directory_t *directory);
void memcard_bat_format(memcard_bat_t *bat, u16 size_mbits);
/* The five of them at the start of a card */
void memcard_format(u8 *card, const memcard_header_data_t *data);

/* After a change to the block */
void memcard_directory_fix_checksums(memcard_directory_t *directory);
void memcard_bat_fix_checksums(memcard_bat_t *bat);

/* The block after this one in its save, 0xffff for the last; 0 for a free one, or none of a
 * save's */
u16 memcard_bat_next(const memcard_bat_t *bat, u16 block);
/* The first of count blocks in a row, theirs from here on, or 0xffff when there are not as many.
 * The checksums are left to fix. */
u16 memcard_bat_assign(memcard_bat_t *bat, u16 count);

/* Some games' system files are locked to the card they are on: such a save's data, blocks blocks
 * at data, is made one of the card with this header. Any other is left as it is. */
void memcard_lock_save(const memcard_header_t *header, const memcard_dentry_t *entry, u8 *data,
      u32 blocks);

/* A whole card in memory, lent: data stays where it is and its owner's */
typedef struct memcard_image
{
   const u8 *data;
   const memcard_directory_t *directory; /* the ones in use */
   const memcard_bat_t *bat;
   u32 blocks;
} memcard_image_t;

/* False for what is no card, or a damaged one as the console tells them */
bool memcard_image_open(memcard_image_t *image, const u8 *data, u64 size);
/* The entry of a save all of whose blocks are on the card, NULL where there is none */
const memcard_dentry_t *memcard_image_save(const memcard_image_t *image, u32 index);

/* A card in a slot: one in a file (GCMemcardRaw.h) or a folder of saves (GCMemcardDirectory.h),
 * whose own struct starts with this one. The calls are the CPU thread's. */
typedef struct memory_card
{
   exi_slot_t slot;
   u16 size_mbits; /* what the card says it is */
   bool is_folder;
} memory_card_t;

/* length bytes at an address of the card; past its end nothing is read or written */
void memory_card_read(memory_card_t *card, u32 address, u32 length, u8 *dest);
void memory_card_write(memory_card_t *card, u32 address, u32 length, const u8 *src);
/* 0xff to the block at the address, or to all of the card */
void memory_card_clear_block(memory_card_t *card, u32 address);
void memory_card_clear_all(memory_card_t *card);
void memory_card_do_state(memory_card_t *card, struct pointer_wrap *p);
/* Writes what is left to write first */
void memory_card_free(memory_card_t *card);

RETRO_END_DECLS

#endif
