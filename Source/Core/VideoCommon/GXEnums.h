/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The values the graphics hardware's registers hold, by the field's name. Each is a type of the
 * field's size and its values: a register's fields (BPMemory.h, XFMemory.h, CPMemory.h) are of
 * that size whatever the compiler makes of an enum. */
#ifndef VIDEOCOMMON_GX_ENUMS_H
#define VIDEOCOMMON_GX_ENUMS_H

#include "Common/CommonTypes.h"

/* ---- the command processor: how vertices are laid out */

/* Vertex array numbers */
typedef u8 CPArray;
enum
{
   CP_ARRAY_POSITION = 0,
   CP_ARRAY_NORMAL = 1,

   CP_ARRAY_COLOR0 = 2,
   CP_ARRAY_COLOR1 = 3,

   CP_ARRAY_TEXCOORD0 = 4,
   CP_ARRAY_TEXCOORD1 = 5,
   CP_ARRAY_TEXCOORD2 = 6,
   CP_ARRAY_TEXCOORD3 = 7,
   CP_ARRAY_TEXCOORD4 = 8,
   CP_ARRAY_TEXCOORD5 = 9,
   CP_ARRAY_TEXCOORD6 = 10,
   CP_ARRAY_TEXCOORD7 = 11,

   CP_ARRAY_XF_A = 12,  /* Usually used for position matrices */
   CP_ARRAY_XF_B = 13,  /* Usually used for normal matrices */
   CP_ARRAY_XF_C = 14,  /* Usually used for tex coord matrices */
   CP_ARRAY_XF_D = 15  /* Usually used for light objects */
};

/* Vertex components */
typedef u32 VertexComponentFormat;
enum
{
   VERTEX_COMPONENT_FORMAT_NOT_PRESENT = 0,
   VERTEX_COMPONENT_FORMAT_DIRECT = 1,
   VERTEX_COMPONENT_FORMAT_INDEX8 = 2,
   VERTEX_COMPONENT_FORMAT_INDEX16 = 3
};

typedef u32 ComponentFormat;
enum
{
   COMPONENT_FORMAT_UBYTE = 0,  /* Invalid for normals */
   COMPONENT_FORMAT_BYTE = 1,
   COMPONENT_FORMAT_USHORT = 2,  /* Invalid for normals */
   COMPONENT_FORMAT_SHORT = 3,
   COMPONENT_FORMAT_FLOAT = 4,
   /* In use: see https://bugs.dolphin-emu.org/issues/12719. Assumed to behave as float does,
    * but further testing is needed */
   COMPONENT_FORMAT_INVALID_FLOAT5 = 5,
   /* Not known to be used */
   COMPONENT_FORMAT_INVALID_FLOAT6 = 6,
   COMPONENT_FORMAT_INVALID_FLOAT7 = 7
};

typedef u32 CoordComponentCount;
enum
{
   COORD_COMPONENT_COUNT_XY = 0,
   COORD_COMPONENT_COUNT_XYZ = 1
};

typedef u32 NormalComponentCount;
enum
{
   NORMAL_COMPONENT_COUNT_N = 0,
   NORMAL_COMPONENT_COUNT_NTB = 1
};

typedef u32 ColorComponentCount;
enum
{
   COLOR_COMPONENT_COUNT_RGB = 0,
   COLOR_COMPONENT_COUNT_RGBA = 1
};

typedef u32 ColorFormat;
enum
{
   COLOR_FORMAT_RGB565 = 0,    /* 16b */
   COLOR_FORMAT_RGB888 = 1,    /* 24b */
   COLOR_FORMAT_RGB888X = 2,   /* 32b */
   COLOR_FORMAT_RGBA4444 = 3,  /* 16b */
   COLOR_FORMAT_RGBA6666 = 4,  /* 24b */
   COLOR_FORMAT_RGBA8888 = 5  /* 32b */
};

typedef u32 TexComponentCount;
enum
{
   TEX_COMPONENT_COUNT_S = 0,
   TEX_COMPONENT_COUNT_ST = 1
};

/* ---- the transform unit */

