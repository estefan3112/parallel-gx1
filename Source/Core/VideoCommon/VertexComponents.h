/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef VIDEOCOMMON_VERTEX_COMPONENTS_H
#define VIDEOCOMMON_VERTEX_COMPONENTS_H

/* What the vertices of a draw have */
enum
{
   VB_HAS_TEXMTXIDX0 = (1 << 0),
   VB_HAS_TEXMTXIDX1 = (1 << 1),
   VB_HAS_TEXMTXIDX2 = (1 << 2),
   VB_HAS_TEXMTXIDX3 = (1 << 3),
   VB_HAS_TEXMTXIDX4 = (1 << 4),
   VB_HAS_TEXMTXIDX5 = (1 << 5),
   VB_HAS_TEXMTXIDX6 = (1 << 6),
   VB_HAS_TEXMTXIDX7 = (1 << 7),
   VB_HAS_TEXMTXIDXALL = (0xff << 0),

   VB_HAS_POSMTXIDX = (1 << 8),

   /* VB_HAS_POS = 0: implied, it always has pos! don't bother testing */
   VB_HAS_NORMAL = (1 << 9),
   VB_HAS_TANGENT = (1 << 10),
   VB_HAS_BINORMAL = (1 << 11),

   VB_COL_SHIFT = 12,
   VB_HAS_COL0 = (1 << 12),
   VB_HAS_COL1 = (1 << 13),
   VB_HAS_SHARED = 0x3f << 8,

   VB_HAS_UV0 = (1 << 16),
   VB_HAS_UV1 = (1 << 17),
   VB_HAS_UV2 = (1 << 18),
   VB_HAS_UV3 = (1 << 19),
   VB_HAS_UV4 = (1 << 20),
   VB_HAS_UV5 = (1 << 21),
   VB_HAS_UV6 = (1 << 22),
   VB_HAS_UV7 = (1 << 23),
   VB_HAS_UVALL = (0xff << 16),
   VB_HAS_UVTEXMTXSHIFT = 16
};

#endif
