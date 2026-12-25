/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */


#include "VideoCommon/CPMemory.h"

#include "Common/Logging/LogC.h"
#include "Core/SystemC.h"
#include "VideoCommon/CommandProcessor.h"

/* CP state */
CPState g_main_cp_state;
CPState g_preprocess_cp_state;

void cp_state_from_registers(CPState *state, const u32 *registers)
{
   u32 i;
   state->matrix_index_a.Hex = registers[MATINDEX_A];
   state->matrix_index_b.Hex = registers[MATINDEX_B];
   state->vtx_desc.low.Hex   = registers[VCD_LO];
   state->vtx_desc.high.Hex  = registers[VCD_HI];

   for (i = 0; i < CP_NUM_VAT_REG; i++)
   {
      state->vtx_attr[i].g0.Hex = registers[CP_VAT_REG_A + i];
      state->vtx_attr[i].g1.Hex = registers[CP_VAT_REG_B + i];
      state->vtx_attr[i].g2.Hex = registers[CP_VAT_REG_C + i];
   }

   for (i = 0; i < CP_NUM_ARRAYS; i++)
   {
      state->array_bases[i]   = registers[ARRAY_BASE + i];
      state->array_strides[i] = registers[ARRAY_STRIDE + i];
   }
}

/* A register there is one of, found by its high four bits alone: the low ones are said if they
 * are not its own */
static void expect_register(const char *name, u32 expected, u32 sub_cmd)
{
   if (sub_cmd != expected)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "CP %s: an exact value of %02x was expected but instead a value of %02x was seen",
            name, expected, sub_cmd);
}

/* The vertex attribute table a VAT register is of; there are eight */
static VAT *vat_of(CPState *state, const char *name, u32 sub_cmd)
{
   const u32 index = sub_cmd & CP_ARRAY_MASK;
   if (index >= CP_NUM_VAT_REG)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "%s: Invalid VAT %u", name, index);
   return &state->vtx_attr[index & CP_VAT_MASK];
}

void cp_state_load(CPState *state, u8 sub_cmd, u32 value)
{
   switch (sub_cmd & CP_COMMAND_MASK)
   {
      case UNKNOWN_00:
      case UNKNOWN_10:
      case UNKNOWN_20:
         /* All titles using libogc or the official SDK issue 0x20 with value=0 on startup */
         if (!(sub_cmd == UNKNOWN_20 && value == 0))
            common_log(COMMON_LOG_LDEBUG, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Unknown CP command possibly relating to perf queries used: %02x",
                  (unsigned)sub_cmd);
         break;

      case MATINDEX_A:
         expect_register("MATINDEX_A", MATINDEX_A, sub_cmd);
         state->matrix_index_a.Hex = value;
         break;
      case MATINDEX_B:
         expect_register("MATINDEX_B", MATINDEX_B, sub_cmd);
         state->matrix_index_b.Hex = value;
         break;

      /* Stricter than YAGCD */
      case VCD_LO:
         expect_register("VCD_LO", VCD_LO, sub_cmd);
         state->vtx_desc.low.Hex = value;
         break;
      case VCD_HI:
         expect_register("VCD_HI", VCD_HI, sub_cmd);
         state->vtx_desc.high.Hex = value;
         break;

      case CP_VAT_REG_A:
         vat_of(state, "CP_VAT_REG_A", sub_cmd)->g0.Hex = value;
         break;
      case CP_VAT_REG_B:
         vat_of(state, "CP_VAT_REG_B", sub_cmd)->g1.Hex = value;
         break;
      case CP_VAT_REG_C:
         vat_of(state, "CP_VAT_REG_C", sub_cmd)->g2.Hex = value;
         break;

      /* Pointers to vertex arrays in GC RAM */
      case ARRAY_BASE:
         state->array_bases[sub_cmd & CP_ARRAY_MASK] =
               value & cp_physical_address_mask(core_system_is_wii());
         break;
      case ARRAY_STRIDE:
         state->array_strides[sub_cmd & CP_ARRAY_MASK] = value & 0xFF;
         break;

      default:
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Unknown CP register %02x set to %08x", (unsigned)sub_cmd, value);
         break;
   }
}
