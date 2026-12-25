/* interp: runs the interpreter's instructions on made-up registers, against a
 * memory that answers what the test says.
 *
 *    interp [seed]
 *
 * It checks that
 *  - an access that raises a DSI leaves every register as it was, for every
 *    instruction that loads or stores one value or pair, and that one that
 *    does not puts the address in rA for the forms that update it;
 *  - the quantized loads and stores scale, hold and cut as each GQR says, for
 *    every type and all 64 scales;
 *  - the additions and subtractions give the sum, carry, overflow and CR0 that
 *    64-bit arithmetic does;
 *  - the recompilers' constant propagation, where it works an instruction out
 *    from the registers it knows, leaves what the interpreter does whatever
 *    the others hold;
 *  - the constants the recompilers divide by a constant with give the quotient.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/Config/Config.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/Debugger/Debugger_SymbolMap.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitCommon/DivUtils.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"

static ppc_state_t s_state;
static interpreter_t s_interpreter;
static u32 s_random = 1;
static int s_failures;

/* ---- The memory: one value, whether the next access raises a DSI, and what the last did */

static u64 s_value;
static bool s_raise;
static u32 s_accesses;
static u32 s_address;
static u32 s_size;

static u64 access_memory(u32 address, u32 size, u64 written, bool write)
{
   s_accesses++;
   s_address = address;
   s_size    = size;
   if (s_raise)
   {
      s_state.Exceptions |= EXCEPTION_DSI;
      return 0;
   }
   if (write)
      s_value = written;
   return size == 8 ? s_value : s_value & ((UINT64_C(1) << (size * 8)) - 1);
}

#define READER(name, type, size) \
   type name(mmu_t *mmu, u32 address) \
   { \
      (void)mmu; \
      return (type)access_memory(address, size, 0, false); \
   }
#define WRITER(name, type, size) \
   void name(mmu_t *mmu, type value, u32 address) \
   { \
      (void)mmu; \
      access_memory(address, size, value, true); \
   }

READER(mmu_read_u8, u32, 1)
READER(mmu_read_u16, u32, 2)
READER(mmu_read_u32, u32, 4)
READER(mmu_read_u64, u64, 8)
WRITER(mmu_write_u8, u32, 1)
WRITER(mmu_write_u16, u32, 2)
WRITER(mmu_write_u32, u32, 4)
WRITER(mmu_write_u64, u64, 8)
WRITER(mmu_write_u16_swap, u32, 2)
WRITER(mmu_write_u32_swap, u32, 4)

/* ---- The rest of the core, which these instructions do not reach or not for a result */

#define UNUSED(name, args) void name args {}

UNUSED(mmu_clear_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_store_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_flush_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_invalidate_dcache_line, (mmu_t *mmu, u32 address))
UNUSED(mmu_invalidate_tlb_entry, (mmu_t *mmu, u32 address))
UNUSED(jiti_invalidate_icache_line, (jit_interface_t *jiti, u32 address))
UNUSED(ppc_invalidate_instruction, (power_pc_t *ppc, u32 address))
UNUSED(ppc_invalidate_instructions, (power_pc_t *ppc))
UNUSED(ppc_check_exceptions, (power_pc_t *ppc))
UNUSED(ppc_msr_updated, (power_pc_t *ppc))
UNUSED(ppc_mmcr_updated, (ppc_state_t *state))
UNUSED(ppc_rounding_mode_updated, (const ppc_state_t *state))
UNUSED(ppc_set_cr, (ppc_state_t *state, u32 cr))
UNUSED(ppc_update_fprf_double, (ppc_state_t *state, double value))
UNUSED(ppc_update_fprf_single, (ppc_state_t *state, float value))
UNUSED(ppc_update_performance_monitor, (u32 cycles, u32 num_load_stores, u32 num_fp_inst,
      ppc_state_t *state))
