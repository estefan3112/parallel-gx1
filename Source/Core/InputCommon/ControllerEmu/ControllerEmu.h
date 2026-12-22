// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// The C++ names of the emulated controllers' building blocks, over their C structs
// (ControllerEmuC.h). The groups are those structs with inline calls: no group adds data or
// virtual calls of its own, and each is freed as the type it was made as.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

#include <retro_miscellaneous.h>

#include "Common/BitUtils.h"
#include "Common/Common.h"
#include "Common/CommonTypes.h"
#include "Common/IniData.h"
#include "Common/MathUtil.h"
#include "Common/Matrix.h"
#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/ControllerInterface/CoreDevice.h"


constexpr const char* DIRECTION_UP = _trans("Up");
constexpr const char* DIRECTION_DOWN = _trans("Down");
constexpr const char* DIRECTION_LEFT = _trans("Left");
constexpr const char* DIRECTION_RIGHT = _trans("Right");

constexpr const char* named_directions[] = {DIRECTION_UP, DIRECTION_DOWN, DIRECTION_LEFT,
                                            DIRECTION_RIGHT};

namespace ControllerEmu
{
// Represents calibration data found on Wii Remotes + extensions with a zero and a max value.
// (e.g. accelerometer data)
// Bits of precision specified to handle common situation of differing precision in the actual data.
template <typename T, size_t Bits> struct TwoPointCalibration
{
  TwoPointCalibration() = default;
  TwoPointCalibration(const T& zero_, const T& max_) : zero{zero_}, max{max_} {}

  // Sanity check is that max and zero are not equal.
  constexpr bool IsSane() const
  {
    if constexpr (std::is_arithmetic_v<T>)
    {
      return max != zero;
    }
    else
    {
      return std::ranges::equal(max.data, zero.data, std::ranges::not_equal_to{});
    }
  }

  static constexpr size_t BITS_OF_PRECISION = Bits;

  T zero{};
  T max{};
};

// Represents calibration data with a min, zero, and max value. (e.g. joystick data)
template <typename T, size_t Bits> struct ThreePointCalibration
{
  ThreePointCalibration() = default;
  ThreePointCalibration(const T& min_, const T& zero_, const T& max_)
      : min{min_}, zero{zero_}, max{max_}
  {
  }

  // Sanity check is that min and max are on opposite sides of the zero value.
  constexpr bool IsSane() const
  {
    if constexpr (std::is_arithmetic_v<T>)
    {
      return MathUtil::Sign(zero - min) * MathUtil::Sign(zero - max) == -1;
    }
    else
    {
      for (size_t i = 0; i != std::size(zero.data); ++i)
      {
        if (MathUtil::Sign(zero.data[i] - min.data[i]) *
                MathUtil::Sign(zero.data[i] - max.data[i]) !=
            -1)
        {
          return false;
        }
      }
      return true;
    }
  }

  static constexpr size_t BITS_OF_PRECISION = Bits;

  T min{};
  T zero{};
  T max{};
};

// Represents a raw/uncalibrated N-dimensional value of input data. (e.g. Joystick X and Y)
// Underlying type may be an unsigned type or a vector of an unsigned type.
template <typename T, size_t Bits> struct RawValue
{
  constexpr RawValue() = default;
  constexpr explicit RawValue(const T& value_) : value{value_} {}

  static constexpr size_t BITS_OF_PRECISION = Bits;

  T value{};

  constexpr bool operator==(const RawValue& other) const = default;
};

// Maps a float from -1.0..+1.0 to an integer in the provided range.
template <typename T, typename F>
T MapFloat(F input_value, T zero_value, T neg_1_value = std::numeric_limits<T>::min(),
           T pos_1_value = std::numeric_limits<T>::max())
{
  static_assert(std::is_integral<T>(), "T is only sane for int types.");
  static_assert(std::is_floating_point<F>(), "F is only sane for float types.");

  static_assert(std::numeric_limits<long long>::min() <= std::numeric_limits<T>::min() &&
                    std::numeric_limits<long long>::max() >= std::numeric_limits<T>::max(),
                "long long is not a superset of T. use of std::llround is not sane.");

  // Here we round when converting from float to int.
  // After applying our deadzone, resizing, and reshaping math
  // we sometimes have a near-zero value which is slightly negative. (e.g. -0.0001)
  // Casting would round down but rounding will yield our "zero_value".

  if (input_value > 0)
    return T(std::llround((pos_1_value - zero_value) * input_value + zero_value));
  else
    return T(std::llround((zero_value - neg_1_value) * input_value + zero_value));
}

enum class Translatability
{
  DoNotTranslate = CEMU_DO_NOT_TRANSLATE,
  Translate = CEMU_TRANSLATE,
};

enum class SettingVisibility
{
  Normal,
  Advanced,
};

// How a setting is shown and saved: only the ini name is kept, the rest is for a settings UI.
struct NumericSettingDetails
{
  NumericSettingDetails(const char* const _ini_name, const char* const _ui_suffix = nullptr,
                        const char* const _ui_description = nullptr,
                        const char* const _ui_name = nullptr,
                        SettingVisibility _visibility = SettingVisibility::Normal)
      : ini_name(_ini_name), ui_suffix(_ui_suffix), ui_description(_ui_description),
        ui_name(_ui_name ? _ui_name : _ini_name), visibility(_visibility)
  {
  }

