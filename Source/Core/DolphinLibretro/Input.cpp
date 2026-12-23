#include <cassert>
#include <cstring>
#include <libretro.h>
#include <retro_atomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "Common/Common.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/Log.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_DeviceMic.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/Host.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/System.h"
#include "Core/WiiUtils.h"
#include "DolphinLibretro/Common/Globals.h"
#include "DolphinLibretro/Common/Options.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/InputC.h"
#include "DolphinLibretro/VR.h"
#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/ControlReference/ExpressionParser.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/GCAdapter.h"
#include "InputCommon/GCPadStatus.h"
#include "InputCommon/InputConfig.h"
#include "InputCommon/InputProfile.h"


void retro_set_controller_port_device_gc(unsigned port, unsigned device);
static void retro_set_controller_port_device_gba(unsigned port);
void retro_set_controller_port_device_wii(unsigned port, unsigned device);

namespace Libretro
{
namespace Input
{
// The C half's state under the names this file has always used
static constexpr retro_input_poll_t& poll_cb = libretro_input_poll_cb;
static constexpr retro_input_state_t& input_cb = libretro_input_state_cb;
static constexpr retro_rumble_interface& rumble = libretro_input_rumble;
static constexpr retro_sensor_interface& sensor_interface = libretro_input_sensor_interface;
static constexpr unsigned (&input_types)[LIBRETRO_INPUT_PORTS] = libretro_input_types;
static constexpr unsigned (&frontend_types)[LIBRETRO_INPUT_PORTS] = libretro_input_frontend_types;
// The controllers exist from Init to Shutdown; a port set outside that is applied at InitStage2
static bool s_ports_ready = false;
static bool s_port_pending[8];
static bool g_init_wiimotes = false;
static bool s_sensor_init_pending = false;
static constexpr bool (&sensor_enabled)[LIBRETRO_INPUT_PORTS][LIBRETRO_INPUT_SENSOR_COUNT] =
    libretro_input_sensor_enabled;
static bool s_sensor_registered[NUM_CONTROLLERS_FOR_SENSORS] = {};
static constexpr int& port_max = libretro_input_port_max;
static constexpr bool& s_vr_motion = libretro_input_vr_motion;

/* A device's name as a mapping expression refers to it: "Libretro/<port>/<device>". */
enum
{
  DEVICE_NAME_SIZE = 64,
  EXPRESSION_SIZE = 512
};

static void QualifiedName(char* out, unsigned port, const char* device_name)
{
  snprintf(out, DEVICE_NAME_SIZE, "%s/%u/%s", LIBRETRO_INPUT_SOURCE, port, device_name);
}

/* Sets control index of group to the expression fmt formats. */
static void Bind(cemu_group_t* group, int index, const char* fmt, ...)
    DOLPHIN_PRINTF_ATTR(3, 4);
static void Bind(cemu_group_t* group, int index, const char* fmt, ...)
{
  char expression[EXPRESSION_SIZE];
  va_list args;
  va_start(args, fmt);
  vsnprintf(expression, sizeof(expression), fmt, args);
  va_end(args);
  cemu_group_set_control_expression(group, index, expression);
}

/* The controller's default device, from "source/cid/name" */
static void SetDefaultDevice(cemu_controller_t* controller, const char* device)
{
  ciface_device_qualifier_t devq;
  ciface_qualifier_from_string(&devq, device, strlen(device));
  cemu_controller_set_default_device(controller, &devq);
}

static void AddDevicesForPort(unsigned port)
{
  libretro_input_add_port_devices(port);
}

void Init()
{
  if (!environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble))
  {
    WARN_LOG(BOOT, "RetroArch does not support RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE.");
  }

  if (!environ_cb(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &sensor_interface))
  {
    WARN_LOG(BOOT, "RetroArch does not support RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE.");
  }

  retro_microphone_interface mic_iface{RETRO_MICROPHONE_INTERFACE_VERSION};

  if (environ_cb(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE, &mic_iface) &&
      mic_iface.interface_version == RETRO_MICROPHONE_INTERFACE_VERSION)
  {
    Libretro::Input::g_microphone_interface = mic_iface;
    Libretro::Input::g_has_microphone_support = true;

    bool gcMicEnable = Libretro::Options::GetCached<bool>(
      Libretro::Options::sysconf_gc::ENABLE_GAMECUBE_MIC);

    if (!Core::System::GetInstance().IsWii() && gcMicEnable)
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &Config::MAIN_SLOT_B,
                     static_cast<int>(ExpansionInterface::EXIDeviceType::Microphone));
  }
  else
  {
    WARN_LOG(BOOT, "Microphone interface NOT available");
  }

  ciface_initialize();
  libretro_input_add_keyboard_device();

  gc_adapter_init();
  pad_initialize();
  pad_initialize_gba();
  keyboard_initialize();

  port_max = (Core::System::GetInstance().IsWii() &&
    Libretro::Options::GetCached<int>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII)) ? 8 : 4;
  for (int i = 0; i < port_max; i++)
    Libretro::Input::AddDevicesForPort(i);

  g_init_wiimotes = true;
  s_sensor_init_pending = true;

  Wiimote::Initialize(Wiimote::InitializeMode::DO_NOT_WAIT_FOR_WIIMOTES);
}