UNUSED(ppc_write_full_time_base_value, (power_pc_t *ppc, u64 value))
UNUSED(mmu_dbat_updated, (mmu_t *mmu, bool flush))
UNUSED(mmu_ibat_updated, (mmu_t *mmu, bool flush))
UNUSED(mmu_sdr_updated, (mmu_t *mmu))
UNUSED(mmu_sr_updated, (mmu_t *mmu))
UNUSED(mmu_dma_lc_to_memory, (mmu_t *mmu, u32 mem, u32 cache, u32 blocks))
UNUSED(mmu_dma_memory_to_lc, (mmu_t *mmu, u32 cache, u32 mem, u32 blocks))
UNUSED(st_decrementer_set, (system_timers_t *st))
UNUSED(st_time_base_set, (system_timers_t *st))
UNUSED(gp_fifo_reset_gather_pipe, (gp_fifo_t *gp))
UNUSED(cpu_break, (cpu_manager_t *cpu))
UNUSED(ct_advance, (core_timing_t *ct))
UNUSED(hle_execute, (u32 hook_index))
UNUSED(debugger_print_callstack, (core_system_t *system, int type, int level))
UNUSED(common_log, (int level, int type, const char *file, int line, const char *format, ...))

#define NOTHING(type, name, args) type name args { return 0; }

NOTHING(u32, ppc_cr, (const ppc_state_t *state))
NOTHING(u32, mmu_host_read_u32, (u32 address))
NOTHING(u32, mmu_read_opcode, (mmu_t *mmu, u32 address))
NOTHING(u32, st_fake_decrementer, (const system_timers_t *st))
NOTHING(u64, st_fake_time_base, (const system_timers_t *st))
NOTHING(bool, config_reread_bool, (config_bool_t *info))
NOTHING(bool, core_system_is_pause_on_panic, (const core_system_t *system))
NOTHING(struct cpu_manager *, core_system_cpu, (core_system_t *system))
NOTHING(struct gp_fifo *, core_system_gp_fifo, (core_system_t *system))
NOTHING(struct jit_interface *, core_system_jit_interface, (core_system_t *system))
NOTHING(struct power_pc *, core_system_ppc, (core_system_t *system))
NOTHING(struct system_timers *, core_system_timers, (core_system_t *system))
NOTHING(struct core_timing *, core_system_timing, (core_system_t *system))

CPUInfo cpu_info;
retro_atomic_64_t common_config_version;
config_bool_t MAIN_LOW_DCBZ_HACK;
const u64 ppc_cr_table[16] = {0};

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   return true;
}

enum hle_hook_type hle_try_replace_function(const symbol_db_t *symbols, u32 address,
      enum ppc_core_mode mode, u32 *hook_index)
{
   return HLE_HOOK_NONE;
}

/* ---- The checks */

static u32 rnd(void)
{
   s_random ^= s_random << 13;
   s_random ^= s_random >> 17;
   s_random ^= s_random << 5;
   return s_random;
}

static void fail(const char *what, UGeckoInstruction inst)
{
   if (s_failures++ < 20)
      printf("interp: %s: %s (%08x)\n", ppc_get_op_info(inst)->opname, what, (unsigned)inst.hex);
}

/* Registers at random, in supervisor mode with everything enabled; the addresses are a word's */
static void set_registers(void)
{
   u32 i;
   memset(&s_state, 0, sizeof(s_state));
   for (i = 0; i < 32; i++)
   {
      s_state.gpr[i]    = rnd() & ~3u;
      s_state.ps[i].ps0 = (u64)rnd() << 32 | rnd();
      s_state.ps[i].ps1 = (u64)rnd() << 32 | rnd();
   }
   s_state.msr.FP        = 1;
   s_state.spr[SPR_EAR]  = 0x80000000;
   HID0(s_state).DCE     = 1;
   HID2(s_state).PSE     = 1;
   HID2(s_state).LSQE    = 1;
   HID2(s_state).LCE     = 1;
   s_state.xer_ca        = rnd() & 1;
   s_state.xer_so_ov     = 0;
   s_state.spr[SPR_GQR0] = 0;
}

static void run(UGeckoInstruction inst)
{
   s_accesses = 0;
   ppc_get_op_info(inst)->interpret(&s_interpreter, inst);
}

static bool is_named(UGeckoInstruction inst, const char *name)
{
   return !strcmp(ppc_get_op_info(inst)->opname, name);
}

