/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64Common/TrampolineCache.h"

#include "Common/JitRegister.h"
#include "Common/MsgHandler.h"

const u8 *jit64_generate_trampoline(emu_code_block_t *e, const trampoline_info_t *info)
{
   x64_emitter_t *emit  = &e->m_code.emit;
   const u8 *trampoline = common_x64_get_code_ptr(emit);
   const int access     = info->accessSize << 3;
   const int flags      = info->flags | SAFE_LOADSTORE_FORCE_SLOW_ACCESS;

   if (common_x64_block_get_space_left(&e->m_code) < 1024)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Trampoline cache full");

   /* Don't treat FIFO writes specially for now because they require a burst
    * check anyway. */
   if (info->read)
      jit64_safe_load_to_reg(e, info->op_reg, info->op_arg, access, info->offset,
            info->registersInUse, info->signExtend, flags);
   else
      jit64_safe_write_reg_to_reg(e, info->op_arg, info->op_reg, access, info->offset,
            info->registersInUse, flags);

   common_x64_jmp(emit, info->start + info->len, false);

   common_jit_register(trampoline, common_x64_get_code_ptr(emit),
         info->read ? "JIT_ReadTrampoline_%x" : "JIT_WriteTrampoline_%x", (unsigned)info->pc);
   return trampoline;
}
