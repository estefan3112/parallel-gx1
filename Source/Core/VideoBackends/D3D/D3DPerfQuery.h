// Copyright 2012 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "VideoBackends/D3D/D3DBase.h"
#include "VideoCommon/PerfQueryBase.h"

namespace DX11
{
class PerfQuery final : public PerfQueryBase
{
public:
  PerfQuery();
  ~PerfQuery();

  void EnableQuery(PerfQueryGroup group);
  void DisableQuery(PerfQueryGroup group);
  void ResetQuery();
  u32 GetQueryResult(PerfQueryType type);
  void FlushResults();
  bool IsFlushed() const;

private:
  struct ActiveQuery
  {
    ComPtr<ID3D11Query> query;
    PerfQueryGroup query_group{};
  };

  void WeakFlush();

  // Only use when non-empty
  void FlushOne();

  // when testing in SMS: 64 was too small, 128 was ok
  static const int PERF_QUERY_BUFFER_SIZE = 512;

  ActiveQuery m_query_buffer[PERF_QUERY_BUFFER_SIZE];
  int m_query_read_pos;
};

}  // namespace DX11
