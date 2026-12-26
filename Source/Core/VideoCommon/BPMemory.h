/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The blitting processor's registers, as the hardware packs them: what the pixel pipeline, the
 * textures and the copies of the EFB are set up by. */
#ifndef VIDEOCOMMON_BP_MEMORY_H
#define VIDEOCOMMON_BP_MEMORY_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

#pragma pack(4)

enum
{
   BPMEM_GENMODE = 0x00,
   BPMEM_DISPLAYCOPYFILTER = 0x01, /* 0x01 + 4 */
   BPMEM_IND_MTXA = 0x06,          /* 0x06 + (3 * 3) */
   BPMEM_IND_MTXB = 0x07,          /* 0x07 + (3 * 3) */
   BPMEM_IND_MTXC = 0x08,          /* 0x08 + (3 * 3) */
   BPMEM_IND_IMASK = 0x0F,
   BPMEM_IND_CMD = 0x10, /* 0x10 + 16 */
   BPMEM_SCISSORTL = 0x20,
   BPMEM_SCISSORBR = 0x21,
   BPMEM_LINEPTWIDTH = 0x22,
   BPMEM_PERF0_TRI = 0x23,
   BPMEM_PERF0_QUAD = 0x24,
   BPMEM_RAS1_SS0 = 0x25,
   BPMEM_RAS1_SS1 = 0x26,
   BPMEM_IREF = 0x27,
   BPMEM_TREF = 0x28,     /* 0x28 + 8 */
   BPMEM_SU_SSIZE = 0x30, /* 0x30 + (2 * 8) */
   BPMEM_SU_TSIZE = 0x31, /* 0x31 + (2 * 8) */
   BPMEM_ZMODE = 0x40,
   BPMEM_BLENDMODE = 0x41,
   BPMEM_CONSTANTALPHA = 0x42,
   BPMEM_ZCOMPARE = 0x43,
   BPMEM_FIELDMASK = 0x44,
   BPMEM_SETDRAWDONE = 0x45,
   BPMEM_BUSCLOCK0 = 0x46,
   BPMEM_PE_TOKEN_ID = 0x47,
   BPMEM_PE_TOKEN_INT_ID = 0x48,
   BPMEM_EFB_TL = 0x49,
   BPMEM_EFB_WH = 0x4A,
   BPMEM_EFB_ADDR = 0x4B,
   BPMEM_EFB_STRIDE = 0x4D,
   BPMEM_COPYYSCALE = 0x4E,
   BPMEM_CLEAR_AR = 0x4F,
   BPMEM_CLEAR_GB = 0x50,
   BPMEM_CLEAR_Z = 0x51,
   BPMEM_TRIGGER_EFB_COPY = 0x52,
   BPMEM_COPYFILTER0 = 0x53,
   BPMEM_COPYFILTER1 = 0x54,
   BPMEM_CLEARBBOX1 = 0x55,
   BPMEM_CLEARBBOX2 = 0x56,
   BPMEM_CLEAR_PIXEL_PERF = 0x57,
   BPMEM_REVBITS = 0x58,
   BPMEM_SCISSOROFFSET = 0x59,
   BPMEM_PRELOAD_ADDR = 0x60,
   BPMEM_PRELOAD_TMEMEVEN = 0x61,
   BPMEM_PRELOAD_TMEMODD = 0x62,
   BPMEM_PRELOAD_MODE = 0x63,
   BPMEM_LOADTLUT0 = 0x64,
   BPMEM_LOADTLUT1 = 0x65,
   BPMEM_TEXINVALIDATE = 0x66,
   BPMEM_PERF1 = 0x67,
   BPMEM_FIELDMODE = 0x68,
   BPMEM_BUSCLOCK1 = 0x69,
   BPMEM_TX_SETMODE0 = 0x80,    /* 0x80 + 4 */
   BPMEM_TX_SETMODE1 = 0x84,    /* 0x84 + 4 */
   BPMEM_TX_SETIMAGE0 = 0x88,   /* 0x88 + 4 */
   BPMEM_TX_SETIMAGE1 = 0x8C,   /* 0x8C + 4 */
   BPMEM_TX_SETIMAGE2 = 0x90,   /* 0x90 + 4 */
   BPMEM_TX_SETIMAGE3 = 0x94,   /* 0x94 + 4 */
   BPMEM_TX_SETTLUT = 0x98,     /* 0x98 + 4 */
   BPMEM_TX_SETMODE0_4 = 0xA0,  /* 0xA0 + 4 */
   BPMEM_TX_SETMODE1_4 = 0xA4,  /* 0xA4 + 4 */
   BPMEM_TX_SETIMAGE0_4 = 0xA8, /* 0xA8 + 4 */
   BPMEM_TX_SETIMAGE1_4 = 0xAC, /* 0xA4 + 4 */
   BPMEM_TX_SETIMAGE2_4 = 0xB0, /* 0xB0 + 4 */
   BPMEM_TX_SETIMAGE3_4 = 0xB4, /* 0xB4 + 4 */
   BPMEM_TX_SETTLUT_4 = 0xB8,   /* 0xB8 + 4 */
   BPMEM_TEV_COLOR_ENV = 0xC0,  /* 0xC0 + (2 * 16) */
   BPMEM_TEV_ALPHA_ENV = 0xC1,  /* 0xC1 + (2 * 16) */
   BPMEM_TEV_COLOR_RA = 0xE0,   /* 0xE0 + (2 * 4) */
   BPMEM_TEV_COLOR_BG = 0xE1,   /* 0xE1 + (2 * 4) */
   BPMEM_FOGRANGE = 0xE8,       /* 0xE8 + 6 */
   BPMEM_FOGPARAM0 = 0xEE,
   BPMEM_FOGBMAGNITUDE = 0xEF,
   BPMEM_FOGBEXPONENT = 0xF0,
   BPMEM_FOGPARAM3 = 0xF1,
   BPMEM_FOGCOLOR = 0xF2,
   BPMEM_ALPHACOMPARE = 0xF3,
   BPMEM_BIAS = 0xF4,
   BPMEM_ZTEX2 = 0xF5,
   BPMEM_TEV_KSEL = 0xF6, /* 0xF6 + 8 */
   BPMEM_BP_MASK = 0xFE
};

