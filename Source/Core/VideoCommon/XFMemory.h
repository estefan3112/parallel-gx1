/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The transform unit's memory, as the hardware lays it out: matrices, lights and the registers
 * vertices are transformed and lit by. */
#ifndef VIDEOCOMMON_XF_MEMORY_H
#define VIDEOCOMMON_XF_MEMORY_H

#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

#define NUM_XF_COLOR_CHANNELS 2

/* Registers and register ranges */
enum
{
   XFMEM_POSMATRICES = 0x000,
   XFMEM_POSMATRICES_END = 0x100,
   XFMEM_NORMALMATRICES = 0x400,
   XFMEM_NORMALMATRICES_END = 0x460,
   XFMEM_POSTMATRICES = 0x500,
   XFMEM_POSTMATRICES_END = 0x600,
   XFMEM_LIGHTS = 0x600,
   XFMEM_LIGHTS_END = 0x680,
   XFMEM_REGISTERS_START = 0x1000,
   XFMEM_ERROR = 0x1000,
   XFMEM_DIAG = 0x1001,
   XFMEM_STATE0 = 0x1002,
   XFMEM_STATE1 = 0x1003,
   XFMEM_CLOCK = 0x1004,
   XFMEM_CLIPDISABLE = 0x1005,
   XFMEM_SETGPMETRIC = 0x1006,  /* Perf0 according to YAGCD */
   XFMEM_UNKNOWN_1007 = 0x1007, /* Perf1 according to YAGCD */
   XFMEM_VTXSPECS = 0x1008,
   XFMEM_SETNUMCHAN = 0x1009,
   XFMEM_SETCHAN0_AMBCOLOR = 0x100a,
   XFMEM_SETCHAN1_AMBCOLOR = 0x100b,
   XFMEM_SETCHAN0_MATCOLOR = 0x100c,
   XFMEM_SETCHAN1_MATCOLOR = 0x100d,
   XFMEM_SETCHAN0_COLOR = 0x100e,
   XFMEM_SETCHAN1_COLOR = 0x100f,
   XFMEM_SETCHAN0_ALPHA = 0x1010,
   XFMEM_SETCHAN1_ALPHA = 0x1011,
   XFMEM_DUALTEX = 0x1012,
   XFMEM_UNKNOWN_GROUP_1_START = 0x1013,
   XFMEM_UNKNOWN_GROUP_1_END = 0x1017,
   XFMEM_SETMATRIXINDA = 0x1018,
   XFMEM_SETMATRIXINDB = 0x1019,
   XFMEM_SETVIEWPORT = 0x101a,
   XFMEM_SETPROJECTION = 0x1020,
   /* XFMEM_SETPROJECTIONB = 0x1021,
    * XFMEM_SETPROJECTIONC = 0x1022,
    * XFMEM_SETPROJECTIOND = 0x1023,
    * XFMEM_SETPROJECTIONE = 0x1024,
    * XFMEM_SETPROJECTIONF = 0x1025,
    * XFMEM_SETPROJECTIONORTHO = 0x1026, */
   XFMEM_UNKNOWN_GROUP_2_START = 0x1027,
   XFMEM_UNKNOWN_GROUP_2_END = 0x103e,
   XFMEM_SETNUMTEXGENS = 0x103f,
   XFMEM_SETTEXMTXINFO = 0x1040,
   XFMEM_UNKNOWN_GROUP_3_START = 0x1048,
   XFMEM_UNKNOWN_GROUP_3_END = 0x104f,
   XFMEM_SETPOSTMTXINFO = 0x1050,
   XFMEM_REGISTERS_END = 0x1058
};

typedef union LitChannel
{
   u32 hex;
   struct
   {
      MatSource matsource : 1;
      u32 enablelighting : 1;
      u32 lightMask0_3 : 4;
      AmbSource ambsource : 1;
      DiffuseFunc diffusefunc : 2;
      AttenuationFunc attnfunc : 2;
      u32 lightMask4_7 : 4;
   };
} LitChannel;

typedef union ClipDisable
{
   u32 hex;
   struct
   {
      u32 disable_clipping_detection : 1;
      u32 disable_trivial_rejection : 1;
      u32 disable_cpoly_clipping_acceleration : 1;
   };
} ClipDisable;

typedef union INVTXSPEC
{
   u32 hex;
   struct
   {
      u32 numcolors : 2;
      NormalCount numnormals : 2;
      u32 numtextures : 4;
   };
} INVTXSPEC;

typedef union TexMtxInfo
{
   u32 hex;
   struct
   {
      u32 unknown : 1;
      u32 projection : 1;
      u32 inputform : 1;
      u32 unknown2 : 1;
      u32 texgentype : 3;
      u32 sourcerow : 5;
      u32 embosssourceshift : 3; /* what generated texcoord to use */
      u32 embosslightshift : 3;  /* light index that is used */
   };
} TexMtxInfo;

typedef union PostMtxInfo
{
   u32 hex;
   struct
   {
      u32 index : 6; /* base row of dual transform matrix */
      u32 unused : 2;
      u32 normalize : 1; /* normalize before send operation */
   };
} PostMtxInfo;

typedef union NumColorChannel
{
   u32 hex;
   struct
   {
      u32 numColorChans : 2;
   };
} NumColorChannel;

