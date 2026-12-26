// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "VideoBackends/Software/NativeVertexFormat.h"
#include "VideoCommon/IndexGenerator.h"

class SetupUnit
{
  u32 m_PrimType = PRIM_QUADS;
  int m_VertexCounter = 0;

  OutputVertexData m_Vertices[3];
  OutputVertexData* m_VertPointer[3]{};
  OutputVertexData* m_VertWritePointer{};

  void SetupQuad();
  void SetupTriangle();
  void SetupTriStrip();
  void SetupTriFan();
  void SetupLine();
  void SetupLineStrip();
  void SetupPoint();

public:
  void Init(u32 primitive_type);

  OutputVertexData* GetVertex();

  void SetupVertex();
};
