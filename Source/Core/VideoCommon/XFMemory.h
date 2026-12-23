// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// X.h defines None to be 0, which causes problems with some of the enums
#undef None

#include "Common/CommonTypes.h"
#include "VideoCommon/CPMemory.h"

constexpr size_t NUM_XF_COLOR_CHANNELS = 2;

// Lighting

// Projection
enum class TexSize : u8
{
  ST = 0,
  STQ = 1
};

// Input form
enum class TexInputForm : u8
{
  AB11 = 0,
  ABC1 = 1
};

enum class NormalCount : u32
{
  None = 0,
  Normal = 1,
  NormalTangentBinormal = 2,
  // Hardware testing indicates that this beahves the same as NormalTangentBinormal.
  // Call of Duty: Black Ops uses this in some cases; see https://bugs.dolphin-emu.org/issues/13070
  Invalid = 3,
};

// Texture generation type
enum class TexGenType : u8
{
  Regular = 0,
  EmbossMap = 1,  // Used when bump mapping
  Color0 = 2,
  Color1 = 3
};

// Source row
enum class SourceRow : u8
{
  Geom = 0,    // Input is abc
  Normal = 1,  // Input is abc
  Colors = 2,
  BinormalT = 3,  // Input is abc
  BinormalB = 4,  // Input is abc
  Tex0 = 5,
  Tex1 = 6,
  Tex2 = 7,
  Tex3 = 8,
  Tex4 = 9,
  Tex5 = 10,
  Tex6 = 11,
  Tex7 = 12
};

enum class MatSource : u32
{
  MatColorRegister = 0,
  Vertex = 1,
};

enum class AmbSource : u32
{
  AmbColorRegister = 0,
  Vertex = 1,
};

// Light diffuse attenuation function
enum class DiffuseFunc : u32
{
  None = 0,
  Sign = 1,
  Clamp = 2
};

// Light attenuation function
enum class AttenuationFunc : u32
{
  None = 0,  // No attenuation
  Spec = 1,  // Point light attenuation
  Dir = 2,   // Directional light attenuation
  Spot = 3   // Spot light attenuation
};

// Projection type
enum class ProjectionType : u32
{
  Perspective = 0,
  Orthographic = 1
};

// Registers and register ranges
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
  XFMEM_SETGPMETRIC = 0x1006,   // Perf0 according to YAGCD
  XFMEM_UNKNOWN_1007 = 0x1007,  // Perf1 according to YAGCD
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
  // XFMEM_SETPROJECTIONB = 0x1021,
  // XFMEM_SETPROJECTIONC = 0x1022,
  // XFMEM_SETPROJECTIOND = 0x1023,
  // XFMEM_SETPROJECTIONE = 0x1024,
  // XFMEM_SETPROJECTIONF = 0x1025,
  // XFMEM_SETPROJECTIONORTHO = 0x1026,
  XFMEM_UNKNOWN_GROUP_2_START = 0x1027,
  XFMEM_UNKNOWN_GROUP_2_END = 0x103e,
  XFMEM_SETNUMTEXGENS = 0x103f,
  XFMEM_SETTEXMTXINFO = 0x1040,
  XFMEM_UNKNOWN_GROUP_3_START = 0x1048,
  XFMEM_UNKNOWN_GROUP_3_END = 0x104f,
  XFMEM_SETPOSTMTXINFO = 0x1050,
  XFMEM_REGISTERS_END = 0x1058,
};

union LitChannel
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

  unsigned int GetFullLightMask() const
  {
    return enablelighting ? (lightMask0_3 | (lightMask4_7 << 4)) : 0;
  }
};

union ClipDisable
{
  u32 hex;
  struct
  {
    u32 disable_clipping_detection : 1;
    u32 disable_trivial_rejection : 1;
    u32 disable_cpoly_clipping_acceleration : 1;
  };
};

union INVTXSPEC
{
  u32 hex;
  struct
  {
    u32 numcolors : 2;
    NormalCount numnormals : 2;
    u32 numtextures : 4;
  };
};

