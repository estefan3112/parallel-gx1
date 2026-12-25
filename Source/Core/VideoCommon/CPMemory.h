/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The command processor's registers: how the vertices of a draw are laid out, and where the
 * arrays they index are. */
#ifndef VIDEOCOMMON_CP_MEMORY_H
#define VIDEOCOMMON_CP_MEMORY_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

enum
{
   /* These commands use the high nybble for the command itself, and the lower nybble is an
    * argument.
    * TODO: However, Dolphin's implementation (in LoadCPReg) and YAGCD disagree about what values
    * are valid for the lower nybble. */

   /* YAGCD mentions 0x20 as "?", and does not mention the others
    * Libogc has 0x00 and 0x20, where 0x00 is tied to GX_ClearVCacheMetric and 0x20 related to
    * cpPerfMode. 0x10 may be GX_SetVCacheMetric, but that function is empty. In any case, these all
    * are probably for perf queries, and no title seems to actually need a full implementation. */
   UNKNOWN_00 = 0x00,
   UNKNOWN_10 = 0x10,
   UNKNOWN_20 = 0x20,
   /* YAGCD says 0x30 only; LoadCPReg allows any */
   MATINDEX_A = 0x30,
   /* YAGCD says 0x40 only; LoadCPReg allows any */
   MATINDEX_B = 0x40,
   /* YAGCD says 0x50-0x57 for distinct VCDs; LoadCPReg allows any for a single VCD */
   VCD_LO = 0x50,
   /* YAGCD says 0x60-0x67 for distinct VCDs; LoadCPReg allows any for a single VCD */
   VCD_HI = 0x60,
   /* YAGCD and LoadCPReg both agree that only 0x70-0x77 are valid */
   CP_VAT_REG_A = 0x70,
   /* YAGCD and LoadCPReg both agree that only 0x80-0x87 are valid */
   CP_VAT_REG_B = 0x80,
   /* YAGCD and LoadCPReg both agree that only 0x90-0x97 are valid */
   CP_VAT_REG_C = 0x90,
   /* YAGCD and LoadCPReg agree that 0xa0-0xaf are valid */
   ARRAY_BASE = 0xa0,
   /* YAGCD and LoadCPReg agree that 0xb0-0xbf are valid */
   ARRAY_STRIDE = 0xb0,

   CP_COMMAND_MASK = 0xf0,
   CP_NUM_VAT_REG = 0x08,
   CP_VAT_MASK = 0x07,
   CP_NUM_ARRAYS = 0x10,
   CP_ARRAY_MASK = 0x0f
};

/* Number of arrays related to vertex components (position, normal, color, tex coord): excludes
 * the 4 arrays used for indexed XF loads */
#define NUM_VERTEX_COMPONENT_ARRAYS 12

typedef union TVtxDescLow
{
   struct
   {
      /* false: not present
       * true: present */
      u32 PosMatIdx : 1;
      u32 Tex0MatIdx : 1;
      u32 Tex1MatIdx : 1;
      u32 Tex2MatIdx : 1;
      u32 Tex3MatIdx : 1;
      u32 Tex4MatIdx : 1;
      u32 Tex5MatIdx : 1;
      u32 Tex6MatIdx : 1;
      u32 Tex7MatIdx : 1;
   };

   struct
   {
      u32 : 9;
      VertexComponentFormat Position : 2;
      VertexComponentFormat Normal : 2;
      VertexComponentFormat Color0 : 2;
      VertexComponentFormat Color1 : 2;
   };

   u32 Hex;
} TVtxDescLow;

typedef union TVtxDescHigh
{
   struct
   {
      VertexComponentFormat Tex0Coord : 2;
      VertexComponentFormat Tex1Coord : 2;
      VertexComponentFormat Tex2Coord : 2;
      VertexComponentFormat Tex3Coord : 2;
      VertexComponentFormat Tex4Coord : 2;
      VertexComponentFormat Tex5Coord : 2;
      VertexComponentFormat Tex6Coord : 2;
      VertexComponentFormat Tex7Coord : 2;
   };

   u32 Hex;
} TVtxDescHigh;

typedef struct TVtxDesc
{
   TVtxDescLow low;
   TVtxDescHigh high;
} TVtxDesc;

#define VTX_DESC_COLORS 2
#define VTX_DESC_TEX_COORDS 8

typedef union UVAT_group0
{
   u32 Hex;
   struct
   {
      /* 0:8 */
      CoordComponentCount PosElements : 1;
      ComponentFormat PosFormat : 3;
      u32 PosFrac : 5;
      /* 9:12 */
      NormalComponentCount NormalElements : 1;
      ComponentFormat NormalFormat : 3;
      /* 13:16 */
      ColorComponentCount Color0Elements : 1;
      ColorFormat Color0Comp : 3;
      /* 17:20 */
      ColorComponentCount Color1Elements : 1;
      ColorFormat Color1Comp : 3;
      /* 21:29 */
      TexComponentCount Tex0CoordElements : 1;
      ComponentFormat Tex0CoordFormat : 3;
      u32 Tex0Frac : 5;
      /* 30:31 */
      u32 ByteDequant : 1;
      u32 NormalIndex3 : 1;
   };
} UVAT_group0;