void InitStage2()
{
  static const struct retro_controller_description gcpad_desc[] = {
      {"GameCube Controller", RETRO_DEVICE_JOYPAD},
  };

  if (Core::System::GetInstance().IsWii() &&
      !config_get_bool(&Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    // Wii devices listed in ports 1-4, GC controllers in ports 5-8
    if (Libretro::Options::GetCached<int>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII))
    {
      static struct retro_controller_description wiimote_desc[] = {
          {"WiiMote (upright)", RETRO_DEVICE_WIIMOTE},
          {"WiiMote (sideways)", RETRO_DEVICE_WIIMOTE_SW},
          {"WiiMote + Nunchuk", RETRO_DEVICE_WIIMOTE_NC},
          {"WiiMote + Classic Controller", RETRO_DEVICE_WIIMOTE_CC},
          {"WiiMote + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_CC_PRO},
          {"WiiMote + MotionPlus", RETRO_DEVICE_WIIMOTE_MP},
          {"WiiMote + MotionPlus (sideways)", RETRO_DEVICE_WIIMOTE_MP_SW},
          {"WiiMote + MotionPlus + Nunchuk", RETRO_DEVICE_WIIMOTE_MP_NC},
          {"WiiMote + MotionPlus + Classic Controller", RETRO_DEVICE_WIIMOTE_MP_CC},
          {"WiiMote + MotionPlus + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_MP_CC_PRO},
          {"Real WiiMote", RETRO_DEVICE_REAL_WIIMOTE},
      };

      const struct retro_controller_info ports[] = {
          {wiimote_desc, sizeof(wiimote_desc) / sizeof(*wiimote_desc)},
          {wiimote_desc, sizeof(wiimote_desc) / sizeof(*wiimote_desc)},
          {wiimote_desc, sizeof(wiimote_desc) / sizeof(*wiimote_desc)},
          {wiimote_desc, sizeof(wiimote_desc) / sizeof(*wiimote_desc)},
          {gcpad_desc, sizeof(gcpad_desc) / sizeof(*gcpad_desc)},
          {gcpad_desc, sizeof(gcpad_desc) / sizeof(*gcpad_desc)},
          {gcpad_desc, sizeof(gcpad_desc) / sizeof(*gcpad_desc)},
          {gcpad_desc, sizeof(gcpad_desc) / sizeof(*gcpad_desc)},
          {0},
      };

      if (!environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports))
        WARN_LOG(BOOT, "RetroArch does not support RETRO_ENVIRONMENT_SET_CONTROLLER_INFO.");
    }
    else // Both Wii devices and GC controllers listed in ports 1-4, ports 5-8 are unused
    {
      static struct retro_controller_description wii_and_gc_desc[] = {
          {"WiiMote (upright)", RETRO_DEVICE_WIIMOTE},
          {"WiiMote (sideways)", RETRO_DEVICE_WIIMOTE_SW},
          {"WiiMote + Nunchuk", RETRO_DEVICE_WIIMOTE_NC},
          {"WiiMote + Classic Controller", RETRO_DEVICE_WIIMOTE_CC},
          {"WiiMote + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_CC_PRO},
          {"WiiMote + MotionPlus", RETRO_DEVICE_WIIMOTE_MP},
          {"WiiMote + MotionPlus (sideways)", RETRO_DEVICE_WIIMOTE_MP_SW},
          {"WiiMote + MotionPlus + Nunchuk", RETRO_DEVICE_WIIMOTE_MP_NC},
          {"WiiMote + MotionPlus + Classic Controller", RETRO_DEVICE_WIIMOTE_MP_CC},
          {"WiiMote + MotionPlus + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_MP_CC_PRO},
          {"Real WiiMote", RETRO_DEVICE_REAL_WIIMOTE},
          {"GameCube Controller", RETRO_DEVICE_GC_ON_WII},
      };

      const struct retro_controller_info ports[] = {
          {wii_and_gc_desc, sizeof(wii_and_gc_desc) / sizeof(*wii_and_gc_desc)},
          {wii_and_gc_desc, sizeof(wii_and_gc_desc) / sizeof(*wii_and_gc_desc)},
          {wii_and_gc_desc, sizeof(wii_and_gc_desc) / sizeof(*wii_and_gc_desc)},
          {wii_and_gc_desc, sizeof(wii_and_gc_desc) / sizeof(*wii_and_gc_desc)},
          {0},
      };

      if (!environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports))
        WARN_LOG(BOOT, "RetroArch does not support RETRO_ENVIRONMENT_SET_CONTROLLER_INFO.");
    }
  }
  else
  {
    static const struct retro_controller_description gc_desc[] = {
        {"GameCube Controller", RETRO_DEVICE_JOYPAD},
        {"Game Boy Advance", RETRO_DEVICE_GBA},
    };
    static const struct retro_controller_info ports[] = {
        {gc_desc, sizeof(gc_desc) / sizeof(*gc_desc)},
        {gc_desc, sizeof(gc_desc) / sizeof(*gc_desc)},
        {gc_desc, sizeof(gc_desc) / sizeof(*gc_desc)},
        {gc_desc, sizeof(gc_desc) / sizeof(*gc_desc)},
        {0},
    };

    if (!environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports))
      WARN_LOG(BOOT, "RetroArch does not support RETRO_ENVIRONMENT_SET_CONTROLLER_INFO.");
  }

  // the console is known now: the ports the frontend set before the game loaded
  s_ports_ready = true;
  for (unsigned port = 0; port < 8; port++)
  {
    if (s_port_pending[port])
    {
      s_port_pending[port] = false;
      retro_set_controller_port_device(port, frontend_types[port]);
    }
  }
}

void InitSensors()
{
  if (!s_sensor_init_pending)
    return;

  s_sensor_init_pending = false;

  // sensors do not apply bluetooth passthrough
  if (config_get_bool(&Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    return;

  if (Core::System::GetInstance().IsWii())
  {
    port_max = (Core::System::GetInstance().IsWii() &&
      Libretro::Options::GetCached<int>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII)) ? 8 : 4;

    // In VR the right controller moves player 1's Wiimote.
    s_vr_motion = libretro_vr_enabled();

    for (int i = 0; i < port_max; i++)
    {
      if (s_vr_motion && i == 0)
      {
        sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER] = true;
        sensor_enabled[i][LIBRETRO_INPUT_GYRO] = true;
        // At rest until the controller is seen: gravity reads as up.
        libretro_input_accel_pos[i][2] = 9.80665;
        INFO_LOG(BOOT, "Sensor interface: Port: %d driven by the right VR controller", i);
      }
      else if (sensor_interface.set_sensor_state)
      {
        sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER] =
            sensor_interface.set_sensor_state(i, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
        sensor_enabled[i][LIBRETRO_INPUT_GYRO] =
            sensor_interface.set_sensor_state(i, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);

        INFO_LOG(BOOT, "Sensor interface: Port: %d ACCELEROMETER: %s GYROSCOPE: %s", i,
                 sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER] ? "true" : "false",
                 sensor_enabled[i][LIBRETRO_INPUT_GYRO] ? "true" : "false");
      }

      if (sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER] || sensor_enabled[i][LIBRETRO_INPUT_GYRO])
      {
        libretro_input_add_sensor_device(i);
        s_sensor_registered[i] = true;
      }
    }
  }

  ResetControllers(WiimoteUpdateFlags{});
}

// Asks the frontend again whether this port has sensors before its device is wired, so a frontend
// turns motion on or off by resending the port's device (InitSensors asked only once, at the first retro_run). The Sensor
// device is registered the first time a port gets one and kept; sensor_enabled decides whether it is bound.
static void RefreshSensors(unsigned port)
{
  if (port >= NUM_CONTROLLERS_FOR_SENSORS || !sensor_interface.set_sensor_state)
    return;
  sensor_enabled[port][LIBRETRO_INPUT_ACCELEROMETER] =
      sensor_interface.set_sensor_state(port, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
  sensor_enabled[port][LIBRETRO_INPUT_GYRO] =
      sensor_interface.set_sensor_state(port, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);
  if ((sensor_enabled[port][LIBRETRO_INPUT_ACCELEROMETER] ||
       sensor_enabled[port][LIBRETRO_INPUT_GYRO]) &&
      !s_sensor_registered[port])
  {
    libretro_input_add_sensor_device(port);
    s_sensor_registered[port] = true;
  }
}

void Shutdown()
{
  if (g_init_wiimotes)
  {
    Wiimote::ResetAllWiimotes();
    Wiimote::Shutdown();
    g_init_wiimotes = false;
  }

  s_sensor_init_pending = false;

#if defined(__LIBUSB__)
  gc_adapter_reset_rumble();
#endif
  for (int i = 0; i < port_max; ++i)
  {
    pad_reset_rumble(i);

    // Was crossed over and hardcoded to port 0, leaving sensors running.
    // A port driven by a VR controller never turned the frontend's sensors on.
    if (!libretro_input_uses_vr_motion(i))
    {
      if (sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER])
        sensor_interface.set_sensor_state(i, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);

      if (sensor_enabled[i][LIBRETRO_INPUT_GYRO])
        sensor_interface.set_sensor_state(i, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
    }

    sensor_enabled[i][LIBRETRO_INPUT_ACCELEROMETER] = false;
    sensor_enabled[i][LIBRETRO_INPUT_GYRO] = false;
  }
  s_vr_motion = false;

  s_ports_ready = false;
  keyboard_shutdown();
  pad_shutdown_gba();
  pad_shutdown();
  ciface_shutdown();

  rumble.set_rumble_state = nullptr;
}






void ResetControllers(const WiimoteUpdateFlags& f)
{
  // only update what has changed
  if (f.any())
  {
    auto& system = Core::System::GetInstance();
    if (!system.IsWii())
    {
      for (int port = 0; port < 4; port++)
        UpdateGCMappings(f, port, input_types[port]);
      return;
    }

    for (int port = 0; port < 4; port++)
      UpdateWiimoteMappings(f, port, input_types[port]);
    return;
  }

  for (int port = 0; port < port_max; port++)
    retro_set_controller_port_device(port, frontend_types[port]);

  libretro_input_update_descriptors();
}

void BluetoothPassthroughBind()
{
  static bool was_pressed = false;
  bool sync = Libretro::Input::input_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_F12);

  if (sync && !was_pressed)
  {
    auto bt_real = WiiUtils::GetBluetoothRealDevice();
    if (bt_real)
      bt_real->TriggerSyncButtonPressedEvent();
  }

  was_pressed = sync;
}