/* Projection */
typedef u8 TexSize;
enum
{
   TEX_SIZE_ST = 0,
   TEX_SIZE_STQ = 1
};

/* Input form */
typedef u8 TexInputForm;
enum
{
   TEX_INPUT_FORM_AB11 = 0,
   TEX_INPUT_FORM_ABC1 = 1
};

typedef u32 NormalCount;
enum
{
   NORMAL_COUNT_NONE = 0,
   NORMAL_COUNT_NORMAL = 1,
   NORMAL_COUNT_NORMAL_TANGENT_BINORMAL = 2,
   /* Behaves as NORMAL_TANGENT_BINORMAL does on hardware, and is in use: see
    * https://bugs.dolphin-emu.org/issues/13070 */
   NORMAL_COUNT_INVALID = 3
};

/* Texture generation type */
typedef u8 TexGenType;
enum
{
   TEX_GEN_TYPE_REGULAR = 0,
   TEX_GEN_TYPE_EMBOSS_MAP = 1,  /* Used when bump mapping */
   TEX_GEN_TYPE_COLOR0 = 2,
   TEX_GEN_TYPE_COLOR1 = 3
};

/* Source row */
typedef u8 SourceRow;
enum
{
   SOURCE_ROW_GEOM = 0,    /* Input is abc */
   SOURCE_ROW_NORMAL = 1,  /* Input is abc */
   SOURCE_ROW_COLORS = 2,
   SOURCE_ROW_BINORMAL_T = 3,  /* Input is abc */
   SOURCE_ROW_BINORMAL_B = 4,  /* Input is abc */
   SOURCE_ROW_TEX0 = 5,
   SOURCE_ROW_TEX1 = 6,
   SOURCE_ROW_TEX2 = 7,
   SOURCE_ROW_TEX3 = 8,
   SOURCE_ROW_TEX4 = 9,
   SOURCE_ROW_TEX5 = 10,
   SOURCE_ROW_TEX6 = 11,
   SOURCE_ROW_TEX7 = 12
};

typedef u32 MatSource;
enum
{
   MAT_SOURCE_MAT_COLOR_REGISTER = 0,
   MAT_SOURCE_VERTEX = 1
};

typedef u32 AmbSource;
enum
{
   AMB_SOURCE_AMB_COLOR_REGISTER = 0,
   AMB_SOURCE_VERTEX = 1
};

/* Light diffuse attenuation function */
typedef u32 DiffuseFunc;
enum
{
   DIFFUSE_FUNC_NONE = 0,
   DIFFUSE_FUNC_SIGN = 1,
   DIFFUSE_FUNC_CLAMP = 2
};

/* Light attenuation function */
typedef u32 AttenuationFunc;
enum
{
   ATTENUATION_FUNC_NONE = 0,  /* No attenuation */
   ATTENUATION_FUNC_SPEC = 1,  /* Point light attenuation */
   ATTENUATION_FUNC_DIR = 2,   /* Directional light attenuation */
   ATTENUATION_FUNC_SPOT = 3   /* Spot light attenuation */
};

/* Projection type */
typedef u32 ProjectionType;
enum
{
   PROJECTION_TYPE_PERSPECTIVE = 0,
   PROJECTION_TYPE_ORTHOGRAPHIC = 1
};

/* ---- textures and copies of the EFB */

typedef u32 TextureFormat;
enum
{
   /* These values represent texture format in GX registers. */
   TEXTURE_FORMAT_I4 = 0x0,
   TEXTURE_FORMAT_I8 = 0x1,
   TEXTURE_FORMAT_IA4 = 0x2,
   TEXTURE_FORMAT_IA8 = 0x3,
   TEXTURE_FORMAT_RGB565 = 0x4,
   TEXTURE_FORMAT_RGB5A3 = 0x5,
   TEXTURE_FORMAT_RGBA8 = 0x6,
   TEXTURE_FORMAT_C4 = 0x8,
   TEXTURE_FORMAT_C8 = 0x9,
   TEXTURE_FORMAT_C14X2 = 0xA,
   TEXTURE_FORMAT_CMPR = 0xE,