/* Tev/combiner things */

typedef union IND_MTXA
{
   u32 hex;
   struct
   {
      s32 ma : 11;
      s32 mb : 11;
      u32 s0 : 2; /* bits 0-1 of scale factor */
   };
} IND_MTXA;

typedef union IND_MTXB
{
   u32 hex;
   struct
   {
      s32 mc : 11;
      s32 md : 11;
      u32 s1 : 2; /* bits 2-3 of scale factor */
   };
} IND_MTXB;

typedef union IND_MTXC
{
   u32 hex;
   struct
   {
      s32 me : 11;
      s32 mf : 11;
      u32 s2 : 1; /* bit 4 of scale factor */
   };
   struct
   {
      u32 : 22;
      /* The SDK treats the scale factor as 6 bits, 2 on each column; however, hardware seems to
       * ignore the top bit. */
      u32 sdk_s2 : 2;
   };
} IND_MTXC;

typedef struct IND_MTX
{
   IND_MTXA col0;
   IND_MTXB col1;
   IND_MTXC col2;
} IND_MTX;

typedef union IND_IMASK
{
   u32 hex;
   struct
   {
      u32 mask : 24;
   };
} IND_IMASK;

typedef union ColorCombiner
{
   u32 hex;
   struct
   {
      /* abc=8bit,d=10bit */
      TevColorArg d : 4;
      TevColorArg c : 4;
      TevColorArg b : 4;
      TevColorArg a : 4;

      TevBias bias : 2;
      TevOp op : 1; /* Applies when bias is not compare */
      u32 clamp : 1;

      TevScale scale : 2; /* Applies when bias is not compare */
      TevOutput dest : 2;
   };
   struct
   {
      u32 : 18;
      TevComparison comparison : 1; /* Applies when bias is compare */
      u32 : 1;
      TevCompareMode compare_mode : 2; /* Applies when bias is compare */
   };
} ColorCombiner;

typedef union AlphaCombiner
{
   u32 hex;
   struct
   {
      u32 rswap : 2;
      u32 tswap : 2;
      TevAlphaArg d : 3;
      TevAlphaArg c : 3;
      TevAlphaArg b : 3;
      TevAlphaArg a : 3;

      TevBias bias : 2;
      TevOp op : 1; /* Applies when bias is not compare */
      u32 clamp : 1;

      TevScale scale : 2; /* Applies when bias is not compare */
      TevOutput dest : 2;
   };
   struct
   {
      u32 : 18;
      TevComparison comparison : 1; /* Applies when bias is compare */
      u32 : 1;
      TevCompareMode compare_mode : 2; /* Applies when bias is compare */
   };
} AlphaCombiner;

typedef struct TevStageCombiner
{
   ColorCombiner colorC;
   AlphaCombiner alphaC;
} TevStageCombiner;

/* several discoveries:
 * GXSetTevIndBumpST(tevstage, indstage, matrixind)
 *  if ( matrix == 2 ) realmat = 6; // 10
 *  else if ( matrix == 3 ) realmat = 7; // 11
 *  else if ( matrix == 1 ) realmat = 5; // 9
 *  GXSetTevIndirect(tevstage, indstage, 0, 3, realmat, 6, 6, 0, 0, 0)
 *  GXSetTevIndirect(tevstage+1, indstage, 0, 3, realmat+4, 6, 6, 1, 0, 0)
 *  GXSetTevIndirect(tevstage+2, indstage, 0, 0, 0, 0, 0, 1, 0, 0) */

