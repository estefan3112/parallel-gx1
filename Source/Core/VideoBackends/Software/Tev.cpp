// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Software/Tev.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"

#include "Core/System.h"

#include "VideoBackends/Software/SWBoundingBox.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoBackends/Software/TextureSampler.h"

#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/XFMemory.h"

static inline s16 Clamp255(s16 in)
{
  return std::clamp<s16>(in, 0, 255);
}

static inline s16 Clamp1024(s16 in)
{
  return std::clamp<s16>(in, -1024, 1023);
}

void Tev::SetRasColor(RasColorChan colorChan, u32 swaptable)
{
  switch (colorChan)
  {
  case RAS_COLOR_CHAN_COLOR0:
  {
    const u8* color = Color[0];
    ColorChannel swap[4];
    tev_swap_table(&bpmem.tevksel, swaptable, swap);
    RasColor.r = color[u32(swap[0])];
    RasColor.g = color[u32(swap[1])];
    RasColor.b = color[u32(swap[2])];
    RasColor.a = color[u32(swap[3])];
  }
  break;
  case RAS_COLOR_CHAN_COLOR1:
  {
    const u8* color = Color[1];
    ColorChannel swap[4];
    tev_swap_table(&bpmem.tevksel, swaptable, swap);
    RasColor.r = color[u32(swap[0])];
    RasColor.g = color[u32(swap[1])];
    RasColor.b = color[u32(swap[2])];
    RasColor.a = color[u32(swap[3])];
  }
  break;
  case RAS_COLOR_CHAN_ALPHA_BUMP:
  {
    RasColor = TevColor::All(AlphaBump);
  }
  break;
  case RAS_COLOR_CHAN_NORMALIZED_ALPHA_BUMP:
  {
    const u8 normalized = AlphaBump | AlphaBump >> 5;
    RasColor = TevColor::All(normalized);
  }
  break;
  default:
  {
    if (colorChan != RAS_COLOR_CHAN_ZERO)
      PanicAlert("Invalid ras color channel: %u", static_cast<unsigned>(colorChan));

    RasColor = TevColor::All(0);
  }
  break;
  }
}

// cc and ac are the words of the stage's color and alpha combiners
void Tev::DrawColorRegular(u32 cc, const InputRegType inputs[4])
{
  const u32 scale = common_bits(cc, ColorCombiner_scale_BITS);
  const u32 lshift = s_ScaleLShiftLUT[scale];
  const u32 rshift = s_ScaleRShiftLUT[scale];
  const s32 bias = s_BiasLUT[common_bits(cc, ColorCombiner_bias_BITS)];
  const bool sub = common_bits(cc, ColorCombiner_op_BITS) == (u32)TEV_OP_SUB;
  const s32 round = scale == (u32)TEV_SCALE_DIVIDE2 ? 0 : sub ? 127 : 128;
  TevColor& dest = Reg[common_bits(cc, ColorCombiner_dest_BITS)];

  for (int i = BLU_C; i <= RED_C; i++)
  {
    const InputRegType& InputReg = inputs[i];

    const u16 c = InputReg.c + (InputReg.c >> 7);

    s32 temp = InputReg.a * (256 - c) + (InputReg.b * c);
    temp <<= lshift;
    temp += round;
    temp >>= 8;
    temp = sub ? -temp : temp;

    s32 result = ((InputReg.d + bias) << lshift) + temp;
    result = result >> rshift;

    dest[i] = result;
  }
}

