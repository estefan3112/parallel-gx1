// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteEmu/Extension/DrawsomeTablet.h"

#include "Common/Assert.h"
#include "Common/Common.h"
#include "Common/CommonTypes.h"

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"

#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"

namespace WiimoteEmu
{
static const u8 drawsome_tablet_id[6] = {0xff, 0x00, 0xa4, 0x20, 0x00, 0x13};

// i18n: The "Drawsome" (combination of "Draw" and "Awesome") tablet wiimote extension by Ubisoft.
DrawsomeTablet::DrawsomeTablet() : Extension3rdParty("Drawsome")
{
  // Stylus
  AddGroup(m_stylus = new ControllerEmu::AnalogStick(_trans("Stylus"),
                                                     ControllerEmu::SquareStickGate(1.0)));

  // Touch
  AddGroup(m_touch = new ControllerEmu::Triggers(_trans("Touch")));
  using Translatability = ControllerEmu::Translatability;
  m_touch->AddInput(Translatability::Translate, _trans("Pressure"));
  m_touch->AddInput(Translatability::Translate, _trans("Lift"));
}

void DrawsomeTablet::BuildDesiredExtensionState(DesiredExtensionState* target_state)
{
  using ControllerEmu::MapFloat;

  target_state->type = ExtensionNumber::DRAWSOME_TABLET;
  DataFormat& tablet_data = target_state->data.drawsome_tablet;
  memset(static_cast<void*>(&tablet_data), 0, sizeof(tablet_data));

  // Stylus X/Y (calibrated values):
  constexpr u16 MIN_X = 0x0000;
  constexpr u16 MAX_X = 0x27ff;
  // Note: While 0x15ff seems to be the ideal calibrated value,
  // the "Drawsome" game expects you to go "off screen" a bit to access some menu items.
  constexpr u16 MIN_Y = 0x15ff + 0x100;
  constexpr u16 MAX_Y = 0x00;
  constexpr u16 CENTER_X = (MAX_X + MIN_X + 1) / 2;
  constexpr u16 CENTER_Y = (MAX_Y + MIN_Y + 1) / 2;

  const auto stylus_state = m_stylus->GetState();
  const u16 stylus_x = MapFloat<u16>(stylus_state.x, CENTER_X, MIN_X, MAX_X);
  const u16 stylus_y = MapFloat<u16>(-stylus_state.y, CENTER_Y, MAX_Y, MIN_Y);

  tablet_data.stylus_x1 = u8(stylus_x);
  tablet_data.stylus_x2 = u8(stylus_x >> 8);

  tablet_data.stylus_y1 = u8(stylus_y);
  tablet_data.stylus_y2 = u8(stylus_y >> 8);

  ControlState touch_state[2];
  m_touch->GetState(touch_state, 2);

  // Note: Pen X/Y holds the last value when the pen is lifted.
  const bool is_stylus_lifted = std::lround(touch_state[1]) != 0;

  constexpr u8 NEUTRAL_STATUS = 0x8;
  constexpr u8 PEN_LIFTED_BIT = 0x10;

  u8 status = NEUTRAL_STATUS;

  if (is_stylus_lifted)
    status |= PEN_LIFTED_BIT;

  tablet_data.status = status;

  // Pressure (0 - 0x7ff):
  constexpr u16 MAX_PRESSURE = 0x7ff;

  const u16 pressure = MapFloat<u16>(touch_state[0], 0, 0, MAX_PRESSURE);

  tablet_data.pressure1 = u8(pressure);
  tablet_data.pressure2 = u8(pressure >> 8);
}

void DrawsomeTablet::Update(const DesiredExtensionState& target_state)
{
  DefaultExtensionUpdate(&m_reg,
                         target_state.type == ExtensionNumber::DRAWSOME_TABLET ?
                             &target_state.data.drawsome_tablet :
                             nullptr,
                         sizeof(DataFormat));
}

void DrawsomeTablet::Reset()
{
  EncryptedExtension::Reset();

  memcpy(m_reg.identifier, drawsome_tablet_id, sizeof(drawsome_tablet_id));

  // Assuming calibration data is 0xff filled.
  memset(m_reg.calibration, 0xff, sizeof(m_reg.calibration));
}

ControllerEmu::ControlGroup* DrawsomeTablet::GetGroup(DrawsomeTabletGroup group)
{
  switch (group)
  {
  case DrawsomeTabletGroup::Stylus:
    return m_stylus;
  case DrawsomeTabletGroup::Touch:
    return m_touch;
  default:
    ASSERT(false);
    return nullptr;
  }
}

}  // namespace WiimoteEmu