typedef union TevStageIndirect
{
   u32 fullhex;
   struct
   {
      u32 bt : 2; /* Indirect tex stage ID */
      IndTexFormat fmt : 2;
      IndTexBias bias : 3;
      IndTexBumpAlpha bs : 2; /* Indicates which coordinate will become the 'bump alpha' */
      /* Indicates which indirect matrix is used when matrix_id is Indirect.
       * Also always indicates which indirect matrix to use for the scale factor, even with S or
       * T. */
      IndMtxIndex matrix_index : 2;
      /* Should be set to Indirect (0) if matrix_index is Off (0) */
      IndMtxId matrix_id : 2;
      IndTexWrap sw : 3;  /* Wrapping factor for S of regular coord */
      IndTexWrap tw : 3;  /* Wrapping factor for T of regular coord */
      /* Use modified or unmodified texture coordinates for LOD computation */
      u32 lb_utclod : 1;
      /* true if the texture coordinate results from the previous TEV stage should be added */
      u32 fb_addprev : 1;
   };
   struct
   {
      u32 : 4;
      u32 bias_s : 1;
      u32 bias_t : 1;
      u32 bias_u : 1;
   };

   struct
   {
      u32 hex : 21;
      u32 unused : 11;
   };
} TevStageIndirect;

typedef union TwoTevStageOrders
{
   u32 hex;
   struct
   {
      u32 texmap_even : 3;
      u32 texcoord_even : 3;
      u32 enable_tex_even : 1; /* true if should read from texture */
      RasColorChan colorchan_even : 3;
      u32 : 2;

      u32 texmap_odd : 3;
      u32 texcoord_odd : 3;
      u32 enable_tex_odd : 1; /* true if should read from texture */
      RasColorChan colorchan_odd : 3;
   };
} TwoTevStageOrders;

typedef union TEXSCALE
{
   u32 hex;
   struct
   {
      u32 ss0 : 4; /* Indirect tex stage 0 or 2, 2^(-ss0) */
      u32 ts0 : 4; /* Indirect tex stage 0 or 2 */
      u32 ss1 : 4; /* Indirect tex stage 1 or 3 */
      u32 ts1 : 4; /* Indirect tex stage 1 or 3 */
   };
} TEXSCALE;

typedef union RAS1_IREF
{
   u32 hex;
   struct
   {
      u32 bi0 : 3; /* Indirect tex stage 0 texmap */
      u32 bc0 : 3; /* Indirect tex stage 0 tex coord */
      u32 bi1 : 3;
      u32 bc1 : 3;
      u32 bi2 : 3;
      u32 bc2 : 3;
      u32 bi3 : 3;
      u32 bc3 : 3;
   };
} RAS1_IREF;

typedef union TexMode0
{
   u32 hex;
   struct
   {
      WrapMode wrap_s : 2;
      WrapMode wrap_t : 2;
      FilterMode mag_filter : 1;
      MipMode mipmap_filter : 2;
      FilterMode min_filter : 1;
      LODType diag_lod : 1;
      s32 lod_bias : 8;
      u32 : 2;
      MaxAniso max_aniso : 2;
      u32 lod_clamp : 1;
   };
} TexMode0;

typedef union TexMode1
{
   u32 hex;
   struct
   {
      u32 min_lod : 8;
      u32 max_lod : 8;
   };
} TexMode1;

typedef union TexImage0
{
   u32 hex;
   struct
   {
      u32 width : 10;  /* Actually w-1 */
      u32 height : 10; /* Actually h-1 */
      TextureFormat format : 4;
   };
} TexImage0;

typedef union TexImage1
{
   u32 hex;
   struct
   {
      u32 tmem_even : 15; /* TMEM line index for even LODs */
      u32 cache_width : 3;
      u32 cache_height : 3;
      /* true if this texture is managed manually (false means we'll
       * autofetch the texture data whenever it changes) */
      u32 cache_manually_managed : 1;
   };
} TexImage1;

typedef union TexImage2
{
   u32 hex;
   struct
   {
      u32 tmem_odd : 15; /* tmem line index for odd LODs */
      u32 cache_width : 3;
      u32 cache_height : 3;
   };
} TexImage2;

typedef union TexImage3
{
   u32 hex;
   struct
   {
      u32 image_base : 24; /* address in memory >> 5 (was 20 for GC) */
   };
} TexImage3;

typedef union TexTLUT
{
   u32 hex;
   struct
   {
      u32 tmem_offset : 10;
      TLUTFormat tlut_format : 2;
   };
} TexTLUT;

typedef union ZTex1
{
   u32 hex;
   struct
   {
      u32 bias : 24;
   };
} ZTex1;

typedef union ZTex2
{
   u32 hex;
   struct
   {
      ZTexFormat type : 2;
      ZTexOp op : 2;
   };
} ZTex2;

