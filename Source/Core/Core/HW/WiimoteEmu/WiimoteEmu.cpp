// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteEmu/WiimoteEmu.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>

#include <cstdio>
#include <cstring>

#include <compat/strl.h>

#include "Common/Assert.h"
#include "Common/Common.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/Core.h"
#include "Core/HW/Wiimote.h"

#include "Core/HW/WiimoteCommon/DataReport.h"
#include "Core/HW/WiimoteCommon/WiimoteConstants.h"
#include "Core/HW/WiimoteCommon/WiimoteHid.h"
#include "Core/HW/WiimoteEmu/DesiredWiimoteState.h"
#include "Core/HW/WiimoteEmu/WiimoteEmuC.h"
#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"

#include "InputCommon/ControllerEmu/ControllerEmu.h"

namespace WiimoteEmu
{
using namespace WiimoteCommon;

static const u16 button_bitmasks[] = {
    Wiimote::BUTTON_A,     Wiimote::BUTTON_B,    Wiimote::BUTTON_ONE, Wiimote::BUTTON_TWO,
    Wiimote::BUTTON_MINUS, Wiimote::BUTTON_PLUS, Wiimote::BUTTON_HOME};

static const u16 dpad_bitmasks[] = {Wiimote::PAD_UP, Wiimote::PAD_DOWN, Wiimote::PAD_LEFT,
                                    Wiimote::PAD_RIGHT};

static const u16 dpad_sideways_bitmasks[] = {Wiimote::PAD_RIGHT, Wiimote::PAD_LEFT, Wiimote::PAD_UP,
                                             Wiimote::PAD_DOWN};

void Wiimote::Reset()
{
  SetRumble(false);

  // Wiimote starts in non-continuous CORE mode:
  m_reporting_mode = InputReportID::ReportCore;
  m_reporting_continuous = false;

  m_speaker_mute = false;

  // EEPROM

  // TODO: This feels sketchy, this needs to properly handle the case where the load and the write
  // happen under different Wii Roots and/or determinism modes.

  std::string eeprom_file =
      (std::string(common_file_user_path(D_SESSION_WIIROOT_IDX)) + "/" + GetName() + ".bin");
  if (m_eeprom_dirty)
  {
    // Write out existing EEPROM
    INFO_LOG(WIIMOTE, "Wrote EEPROM for %s", GetName());
    filestream_write_file(eeprom_file.c_str(), m_eeprom.data, EEPROM_FREE_SIZE);

    m_eeprom_dirty = false;
  }
  m_eeprom = {};

  if (common_file_exists(eeprom_file.c_str()))
  {
    // Read existing EEPROM
    rfile_read_first(eeprom_file.c_str(), m_eeprom.data, EEPROM_FREE_SIZE);
  }
  else
  {
    // Load some default data.

    // IR calibration:
    u8 ir_calibration[11] = {
        // Point 1
        IR_LOW_X & 0xFF,
        IR_LOW_Y & 0xFF,
        // Mix
        ((IR_LOW_Y & 0x300) >> 2) | ((IR_LOW_X & 0x300) >> 4) | ((IR_LOW_Y & 0x300) >> 6) |
            ((IR_HIGH_X & 0x300) >> 8),
        // Point 2
        IR_HIGH_X & 0xFF,
        IR_LOW_Y & 0xFF,
        // Point 3
        IR_HIGH_X & 0xFF,
        IR_HIGH_Y & 0xFF,
        // Mix
        ((IR_HIGH_Y & 0x300) >> 2) | ((IR_HIGH_X & 0x300) >> 4) | ((IR_HIGH_Y & 0x300) >> 6) |
            ((IR_LOW_X & 0x300) >> 8),
        // Point 4
        IR_LOW_X & 0xFF,
        IR_HIGH_Y & 0xFF,
        // Checksum
        0x00,
    };
    wm_update_calibration_checksum(ir_calibration, sizeof(ir_calibration), 1);
    memcpy(m_eeprom.ir_calibration_1, ir_calibration, sizeof(ir_calibration));
    memcpy(m_eeprom.ir_calibration_2, ir_calibration, sizeof(ir_calibration));

    // Accel calibration:
    // Last byte is a checksum.
    u8 accel_calibration[10] = {
        ACCEL_ZERO_G, ACCEL_ZERO_G, ACCEL_ZERO_G, 0, ACCEL_ONE_G, ACCEL_ONE_G, ACCEL_ONE_G, 0, 0, 0,
    };
    wm_update_calibration_checksum(accel_calibration, sizeof(accel_calibration), 1);
    memcpy(m_eeprom.accel_calibration_1, accel_calibration, sizeof(accel_calibration));
    memcpy(m_eeprom.accel_calibration_2, accel_calibration, sizeof(accel_calibration));

    // TODO: Is this needed?
    // Data of unknown purpose:
    static const u8 EEPROM_DATA_16D0[24] = {0x00, 0x00, 0x00, 0xFF, 0x11, 0xEE, 0x00, 0x00,
                                            0x33, 0xCC, 0x44, 0xBB, 0x00, 0x00, 0x66, 0x99,
                                            0x77, 0x88, 0x00, 0x00, 0x2B, 0x01, 0xE8, 0x13};
    memcpy(m_eeprom.unk_2, EEPROM_DATA_16D0, sizeof(EEPROM_DATA_16D0));

    std::string mii_file = std::string(common_file_user_path(D_SESSION_WIIROOT_IDX)) + "/mii.bin";
    if (common_file_exists(mii_file.c_str()))
    {
      // Import from the existing mii.bin file, if present
      rfile_read_first(mii_file.c_str(), m_eeprom.mii_data_1, sizeof(m_eeprom.mii_data_1));
      memcpy(m_eeprom.mii_data_2, m_eeprom.mii_data_1, sizeof(m_eeprom.mii_data_1));
    }
  }

  m_read_request = {};

  // Initialize i2c bus:
  wm_i2c_bus_reset(&m_i2c_bus);
  wm_i2c_bus_add_slave(&m_i2c_bus, &m_speaker_logic);
  wm_i2c_bus_add_slave(&m_i2c_bus, &m_camera_logic);

  // Reset extension connections to NONE:
  m_is_motion_plus_attached = false;
  m_active_extension = WM_EXTENSION_NONE;
  wm_extension_port_attach(&m_extension_port, GetNoneExtension());
  wm_extension_port_attach(&m_motion_plus.extension_port, GetNoneExtension());

  {
    // Switch to desired M+ status and extension (if any).
    // M+ and EXT are reset on attachment.
    HandleExtensionSwap(static_cast<wm_extension_number_t>(m_attachments->GetSelectedAttachment()),
                        m_motion_plus_setting.GetValue());
  }

  // Reset sub-devices.
  m_speaker_logic.Reset();
  m_camera_logic.Reset();

  m_status = {};

  // A real wii remote does not normally send a status report on connection.
  // But if an extension is already attached it does send one.
  // Clearing this initially will simulate that on the first update cycle.
  m_status.extension = 0;

  // Dynamics:
  m_swing_state = {};
  m_tilt_state = {};
  m_point_state = {};
  m_shake_state = {};

  wm_imu_cursor_state_init(&m_imu_cursor_state);
}

// Each remote's controls from its PrepareInput to its Update, which come right after each other
static DesiredWiimoteState s_desired_states[MAX_BBMOTES];

// What the emulated Bluetooth has it as (HidSource.h)
static Wiimote* FromSource(hid_source_t* source)
{
  return &static_cast<Wiimote&>(*source);
}

static const hid_source_ops_t HID_SOURCE_OPS = {
    [](hid_source_t* source, uint8_t index) { FromSource(source)->SetWiimoteDeviceIndex(index); },
    [](hid_source_t* source) { FromSource(source)->EventLinked(); },
    [](hid_source_t* source) { FromSource(source)->EventUnlinked(); },
    [](hid_source_t* source, bool is_sensor_bar_on) {
      FromSource(source)->PrepareInput(is_sensor_bar_on);
    },
    [](hid_source_t* source) { FromSource(source)->Update(); },
    [](hid_source_t* source, const uint8_t* data, uint32_t size) {
      FromSource(source)->InterruptDataOutput(data, size);
    },
    [](hid_source_t* source) -> bool {
      return (FromSource(source)->GetCurrentlyPressedButtons().hex & ButtonData::BUTTON_MASK) != 0;
    },
};

Wiimote::Wiimote(const unsigned int index)
    : hid_source_t{&HID_SOURCE_OPS, nullptr}, m_index(index), m_bt_device_index(index)
{
  wm_motion_plus_init(&m_motion_plus);
  wm_i2c_bus_init(&m_i2c_bus);
  wm_extension_port_init(&m_extension_port, &m_i2c_bus);

  if (m_index == WIIMOTE_BALANCE_BOARD)
    strlcpy(m_name, "BalanceBoard", sizeof(m_name));
  else
    snprintf(m_name, sizeof(m_name), "Wiimote%u", 1u + m_index);
  m_speaker_logic.SetWiimoteIndex(m_index);

  using Translatability = ControllerEmu::Translatability;

  // Buttons
  AddGroup(m_buttons = new ControllerEmu::Buttons(BUTTONS_GROUP));
  for (auto& named_button : {A_BUTTON, B_BUTTON, ONE_BUTTON, TWO_BUTTON, MINUS_BUTTON, PLUS_BUTTON})
  {
    m_buttons->AddInput(Translatability::DoNotTranslate, named_button);
  }
  m_buttons->AddInput(Translatability::DoNotTranslate, HOME_BUTTON, "HOME");

  // D-Pad
  AddGroup(m_dpad = new ControllerEmu::Buttons(DPAD_GROUP));
  for (const char* named_direction : named_directions)
  {
    m_dpad->AddInput(Translatability::Translate, named_direction);
  }

  // i18n: "Point" refers to the action of pointing a Wii Remote.
  AddGroup(m_ir = new ControllerEmu::Cursor(IR_GROUP, _trans("Point")));
  AddGroup(m_shake = new ControllerEmu::Shake(_trans("Shake")));
  AddGroup(m_tilt = new ControllerEmu::Tilt(_trans("Tilt")));
  AddGroup(m_swing = new ControllerEmu::Force(_trans("Swing")));

  AddGroup(m_imu_ir = new ControllerEmu::IMUCursor("IMUIR", _trans("Point")));
  const common_dvec2_t fov_default = common_dvec2_scale(
      common_dvec2_div(common_dvec2_make(CameraLogic::CAMERA_FOV_X, CameraLogic::CAMERA_FOV_Y),
                       COMMON_TAU),
      360);
  m_imu_ir->AddSetting(&m_fov_x_setting,
                       // i18n: FOV stands for "Field of view".
                       {_trans("Horizontal FOV"),
                        // i18n: The symbol/abbreviation for degrees (unit of angular measure).
                        _trans("°"),
                        // i18n: Refers to emulated wii remote camera properties.
                        _trans("Camera field of view (affects sensitivity of pointing).")},
                       fov_default.x, 0.01, 180);
  m_imu_ir->AddSetting(&m_fov_y_setting,
                       // i18n: FOV stands for "Field of view".
                       {_trans("Vertical FOV"),
                        // i18n: The symbol/abbreviation for degrees (unit of angular measure).
                        _trans("°"),
                        // i18n: Refers to emulated wii remote camera properties.
                        _trans("Camera field of view (affects sensitivity of pointing).")},
                       fov_default.y, 0.01, 180);

  AddGroup(m_ir_passthrough = new ControllerEmu::IRPassthrough(IR_PASSTHROUGH_GROUP,
                                                               _trans("Point (Passthrough)")));
  AddGroup(m_imu_accelerometer =
               new ControllerEmu::IMUAccelerometer(ACCELEROMETER_GROUP, _trans("Accelerometer")));
  AddGroup(m_imu_gyroscope = new ControllerEmu::IMUGyroscope(GYROSCOPE_GROUP, _trans("Gyroscope")));

  // Hotkeys
  AddGroup(m_hotkeys = new ControllerEmu::ModifySettingsButton(_trans("Hotkeys")));
  // hotkeys to temporarily modify the Wii Remote orientation (sideways, upright)
  // this setting modifier is toggled
  m_hotkeys->AddInput(_trans("Sideways Toggle"), true);
  m_hotkeys->AddInput(_trans("Upright Toggle"), true);
  // this setting modifier is not toggled
  m_hotkeys->AddInput(_trans("Sideways Hold"), false);
  m_hotkeys->AddInput(_trans("Upright Hold"), false);

  // Extension
  AddGroup(m_attachments = new ControllerEmu::Attachments(_trans("Extension")));
  m_attachments->AddAttachment(&wm_extension_none_new()->container);
  m_attachments->AddAttachment(&wm_nunchuk_new()->container);
  m_attachments->AddAttachment(&wm_classic_new()->container);
  m_attachments->AddAttachment(&wm_guitar_new()->container);
  m_attachments->AddAttachment(&wm_drums_new()->container);
  m_attachments->AddAttachment(&wm_turntable_new()->container);
  m_attachments->AddAttachment(&wm_udraw_tablet_new()->container);
  m_attachments->AddAttachment(&wm_drawsome_tablet_new()->container);
  m_attachments->AddAttachment(&wm_tatacon_new()->container);
  m_attachments->AddAttachment(&wm_shinkansen_new()->container);

  m_attachments->AddSetting(&m_motion_plus_setting, {_trans("Attach MotionPlus")}, true);

  // Rumble
  AddGroup(m_rumble = new ControllerEmu::ControlGroup(_trans("Rumble")));
  m_rumble->AddOutput(Translatability::Translate, _trans("Motor"));

  // Options
  AddGroup(m_options = new ControllerEmu::ControlGroup(_trans("Options")));

  m_options->AddSetting(&m_speaker_logic.m_speaker_pan_setting,
                        {_trans("Speaker Pan"),
                         // i18n: The percent symbol.
                         _trans("%")},
                        0, -100, 100);

  m_options->AddSetting(&m_battery_setting,
                        {_trans("Battery"),
                         // i18n: The percent symbol.
                         _trans("%")},
                        95, 0, 100);

  // Note: "Upright" and "Sideways" options can be enabled at the same time which produces an
  // orientation where the wiimote points towards the left with the buttons towards you.
  m_options->AddSetting(&m_upright_setting,
                        {UPRIGHT_OPTION, nullptr, nullptr, _trans("Upright Wii Remote")}, false);

  m_options->AddSetting(&m_sideways_setting,
                        {SIDEWAYS_OPTION, nullptr, nullptr, _trans("Sideways Wii Remote")}, false);

  Reset();

  m_config_changed_callback_id = common_config_add_callback(
      [](void* user) { static_cast<Wiimote*>(user)->RefreshConfig(); }, this);
  RefreshConfig();
}

Wiimote::~Wiimote()
{
  common_config_remove_callback(m_config_changed_callback_id);
  wm_motion_plus_deinit(&m_motion_plus);
}

const char* Wiimote::GetName() const
{
  return m_name;
}

ControllerEmu::ControlGroup* Wiimote::GetWiimoteGroup(WiimoteGroup group) const
{
  switch (group)
  {
  case WiimoteGroup::Buttons:
    return m_buttons;
  case WiimoteGroup::DPad:
    return m_dpad;
  case WiimoteGroup::Shake:
    return m_shake;
  case WiimoteGroup::Point:
    return m_ir;
  case WiimoteGroup::Tilt:
    return m_tilt;
  case WiimoteGroup::Swing:
    return m_swing;
  case WiimoteGroup::Rumble:
    return m_rumble;
  case WiimoteGroup::Attachments:
    return m_attachments;
  case WiimoteGroup::Options:
    return m_options;
  case WiimoteGroup::Hotkeys:
    return m_hotkeys;
  case WiimoteGroup::IMUAccelerometer:
    return m_imu_accelerometer;
  case WiimoteGroup::IMUGyroscope:
    return m_imu_gyroscope;
  case WiimoteGroup::IMUPoint:
    return m_imu_ir;
  case WiimoteGroup::IRPassthrough:
    return m_ir_passthrough;
  default:
    ASSERT(false);
    return nullptr;
  }
}

cemu_group_t* Wiimote::GetNunchukGroup(wm_nunchuk_group group) const
{
  return wm_nunchuk_get_group(
      wm_extension_from_container(m_attachments->GetAttachment(WM_EXTENSION_NUNCHUK)), group);
}

cemu_group_t* Wiimote::GetClassicGroup(wm_classic_group group) const
{
  return wm_classic_get_group(
      wm_extension_from_container(m_attachments->GetAttachment(WM_EXTENSION_CLASSIC)), group);
}

bool Wiimote::ProcessExtensionPortEvent()
{
  // WiiBrew: Following a connection or disconnection event on the Extension Port,
  // data reporting is disabled and the Data Reporting Mode must be reset before new data can
  // arrive.
  if (wm_extension_port_is_device_connected(&m_extension_port) == m_status.extension)
    return false;

  // FYI: This happens even during a read request which continues after the status report is sent.
  m_reporting_mode = InputReportID::ReportDisabled;

  DEBUG_LOG(WIIMOTE, "Sending status report due to extension status change.");

  HandleRequestStatus(OutputReportRequestStatus{});

  return true;
}

void Wiimote::UpdateButtonsStatus(const DesiredWiimoteState& target_state)
{
  m_status.buttons.hex = target_state.buttons.hex & ButtonData::BUTTON_MASK;
}

static void GetPassthroughCameraPoints(ControllerEmu::IRPassthrough* ir_passthrough,
                                       CameraPoint* camera_points)
{
  for (size_t i = 0; i < CameraLogic::NUM_POINTS; ++i)
  {
    camera_points[i] = CameraPoint();
    const ControlState size = ir_passthrough->GetObjectSize(i);
    if (size <= 0.0f)
      continue;

    const ControlState x = ir_passthrough->GetObjectPositionX(i);
    const ControlState y = ir_passthrough->GetObjectPositionY(i);

    camera_points[i].position.x =
        std::clamp(std::lround(x * ControlState(CameraLogic::CAMERA_RES_X - 1)), long(0),
                   long(CameraLogic::CAMERA_RES_X - 1));
    camera_points[i].position.y =
        std::clamp(std::lround(y * ControlState(CameraLogic::CAMERA_RES_Y - 1)), long(0),
                   long(CameraLogic::CAMERA_RES_Y - 1));
    camera_points[i].size =
        std::clamp(std::lround(size * ControlState(CameraLogic::MAX_POINT_SIZE)), long(0),
                   long(CameraLogic::MAX_POINT_SIZE));
  }
}

void Wiimote::BuildDesiredWiimoteState(DesiredWiimoteState* target_state, bool is_sensor_bar_on)
{
  // Hotkey / settings modifier
  // Data is later accessed in IsSideways and IsUpright
  m_hotkeys->UpdateState();

  // Update our motion simulations.
  StepDynamics();

  // Fetch pressed buttons from user input.
  target_state->buttons.hex = 0;
  m_buttons->GetState(&target_state->buttons.hex, button_bitmasks);
  m_dpad->GetState(&target_state->buttons.hex,
                   IsSideways() ? dpad_sideways_bitmasks : dpad_bitmasks);

  // Calculate accelerometer state.
  // Calibration values are 8-bit but we want 10-bit precision, so << 2.
  target_state->acceleration = WiimoteCommon::AccelData(
      wm_convert_accel_data(GetTotalAcceleration(), ACCEL_ZERO_G << 2, ACCEL_ONE_G << 2));

  // Calculate IR camera state.
  if (m_ir_passthrough->IsEnabled() && m_ir_passthrough->AreInputsBound())
  {
    GetPassthroughCameraPoints(m_ir_passthrough, target_state->camera_points);
  }
  else if (is_sensor_bar_on)
  {
    CameraLogic::GetCameraPoints(
        GetTotalTransformation(),
        common_vec2_scale(common_vec2_div(common_vec2_make(float(m_fov_x_setting.GetValue()),
                                                           float(m_fov_y_setting.GetValue())),
                                          360),
                          float(COMMON_TAU)),
        target_state->camera_points);
  }
  else
  {
    // If the sensor bar is off the camera will see no LEDs and return 0xFFs.
    for (CameraPoint& point : target_state->camera_points)
      point = CameraPoint();
  }

  // Calculate MotionPlus state.
  target_state->has_motion_plus = m_motion_plus_setting.GetValue();
  if (target_state->has_motion_plus)
    target_state->motion_plus = wm_motion_plus_gyroscope_data(GetTotalAngularVelocity());

  // Build Extension state.
  // This also allows the extension to perform any regular duties it may need.
  // (e.g. Nunchuk motion simulation step)
  wm_extension_build_desired_state(
      wm_extension_from_container(
          m_attachments->GetAttachment(m_attachments->GetSelectedAttachment())),
      &target_state->extension);
}

void Wiimote::SetWiimoteDeviceIndex(u8 index)
{
  m_bt_device_index = index;
}

// This is called every WIIMOTE_UPDATE_FREQ (200hz)
void Wiimote::PrepareInput(bool is_sensor_bar_on)
{
  DesiredWiimoteState* const target_state = &s_desired_states[m_index];
  const auto input_scope = ReadScope();
  *target_state = DesiredWiimoteState();
  BuildDesiredWiimoteState(target_state, is_sensor_bar_on);
}

void Wiimote::SendInputReport(const u8* data, u32 size)
{
  wiimote_device_report(target, HID_HEADER(HID_TYPE_DATA, HID_PARAM_INPUT), data, size);
}

void Wiimote::Update()
{
  const DesiredWiimoteState& target_state = s_desired_states[m_index];

  // Update buttons in the status struct which is sent in 99% of input reports.
  UpdateButtonsStatus(target_state);

  // If a new extension is requested in the GUI the change will happen here.
  HandleExtensionSwap(target_state.extension.type, target_state.has_motion_plus);

  // Prepare input data of the extension for reading.
  wm_extension_update(GetActiveExtension(), &target_state.extension);

  if (m_is_motion_plus_attached)
  {
    // M+ has some internal state that must processed.
    wm_extension_update(&m_motion_plus.base, &target_state.extension);
  }

  // Returns true if a report was sent.
  if (ProcessExtensionPortEvent())
  {
    // Extension port event occurred.
    // Don't send any other reports.
    return;
  }

  if (ProcessReadDataRequest())
  {
    // Read requests suppress normal input reports
    // Don't send any other reports
    return;
  }

  SendDataReport(target_state);
}

void Wiimote::SendDataReport(const DesiredWiimoteState& target_state)
{
  if (InputReportID::ReportDisabled == m_reporting_mode)
  {
    // The wiimote is in this disabled after an extension change.
    // Input reports are not sent, even on button change.
    return;
  }

  if (InputReportID::ReportCore == m_reporting_mode && !m_reporting_continuous)
  {
    // TODO: we only need to send a report if the data changed when m_reporting_continuous is
    // disabled. It's probably only sensible to check this with REPORT_CORE
  }

  DataReportBuilder rpt_builder(m_reporting_mode);

  // Core buttons:
  if (rpt_builder.HasCore())
  {
    rpt_builder.SetCoreData(m_status.buttons);
  }

  // Acceleration:
  if (rpt_builder.HasAccel())
  {
    rpt_builder.SetAccelData(target_state.acceleration);
  }

  // IR Camera:
  if (rpt_builder.HasIR())
  {
    // Note: Camera logic currently contains no changing state so we can just update it here.
    // If that changes this should be moved to Wiimote::Update();
    m_camera_logic.Update(target_state.camera_points);

    // The real wiimote reads camera data from the i2c bus starting at offset 0x37:
    const u8 camera_data_offset =
        CameraLogic::REPORT_DATA_OFFSET + rpt_builder.GetIRDataFormatOffset();

    u8* ir_data = rpt_builder.GetIRDataPtr();
    const u8 ir_size = rpt_builder.GetIRDataSize();

    if (ir_size !=
        wm_i2c_bus_read(&m_i2c_bus, CameraLogic::I2C_ADDR, camera_data_offset, ir_size, ir_data))
    {
      // This happens when IR reporting is enabled but the camera hardware is disabled.
      // It commonly occurs when changing IR sensitivity.
      memset(ir_data, 0xff, ir_size);
    }
  }

  // Extension port:
  if (rpt_builder.HasExt())
  {
    // Prepare extension input first as motion-plus may read from it.
    // This currently happens in Wiimote::Update();
    // TODO: Separate extension input data preparation from Update.
    // GetActiveExtension()->PrepareInput();

    if (m_is_motion_plus_attached)
    {
      // TODO: Make input preparation triggered by bus read.
      const wm_motion_plus_data_t gyroscope_data =
          target_state.has_motion_plus ? target_state.motion_plus :
                                         wm_motion_plus_default_gyroscope_data();
      wm_motion_plus_prepare_input(&m_motion_plus, &gyroscope_data);
    }

    u8* ext_data = rpt_builder.GetExtDataPtr();
    const u8 ext_size = rpt_builder.GetExtDataSize();

    if (ext_size != wm_i2c_bus_read(&m_i2c_bus, WM_EXTENSION_REPORT_I2C_SLAVE,
                                    WM_EXTENSION_REPORT_I2C_ADDR, ext_size, ext_data))
    {
      // Real wiimote seems to fill with 0xff on failed bus read
      memset(ext_data, 0xff, ext_size);
    }
  }

  // Send the report:
  SendInputReport(rpt_builder.GetDataPtr(), rpt_builder.GetDataSize());

  // The interleaved reporting modes toggle back and forth:
  if (InputReportID::ReportInterleave1 == m_reporting_mode)
    m_reporting_mode = InputReportID::ReportInterleave2;
  else if (InputReportID::ReportInterleave2 == m_reporting_mode)
    m_reporting_mode = InputReportID::ReportInterleave1;
}

ButtonData Wiimote::GetCurrentlyPressedButtons()
{
  const auto input_scope = ReadScope();

  ButtonData buttons{};
  m_buttons->GetState(&buttons.hex, button_bitmasks);
  m_dpad->GetState(&buttons.hex, IsSideways() ? dpad_sideways_bitmasks : dpad_bitmasks);

  return buttons;
}

void Wiimote::LoadDefaults()
{
  EmulatedController::LoadDefaults();

#ifdef ANDROID
  // Rumble
  m_rumble->SetControlExpression(0, "`Android/0/Device Sensors:Motor 0`");

  // Motion Source
  m_imu_accelerometer->SetControlExpression(0, "`Android/0/Device Sensors:Accel Up`");
  m_imu_accelerometer->SetControlExpression(1, "`Android/0/Device Sensors:Accel Down`");
  m_imu_accelerometer->SetControlExpression(2, "`Android/0/Device Sensors:Accel Left`");
  m_imu_accelerometer->SetControlExpression(3, "`Android/0/Device Sensors:Accel Right`");
  m_imu_accelerometer->SetControlExpression(4, "`Android/0/Device Sensors:Accel Forward`");
  m_imu_accelerometer->SetControlExpression(5, "`Android/0/Device Sensors:Accel Backward`");
  m_imu_gyroscope->SetControlExpression(0, "`Android/0/Device Sensors:Gyro Pitch Up`");
  m_imu_gyroscope->SetControlExpression(1, "`Android/0/Device Sensors:Gyro Pitch Down`");
  m_imu_gyroscope->SetControlExpression(2, "`Android/0/Device Sensors:Gyro Roll Left`");
  m_imu_gyroscope->SetControlExpression(3, "`Android/0/Device Sensors:Gyro Roll Right`");
  m_imu_gyroscope->SetControlExpression(4, "`Android/0/Device Sensors:Gyro Yaw Left`");
  m_imu_gyroscope->SetControlExpression(5, "`Android/0/Device Sensors:Gyro Yaw Right`");
#else
// Buttons
#if defined HAVE_X11 && HAVE_X11
  // A
  m_buttons->SetControlExpression(0, "`Click 1`");
  // B
  m_buttons->SetControlExpression(1, "`Click 3`");
#elif defined(__APPLE__)
  // A
  m_buttons->SetControlExpression(0, "`Left Click`");
  // B
  m_buttons->SetControlExpression(1, "`Right Click`");
#else
  // A
  m_buttons->SetControlExpression(0, "`Click 0`");
  // B
  m_buttons->SetControlExpression(1, "`Click 1`");
#endif
  // 1 2 - +
  m_buttons->SetControlExpression(2, "`1`");
  m_buttons->SetControlExpression(3, "`2`");
  m_buttons->SetControlExpression(4, "Q");
  m_buttons->SetControlExpression(5, "E");

#ifdef _WIN32
  m_buttons->SetControlExpression(6, "RETURN");  // Home
#else
  // Home
  m_buttons->SetControlExpression(6, "Return");
#endif

  // Shake
  for (int i = 0; i < 3; ++i)
#ifdef __APPLE__
    m_shake->SetControlExpression(i, "`Middle Click`");
#else
    m_shake->SetControlExpression(i, "`Click 2`");
#endif

  // Pointing (IR)
  m_ir->SetControlExpression(0, "`Cursor Y-`");
  m_ir->SetControlExpression(1, "`Cursor Y+`");
  m_ir->SetControlExpression(2, "`Cursor X-`");
  m_ir->SetControlExpression(3, "`Cursor X+`");

// DPad
#ifdef _WIN32
  m_dpad->SetControlExpression(0, "UP");     // Up
  m_dpad->SetControlExpression(1, "DOWN");   // Down
  m_dpad->SetControlExpression(2, "LEFT");   // Left
  m_dpad->SetControlExpression(3, "RIGHT");  // Right
#elif __APPLE__
  m_dpad->SetControlExpression(0, "`Up Arrow`");     // Up
  m_dpad->SetControlExpression(1, "`Down Arrow`");   // Down
  m_dpad->SetControlExpression(2, "`Left Arrow`");   // Left
  m_dpad->SetControlExpression(3, "`Right Arrow`");  // Right
#else
  m_dpad->SetControlExpression(0, "Up");     // Up
  m_dpad->SetControlExpression(1, "Down");   // Down
  m_dpad->SetControlExpression(2, "Left");   // Left
  m_dpad->SetControlExpression(3, "Right");  // Right
#endif

  // Motion Source
  m_imu_accelerometer->SetControlExpression(0, "`Accel Up`");
  m_imu_accelerometer->SetControlExpression(1, "`Accel Down`");
  m_imu_accelerometer->SetControlExpression(2, "`Accel Left`");
  m_imu_accelerometer->SetControlExpression(3, "`Accel Right`");
  m_imu_accelerometer->SetControlExpression(4, "`Accel Forward`");
  m_imu_accelerometer->SetControlExpression(5, "`Accel Backward`");
  m_imu_gyroscope->SetControlExpression(0, "`Gyro Pitch Up`");
  m_imu_gyroscope->SetControlExpression(1, "`Gyro Pitch Down`");
  m_imu_gyroscope->SetControlExpression(2, "`Gyro Roll Left`");
  m_imu_gyroscope->SetControlExpression(3, "`Gyro Roll Right`");
  m_imu_gyroscope->SetControlExpression(4, "`Gyro Yaw Left`");
  m_imu_gyroscope->SetControlExpression(5, "`Gyro Yaw Right`");
  for (int i = 0; i < 4; ++i)
  {
    char expression[24];
    snprintf(expression, sizeof(expression), "`IR Object %d X`", i + 1);
    m_ir_passthrough->SetControlExpression(i * 3 + 0, expression);
    snprintf(expression, sizeof(expression), "`IR Object %d Y`", i + 1);
    m_ir_passthrough->SetControlExpression(i * 3 + 1, expression);
    snprintf(expression, sizeof(expression), "`IR Object %d Size`", i + 1);
    m_ir_passthrough->SetControlExpression(i * 3 + 2, expression);
  }
#endif

  // Enable Nunchuk:
  constexpr wm_extension_number_t DEFAULT_EXT = WM_EXTENSION_NUNCHUK;
  m_attachments->SetSelectedAttachment(DEFAULT_EXT);
  wm_nunchuk_load_defaults(wm_extension_from_container(m_attachments->GetAttachment(DEFAULT_EXT)));
}

wm_extension_t* Wiimote::GetNoneExtension() const
{
  return wm_extension_from_container(m_attachments->GetAttachment(WM_EXTENSION_NONE));
}

wm_extension_t* Wiimote::GetActiveExtension() const
{
  return wm_extension_from_container(m_attachments->GetAttachment(m_active_extension));
}

bool Wiimote::IsSideways() const
{
  const bool sideways_modifier_toggle = m_hotkeys->IsSettingActive(0);
  const bool sideways_modifier_switch = m_hotkeys->IsSettingActive(2);
  return m_sideways_setting.GetValue() ^ sideways_modifier_toggle ^ sideways_modifier_switch;
}

bool Wiimote::IsUpright() const
{
  const bool upright_modifier_toggle = m_hotkeys->IsSettingActive(1);
  const bool upright_modifier_switch = m_hotkeys->IsSettingActive(3);
  return m_upright_setting.GetValue() ^ upright_modifier_toggle ^ upright_modifier_switch;
}

void Wiimote::SetRumble(bool on)
{
  const auto input_scope = ReadScope();
  control_ref_state(&m_rumble->controls[0]->ref, on);
}

void Wiimote::RefreshConfig()
{
  m_speaker_logic.SetSpeakerEnabled(config_get_bool(&MAIN_WIIMOTE_ENABLE_SPEAKER));
}

void Wiimote::StepDynamics()
{
  // When the sensor bar position is on bottom, the cursor's vertical offset goes the other way.
  const bool sensor_bar_on_top = config_get_uint(&SYSCONF_SENSOR_BAR_POSITION) != 0;

  wm_emulate_swing(&m_swing_state, m_swing, 1.f / WIIMOTE_UPDATE_FREQ);
  wm_emulate_tilt(&m_tilt_state, m_tilt, 1.f / WIIMOTE_UPDATE_FREQ);
  wm_emulate_point(&m_point_state, m_ir, 1.f / WIIMOTE_UPDATE_FREQ, sensor_bar_on_top);
  wm_emulate_shake(&m_shake_state, m_shake, 1.f / WIIMOTE_UPDATE_FREQ);
  wm_emulate_imu_cursor(&m_imu_cursor_state, m_imu_ir, m_imu_accelerometer, m_imu_gyroscope,
                        1.f / WIIMOTE_UPDATE_FREQ);
}

common_vec3_t Wiimote::GetAcceleration(common_vec3_t extra_acceleration) const
{
  const common_quat_t orientation = GetOrientation();
  const common_mat44_t transformation = GetTransformation();
  const common_vec3_t swing =
      common_vec3_add(m_swing_state.acceleration, extra_acceleration);
  const common_vec3_t transformed = common_mat44_transform(&transformation, &swing, 0);
  const common_vec3_t accel = common_quat_rotate_vec3(&orientation, &transformed);

  // Our shake effects have never been affected by orientation. Should they be?
  return common_vec3_add(accel, m_shake_state.acceleration);
}

common_vec3_t Wiimote::GetAngularVelocity(common_vec3_t extra_angular_velocity) const
{
  const common_quat_t orientation = GetOrientation();
  const common_vec3_t total = common_vec3_add(
      common_vec3_add(
          common_vec3_add(m_tilt_state.angular_velocity, m_swing_state.angular_velocity),
          m_point_state.angular_velocity),
      extra_angular_velocity);
  return common_quat_rotate_vec3(&orientation, &total);
}

common_mat44_t Wiimote::GetTransformation(const common_mat33_t& extra_rotation) const
{
  // Includes positional and rotational effects of:
  // Point, Swing, Tilt, Shake

  // TODO: Think about and clean up matrix order + make nunchuk match.
  const common_vec3_t shake_offset = common_vec3_neg(m_shake_state.position);
  const common_vec3_t swing_offset =
      common_vec3_sub(common_vec3_neg(m_swing_state.position), m_point_state.position);
  const common_mat33_t tilt = wm_rotational_matrix(common_vec3_neg(m_tilt_state.angle));
  const common_mat33_t point = wm_rotational_matrix(common_vec3_neg(m_point_state.angle));
  const common_mat33_t swing = wm_rotational_matrix(common_vec3_neg(m_swing_state.angle));
  const common_mat44_t swing_translation = common_mat44_translate(&swing_offset);
  common_mat33_t rotation;
  common_mat44_t rotation44;
  common_mat44_t result = common_mat44_translate(&shake_offset);

  common_mat33_mul(&extra_rotation, &tilt, &rotation);
  common_mat33_mul(&rotation, &point, &rotation);
  common_mat33_mul(&rotation, &swing, &rotation);
  rotation44 = common_mat44_from_mat33(&rotation);
  common_mat44_mul(&result, &rotation44, &result);
  common_mat44_mul(&result, &swing_translation, &result);
  return result;
}

common_quat_t Wiimote::GetOrientation() const
{
  const common_quat_t sideways = common_quat_rotate_z(float(COMMON_TAU / -4 * IsSideways()));
  const common_quat_t upright = common_quat_rotate_x(float(COMMON_TAU / 4 * IsUpright()));
  return common_quat_mul(&sideways, &upright);
}

common_vec3_t Wiimote::GetTotalAcceleration() const
{
  common_vec3_t accel = common_vec3_make(0, 0, float(WM_GRAVITY_ACCELERATION));
  m_imu_accelerometer->GetState(&accel);

  return GetAcceleration(accel);
}

common_vec3_t Wiimote::GetTotalAngularVelocity() const
{
  common_vec3_t ang_vel = {};
  m_imu_gyroscope->GetState(&ang_vel);

  return GetAngularVelocity(ang_vel);
}

common_mat44_t Wiimote::GetTotalTransformation() const
{
  const common_quat_t recentered = common_quat_rotate_x(m_imu_cursor_state.recentered_pitch);
  const common_quat_t rotation = common_quat_mul(&m_imu_cursor_state.rotation, &recentered);
  return GetTransformation(common_mat33_from_quat(&rotation));
}

}  // namespace WiimoteEmu

static WiimoteEmu::Wiimote* wiimote_emu(cemu_container_t* remote)
{
  return static_cast<WiimoteEmu::Wiimote*>(remote);
}

cemu_container_t* wiimote_emu_new(unsigned index)
{
  return new WiimoteEmu::Wiimote(index);
}

void wiimote_emu_reset(cemu_container_t* remote)
{
  wiimote_emu(remote)->Reset();
}

void wiimote_emu_do_state(cemu_container_t* remote, pointer_wrap_t* p)
{
  wiimote_emu(remote)->DoState(p);
}

hid_source_t* wiimote_emu_hid_source(cemu_container_t* remote)
{
  return wiimote_emu(remote);
}
