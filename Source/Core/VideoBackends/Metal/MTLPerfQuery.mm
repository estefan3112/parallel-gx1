// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoBackends/Metal/MTLPerfQuery.h"

#include "VideoBackends/Metal/MTLStateTracker.h"

void Metal::PerfQuery::EnableQuery(PerfQueryGroup type)
{
  if (type == PQG_ZCOMP_ZCOMPLOC || type == PQG_ZCOMP)
    g_state_tracker->EnablePerfQuery(type, m_current_query);
}

void Metal::PerfQuery::DisableQuery(PerfQueryGroup type)
{
  if (type == PQG_ZCOMP_ZCOMPLOC || type == PQG_ZCOMP)
    g_state_tracker->DisablePerfQuery();
}

void Metal::PerfQuery::ResetQuery()
{
  m_current_query++;
  mtl_progress_reset_queries(g_state_tracker->Progress(), m_current_query);
}

u32 Metal::PerfQuery::GetQueryResult(PerfQueryType type)
{
  mtl_progress_t* const progress = g_state_tracker->Progress();
  u32 result = 0;
  if (type == PQ_ZCOMP_INPUT_ZCOMPLOC || type == PQ_ZCOMP_OUTPUT_ZCOMPLOC)
  {
    result = mtl_progress_query_sum(progress, PQG_ZCOMP_ZCOMPLOC);
  }
  else if (type == PQ_ZCOMP_INPUT || type == PQ_ZCOMP_OUTPUT)
  {
    result = mtl_progress_query_sum(progress, PQG_ZCOMP);
  }
  else if (type == PQ_BLEND_INPUT)
  {
    result = mtl_progress_query_sum(progress, PQG_ZCOMP) +
             mtl_progress_query_sum(progress, PQG_ZCOMP_ZCOMPLOC);
  }

  return result / 4;
}

void Metal::PerfQuery::FlushResults()
{
  if (IsFlushed())
    return;

  // There's a possibility that some active performance queries are unflushed
  g_state_tracker->FlushEncoders();
  g_state_tracker->NotifyOfCPUGPUSync();

  mtl_progress_wait_queries(g_state_tracker->Progress());
}

bool Metal::PerfQuery::IsFlushed() const
{
  return mtl_progress_queries_done(g_state_tracker->Progress());
}