typedef union GenMode
{
   u32 hex;
   struct
   {
      u32 numtexgens : 4;
      u32 numcolchans : 3;
      u32 unused : 1;       /* 1 bit unused? */
      u32 flat_shading : 1; /* unconfirmed */
      u32 multisampling : 1;
      /* This value is 1 less than the actual number (0-15 map to 1-16).
       * In other words there is always at least 1 tev stage */
      u32 numtevstages : 4;
      CullMode cull_mode : 2;
      u32 numindstages : 3;
      u32 zfreeze : 1;
   };
} GenMode;

typedef union LPSize
{
   u32 hex;
   struct
   {
      u32 linesize : 8;  /* in 1/6th pixels */
      u32 pointsize : 8; /* in 1/6th pixels */
      u32 lineoff : 3;
      u32 pointoff : 3;
      /* interlacing: adjust for pixels having AR of 1/2 */
      AspectRatioAdjustment adjust_for_aspect_ratio : 1;
   };
} LPSize;

typedef union ScissorPos
{
   u32 hex;
   struct
   {
      /* The top bit is ignored, and not included in the mask used by GX SDK functions
       * (though libogc includes it for the bottom coordinate (only) for some reason)
       * x_full and y_full include that bit for the FIFO analyzer, though it is usually unset.
       * The SDK also adds 342 to these values. */
      u32 y : 11;
      u32 : 1;
      u32 x : 11;
   };
   struct
   {
      u32 y_full : 12;
      u32 x_full : 12;
   };
} ScissorPos;

typedef union ScissorOffset
{
   u32 hex;
   struct
   {
      /* The scissor offset ignores the top bit (though it isn't masked off by the GX SDK).
       * Each value is also divided by 2 (so 0-511 map to 0-1022).
       * x_full and y_full include that top bit for the FIFO analyzer, though it is usually unset.
       * The SDK also adds 342 to each value (before dividing it). */
      u32 x : 9;
      u32 : 1;
      u32 y : 9;
   };
   struct
   {
      u32 x_full : 10;
      u32 y_full : 10;
   };
} ScissorOffset;

typedef union X10Y10
{
   u32 hex;
   struct
   {
      u32 x : 10;
      u32 y : 10;
   };
} X10Y10;

typedef union BlendMode
{
   u32 hex;
   struct
   {
      u32 blend_enable : 1;
      u32 logic_op_enable : 1;
      u32 dither : 1;
      u32 color_update : 1;
      u32 alpha_update : 1;
      DstBlendFactor dst_factor : 3;
      SrcBlendFactor src_factor : 3;
      u32 subtract : 1;
      LogicOp logic_mode : 4;
   };
} BlendMode;

typedef union FogParam0
{
   u32 hex;
   struct
   {
      u32 mant : 11;
      u32 exp : 8;
      u32 sign : 1;
   };
} FogParam0;

typedef union FogParam3
{
   u32 hex;
   struct
   {
      u32 c_mant : 11;
      u32 c_exp : 8;
      u32 c_sign : 1;
      FogProjection proj : 1;
      FogType fsel : 3;
   };
} FogParam3;

typedef union FogRangeKElement
{
   u32 HEX;
   struct
   {
      u32 HI : 12;
      u32 LO : 12;
   };
} FogRangeKElement;

typedef union RangeBase
{
   u32 hex;
   struct
   {
      u32 Center : 10; /* viewport center + 342 */
      u32 Enabled : 1;
   };
} RangeBase;

typedef struct FogRangeParams
{
   RangeBase Base;
   FogRangeKElement K[5];
} FogRangeParams;

typedef union FogColor
{
   u32 hex;
   struct
   {
      u32 b : 8;
      u32 g : 8;
      u32 r : 8;
   };
} FogColor;

/* final eq: ze = A/(B_MAG - (Zs>>B_SHF)); */
typedef struct FogParams
{
   FogParam0 a;
   u32 b_magnitude;
   u32 b_shift; /* b's exp + 1? */
   FogParam3 c_proj_fsel;

   FogColor color; /* 0:b 8:g 16:r - nice! */
} FogParams;

typedef union ZMode
{
   u32 hex;
   struct
   {
      u32 test_enable : 1;
      CompareMode func : 3;
      u32 update_enable : 1;
   };
} ZMode;

typedef union ConstantAlpha
{
   u32 hex;
   struct
   {
      u32 alpha : 8;
      u32 enable : 1;
   };
} ConstantAlpha;

typedef union FieldMode
{
   u32 hex;
   struct
   {
      /* adjust vertex tex LOD computation to account for interlacing */
      AspectRatioAdjustment texLOD : 1;
   };
} FieldMode;

typedef union FieldMask
{
   u32 hex;
   struct
   {
      /* Fields are written to the EFB only if their bit is set to write. */
      FieldMaskState odd : 1;
      FieldMaskState even : 1;
   };
} FieldMask;

/* A missing value, which PEControl has no room for */
#define PIXEL_FORMAT_NONE 0xffffffffu

typedef union PEControl
{
   u32 hex;
   struct
   {
      PixelFormat pixel_format : 3;
      DepthFormat zformat : 3;
      u32 early_ztest : 1;
   };
} PEControl;