   /* Special texture format used to represent YUVY xfb copies.
    * They aren't really textures, but they share so much hardware and usecases that it makes sense
    * to emulate them as part of texture cache.
    * This isn't a real value that can be used on console; it only exists for ease of
    * implementation. */
   TEXTURE_FORMAT_XFB = 0xF
};

/* The EFB Copy pipeline looks like:
 *
 *   1. Read EFB -> 2. Select color/depth -> 3. Downscale (optional)
 *   -> 4. YUV conversion (optional) -> 5. Encode Tiles -> 6. Write RAM
 *
 * The "Encode Tiles" stage receives RGBA8 texels from previous stages and encodes them to various
 * formats. EFBCopyFormat is the tile encoder mode. Note that the tile encoder does not care about
 * color vs. depth or intensity formats - it only sees RGBA8 texels. */
typedef u32 EFBCopyFormat;
enum
{
   /* These values represent EFB copy format in GX registers.
    * Most (but not all) of these values correspond to values of TextureFormat. */
   EFB_COPY_FORMAT_R4 = 0x0,  /* R4, I4, Z4 */

   /* FIXME: Does 0x1 (Z8) have identical results to 0x8 (Z8H)?
    *        Is either or both of 0x1 and 0x8 used in games? */
   EFB_COPY_FORMAT_R8_0X1 = 0x1,  /* R8, I8, Z8H (?) */

   EFB_COPY_FORMAT_RA4 = 0x2,  /* RA4, IA4 */

   /* FIXME: Earlier versions of this file named the value 0x3 "GX_TF_Z16", which does not reflect
    *        the results one would expect when copying from the depth buffer with this format.
    *        For reference: When copying from the depth buffer, R should receive the top 8 bits of
    *                       the Z value, and A should be either 0xFF or 0 (please investigate).
    *        Please test original hardware and make sure dolphin-emu implements this format
    *        correctly. */
   EFB_COPY_FORMAT_RA8 = 0x3,  /* RA8, IA8, (FIXME: Z16 too?) */

   EFB_COPY_FORMAT_RGB565 = 0x4,
   EFB_COPY_FORMAT_RGB5A3 = 0x5,
   EFB_COPY_FORMAT_RGBA8 = 0x6,  /* RGBA8, Z24 */
   EFB_COPY_FORMAT_A8 = 0x7,
   EFB_COPY_FORMAT_R8 = 0x8,   /* R8, I8, Z8H */
   EFB_COPY_FORMAT_G8 = 0x9,   /* G8, Z8M */
   EFB_COPY_FORMAT_B8 = 0xA,   /* B8, Z8L */
   EFB_COPY_FORMAT_RG8 = 0xB,  /* RG8, Z16R (Note: G and R are reversed) */
   EFB_COPY_FORMAT_GB8 = 0xC,  /* GB8, Z16L */

   /* Special texture format used to represent YUVY xfb copies.
    * They aren't really textures, but they share so much hardware and usecases that it makes sense
    * to emulate them as part of texture cache.
    * This isn't a real value that can be used on console; it only exists for ease of
    * implementation. */
   EFB_COPY_FORMAT_XFB = 0xF
};

typedef u32 TLUTFormat;
enum
{
   /* These values represent TLUT format in GX registers. */
   TLUT_FORMAT_IA8 = 0x0,
   TLUT_FORMAT_RGB565 = 0x1,
   TLUT_FORMAT_RGB5A3 = 0x2
};

/* Texture structs */
typedef u32 WrapMode;
enum
{
   WRAP_MODE_CLAMP = 0,
   WRAP_MODE_REPEAT = 1,
   WRAP_MODE_MIRROR = 2
   /* Hardware testing indicates that WrapMode set to 3 behaves the same as clamp, though this is an
    * invalid value */
};

typedef u32 MipMode;
enum
{
   MIP_MODE_NONE = 0,
   MIP_MODE_POINT = 1,
   MIP_MODE_LINEAR = 2
};