void FlushOutputs()
{
  libretro_input_flush_devices();
}

void Update()
{
  if (poll_cb)
    poll_cb();
  /* Every input the emulation may read this frame, read now: the frontend is only ever called
   * from its own thread, inside retro_run. */
  if (input_cb)
    libretro_input_poll_devices();
#ifdef __ANDROID__
  /* Android doesn't support input polling on all threads by default
   * this will force the poll for this frame to happen in the main thread
   * in case the frontend is doing late-polling */
  if (input_cb)
    input_cb(0, 0, 0, 0);
#endif

  for (int i = 0; i < port_max; ++i)
  {
    libretro_input_update_accelerometer(i);
    libretro_input_update_gyro(i);
  }

  libretro_input_update_gc_mic_buttons();
}

/* "<mod> & <expr>", or expr alone with no modifier: active only while the modifier is held. */
static void Modified(char* out, const char* mod, const char* expr)
{
  if (!*mod || !strcmp(mod, MODIFIER_NO_MODIFIER))
    snprintf(out, EXPRESSION_SIZE, "%s", expr);
  else
    snprintf(out, EXPRESSION_SIZE, "%s & %s", mod, expr);
}

/* Sets a pointing control to expr, or, aiming in VR, to it or the VR controller's direction. */
static void BindAim(cemu_group_t* group, int index, const char* expr,
                    const char* sensor, const char* direction)
{
  if (sensor)
    Bind(group, index, "(%s) | `%s:%s`", expr, sensor, direction);
  else
    Bind(group, index, "%s", expr);
}

// can be called from retro_run, do not reset all settings because one thing changed
void UpdateWiimoteMappings(const WiimoteUpdateFlags& f, unsigned port, unsigned device)
{
  // ResetControllers passes input_types[port] verbatim, dongle id and all.
  device = libretro_input_wiimote_base_device(device);

  if (!f.any() || device == RETRO_DEVICE_REAL_WIIMOTE || device == RETRO_DEVICE_WIIMOTE_CC ||
    device == RETRO_DEVICE_WIIMOTE_CC_PRO)
    return;

  auto& system = Core::System::GetInstance();
  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);

  if (((!system.IsWii() || !altGCPorts) && port > 3) || port > 7)
    return;

  WiimoteEmu::Wiimote* wm =
      static_cast<WiimoteEmu::Wiimote*>(input_config_controller(Wiimote::GetConfig(), port));

  // IR‑related updates
  if (f.irModifier ||
      f.irMode ||
      f.irOffset ||
      f.irYaw ||
      f.irPitch ||
      f.irDeadzone ||
      f.swingModifier)
  {
    ControllerEmu::ControlGroup* wmIR = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Point);
    const int irMode = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_MODE);

    if (f.irOffset)
    {
      const int irCenter = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_OFFSET);
      cemu_numeric_setting_set_value(wmIR->numeric_settings[1], irCenter);  // IR Vertical Offset
    }

    if (f.irYaw)
    {
      const int irWidth = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_YAW);
      cemu_numeric_setting_set_value(wmIR->numeric_settings[2], irWidth);  // IR Total Yaw
    }

    if (f.irPitch)
    {
      const int irHeight = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_PITCH);
      cemu_numeric_setting_set_value(wmIR->numeric_settings[3], irHeight);  // IR Total Pitch
    }


    if (f.irMode || f.irModifier || f.swingModifier)
    {
      static const char* const kAxes[4] = {"Y1-", "Y1+", "X1-", "X1+"};
      static const char* const kPointerAxes[4] = {"Y0-", "Y0+", "X0-", "X0+"};
      static const char* const kDirections[4] = {"PointUp", "PointDown", "PointLeft", "PointRight"};
      char devAnalog[DEVICE_NAME_SIZE];
      char devPointer[DEVICE_NAME_SIZE];
      char devSensor[DEVICE_NAME_SIZE];
      char axis[DEVICE_NAME_SIZE * 2]; /* "`<device>:<axis>`" */
      char expr[EXPRESSION_SIZE];
      int i;

      // In VR the right controller aims the cursor too, alongside the thumbstick or mouse.
      const bool vr_aim = libretro_input_uses_vr_motion(port) && irMode != 0;
      QualifiedName(devAnalog, port, "Analog");
      QualifiedName(devPointer, port, "Pointer");
      QualifiedName(devSensor, port, "Sensor");

      if (irMode == 0 || irMode == 1)
      {
        // Set right stick to control the IR
        const char* irMod = Libretro::Options::GetCached<const char*>(Libretro::Options::wiimote::IR_MODIFIER, "");
        for (i = 0; i < 4; i++)
        {
          snprintf(axis, sizeof(axis), "`%s:%s`", devAnalog, kAxes[i]);
          Modified(expr, irMod, axis);
          BindAim(wmIR, i, expr, vr_aim ? devSensor : NULL, kDirections[i]);  // Up, Down, Left, Right
        }

        cemu_numeric_setting_set_value(wmIR->numeric_settings[4], irMode == 0);  // Relative input
        cemu_numeric_setting_set_value(wmIR->numeric_settings[5], !vr_aim);      // Auto hide

        // Swing‑related updates
        ControllerEmu::ControlGroup* wmSwing = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Swing);

        // modifier controls swing plus analog
        const char* swingModifier = Libretro::Options::GetCached<const char*>(Libretro::Options::wiimote::SWING_MODIFIER, "");
        char notIrMod[DEVICE_NAME_SIZE];

        if (strcmp(swingModifier, MODIFIER_DISABLED_CONTROL))
        {
          // we don't want whatever the irMod is set to (e.g. L3) to interfere with swinging
          if (!strcmp(swingModifier, MODIFIER_NO_MODIFIER) && strcmp(irMod, swingModifier))
          {
            snprintf(notIrMod, sizeof(notIrMod), "!%s", irMod);
            swingModifier = notIrMod;
          }

          for (i = 0; i < 4; i++)
          {
            snprintf(axis, sizeof(axis), "`%s:%s`", devAnalog, kAxes[i]);
            Modified(expr, swingModifier, axis);
            wmSwing->SetControlExpression(i, expr);  // Up, Down, Left, Right
          }
        }
        else
        {
          wmSwing->SetControlExpression(0, "");
          wmSwing->SetControlExpression(1, "");
          wmSwing->SetControlExpression(2, "");
          wmSwing->SetControlExpression(3, "");
        }
      }
      else
      {
        // Mouse controls IR
        for (i = 0; i < 4; i++)
        {
          snprintf(axis, sizeof(axis), "`%s:%s`", devPointer, kPointerAxes[i]);
          BindAim(wmIR, i, axis, vr_aim ? devSensor : NULL, kDirections[i]);  // Up, Down, Left, Right
        }
        cemu_numeric_setting_set_value(wmIR->numeric_settings[4], false);  // Relative input
        cemu_numeric_setting_set_value(wmIR->numeric_settings[5], false);  // Auto hide
      }

      if (f.irMode && device == RETRO_DEVICE_WIIMOTE_NC)
      {
        // mouse
        if (irMode != 0 && irMode != 1)
        {
          ControllerEmu::ControlGroup* wmTilt = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Tilt);
          for (i = 0; i < 4; i++)
            Bind(wmTilt, i, "`%s:%s`", devAnalog, kAxes[i]);  // Forward, Backward, Left, Right
        }
      }
    }

    if (f.irDeadzone)
    {
      const int irDeadzone = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_DEADZONE);
      cemu_numeric_setting_set_value(wmIR->numeric_settings[0], irDeadzone);  // IR DeadZone
    }
  }

  // Raw IR: the frontend supplies the camera's view directly, bypassing the
  // Point group and Total Yaw/Pitch. Objects arrive on pointer indices 0-3,
  // X/Y over the camera's 0..1 field, PRESSED marking the object visible.
  // Size is a constant; games only read it to reject noise.
  if (f.irPassthrough)
  {
    auto* wmIRPass = static_cast<ControllerEmu::IRPassthrough*>(
      wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IRPassthrough));
    const bool passthrough =
      Libretro::Options::GetCached<bool>(Libretro::Options::wiimote::IR_PASSTHROUGH);

    if (wmIRPass)
    {
      char devPointer[DEVICE_NAME_SIZE];
      QualifiedName(devPointer, port, "Pointer");
      cemu_numeric_setting_set_value(wmIRPass->enabled_setting, passthrough);
      for (int i = 0; i < 4; ++i)
      {
        // Cleared when off; AreInputsBound() is half of what selects this path.
        if (passthrough)
        {
          Bind(wmIRPass, i * 3 + 0, "`%s:X%d+`", devPointer, i);
          Bind(wmIRPass, i * 3 + 1, "`%s:Y%d+`", devPointer, i);
          Bind(wmIRPass, i * 3 + 2, "`%s:Pressed%d` * 0.2", devPointer, i);
        }
        else
        {
          wmIRPass->SetControlExpression(i * 3 + 0, "");
          wmIRPass->SetControlExpression(i * 3 + 1, "");
          wmIRPass->SetControlExpression(i * 3 + 2, "");
        }
      }
    }
  }

  if (f.swingAngle)
  {
    ControllerEmu::ControlGroup* wmSwing = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Swing);

    const int swingAngle = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::SWING_ANGLE);
    cemu_numeric_setting_set_value(wmSwing->numeric_settings[0], swingAngle);  // Swing/Angle
  }

  ControllerEmu::ControlGroup* wmHotkeys = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Hotkeys);

  // Sideways toggle
  if (wmHotkeys && f.sideways)
  {
    const char* sidewaysToggle =
      Libretro::Options::GetCached<const char*>(Libretro::Options::wiimote::HOTKEY_SIDEWAYS_TOGGLE, "");

    wmHotkeys->SetControlExpression(0,
      strcmp(sidewaysToggle, MODIFIER_DISABLED_CONTROL) ? sidewaysToggle : "");  // Sideways Toggle (L3 default)
  }

  // Upright toggle
  if (wmHotkeys && f.upright)
  {
    const char* uprightToggle =
      Libretro::Options::GetCached<const char*>(Libretro::Options::wiimote::HOTKEY_UPRIGHT_TOGGLE, "");

    wmHotkeys->SetControlExpression(1,
      strcmp(uprightToggle, MODIFIER_DISABLED_CONTROL) ? uprightToggle : "");  // Upright Toggle
  }

  // Rumble
  if (f.rumble)
  {
    ControllerEmu::ControlGroup* wmRumble = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Rumble);
    bool enableRumble = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ENABLE_RUMBLE);
    if (enableRumble)
      wmRumble->SetControlExpression(0, "Rumble");
  }

  if (f.any())
  {
    wm->UpdateReferences();

    bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
    if (!saveOrLoad)
      input_config_save(::Wiimote::GetConfig());
  }
}