typedef union NumTexGen
{
   u32 hex;
   struct
   {
      u32 numTexGens : 4;
   };
} NumTexGen;

typedef union DualTexInfo
{
   u32 hex;
   struct
   {
      u32 enabled : 1;
   };
} DualTexInfo;

typedef struct XFLight
{
   u32 useless[3];
   u8 color[4];
   float cosatt[3];  /* cos attenuation */
   float distatt[3]; /* dist attenuation */

   union
   {
      struct
      {
         float dpos[3];
         float ddir[3]; /* specular lights only */
      };

      struct
      {
         float sdir[3];
         float shalfangle[3]; /* specular lights only */
      };
   };
} XFLight;

typedef struct XFViewport
{
   float wd;
   float ht;
   float zRange;
   float xOrig;
   float yOrig;
   float farZ;
} XFViewport;

typedef struct XFProjection
{
   float rawProjection[6];
   ProjectionType type;
} XFProjection;

typedef struct XFMemory
{
   float posMatrices[256];                  /* 0x0000 - 0x00ff */
   u32 unk0[768];                           /* 0x0100 - 0x03ff */
   float normalMatrices[96];                /* 0x0400 - 0x045f */
   u32 unk1[160];                           /* 0x0460 - 0x04ff */
   float postMatrices[256];                 /* 0x0500 - 0x05ff */
   XFLight lights[8];                       /* 0x0600 - 0x067f */
   u32 unk2[2432];                          /* 0x0680 - 0x0fff */
   u32 error;                               /* 0x1000 */
   u32 diag;                                /* 0x1001 */
   u32 state0;                              /* 0x1002 */
   u32 state1;                              /* 0x1003 */
   u32 xfClock;                             /* 0x1004 */
   ClipDisable clipDisable;                 /* 0x1005 */
   u32 perf0;                               /* 0x1006 */
   u32 perf1;                               /* 0x1007 */
   INVTXSPEC invtxspec;                     /* 0x1008 */
   NumColorChannel numChan;                 /* 0x1009 */
   u32 ambColor[NUM_XF_COLOR_CHANNELS];     /* 0x100a, 0x100b */
   u32 matColor[NUM_XF_COLOR_CHANNELS];     /* 0x100c, 0x100d */
   LitChannel color[NUM_XF_COLOR_CHANNELS]; /* 0x100e, 0x100f */
   LitChannel alpha[NUM_XF_COLOR_CHANNELS]; /* 0x1010, 0x1011 */
   DualTexInfo dualTexTrans;                /* 0x1012 */
   u32 unk3;                                /* 0x1013 */
   u32 unk4;                                /* 0x1014 */
   u32 unk5;                                /* 0x1015 */
   u32 unk6;                                /* 0x1016 */
   u32 unk7;                                /* 0x1017 */
   TMatrixIndexA MatrixIndexA;              /* 0x1018 */
   TMatrixIndexB MatrixIndexB;              /* 0x1019 */
   XFViewport viewport;                     /* 0x101a - 0x101f */
   XFProjection projection;                 /* 0x1020 - 0x1026 */
   u32 unk8[24];                            /* 0x1027 - 0x103e */
   NumTexGen numTexGen;                     /* 0x103f */
   TexMtxInfo texMtxInfo[8];                /* 0x1040 - 0x1047 */
   u32 unk9[8];                             /* 0x1048 - 0x104f */
   PostMtxInfo postMtxInfo[8];              /* 0x1050 - 0x1057 */
} XFMemory;

/* 16 bytes aligned: the matrices are read as vectors */
extern XFMemory xfmem;

/* The eight lights a channel is lit by, none where it is not */
static INLINE u32 lit_channel_light_mask(LitChannel channel)
{
   return channel.enablelighting ? (channel.lightMask0_3 | (channel.lightMask4_7 << 4)) : 0;
}

/* What the FIFO's commands do. count words at data are written from an address on, in XF memory
 * and the registers after it. */
void xf_load_registers(u16 base_address, u8 count, const u8 *data);
/* The same words from an array's index in emulated memory */
void xf_load_indexed(CPArray array, u32 index, u16 address, u8 count);
/* The preprocessing pass hands them to the GPU thread */
void xf_preprocess_indexed(CPArray array, u32 index, u8 count);

RETRO_END_DECLS

/* First bit and width of the fields the generated shaders read */
#define LitChannel_matsource_BITS 0, 1
#define LitChannel_enablelighting_BITS 1, 1
#define LitChannel_lightMask0_3_BITS 2, 4
#define LitChannel_ambsource_BITS 6, 1
#define LitChannel_diffusefunc_BITS 7, 2
#define LitChannel_attnfunc_BITS 9, 2
#define LitChannel_lightMask4_7_BITS 11, 4
#define PostMtxInfo_index_BITS 0, 6
#define PostMtxInfo_normalize_BITS 8, 1
#define TexMtxInfo_projection_BITS 1, 1
#define TexMtxInfo_inputform_BITS 2, 1
#define TexMtxInfo_texgentype_BITS 4, 3
#define TexMtxInfo_sourcerow_BITS 7, 5
#define TexMtxInfo_embosssourceshift_BITS 12, 3
#define TexMtxInfo_embosslightshift_BITS 15, 3

#endif