typedef u32 FilterMode;
enum
{
   FILTER_MODE_NEAR = 0,
   FILTER_MODE_LINEAR = 1
};

typedef u32 LODType;
enum
{
   LOD_TYPE_EDGE = 0,
   LOD_TYPE_DIAGONAL = 1
};

typedef u32 MaxAniso;
enum
{
   MAX_ANISO_ONE = 0,
   MAX_ANISO_TWO = 1,
   MAX_ANISO_FOUR = 2
};

typedef u32 FrameToField;
enum
{
   FRAME_TO_FIELD_PROGRESSIVE = 0,
   FRAME_TO_FIELD_INTERLACED_EVEN = 2,
   FRAME_TO_FIELD_INTERLACED_ODD = 3
};

typedef u32 GammaCorrection;
enum
{
   GAMMA_CORRECTION_1_0 = 0,
   GAMMA_CORRECTION_1_7 = 1,
   GAMMA_CORRECTION_2_2 = 2,
   /* Hardware testing indicates this behaves the same as 2_2 */
   GAMMA_CORRECTION_INVALID2_2 = 3
};

/* ---- the pixel pipeline */

/* TEV scaling type */
typedef u32 TevScale;
enum
{
   TEV_SCALE_1 = 0,
   TEV_SCALE_2 = 1,
   TEV_SCALE_4 = 2,
   TEV_SCALE_DIVIDE2 = 3
};

/* TEV combiner operator */
typedef u32 TevOp;
enum
{
   TEV_OP_ADD = 0,
   TEV_OP_SUB = 1
};

typedef u32 TevCompareMode;
enum
{
   TEV_COMPARE_MODE_R8 = 0,
   TEV_COMPARE_MODE_GR16 = 1,
   TEV_COMPARE_MODE_BGR24 = 2,
   TEV_COMPARE_MODE_RGB8 = 3,
   TEV_COMPARE_MODE_A8 = TEV_COMPARE_MODE_RGB8
};

typedef u32 TevComparison;
enum
{
   TEV_COMPARISON_GT = 0,
   TEV_COMPARISON_EQ = 1
};

/* TEV color combiner input */
typedef u32 TevColorArg;
enum
{
   TEV_COLOR_ARG_PREV_COLOR = 0,
   TEV_COLOR_ARG_PREV_ALPHA = 1,
   TEV_COLOR_ARG_COLOR0 = 2,
   TEV_COLOR_ARG_ALPHA0 = 3,
   TEV_COLOR_ARG_COLOR1 = 4,
   TEV_COLOR_ARG_ALPHA1 = 5,
   TEV_COLOR_ARG_COLOR2 = 6,
   TEV_COLOR_ARG_ALPHA2 = 7,
   TEV_COLOR_ARG_TEX_COLOR = 8,
   TEV_COLOR_ARG_TEX_ALPHA = 9,
   TEV_COLOR_ARG_RAS_COLOR = 10,
   TEV_COLOR_ARG_RAS_ALPHA = 11,
   TEV_COLOR_ARG_ONE = 12,
   TEV_COLOR_ARG_HALF = 13,
   TEV_COLOR_ARG_KONST = 14,
   TEV_COLOR_ARG_ZERO = 15
};

/* TEV alpha combiner input */
typedef u32 TevAlphaArg;
enum
{
   TEV_ALPHA_ARG_PREV_ALPHA = 0,
   TEV_ALPHA_ARG_ALPHA0 = 1,
   TEV_ALPHA_ARG_ALPHA1 = 2,
   TEV_ALPHA_ARG_ALPHA2 = 3,
   TEV_ALPHA_ARG_TEX_ALPHA = 4,
   TEV_ALPHA_ARG_RAS_ALPHA = 5,
   TEV_ALPHA_ARG_KONST = 6,
   TEV_ALPHA_ARG_ZERO = 7
};

/* TEV output registers */
typedef u32 TevOutput;
enum
{
   TEV_OUTPUT_PREV = 0,
   TEV_OUTPUT_COLOR0 = 1,
   TEV_OUTPUT_COLOR1 = 2,
   TEV_OUTPUT_COLOR2 = 3
};