void UpdateGCMappings(const WiimoteUpdateFlags& f, unsigned port, unsigned device)
{
  if (!f.any())
    return;

  auto& system = Core::System::GetInstance();

  if (system.IsWii())
    return;

  if (f.gcMicBtn && Libretro::Input::g_has_microphone_support)
  {
    cemu_group_t* gcMic = pad_get_group(port > 3 ? port - 4 : port, GC_PAD_GROUP_MIC);
    const char* gcMicButton = Libretro::Options::GetCached<const char*>(
        Libretro::Options::sysconf_gc::HOTKEY_ACTIVATE_MICROPHONE, "");

    if (*gcMicButton)
      cemu_group_set_control_expression(gcMic, 0, gcMicButton);
  }
}

}  // namespace Input
}  // namespace Libretro




void retro_set_controller_port_device(unsigned port, unsigned device)
{
  // Before a game is loaded (or after it is unloaded) there are no controllers to set up: the
  // frontend's choice is kept for the next load.
  if (!Libretro::Input::s_ports_ready)
  {
    if (port < 8)
    {
      Libretro::Input::frontend_types[port] = device;
      Libretro::Input::s_port_pending[port] = true;
    }
    return;
  }

  auto& system = Core::System::GetInstance();
  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);

  if (((!system.IsWii() || !altGCPorts) && port > 3) || port > 7)
    return;

  Libretro::Input::frontend_types[port] = device;
  if (system.IsWii() && port < 4 && device != RETRO_DEVICE_NONE &&
      !config_get_bool(&Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    device = libretro_input_wii_port_device(device, altGCPorts);

  Libretro::Input::input_types[port] = device;

  if (device == RETRO_DEVICE_NONE)
  {
    if (system.IsWii() && port < 4)
    {
      config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                     Config::GetInfoForWiimoteSource(port), static_cast<int>(WiimoteSource::None));
      WiimoteCommon::OnSourceChanged(port, WiimoteSource::None);
    }

    if (!system.IsWii() || !altGCPorts)
    {
      config_set_int(config_base_or_current(&Config::GetInfoForSIDevice(port)->at),
                     Config::GetInfoForSIDevice(port),
                     static_cast<int>(SerialInterface::SIDEVICE_NONE));
    }
    else if (port > 3)
    {
      config_set_int(config_base_or_current(&Config::GetInfoForSIDevice(port - 4)->at),
                     Config::GetInfoForSIDevice(port - 4),
                     static_cast<int>(SerialInterface::SIDEVICE_NONE));
    }
  }
  else if (!system.IsWii() && device == RETRO_DEVICE_GBA)
  {
    retro_set_controller_port_device_gba(port);
  }
  else if (!system.IsWii() || device == RETRO_DEVICE_GC_ON_WII || port > 3)
  {
    retro_set_controller_port_device_gc(port, device);
  }
  else if (!config_get_bool(&Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    retro_set_controller_port_device_wii(port, device);
  }
}


void refresh_all_wiimote_flags(unsigned port, unsigned device)
{
  WiimoteUpdateFlags f;
  f.sideways     = true;
  f.upright      = true;
  f.irModifier   = true;
  f.swingModifier = true;
  f.irMode       = true;
  f.irOffset     = true;
  f.irYaw        = true;
  f.irPitch      = true;
  f.irDeadzone   = true;
  f.swingAngle   = true;
  f.rumble       = true;
  Libretro::Input::UpdateWiimoteMappings(f, port, device);
}

// Mirror InputConfig::LoadConfig() for a single port.
//  1) game-specific input profile (game ini [Controls] WiimoteProfile{n}),
//  2) WiimoteNew.ini [Wiimote{n}] section,
// Returns the configured Wiimote pointer if a saved config was found and loaded,
// nullptr if the caller should apply hard-coded defaults instead.
// SetDefaultDevice is always called before UpdateReferences so profiles without
// a Device= line still bind to the correct libretro joypad.
static WiimoteEmu::Wiimote* load_saved_controller_config(unsigned port, unsigned device)
{
  bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
  if (!saveOrLoad)
    return nullptr;

  WiimoteEmu::Wiimote* wm =
      static_cast<WiimoteEmu::Wiimote*>(input_config_controller(Wiimote::GetConfig(), port));

  // Rebuild devJoypad here so SetDefaultDevice is always called inside this
  // function, before UpdateReferences, regardless of which load path fires.
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");

  char profile_key[64];
  snprintf(profile_key, sizeof(profile_key), "%sProfile%u", ::Wiimote::GetConfig()->profile_key,
           static_cast<unsigned>(port + 1));

  // Step 1: game ini [Controls] WiimoteProfile{n} -> Profiles/Wiimote/<name>.ini [Profile]
  // LoadGameIni() already resolves the priority chain: S.ini, SOE.ini, SOUE01.ini, SOUE01r{n}.ini
  ini_data game_ini;
  ini_data_init(&game_ini);
  SConfig::GetInstance().LoadGameIni(&game_ini);
  const ini_section* const control_section = ini_data_section_named(&game_ini, "Controls");
  const char* const profile_setting =
      control_section ? ini_section_get(control_section, profile_key, strlen(profile_key)) :
                        nullptr;
  if (profile_setting)
  {
    path_list_t profiles;
    path_list_init(&profiles);
    char* const profile_directory =
        input_config_user_profile_directory_path(::Wiimote::GetConfig());
    input_profile_list_from_setting(profile_setting, profile_directory, &profiles);
    free(profile_directory);
    ini_data_free(&game_ini);
    if (profiles.count)
    {
      ini_data profile_ini;
      ini_data_init(&profile_ini);
      const bool loaded = ini_data_load(&profile_ini, path_list_get(&profiles, 0), false);
      path_list_free(&profiles);
      if (loaded)
      {
        wm->LoadConfig(ini_data_section_make_named(&profile_ini, "Profile"));
        ini_data_free(&profile_ini);
        wm->SetDefaultDevice(devJoypad);
        wm->UpdateReferences();
        refresh_all_wiimote_flags(port, device);
        input_config_save(::Wiimote::GetConfig());
        return wm;  // Per-game profile loaded
      }
      ini_data_free(&profile_ini);
    }
    path_list_free(&profiles);
  }
  else
  {
    ini_data_free(&game_ini);
  }

  // Step 2: WiimoteNew.ini [Wiimote{n}] - GetSection not GetOrCreateSection so a
  // missing section doesn't silently bypass the hard-coded defaults in the caller.
  const std::string wiimote_ini_path =
      std::string(common_file_user_path(D_CONFIG_IDX)) + WIIMOTE_INI_NAME ".ini";
  ini_data wiimote_new_ini;
  ini_data_init(&wiimote_new_ini);
  if (ini_data_load(&wiimote_new_ini, wiimote_ini_path.c_str(), false))
  {
    ini_section* const wm_sec = ini_data_section_named(&wiimote_new_ini, wm->GetName());
    if (wm_sec)
    {
      wm->LoadConfig(wm_sec);
      ini_data_free(&wiimote_new_ini);
      wm->SetDefaultDevice(devJoypad);
      wm->UpdateReferences();
      refresh_all_wiimote_flags(port, device);
      input_config_save(::Wiimote::GetConfig());
      return wm;  // WiimoteNew.ini loaded
    }
  }
  ini_data_free(&wiimote_new_ini);

  return nullptr;  // nothing found, applies hard-coded defaults
}

// returns retropad_expr on its own, with additional mouse bindings
/* Sets control index of group to the RetroPad button, or that or the mouse's button when the
 * default mouse bindings are on. */
static void BindMouse(cemu_group_t* group, int index, const char* retropad,
                      const char* mouse, const char* mouse_button)
{
  static const bool enable_default_mouse_bindings =
    Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::ENABLE_DEFAULT_MOUSE_BINDINGS, /*def=*/true);

  if (!enable_default_mouse_bindings)
    Libretro::Input::Bind(group, index, "%s", retropad);
  else
    Libretro::Input::Bind(group, index, "%s | `%s:%s`", retropad, mouse, mouse_button);
}