  const char* const ini_name;
  const char* const ui_suffix;
  const char* const ui_description;
  const char* const ui_name;
  const SettingVisibility visibility;
};

template <typename T> struct SettingType;
template <> struct SettingType<int>
{
  static constexpr cemu_setting_type value = CEMU_SETTING_INT;
};
template <> struct SettingType<double>
{
  static constexpr cemu_setting_type value = CEMU_SETTING_DOUBLE;
};
template <> struct SettingType<bool>
{
  static constexpr cemu_setting_type value = CEMU_SETTING_BOOL;
};

// A setting's value, an int, a double or a bool, which an expression may give instead
template <typename T> class SettingValue : public cemu_setting_value_t
{
public:
  SettingValue() { cemu_setting_value_init(this); }
  ~SettingValue() { cemu_setting_value_deinit(this); }
  SettingValue(const SettingValue&) = delete;
  SettingValue& operator=(const SettingValue&) = delete;

  T GetValue() const
  {
    auto* const self = const_cast<SettingValue*>(this);
    if constexpr (std::is_same_v<T, int>)
      return cemu_setting_get_int(self);
    else if constexpr (std::is_same_v<T, bool>)
      return cemu_setting_get_bool(self);
    else
      return cemu_setting_get_double(self);
  }

  bool IsSimpleValue() const { return cemu_setting_is_simple(this); }
};

using Control = cemu_control_t;
using NumericSetting = cemu_numeric_setting_t;

// A group of controls and settings; each kind of group below is one of these
class ControlGroup : public cemu_group_t
{
public:
  enum class DefaultValue
  {
    AlwaysEnabled = CEMU_ALWAYS_ENABLED,
    Enabled = CEMU_ENABLED,
    Disabled = CEMU_DISABLED,
  };

  explicit ControlGroup(const char* name_,
                        DefaultValue default_value_ = DefaultValue::AlwaysEnabled)
      : ControlGroup(name_, name_, default_value_)
  {
  }
  ControlGroup(const char* name_, const char* ui_name_,
               DefaultValue default_value_ = DefaultValue::AlwaysEnabled)
  {
    cemu_group_init(this, name_, ui_name_, CEMU_GROUP_OTHER,
                    static_cast<cemu_default_value>(default_value_));
    Own<ControlGroup>();
  }
  ~ControlGroup() { cemu_group_deinit(this); }
  ControlGroup(const ControlGroup&) = delete;
  ControlGroup& operator=(const ControlGroup&) = delete;

  // The names are literals the controls lend
  void AddInput(Translatability translate, const char* name_)
  {
    cemu_group_add_input(this, static_cast<cemu_translatability>(translate), name_, name_);
  }
  void AddInput(Translatability translate, const char* name_, const char* ui_name_)
  {
    cemu_group_add_input(this, static_cast<cemu_translatability>(translate), name_, ui_name_);
  }
  void AddOutput(Translatability translate, const char* name_)
  {
    cemu_group_add_output(this, static_cast<cemu_translatability>(translate), name_);
  }

