// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteEmu/Extension/Turntable.h"

#include "Common/Assert.h"
#include "Common/Common.h"
#include "Common/CommonTypes.h"

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"

#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"

namespace WiimoteEmu
{
static const u8 turntable_id[6] = {0x03, 0x00, 0xa4, 0x20, 0x01, 0x03};

static const u16 turntable_button_bitmasks[9] = {
    Turntable::BUTTON_L_GREEN, Turntable::BUTTON_L_RED, Turntable::BUTTON_L_BLUE,
    Turntable::BUTTON_R_GREEN, Turntable::BUTTON_R_RED, Turntable::BUTTON_R_BLUE,
    Turntable::BUTTON_MINUS,   Turntable::BUTTON_PLUS,  Turntable::BUTTON_EUPHORIA,
};

static const char* const turntable_button_names[6] = {
    _trans("Green Left"),  _trans("Red Left"),  _trans("Blue Left"),
    _trans("Green Right"), _trans("Red Right"), _trans("Blue Right"),
};

Turntable::Turntable() : Extension1stParty("Turntable")
{
  using Translatability = ControllerEmu::Translatability;

  // buttons
  AddGroup(m_buttons = new ControllerEmu::Buttons(_trans("Buttons")));
  for (auto& turntable_button_name : turntable_button_names)
  {
    m_buttons->AddInput(Translatability::Translate, turntable_button_name);
  }

  m_buttons->AddInput(Translatability::DoNotTranslate, "-");
  m_buttons->AddInput(Translatability::DoNotTranslate, "+");

  // i18n: This button name refers to a gameplay element in DJ Hero
  m_buttons->AddInput(Translatability::Translate, _trans("Euphoria"));

  // turntables
  // i18n: "Table" refers to a turntable
  AddGroup(m_left_table = new ControllerEmu::Slider("Table Left", _trans("Left Table")));
  AddGroup(m_right_table =
               // i18n: "Table" refers to a turntable
           new ControllerEmu::Slider("Table Right", _trans("Right Table")));

  // stick
  constexpr auto gate_radius = ControlState(STICK_GATE_RADIUS) / STICK_RADIUS;
  AddGroup(m_stick = new ControllerEmu::OctagonAnalogStick(_trans("Stick"), gate_radius));

  // effect dial
  AddGroup(m_effect_dial = new ControllerEmu::Slider(_trans("Effect")));

  // crossfade
  AddGroup(m_crossfade = new ControllerEmu::Slider(_trans("Crossfade")));
}

void Turntable::BuildDesiredExtensionState(DesiredExtensionState* target_state)
{
  using ControllerEmu::MapFloat;

  DataFormat tt_data = {};

  // stick
  {
    const ControllerEmu::AnalogStick::StateData stick_state = m_stick->GetState();

    tt_data.sx = MapFloat<u8>(stick_state.x, STICK_CENTER, 0, STICK_RANGE);
    tt_data.sy = MapFloat<u8>(stick_state.y, STICK_CENTER, 0, STICK_RANGE);
  }

  // left table
  {
    const ControllerEmu::Slider::StateData lt = m_left_table->GetState();
    const s8 tt = MapFloat<s8>(lt.value, 0, -TABLE_RANGE, TABLE_RANGE);

    tt_data.ltable1 = tt;
    tt_data.ltable2 = tt >> 5;
  }

  // right table
  {
    const ControllerEmu::Slider::StateData rt = m_right_table->GetState();
    const s8 tt = MapFloat<s8>(rt.value, 0, -TABLE_RANGE, TABLE_RANGE);

    tt_data.rtable1 = tt;
    tt_data.rtable2 = tt >> 1;
    tt_data.rtable3 = tt >> 3;
    tt_data.rtable4 = tt >> 5;
  }

  // effect dial
  {
    const auto dial_state = m_effect_dial->GetState();
    const u8 dial = MapFloat<u8>(dial_state.value, EFFECT_DIAL_CENTER, 0, EFFECT_DIAL_RANGE);

    tt_data.dial1 = dial;
    tt_data.dial2 = dial >> 3;
  }

  // crossfade slider
  {
    const ControllerEmu::Slider::StateData cfs = m_crossfade->GetState();

    tt_data.slider = MapFloat<u8>(cfs.value, CROSSFADE_CENTER, 0, CROSSFADE_RANGE);
  }

  // buttons
  m_buttons->GetState(&tt_data.bt, turntable_button_bitmasks);

  // flip button bits :/
  tt_data.bt ^= (BUTTON_L_GREEN | BUTTON_L_RED | BUTTON_L_BLUE | BUTTON_R_GREEN | BUTTON_R_RED |
                 BUTTON_R_BLUE | BUTTON_MINUS | BUTTON_PLUS | BUTTON_EUPHORIA);

  target_state->type = ExtensionNumber::TURNTABLE;
  target_state->data.turntable = tt_data;
}

void Turntable::Update(const DesiredExtensionState& target_state)
{
  DefaultExtensionUpdate(
      &m_reg,
      target_state.type == ExtensionNumber::TURNTABLE ? &target_state.data.turntable : nullptr,
      sizeof(DataFormat));
}

void Turntable::Reset()
{
  EncryptedExtension::Reset();

  memcpy(m_reg.identifier, turntable_id, sizeof(turntable_id));

  // TODO: Is there calibration data?
}

ControllerEmu::ControlGroup* Turntable::GetGroup(TurntableGroup group)
{
  switch (group)
  {
  case TurntableGroup::Buttons:
    return m_buttons;
  case TurntableGroup::Stick:
    return m_stick;
  case TurntableGroup::EffectDial:
    return m_effect_dial;
  case TurntableGroup::LeftTable:
    return m_left_table;
  case TurntableGroup::RightTable:
    return m_right_table;
  case TurntableGroup::Crossfade:
    return m_crossfade;
  default:
    ASSERT(false);
    return nullptr;
  }
}
}  // namespace WiimoteEmu