void retro_set_controller_port_device_gc(unsigned port, unsigned device)
{
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  char devAnalog[Libretro::Input::DEVICE_NAME_SIZE];
  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");
  Libretro::Input::QualifiedName(devAnalog, port, "Analog");

  if (device == RETRO_DEVICE_GC_ON_WII) // Disconnect Wii device if we're using GC controller as device type to avoid conflict
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::None);

  Core::System& system = Core::System::GetInstance();

  config_set_int(
      config_base_or_current(&Config::GetInfoForSIDevice(port > 3 ? port - 4 : port)->at),
      Config::GetInfoForSIDevice(port > 3 ? port - 4 : port),
      static_cast<int>(system.IsTriforce() ? SerialInterface::SIDEVICE_AM_BASEBOARD :
                                             SerialInterface::SIDEVICE_GC_CONTROLLER));

  const int gcPort = port > 3 ? port - 4 : port;
  cemu_container_t* const gcPad = input_config_controller(pad_get_config(), gcPort);
  cemu_controller_t* const gcState = input_config_controller_state(gcPad);
  // load an empty inifile section, clears everything
  {
    ini_section sec;
    ini_section_init(&sec);
    cemu_controller_load(gcState, gcPad, &sec);
    ini_section_clear(&sec);
  }
  Libretro::Input::SetDefaultDevice(gcState, devJoypad);

  cemu_group_t* gcButtons = pad_get_group(gcPort, GC_PAD_GROUP_BUTTONS);
  cemu_group_t* gcMainStick = pad_get_group(gcPort, GC_PAD_GROUP_MAIN_STICK);
  cemu_group_t* gcCStick = pad_get_group(gcPort, GC_PAD_GROUP_C_STICK);
  cemu_group_t* gcDPad = pad_get_group(gcPort, GC_PAD_GROUP_DPAD);
  cemu_group_t* gcTriggers = pad_get_group(gcPort, GC_PAD_GROUP_TRIGGERS);
  cemu_group_t* gcRumble = pad_get_group(gcPort, GC_PAD_GROUP_RUMBLE);
  cemu_group_t* gcOptions = pad_get_group(gcPort, GC_PAD_GROUP_OPTIONS);
  cemu_group_t* gcTriforce = pad_get_group(gcPort, GC_PAD_GROUP_TRIFORCE);

  if (Libretro::Input::g_has_microphone_support)
  {
    WiimoteUpdateFlags f;
    f.gcMicBtn = true;
    Libretro::Input::UpdateGCMappings(f, port, device);
  }

  cemu_group_set_control_expression(gcButtons, 0, "A");                          // A
  cemu_group_set_control_expression(gcButtons, 1, "B");                          // B
  cemu_group_set_control_expression(gcButtons, 2, "X");                          // X
  cemu_group_set_control_expression(gcButtons, 3, "Y");                          // Y
  cemu_group_set_control_expression(gcButtons, 4, "R");                          // Z
  cemu_group_set_control_expression(gcButtons, 5, "Start");                      // Start
  Libretro::Input::Bind(gcMainStick, 0, "`%s:Y0-`", devAnalog);  // Up
  Libretro::Input::Bind(gcMainStick, 1, "`%s:Y0+`", devAnalog);  // Down
  Libretro::Input::Bind(gcMainStick, 2, "`%s:X0-`", devAnalog);  // Left
  Libretro::Input::Bind(gcMainStick, 3, "`%s:X0+`", devAnalog);  // Right
  Libretro::Input::Bind(gcCStick, 0, "`%s:Y1-`", devAnalog);     // Up
  Libretro::Input::Bind(gcCStick, 1, "`%s:Y1+`", devAnalog);     // Down
  Libretro::Input::Bind(gcCStick, 2, "`%s:X1-`", devAnalog);     // Left
  Libretro::Input::Bind(gcCStick, 3, "`%s:X1+`", devAnalog);     // Right
  cemu_group_set_control_expression(gcDPad, 0, "Up");                            // Up
  cemu_group_set_control_expression(gcDPad, 1, "Down");                          // Down
  cemu_group_set_control_expression(gcDPad, 2, "Left");                          // Left
  cemu_group_set_control_expression(gcDPad, 3, "Right");                         // Right
  Libretro::Input::Bind(gcTriggers, 0, "`%s:Trigger0+`|(L2&!`%s:Trigger0+`)", devAnalog,
                        devAnalog);  // L-trigger Full Press
  Libretro::Input::Bind(gcTriggers, 1, "`%s:Trigger1+`|(R2&!`%s:Trigger1+`)", devAnalog,
                        devAnalog);                                        // R-trigger Full Press
  Libretro::Input::Bind(gcTriggers, 2, "`%s:Trigger0+`|L3", devAnalog);  // L-trigger Soft Press
  Libretro::Input::Bind(gcTriggers, 3, "`%s:Trigger1+`|R3", devAnalog);  // R-trigger Soft Press
  cemu_group_set_control_expression(gcTriforce, 0, "L");  // Test
  cemu_group_set_control_expression(gcTriforce, 1, "L3&R3"); // Service
  cemu_group_set_control_expression(gcTriforce, 2, "Select"); // Coin

  bool enableRumble = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ENABLE_RUMBLE);
  if (enableRumble)
    cemu_group_set_control_expression(gcRumble, 0, "Rumble");
  cemu_numeric_setting_set_value(gcOptions->numeric_settings[0], true);  // Always Connected

  cemu_controller_update_references(gcState, gcPad);

  bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
  if (!saveOrLoad)
    input_config_save(pad_get_config());
}