void Tev::DrawColorCompare(const ColorCombiner& cc, const InputRegType inputs[4])
{
  for (int i = BLU_C; i <= RED_C; i++)
  {
    u32 a, b;
    switch (cc.compare_mode)
    {
    case TEV_COMPARE_MODE_R8:
      a = inputs[RED_C].a;
      b = inputs[RED_C].b;
      break;

    case TEV_COMPARE_MODE_GR16:
      a = (inputs[GRN_C].a << 8) | inputs[RED_C].a;
      b = (inputs[GRN_C].b << 8) | inputs[RED_C].b;
      break;

    case TEV_COMPARE_MODE_BGR24:
      a = (inputs[BLU_C].a << 16) | (inputs[GRN_C].a << 8) | inputs[RED_C].a;
      b = (inputs[BLU_C].b << 16) | (inputs[GRN_C].b << 8) | inputs[RED_C].b;
      break;

    case TEV_COMPARE_MODE_RGB8:
      a = inputs[i].a;
      b = inputs[i].b;
      break;

    default:
      PanicAlert("Invalid compare mode %u", static_cast<unsigned>(cc.compare_mode));
      continue;
    }

    if (cc.comparison == TEV_COMPARISON_GT)
      Reg[u32(cc.dest)][i] = inputs[i].d + ((a > b) ? inputs[i].c : 0);
    else
      Reg[u32(cc.dest)][i] = inputs[i].d + ((a == b) ? inputs[i].c : 0);
  }
}

void Tev::DrawAlphaRegular(u32 ac, const InputRegType inputs[4])
{
  const u32 scale = common_bits(ac, AlphaCombiner_scale_BITS);
  const u32 lshift = s_ScaleLShiftLUT[scale];
  const s32 bias = s_BiasLUT[common_bits(ac, AlphaCombiner_bias_BITS)];
  const bool sub = common_bits(ac, AlphaCombiner_op_BITS) == (u32)TEV_OP_SUB;
  const InputRegType& InputReg = inputs[ALP_C];

  const u16 c = InputReg.c + (InputReg.c >> 7);

  s32 temp = InputReg.a * (256 - c) + (InputReg.b * c);
  temp <<= lshift;
  temp += (scale == (u32)TEV_SCALE_DIVIDE2) ? 0 : sub ? 127 : 128;
  temp = sub ? (-temp >> 8) : (temp >> 8);

  s32 result = ((InputReg.d + bias) << lshift) + temp;
  result = result >> s_ScaleRShiftLUT[scale];

  Reg[common_bits(ac, AlphaCombiner_dest_BITS)].a = result;
}

void Tev::DrawAlphaCompare(const AlphaCombiner& ac, const InputRegType inputs[4])
{
  u32 a, b;
  switch (ac.compare_mode)
  {
  case TEV_COMPARE_MODE_R8:
    a = inputs[RED_C].a;
    b = inputs[RED_C].b;
    break;

  case TEV_COMPARE_MODE_GR16:
    a = (inputs[GRN_C].a << 8) | inputs[RED_C].a;
    b = (inputs[GRN_C].b << 8) | inputs[RED_C].b;
    break;

  case TEV_COMPARE_MODE_BGR24:
    a = (inputs[BLU_C].a << 16) | (inputs[GRN_C].a << 8) | inputs[RED_C].a;
    b = (inputs[BLU_C].b << 16) | (inputs[GRN_C].b << 8) | inputs[RED_C].b;
    break;

  case TEV_COMPARE_MODE_A8:
    a = inputs[ALP_C].a;
    b = inputs[ALP_C].b;
    break;

  default:
    PanicAlert("Invalid compare mode %u", static_cast<unsigned>(ac.compare_mode));
    return;
  }

  if (ac.comparison == TEV_COMPARISON_GT)
    Reg[u32(ac.dest)].a = inputs[ALP_C].d + ((a > b) ? inputs[ALP_C].c : 0);
  else
    Reg[u32(ac.dest)].a = inputs[ALP_C].d + ((a == b) ? inputs[ALP_C].c : 0);
}

static bool AlphaCompare(int alpha, int ref, CompareMode comp)
{
  switch (comp)
  {
  case COMPARE_MODE_ALWAYS:
    return true;
  case COMPARE_MODE_NEVER:
    return false;
  case COMPARE_MODE_LEQUAL:
    return alpha <= ref;
  case COMPARE_MODE_LESS:
    return alpha < ref;
  case COMPARE_MODE_GEQUAL:
    return alpha >= ref;
  case COMPARE_MODE_GREATER:
    return alpha > ref;
  case COMPARE_MODE_EQUAL:
    return alpha == ref;
  case COMPARE_MODE_NEQUAL:
    return alpha != ref;
  default:
    PanicAlert("Invalid compare mode %u", static_cast<unsigned>(comp));
    return true;
  }
}

