// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cmath>

#include <cstring>

#include "Common/CommonTypes.h"
#include "InputCommon/ControlReference/ControlReferenceC.h"
#include "InputCommon/ControllerInterface/CoreDevice.h"

namespace ControllerEmu
{
template <typename T>
T ControlStateCast(ControlState value);
}

// ControlReference
//
// These are what you create to actually use the inputs, InputReference or OutputReference.
//
// After being bound to devices and controls with UpdateReference,
// each one can link to multiple devices and controls
// when you change a ControlReference's expression,
// you must use UpdateReference on it to rebind controls
//

class ControlReference
{
public:
  // Note: this is per thread.
  static void SetInputGate(bool enable) { control_ref_set_input_gate(enable); }
  static bool GetInputGate() { return control_ref_get_input_gate(); }

  // An input reads its bound controls; an output sets them to state
  enum class Kind : u8
  {
    Input = CONTROL_REF_INPUT,
    Output = CONTROL_REF_OUTPUT,
  };

  explicit ControlReference(Kind kind = Kind::Input)
  {
    control_ref_init(&m_ref, static_cast<enum control_ref_kind>(kind));
  }
  ~ControlReference() { control_ref_deinit(&m_ref); }
  ControlReference(const ControlReference&) = delete;
  ControlReference& operator=(const ControlReference&) = delete;

  // An input's value, or, for an output, 0 once its controls are set to state
  ControlState State(const ControlState state = 0) { return control_ref_state(&m_ref, state); }

  template <typename T>
  T GetState()
  {
    return ControllerEmu::ControlStateCast<T>(State());
  }

  int BoundCount() const { return control_ref_bound_count(&m_ref); }
  // Binds the expression to the devices in env. Builds a new binding and swaps it in, so a
  // thread reading the old one is never disturbed.
  void UpdateReference(expr_env_t& env) { control_ref_update(&m_ref, &env); }
  // A malloc'd copy of the expression for the caller to free, null when there is none.
  char* CopyExpression() const { return control_ref_copy_expression(&m_ref); }
  // Whether there is an expression at all, without copying it.
  bool HasExpression() const { return control_ref_has_expression(&m_ref); }

  void SetExpression(const char* expr) { SetExpression(expr, std::strlen(expr)); }
  // The expression is length characters, not terminated
  void SetExpression(const char* expr, size_t length)
  {
    control_ref_set_expression(&m_ref, expr, length);
  }

  ControlState GetRange() const { return control_ref_get_range(&m_ref); }
  void SetRange(ControlState range) { control_ref_set_range(&m_ref, range); }

private:
  control_ref_t m_ref;
};

namespace ControllerEmu
{
template <>
inline bool ControlStateCast<bool>(ControlState value)
{
  // Round to nearest of 0 or 1.
  return std::lround(value) > 0;
}

template <>
inline int ControlStateCast<int>(ControlState value)
{
  return std::lround(value);
}

template <>
inline ControlState ControlStateCast<ControlState>(ControlState value)
{
  return value;
}
}  // namespace ControllerEmu

// A reference read for its value: an input, as it is made by default
using InputReference = ControlReference;