static u32 count_access_checks(void)
{
   static ppc_state_t before;
   static u8 seen[64][1024];
   u32 kinds = 0;
   u32 n;

   for (n = 0; n < 400000; n++)
   {
      UGeckoInstruction inst;
      u32 which;
      inst.hex = rnd();
      if (n & 1) /* most are here */
         inst.OPCD = 31;
      if (inst.OPCD >= 32)
         inst.SIMM_16 = inst.SIMM_16 & ~3;
      if (inst.OPCD == 56 || inst.OPCD == 57 || inst.OPCD == 60 || inst.OPCD == 61)
         inst.I = 0;
      if (inst.OPCD == 4)
         inst.Ix = 0;
      /* These are known to change registers before a DSI */
      if (     !ppc_is_valid_instruction(inst) || is_named(inst, "lmw") || is_named(inst, "stmw")
            || is_named(inst, "lswi") || is_named(inst, "lswx") || is_named(inst, "stswi")
            || is_named(inst, "stswx"))
         continue;

      set_registers();
      before  = s_state;
      s_raise = (rnd() & 1) != 0;
      s_value = (u64)rnd() << 32 | rnd();
      run(inst);
      if (!s_accesses)
         continue;

      if (s_raise)
      {
         if (     memcmp(before.gpr, s_state.gpr, sizeof(before.gpr))
               || memcmp(before.ps, s_state.ps, sizeof(before.ps)))
            fail("registers changed at a DSI", inst);
      }
      else
      {
         const char *name  = ppc_get_op_info(inst)->opname;
         const size_t last = strlen(name) - 1;
         const bool update = name[last] == 'u' || (name[last] == 'x' && name[last - 1] == 'u');
         if (update && s_state.gpr[inst.RA] != s_address)
            fail("rA is not the address", inst);
      }
      which = inst.OPCD == 31 ? inst.SUBOP10 : inst.OPCD == 4 ? inst.SUBOP10 & 63 : 0;
      if (!seen[inst.OPCD][which])
      {
         seen[inst.OPCD][which] = 1;
         kinds++;
      }
   }
   s_raise = false;
   return kinds;
}

/* An integer held to a type and cut, as a store does; the number is exact in a double */
static s32 hold(double value, s32 min, s32 max)
{
   return value <= min ? min : value >= max ? max : (s32)value;
}

static void check_quantized(void)
{
   static const s32 limits[4][2] = {{0, 0xff}, {0, 0xffff}, {-0x80, 0x7f}, {-0x8000, 0x7fff}};
   u32 type, scale, n;

   for (type = 0; type < 4; type++)
   {
      const u32 size = type & 1 ? 2 : 1;
      const u32 mask = type & 1 ? 0xffff : 0xff;
      for (scale = 0; scale < 64; scale++)
      {
         const int exponent = scale < 32 ? (int)scale : (int)scale - 64;
         for (n = 0; n < 200; n++)
         {
            UGeckoInstruction inst;
            const double value0 = ldexp((double)((s32)rnd() >> (n & 31)), -(int)(rnd() % 40));
            const double value1 = ldexp((double)(s32)(rnd() & 0xffff) - 0x8000, -exponent);
            const float single0 = (float)value0;
            u32 first, second;

            inst.hex = 0;
            inst.RS  = 1;
            inst.RA  = 2;
            inst.W   = n & 1;

            set_registers();
            s_state.spr[SPR_GQR0] = (4 + type) | scale << 8 | (4 + type) << 16 | scale << 24;
            ppc_set_ps(&s_state.ps[1], value0, value1);
            inst.OPCD = 60; /* psq_st */
            run(inst);
            first  = (u32)hold(ldexp(single0, exponent), limits[type][0], limits[type][1]) & mask;
            second = (u32)hold(ldexp(value1, exponent), limits[type][0], limits[type][1]) & mask;
            if (s_size != (inst.W ? size : size * 2))
               fail("the size of a quantized store", inst);
            else if ((s_value & 0xffffffff) != (inst.W ? first : first << (size * 8) | second))
               fail("a quantized store", inst);

            inst.OPCD = 56; /* psq_l */
            run(inst);
            if (type == 2)
            {
               first  = (u32)(s32)(s8)first;
               second = (u32)(s32)(s8)second;
            }
            else if (type == 3)
            {
               first  = (u32)(s32)(s16)first;
               second = (u32)(s32)(s16)second;
            }
            if (     ppc_bits_double(s_state.ps[1].ps0) != ldexp((double)(s32)first, -exponent)
                  || ppc_bits_double(s_state.ps[1].ps1)
                     != (inst.W ? 1.0 : ldexp((double)(s32)second, -exponent)))
               fail("a quantized load", inst);
         }
      }
   }
}