/* Texture coordinate stuff */

typedef union TCInfo
{
   u32 hex;
   struct
   {
      u32 scale_minus_1 : 16;
      u32 range_bias : 1;
      u32 cylindric_wrap : 1;
      /* These bits only have effect in the s field of TCoordInfo */
      u32 line_offset : 1;
      u32 point_offset : 1;
   };
} TCInfo;

typedef struct TCoordInfo
{
   TCInfo s;
   TCInfo t;
} TCoordInfo;

/* TODO: Check if Konst uses all 11 bits or just 8 */
typedef union TevRegRA
{
   u32 hex;
   struct
   {
      s32 red : 11;
      u32 : 1;
      s32 alpha : 11;
      TevRegType type : 1;
   };
} TevRegRA;

typedef union TevRegBG
{
   u32 hex;
   struct
   {
      s32 blue : 11;
      u32 : 1;
      s32 green : 11;
      TevRegType type : 1;
   };
} TevRegBG;

typedef struct TevReg
{
   TevRegRA ra;
   TevRegBG bg;
} TevReg;

typedef union TevKSel
{
   u32 hex;
   struct
   {
      ColorChannel swap_rb : 2; /* Odd ksel number: red; even: blue */
      ColorChannel swap_ga : 2; /* Odd ksel number: green; even: alpha */
      KonstSel kcsel_even : 5;
      KonstSel kasel_even : 5;
      KonstSel kcsel_odd : 5;
      KonstSel kasel_odd : 5;
   };
} TevKSel;

typedef struct AllTevKSels
{
   TevKSel ksel[8];
} AllTevKSels;

typedef union AlphaTest
{
   u32 hex;
   struct
   {
      u32 ref0 : 8;
      u32 ref1 : 8;
      CompareMode comp0 : 3;
      CompareMode comp1 : 3;
      AlphaTestOp logic : 2;
   };
} AlphaTest;

typedef union UPE_Copy
{
   u32 Hex;

   struct
   {
      u32 clamp_top : 1;    /* if set clamp top */
      u32 clamp_bottom : 1; /* if set clamp bottom */
      u32 unknown_bit : 1;
      /* realformat is (fmt/2)+((fmt&1)*8).... for some reason the msb is the lsb (pattern:
       * cycling right shift) */
      u32 target_pixel_format : 4;
      GammaCorrection gamma : 2;
      /* "mipmap" filter... false = no filter (scale 1:1) ; true = box filter (scale 2:1) */
      u32 half_scale : 1;
      u32 scale_invert : 1; /* if set vertical scaling is on */
      u32 clear : 1;
      FrameToField frame_to_field : 2;
      u32 copy_to_xfb : 1;
      u32 intensity_fmt : 1; /* if set, is an intensity format (I4,I8,IA4,IA8) */
      /* if false automatic color conversion by texture format and pixel type */
      u32 auto_conv : 1;
   };
} UPE_Copy;

typedef union CopyFilterCoefficients
{
   u64 Hex;

   struct
   {
      u64 Low : 32;
      u64 High : 32;
   };
   struct
   {
      u64 w0 : 6;
      u64 w1 : 6;
      u64 w2 : 6;
      u64 w3 : 6;
      u64 : 8;
      u64 w4 : 6;
      u64 w5 : 6;
      u64 w6 : 6;
   };
} CopyFilterCoefficients;

typedef union BPU_PreloadTileInfo
{
   u32 hex;
   struct
   {
      u32 count : 15;
      u32 type : 2; /* TODO: enum for this? */
   };
} BPU_PreloadTileInfo;

#define BPU_TLUT_TMEM_ADDR_BITS 10
#define BPU_TLUT_LINE_COUNT_BITS 11
typedef union BPU_LoadTlutInfo
{
   u32 hex;
   struct
   {
      u32 tmem_addr : BPU_TLUT_TMEM_ADDR_BITS;
      u32 tmem_line_count : BPU_TLUT_LINE_COUNT_BITS;
   };
} BPU_LoadTlutInfo;

typedef struct BPS_TmemConfig
{
   u32 preload_addr;
   u32 preload_tmem_even;
   u32 preload_tmem_odd;
   BPU_PreloadTileInfo preload_tile_info;
   u32 tlut_src;
   BPU_LoadTlutInfo tlut_dest;
   u32 texinvalidate;
} BPS_TmemConfig;

/* A texture unit's registers, by the BP address's bits 2 to 4 */
enum
{
   TEX_UNIT_SETMODE0 = 0,
   TEX_UNIT_SETMODE1 = 1,
   TEX_UNIT_SETIMAGE0 = 2,
   TEX_UNIT_SETIMAGE1 = 3,
   TEX_UNIT_SETIMAGE2 = 4,
   TEX_UNIT_SETIMAGE3 = 5,
   TEX_UNIT_SETTLUT = 6,
   TEX_UNIT_UNKNOWN = 7
};

