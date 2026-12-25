/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_JIT64_POWERPC_STATE_H
#define CORE_POWERPC_JIT64COMMON_JIT64_POWERPC_STATE_H

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/PowerPC.h"

/* We offset by 0x80 because the range of one byte memory offsets is
 * -0x80..0x7f. */
#define PPCSTATE_OFF(i) ((int)offsetof(ppc_state_t, i) - 0x80)

#define PPCSTATE_OFF_ARRAY(elem, i) \
   (PPCSTATE_OFF(elem[0]) + (int)sizeof(((ppc_state_t *)0)->elem[0]) * (int)(i))

#define PPCSTATE_OFF_GPR(i) PPCSTATE_OFF_ARRAY(gpr, i)
#define PPCSTATE_OFF_CR(i) PPCSTATE_OFF_ARRAY(cr, i)
#define PPCSTATE_OFF_SR(i) PPCSTATE_OFF_ARRAY(sr, i)
#define PPCSTATE_OFF_SPR(i) PPCSTATE_OFF_ARRAY(spr, i)

#define PPCSTATE_OFF_PS0(i) (PPCSTATE_OFF_ARRAY(ps, i) + (int)offsetof(ppc_ps_t, ps0))
#define PPCSTATE_OFF_PS1(i) (PPCSTATE_OFF_ARRAY(ps, i) + (int)offsetof(ppc_ps_t, ps1))

#define PPCSTATE(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF(i))
#define PPCSTATE_GPR(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_GPR(i))
#define PPCSTATE_CR(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_CR(i))
#define PPCSTATE_SR(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_SR(i))
#define PPCSTATE_SPR(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_SPR(i))
#define PPCSTATE_PS0(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_PS0(i))
#define PPCSTATE_PS1(i) common_x64_mdisp(RPPCSTATE, PPCSTATE_OFF_PS1(i))

#define PPCSTATE_LR PPCSTATE_SPR(SPR_LR)
#define PPCSTATE_CTR PPCSTATE_SPR(SPR_CTR)
#define PPCSTATE_SRR0 PPCSTATE_SPR(SPR_SRR0)
#define PPCSTATE_SRR1 PPCSTATE_SPR(SPR_SRR1)

#endif