union TexMtxInfo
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
    u32 embosssourceshift : 3;  // what generated texcoord to use
    u32 embosslightshift : 3;   // light index that is used
  };
};

union PostMtxInfo
{
  u32 hex;
  struct
  {
    u32 index : 6;      // base row of dual transform matrix
    u32 unused : 2;     //
    u32 normalize : 1;  // normalize before send operation
  };
};

union NumColorChannel
{
  u32 hex;
  struct
  {
    u32 numColorChans : 2;
  };
};

union NumTexGen
{
  u32 hex;
  struct
  {
    u32 numTexGens : 4;
  };
};

union DualTexInfo
{
  u32 hex;
  struct
  {
    u32 enabled : 1;
  };
};

struct Light
{
  u32 useless[3];
  u8 color[4];
  float cosatt[3];   // cos attenuation
  float distatt[3];  // dist attenuation

  union
  {
    struct
    {
      float dpos[3];
      float ddir[3];  // specular lights only
    };

    struct
    {
      float sdir[3];
      float shalfangle[3];  // specular lights only
    };
  };
};

struct Viewport
{
  float wd;
  float ht;
  float zRange;
  float xOrig;
  float yOrig;
  float farZ;
};

struct Projection
{
  float rawProjection[6];
  ProjectionType type;
};

struct alignas(16) XFMemory
{
  float posMatrices[256];                   // 0x0000 - 0x00ff
  u32 unk0[768];                            // 0x0100 - 0x03ff
  float normalMatrices[96];                 // 0x0400 - 0x045f
  u32 unk1[160];                            // 0x0460 - 0x04ff
  float postMatrices[256];                  // 0x0500 - 0x05ff
  Light lights[8];                          // 0x0600 - 0x067f
  u32 unk2[2432];                           // 0x0680 - 0x0fff
  u32 error;                                // 0x1000
  u32 diag;                                 // 0x1001
  u32 state0;                               // 0x1002
  u32 state1;                               // 0x1003
  u32 xfClock;                              // 0x1004
  ClipDisable clipDisable;                  // 0x1005
  u32 perf0;                                // 0x1006
  u32 perf1;                                // 0x1007
  INVTXSPEC invtxspec;                      // 0x1008
  NumColorChannel numChan;                  // 0x1009
  u32 ambColor[NUM_XF_COLOR_CHANNELS];      // 0x100a, 0x100b
  u32 matColor[NUM_XF_COLOR_CHANNELS];      // 0x100c, 0x100d
  LitChannel color[NUM_XF_COLOR_CHANNELS];  // 0x100e, 0x100f
  LitChannel alpha[NUM_XF_COLOR_CHANNELS];  // 0x1010, 0x1011
  DualTexInfo dualTexTrans;                 // 0x1012
  u32 unk3;                                 // 0x1013
  u32 unk4;                                 // 0x1014
  u32 unk5;                                 // 0x1015
  u32 unk6;                                 // 0x1016
  u32 unk7;                                 // 0x1017
  TMatrixIndexA MatrixIndexA;               // 0x1018
  TMatrixIndexB MatrixIndexB;               // 0x1019
  Viewport viewport;                        // 0x101a - 0x101f
  Projection projection;                    // 0x1020 - 0x1026
  u32 unk8[24];                             // 0x1027 - 0x103e
  NumTexGen numTexGen;                      // 0x103f
  TexMtxInfo texMtxInfo[8];                 // 0x1040 - 0x1047
  u32 unk9[8];                              // 0x1048 - 0x104f
  PostMtxInfo postMtxInfo[8];               // 0x1050 - 0x1057
};
static_assert(sizeof(XFMemory) == sizeof(u32) * XFMEM_REGISTERS_END);

extern XFMemory xfmem;

void LoadXFReg(u16 base_address, u8 transfer_size, const u8* data);
void LoadIndexedXF(CPArray array, u32 index, u16 address, u8 size);
void PreprocessIndexedXF(CPArray array, u32 index, u16 address, u8 size);

// First bit and width of the fields the generated shaders read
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
