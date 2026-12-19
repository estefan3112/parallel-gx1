// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/GraphicsModSystem/Runtime/Actions/MoveAction.h"

MoveAction::MoveAction(common_vec3_t position_offset) : m_position_offset(position_offset)
{
}

void MoveAction::OnProjection(GraphicsModActionData::Projection* projection)
{
  if (!projection) [[unlikely]]
    return;

  if (!projection->matrix) [[unlikely]]
    return;

  const common_mat44_t translation = common_mat44_translate(&m_position_offset);
  common_mat44_mul(projection->matrix, &translation, projection->matrix);
}

void MoveAction::OnProjectionAndTexture(GraphicsModActionData::Projection* projection)
{
  if (!projection) [[unlikely]]
    return;

  if (!projection->matrix) [[unlikely]]
    return;

  const common_mat44_t translation = common_mat44_translate(&m_position_offset);
  common_mat44_mul(projection->matrix, &translation, projection->matrix);
}