/* By the lower 9 bits of the subopcode; the 10th is the one with the overflow */
static void check_sums(void)
{
   enum
   {
      INVERT = 1, /* rA */
      B      = 2, /* rB, or else what is next */
      ONES   = 4,
      CARRY  = 8, /* the carry, or else what is next */
      ONE    = 16,
      SET_CA = 32
   };
   static const u16 ops[][2] = {
      {266, B}, {10, B | SET_CA}, {138, B | CARRY | SET_CA}, {234, ONES | CARRY | SET_CA},
      {202, CARRY | SET_CA}, {104, INVERT | ONE}, {40, INVERT | B | ONE},
      {8, INVERT | B | ONE | SET_CA}, {136, INVERT | B | CARRY | SET_CA},
      {232, INVERT | ONES | CARRY | SET_CA}, {200, INVERT | CARRY | SET_CA}};
   static const u32 edges[] = {0, 1, 0x7fffffff, 0x80000000, 0xffffffff};
   u32 n;

   for (n = 0; n < 200000; n++)
   {
      const u32 kind = ops[n % 11][1];
      UGeckoInstruction inst;
      u32 a, b, carry, field;
      u64 sum;
      s64 number;
      bool overflow;

      inst.hex     = 0;
      inst.OPCD    = 31;
      inst.SUBOP10 = ops[n % 11][0] | (rnd() & 1) << 9;
      inst.RD      = 3;
      inst.RA      = 4;
      inst.RB      = 5;
      inst.Rc      = 1;

      set_registers();
      a              = rnd() & 1 ? edges[rnd() % 5] : rnd();
      b              = rnd() & 1 ? edges[rnd() % 5] : rnd();
      s_state.gpr[4] = a;
      s_state.gpr[5] = b;
      if (kind & INVERT)
         a = ~a;
      if (!(kind & B))
         b = kind & ONES ? 0xffffffff : 0;
      carry = kind & CARRY ? s_state.xer_ca : kind & ONE ? 1 : 0;
      field = s_state.xer_ca;
      run(inst);

      sum      = (u64)a + b + carry;
      number   = (s64)(s32)a + (s32)b + (s32)carry;
      overflow = number != (s32)sum;
      if (s_state.gpr[3] != (u32)sum)
         fail("a sum", inst);
      if (s_state.xer_ca != (kind & SET_CA ? (u32)(sum >> 32) : field))
         fail("a carry", inst);
      if (s_state.xer_so_ov != (inst.OE && overflow ? 3 : 0))
         fail("an overflow", inst);
      field = (s32)sum < 0 ? PPC_CR_LT : (u32)sum ? PPC_CR_GT : PPC_CR_EQ;
      if (inst.OE && overflow)
         field |= PPC_CR_SO;
      if (ppc_cr_field(&s_state, 0) != field)
         fail("CR0 of a sum", inst);
   }
}

/* A value that some instruction treats apart, half of the time */
static u32 rnd_operand(void)
{
   static const u32 edges[] = {0, 1, 2, 31, 32, 33, 0x7fffffff, 0x80000000, 0x80000001, 0xffff8000,
      0xffffffff, 0x8000};
   return rnd() & 1 ? edges[rnd() % 12] : rnd();
}