  template <typename T>
  void AddSetting(SettingValue<T>* value, const NumericSettingDetails& details,
                  std::common_type_t<T> default_value_, std::common_type_t<T> = {},
                  std::common_type_t<T> = T(100))
  {
    cemu_group_add_setting(this, value, SettingType<T>::value, details.ini_name,
                           static_cast<double>(T(default_value_)));
  }

  void SetControlExpression(int index, const char* expression)
  {
    cemu_group_set_control_expression(this, index, expression);
  }

  bool HasEnabledSetting() const { return enabled_setting != nullptr; }

  // The group's enabled state, as its setting has it
  bool IsEnabled() { return cemu_setting_get_bool(&enabled); }

protected:
  // A group made by a kind below, which inits it as that kind
  ControlGroup() = default;

  // Freed as the type it is, by the container that holds it
  template <typename G> void Own()
  {
    destroy = [](cemu_group_t* group) { delete static_cast<G*>(group); };
  }
};

struct StickGate : cemu_stick_gate_t
{
  StickGate(cemu_stick_gate_shape shape_, ControlState size_)
  {
    shape = shape_;
    size = size_;
  }
  ControlState GetRadiusAtAngle(double ang) const
  {
    return cemu_stick_gate_radius_at_angle(this, ang);
  }
};

struct OctagonStickGate : StickGate
{
  explicit OctagonStickGate(ControlState radius) : StickGate(CEMU_GATE_OCTAGON, radius) {}
};

struct RoundStickGate : StickGate
{
  explicit RoundStickGate(ControlState radius) : StickGate(CEMU_GATE_ROUND, radius) {}
};

struct SquareStickGate : StickGate
{
  explicit SquareStickGate(ControlState half_width) : StickGate(CEMU_GATE_SQUARE, half_width) {}
};

class Buttons : public ControlGroup
{
public:
  explicit Buttons(const char* name_) : Buttons(name_, name_) {}
  Buttons(const char* ini_name, const char* group_name)
  {
    cemu_buttons_init(this, ini_name, group_name);
    Own<Buttons>();
  }

  // ORs into *buttons the bitmask of each pressed control, in order
  template <typename C> void GetState(C* const buttons, const C* bitmasks)
  {
    int i;
    for (i = 0; i < num_controls; i++)
      *buttons |= *(bitmasks++) * cemu_control_pressed(controls[i]);
  }
};

class ModifySettingsButton : public Buttons
{
public:
  explicit ModifySettingsButton(const char* button_name) : Buttons(button_name)
  {
    cemu_modify_settings_init(this, button_name);
    Own<ModifySettingsButton>();
  }

  void AddInput(const char* button_name, bool toggle = false)
  {
    cemu_modify_settings_add_input(this, button_name, toggle);
  }
  void UpdateState() { cemu_modify_settings_update(this); }
  // Whether the setting of the hotkey at that index is on
  bool IsSettingActive(int index) const { return u.modify.hotkeys[index].active; }
};

class MixedTriggers : public ControlGroup
{
public:
  explicit MixedTriggers(const char* name_)
  {
    cemu_mixed_triggers_init(this, name_);
    Own<MixedTriggers>();
  }

  void GetState(u16* digital, const u16* bitmasks, ControlState* analog, bool adjusted = true)
  {
    cemu_mixed_triggers_get_state(this, digital, bitmasks, analog, adjusted);
  }
};

class Triggers : public ControlGroup
{
public:
  explicit Triggers(const char* name_)
  {
    cemu_triggers_init(this, name_);
    Own<Triggers>();
  }

  // Writes count trigger states to out, 0 for any past the group's triggers.
  void GetState(ControlState* out, std::size_t count) { cemu_triggers_get_state(this, out, count); }
};

class Slider : public ControlGroup
{
public:
  struct StateData
  {
    ControlState value{};
  };

