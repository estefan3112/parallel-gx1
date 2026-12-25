/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Shaders made ahead: the stages every game draws with - the ubershaders,
 * and those of copies, conversions and the picture shown - as deko3d
 * modules (DKSH), one set for the Switch and another for the Switch 2,
 * whose GPUs run different code. Tools/deko3d/bake.sh makes them, by the
 * core's own generators; a stage is found by the SPIR-V it is made of, so
 * one whose generator has changed since is not, and is compiled. */

#ifndef VIDEOBACKENDS_DEKO3D_DKBAKED_H
#define VIDEOBACKENDS_DEKO3D_DKBAKED_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The name a stage's SPIR-V goes by */
uint64_t deko_baked_key(const uint32_t *words, size_t n);

/* What Tools/deko3d/bake.c writes: s_groups, the stages by the settings that draw with them, each
 * group a Zstandard frame in s_packed, and s_entries, every stage in the order
 * of its key, with where in its unpacked group its module is. */
struct baked_group
{
   uint32_t packed, packed_size;
   uint32_t size;
};

struct baked_entry
{
   uint32_t key_hi, key_lo;
   uint32_t group;
   uint32_t offset, size;
};

/* The module of a stage, valid until deko_baked_free; NULL for one that is
 * not among them, or without the memory to unpack it. From any thread. */
const uint8_t *deko_baked_find(const uint32_t *words, size_t n, size_t *size);

/* Gives the unpacked ones back, with nobody asking for one */
void deko_baked_free(void);

RETRO_END_DECLS

#endif