static void check_constant_propagation(void)
{
   static const u8 primaries[] = {7, 8, 12, 13, 14, 15, 20, 21, 23, 24, 25, 26, 27, 28, 29};
   static const u16 ops[] = {8, 520, 40, 552, 10, 522, 266, 778, 11, 75, 235, 747, 459, 971, 491,
      1003, 104, 616, 24, 28, 60, 124, 284, 316, 412, 444, 476, 536, 792, 26, 824, 922, 954};
   u32 evaluated[64];
   u32 n, i;

   memset(evaluated, 0, sizeof(evaluated));
   for (n = 0; n < 600000; n++)
   {
      static ppc_state_t before;
      const u32 kind = n % 48;
      const_prop_t known;
      const_prop_result_t result;
      UGeckoInstruction inst;
      u32 field;

      inst.hex = rnd();
      if (kind < 15)
      {
         inst.OPCD = primaries[kind];
         if (!(rnd() & 3))
            inst.SIMM_16 = (s16)rnd_operand();
      }
      else
      {
         inst.OPCD    = 31;
         inst.SUBOP10 = ops[kind - 15];
      }
      /* few registers, so that they are often the same */
      inst.RD = 3 + inst.RD % 4;
      if (rnd() & 7)
         inst.RA = 3 + inst.RA % 4;
      if (inst.OPCD == 31 && inst.SUBOP10 != 824)
         inst.RB = 3 + inst.RB % 4;

      set_registers();
      for (i = 0; i < 32; i++)
      {
         s_state.gpr[i]      = rnd_operand();
         known.gpr_values[i] = s_state.gpr[i];
      }
      known.known = rnd() | (rnd() & 1 ? 0 : 0x78);

      result = const_prop_evaluate(&known, inst, ppc_get_op_info(inst)->flags);
      if (!result.instruction_fully_executed)
      {
         if (result.gpr >= 0)
            fail("a result of an instruction not worked out", inst);
         continue;
      }
      evaluated[kind]++;

      before = s_state;
      run(inst);
      if (result.gpr >= 0)
         before.gpr[result.gpr] = result.gpr_value;
      if (memcmp(before.gpr, s_state.gpr, sizeof(before.gpr)))
         fail("a constant", inst);
      if (s_state.xer_ca != (result.carry ? result.carry == FLAG_SET : before.xer_ca))
         fail("the carry of a constant", inst);
      if (s_state.xer_so_ov != (result.overflow == FLAG_SET ? 3 : 0))
         fail("the overflow of a constant", inst);
      field = ppc_cr_field(&before, 0);
      if (result.compute_rc)
      {
         field = (s32)result.gpr_value < 0 ? PPC_CR_LT : result.gpr_value ? PPC_CR_GT : PPC_CR_EQ;
         if (result.overflow == FLAG_SET)
            field |= PPC_CR_SO;
      }
      if (ppc_cr_field(&s_state, 0) != field)
         fail("CR0 of a constant", inst);
   }

   for (i = 0; i < 48; i++)
   {
      if (evaluated[i])
         continue;
      printf("interp: kind %u was never worked out\n", (unsigned)i);
      s_failures++;
   }
}

static void check_divisors(void)
{
   u32 n;

   for (n = 0; n < 400000; n++)
   {
      const u32 b = rnd_operand() >> (rnd() & 1 ? rnd() & 31 : 0);
      const u32 a = rnd() & 1 ? rnd_operand() : b * (rnd() >> (rnd() & 31)) - (rnd() & 1);
      bool wrong  = false;

      if (b & (b - 1))
      {
         const unsigned_magic_t m = unsigned_division_constants(b);
         const u64 product        = (u64)a * m.multiplier + (m.fast ? 0 : m.multiplier);
         wrong = (u32)(product >> (32 + m.shift)) != a / b;
      }
      if (b + 1 > 2 && b != 0x80000000)
      {
         const signed_magic_t m = signed_division_constants((s32)b);
         s64 high               = (s64)(s32)a * m.multiplier >> 32;
         if ((s32)b > 0 && m.multiplier < 0)
            high += (s32)a;
         else if ((s32)b < 0 && m.multiplier > 0)
            high -= (s32)a;
         high = (s32)high >> m.shift;
         if ((s32)high + (s32)((u32)high >> 31) != (s32)a / (s32)b)
            wrong = true;
      }
      if (wrong && s_failures++ < 20)
         printf("interp: %08x / %08x by its constants\n", (unsigned)a, (unsigned)b);
   }
}

int main(int argc, char **argv)
{
   u32 kinds;

   if (argc > 1)
      s_random = (u32)strtoul(argv[1], NULL, 0) * 2654435761u | 1;
   ppc_tables_init();
   interp_construct(&s_interpreter, NULL, &s_state, NULL, NULL);

   kinds = count_access_checks();
   if (kinds < 50)
   {
      printf("interp: only %u instructions accessed the memory\n", (unsigned)kinds);
      s_failures++;
   }
   check_quantized();
   check_sums();
   check_constant_propagation();
   check_divisors();

   if (s_failures)
   {
      printf("interp: FAIL (%d)\n", s_failures);
      return 1;
   }
   printf("interp: PASS (%u instructions that access the memory)\n", (unsigned)kinds);
   return 0;
}