/* The emulated GBA on the link cable: its buttons on the port's RetroPad. */
static void retro_set_controller_port_device_gba(unsigned port)
{
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  cemu_container_t* gbaPad;
  cemu_controller_t* gbaState;
  cemu_group_t* gbaButtons;
  cemu_group_t* gbaDPad;
  ini_section sec;

  /* the SI puts the GBA on the port on the CPU thread, as it polls */
  config_set_int(config_base_or_current(&Config::GetInfoForSIDevice(port)->at),
                 Config::GetInfoForSIDevice(port),
                 static_cast<int>(SerialInterface::SIDEVICE_GC_GBA_EMULATED));

  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");
  gbaPad = input_config_controller(pad_get_gba_config(), port);
  gbaState = input_config_controller_state(gbaPad);
  // load an empty inifile section, clears everything
  ini_section_init(&sec);
  cemu_controller_load(gbaState, gbaPad, &sec);
  ini_section_clear(&sec);
  Libretro::Input::SetDefaultDevice(gbaState, devJoypad);

  gbaButtons = pad_get_gba_group(port, GBA_PAD_GROUP_BUTTONS);
  gbaDPad = pad_get_gba_group(port, GBA_PAD_GROUP_DPAD);
  cemu_group_set_control_expression(gbaButtons, 0, "B");       // B
  cemu_group_set_control_expression(gbaButtons, 1, "A");       // A
  cemu_group_set_control_expression(gbaButtons, 2, "L2");      // L, the RetroPad's L
  cemu_group_set_control_expression(gbaButtons, 3, "R2");      // R, the RetroPad's R
  cemu_group_set_control_expression(gbaButtons, 4, "Select");  // Select
  cemu_group_set_control_expression(gbaButtons, 5, "Start");   // Start
  cemu_group_set_control_expression(gbaDPad, 0, "Up");
  cemu_group_set_control_expression(gbaDPad, 1, "Down");
  cemu_group_set_control_expression(gbaDPad, 2, "Left");
  cemu_group_set_control_expression(gbaDPad, 3, "Right");

  cemu_controller_update_references(gbaState, gbaPad);
}