static bool TevAlphaTest(int alpha)
{
  const bool comp0 = AlphaCompare(alpha, bpmem.alpha_test.ref0, bpmem.alpha_test.comp0);
  const bool comp1 = AlphaCompare(alpha, bpmem.alpha_test.ref1, bpmem.alpha_test.comp1);

  switch (bpmem.alpha_test.logic)
  {
  case ALPHA_TEST_OP_AND:
    return comp0 && comp1;
  case ALPHA_TEST_OP_OR:
    return comp0 || comp1;
  case ALPHA_TEST_OP_XOR:
    return comp0 ^ comp1;
  case ALPHA_TEST_OP_XNOR:
    return !(comp0 ^ comp1);
  default:
    PanicAlert("Invalid AlphaTestOp %u", static_cast<unsigned>(bpmem.alpha_test.logic));
    return true;
  }
}

static inline s32 WrapIndirectCoord(s32 coord, IndTexWrap wrapMode)
{
  switch (wrapMode)
  {
  case IND_TEX_WRAP_OFF:
    return coord;
  case IND_TEX_WRAP_256:
    return (coord & ((256 << 7) - 1));
  case IND_TEX_WRAP_128:
    return (coord & ((128 << 7) - 1));
  case IND_TEX_WRAP_64:
    return (coord & ((64 << 7) - 1));
  case IND_TEX_WRAP_32:
    return (coord & ((32 << 7) - 1));
  case IND_TEX_WRAP_16:
    return (coord & ((16 << 7) - 1));
  case IND_TEX_WRAP_0:
    return 0;
  default:
    PanicAlert("Invalid indirect wrap mode %u", static_cast<unsigned>(wrapMode));
    return 0;
  }
}