/* Z-texture formats */
typedef u32 ZTexFormat;
enum
{
   ZTEX_FORMAT_U8 = 0,
   ZTEX_FORMAT_U16 = 1,
   ZTEX_FORMAT_U24 = 2
};

/* Z texture operator */
typedef u32 ZTexOp;
enum
{
   ZTEX_OP_DISABLED = 0,
   ZTEX_OP_ADD = 1,
   ZTEX_OP_REPLACE = 2
};

/* TEV bias value */
typedef u32 TevBias;
enum
{
   TEV_BIAS_ZERO = 0,
   TEV_BIAS_ADD_HALF = 1,
   TEV_BIAS_SUB_HALF = 2,
   TEV_BIAS_COMPARE = 3
};

/* Indirect texture format */
typedef u32 IndTexFormat;
enum
{
   IND_TEX_FORMAT_8 = 0,
   IND_TEX_FORMAT_5 = 1,
   IND_TEX_FORMAT_4 = 2,
   IND_TEX_FORMAT_3 = 3
};

/* Indirect texture bias */
typedef u32 IndTexBias;
enum
{
   IND_TEX_BIAS_NONE = 0,
   IND_TEX_BIAS_S = 1,
   IND_TEX_BIAS_T = 2,
   IND_TEX_BIAS_ST = 3,
   IND_TEX_BIAS_U = 4,
   IND_TEX_BIAS_SU = 5,
   IND_TEX_BIAS_TU = 6,
   IND_TEX_BIAS_STU = 7
};

typedef u32 IndMtxIndex;
enum
{
   IND_MTX_INDEX_OFF = 0,
   IND_MTX_INDEX_MATRIX0 = 1,
   IND_MTX_INDEX_MATRIX1 = 2,
   IND_MTX_INDEX_MATRIX2 = 3
};

typedef u32 IndMtxId;
enum
{
   IND_MTX_ID_INDIRECT = 0,
   IND_MTX_ID_S = 1,
   IND_MTX_ID_T = 2
};

/* Indirect texture bump alpha */
typedef u32 IndTexBumpAlpha;
enum
{
   IND_TEX_BUMP_ALPHA_OFF = 0,
   IND_TEX_BUMP_ALPHA_S = 1,
   IND_TEX_BUMP_ALPHA_T = 2,
   IND_TEX_BUMP_ALPHA_U = 3
};

/* Indirect texture wrap value */
typedef u32 IndTexWrap;
enum
{
   IND_TEX_WRAP_OFF = 0,
   IND_TEX_WRAP_256 = 1,
   IND_TEX_WRAP_128 = 2,
   IND_TEX_WRAP_64 = 3,
   IND_TEX_WRAP_32 = 4,
   IND_TEX_WRAP_16 = 5,
   IND_TEX_WRAP_0 = 6
};

typedef u32 RasColorChan;
enum
{
   RAS_COLOR_CHAN_COLOR0 = 0,
   RAS_COLOR_CHAN_COLOR1 = 1,
   RAS_COLOR_CHAN_ALPHA_BUMP = 5,
   RAS_COLOR_CHAN_NORMALIZED_ALPHA_BUMP = 6,
   RAS_COLOR_CHAN_ZERO = 7
};

/* Geometry/other structs */
typedef u32 CullMode;
enum
{
   CULL_MODE_NONE = 0,
   CULL_MODE_BACK = 1,   /* cull back-facing primitives */
   CULL_MODE_FRONT = 2,  /* cull front-facing primitives */
   CULL_MODE_ALL = 3    /* cull all primitives */
};

typedef u32 AspectRatioAdjustment;
enum
{
   ASPECT_RATIO_ADJUSTMENT_DONT_ADJUST = 0,
   ASPECT_RATIO_ADJUSTMENT_ADJUST = 1
};