/* A view of the registers of a single TexUnit */
typedef struct TexUnit
{
   TexMode0 texMode0;
   u32 other0[3];
   TexMode1 texMode1;
   u32 other1[3];
   TexImage0 texImage0;
   u32 other2[3];
   TexImage1 texImage1;
   u32 other3[3];
   TexImage2 texImage2;
   u32 other4[3];
   TexImage3 texImage3;
   u32 other5[3];
   TexTLUT texTlut;
   u32 other6[3];
   u32 unknown;
} TexUnit;

/* The units' registers one after the other: four units' first, then the others' (tex_unit) */
typedef union AllTexUnits
{
   u32 AllRegisters[8 * 8];
   TexUnit first;
} AllTexUnits;

/* All of BP memory */
typedef struct BPMemory
{
   GenMode genMode;            /* 0x00 */
   u32 display_copy_filter[4]; /* 0x01-0x04 */
   u32 unknown;                /* 0x05 */
   /* indirect matrices (set by GXSetIndTexMtx, selected by TevStageIndirect's matrix_index)
    * abc form a 2x3 offset matrix, there's 3 such matrices
    * the 3 offset matrices can either be indirect type, S-type, or T-type
    * 6bit scale factor s is distributed across IND_MTXA/B/C.
    * before using matrices scale by 2^-(s-17) */
   IND_MTX indmtx[3];                 /* 0x06-0x0e: GXSetIndTexMtx, 2x3 matrices */
   IND_IMASK imask;                   /* 0x0f */
   TevStageIndirect tevind[16];       /* 0x10-0x1f: GXSetTevIndirect */
   ScissorPos scissorTL;              /* 0x20 */
   ScissorPos scissorBR;              /* 0x21 */
   LPSize lineptwidth;                /* 0x22 */
   u32 sucounter;                     /* 0x23 */
   u32 rascounter;                    /* 0x24 */
   TEXSCALE texscale[2];              /* 0x25,0x26: GXSetIndTexCoordScale */
   RAS1_IREF tevindref;               /* 0x27: GXSetIndTexOrder */
   TwoTevStageOrders tevorders[8];    /* 0x28-0x2f */
   TCoordInfo texcoords[8];           /* 0x30-0x3f: s,t,s,t,s,t,s,t... */
   ZMode zmode;                       /* 0x40 */
   BlendMode blendmode;               /* 0x41 */
   ConstantAlpha dstalpha;            /* 0x42 */
   PEControl zcontrol;                /* 0x43: GXSetZCompLoc, GXPixModeSync */
   FieldMask fieldmask;               /* 0x44 */
   u32 drawdone;                      /* 0x45: bit1=1 if end of list */
   u32 unknown5;                      /* 0x46: clock? */
   u32 petoken;                       /* 0x47 */
   u32 petokenint;                    /* 0x48 */
   X10Y10 copyTexSrcXY;               /* 0x49 */
   X10Y10 copyTexSrcWH;               /* 0x4a */
   u32 copyTexDest;                   /* 0x4b: CopyAddress (GXDispCopy and GXTexCopy use it) */
   u32 unknown6;                      /* 0x4c */
   u32 copyDestStride;                /* 0x4d */
   u32 dispcopyyscale;                /* 0x4e */
   u32 clearcolorAR;                  /* 0x4f */
   u32 clearcolorGB;                  /* 0x50 */
   u32 clearZValue;                   /* 0x51 */
   UPE_Copy triggerEFBCopy;           /* 0x52 */
   CopyFilterCoefficients copyfilter; /* 0x53,0x54 */
   u32 boundbox0;                     /* 0x55 */
   u32 boundbox1;                     /* 0x56 */
   u32 unknown7[2];                   /* 0x57,0x58 */
   ScissorOffset scissorOffset;       /* 0x59 */
   u32 unknown8[6];                   /* 0x5a-0x5f */
   BPS_TmemConfig tmem_config;        /* 0x60-0x66 */
   u32 metric;                        /* 0x67 */
   FieldMode fieldmode;               /* 0x68 */
   u32 unknown10[7];                  /* 0x69-0x6f */
   u32 unknown11[16];                 /* 0x70-0x7f */
   AllTexUnits tex;                   /* 0x80-0xbf */
   TevStageCombiner combiners[16];    /* 0xc0-0xdf */
   TevReg tevregs[4];                 /* 0xe0-0xe7 */
   FogRangeParams fogRange;           /* 0xe8-0xed */
   FogParams fog;                     /* 0xee-0xf2 */
   AlphaTest alpha_test;              /* 0xf3 */
   ZTex1 ztex1;                       /* 0xf4 */
   ZTex2 ztex2;                       /* 0xf5 */
   AllTevKSels tevksel;               /* 0xf6-0xfd */
   u32 bpMask;                        /* 0xfe */
   u32 unknown18;                     /* 0xff */
} BPMemory;

#pragma pack()

/* A copy filter's seven weights: two for the row above, three for the row itself, two for the
 * row below */