void Tev::Indirect(unsigned int stageNum, s32 s, s32 t)
{
  const u32 indirect = bpmem.tevind[stageNum].fullhex;
  const u32 matrix_index = common_bits(indirect, TevStageIndirect_matrix_index_BITS);
  const u8* indmap = IndirectTex[common_bits(indirect, TevStageIndirect_bt_BITS)];

  s32 indcoord[3];

  // alpha bump select
  switch ((IndTexBumpAlpha)common_bits(indirect, TevStageIndirect_bs_BITS))
  {
  case IND_TEX_BUMP_ALPHA_OFF:
    AlphaBump = 0;
    break;
  case IND_TEX_BUMP_ALPHA_S:
    AlphaBump = indmap[TextureSampler::ALP_SMP];
    break;
  case IND_TEX_BUMP_ALPHA_T:
    AlphaBump = indmap[TextureSampler::BLU_SMP];
    break;
  case IND_TEX_BUMP_ALPHA_U:
    AlphaBump = indmap[TextureSampler::GRN_SMP];
    break;
  default:
    PanicAlert("Invalid alpha bump %u", common_bits(indirect, TevStageIndirect_bs_BITS));
    return;
  }

  // bias select
  const s16 biasValue =
      common_bits(indirect, TevStageIndirect_fmt_BITS) == (u32)IND_TEX_FORMAT_8 ? -128 : 1;
  s16 bias[3];
  bias[0] = (indirect & COMMON_BIT(4)) ? biasValue : 0;
  bias[1] = (indirect & COMMON_BIT(5)) ? biasValue : 0;
  bias[2] = (indirect & COMMON_BIT(6)) ? biasValue : 0;

  // format
  switch ((IndTexFormat)common_bits(indirect, TevStageIndirect_fmt_BITS))
  {
  case IND_TEX_FORMAT_8:
    indcoord[0] = indmap[TextureSampler::ALP_SMP] + bias[0];
    indcoord[1] = indmap[TextureSampler::BLU_SMP] + bias[1];
    indcoord[2] = indmap[TextureSampler::GRN_SMP] + bias[2];
    AlphaBump = AlphaBump & 0xf8;
    break;
  case IND_TEX_FORMAT_5:
    indcoord[0] = (indmap[TextureSampler::ALP_SMP] >> 3) + bias[0];
    indcoord[1] = (indmap[TextureSampler::BLU_SMP] >> 3) + bias[1];
    indcoord[2] = (indmap[TextureSampler::GRN_SMP] >> 3) + bias[2];
    AlphaBump = AlphaBump << 5;
    break;
  case IND_TEX_FORMAT_4:
    indcoord[0] = (indmap[TextureSampler::ALP_SMP] >> 4) + bias[0];
    indcoord[1] = (indmap[TextureSampler::BLU_SMP] >> 4) + bias[1];
    indcoord[2] = (indmap[TextureSampler::GRN_SMP] >> 4) + bias[2];
    AlphaBump = AlphaBump << 4;
    break;
  case IND_TEX_FORMAT_3:
    indcoord[0] = (indmap[TextureSampler::ALP_SMP] >> 5) + bias[0];
    indcoord[1] = (indmap[TextureSampler::BLU_SMP] >> 5) + bias[1];
    indcoord[2] = (indmap[TextureSampler::GRN_SMP] >> 5) + bias[2];
    AlphaBump = AlphaBump << 3;
    break;
  default:
    PanicAlert("Invalid indirect format %u", common_bits(indirect, TevStageIndirect_fmt_BITS));
    return;
  }

  const IndTexWrap sw = (IndTexWrap)common_bits(indirect, TevStageIndirect_sw_BITS);
  const IndTexWrap tw = (IndTexWrap)common_bits(indirect, TevStageIndirect_tw_BITS);
  s32 indtevtrans[2] = {0, 0};

  // matrix multiply - results might overflow, but we don't care since we only use the lower 24 bits
  // of the result.
  if (matrix_index != (u32)IND_MTX_INDEX_OFF)
  {
    const IND_MTX& indmtx = bpmem.indmtx[matrix_index - 1];

    const int shift = 17 - ind_mtx_scale(&indmtx);

    switch ((IndMtxId)common_bits(indirect, TevStageIndirect_matrix_id_BITS))
    {
    case IND_MTX_ID_INDIRECT:
      // matrix values are S0.10, output format is S17.7, so divide by 8
      indtevtrans[0] = (indmtx.col0.ma * indcoord[0] + indmtx.col1.mc * indcoord[1] +
                        indmtx.col2.me * indcoord[2]) >>
                       3;
      indtevtrans[1] = (indmtx.col0.mb * indcoord[0] + indmtx.col1.md * indcoord[1] +
                        indmtx.col2.mf * indcoord[2]) >>
                       3;
      break;
    case IND_MTX_ID_S:
      // s is S17.7, matrix elements are divided by 256, output is S17.7, so divide by 256. - TODO:
      // Maybe, since s is actually stored as S24, we should divide by 256*64?
      indtevtrans[0] = s * indcoord[0] / 256;
      indtevtrans[1] = t * indcoord[0] / 256;
      break;
    case IND_MTX_ID_T:
      indtevtrans[0] = s * indcoord[1] / 256;
      indtevtrans[1] = t * indcoord[1] / 256;
      break;
    default:
      PanicAlert("Invalid indirect matrix ID %u",
                 common_bits(indirect, TevStageIndirect_matrix_id_BITS));
      return;
    }

    indtevtrans[0] = shift >= 0 ? indtevtrans[0] >> shift : indtevtrans[0] << -shift;
    indtevtrans[1] = shift >= 0 ? indtevtrans[1] >> shift : indtevtrans[1] << -shift;
  }
  else
  {
    // If matrix_index is Off (0), matrix_id should be Indirect (0)
    ASSERT(common_bits(indirect, TevStageIndirect_matrix_id_BITS) == (u32)IND_MTX_ID_INDIRECT);
  }

  if (indirect & COMMON_BIT(TevStageIndirect_fb_addprev_SHIFT))
  {
    TexCoord.s += (int)(WrapIndirectCoord(s, sw) + indtevtrans[0]);
    TexCoord.t += (int)(WrapIndirectCoord(t, tw) + indtevtrans[1]);
  }
  else
  {
    TexCoord.s = (int)(WrapIndirectCoord(s, sw) + indtevtrans[0]);
    TexCoord.t = (int)(WrapIndirectCoord(t, tw) + indtevtrans[1]);
  }
}

