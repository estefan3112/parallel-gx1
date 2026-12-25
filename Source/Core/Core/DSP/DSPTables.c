/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie (c) 2005 (duddie@walla.com) */

#include "Core/DSP/DSPTables.h"

#include <stddef.h>

/* clang-format off */

/* name, opcode, mask, size, number of parameters, the parameters {type, size, loc, lshift, mask},
 * what it is */
const dsp_opcode_t dsp_opcodes[DSP_OPCODE_COUNT + 1] =
{
   /* no operation */
   {"NOP", 0x0000, 0xfffc, 1, 0, {{0, 0, 0, 0, 0}}, 0},

   /* $arD-- */
   {"DAR", 0x0004, 0xfffc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $arD++ */
   {"IAR", 0x0008, 0xfffc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $arD -= $ixS */
   {"SUBARN", 0x000c, 0xfffc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $arD += $ixS */
   {"ADDARN", 0x0010, 0xfff0, 1, 2, {{P_REG, 1, 0, 0, 0x0003}, {P_REG04, 1, 0, 2, 0x000c}}, 0},

   /* halt until reset */
   {"HALT", 0x0021, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH},

   /* return if greater or equal */
   {"RETGE", 0x02d0, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if less */
   {"RETL", 0x02d1, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if greater */
   {"RETG", 0x02d2, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if less or equal */
   {"RETLE", 0x02d3, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if not zero */
   {"RETNZ", 0x02d4, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if zero */
   {"RETZ", 0x02d5, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if not carry */
   {"RETNC", 0x02d6, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if carry */
   {"RETC", 0x02d7, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if TODO */
   {"RETX8", 0x02d8, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if TODO */
   {"RETX9", 0x02d9, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if TODO */
   {"RETXA", 0x02da, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if TODO */
   {"RETXB", 0x02db, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if logic not zero */
   {"RETLNZ", 0x02dc, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if logic zero */
   {"RETLZ", 0x02dd, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return if overflow */
   {"RETO", 0x02de, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* unconditional return */
   {"RET", 0x02df, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH},

   /* return from interrupt if greater or equal */
   {"RTIGE", 0x02f0, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if less */
   {"RTIL", 0x02f1, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if greater */
   {"RTIG", 0x02f2, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if less or equal */
   {"RTILE", 0x02f3, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if not zero */
   {"RTINZ", 0x02f4, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if zero */
   {"RTIZ", 0x02f5, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if not carry */
   {"RTINC", 0x02f6, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if carry */
   {"RTIC", 0x02f7, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if TODO */
   {"RTIX8", 0x02f8, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if TODO */
   {"RTIX9", 0x02f9, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if TODO */
   {"RTIXA", 0x02fa, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if TODO */
   {"RTIXB", 0x02fb, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if logic not zero */
   {"RTILNZ", 0x02fc, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if logic zero */
   {"RTILZ", 0x02fd, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt if overflow */
   {"RTIO", 0x02fe, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* return from interrupt unconditionally */
   {"RTI", 0x02ff, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH},

   /* call if greater or equal */
   {"CALLGE", 0x02b0, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if less */
   {"CALLL", 0x02b1, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if greater */
   {"CALLG", 0x02b2, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if less or equal */
   {"CALLLE", 0x02b3, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if not zero */
   {"CALLNZ", 0x02b4, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if zero */
   {"CALLZ", 0x02b5, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if not carry */
   {"CALLNC", 0x02b6, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if carry */
   {"CALLC", 0x02b7, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if TODO */
   {"CALLX8", 0x02b8, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if TODO */
   {"CALLX9", 0x02b9, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if TODO */
   {"CALLXA", 0x02ba, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if TODO */
   {"CALLXB", 0x02bb, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if logic not zero */
   {"CALLLNZ", 0x02bc, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH |
         DSP_OP_READS_PC},
   /* call if logic zero */
   {"CALLLZ", 0x02bd, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call if overflow */
   {"CALLO", 0x02be, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* unconditional call */
   {"CALL", 0x02bf, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH |
         DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},

   /* if greater or equal */
   {"IFGE", 0x0270, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if less */
   {"IFL", 0x0271, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if greater */
   {"IFG", 0x0272, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if less or equal */
   {"IFLE", 0x0273, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if not zero */
   {"IFNZ", 0x0274, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if zero */
   {"IFZ", 0x0275, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if not carry */
   {"IFNC", 0x0276, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if carry */
   {"IFC", 0x0277, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if TODO */
   {"IFX8", 0x0278, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if TODO */
   {"IFX9", 0x0279, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if TODO */
   {"IFXA", 0x027a, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if TODO */
   {"IFXB", 0x027b, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if logic not zero */
   {"IFLNZ", 0x027c, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if logic zero */
   {"IFLZ", 0x027d, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* if overflow */
   {"IFO", 0x027e, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* what is this, I don't even... */
   {"IF", 0x027f, 0xffff, 1, 0, {{0, 0, 0, 0, 0}},
         DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},

   /* jump if greater or equal */
   {"JGE", 0x0290, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if less */
   {"JL", 0x0291, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if greater */
   {"JG", 0x0292, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if less or equal */
   {"JLE", 0x0293, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if not zero */
   {"JNZ", 0x0294, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if zero */
   {"JZ", 0x0295, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if not carry */
   {"JNC", 0x0296, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if carry */
   {"JC", 0x0297, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if TODO */
   {"JMPX8", 0x0298, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if TODO */
   {"JMPX9", 0x0299, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if TODO */
   {"JMPXA", 0x029a, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if TODO */
   {"JMPXB", 0x029b, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if logic not zero */
   {"JLNZ", 0x029c, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if logic zero */
   {"JLZ", 0x029d, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* jump if overflow */
   {"JO", 0x029e, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* unconditional jump */
   {"JMP", 0x029f, 0xffff, 2, 1, {{P_ADDR_I, 2, 1, 0, 0xffff}}, DSP_OP_BRANCH |
         DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},

   /* jump to $R if greater or equal */
   {"JRGE", 0x1700, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if less */
   {"JRL", 0x1701, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if greater */
   {"JRG", 0x1702, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if less or equal */
   {"JRLE", 0x1703, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if not zero */
   {"JRNZ", 0x1704, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if zero */
   {"JRZ", 0x1705, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if not carry */
   {"JRNC", 0x1706, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if carry */
   {"JRC", 0x1707, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if TODO */
   {"JMPRX8", 0x1708, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if TODO */
   {"JMPRX9", 0x1709, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if TODO */
   {"JMPRXA", 0x170a, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if TODO */
   {"JMPRXB", 0x170b, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if logic not zero */
   {"JRLNZ", 0x170c, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if logic zero */
   {"JRLZ", 0x170d, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R if overflow */
   {"JRO", 0x170e, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH},
   /* jump to $R */
   {"JMPR", 0x170f, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH},

   /* call $R if greater or equal */
   {"CALLRGE", 0x1710, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if less */
   {"CALLRL", 0x1711, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if greater */
   {"CALLRG", 0x1712, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if less or equal */
   {"CALLRLE", 0x1713, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if not zero */
   {"CALLRNZ", 0x1714, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if zero */
   {"CALLRZ", 0x1715, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if not carry */
   {"CALLRNC", 0x1716, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if carry */
   {"CALLRC", 0x1717, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if TODO */
   {"CALLRX8", 0x1718, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if TODO */
   {"CALLRX9", 0x1719, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if TODO */
   {"CALLRXA", 0x171a, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if TODO */
   {"CALLRXB", 0x171b, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if logic not zero */
   {"CALLRLNZ", 0x171c, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if logic zero */
   {"CALLRLZ", 0x171d, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R if overflow */
   {"CALLRO", 0x171e, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH | DSP_OP_READS_PC},
   /* call $R */
   {"CALLR", 0x171f, 0xff1f, 1, 1, {{P_REG, 1, 0, 5, 0x00e0}}, DSP_OP_BRANCH |
         DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},

   /* $sr &= ~(I + 6) */
   {"SBCLR", 0x1200, 0xff00, 1, 1, {{P_IMM, 1, 0, 0, 0x0007}}, 0},
   /* $sr |= (I + 6) */
   {"SBSET", 0x1300, 0xff00, 1, 1, {{P_IMM, 1, 0, 0, 0x0007}}, 0},

   /* $acR <<= I */
   {"LSL", 0x1400, 0xfec0, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x003f}},
         DSP_OP_UPDATES_SR},
   /* $acR >>= I (shifting in zeros) */
   {"LSR", 0x1440, 0xfec0, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x003f}},
         DSP_OP_UPDATES_SR},
   /* $acR <<= I */
   {"ASL", 0x1480, 0xfec0, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x003f}},
         DSP_OP_UPDATES_SR},
   /* $acR >>= I (shifting in sign bits) */
   {"ASR", 0x14c0, 0xfec0, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x003f}},
         DSP_OP_UPDATES_SR},

   /* these two were discovered by ector */
   /* $ac0 >>=/<<= $ac1.m[0-6] */
   {"LSRN", 0x02ca, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_UPDATES_SR},
   /* $ac0 >>=/<<= $ac1.m[0-6] (arithmetic) */
   {"ASRN", 0x02cb, 0xffff, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_UPDATES_SR},

   /* $D = I */
   {"LRI", 0x0080, 0xffe0, 2, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC},
   /* $D = MEM[M] */
   {"LR", 0x00c0, 0xffe0, 2, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_MEM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC},
   /* MEM[M] = $S */
   {"SR", 0x00e0, 0xffe0, 2, 2, {{P_MEM, 2, 1, 0, 0xffff}, {P_REG, 1, 0, 0, 0x001f}},
         DSP_OP_READS_PC},

   /* $D = $S */
   {"MRR", 0x1c00, 0xfc00, 1, 2, {{P_REG, 1, 0, 5, 0x03e0}, {P_REG, 1, 0, 0, 0x001f}}, 0},

   /* MEM[M] = I */
   {"SI", 0x1600, 0xff00, 2, 2, {{P_MEM, 1, 0, 0, 0x00ff}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC},

   /* $acD.hm += I */
   {"ADDIS", 0x0400, 0xfe00, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x00ff}},
         DSP_OP_UPDATES_SR},
   /* FLAGS($acD - I) */
   {"CMPIS", 0x0600, 0xfe00, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 1, 0, 0, 0x00ff}},
         DSP_OP_UPDATES_SR},
   /* $(D+24) = I */
   {"LRIS", 0x0800, 0xf800, 1, 2, {{P_REG18, 1, 0, 8, 0x0700}, {P_IMM, 1, 0, 0, 0x00ff}},
         DSP_OP_UPDATES_SR},

   /* $acD.hm += I */
   {"ADDI", 0x0200, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},
   /* $acD.m ^= I */
   {"XORI", 0x0220, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},
   /* $acD.m &= I */
   {"ANDI", 0x0240, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},
   /* $acD.m |= I */
   {"ORI", 0x0260, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},
   /* FLAGS(($acD.hm - I) | $acD.l) */
   {"CMPI", 0x0280, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},

   /* $sr.LZ = ($acD.m & I) == 0 ? 1 : 0 */
   {"ANDF", 0x02a0, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},
   /* $sr.LZ = ($acD.m & I) == I ? 1 : 0 */
   {"ANDCF", 0x02c0, 0xfeff, 2, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_IMM, 2, 1, 0, 0xffff}},
         DSP_OP_READS_PC | DSP_OP_UPDATES_SR},

   /* $acD.m = IMEM[$arS] */
   {"ILRR", 0x0210, 0xfefc, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $acD.m = IMEM[$arS--] */
   {"ILRRD", 0x0214, 0xfefc, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $acD.m = IMEM[$arS++] */
   {"ILRRI", 0x0218, 0xfefc, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $acD.m = IMEM[$arS]; $arS += $ixS */
   {"ILRRN", 0x021c, 0xfefc, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_PRG, 1, 0, 0, 0x0003}}, 0},

   /* LOOPS */
   /* run next instruction $R times */
   {"LOOP", 0x0040, 0xffe0, 1, 1, {{P_REG, 1, 0, 0, 0x001f}}, DSP_OP_BRANCH |
         DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},
   /* COMEFROM addr $R times */
   {"BLOOP", 0x0060, 0xffe0, 2, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_ADDR_I, 2, 1, 0, 0xffff}},
         DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},
   /* run next instruction I times */
   {"LOOPI", 0x1000, 0xff00, 1, 1, {{P_IMM, 1, 0, 0, 0x00ff}}, DSP_OP_BRANCH |
         DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},
   /* COMEFROM addr I times */
   {"BLOOPI", 0x1100, 0xff00, 2, 2, {{P_IMM, 1, 0, 0, 0x00ff}, {P_ADDR_I, 2, 1, 0, 0xffff}},
         DSP_OP_BRANCH | DSP_OP_UNCOND_BRANCH | DSP_OP_READS_PC},

   /* load and store value pointed by indexing reg and increment; LRR/SRR variants */
   /* $D = MEM[$arS] */
   {"LRR", 0x1800, 0xff80, 1, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_PRG, 1, 0, 5, 0x0060}}, 0},
   /* $D = MEM[$arS--] */
   {"LRRD", 0x1880, 0xff80, 1, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_PRG, 1, 0, 5, 0x0060}}, 0},
   /* $D = MEM[$arS++] */
   {"LRRI", 0x1900, 0xff80, 1, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_PRG, 1, 0, 5, 0x0060}}, 0},
   /* $D = MEM[$arS]; $arS += $ixS */
   {"LRRN", 0x1980, 0xff80, 1, 2, {{P_REG, 1, 0, 0, 0x001f}, {P_PRG, 1, 0, 5, 0x0060}}, 0},

   /* MEM[$arD] = $S */
   {"SRR", 0x1a00, 0xff80, 1, 2, {{P_PRG, 1, 0, 5, 0x0060}, {P_REG, 1, 0, 0, 0x001f}}, 0},
   /* MEM[$arD--] = $S */
   {"SRRD", 0x1a80, 0xff80, 1, 2, {{P_PRG, 1, 0, 5, 0x0060}, {P_REG, 1, 0, 0, 0x001f}}, 0},
   /* MEM[$arD++] = $S */
   {"SRRI", 0x1b00, 0xff80, 1, 2, {{P_PRG, 1, 0, 5, 0x0060}, {P_REG, 1, 0, 0, 0x001f}}, 0},
   /* MEM[$arD] = $S; $arD += $ixD */
   {"SRRN", 0x1b80, 0xff80, 1, 2, {{P_PRG, 1, 0, 5, 0x0060}, {P_REG, 1, 0, 0, 0x001f}}, 0},

   /* 2 */
   /* $(D+24) = MEM[($cr[0-7] << 8) | I] */
   {"LRS", 0x2000, 0xf800, 1, 2, {{P_REG18, 1, 0, 8, 0x0700}, {P_MEM, 1, 0, 0, 0x00ff}}, 0},
   /* MEM[($cr[0-7] << 8) | I] = $acS.h */
   {"SRSH", 0x2800, 0xfe00, 1, 2, {{P_MEM, 1, 0, 0, 0x00ff}, {P_ACCH, 1, 0, 8, 0x0100}}, 0},
   /* MEM[($cr[0-7] << 8) | I] = $(S+24) */
   {"SRS", 0x2c00, 0xfc00, 1, 2, {{P_MEM, 1, 0, 0, 0x00ff}, {P_REG1C, 1, 0, 8, 0x0300}}, 0},

   /* opcodes that can be extended */

   /* 3 - main opcode defined by 9 bits, extension defined by last 7 bits!! */
   /* $acD.m ^= $axS.h */
   {"XORR", 0x3000, 0xfc80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m &= $axS.h */
   {"ANDR", 0x3400, 0xfc80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m |= $axS.h */
   {"ORR", 0x3800, 0xfc80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m &= $ac(1-D).m */
   {"ANDC", 0x3c00, 0xfe80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_ACCM_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m |= $ac(1-D).m */
   {"ORC", 0x3e00, 0xfe80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_ACCM_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m ^= $ac(1-D).m */
   {"XORC", 0x3080, 0xfe80, 1, 2, {{P_ACCM, 1, 0, 8, 0x0100}, {P_ACCM_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.m = ~$acD.m */
   {"NOT", 0x3280, 0xfe80, 1, 1, {{P_ACCM, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD >>=/<<= $axS.h[0-6] */
   {"LSRNRX", 0x3480, 0xfc80, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD >>=/<<= $axS.h[0-6] (arithmetic) */
   {"ASRNRX", 0x3880, 0xfc80, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD >>=/<<= $ac(1-D).m[0-6] */
   {"LSRNR", 0x3c80, 0xfe80, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_ACCM_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD >>=/<<= $ac(1-D).m[0-6] (arithmetic) */
   {"ASRNR", 0x3e80, 0xfe80, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_ACCM_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* 4 */
   /* $acD += $(S+24) */
   {"ADDR", 0x4000, 0xf800, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG18, 1, 0, 9, 0x0600}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD += $axS */
   {"ADDAX", 0x4800, 0xfc00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_AX, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD += $ac(1-D) */
   {"ADD", 0x4c00, 0xfe00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_ACC_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD += $prod */
   {"ADDP", 0x4e00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* 5 */
   /* $acD -= $(S+24) */
   {"SUBR", 0x5000, 0xf800, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG18, 1, 0, 9, 0x0600}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD -= $axS */
   {"SUBAX", 0x5800, 0xfc00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_AX, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD -= $ac(1-D) */
   {"SUB", 0x5c00, 0xfe00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_ACC_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD -= $prod */
   {"SUBP", 0x5e00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* 6 */
   /* $acD.hm = $(S+24); $acD.l = 0 */
   {"MOVR", 0x6000, 0xf800, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG18, 1, 0, 9, 0x0600}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = $axS */
   {"MOVAX", 0x6800, 0xfc00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_AX, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = $ax(1-D) */
   {"MOV", 0x6c00, 0xfe00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_ACC_D, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = $prod */
   {"MOVP", 0x6e00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* 7 */
   /* $acD += $axS.l */
   {"ADDAXL", 0x7000, 0xfc00, 1, 2, {{P_ACC, 1, 0, 8, 0x0100}, {P_REG18, 1, 0, 9, 0x0200}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acsD++ */
   {"INCM", 0x7400, 0xfe00, 1, 1, {{P_ACCM, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD++ */
   {"INC", 0x7600, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acsD-- */
   {"DECM", 0x7800, 0xfe00, 1, 1, {{P_ACCM, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD-- */
   {"DEC", 0x7a00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = -$acD */
   {"NEG", 0x7c00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = -$prod */
   {"MOVNP", 0x7e00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* 8 */
   /* extendable nop */
   {"NX", 0x8000, 0xf700, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* $acD = 0 */
   {"CLR", 0x8100, 0xf700, 1, 1, {{P_ACC, 1, 0, 11, 0x0800}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* FLAGS($ac0 - $ac1) */
   {"CMP", 0x8200, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod = $ax0.h * $ax0.h */
   {"MULAXH", 0x8300, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod = 0 */
   {"CLRP", 0x8400, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* FLAGS($prod) */
   {"TSTPROD", 0x8500, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* FLAGS($axR.h) */
   {"TSTAXH", 0x8600, 0xfe00, 1, 1, {{P_REG1A, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED |
         DSP_OP_UPDATES_SR},
   /* enable "$prod *= 2" after every multiplication */
   {"M2", 0x8a00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* disable "$prod *= 2" after every multiplication */
   {"M0", 0x8b00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* set normal multiplication */
   {"CLR15", 0x8c00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* set unsigned multiplication in MUL */
   {"SET15", 0x8d00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* set 16 bit sign extension width */
   {"SET16", 0x8e00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},
   /* set 40 bit sign extension width */
   {"SET40", 0x8f00, 0xff00, 1, 0, {{0, 0, 0, 0, 0}}, DSP_OP_EXTENDED},

   /* 9 */
   /* $prod = $axS.l * $axS.h */
   {"MUL", 0x9000, 0xf700, 1, 2, {{P_REG18, 1, 0, 11, 0x0800}, {P_REG1A, 1, 0, 11, 0x0800}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD >>= 16 (shifting in sign bits) */
   {"ASR16", 0x9100, 0xf700, 1, 1, {{P_ACC, 1, 0, 11, 0x0800}}, DSP_OP_EXTENDED |
         DSP_OP_UPDATES_SR},
   /* $acR.hm = $prod.hm; $acR.l = 0; $prod = $axS.l * $axS.h */
   {"MULMVZ", 0x9200, 0xf600, 1, 3, {{P_REG18, 1, 0, 11, 0x0800}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR += $prod; $prod = $axS.l * $axS.h */
   {"MULAC", 0x9400, 0xf600, 1, 3, {{P_REG18, 1, 0, 11, 0x0800}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR = $prod; $prod = $axS.l * $axS.h */
   {"MULMV", 0x9600, 0xf600, 1, 3, {{P_REG18, 1, 0, 11, 0x0800}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* a-b */
   /* $prod = $ax0.S * $ax1.T */
   {"MULX", 0xa000, 0xe700, 1, 2, {{P_REGM18, 1, 0, 11, 0x1000}, {P_REGM19, 1, 0, 10, 0x0800}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD = abs($acD) */
   {"ABS", 0xa100, 0xf700, 1, 1, {{P_ACC, 1, 0, 11, 0x0800}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR.hm = $prod.hm; $acR.l = 0; $prod = $ax0.S * $ax1.T */
   {"MULXMVZ", 0xa200, 0xe600, 1, 3, {{P_REGM18, 1, 0, 11, 0x1000}, {P_REGM19, 1, 0, 10, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR += $prod; $prod = $ax0.S * $ax1.T */
   {"MULXAC", 0xa400, 0xe600, 1, 3, {{P_REGM18, 1, 0, 11, 0x1000}, {P_REGM19, 1, 0, 10, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR = $prod; $prod = $ax0.S * $ax1.T */
   {"MULXMV", 0xa600, 0xe600, 1, 3, {{P_REGM18, 1, 0, 11, 0x1000}, {P_REGM19, 1, 0, 10, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* FLAGS($acR) */
   {"TST", 0xb100, 0xf700, 1, 1, {{P_ACC, 1, 0, 11, 0x0800}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* c-d */
   /* $prod = $acS.m * $axS.h */
   {"MULC", 0xc000, 0xe700, 1, 2, {{P_ACCM, 1, 0, 12, 0x1000}, {P_REG1A, 1, 0, 11, 0x0800}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* FLAGS($acS - axR.h) */
   {"CMPAXH", 0xc100, 0xe700, 1, 2, {{P_ACC, 1, 0, 11, 0x0800}, {P_REG1A, 1, 0, 12, 0x1000}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR.hm, $acR.l, $prod = $prod.hm, 0, $acS.m * $axS.h */
   {"MULCMVZ", 0xc200, 0xe600, 1, 3, {{P_ACCM, 1, 0, 12, 0x1000}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR, $prod = $acR + $prod, $acS.m * $axS.h */
   {"MULCAC", 0xc400, 0xe600, 1, 3, {{P_ACCM, 1, 0, 12, 0x1000}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR, $prod = $prod, $acS.m * $axS.h */
   {"MULCMV", 0xc600, 0xe600, 1, 3, {{P_ACCM, 1, 0, 12, 0x1000}, {P_REG1A, 1, 0, 11, 0x0800},
         {P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* e */
   /* $prod += $ax0.S * $ax1.T */
   {"MADDX", 0xe000, 0xfc00, 1, 2, {{P_REGM18, 1, 0, 8, 0x0200}, {P_REGM19, 1, 0, 7, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod -= $ax0.S * $ax1.T */
   {"MSUBX", 0xe400, 0xfc00, 1, 2, {{P_REGM18, 1, 0, 8, 0x0200}, {P_REGM19, 1, 0, 7, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod += $acS.m * $axT.h */
   {"MADDC", 0xe800, 0xfc00, 1, 2, {{P_ACCM, 1, 0, 9, 0x0200}, {P_REG19, 1, 0, 7, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod -= $acS.m * $axT.h */
   {"MSUBC", 0xec00, 0xfc00, 1, 2, {{P_ACCM, 1, 0, 9, 0x0200}, {P_REG19, 1, 0, 7, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* f */
   /* $acR <<= 16 */
   {"LSL16", 0xf000, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod += $axS.l * $axS.h */
   {"MADD", 0xf200, 0xfe00, 1, 2, {{P_REG18, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR >>= 16 */
   {"LSR16", 0xf400, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $prod -= $axS.l * $axS.h */
   {"MSUB", 0xf600, 0xfe00, 1, 2, {{P_REG18, 1, 0, 8, 0x0100}, {P_REG1A, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acD.hm = $prod.hm + $ax.h; $acD.l = 0 */
   {"ADDPAXZ", 0xf800, 0xfc00, 1, 2, {{P_ACC, 1, 0, 9, 0x0200}, {P_AX, 1, 0, 8, 0x0100}},
         DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},
   /* $acR.l = 0 */
   {"CLRL", 0xfc00, 0xfe00, 1, 1, {{P_ACCL, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED |
         DSP_OP_UPDATES_SR},
   /* $acD.hm = $prod.hm; $acD.l = 0 */
   {"MOVPZ", 0xfe00, 0xfe00, 1, 1, {{P_ACC, 1, 0, 8, 0x0100}}, DSP_OP_EXTENDED | DSP_OP_UPDATES_SR},

   /* none of them */
   {"CW", 0x0000, 0x0000, 1, 1, {{P_VAL, 2, 0, 0, 0xffff}}, 0}
};

/* extended opcodes */
static const dsp_opcode_t s_opcodes_ext[25] =
{
   /* no operation */
   {"XXX", 0x0000, 0x00fc, 1, 1, {{P_VAL, 1, 0, 0, 0x00ff}}, 0},

   /* $arR-- */
   {"DR", 0x0004, 0x00fc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $arR++ */
   {"IR", 0x0008, 0x00fc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $arR += $ixR */
   {"NR", 0x000c, 0x00fc, 1, 1, {{P_REG, 1, 0, 0, 0x0003}}, 0},
   /* $(D+24) = $(S+28) */
   {"MV", 0x0010, 0x00f0, 1, 2, {{P_REG18, 1, 0, 2, 0x000c}, {P_REG1C, 1, 0, 0, 0x0003}}, 0},

   /* MEM[$D++] = $(S+28) */
   {"S", 0x0020, 0x00e4, 1, 2, {{P_PRG, 1, 0, 0, 0x0003}, {P_REG1C, 1, 0, 3, 0x0018}}, 0},
   /* MEM[$D] = $(D+28); $D += $(D+4) */
   {"SN", 0x0024, 0x00e4, 1, 2, {{P_PRG, 1, 0, 0, 0x0003}, {P_REG1C, 1, 0, 3, 0x0018}}, 0},

   /* $(D+24) = MEM[$S++] */
   {"L", 0x0040, 0x00c4, 1, 2, {{P_REG18, 1, 0, 3, 0x0038}, {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $(D+24) = MEM[$S]; $S += $(S+4) */
   {"LN", 0x0044, 0x00c4, 1, 2, {{P_REG18, 1, 0, 3, 0x0038}, {P_PRG, 1, 0, 0, 0x0003}}, 0},

   /* $(D+24) = MEM[$ar0++]; MEM[$ar3++] = $acS.m */
   {"LS", 0x0080, 0x00ce, 1, 2, {{P_REG18, 1, 0, 4, 0x0030}, {P_ACCM, 1, 0, 0, 0x0001}}, 0},
   /* MEM[$ar0++] = $acS.m; $(D+24) = MEM[$ar3++] */
   {"SL", 0x0082, 0x00ce, 1, 2, {{P_ACCM, 1, 0, 0, 0x0001}, {P_REG18, 1, 0, 4, 0x0030}}, 0},
   /* $(D+24) = MEM[$ar0]; MEM[$ar3++] = $acS.m; $ar0 += $ix0 */
   {"LSN", 0x0084, 0x00ce, 1, 2, {{P_REG18, 1, 0, 4, 0x0030}, {P_ACCM, 1, 0, 0, 0x0001}}, 0},
   /* MEM[$ar0] = $acS.m; $(D+24) = MEM[$ar3++]; $ar0 += $ix0 */
   {"SLN", 0x0086, 0x00ce, 1, 2, {{P_ACCM, 1, 0, 0, 0x0001}, {P_REG18, 1, 0, 4, 0x0030}}, 0},
   /* $(D+24) = MEM[$ar0++]; MEM[$ar3] = $acS.m; $ar3 += $ix3 */
   {"LSM", 0x0088, 0x00ce, 1, 2, {{P_REG18, 1, 0, 4, 0x0030}, {P_ACCM, 1, 0, 0, 0x0001}}, 0},
   /* MEM[$ar0++] = $acS.m; $(D+24) = MEM[$ar3]; $ar3 += $ix3 */
   {"SLM", 0x008a, 0x00ce, 1, 2, {{P_ACCM, 1, 0, 0, 0x0001}, {P_REG18, 1, 0, 4, 0x0030}}, 0},
   /* $(D+24) = MEM[$ar0]; MEM[$ar3] = $acS.m; $ar0 += $ix0; $ar3 += $ix3 */
   {"LSNM", 0x008c, 0x00ce, 1, 2, {{P_REG18, 1, 0, 4, 0x0030}, {P_ACCM, 1, 0, 0, 0x0001}}, 0},
   /* MEM[$ar0] = $acS.m; $(D+24) = MEM[$ar3]; $ar0 += $ix0; $ar3 += $ix3 */
   {"SLNM", 0x008e, 0x00ce, 1, 2, {{P_ACCM, 1, 0, 0, 0x0001}, {P_REG18, 1, 0, 4, 0x0030}}, 0},

   /* $axR.h = MEM[$arS++]; $axR.l = MEM[$ar3++] */
   {"LDAX", 0x00c3, 0x00cf, 1, 2, {{P_AX, 1, 0, 4, 0x0010}, {P_PRG, 1, 0, 5, 0x0020}}, 0},
   /* $axR.h = MEM[$arS]; $axR.l = MEM[$ar3++]; $arS += $ixS */
   {"LDAXN", 0x00c7, 0x00cf, 1, 2, {{P_AX, 1, 0, 4, 0x0010}, {P_PRG, 1, 0, 5, 0x0020}}, 0},
   /* $axR.h = MEM[$arS++]; $axR.l = MEM[$ar3]; $ar3 += $ix3 */
   {"LDAXM", 0x00cb, 0x00cf, 1, 2, {{P_AX, 1, 0, 4, 0x0010}, {P_PRG, 1, 0, 5, 0x0020}}, 0},
   /* $axR.h = MEM[$arS]; $axR.l = MEM[$ar3]; $arS += $ixS; $ar3 += $ix3 */
   {"LDAXNM", 0x00cf, 0x00cf, 1, 2, {{P_AX, 1, 0, 4, 0x0010}, {P_PRG, 1, 0, 5, 0x0020}}, 0},

   /* $ax0.D = MEM[$arS++]; $ax1.R = MEM[$ar3++] */
   {"LD", 0x00c0, 0x00cc, 1, 3, {{P_REGM18, 1, 0, 4, 0x0020}, {P_REGM19, 1, 0, 3, 0x0010},
         {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $ax0.D = MEM[$arS]; $ax1.R = MEM[$ar3++]; $arS += $ixS */
   {"LDN", 0x00c4, 0x00cc, 1, 3, {{P_REGM18, 1, 0, 4, 0x0020}, {P_REGM19, 1, 0, 3, 0x0010},
         {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $ax0.D = MEM[$arS++]; $ax1.R = MEM[$ar3]; $ar3 += $ix3 */
   {"LDM", 0x00c8, 0x00cc, 1, 3, {{P_REGM18, 1, 0, 4, 0x0020}, {P_REGM19, 1, 0, 3, 0x0010},
         {P_PRG, 1, 0, 0, 0x0003}}, 0},
   /* $ax0.D = MEM[$arS]; $ax1.R = MEM[$ar3]; $arS += $ixS; $ar3 += $ix3 */
   {"LDNM", 0x00cc, 0x00cc, 1, 3, {{P_REGM18, 1, 0, 4, 0x0020}, {P_REGM19, 1, 0, 3, 0x0010},
         {P_PRG, 1, 0, 0, 0x0003}}, 0}
};

const dsp_label_t pdlabels[96] =
{
   {0xffa0, "COEF_A1_0", "COEF_A1_0"},
   {0xffa1, "COEF_A2_0", "COEF_A2_0"},
   {0xffa2, "COEF_A1_1", "COEF_A1_1"},
   {0xffa3, "COEF_A2_1", "COEF_A2_1"},
   {0xffa4, "COEF_A1_2", "COEF_A1_2"},
   {0xffa5, "COEF_A2_2", "COEF_A2_2"},
   {0xffa6, "COEF_A1_3", "COEF_A1_3"},
   {0xffa7, "COEF_A2_3", "COEF_A2_3"},
   {0xffa8, "COEF_A1_4", "COEF_A1_4"},
   {0xffa9, "COEF_A2_4", "COEF_A2_4"},
   {0xffaa, "COEF_A1_5", "COEF_A1_5"},
   {0xffab, "COEF_A2_5", "COEF_A2_5"},
   {0xffac, "COEF_A1_6", "COEF_A1_6"},
   {0xffad, "COEF_A2_6", "COEF_A2_6"},
   {0xffae, "COEF_A1_7", "COEF_A1_7"},
   {0xffaf, "COEF_A2_7", "COEF_A2_7"},

   {0xffb0, "0xffb0", NULL},
   {0xffb1, "0xffb1", NULL},
   {0xffb2, "0xffb2", NULL},
   {0xffb3, "0xffb3", NULL},
   {0xffb4, "0xffb4", NULL},
   {0xffb5, "0xffb5", NULL},
   {0xffb6, "0xffb6", NULL},
   {0xffb7, "0xffb7", NULL},
   {0xffb8, "0xffb8", NULL},
   {0xffb9, "0xffb9", NULL},
   {0xffba, "0xffba", NULL},
   {0xffbb, "0xffbb", NULL},
   {0xffbc, "0xffbc", NULL},
   {0xffbd, "0xffbd", NULL},
   {0xffbe, "0xffbe", NULL},
   {0xffbf, "0xffbf", NULL},

   {0xffc0, "0xffc0", NULL},
   {0xffc1, "0xffc1", NULL},
   {0xffc2, "0xffc2", NULL},
   {0xffc3, "0xffc3", NULL},
   {0xffc4, "0xffc4", NULL},
   {0xffc5, "0xffc5", NULL},
   {0xffc6, "0xffc6", NULL},
   {0xffc7, "0xffc7", NULL},
   {0xffc8, "0xffc8", NULL},
   {0xffc9, "DSCR", "DSP DMA Control Reg"},
   {0xffca, "0xffca", NULL},
   {0xffcb, "DSBL", "DSP DMA Block Length"},
   {0xffcc, "0xffcc", NULL},
   {0xffcd, "DSPA", "DSP DMA DMEM Address"},
   {0xffce, "DSMAH", "DSP DMA Mem Address H"},
   {0xffcf, "DSMAL", "DSP DMA Mem Address L"},

   {0xffd0, "0xffd0", NULL},
   {0xffd1, "FORMAT", "Accelerator sample format"},
   {0xffd2, "0xffd2", NULL},
   {0xffd3, "ACDRAW", "Accelerator raw read/write from ARAM"},
   {0xffd4, "ACSAH", "Accelerator start address H"},
   {0xffd5, "ACSAL", "Accelerator start address L"},
   {0xffd6, "ACEAH", "Accelerator end address H"},
   {0xffd7, "ACEAL", "Accelerator end address L"},
   {0xffd8, "ACCAH", "Accelerator current address H"},
   {0xffd9, "ACCAL", "Accelerator current address L"},
   {0xffda, "PRED_SCALE", "ADPCM predictor and scale"},
   {0xffdb, "YN1", "ADPCM output history Y[N - 1]"},
   {0xffdc, "YN2", "ADPCM output history Y[N - 2]"},
   {0xffdd, "ACDSAMP", "Accelerator processed sample read from ARAM or ACIN"},
   {0xffde, "GAIN", "Gain"},
   {0xffdf, "ACIN", "Accelerator MMIO PCM input value"},

   {0xffe0, "0xffe0", NULL},
   {0xffe1, "0xffe1", NULL},
   {0xffe2, "0xffe2", NULL},
   {0xffe3, "0xffe3", NULL},
   {0xffe4, "0xffe4", NULL},
   {0xffe5, "0xffe5", NULL},
   {0xffe6, "0xffe6", NULL},
   {0xffe7, "0xffe7", NULL},
   {0xffe8, "0xffe8", NULL},
   {0xffe9, "0xffe9", NULL},
   {0xffea, "0xffea", NULL},
   {0xffeb, "0xffeb", NULL},
   {0xffec, "0xffec", NULL},
   {0xffed, "0xffed", NULL},
   {0xffee, "0xffee", NULL},
   {0xffef, "AMDM", "ARAM DMA Request Mask"},

   {0xfff0, "0xfff0", NULL},
   {0xfff1, "0xfff1", NULL},
   {0xfff2, "0xfff2", NULL},
   {0xfff3, "0xfff3", NULL},
   {0xfff4, "0xfff4", NULL},
   {0xfff5, "0xfff5", NULL},
   {0xfff6, "0xfff6", NULL},
   {0xfff7, "0xfff7", NULL},
   {0xfff8, "0xfff8", NULL},
   {0xfff9, "0xfff9", NULL},
   {0xfffa, "0xfffa", NULL},
   {0xfffb, "DIRQ", "DSP IRQ Request"},
   {0xfffc, "DMBH", "DSP Mailbox H"},
   {0xfffd, "DMBL", "DSP Mailbox L"},
   {0xfffe, "CMBH", "CPU Mailbox H"},
   {0xffff, "CMBL", "CPU Mailbox L"}
};

const dsp_label_t regnames[36] =
{
   {DSP_REG_AR0, "AR0", "Addr Reg 00"},
   {DSP_REG_AR1, "AR1", "Addr Reg 01"},
   {DSP_REG_AR2, "AR2", "Addr Reg 02"},
   {DSP_REG_AR3, "AR3", "Addr Reg 03"},
   {DSP_REG_IX0, "IX0", "Index Reg 0"},
   {DSP_REG_IX1, "IX1", "Index Reg 1"},
   {DSP_REG_IX2, "IX2", "Index Reg 2"},
   {DSP_REG_IX3, "IX3", "Index Reg 3"},
   {DSP_REG_WR0, "WR0", "Wrapping Register 0"},
   {DSP_REG_WR1, "WR1", "Wrapping Register 1"},
   {DSP_REG_WR2, "WR2", "Wrapping Register 2"},
   {DSP_REG_WR3, "WR3", "Wrapping Register 3"},
   {DSP_REG_ST0, "ST0", "Call stack"},
   {DSP_REG_ST1, "ST1", "Data stack"},
   {DSP_REG_ST2, "ST2", "Loop addr stack"},
   {DSP_REG_ST3, "ST3", "Loop counter stack"},
   {DSP_REG_ACH0, "AC0.H", "Accu High 0"},
   {DSP_REG_ACH1, "AC1.H", "Accu High 1"},
   {DSP_REG_CR, "CR", "Config Register"},
   {DSP_REG_SR, "SR", "Special Register"},
   {DSP_REG_PRODL, "PROD.L", "Prod L"},
   {DSP_REG_PRODM, "PROD.M1", "Prod M1"},
   {DSP_REG_PRODH, "PROD.H", "Prod H"},
   {DSP_REG_PRODM2, "PROD.M2", "Prod M2"},
   {DSP_REG_AXL0, "AX0.L", "Extra Accu L 0"},
   {DSP_REG_AXL1, "AX1.L", "Extra Accu L 1"},
   {DSP_REG_AXH0, "AX0.H", "Extra Accu H 0"},
   {DSP_REG_AXH1, "AX1.H", "Extra Accu H 1"},
   {DSP_REG_ACL0, "AC0.L", "Accu Low 0"},
   {DSP_REG_ACL1, "AC1.L", "Accu Low 1"},
   {DSP_REG_ACM0, "AC0.M", "Accu Mid 0"},
   {DSP_REG_ACM1, "AC1.M", "Accu Mid 1"},

   /* To resolve combined register names. */
   {DSP_REG_ACC0_FULL, "ACC0", "Accu Full 0"},
   {DSP_REG_ACC1_FULL, "ACC1", "Accu Full 1"},
   {DSP_REG_AX0_FULL, "AX0", "Extra Accu 0"},
   {DSP_REG_AX1_FULL, "AX1", "Extra Accu 1"}
};
/* clang-format on */

u8 dsp_opcode_index[65536];

void dsp_init_opcodes(void)
{
   unsigned inst;
   if (dsp_opcode_index[0xffff])
      return;

   for (inst = 0; inst < 65536; inst++)
   {
      unsigned i;
      for (i = 0; i < DSP_OPCODE_COUNT; i++)
      {
         if ((inst & dsp_opcodes[i].opcode_mask) == dsp_opcodes[i].opcode)
            break;
      }
      dsp_opcode_index[inst] = (u8)i;
   }
}

const dsp_opcode_t *dsp_extended_opcode(u16 inst)
{
   const unsigned ext = (inst >> 12) == 0x3 ? inst & 0x7f : inst & 0xff;
   unsigned i;
   for (i = 0; i < sizeof(s_opcodes_ext) / sizeof(s_opcodes_ext[0]); i++)
   {
      if ((ext & s_opcodes_ext[i].opcode_mask) == s_opcodes_ext[i].opcode)
         return &s_opcodes_ext[i];
   }
   return &dsp_opcodes[DSP_OPCODE_COUNT];
}