typedef union UVAT_group1
{
   u32 Hex;
   struct
   {
      /* 0:8 */
      TexComponentCount Tex1CoordElements : 1;
      ComponentFormat Tex1CoordFormat : 3;
      u32 Tex1Frac : 5;
      /* 9:17 */
      TexComponentCount Tex2CoordElements : 1;
      ComponentFormat Tex2CoordFormat : 3;
      u32 Tex2Frac : 5;
      /* 18:26 */
      TexComponentCount Tex3CoordElements : 1;
      ComponentFormat Tex3CoordFormat : 3;
      u32 Tex3Frac : 5;
      /* 27:30 */
      TexComponentCount Tex4CoordElements : 1;
      ComponentFormat Tex4CoordFormat : 3;
      /* 31 */
      u32 VCacheEnhance : 1;
   };
} UVAT_group1;

typedef union UVAT_group2
{
   u32 Hex;
   struct
   {
      /* 0:4 */
      u32 Tex4Frac : 5;
      /* 5:13 */
      TexComponentCount Tex5CoordElements : 1;
      ComponentFormat Tex5CoordFormat : 3;
      u32 Tex5Frac : 5;
      /* 14:22 */
      TexComponentCount Tex6CoordElements : 1;
      ComponentFormat Tex6CoordFormat : 3;
      u32 Tex6Frac : 5;
      /* 23:31 */
      TexComponentCount Tex7CoordElements : 1;
      ComponentFormat Tex7CoordFormat : 3;
      u32 Tex7Frac : 5;
   };
} UVAT_group2;

typedef struct VAT
{
   UVAT_group0 g0;
   UVAT_group1 g1;
   UVAT_group2 g2;
} VAT;

/* Matrix indices */
typedef union TMatrixIndexA
{
   u32 Hex;
   struct
   {
      u32 PosNormalMtxIdx : 6;
      u32 Tex0MtxIdx : 6;
      u32 Tex1MtxIdx : 6;
      u32 Tex2MtxIdx : 6;
      u32 Tex3MtxIdx : 6;
   };
} TMatrixIndexA;

typedef union TMatrixIndexB
{
   u32 Hex;
   struct
   {
      u32 Tex4MtxIdx : 6;
      u32 Tex5MtxIdx : 6;
      u32 Tex6MtxIdx : 6;
      u32 Tex7MtxIdx : 6;
   };
} TMatrixIndexB;

/* STATE_TO_SAVE */
typedef struct CPState
{
   /* By CPArray */
   u32 array_bases[16];
   u32 array_strides[16];
   TMatrixIndexA matrix_index_a;
   TMatrixIndexB matrix_index_b;
   TVtxDesc vtx_desc;
   /* Most games only use the first VtxAttr and simply reconfigure it all the time as needed. */
   VAT vtx_attr[CP_NUM_VAT_REG];
} CPState;

extern CPState g_main_cp_state;
extern CPState g_preprocess_cp_state;

/* The state the CP's registers say, all 0x100 of them */
void cp_state_from_registers(CPState *state, const u32 *registers);
/* A register's value taken */
void cp_state_load(CPState *state, u8 sub_cmd, u32 value);

/* ---- a vertex's components by number */

static INLINE bool vertex_component_is_indexed(VertexComponentFormat format)
{
   return format == VERTEX_COMPONENT_FORMAT_INDEX8 || format == VERTEX_COMPONENT_FORMAT_INDEX16;
}

/* Bytes in one element of a component */
static INLINE u32 component_format_size(ComponentFormat format)
{
   return format <= COMPONENT_FORMAT_BYTE ? 1 : format <= COMPONENT_FORMAT_SHORT ? 2 : 4;
}

/* Whether texture coordinate i has a matrix index of its own */
static INLINE bool vtx_desc_tex_matrix_index(TVtxDesc desc, u32 i)
{
   return ((desc.low.Hex >> (1 + i)) & 1) != 0;
}

static INLINE VertexComponentFormat vtx_desc_color(TVtxDesc desc, u32 i)
{
   return (desc.low.Hex >> (13 + 2 * i)) & 3;
}

static INLINE VertexComponentFormat vtx_desc_tex_coord(TVtxDesc desc, u32 i)
{
   return (desc.high.Hex >> (2 * i)) & 3;
}

static INLINE ColorFormat vat_color_format(const VAT *vat, u32 i)
{
   return (vat->g0.Hex >> (14 + 4 * i)) & 7;
}

static INLINE TexComponentCount vat_tex_elements(const VAT *vat, u32 i)
{
   if (i == 0)
      return vat->g0.Tex0CoordElements;
   if (i <= 4)
      return (vat->g1.Hex >> (9 * (i - 1))) & 1;
   return (vat->g2.Hex >> (9 * (i - 5) + 5)) & 1;
}

static INLINE ComponentFormat vat_tex_format(const VAT *vat, u32 i)
{
   if (i == 0)
      return vat->g0.Tex0CoordFormat;
   if (i <= 4)
      return (vat->g1.Hex >> (9 * (i - 1) + 1)) & 7;
   return (vat->g2.Hex >> (9 * (i - 5) + 6)) & 7;
}

static INLINE u32 vat_tex_frac(const VAT *vat, u32 i)
{
   if (i == 0)
      return vat->g0.Tex0Frac;
   if (i <= 3)
      return (vat->g1.Hex >> (9 * (i - 1) + 4)) & 31;
   return (vat->g2.Hex >> (9 * (i - 4))) & 31;
}

RETRO_END_DECLS

#endif