void Tev::Draw()
{
  ASSERT(Position[0] >= 0 && Position[0] < s32(EFB_WIDTH));
  ASSERT(Position[1] >= 0 && Position[1] < s32(EFB_HEIGHT));


  auto& system = Core::System::GetInstance();
  auto& pixel_shader_manager = system.GetPixelShaderManager();

  // initial color values
  for (int i = 0; i < 4; i++)
  {
    Reg[i].r = pixel_shader_manager.constants.colors[i][0];
    Reg[i].g = pixel_shader_manager.constants.colors[i][1];
    Reg[i].b = pixel_shader_manager.constants.colors[i][2];
    Reg[i].a = pixel_shader_manager.constants.colors[i][3];
  }

  const u32 num_texgens = bpmem.genMode.numtexgens;
  const u32 num_stages = bpmem.genMode.numtevstages;

  for (unsigned int stageNum = 0; stageNum < bpmem.genMode.numindstages; stageNum++)
  {
    const int stageNum2 = stageNum >> 1;
    const int stageOdd = stageNum & 1;

    u32 texcoordSel = iref_texcoord(bpmem.tevindref, stageNum);
    const u32 texmap = iref_texmap(bpmem.tevindref, stageNum);

    // Quirk: when the tex coord is not less than the number of tex gens (i.e. the tex coord does
    // not exist), then tex coord 0 is used (though sometimes glitchy effects happen on console).
    // This affects the Mario portrait in Luigi's Mansion, where the developers forgot to set
    // the number of tex gens to 2 (bug 11462).
    if (texcoordSel >= num_texgens)
      texcoordSel = 0;

    const TEXSCALE& texscale = bpmem.texscale[stageNum2];
    const s32 scaleS = stageOdd ? texscale.ss1 : texscale.ss0;
    const s32 scaleT = stageOdd ? texscale.ts1 : texscale.ts0;

    TextureSampler::Sample(Uv[texcoordSel].s >> scaleS, Uv[texcoordSel].t >> scaleT,
                           IndirectLod[stageNum], IndirectLinear[stageNum], texmap,
                           IndirectTex[stageNum]);
  }

  for (unsigned int stageNum = 0; stageNum <= num_stages; stageNum++)
  {
    const int stageNum2 = stageNum >> 1;
    const int stageOdd = stageNum & 1;
    // of an odd stage, moved down to where the even one's is
    const u32 order = bpmem.tevorders[stageNum2].hex >> (stageOdd ? 12 : 0);
    const u32 ksel = bpmem.tevksel.ksel[stageNum2].hex >> (stageOdd ? 10 : 0);

    // stage combiners
    const TevStageCombiner& combiner = bpmem.combiners[stageNum];
    const u32 cc = combiner.colorC.hex;
    const u32 ac = combiner.alphaC.hex;

    u32 texcoordSel = common_bits(order, TwoTevStageOrders_texcoord_even_BITS);
    const u32 texmap = common_bits(order, TwoTevStageOrders_texmap_even_BITS);

    // Quirk: when the tex coord is not less than the number of tex gens (i.e. the tex coord does
    // not exist), then tex coord 0 is used (though sometimes glitchy effects happen on console).
    if (texcoordSel >= num_texgens)
      texcoordSel = 0;

    Indirect(stageNum, Uv[texcoordSel].s, Uv[texcoordSel].t);

    // sample texture
    if (order & COMMON_BIT(TwoTevStageOrders_enable_tex_even_SHIFT))
    {
      // RGBA
      u8 texel[4];

      if (num_texgens > 0)
      {
        TextureSampler::Sample(TexCoord.s, TexCoord.t, TextureLod[stageNum],
                               TextureLinear[stageNum], texmap, texel);
      }
      else
      {
        // It seems like the result is always black when no tex coords are enabled, but further
        // hardware testing is needed.
        std::memset(texel, 0, 4);
      }

      RawTexColor.r = texel[u32(COLOR_CHANNEL_RED)];
      RawTexColor.g = texel[u32(COLOR_CHANNEL_GREEN)];
      RawTexColor.b = texel[u32(COLOR_CHANNEL_BLUE)];
      RawTexColor.a = texel[u32(COLOR_CHANNEL_ALPHA)];

      ColorChannel swap[4];
      tev_swap_table(&bpmem.tevksel, common_bits(ac, AlphaCombiner_tswap_BITS), swap);
      TexColor.r = texel[u32(swap[0])];
      TexColor.g = texel[u32(swap[1])];
      TexColor.b = texel[u32(swap[2])];
      TexColor.a = texel[u32(swap[3])];
    }

    // set konst for this stage
    const auto& konst_color = m_KonstLUT[common_bits(ksel, TevKSel_kcsel_even_BITS)];
    StageKonst.r = konst_color.r;
    StageKonst.g = konst_color.g;
    StageKonst.b = konst_color.b;
    StageKonst.a = m_KonstLUT[common_bits(ksel, TevKSel_kasel_even_BITS)].a;

    // set color
    SetRasColor((RasColorChan)common_bits(order, TwoTevStageOrders_colorchan_even_BITS),
                common_bits(ac, AlphaCombiner_rswap_BITS));

    // combine inputs
    InputRegType inputs[4];
    const auto& color_a = m_ColorInputLUT[common_bits(cc, ColorCombiner_a_BITS)];
    const auto& color_b = m_ColorInputLUT[common_bits(cc, ColorCombiner_b_BITS)];
    const auto& color_c = m_ColorInputLUT[common_bits(cc, ColorCombiner_c_BITS)];
    const auto& color_d = m_ColorInputLUT[common_bits(cc, ColorCombiner_d_BITS)];
    inputs[BLU_C].a = color_a.b;
    inputs[BLU_C].b = color_b.b;
    inputs[BLU_C].c = color_c.b;
    inputs[BLU_C].d = color_d.b;
    inputs[GRN_C].a = color_a.g;
    inputs[GRN_C].b = color_b.g;
    inputs[GRN_C].c = color_c.g;
    inputs[GRN_C].d = color_d.g;
    inputs[RED_C].a = color_a.r;
    inputs[RED_C].b = color_b.r;
    inputs[RED_C].c = color_c.r;
    inputs[RED_C].d = color_d.r;
    inputs[ALP_C].a = m_AlphaInputLUT[common_bits(ac, AlphaCombiner_a_BITS)].a;
    inputs[ALP_C].b = m_AlphaInputLUT[common_bits(ac, AlphaCombiner_b_BITS)].a;
    inputs[ALP_C].c = m_AlphaInputLUT[common_bits(ac, AlphaCombiner_c_BITS)].a;
    inputs[ALP_C].d = m_AlphaInputLUT[common_bits(ac, AlphaCombiner_d_BITS)].a;

    TevColor& color_dest = Reg[common_bits(cc, ColorCombiner_dest_BITS)];
    TevColor& alpha_dest = Reg[common_bits(ac, AlphaCombiner_dest_BITS)];

    if (common_bits(cc, ColorCombiner_bias_BITS) != (u32)TEV_BIAS_COMPARE)
      DrawColorRegular(cc, inputs);
    else
      DrawColorCompare(combiner.colorC, inputs);

    if (common_bits(cc, ColorCombiner_clamp_BITS))
    {
      color_dest.r = Clamp255(color_dest.r);
      color_dest.g = Clamp255(color_dest.g);
      color_dest.b = Clamp255(color_dest.b);
    }
    else
    {
      color_dest.r = Clamp1024(color_dest.r);
      color_dest.g = Clamp1024(color_dest.g);
      color_dest.b = Clamp1024(color_dest.b);
    }

    if (common_bits(ac, AlphaCombiner_bias_BITS) != (u32)TEV_BIAS_COMPARE)
      DrawAlphaRegular(ac, inputs);
    else
      DrawAlphaCompare(combiner.alphaC, inputs);

    if (common_bits(ac, AlphaCombiner_clamp_BITS))
      alpha_dest.a = Clamp255(alpha_dest.a);
    else
      alpha_dest.a = Clamp1024(alpha_dest.a);
  }

  // convert to 8 bits per component
  // the results of the last tev stage are put onto the screen,
  // regardless of the used destination register - TODO: Verify!
  const auto& color_index = bpmem.combiners[num_stages].colorC.dest;
  const auto& alpha_index = bpmem.combiners[num_stages].alphaC.dest;
  u8 output[4] = {(u8)Reg[u32(alpha_index)].a, (u8)Reg[u32(color_index)].b,
                  (u8)Reg[u32(color_index)].g, (u8)Reg[u32(color_index)].r};

  if (!TevAlphaTest(output[ALP_C]))
    return;

  // z texture
  if (bpmem.ztex2.op != ZTEX_OP_DISABLED)
  {
    u32 ztex = bpmem.ztex1.bias;
    switch (bpmem.ztex2.type)
    {
    case ZTEX_FORMAT_U8:
      ztex += RawTexColor[ALP_C];
      break;
    case ZTEX_FORMAT_U16:
      ztex += RawTexColor[ALP_C] << 8 | RawTexColor[RED_C];
      break;
    case ZTEX_FORMAT_U24:
      ztex += RawTexColor[RED_C] << 16 | RawTexColor[GRN_C] << 8 | RawTexColor[BLU_C];
      break;
    default:
      PanicAlert("Invalid ztex format %u", static_cast<unsigned>(bpmem.ztex2.type));
    }

    if (bpmem.ztex2.op == ZTEX_OP_ADD)
      ztex += Position[2];

    Position[2] = ztex & 0x00ffffff;
  }

  // fog
  if (bpmem.fog.c_proj_fsel.fsel != FOG_TYPE_OFF)
  {
    float ze;

    if (bpmem.fog.c_proj_fsel.proj == FOG_PROJECTION_PERSPECTIVE)
    {
      // perspective
      // ze = A/(B - (Zs >> B_SHF))
      const s32 denom = bpmem.fog.b_magnitude - (Position[2] >> bpmem.fog.b_shift);
      // in addition downscale magnitude and zs to 0.24 bits
      ze = (fog_params_a(&bpmem.fog) * 16777215.0f) / static_cast<float>(denom);
    }
    else
    {
      // orthographic
      // ze = a*Zs
      // in addition downscale zs to 0.24 bits
      ze = fog_params_a(&bpmem.fog) * (static_cast<float>(Position[2]) / 16777215.0f);
    }

    if (bpmem.fogRange.Base.Enabled)
    {
      // TODO: This is untested and should definitely be checked against real hw.
      // - No idea if offset is really normalized against the viewport width or against the
      // projection matrix or yet something else
      // - scaling of the "k" coefficient isn't clear either.

      // First, calculate the offset from the viewport center (normalized to 0..1)
      const float offset = (Position[0] - (static_cast<s32>(bpmem.fogRange.Base.Center) - 342)) /
                           static_cast<float>(xfmem.viewport.wd);

      // Based on that, choose the index such that points which are far away from the z-axis use the
      // 10th "k" value and such that central points use the first value.
      // A viewport without width has no offset (0/0), which takes the first value too.
      float floatindex = 9.f - std::abs(offset) * 9.f;
      floatindex = floatindex > 0.f ? std::min(floatindex, 9.f) : 0.f;

      // Get the two closest integer indices, look up the corresponding samples
      const int indexlower = std::min((int)floatindex, 8);
      const int indexupper = indexlower + 1;
      // Look up coefficient... Seems like multiplying by 4 makes Fortune Street work properly (fog
      // is too strong without the factor)
      const float klower = fog_range_k(bpmem.fogRange.K[indexlower / 2], indexlower % 2) * 4.f;
      const float kupper = fog_range_k(bpmem.fogRange.K[indexupper / 2], indexupper % 2) * 4.f;

      // linearly interpolate the samples and multiple ze by the resulting adjustment factor
      const float factor = indexupper - floatindex;
      const float k = klower * factor + kupper * (1.f - factor);
      const float x_adjust = sqrt(offset * offset + k * k) / k;
      ze *= x_adjust;  // NOTE: This is basically dividing by a cosine (hidden behind
                       // GXInitFogAdjTable): 1/cos = c/b = sqrt(a^2+b^2)/b
    }

    ze -= fog_params_c(&bpmem.fog);

    // clamp 0 to 1, and no fog where there is no depth to go by (0/0)
    float fog = ze > 0.f ? std::min(ze, 1.f) : 0.f;

    switch (bpmem.fog.c_proj_fsel.fsel)
    {
    case FOG_TYPE_EXP:
      fog = 1.0f - pow(2.0f, -8.0f * fog);
      break;
    case FOG_TYPE_EXP_SQ:
      fog = 1.0f - pow(2.0f, -8.0f * fog * fog);
      break;
    case FOG_TYPE_BACKWARDS_EXP:
      fog = 1.0f - fog;
      fog = pow(2.0f, -8.0f * fog);
      break;
    case FOG_TYPE_BACKWARDS_EXP_SQ:
      fog = 1.0f - fog;
      fog = pow(2.0f, -8.0f * fog * fog);
      break;
    default:
      break;
    }

    // lerp from output to fog color
    const u32 fogInt = (u32)(fog * 256);
    const u32 invFog = 256 - fogInt;

    output[RED_C] = (output[RED_C] * invFog + fogInt * bpmem.fog.color.r) >> 8;
    output[GRN_C] = (output[GRN_C] * invFog + fogInt * bpmem.fog.color.g) >> 8;
    output[BLU_C] = (output[BLU_C] * invFog + fogInt * bpmem.fog.color.b) >> 8;
  }

  if (bp_emulated_z(&bpmem) == EMULATED_Z_LATE)
  {
    // TODO: Check against hw if these values get incremented even if depth testing is disabled
    EfbInterface::IncPerfCounterQuadCount(GFX_QUERY_ZCOMP_INPUT);

    if (!EfbInterface::ZCompare(Position[0], Position[1], Position[2]))
      return;

    EfbInterface::IncPerfCounterQuadCount(GFX_QUERY_ZCOMP_OUTPUT);
  }

  // The GC/Wii GPU rasterizes in 2x2 pixel groups, so bounding box values will be rounded to the
  // extents of these groups, rather than the exact pixel.
  sw_bounding_box_update(static_cast<u16>(Position[0] & ~1), static_cast<u16>(Position[0] | 1),
                         static_cast<u16>(Position[1] & ~1), static_cast<u16>(Position[1] | 1));

  EfbInterface::IncPerfCounterQuadCount(GFX_QUERY_BLEND_INPUT);

  EfbInterface::BlendTev(Position[0], Position[1], output);
}

void Tev::SetKonstColors()
{
  auto& system = Core::System::GetInstance();
  auto& pixel_shader_manager = system.GetPixelShaderManager();

  for (int i = 0; i < 4; i++)
  {
    KonstantColors[i].r = pixel_shader_manager.constants.kcolors[i][0];
    KonstantColors[i].g = pixel_shader_manager.constants.kcolors[i][1];
    KonstantColors[i].b = pixel_shader_manager.constants.kcolors[i][2];
    KonstantColors[i].a = pixel_shader_manager.constants.kcolors[i][3];
  }
}
