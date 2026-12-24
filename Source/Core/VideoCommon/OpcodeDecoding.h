// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

/* The GX command stream: opcode_parse tells one command apart and what it holds, and
 * opcode_decoder_run_fifo runs the FIFO's commands through it. One parser for every reader of
 * the stream, inlined into each, so each is a switch on the opcode as the callback templates
 * were. */

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Inline.h"
#include "Common/Swap.h"

/* Opcodes */
#define GX_NOP 0x00
#define GX_LOAD_BP_REG 0x61
#define GX_LOAD_CP_REG 0x08
#define GX_LOAD_XF_REG 0x10
#define GX_LOAD_INDX_A 0x20
#define GX_LOAD_INDX_B 0x28
#define GX_LOAD_INDX_C 0x30
#define GX_LOAD_INDX_D 0x38
#define GX_CMD_CALL_DL 0x40
#define GX_CMD_UNKNOWN_METRICS 0x44
#define GX_CMD_INVL_VC 0x48
#define GX_PRIMITIVE_START 0x80
#define GX_PRIMITIVE_END 0xbf

#define GX_PRIMITIVE_MASK 0x78
#define GX_PRIMITIVE_SHIFT 3
#define GX_VAT_MASK 0x07

namespace OpcodeDecoder
{
// The values GX_PRIMITIVE_MASK and GX_PRIMITIVE_SHIFT extract. GX_DRAW_QUADS_2 behaves as
// GX_DRAW_QUADS.
enum class Primitive : u8
{
  GX_DRAW_QUADS = 0x0,           // 0x80
  GX_DRAW_QUADS_2 = 0x1,         // 0x88
  GX_DRAW_TRIANGLES = 0x2,       // 0x90
  GX_DRAW_TRIANGLE_STRIP = 0x3,  // 0x98
  GX_DRAW_TRIANGLE_FAN = 0x4,    // 0xA0
  GX_DRAW_LINES = 0x5,           // 0xA8
  GX_DRAW_LINE_STRIP = 0x6,      // 0xB0
  GX_DRAW_POINTS = 0x7           // 0xB8
};
}  // namespace OpcodeDecoder

/* What a command is */
enum opcode_kind
{
  /* a run of NOPs: count */
  OPCODE_NOP,
  /* a CP register: sub_command, value */
  OPCODE_CP,
  /* XF registers: address, count words at data */
  OPCODE_XF,
  /* an indexed XF load: array (the CPArray), index, address, count */
  OPCODE_INDEXED,
  /* a display list: address, count bytes, both 32-byte aligned */
  OPCODE_DISPLAY_LIST,
  /* a BP register: sub_command, value */
  OPCODE_BP,
  /* a primitive: primitive, sub_command (the VAT), count vertices from data on; only its header
   * is in the size, the reader adds count times the vertex size it finds and checks they are
   * there */
  OPCODE_PRIMITIVE,
  /* an unknown or unimplemented one: sub_command is the opcode */
  OPCODE_UNKNOWN
};

typedef struct opcode_command
{
  enum opcode_kind kind;
  u8 sub_command;
  u8 primitive;
  u8 array;
  u16 address;
  u32 value;
  u32 index;
  u32 count;
  const u8* data;
} opcode_command_t;

/* The command at @data, @available bytes there: its size, 0 where it is not all there yet */
static DOLPHIN_FORCE_INLINE u32 opcode_parse(const u8* data, u32 available,
                                             opcode_command_t* cmd)
{
  u8 op;
  if (available < 1)
    return 0;

  op = data[0];
  switch (op)
  {
  case GX_NOP:
  {
    u32 count = 1;
    while (count < available && data[count] == GX_NOP)
      count++;
    cmd->kind = OPCODE_NOP;
    cmd->count = count;
    return count;
  }

  case GX_LOAD_CP_REG:
    if (available < 6)
      return 0;
    cmd->kind = OPCODE_CP;
    cmd->sub_command = data[1];
    cmd->value = common_read_be32(&data[2]);
    return 6;

  case GX_LOAD_XF_REG:
  {
    u32 cmd2;
    u16 stream_size_temp;
    u32 stream_size;
    if (available < 5)
      return 0;
    cmd2 = common_read_be32(&data[1]);
    stream_size_temp = (u16)(cmd2 >> 16);
    ASSERT_MSG(VIDEO, stream_size_temp < 16, "cmd2 = 0x%08X", (unsigned)cmd2);
    stream_size = (stream_size_temp & 0xf) + 1;
    if (available < 5 + stream_size * 4)
      return 0;
    cmd->kind = OPCODE_XF;
    cmd->address = (u16)(cmd2 & 0xffff);
    cmd->count = stream_size;
    cmd->data = &data[5];
    return 5 + stream_size * 4;
  }

  case GX_LOAD_INDX_A: /* position matrices */
  case GX_LOAD_INDX_B: /* normal matrices */
  case GX_LOAD_INDX_C: /* postmatrices */
  case GX_LOAD_INDX_D: /* lights */
  {
    u32 value;
    if (available < 5)
      return 0;
    value = common_read_be32(&data[1]);
    cmd->kind = OPCODE_INDEXED;
    /* GX_LOAD_INDX_A (8*4) is CPArray::XF_A (4+8), and so on */
    cmd->array = (u8)(op / 8 + 8);
    cmd->index = value >> 16;
    cmd->address = (u16)(value & 0xFFF);
    cmd->count = ((value >> 12) & 0xF) + 1;
    return 5;
  }

  case GX_CMD_CALL_DL:
    if (available < 9)
      return 0;
    cmd->kind = OPCODE_DISPLAY_LIST;
    cmd->value = common_read_be32(&data[1]) & ~31u;
    cmd->count = common_read_be32(&data[5]) & ~31u;
    return 9;

  case GX_LOAD_BP_REG:
    if (available < 5)
      return 0;
    cmd->kind = OPCODE_BP;
    cmd->sub_command = data[1];
    cmd->value = common_read_be24(&data[2]);
    return 5;

  default:
    if (op >= GX_PRIMITIVE_START && op <= GX_PRIMITIVE_END)
    {
      if (available < 3)
        return 0;
      cmd->kind = OPCODE_PRIMITIVE;
      cmd->primitive = (u8)((op & GX_PRIMITIVE_MASK) >> GX_PRIMITIVE_SHIFT);
      cmd->sub_command = op & GX_VAT_MASK;
      cmd->count = common_read_be16(&data[1]);
      cmd->data = &data[3];
      return 3;
    }
    break;
  }

  cmd->kind = OPCODE_UNKNOWN;
  cmd->sub_command = op;
  cmd->data = data;
  return 1;
}

/* Runs the commands from @src up to @end, as far as whole ones go; @cycles, where given, the
 * GPU's time they took. Returns where the first one not run starts. */
u8* opcode_decoder_run_fifo(u8* src, u8* end, u32* cycles);
/* The deterministic GPU thread's preprocessing pass over them */
u8* opcode_decoder_preprocess_fifo(u8* src, u8* end);
