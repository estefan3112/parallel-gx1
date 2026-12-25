/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* A texture as the game set a texture unit up for it, and its name in a texture pack */
#ifndef VIDEOCOMMON_TEXTURE_INFO_H
#define VIDEOCOMMON_TEXTURE_INFO_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/TexBytes.h"

RETRO_BEGIN_DECLS

struct texture_info
{
   /* the first level's bytes from its address on, and the palette's; their ends are the memory's */
   struct tex_bytes data;
   struct tex_bytes tlut;
   /* the two banks, where the game loaded it into texture memory itself */
   struct tex_bytes tmem_even;
   struct tex_bytes tmem_odd;

   u32           stage;
   u32           address;
   TextureFormat format;
   TLUTFormat    tlut_format;

   /* of the first level, in texels: as the game set it, and in whole blocks */
   u32 width;
   u32 height;
   u32 expanded_width;
   u32 expanded_height;
   u32 block_width;
   u32 block_height;
   /* its bytes, and the palette's: 0 without one */
   u32 size;
   u32 palette_size;
   /* the levels past the first that a GPU takes, none after 1x1 */
   u32 mip_count;

   bool from_tmem;
   bool has_mipmaps;
   /* whether the first level and the palette are all in memory */
   bool valid;
};

void texture_info_from_stage(struct texture_info *info, u32 stage);

/* The name in its parts, <base>_<texture><tlut>_<format>, tex1_64x64_m_0123456789abcdef_14 say.
 * Each is empty for a texture that is not valid. */
#define TEXTURE_NAME_PREFIX "tex1_"
struct texture_name
{
   char base[32];
   char texture[20];
   char tlut[20];
   char format[8];
};
/* The longest full name and its terminator */
#define TEXTURE_NAME_SIZE 96

/* Hashes the whole texture */
void texture_info_name(const struct texture_info *info, struct texture_name *name);
/* The whole name into out, of size bytes; empty for none */
void texture_info_full_name(const struct texture_info *info, char *out, size_t size);
void texture_name_join(const struct texture_name *name, char *out, size_t size);

/* The levels past the first, one after the other */
struct texture_mip
{
   const u8 *data;
   u32       level;
   u32       size;
   u32       width;
   u32       height;
   u32       expanded_width;
   u32       expanded_height;
   /* whether it is all in memory */
   bool valid;

   /* what is left behind it: one run, or the banks the levels alternate between */
   struct tex_bytes rest[2];
};

/* The first of them; there are info->mip_count */
void texture_mip_first(struct texture_mip *mip, const struct texture_info *info);
void texture_mip_next(struct texture_mip *mip, const struct texture_info *info);

RETRO_END_DECLS

#endif