void retro_set_controller_port_device_wii(unsigned port, unsigned device)
{
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  char devAnalog[Libretro::Input::DEVICE_NAME_SIZE];
  char devMouse[Libretro::Input::DEVICE_NAME_SIZE];
  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");
  Libretro::Input::QualifiedName(devAnalog, port, "Analog");
  Libretro::Input::QualifiedName(devMouse, port, "Mouse");

  // Take the dongle off the id and remember it, so the branches below only see
  // the remotes they were written for.
  const bool wantMotionPlus = libretro_input_wiimote_has_motion_plus(device);
  device = libretro_input_wiimote_base_device(device);

  if (input_config_needs_controllers(Wiimote::GetConfig()))
  {
    WARN_LOG(COMMON, "No controllers have been created yet");
    return;
  }

  if (!Libretro::Input::s_sensor_init_pending &&
      !config_get_bool(&Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    Libretro::Input::RefreshSensors(port);

  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);
  if (!altGCPorts) // Disconnect GC controller to avoid conflict with Wii device
  {
    config_set_int(config_base_or_current(&Config::GetInfoForSIDevice(port)->at),
                   Config::GetInfoForSIDevice(port),
                   static_cast<int>(SerialInterface::SIDEVICE_NONE));
  }

  WiimoteEmu::Wiimote* wm = load_saved_controller_config(port, device);

  // defaults already found, so don't overwrite
  if (wm)
    return;

  // nothing found — start fresh and apply hard-coded defaults
  wm = static_cast<WiimoteEmu::Wiimote*>(input_config_controller(Wiimote::GetConfig(), port));

  // load an empty inifile section, clears everything
  {
    ini_section sec;
    ini_section_init(&sec);
    wm->LoadConfig(&sec);
    ini_section_clear(&sec);
  }

  wm->SetDefaultDevice(devJoypad);

  WiimoteUpdateFlags f;

  using namespace WiimoteEmu;
  if (device == RETRO_DEVICE_WIIMOTE_CC || device == RETRO_DEVICE_WIIMOTE_CC_PRO)
  {
    cemu_group_t* ccButtons = wm->GetClassicGroup(WM_CLASSIC_GROUP_BUTTONS);
    cemu_group_t* ccTriggers = wm->GetClassicGroup(WM_CLASSIC_GROUP_TRIGGERS);
    cemu_group_t* ccDpad = wm->GetClassicGroup(WM_CLASSIC_GROUP_DPAD);
    cemu_group_t* ccLeftStick = wm->GetClassicGroup(WM_CLASSIC_GROUP_LEFT_STICK);
    cemu_group_t* ccRightStick = wm->GetClassicGroup(WM_CLASSIC_GROUP_RIGHT_STICK);

    cemu_group_set_control_expression(ccButtons, 0, "A");                               // A
    cemu_group_set_control_expression(ccButtons, 1, "B");                               // B
    cemu_group_set_control_expression(ccButtons, 2, "X");                               // X
    cemu_group_set_control_expression(ccButtons, 3, "Y");                               // Y
    cemu_group_set_control_expression(ccButtons, 6, "Select");                          // -
    cemu_group_set_control_expression(ccButtons, 7, "Start");                           // +
    cemu_group_set_control_expression(ccButtons, 8, "R3");                              // Home
    if (device == RETRO_DEVICE_WIIMOTE_CC)
    {
      cemu_group_set_control_expression(ccButtons, 4, "L");                               // ZL
      cemu_group_set_control_expression(ccButtons, 5, "R");                               // ZR
      Libretro::Input::Bind(ccTriggers, 0, "`%s:Trigger0+`", devAnalog);  // L-trigger
      Libretro::Input::Bind(ccTriggers, 1, "`%s:Trigger1+`", devAnalog);  // R-trigger
      Libretro::Input::Bind(ccTriggers, 2, "`%s:Trigger0+`", devAnalog);  // L-trigger Analog
      Libretro::Input::Bind(ccTriggers, 3, "`%s:Trigger1+`", devAnalog);  // R-trigger Analog
    }
    else // Classic Controller Pro doesn't have analog triggers and L/R should be swapped with ZL/ZR
    {
      cemu_group_set_control_expression(ccButtons, 4, "L2"); // ZL
      cemu_group_set_control_expression(ccButtons, 5, "R2"); // ZR
      cemu_group_set_control_expression(ccTriggers, 0, "L"); // L
      cemu_group_set_control_expression(ccTriggers, 1, "R"); // R
    }

    cemu_group_set_control_expression(ccDpad, 0, "Up");    // Up
    cemu_group_set_control_expression(ccDpad, 1, "Down");  // Down
    cemu_group_set_control_expression(ccDpad, 2, "Left");  // Left
    cemu_group_set_control_expression(ccDpad, 3, "Right"); // Right

    Libretro::Input::Bind(ccLeftStick, 0, "`%s:Y0-`", devAnalog);       // Up
    Libretro::Input::Bind(ccLeftStick, 1, "`%s:Y0+`", devAnalog);       // Down
    Libretro::Input::Bind(ccLeftStick, 2, "`%s:X0-`", devAnalog);       // Left
    Libretro::Input::Bind(ccLeftStick, 3, "`%s:X0+`", devAnalog);       // Right
    Libretro::Input::Bind(ccRightStick, 0, "`%s:Y1-`", devAnalog);      // Up
    Libretro::Input::Bind(ccRightStick, 1, "`%s:Y1+`", devAnalog);      // Down
    Libretro::Input::Bind(ccRightStick, 2, "`%s:X1-`", devAnalog);      // Left
    Libretro::Input::Bind(ccRightStick, 3, "`%s:X1+`", devAnalog);      // Right
  }
  else if (device != RETRO_DEVICE_REAL_WIIMOTE)
  {
    ControllerEmu::ControlGroup* wmButtons = wm->GetWiimoteGroup(WiimoteGroup::Buttons);
    ControllerEmu::ControlGroup* wmDPad = wm->GetWiimoteGroup(WiimoteGroup::DPad);
    ControllerEmu::ControlGroup* wmShake = wm->GetWiimoteGroup(WiimoteGroup::Shake);
    ControllerEmu::ControlGroup* wmTilt = wm->GetWiimoteGroup(WiimoteGroup::Tilt);

    f.irOffset = true;
    f.irYaw = true;
    f.irPitch = true;
    f.irDeadzone = true;
    f.swingAngle = true;

    if (device == RETRO_DEVICE_WIIMOTE_NC)
    {
      cemu_group_t* ncButtons = wm->GetNunchukGroup(WM_NUNCHUK_GROUP_BUTTONS);
      cemu_group_t* ncStick = wm->GetNunchukGroup(WM_NUNCHUK_GROUP_STICK);
      cemu_group_t* ncShake = wm->GetNunchukGroup(WM_NUNCHUK_GROUP_SHAKE);
      cemu_group_set_control_expression(ncButtons, 0, "X");                             // C
      cemu_group_set_control_expression(ncButtons, 1, "Y");                             // Z
      Libretro::Input::Bind(ncStick, 0, "`%s:Y0-`", devAnalog);         // Up
      Libretro::Input::Bind(ncStick, 1, "`%s:Y0+`", devAnalog);         // Down
      Libretro::Input::Bind(ncStick, 2, "`%s:X0-`", devAnalog);         // Left
      Libretro::Input::Bind(ncStick, 3, "`%s:X0+`", devAnalog);         // Right
      BindMouse(ncShake, 0, "L2", devMouse, "Middle");  // Nunchuk shake X
      BindMouse(ncShake, 1, "L2", devMouse, "Middle");  // Nunchuk shake Y
      BindMouse(ncShake, 2, "L2", devMouse, "Middle");  // Nunchuk shake Z

      BindMouse(wmButtons, 0, "A", devMouse, "Left");   // A
      BindMouse(wmButtons, 1, "B", devMouse, "Right");  // B
      wmButtons->SetControlExpression(2, "Start");                         // 1
      wmButtons->SetControlExpression(3, "Select");                        // 2
      wmButtons->SetControlExpression(4, "L");                             // -
      wmButtons->SetControlExpression(5, "R");                             // +

      f.irMode = true;
    }
    else
    {
      if (device == RETRO_DEVICE_WIIMOTE)
      {
        BindMouse(wmButtons, 0, "A", devMouse, "Left");   // A
        BindMouse(wmButtons, 1, "B", devMouse, "Right");  // B
        wmButtons->SetControlExpression(2, "X");                             // 1
        wmButtons->SetControlExpression(3, "Y");                             // 2
      }
      else
      {
        wmButtons->SetControlExpression(0, "X");  // A
        wmButtons->SetControlExpression(1, "Y");  // B
        wmButtons->SetControlExpression(2, "B");  // 1
        wmButtons->SetControlExpression(3, "A");  // 2
      }

      if (Libretro::Input::sensor_enabled[port][LIBRETRO_INPUT_ACCELEROMETER] ||
          Libretro::Input::sensor_enabled[port][LIBRETRO_INPUT_GYRO])
      {
        char devSensor[Libretro::Input::DEVICE_NAME_SIZE];
        Libretro::Input::QualifiedName(devSensor, port, "Sensor");

        if (Libretro::Input::sensor_enabled[port][LIBRETRO_INPUT_ACCELEROMETER])
        {
          // Accelerometer (6 inputs: Up, Down, Left, Right, Forward, Backward)
          // Indices must match WiimoteEmu::LoadDefaults ordering (0..5)
          auto* wmAccel = static_cast<ControllerEmu::IMUAccelerometer*>(
            wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUAccelerometer));
          if (wmAccel)
          {
            Libretro::Input::Bind(wmAccel, 0, "`%s:AccelZ+`", devSensor);  // Up
            Libretro::Input::Bind(wmAccel, 1, "`%s:AccelZ-`", devSensor);  // Down
            Libretro::Input::Bind(wmAccel, 2, "`%s:AccelX+`", devSensor);  // Left
            Libretro::Input::Bind(wmAccel, 3, "`%s:AccelX-`", devSensor);  // Right
            Libretro::Input::Bind(wmAccel, 4, "`%s:AccelY-`", devSensor);  // Forward
            Libretro::Input::Bind(wmAccel, 5, "`%s:AccelY+`", devSensor);  // Backward
          }
        }
        else if (auto* wmAccelOff = static_cast<ControllerEmu::IMUAccelerometer*>(
                     wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUAccelerometer)))
        {
          for (int i = 0; i < 6; i++)
            wmAccelOff->SetControlExpression(i, "");
        }

        // A sibling, not a child: nested, gyro-without-accelerometer bound neither.
        if (Libretro::Input::sensor_enabled[port][LIBRETRO_INPUT_GYRO])
        {
          // Gyroscope (6 inputs: PitchUp/Down, RollLeft/Right, YawLeft/Right)
          auto* wmGyro = static_cast<ControllerEmu::IMUGyroscope*>(
            wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUGyroscope));
          if (wmGyro)
          {
            // Right-hand rule about +X left, +Y back, +Z up: +X is pitch down,
            // +Y rolls the top left, +Z swings the nose left. GetRawState()
            // reads these as [1]-[0], [2]-[3], [4]-[5].
            Libretro::Input::Bind(wmGyro, 0, "`%s:GyroX-`", devSensor);  // Pitch Up
            Libretro::Input::Bind(wmGyro, 1, "`%s:GyroX+`", devSensor);  // Pitch Down
            Libretro::Input::Bind(wmGyro, 2, "`%s:GyroY+`", devSensor);  // Roll Left
            Libretro::Input::Bind(wmGyro, 3, "`%s:GyroY-`", devSensor);  // Roll Right
            Libretro::Input::Bind(wmGyro, 4, "`%s:GyroZ+`", devSensor);  // Yaw Left
            Libretro::Input::Bind(wmGyro, 5, "`%s:GyroZ-`", devSensor);  // Yaw Right
          }
        }
        else if (auto* wmGyroOff = static_cast<ControllerEmu::IMUGyroscope*>(
                     wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUGyroscope)))
        {
          for (int i = 0; i < 6; i++)
            wmGyroOff->SetControlExpression(i, "");
        }
      }
      else
      {
        // Clear any IMU binding left from a sensor run, or Dolphin reads the unbound accelerometer as free fall.
        auto* wmAccelOff = static_cast<ControllerEmu::IMUAccelerometer*>(
            wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUAccelerometer));
        auto* wmGyroOff = static_cast<ControllerEmu::IMUGyroscope*>(
            wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::IMUGyroscope));
        for (int i = 0; i < 6; i++)
        {
          if (wmAccelOff) wmAccelOff->SetControlExpression(i, "");
          if (wmGyroOff) wmGyroOff->SetControlExpression(i, "");
        }
        Libretro::Input::Bind(wmTilt, 0, "`%s:Y0-`", devAnalog);  // Forward
        Libretro::Input::Bind(wmTilt, 1, "`%s:Y0+`", devAnalog);  // Backward
        Libretro::Input::Bind(wmTilt, 2, "`%s:X0-`", devAnalog);  // Left
        Libretro::Input::Bind(wmTilt, 3, "`%s:X0+`", devAnalog);  // Right
      }
      wmButtons->SetControlExpression(4, "Select");                // -
      wmButtons->SetControlExpression(5, "Start");                 // +
    }

    wmButtons->SetControlExpression(6, "R3");  // Home
    wmDPad->SetControlExpression(0, "Up");     // Up
    wmDPad->SetControlExpression(1, "Down");   // Down
    wmDPad->SetControlExpression(2, "Left");   // Left
    wmDPad->SetControlExpression(3, "Right");  // Right

    f.irModifier = true;
    f.swingModifier = true;
    f.sideways = true;
    f.upright = true;
    // Raised at setup so the option applies on a cold boot.
    f.irPassthrough = true;
    Libretro::Input::UpdateWiimoteMappings(f, port, device);

    BindMouse(wmShake, 0, "R2", devMouse, "Middle");  // Wiimote shake X
    BindMouse(wmShake, 1, "R2", devMouse, "Middle");  // Wiimote shake Y
    BindMouse(wmShake, 2, "R2", devMouse, "Middle");  // Wiimote shake Z
  }

  ControllerEmu::ControlGroup* wmOptions = wm->GetWiimoteGroup(WiimoteGroup::Options);
  ControllerEmu::Attachments* wmExtension =
      (ControllerEmu::Attachments*)wm->GetWiimoteGroup(WiimoteGroup::Attachments);

  // Index 0 is "Attach MotionPlus", the only numeric setting here (the
  // attachment selector is kept out of that list). Written on both paths since
  // Dolphin defaults it to true.
  if (wmExtension->num_numeric_settings)
    cemu_numeric_setting_set_value(wmExtension->numeric_settings[0], wantMotionPlus);

  cemu_numeric_setting_set_value(wmOptions->numeric_settings[0], 0);      // Speaker Pan [-100, 100]
  cemu_numeric_setting_set_value(wmOptions->numeric_settings[1], 95);     // Battery [0, 100]
  cemu_numeric_setting_set_value(wmOptions->numeric_settings[2], false);  // Upright Wiimote
  cemu_numeric_setting_set_value(wmOptions->numeric_settings[3], false);  // Sideways Wiimote

  ControllerEmu::ControlGroup* wmRumble = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Rumble);
  bool enableRumble = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ENABLE_RUMBLE);
  if (enableRumble)
    wmRumble->SetControlExpression(0, "Rumble");

  switch (device)
  {
  case RETRO_DEVICE_WIIMOTE:
    wmExtension->SetSelectedAttachment(WM_EXTENSION_NONE);
    config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                   Config::GetInfoForWiimoteSource(port),
                   static_cast<int>(WiimoteSource::Emulated));
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_SW:
    wmExtension->SetSelectedAttachment(WM_EXTENSION_NONE);
    cemu_numeric_setting_set_value(wmOptions->numeric_settings[3], true);  // Sideways Wiimote
    config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                   Config::GetInfoForWiimoteSource(port),
                   static_cast<int>(WiimoteSource::Emulated));
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_NC:
    wmExtension->SetSelectedAttachment(WM_EXTENSION_NUNCHUK);
    config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                   Config::GetInfoForWiimoteSource(port),
                   static_cast<int>(WiimoteSource::Emulated));
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_CC:
  case RETRO_DEVICE_WIIMOTE_CC_PRO:
    wmExtension->SetSelectedAttachment(WM_EXTENSION_CLASSIC);
    config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                   Config::GetInfoForWiimoteSource(port),
                   static_cast<int>(WiimoteSource::Emulated));
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_REAL_WIIMOTE:
    config_set_int(config_base_or_current(&Config::GetInfoForWiimoteSource(port)->at),
                   Config::GetInfoForWiimoteSource(port), static_cast<int>(WiimoteSource::Real));
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Real);
    break;
  }

  wm->UpdateReferences();
  bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
  if (!saveOrLoad)
    input_config_save(::Wiimote::GetConfig());
}

