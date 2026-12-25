/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/JitAsmCommon.h"

const PPC_ALIGNED(16) u8 pbswapShuffle1x4[16] = {
   3, 2, 1, 0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
const PPC_ALIGNED(16) u8 pbswapShuffle2x4[16] = {
   3, 2, 1, 0, 7, 6, 5, 4, 8, 9, 10, 11, 12, 13, 14, 15};

/* A power of two and its inverse, for each of a pair */
#define POWER(n) ((float)(UINT64_C(1) << (n)))
#define UP(n) POWER(n), POWER(n)
#define DOWN(n) 1.0f / POWER(n), 1.0f / POWER(n)

/* By a GQR's scale, 6 bits with a sign */
const PPC_ALIGNED(16) float m_quantizeTableS[128] = {
   UP(0), UP(1), UP(2), UP(3),
   UP(4), UP(5), UP(6), UP(7),
   UP(8), UP(9), UP(10), UP(11),
   UP(12), UP(13), UP(14), UP(15),
   UP(16), UP(17), UP(18), UP(19),
   UP(20), UP(21), UP(22), UP(23),
   UP(24), UP(25), UP(26), UP(27),
   UP(28), UP(29), UP(30), UP(31),
   DOWN(32), DOWN(31), DOWN(30), DOWN(29),
   DOWN(28), DOWN(27), DOWN(26), DOWN(25),
   DOWN(24), DOWN(23), DOWN(22), DOWN(21),
   DOWN(20), DOWN(19), DOWN(18), DOWN(17),
   DOWN(16), DOWN(15), DOWN(14), DOWN(13),
   DOWN(12), DOWN(11), DOWN(10), DOWN(9),
   DOWN(8), DOWN(7), DOWN(6), DOWN(5),
   DOWN(4), DOWN(3), DOWN(2), DOWN(1)
};

const PPC_ALIGNED(16) float m_dequantizeTableS[128] = {
   DOWN(0), DOWN(1), DOWN(2), DOWN(3),
   DOWN(4), DOWN(5), DOWN(6), DOWN(7),
   DOWN(8), DOWN(9), DOWN(10), DOWN(11),
   DOWN(12), DOWN(13), DOWN(14), DOWN(15),
   DOWN(16), DOWN(17), DOWN(18), DOWN(19),
   DOWN(20), DOWN(21), DOWN(22), DOWN(23),
   DOWN(24), DOWN(25), DOWN(26), DOWN(27),
   DOWN(28), DOWN(29), DOWN(30), DOWN(31),
   UP(32), UP(31), UP(30), UP(29),
   UP(28), UP(27), UP(26), UP(25),
   UP(24), UP(23), UP(22), UP(21),
   UP(20), UP(19), UP(18), UP(17),
   UP(16), UP(15), UP(14), UP(13),
   UP(12), UP(11), UP(10), UP(9),
   UP(8), UP(7), UP(6), UP(5),
   UP(4), UP(3), UP(2), UP(1)
};

const PPC_ALIGNED(16) float m_one[4] = {1.0f, 0.0f, 0.0f, 0.0f};