  Slider(const char* name_, const char* ui_name_)
  {
    cemu_slider_init(this, name_, ui_name_);
    Own<Slider>();
  }
  explicit Slider(const char* name_) : Slider(name_, name_) {}

  StateData GetState() { return {cemu_slider_get_state(this)}; }
};

class IRPassthrough : public ControlGroup
{
public:
  IRPassthrough(const char* name_, const char* ui_name_)
  {
    cemu_ir_passthrough_init(this, name_, ui_name_);
    Own<IRPassthrough>();
  }

  ControlState GetObjectPositionX(size_t object_index)
  {
    return cemu_ir_passthrough_x(this, object_index);
  }
  ControlState GetObjectPositionY(size_t object_index)
  {
    return cemu_ir_passthrough_y(this, object_index);
  }
  ControlState GetObjectSize(size_t object_index)
  {
    return cemu_ir_passthrough_size(this, object_index);
  }
  bool AreInputsBound() const { return cemu_group_inputs_bound(this); }
};

class IMUAccelerometer : public ControlGroup
{
public:
  using StateData = common_vec3_t;

  IMUAccelerometer(const char* name_, const char* ui_name_)
  {
    cemu_imu_accelerometer_init(this, name_, ui_name_);
    Own<IMUAccelerometer>();
  }

  // Returns false, leaving state as it was, when no input is bound.
  bool GetState(StateData* state) { return cemu_imu_accelerometer_get_state(this, state); }
  bool AreInputsBound() const { return cemu_group_inputs_bound(this); }
};

class IMUCursor : public ControlGroup
{
public:
  IMUCursor(const char* name_, const char* ui_name_)
  {
    cemu_imu_cursor_init(this, name_, ui_name_);
    Own<IMUCursor>();
  }

  // Yaw movement in radians.
  ControlState GetTotalYaw() { return cemu_imu_cursor_total_yaw(this); }
  ControlState GetAccelWeight() { return cemu_imu_cursor_accel_weight(this); }
};

class IMUGyroscope : public ControlGroup
{
public:
  using StateData = common_vec3_t;

  IMUGyroscope(const char* name_, const char* ui_name_)
  {
    cemu_imu_gyroscope_init(this, name_, ui_name_);
    Own<IMUGyroscope>();
  }

  StateData GetRawState() { return cemu_imu_gyroscope_raw_state(this); }
  // Also updates the state by default
  // Returns false, leaving state as it was, when no input is bound.
  bool GetState(StateData* state, bool update = true)
  {
    return cemu_imu_gyroscope_get_state(this, state, update);
  }
  // Value is in rad/s.
  ControlState GetDeadzone() { return cemu_imu_gyroscope_deadzone(this); }
};

class Shake : public ControlGroup
{
public:
  using StateData = common_vec3_t;

  explicit Shake(const char* name_, ControlState default_intensity_scale = 1)
  {
    cemu_shake_init(this, name_, default_intensity_scale);
    Own<Shake>();
  }

  StateData GetState(bool adjusted = true) { return cemu_shake_get_state(this, adjusted); }
  ControlState GetDeadzone() { return cemu_shake_deadzone(this); }
  // Return total travel distance in meters.
  ControlState GetIntensity() { return cemu_shake_intensity(this); }
  // Return frequency in Hz.
  ControlState GetFrequency() { return cemu_shake_frequency(this); }
};

// A stick, force, tilt or cursor group, which reshapes its input to a calibrated gate
class ReshapableInput : public ControlGroup
{
public:
  using ReshapeData = common_dvec2_t;
  using CalibrationData = cemu_calibration_t;

  ReshapeData GetReshapableState(bool adjusted) { return cemu_reshape_state(this, adjusted); }
  ControlState GetGateRadiusAtAngle(double angle)
  {
    return cemu_reshape_gate_radius_at_angle(this, angle);
  }
  ControlState GetInputRadiusAtAngle(double angle)
  {
    return cemu_reshape_input_radius_at_angle(this, angle);
  }
  ControlState GetDeadzonePercentage() { return cemu_reshape_deadzone_percentage(this); }
  void SetCalibrationFromGate(const StickGate& gate)
  {
    cemu_reshape_set_calibration_from_gate(this, &gate);
  }
  CalibrationData GetCalibrationData() { return cemu_reshape_calibration(this); }
  void SetCalibrationData(const CalibrationData& data)
  {
    cemu_reshape_set_calibration(this, &data);
  }
  ReshapeData GetCenter() { return cemu_reshape_center(this); }

protected:
  ReshapableInput() = default;
};

class AnalogStick : public ReshapableInput
{
public:
  using StateData = ReshapeData;