void poll_microphone()
{
  static bool s_wii_speak_enabled = false;
  static bool s_logi_microphone_enabled = false;
  static bool s_gc_mic_enabled = false;

  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf::WII_SPEAK_ENABLE))
    s_wii_speak_enabled = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::WII_SPEAK_ENABLE);

  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf::WII_LOGI_MICROPHONE_ENABLE))
    s_logi_microphone_enabled = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::WII_LOGI_MICROPHONE_ENABLE);

  if (Libretro::Options::IsUpdated(Libretro::Options::sysconf_gc::ENABLE_GAMECUBE_MIC))
    s_gc_mic_enabled = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf_gc::ENABLE_GAMECUBE_MIC);

  Core::System& system = Core::System::GetInstance();

  if (system.IsWii() && (s_wii_speak_enabled || s_logi_microphone_enabled))
  {
    call_gate_frame_t poll_frame;
    if (call_gate_enter(&Libretro::Input::g_microphone_poll_gate, &poll_frame))
    {
      for (auto& slot : Libretro::Input::g_active_microphones)
      {
        if (auto* mic = static_cast<IOS::HLE::USB::Microphone*>(retro_atomic_load_acquire_ptr(&slot)))
          mic->PollRetroArchMic();
      }
      call_gate_exit(&Libretro::Input::g_microphone_poll_gate, &poll_frame);
    }
  }
  else if(s_gc_mic_enabled)
  {
    // Poll GC mic
    ExpansionInterface::IEXIDevice* const mic =
        exi_device(&system.GetExpansionInterface(), ExpansionInterface::Slot::B);
    if (mic && static_cast<ExpansionInterface::EXIDeviceType>(
                   config_get_int(Config::GetInfoForEXIDevice(ExpansionInterface::Slot::B))) ==
                   ExpansionInterface::EXIDeviceType::Microphone)
    {
      auto* gc_mic = static_cast<ExpansionInterface::CEXIMic*>(mic);
      gc_mic->PollLibretroMic();
    }
  }
}