/* Framebuffer/pixel stuff (incl fog) */
typedef u32 SrcBlendFactor;
enum
{
   SRC_BLEND_FACTOR_ZERO = 0,
   SRC_BLEND_FACTOR_ONE = 1,
   SRC_BLEND_FACTOR_DST_CLR = 2,
   SRC_BLEND_FACTOR_INV_DST_CLR = 3,
   SRC_BLEND_FACTOR_SRC_ALPHA = 4,
   SRC_BLEND_FACTOR_INV_SRC_ALPHA = 5,
   SRC_BLEND_FACTOR_DST_ALPHA = 6,
   SRC_BLEND_FACTOR_INV_DST_ALPHA = 7
};

typedef u32 DstBlendFactor;
enum
{
   DST_BLEND_FACTOR_ZERO = 0,
   DST_BLEND_FACTOR_ONE = 1,
   DST_BLEND_FACTOR_SRC_CLR = 2,
   DST_BLEND_FACTOR_INV_SRC_CLR = 3,
   DST_BLEND_FACTOR_SRC_ALPHA = 4,
   DST_BLEND_FACTOR_INV_SRC_ALPHA = 5,
   DST_BLEND_FACTOR_DST_ALPHA = 6,
   DST_BLEND_FACTOR_INV_DST_ALPHA = 7
};

typedef u32 LogicOp;
enum
{
   LOGIC_OP_CLEAR = 0,
   LOGIC_OP_AND = 1,
   LOGIC_OP_AND_REVERSE = 2,
   LOGIC_OP_COPY = 3,
   LOGIC_OP_AND_INVERTED = 4,
   LOGIC_OP_NOOP = 5,
   LOGIC_OP_XOR = 6,
   LOGIC_OP_OR = 7,
   LOGIC_OP_NOR = 8,
   LOGIC_OP_EQUIV = 9,
   LOGIC_OP_INVERT = 10,
   LOGIC_OP_OR_REVERSE = 11,
   LOGIC_OP_COPY_INVERTED = 12,
   LOGIC_OP_OR_INVERTED = 13,
   LOGIC_OP_NAND = 14,
   LOGIC_OP_SET = 15
};

typedef u32 FogProjection;
enum
{
   FOG_PROJECTION_PERSPECTIVE = 0,
   FOG_PROJECTION_ORTHOGRAPHIC = 1
};

typedef u32 FogType;
enum
{
   FOG_TYPE_OFF = 0,
   FOG_TYPE_LINEAR = 2,
   FOG_TYPE_EXP = 4,
   FOG_TYPE_EXP_SQ = 5,
   FOG_TYPE_BACKWARDS_EXP = 6,
   FOG_TYPE_BACKWARDS_EXP_SQ = 7
};

typedef u32 CompareMode;
enum
{
   COMPARE_MODE_NEVER = 0,
   COMPARE_MODE_LESS = 1,
   COMPARE_MODE_EQUAL = 2,
   COMPARE_MODE_LEQUAL = 3,
   COMPARE_MODE_GREATER = 4,
   COMPARE_MODE_NEQUAL = 5,
   COMPARE_MODE_GEQUAL = 6,
   COMPARE_MODE_ALWAYS = 7
};

typedef u32 FieldMaskState;
enum
{
   FIELD_MASK_STATE_SKIP = 0,
   FIELD_MASK_STATE_WRITE = 1
};

typedef u32 PixelFormat;
enum
{
   PIXEL_FORMAT_RGB8_Z24 = 0,
   PIXEL_FORMAT_RGBA6_Z24 = 1,
   PIXEL_FORMAT_RGB565_Z16 = 2,
   PIXEL_FORMAT_Z24 = 3,
   PIXEL_FORMAT_Y8 = 4,
   PIXEL_FORMAT_U8 = 5,
   PIXEL_FORMAT_V8 = 6,
   PIXEL_FORMAT_YUV420 = 7
};

typedef u32 DepthFormat;
enum
{
   DEPTH_FORMAT_ZLINEAR = 0,
   DEPTH_FORMAT_ZNEAR = 1,
   DEPTH_FORMAT_ZMID = 2,
   DEPTH_FORMAT_ZFAR = 3,