typedef struct CopyFilterWeights
{
   u8 w[7];
} CopyFilterWeights;

extern BPMemory bpmem;

/* What the FIFO's command does (BPStructs.c), that many cycles after the current time */
void bp_load_register(u8 reg, u32 value, int cycles_into_future);
/* What the preprocessing pass does of it: the interrupts */
void bp_preprocess_register(u8 reg, u32 value, int cycles_into_future);

/* ---- fields that are put together, or whose place is counted */

static INLINE u32 ind_mtx_scale(const IND_MTX *mtx)
{
   return (mtx->col0.s0 << 0) | (mtx->col1.s1 << 2) | (mtx->col2.s2 << 4);
}

/* If bs and matrix are zero, the result of the stage is independent of the texture sample data,
 * so sampling the texture can be skipped. */
static INLINE bool tev_indirect_is_active(TevStageIndirect ind)
{
   return ind.bs != IND_TEX_BUMP_ALPHA_OFF || ind.matrix_index != IND_MTX_INDEX_OFF;
}

/* Of the even stage (0) or the odd one (1), which is 12 bits up */
static INLINE u32 tev_order_texmap(TwoTevStageOrders order, u32 odd)
{
   return (order.hex >> (12 * odd)) & 7;
}

static INLINE u32 tev_order_texcoord(TwoTevStageOrders order, u32 odd)
{
   return (order.hex >> (12 * odd + 3)) & 7;
}

static INLINE u32 tev_order_enable(TwoTevStageOrders order, u32 odd)
{
   return (order.hex >> (12 * odd + 6)) & 1;
}

static INLINE RasColorChan tev_order_colorchan(TwoTevStageOrders order, u32 odd)
{
   return (order.hex >> (12 * odd + 7)) & 7;
}

/* An indirect stage's */
static INLINE u32 iref_texcoord(RAS1_IREF iref, u32 stage)
{
   return (iref.hex >> (6 * stage + 3)) & 7;
}

static INLINE u32 iref_texmap(RAS1_IREF iref, u32 stage)
{
   return (iref.hex >> (6 * stage)) & 7;
}

/* A stage's konst; the odd stage's are 10 bits up from the even one's */
static INLINE KonstSel tev_konst_color(const AllTevKSels *sels, u32 stage)
{
   return (sels->ksel[stage >> 1].hex >> (10 * (stage & 1) + 4)) & 31;
}

static INLINE KonstSel tev_konst_alpha(const AllTevKSels *sels, u32 stage)
{
   return (sels->ksel[stage >> 1].hex >> (10 * (stage & 1) + 9)) & 31;
}

/* The channel each of red, green, blue and alpha is taken from */
static INLINE void tev_swap_table(const AllTevKSels *sels, u32 id, ColorChannel *table)
{
   const u32 rg = sels->ksel[id << 1].hex;
   const u32 ba = sels->ksel[(id << 1) + 1].hex;
   table[0] = rg & 3;
   table[1] = (rg >> 2) & 3;
   table[2] = ba & 3;
   table[3] = (ba >> 2) & 3;
}

/* What the alpha test comes to where its comparisons do not depend on the alpha */
static INLINE AlphaTestResult alpha_test_result(AlphaTest test)
{
   const bool always0 = test.comp0 == COMPARE_MODE_ALWAYS;
   const bool always1 = test.comp1 == COMPARE_MODE_ALWAYS;
   const bool never0 = test.comp0 == COMPARE_MODE_NEVER;
   const bool never1 = test.comp1 == COMPARE_MODE_NEVER;
   switch (test.logic)
   {
      case ALPHA_TEST_OP_AND:
         if (always0 && always1)
            return ALPHA_TEST_PASS;
         if (never0 || never1)
            return ALPHA_TEST_FAIL;
         break;
      case ALPHA_TEST_OP_OR:
         if (always0 || always1)
            return ALPHA_TEST_PASS;
         if (never0 && never1)
            return ALPHA_TEST_FAIL;
         break;
      case ALPHA_TEST_OP_XOR:
         if ((always0 && never1) || (never0 && always1))
            return ALPHA_TEST_PASS;
         if ((always0 && always1) || (never0 && never1))
            return ALPHA_TEST_FAIL;
         break;
      default:
         if ((always0 && never1) || (never0 && always1))
            return ALPHA_TEST_FAIL;
         if ((always0 && always1) || (never0 && never1))
            return ALPHA_TEST_PASS;
         break;
   }
   return ALPHA_TEST_UNDETERMINED;
}

/* Blending overrides the logic operation's bit, and one that does nothing is left out: it is
 * set together with a constant alpha */
static INLINE bool blend_mode_uses_logic_op(BlendMode mode)
{
   return !mode.blend_enable && mode.logic_op_enable && mode.logic_mode != LOGIC_OP_NOOP;
}