  AnalogStick(const char* name_, const StickGate& stick_gate)
      : AnalogStick(name_, name_, stick_gate)
  {
  }
  AnalogStick(const char* name_, const char* ui_name_, const StickGate& stick_gate)
  {
    cemu_analog_stick_init(this, name_, ui_name_, &stick_gate);
    Own<AnalogStick>();
  }

  StateData GetState() { return cemu_reshape_state(this, true); }

protected:
  AnalogStick() = default;
};

// An AnalogStick with an OctagonStickGate
class OctagonAnalogStick : public AnalogStick
{
public:
  OctagonAnalogStick(const char* name_, ControlState gate_radius)
      : OctagonAnalogStick(name_, name_, gate_radius)
  {
  }
  OctagonAnalogStick(const char* name_, const char* ui_name_, ControlState gate_radius)
  {
    cemu_octagon_analog_stick_init(this, name_, ui_name_, gate_radius);
    Own<OctagonAnalogStick>();
  }
};

class Force : public ReshapableInput
{
public:
  using StateData = common_vec3_t;

  explicit Force(const char* name_)
  {
    cemu_force_init(this, name_);
    Own<Force>();
  }

  StateData GetState(bool adjusted = true) { return cemu_force_get_state(this, adjusted); }
  // Velocities returned in m/s.
  ControlState GetSpeed() { return cemu_force_speed(this); }
  ControlState GetReturnSpeed() { return cemu_force_return_speed(this); }
  // Return twist angle in radians.
  ControlState GetTwistAngle() { return cemu_force_twist_angle(this); }
  // Return swing distance in meters.
  ControlState GetMaxDistance() { return cemu_force_max_distance(this); }
};

class Tilt : public ReshapableInput
{
public:
  using StateData = ReshapeData;

  explicit Tilt(const char* name_)
  {
    cemu_tilt_init(this, name_);
    Own<Tilt>();
  }

  StateData GetState() { return cemu_reshape_state(this, true); }
  // Return peak rotational velocity (for a complete turn) in radians/sec
  ControlState GetMaxRotationalVelocity() { return cemu_tilt_max_rotational_velocity(this); }
};

class Cursor : public ReshapableInput
{
public:
  struct StateData : cemu_cursor_state_t
  {
    bool IsVisible() const { return !std::isnan(x); }
  };

  Cursor(const char* name_, const char* ui_name_)
  {
    cemu_cursor_init(this, name_, ui_name_);
    Own<Cursor>();
  }

  // Modifies the state
  StateData GetState(bool adjusted)
  {
    StateData state;
    static_cast<cemu_cursor_state_t&>(state) = cemu_cursor_get_state(this, adjusted);
    return state;
  }
  // Yaw movement in radians.
  ControlState GetTotalYaw() { return cemu_cursor_total_yaw(this); }
  // Pitch movement in radians.
  ControlState GetTotalPitch() { return cemu_cursor_total_pitch(this); }
  // Vertical offset in meters.
  ControlState GetVerticalOffset() { return cemu_cursor_vertical_offset(this); }
};

// Groups under one name: a controller, or an attachment of one
class ControlGroupContainer : public cemu_container_t
{
public:
  ControlGroupContainer() { cemu_container_init(this, &s_ops); }
  virtual ~ControlGroupContainer() { cemu_container_deinit(this); }

  ControlGroupContainer(const ControlGroupContainer&) = delete;
  ControlGroupContainer& operator=(const ControlGroupContainer&) = delete;

  void LoadGroupsConfig(ini_section* sec, const char* base)
  {
    cemu_container_load(this, sec, base);
  }
  void SaveGroupsConfig(ini_section* sec, const char* base)
  {
    cemu_container_save(this, sec, base);
  }