   /* It seems these Z formats aren't supported/were removed ? */
   DEPTH_FORMAT_ZINV_LINEAR = 4,
   DEPTH_FORMAT_ZINV_NEAR = 5,
   DEPTH_FORMAT_ZINV_MID = 6,
   DEPTH_FORMAT_ZINV_FAR = 7
};

typedef u32 TevRegType;
enum
{
   TEV_REG_TYPE_COLOR = 0,
   TEV_REG_TYPE_CONSTANT = 1
};

typedef u32 ColorChannel;
enum
{
   COLOR_CHANNEL_RED = 0,
   COLOR_CHANNEL_GREEN = 1,
   COLOR_CHANNEL_BLUE = 2,
   COLOR_CHANNEL_ALPHA = 3
};

typedef u32 KonstSel;
enum
{
   KONST_SEL_V1 = 0,
   KONST_SEL_V7_8 = 1,
   KONST_SEL_V3_4 = 2,
   KONST_SEL_V5_8 = 3,
   KONST_SEL_V1_2 = 4,
   KONST_SEL_V3_8 = 5,
   KONST_SEL_V1_4 = 6,
   KONST_SEL_V1_8 = 7,
   /* 8-11 are invalid values that output 0 (8-15 for alpha) */
   KONST_SEL_K0 = 12,  /* Color only */
   KONST_SEL_K1 = 13,  /* Color only */
   KONST_SEL_K2 = 14,  /* Color only */
   KONST_SEL_K3 = 15,  /* Color only */
   KONST_SEL_K0_R = 16,
   KONST_SEL_K1_R = 17,
   KONST_SEL_K2_R = 18,
   KONST_SEL_K3_R = 19,
   KONST_SEL_K0_G = 20,
   KONST_SEL_K1_G = 21,
   KONST_SEL_K2_G = 22,
   KONST_SEL_K3_G = 23,
   KONST_SEL_K0_B = 24,
   KONST_SEL_K1_B = 25,
   KONST_SEL_K2_B = 26,
   KONST_SEL_K3_B = 27,
   KONST_SEL_K0_A = 28,
   KONST_SEL_K1_A = 29,
   KONST_SEL_K2_A = 30,
   KONST_SEL_K3_A = 31
};

typedef u32 AlphaTestOp;
enum
{
   ALPHA_TEST_OP_AND = 0,
   ALPHA_TEST_OP_OR = 1,
   ALPHA_TEST_OP_XOR = 2,
   ALPHA_TEST_OP_XNOR = 3
};

typedef u32 AlphaTestResult;
enum
{
   ALPHA_TEST_UNDETERMINED = 0,
   ALPHA_TEST_FAIL = 1,
   ALPHA_TEST_PASS = 2
};

typedef u32 EmulatedZ;
enum
{
   EMULATED_Z_DISABLED = 0,
   EMULATED_Z_EARLY = 1,
   EMULATED_Z_LATE = 2,
   EMULATED_Z_FORCED_EARLY = 3,
   EMULATED_Z_EARLY_WITH_FB_FETCH = 4,
   EMULATED_Z_EARLY_WITH_Z_COMPLOC_HACK = 5
};

/* ---- what the renderers draw with, and the hardware does not know */

typedef u32 PrimitiveType;
enum
{
   PRIMITIVE_TYPE_POINTS,
   PRIMITIVE_TYPE_LINES,
   PRIMITIVE_TYPE_TRIANGLES,
   PRIMITIVE_TYPE_TRIANGLE_STRIP
};

typedef u32 VSExpand;
enum
{
   VS_EXPAND_NONE = 0,
   VS_EXPAND_POINT,
   VS_EXPAND_LINE
};

typedef u32 EFBReinterpretType;
enum
{
   EFB_REINTERPRET_RGB8_TO_RGB565 = 0,
   EFB_REINTERPRET_RGB8_TO_RGBA6 = 1,
   EFB_REINTERPRET_RGBA6_TO_RGB8 = 2,
   EFB_REINTERPRET_RGBA6_TO_RGB565 = 3,
   EFB_REINTERPRET_RGB565_TO_RGB8 = 4,
   EFB_REINTERPRET_RGB565_TO_RGBA6 = 5
};

#endif
