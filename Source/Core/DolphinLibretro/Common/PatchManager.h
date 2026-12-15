/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_PATCHMANAGER_H
#define DOLPHIN_LIBRETRO_PATCHMANAGER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The patch draws the game 16:9, so its picture goes out widescreen */
#define PATCH_MANAGER_WIDESCREEN 1u
/* The patch has the game do more each frame than the console's CPU has time for: the emulated
 * CPU's clock is 200% where its rate is left on Auto */
#define PATCH_MANAGER_FAST_CPU 2u
/* The patch has the game draw more each frame than the console's GPU has time for: where the
 * emulated GPU's time is counted, on one core, its clock is 200% */
#define PATCH_MANAGER_FAST_GPU 4u
/* The patch has the game do a frame's drawing once for each of the console's fields: the
 * emulated CPU's clock, left on Auto, is 100% for each field of the game's frame, 200% at
 * 60 fields a second */
#define PATCH_MANAGER_FIELD_CPU 8u
/* The patch has the game's reads of the disc done by the core at once, from the disc image,
 * in the call (Fast I/O): its writes call the game's trap, which the core sets while the patch
 * is on */
#define PATCH_MANAGER_IMAGE_READ 16u

/* The free memory below a GameCube executable, where a patch keeps code of its own: the
 * gaps between the exception vectors and the vectors the console has none for, then where
 * Gecko codes go */
#define PATCH_MANAGER_LOW_MEMORY_BEGIN 0x80000100u
#define PATCH_MANAGER_GECKO_BEGIN 0x80001800u
#define PATCH_MANAGER_LOW_MEMORY_END 0x80003000u

/* The memory above G4BE08's heap, which the game ends at 0x817F4000 and the OS's arena only
 * at 0x817FA460: nothing is ever made there, and a patch keeps more code of its own there,
 * written as the memory below the executable is */
#define PATCH_MANAGER_HIGH_MEMORY_BEGIN 0x817F4000u
#define PATCH_MANAGER_HIGH_MEMORY_END 0x817FA000u

/* One 32-bit write, made only while the address holds the original word:
 * another revision of the game, or a word the game has replaced, is left alone.
 * A write to the free memory below the executable, or to the high memory above, is always
 * made: a savestate taken with an earlier version of the patch gets the current code. */
typedef struct patch_manager_write
{
  uint32_t address;
  uint32_t value;
  uint32_t original;
} patch_manager_write_t;

/* An enhancement the user turns on with its core option, read at boot. Patches that follow
 * one another with one key are one option, named and described by the first: each is on with
 * its own value of it, "enabled" where value is NULL, which the frontend shows as
 * value_label where that is not NULL. */
typedef struct patch_manager_patch
{
  const patch_manager_write_t *writes;
  const char *key;
  const char *label;
  const char *info;
  unsigned num_writes;
  unsigned flags;
  const char *value;
  const char *value_label;
  /* The console's fields a second the patch is made for, 0 for its own 60 */
  unsigned fields;
} patch_manager_patch_t;

/* A game's trap: a word in memory the game leaves alone, which a game's patch calls in place of
 * the game's own read of the disc, and the core sets to call the game's routine with the
 * registers and the return address, there and then. The word branches to the game's own read,
 * so that where the trap is not set (a savestate taken with the patch on, loaded with it off)
 * the game reads the disc itself. The routine returns where the game goes on. */
typedef uint32_t (*patch_manager_trap_t)(uint32_t *gpr, uint32_t lr);

typedef struct patch_manager_game
{
  const patch_manager_patch_t *patches;
  const char *game_id;
  unsigned num_patches;
  uint32_t trap;
  patch_manager_trap_t trap_call;
} patch_manager_game_t;

/* The built-in patches of the game with this six-character ID, NULL when it has none */
const patch_manager_game_t *patch_manager_find(const char *game_id);

/* The patches of game turned on, bit n for its patch n, chosen on the main thread before the
 * game boots; game NULL for none */
void patch_manager_select(const patch_manager_game_t *game, uint32_t enabled);

/* The patches turned on for the game with this ID, 0 for another game */
uint32_t patch_manager_selected(const char *game_id, const patch_manager_game_t **game);

/* The emulated CPU's clock, 1 for 100%: clock, the core option's rate, or with 0 for Auto the
 * rate the patches turned on need */
double patch_manager_cpu_clock(double clock);

/* How many times the console's own fields a second the patches turned on need: 1 for none */
double patch_manager_field_rate(void);

/* The emulated GPU's clock the patches turned on need, 1 for 100%: what a patch that draws
 * more needs, for each field the display shows of the console's own */
double patch_manager_gpu_clock(void);

/* The address of the trap of the game with this ID, which the core then sets, where the
 * patches turned on call it (PATCH_MANAGER_IMAGE_READ); else 0 */
uint32_t patch_manager_trap_address(const char *game_id);

/* The trap, on the CPU thread: the selected game's routine. gpr is the CPU's 32 general
 * registers, read and written, lr its link register. Returns where the CPU goes on: the read
 * done, past it; else the game's own routine, with every register as it was. Every decision
 * is made from the emulated machine's state alone, so that the same game run twice takes the
 * same path. */
uint32_t patch_manager_trap(uint32_t *gpr, uint32_t lr);

/* The core's, for the trap. A word of emulated memory as the CPU sees it (through its data
 * cache), at an address the caller knows to be in main memory */
uint32_t patch_manager_read32(uint32_t address);
void patch_manager_write32(uint32_t address, uint32_t value);
/* Main memory at a CPU address, or ARAM at an ARAM address, for length bytes, to be written
 * straight; NULL where the range is not all there */
uint8_t *patch_manager_main_ram(uint32_t address, uint32_t length);
uint8_t *patch_manager_aram(uint32_t address, uint32_t length);
/* Main memory written straight: the CPU's data cache, where it is emulated, forgets the range */
void patch_manager_main_ram_written(uint32_t address, uint32_t length);
/* Length bytes from offset of the GameCube disc in the drive, an image, into to, in the call;
 * 0 where there is no disc or the read fails */
int patch_manager_read_image(uint8_t *to, uint64_t offset, uint32_t length);

/* Where the code of the patches turned on for the game begins in the memory Gecko codes go
 * in, which they fill from the other end; 0 when the patches keep none there */
uint32_t patch_manager_low_memory(const char *game_id);

#ifdef __cplusplus
}
#endif

#endif