  // The name in config files, kept by the container
  virtual const char* GetName() const = 0;

  void UpdateGroupsReferences(expr_env_t& env) { cemu_container_update_references(this, &env); }

protected:
  // Takes the group, behind those the container has
  void AddGroup(cemu_group_t* group) { cemu_container_add_group(this, group); }

private:
  static const cemu_container_ops_t s_ops;
};

inline const cemu_container_ops_t ControlGroupContainer::s_ops = {
    [](const cemu_container_t* container) {
      return static_cast<const ControlGroupContainer*>(container)->GetName();
    },
    [](cemu_container_t* container) { delete static_cast<ControlGroupContainer*>(container); },
    nullptr,
    nullptr,
};

class AttachedController : public ControlGroupContainer
{
};

class Attachments : public ControlGroup
{
public:
  explicit Attachments(const char* name_)
  {
    cemu_attachments_init(this, name_);
    Own<Attachments>();
  }

  // Takes the attachment, behind those the group has
  void AddAttachment(AttachedController* att) { cemu_attachments_add(this, att); }
  u32 GetSelectedAttachment() { return cemu_attachments_selected(this); }
  void SetSelectedAttachment(u32 val) { cemu_attachments_set_selected(this, val); }
  AttachedController* GetAttachment(u32 index) const
  {
    return static_cast<AttachedController*>(u.attachments.items[index]);
  }
  u32 GetAttachmentCount() const { return u.attachments.count; }
};

class EmulatedController : public ControlGroupContainer
{
public:
  EmulatedController()
  {
    cemu_controller_init(&m_controller);
    ops = &s_emulated_ops;
  }
  ~EmulatedController() override
  {
    // the groups go first: the expressions still bound hold the controller's variables
    cemu_container_deinit(this);
    cemu_controller_deinit(&m_controller);
  }

  virtual void LoadDefaults() { cemu_controller_load_defaults(&m_controller, this); }

  void LoadConfig(ini_section* sec) { cemu_controller_load(&m_controller, this, sec); }
  void SaveConfig(ini_section* sec) { cemu_controller_save(&m_controller, this, sec); }

  EmulatedController(const EmulatedController&) = delete;
  EmulatedController& operator=(const EmulatedController&) = delete;

  bool IsDefaultDeviceConnected() const
  {
    return cemu_controller_default_device_connected(&m_controller);
  }
  ciface_device_qualifier_t GetDefaultDevice() const
  {
    return cemu_controller_default_device(&m_controller);
  }
  // From "source/cid/name", terminated
  void SetDefaultDevice(const char* device)
  {
    ciface_device_qualifier_t devq;
    ciface_qualifier_from_string(&devq, device, std::strlen(device));
    SetDefaultDevice(devq);
  }
  void SetDefaultDevice(const ciface_device_qualifier_t& devq)
  {
    cemu_controller_set_default_device(&m_controller, &devq);
  }

  // Rebinds every control to the current devices. Any thread may ask; one thread at a time
  // does the work, and one asking while it runs has its request done by that thread before
  // it stops, so nobody waits for anybody.
  void UpdateReferences() { cemu_controller_update_references(&m_controller, this); }

  // Reading input takes no lock: bindings are swapped whole and freed only once no reader
  // is inside. Kept so callers can mark a whole controller read as one input scope.
  [[nodiscard]] static ciface::InputReadScope ReadScope() { return {}; }

private:
  static const cemu_container_ops_t s_emulated_ops;

  cemu_controller_t m_controller;
};

inline const cemu_container_ops_t EmulatedController::s_emulated_ops = {
    [](const cemu_container_t* container) {
      return static_cast<const EmulatedController*>(container)->GetName();
    },
    [](cemu_container_t* container) { delete static_cast<EmulatedController*>(container); },
    [](cemu_container_t* container) {
      return &static_cast<EmulatedController*>(container)->m_controller;
    },
    [](cemu_container_t* container) {
      static_cast<EmulatedController*>(container)->LoadDefaults();
    },
};
}  // namespace ControllerEmu