static INLINE EmulatedZ bp_emulated_z(const BPMemory *bp)
{
   if (!bp->zmode.test_enable)
      return EMULATED_Z_DISABLED;
   return bp->zcontrol.early_ztest ? EMULATED_Z_EARLY : EMULATED_Z_LATE;
}

static INLINE EFBCopyFormat efb_copy_format(UPE_Copy copy)
{
   return copy.target_pixel_format / 2 + (copy.target_pixel_format & 1) * 8;
}

static INLINE CopyFilterWeights copy_filter_weights(CopyFilterCoefficients filter)
{
   CopyFilterWeights out;
   out.w[0] = (u8)filter.w0;
   out.w[1] = (u8)filter.w1;
   out.w[2] = (u8)filter.w2;
   out.w[3] = (u8)filter.w3;
   out.w[4] = (u8)filter.w4;
   out.w[5] = (u8)filter.w5;
   out.w[6] = (u8)filter.w6;
   return out;
}

/* A texture unit's registers: units 4 to 7 follow 0 to 3's, 32 up */
static INLINE const TexUnit *tex_unit(const AllTexUnits *tex, u32 unit)
{
   return (const TexUnit *)(const void *)&tex->AllRegisters[(unit & 3) | ((unit & 4) << 3)];
}

/* A texture unit register's BP address: its unit, and which it is (TEX_UNIT_*) */
#define TEX_UNIT_OF_ADDRESS(address) (((address) & 3) | (((address) >> 3) & 4))
#define TEX_UNIT_REGISTER(address) (((address) >> 2) & 7)

/* One of the two coefficients an element of the fog's range has.
 * TODO: Which scaling should be used here? This is just a guess! */
static INLINE float fog_range_k(FogRangeKElement element, u32 second)
{
   return (float)(second ? element.HI : element.LO) / 256.f;
}

/* The fog's A and C, C the amount to subtract from the eye space's z after the range's
 * adjustment. Where both are infinite or NaN they are 0 and an infinity: see BPMemory.c. */
float fog_params_a(const FogParams *fog);
float fog_params_c(const FogParams *fog);

RETRO_END_DECLS

/* First bit and width of the fields the generated shaders read */
#define AlphaCombiner_rswap_BITS 0, 2
#define AlphaCombiner_tswap_BITS 2, 2
#define AlphaCombiner_d_BITS 4, 3
#define AlphaCombiner_c_BITS 7, 3
#define AlphaCombiner_b_BITS 10, 3
#define AlphaCombiner_a_BITS 13, 3
#define AlphaCombiner_bias_BITS 16, 2
#define AlphaCombiner_op_BITS 18, 1
#define AlphaCombiner_clamp_BITS 19, 1
#define AlphaCombiner_scale_BITS 20, 2
#define AlphaCombiner_dest_BITS 22, 2
#define AlphaTest_comp0_BITS 16, 3
#define AlphaTest_comp1_BITS 19, 3
#define AlphaTest_logic_BITS 22, 2
#define ColorCombiner_d_BITS 0, 4
#define ColorCombiner_c_BITS 4, 4
#define ColorCombiner_b_BITS 8, 4
#define ColorCombiner_a_BITS 12, 4
#define ColorCombiner_bias_BITS 16, 2
#define ColorCombiner_op_BITS 18, 1
#define ColorCombiner_clamp_BITS 19, 1
#define ColorCombiner_scale_BITS 20, 2
#define ColorCombiner_dest_BITS 22, 2
#define ConstantAlpha_alpha_BITS 0, 8
#define FogParam3_proj_BITS 20, 1
#define FogParam3_fsel_BITS 21, 3
#define GenMode_numtevstages_BITS 10, 4
#define RangeBase_Enabled_BITS 10, 1
#define TevKSel_swap_rb_BITS 0, 2
#define TevKSel_swap_ga_BITS 2, 2
#define TevKSel_kcsel_even_BITS 4, 5
#define TevKSel_kasel_even_BITS 9, 5
#define TevKSel_kcsel_odd_BITS 14, 5
#define TevKSel_kasel_odd_BITS 19, 5
#define TevStageIndirect_bt_BITS 0, 2
#define TevStageIndirect_fmt_BITS 2, 2
#define TevStageIndirect_bias_BITS 4, 3
#define TevStageIndirect_bs_BITS 7, 2
#define TevStageIndirect_matrix_index_BITS 9, 2
#define TevStageIndirect_matrix_id_BITS 11, 2
#define TevStageIndirect_sw_BITS 13, 3
#define TevStageIndirect_tw_BITS 16, 3
#define TwoTevStageOrders_texmap_even_BITS 0, 3
#define TwoTevStageOrders_texcoord_even_BITS 3, 3
#define TwoTevStageOrders_colorchan_even_BITS 7, 3

#define TwoTevStageOrders_enable_tex_even_SHIFT 6
#define TwoTevStageOrders_enable_tex_odd_SHIFT 18
#define TevStageIndirect_fb_addprev_SHIFT 20
#define GenMode_zfreeze_SHIFT 19

#endif
