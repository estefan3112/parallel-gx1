#include <cassert>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <libretro.h>
#include <retro_atomic.h>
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
#include "Core/HW/GBAPadEmu.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/GCPadEmu.h"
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
#include "InputCommon/ControllerEmu/Control/Control.h"
#include "InputCommon/ControllerEmu/ControlGroup/Attachments.h"
#include "InputCommon/ControllerEmu/ControlGroup/IRPassthrough.h"
#include "InputCommon/ControllerEmu/Setting/NumericSetting.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/GCAdapter.h"
#include "InputCommon/GCPadStatus.h"
#include "InputCommon/InputConfig.h"
#include "InputCommon/InputProfile.h"

#define RETRO_DEVICE_WIIMOTE RETRO_DEVICE_JOYPAD
#define RETRO_DEVICE_WIIMOTE_SW ((2 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_NC ((3 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_CC ((4 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_CC_PRO ((5 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_GC_ON_WII ((6 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_REAL_WIIMOTE ((6 << 8) | RETRO_DEVICE_NONE)
#define RETRO_DEVICE_WIIMOTE_MP ((7 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_SW ((8 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_NC ((9 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_CC ((10 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_CC_PRO ((11 << 8) | RETRO_DEVICE_JOYPAD)
/* a Game Boy Advance on the link cable, on a GameCube port */
#define RETRO_DEVICE_GBA ((12 << 8) | RETRO_DEVICE_JOYPAD)

/// The same remote with the dongle taken off, so everything downstream stays
/// written against the five original ids.
static inline unsigned wiimote_base_device(unsigned device)
{
  switch (device)
  {
  case RETRO_DEVICE_WIIMOTE_MP:
    return RETRO_DEVICE_WIIMOTE;
  case RETRO_DEVICE_WIIMOTE_MP_SW:
    return RETRO_DEVICE_WIIMOTE_SW;
  case RETRO_DEVICE_WIIMOTE_MP_NC:
    return RETRO_DEVICE_WIIMOTE_NC;
  case RETRO_DEVICE_WIIMOTE_MP_CC:
    return RETRO_DEVICE_WIIMOTE_CC;
  case RETRO_DEVICE_WIIMOTE_MP_CC_PRO:
    return RETRO_DEVICE_WIIMOTE_CC_PRO;
  default:
    return device;
  }
}

/// True when this device id carries a MotionPlus dongle.
static inline bool wiimote_has_motion_plus(unsigned device)
{
  return wiimote_base_device(device) != device;
}

typedef enum {
    SENSOR_ACCELEROMETER = 0,
    SENSOR_GYRO,
    SENSOR_COUNT
} sensor_type_t;

void retro_set_controller_port_device_gc(unsigned port, unsigned device);
static void retro_set_controller_port_device_gba(unsigned port);
void retro_set_controller_port_device_wii(unsigned port, unsigned device);

namespace Libretro
{
namespace Input
{
static retro_input_poll_t poll_cb = nullptr;
static retro_input_state_t input_cb = nullptr;
static struct retro_rumble_interface rumble{};
static unsigned input_types[8];
// What the frontend set for each port, before the Wiimote device option replaces it.
static unsigned frontend_types[8];
// The controllers exist from Init to Shutdown; a port set outside that is applied at InitStage2
static bool s_ports_ready = false;
static bool s_port_pending[8];
static bool g_init_wiimotes = false;
static bool s_sensor_init_pending = false;
static bool sensor_enabled[NUM_CONTROLLERS_FOR_SENSORS][SENSOR_COUNT] = {};
static bool s_sensor_registered[NUM_CONTROLLERS_FOR_SENSORS] = {};
static int port_max;
double g_accel_pos[NUM_CONTROLLERS_FOR_SENSORS][3] = {}; // x, y, z
double g_accel_neg[NUM_CONTROLLERS_FOR_SENSORS][3] = {}; // x, y, z
double g_gyro_pos[NUM_CONTROLLERS_FOR_SENSORS][3] = {};  // x, y, z
double g_gyro_neg[NUM_CONTROLLERS_FOR_SENSORS][3] = {};  // x, y, z
double g_point[NUM_CONTROLLERS_FOR_SENSORS][4] = {};     // right, left, down, up
// Player 1's Wiimote is driven by the right VR controller (VR Mode on at boot).
static bool s_vr_motion = false;

static struct retro_input_descriptor descGC[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "L-Analog"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "R-Analog"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Z"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Triforce - Test"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Triforce - Coin"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Control Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Control Stick Y"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
    "C Buttons X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
    "C Buttons Y"},
    {0},
};

static struct retro_input_descriptor descGBA[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
    {0},
};

static struct retro_input_descriptor descWiimoteCC[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "ZL"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "ZR"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Left Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Left Stick Y"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
    "Right Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
    "Right Stick Y"},
    {0},
};

static struct retro_input_descriptor descWiimoteCCPro[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "ZL"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "ZR"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Left Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Left Stick Y"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
    "Right Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
    "Right Stick Y"},
    {0},
};

static struct retro_input_descriptor descWiimote[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "1"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "2"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
    //{0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"}, // see: HOTKEY_SIDEWAYS_TOGGLE
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Tilt Left/Right"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Tilt Forward/Backward"},
    {0},
};

static struct retro_input_descriptor descWiimoteSideways[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "1"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "2"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
    //{0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"}, // see: HOTKEY_SIDEWAYS_TOGGLE
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Tilt Left/Right"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Tilt Forward/Backward"},
    {0},
};

static struct retro_input_descriptor descWiimoteNunchuk[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "C"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Z"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "-"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "+"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Shake Nunchuk"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "1"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "2"},
    //{0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
    "Nunchuk Stick X"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
    "Nunchuk Stick Y"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
    "Tilt Left/Right"},
    {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
    "Tilt Forward/Backward"},
    {0},
};

static const char* GetDeviceName(unsigned device)
{
  switch (device)
  {
  case RETRO_DEVICE_JOYPAD:
    return "Joypad";
  case RETRO_DEVICE_ANALOG:
    return "Analog";
  case RETRO_DEVICE_MOUSE:
    return "Mouse";
  case RETRO_DEVICE_POINTER:
    return "Pointer";
  case RETRO_DEVICE_KEYBOARD:
    return "Keyboard";
  }
  return "Unknown";
}

/* A device's name as a mapping expression refers to it: "Libretro/<port>/<device>". */
enum
{
  DEVICE_NAME_SIZE = 64,
  EXPRESSION_SIZE = 512
};

static void QualifiedName(char* out, unsigned port, const char* device_name)
{
  snprintf(out, DEVICE_NAME_SIZE, "%s/%u/%s", source, port, device_name);
}

/* Sets control index of group to the expression fmt formats. */
static void Bind(ControllerEmu::ControlGroup* group, int index, const char* fmt, ...)
    DOLPHIN_PRINTF_ATTR(3, 4);
static void Bind(ControllerEmu::ControlGroup* group, int index, const char* fmt, ...)
{
  char expression[EXPRESSION_SIZE];
  va_list args;
  va_start(args, fmt);
  vsnprintf(expression, sizeof(expression), fmt, args);
  va_end(args);
  group->SetControlExpression(index, expression);
}

class Device : public ciface::Core::Device
{
private:
  class Button : public ciface::Core::Device::Input
  {
  public:
    Button(unsigned port, unsigned device, unsigned index, unsigned id, const char* name)
        : m_port(port), m_device(device), m_index(index), m_id(id), m_name(name)
    {
    }
    const char* GetName() const override { return m_name; }
    /* The state retro_run read; emulation threads never call the frontend themselves. */
    ControlState GetState() const override { return retro_atomic_load_acquire_int(&m_value); }
    void Poll()
    {
      retro_atomic_store_release_int(&m_value, input_cb(m_port, m_device, m_index, m_id));
    }

  private:
    const unsigned m_port;
    const unsigned m_device;
    const unsigned m_index;
    const unsigned m_id;
    const char* m_name;
    mutable retro_atomic_int_t m_value{};
  };

  class Axis : public ciface::Core::Device::Input
  {
  public:
    Axis(unsigned port, unsigned device, unsigned index, unsigned id, s16 range, const char* name)
        : m_port(port), m_device(device), m_index(index), m_id(id), m_range(range), m_name(name)
    {
    }
    const char* GetName() const override { return m_name; }
    ControlState GetState() const override
    {
      const ControlState value = retro_atomic_load_acquire_int(&m_value) / m_range;
      return value > 0.0 ? value : 0.0;
    }
    void Poll()
    {
      retro_atomic_store_release_int(&m_value, input_cb(m_port, m_device, m_index, m_id));
    }

  private:
    const unsigned m_port;
    const unsigned m_device;
    const unsigned m_index;
    const unsigned m_id;
    const ControlState m_range;
    const char* m_name;
    mutable retro_atomic_int_t m_value{};
  };

  class Motor : public ciface::Core::Device::Output
  {
  public:
    Motor(u8 port) : m_port(port) {}
    const char* GetName() const override { return "Rumble"; }
    /* Any thread: kept until retro_run hands it to the frontend. */
    void SetState(ControlState state) override
    {
      /* 0 to 0xFFFF, rounded to the nearest step. */
      int str = 0;
      if (state >= 1.0)
        str = 0xFFFF;
      else if (state > 0.0)
        str = (int)(state * 65535.0 + 0.5);
      retro_atomic_store_release_int(&m_wanted, str);
    }
    void Flush()
    {
      const int wanted = retro_atomic_load_acquire_int(&m_wanted);
      if (wanted == m_sent || !rumble.set_rumble_state)
        return;
      m_sent = wanted;
      rumble.set_rumble_state(m_port, RETRO_RUMBLE_WEAK, (u16)wanted);
      rumble.set_rumble_state(m_port, RETRO_RUMBLE_STRONG, (u16)wanted);
    }

  private:
    const u8 m_port;
    retro_atomic_int_t m_wanted{};
    int m_sent = 0; /* retro_run only */
  };
  /* A device has a few dozen inputs at most: a joypad 16 buttons, a pointer 20. */
  enum
  {
    MAX_BUTTONS = 32,
    MAX_AXES = 32,
    MAX_MOTORS = 2
  };

  void AddButton(unsigned id, const char* name, unsigned index = 0)
  {
    Button* button = new Button(m_port, m_device, index, id, name);
    if (m_num_buttons < MAX_BUTTONS)
      m_buttons[m_num_buttons++] = button;
    AddInput(button);
  }
  void AddAxis(unsigned id, s16 range, const char* name, unsigned index = 0)
  {
    Axis* axis = new Axis(m_port, m_device, index, id, range, name);
    if (m_num_axes < MAX_AXES)
      m_axes[m_num_axes++] = axis;
    AddInput(axis);
  }
  void AddMotor()
  {
    Motor* motor = new Motor(m_port);
    if (m_num_motors < MAX_MOTORS)
      m_motors[m_num_motors++] = motor;
    AddOutput(motor);
  }

  /* Owned by the base class's input and output lists. */
  Button* m_buttons[MAX_BUTTONS];
  Axis* m_axes[MAX_AXES];
  Motor* m_motors[MAX_MOTORS];
  unsigned m_num_buttons = 0;
  unsigned m_num_axes = 0;
  unsigned m_num_motors = 0;

public:
  Device(unsigned device, unsigned port);
  /* retro_run, after poll_cb: reads every input of this device from the frontend. */
  void Poll()
  {
    unsigned i;
    for (i = 0; i < m_num_buttons; i++)
      m_buttons[i]->Poll();
    for (i = 0; i < m_num_axes; i++)
      m_axes[i]->Poll();
  }
  /* retro_run: hands the frontend the rumble the emulation asked for. */
  void FlushOutputs()
  {
    unsigned i;
    for (i = 0; i < m_num_motors; i++)
      m_motors[i]->Flush();
  }
  ciface::Core::DeviceRemoval UpdateInput() override
  {
    return ciface::Core::DeviceRemoval::Keep;
  }
  const char* GetName() const override { return GetDeviceName(m_device); }
  const char* GetSource() const override { return source; }
  unsigned int GetPort() const { return m_port; }

private:
  unsigned m_device;
  unsigned m_port;
};

Device::Device(unsigned device, unsigned p) : m_device(device), m_port(p)
{
  switch (device)
  {
  case RETRO_DEVICE_JOYPAD:
    AddButton(RETRO_DEVICE_ID_JOYPAD_B, "B");
    AddButton(RETRO_DEVICE_ID_JOYPAD_Y, "Y");
    AddButton(RETRO_DEVICE_ID_JOYPAD_SELECT, "Select");
    AddButton(RETRO_DEVICE_ID_JOYPAD_START, "Start");
    AddButton(RETRO_DEVICE_ID_JOYPAD_UP, "Up");
    AddButton(RETRO_DEVICE_ID_JOYPAD_DOWN, "Down");
    AddButton(RETRO_DEVICE_ID_JOYPAD_LEFT, "Left");
    AddButton(RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right");
    AddButton(RETRO_DEVICE_ID_JOYPAD_A, "A");
    AddButton(RETRO_DEVICE_ID_JOYPAD_X, "X");
    AddButton(RETRO_DEVICE_ID_JOYPAD_L, "L");
    AddButton(RETRO_DEVICE_ID_JOYPAD_R, "R");
    AddButton(RETRO_DEVICE_ID_JOYPAD_L2, "L2");
    AddButton(RETRO_DEVICE_ID_JOYPAD_R2, "R2");
    AddButton(RETRO_DEVICE_ID_JOYPAD_L3, "L3");
    AddButton(RETRO_DEVICE_ID_JOYPAD_R3, "R3");
    AddMotor();
    return;
  case RETRO_DEVICE_ANALOG:
    AddAxis(RETRO_DEVICE_ID_ANALOG_X, -0x8000, "X0-", RETRO_DEVICE_INDEX_ANALOG_LEFT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_X, 0x7FFF, "X0+", RETRO_DEVICE_INDEX_ANALOG_LEFT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_Y, -0x8000, "Y0-", RETRO_DEVICE_INDEX_ANALOG_LEFT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_Y, 0x7FFF, "Y0+", RETRO_DEVICE_INDEX_ANALOG_LEFT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_X, -0x8000, "X1-", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_X, 0x7FFF, "X1+", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_Y, -0x8000, "Y1-", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
    AddAxis(RETRO_DEVICE_ID_ANALOG_Y, 0x7FFF, "Y1+", RETRO_DEVICE_INDEX_ANALOG_RIGHT);
    AddAxis(RETRO_DEVICE_ID_JOYPAD_L2, 0x7FFF, "Trigger0+", RETRO_DEVICE_INDEX_ANALOG_BUTTON);
    AddAxis(RETRO_DEVICE_ID_JOYPAD_R2, 0x7FFF, "Trigger1+", RETRO_DEVICE_INDEX_ANALOG_BUTTON);
    return;
  case RETRO_DEVICE_MOUSE:
    // TODO: handle last poll_cb relative coordinates correctly.
    AddAxis(RETRO_DEVICE_ID_MOUSE_X, -0x8000, "X-");
    AddAxis(RETRO_DEVICE_ID_MOUSE_X, 0x7FFF, "X+");
    AddAxis(RETRO_DEVICE_ID_MOUSE_Y, -0x8000, "Y-");
    AddAxis(RETRO_DEVICE_ID_MOUSE_Y, 0x7FFF, "Y+");
    AddButton(RETRO_DEVICE_ID_MOUSE_LEFT, "Left");
    AddButton(RETRO_DEVICE_ID_MOUSE_RIGHT, "Right");
    AddButton(RETRO_DEVICE_ID_MOUSE_WHEELUP, "WheelUp");
    AddButton(RETRO_DEVICE_ID_MOUSE_WHEELDOWN, "WheelDown");
    AddButton(RETRO_DEVICE_ID_MOUSE_MIDDLE, "Middle");
    AddButton(RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP, "HorizWheelUp");
    AddButton(RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN, "HorizWheelDown");
    AddButton(RETRO_DEVICE_ID_MOUSE_BUTTON_4, "Button4");
    AddButton(RETRO_DEVICE_ID_MOUSE_BUTTON_5, "Button5");
    return;
  case RETRO_DEVICE_POINTER:
    // Four touch indices, one per IR object. Index 0 keeps its old names.
    {
      static const char* const kPressed[] = { "Pressed0", "Pressed1", "Pressed2", "Pressed3" };
      static const char* const kXNeg[]    = { "X0-", "X1-", "X2-", "X3-" };
      static const char* const kXPos[]    = { "X0+", "X1+", "X2+", "X3+" };
      static const char* const kYNeg[]    = { "Y0-", "Y1-", "Y2-", "Y3-" };
      static const char* const kYPos[]    = { "Y0+", "Y1+", "Y2+", "Y3+" };
      for (unsigned i = 0; i < 4; ++i)
      {
        AddButton(RETRO_DEVICE_ID_POINTER_PRESSED, kPressed[i], i);
        AddAxis(RETRO_DEVICE_ID_POINTER_X, -0x8000, kXNeg[i], i);
        AddAxis(RETRO_DEVICE_ID_POINTER_X, 0x7FFF, kXPos[i], i);
        AddAxis(RETRO_DEVICE_ID_POINTER_Y, -0x8000, kYNeg[i], i);
        AddAxis(RETRO_DEVICE_ID_POINTER_Y, 0x7FFF, kYPos[i], i);
      }
    }
    return;
  case RETRO_DEVICE_KEYBOARD:
    return;
  }
}

static void AddDevicesForPort(unsigned port)
{
  g_controller_interface.AddDevice(new Device(RETRO_DEVICE_JOYPAD, port));
  g_controller_interface.AddDevice(new Device(RETRO_DEVICE_ANALOG, port));
  g_controller_interface.AddDevice(new Device(RETRO_DEVICE_MOUSE, port));
  g_controller_interface.AddDevice(new Device(RETRO_DEVICE_POINTER, port));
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
      Config::SetCurrent(Config::MAIN_SLOT_B, ExpansionInterface::EXIDeviceType::Microphone);
  }
  else
  {
    WARN_LOG(BOOT, "Microphone interface NOT available");
  }

  g_controller_interface.Initialize();
  g_controller_interface.AddDevice(new Device(RETRO_DEVICE_KEYBOARD, 0));

  GCAdapter::Init();
  Pad::Initialize();
  Pad::InitializeGBA();
  Keyboard::Initialize();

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

  if (Core::System::GetInstance().IsWii() && !Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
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
  if (Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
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
        sensor_enabled[i][SENSOR_ACCELEROMETER] = true;
        sensor_enabled[i][SENSOR_GYRO] = true;
        // At rest until the controller is seen: gravity reads as up.
        g_accel_pos[i][2] = 9.80665;
        INFO_LOG(BOOT, "Sensor interface: Port: %d driven by the right VR controller", i);
      }
      else if (sensor_interface.set_sensor_state)
      {
        sensor_enabled[i][SENSOR_ACCELEROMETER] = sensor_interface.set_sensor_state(i, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
        sensor_enabled[i][SENSOR_GYRO] = sensor_interface.set_sensor_state(i, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);

        INFO_LOG(BOOT, "Sensor interface: Port: %d ACCELEROMETER: %s GYROSCOPE: %s", i,
                 sensor_enabled[i][SENSOR_ACCELEROMETER] ? "true" : "false",
                 sensor_enabled[i][SENSOR_GYRO] ? "true" : "false");
      }

      if (sensor_enabled[i][SENSOR_ACCELEROMETER] || sensor_enabled[i][SENSOR_GYRO])
      {
        SensorDevice* const sensor = new SensorDevice(i);
        sensor->RegisterAll();
        g_controller_interface.AddDevice(sensor);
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
  sensor_enabled[port][SENSOR_ACCELEROMETER] = sensor_interface.set_sensor_state(port, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
  sensor_enabled[port][SENSOR_GYRO] = sensor_interface.set_sensor_state(port, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);
  if ((sensor_enabled[port][SENSOR_ACCELEROMETER] || sensor_enabled[port][SENSOR_GYRO]) && !s_sensor_registered[port])
  {
    SensorDevice* const sensor = new SensorDevice(port);
    sensor->RegisterAll();
    g_controller_interface.AddDevice(sensor);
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
  GCAdapter::ResetRumble();
#endif
  for (int i = 0; i < port_max; ++i)
  {
    Pad::ResetRumble(i);

    // Was crossed over and hardcoded to port 0, leaving sensors running.
    // A port driven by a VR controller never turned the frontend's sensors on.
    if (!UsesVRMotion(i))
    {
      if (sensor_enabled[i][SENSOR_ACCELEROMETER])
        sensor_interface.set_sensor_state(i, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);

      if (sensor_enabled[i][SENSOR_GYRO])
        sensor_interface.set_sensor_state(i, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
    }

    sensor_enabled[i][SENSOR_ACCELEROMETER] = false;
    sensor_enabled[i][SENSOR_GYRO] = false;
  }
  s_vr_motion = false;

  s_ports_ready = false;
  Keyboard::Shutdown();
  Pad::Shutdown();
  g_controller_interface.Shutdown();

  rumble.set_rumble_state = nullptr;
}

bool UsesVRMotion(unsigned port)
{
  return s_vr_motion && port == 0;
}

/* The part of a reading on one side of zero: 0 for the other side, and for NaN. */
static float PositivePart(float x)
{
  return x > 0.0f ? x : 0.0f;
}

void SetVRMotion(unsigned port, const float accel[3], const float gyro[3], const float point[2])
{
  for (int i = 0; i < 3; i++)
  {
    g_accel_pos[port][i] = PositivePart(accel[i]);
    g_accel_neg[port][i] = PositivePart(-accel[i]);
    g_gyro_pos[port][i] = PositivePart(gyro[i]);
    g_gyro_neg[port][i] = PositivePart(-gyro[i]);
  }
  g_point[port][0] = PositivePart(point[0]);
  g_point[port][1] = PositivePart(-point[0]);
  g_point[port][2] = PositivePart(-point[1]);
  g_point[port][3] = PositivePart(point[1]);
}

void UpdateAccelerometer(unsigned port)
{
  if (!sensor_enabled[port][SENSOR_ACCELEROMETER] || !sensor_interface.get_sensor_input ||
      UsesVRMotion(port))
    return;

  static const float G = 9.80665f;

  // read raw sensor values
  float ax = sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_X) * G;
  float ay = sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Y) * G;
  float az = sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Z) * G;

  // Collapsed, so a sideways remote with the dongle fitted still rotates.
  if (wiimote_base_device(input_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
  {
    float rx = -ay;   // rotate 90° clockwise
    float ry =  ax;
    ax = rx;
    ay = ry;
  }

  // write rotated values
  g_accel_pos[port][0] = PositivePart(ax);
  g_accel_neg[port][0] = PositivePart(-ax);

  g_accel_pos[port][1] = PositivePart(ay);
  g_accel_neg[port][1] = PositivePart(-ay);

  g_accel_pos[port][2] = PositivePart(az);
  g_accel_neg[port][2] = PositivePart(-az);
}

void UpdateGyro(unsigned port)
{
  if (!sensor_enabled[port][SENSOR_GYRO] || !sensor_interface.get_sensor_input ||
      UsesVRMotion(port))
    return;

  // rad/s about the remote's own axes: +X left, +Y back, +Z up.
  float gx = sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_X);
  float gy = sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Y);
  float gz = sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Z);

  if (wiimote_base_device(input_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
  {
    float rx = -gy;   // rotate 90° clockwise
    float ry =  gx;
    gx = rx;
    gy = ry;
  }

  // Split across a one-sided pair; the expression parser clamps negatives away
  // (see SensorDevice::RegisterAll).
  g_gyro_pos[port][0] = PositivePart(gx);
  g_gyro_neg[port][0] = PositivePart(-gx);

  g_gyro_pos[port][1] = PositivePart(gy);
  g_gyro_neg[port][1] = PositivePart(-gy);

  g_gyro_pos[port][2] = PositivePart(gz);
  g_gyro_neg[port][2] = PositivePart(-gz);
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

  UpdateInputDescriptors();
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

static int GetRetroButtonId(const char* name)
{
  static const struct
  {
    const char* name;
    int id;
  } buttons[] = {
      {"A", RETRO_DEVICE_ID_JOYPAD_A},          {"B", RETRO_DEVICE_ID_JOYPAD_B},
      {"X", RETRO_DEVICE_ID_JOYPAD_X},          {"Y", RETRO_DEVICE_ID_JOYPAD_Y},
      {"L", RETRO_DEVICE_ID_JOYPAD_L2},         {"R", RETRO_DEVICE_ID_JOYPAD_R2},
      {"L2", RETRO_DEVICE_ID_JOYPAD_L},         {"R2", RETRO_DEVICE_ID_JOYPAD_R},
      {"L3", RETRO_DEVICE_ID_JOYPAD_L3},        {"R3", RETRO_DEVICE_ID_JOYPAD_R3},
      {"Start", RETRO_DEVICE_ID_JOYPAD_START},  {"Select", RETRO_DEVICE_ID_JOYPAD_SELECT},
  };
  unsigned i;
  for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++)
  {
    if (!strcmp(name, buttons[i].name))
      return buttons[i].id;
  }
  return -1;
}

/* Frontend thread: each libretro device reads its inputs, or flushes its outputs. */
static void PollDevice(ciface::Core::Device* device, void*)
{
  Device* const libretro_device = dynamic_cast<Device*>(device);
  if (libretro_device)
    libretro_device->Poll();
}

static void FlushDevice(ciface::Core::Device* device, void*)
{
  Device* const libretro_device = dynamic_cast<Device*>(device);
  if (libretro_device)
    libretro_device->FlushOutputs();
}

void FlushOutputs()
{
  g_controller_interface.ForEachDevice(FlushDevice, nullptr);
}

void Update()
{
  if (poll_cb)
    poll_cb();
  /* Every input the emulation may read this frame, read now: the frontend is only ever called
   * from its own thread, inside retro_run. */
  if (input_cb)
    g_controller_interface.ForEachDevice(PollDevice, nullptr);
#ifdef __ANDROID__
  /* Android doesn't support input polling on all threads by default
   * this will force the poll for this frame to happen in the main thread
   * in case the frontend is doing late-polling */
  if (input_cb)
    input_cb(0, 0, 0, 0);
#endif

  for (int i = 0; i < port_max; ++i)
  {
    UpdateAccelerometer(i);
    UpdateGyro(i);
  }

  auto& system = Core::System::GetInstance();
  bool gcMicEnable = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf_gc::ENABLE_GAMECUBE_MIC);

  if (!system.IsWii() && Libretro::Input::g_has_microphone_support && gcMicEnable)
  {
    const int micButtonId = GetRetroButtonId(Libretro::Options::GetCached<const char*>(
        Libretro::Options::sysconf_gc::HOTKEY_ACTIVATE_MICROPHONE, ""));

    for (int i = 0; i < 4; i++)
    {
      g_gc_mic_button[i] = (micButtonId >= 0) ?
        (input_cb(i, RETRO_DEVICE_JOYPAD, 0, micButtonId) != 0) : false;
    }
  }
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
static void BindAim(ControllerEmu::ControlGroup* group, int index, const char* expr,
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
  device = wiimote_base_device(device);

  if (!f.any() || device == RETRO_DEVICE_REAL_WIIMOTE || device == RETRO_DEVICE_WIIMOTE_CC ||
    device == RETRO_DEVICE_WIIMOTE_CC_PRO)
    return;

  auto& system = Core::System::GetInstance();
  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);

  if (((!system.IsWii() || !altGCPorts) && port > 3) || port > 7)
    return;

  WiimoteEmu::Wiimote* wm = (WiimoteEmu::Wiimote*)Wiimote::GetConfig()->GetController(port);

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
      wmIR->numeric_settings[1]->SetValue(irCenter);  // IR Vertical Offset
    }

    if (f.irYaw)
    {
      const int irWidth = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_YAW);
      wmIR->numeric_settings[2]->SetValue(irWidth);  // IR Total Yaw
    }

    if (f.irPitch)
    {
      const int irHeight = Libretro::Options::GetCached<int>(Libretro::Options::wiimote::IR_PITCH);
      wmIR->numeric_settings[3]->SetValue(irHeight);  // IR Total Pitch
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
      const bool vr_aim = Libretro::Input::UsesVRMotion(port) && irMode != 0;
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

        wmIR->numeric_settings[4]->SetValue(irMode == 0);  // Relative input
        wmIR->numeric_settings[5]->SetValue(!vr_aim);      // Auto hide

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
        wmIR->numeric_settings[4]->SetValue(false);  // Relative input
        wmIR->numeric_settings[5]->SetValue(false);  // Auto hide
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
      wmIR->numeric_settings[0]->SetValue(irDeadzone);  // IR DeadZone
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
      wmIRPass->enabled.SetValue(passthrough);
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
    wmSwing->numeric_settings[0]->SetValue(swingAngle);  // Swing/Angle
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
    wm->UpdateReferences(g_controller_interface);

    bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
    if (!saveOrLoad)
      ::Wiimote::GetConfig()->SaveConfig();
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
    GCPad* gcPad = (GCPad*)Pad::GetConfig()->GetController(port > 3 ? port - 4 : port);
    ControllerEmu::ControlGroup* gcMic = gcPad->GetGroup(PadGroup::Mic);
    const char* gcMicButton = Libretro::Options::GetCached<const char*>(
        Libretro::Options::sysconf_gc::HOTKEY_ACTIVATE_MICROPHONE, "");

    if (*gcMicButton)
      gcMic->SetControlExpression(0, gcMicButton);
  }
}

}  // namespace Input
}  // namespace Libretro

void retro_set_input_poll(retro_input_poll_t cb)
{
  Libretro::Input::poll_cb = cb;
  gbp_hle_set_input_poll(cb);
}

void retro_set_input_state(retro_input_state_t cb)
{
  Libretro::Input::input_cb = cb;
  gbp_hle_set_input_state(cb);
}

/// The device the Wiimote device option puts on a Wii port, or the frontend's
/// choice when the option leaves it to each port.
static unsigned wii_port_device(unsigned device, bool altGCPorts)
{
  static const struct
  {
    const char* name;
    unsigned id;
  } devices[] = {
      {"upright", RETRO_DEVICE_WIIMOTE},
      {"sideways", RETRO_DEVICE_WIIMOTE_SW},
      {"nunchuk", RETRO_DEVICE_WIIMOTE_NC},
      {"classic", RETRO_DEVICE_WIIMOTE_CC},
      {"classic_pro", RETRO_DEVICE_WIIMOTE_CC_PRO},
      {"motionplus", RETRO_DEVICE_WIIMOTE_MP},
      {"motionplus_sideways", RETRO_DEVICE_WIIMOTE_MP_SW},
      {"motionplus_nunchuk", RETRO_DEVICE_WIIMOTE_MP_NC},
      {"motionplus_classic", RETRO_DEVICE_WIIMOTE_MP_CC},
      {"motionplus_classic_pro", RETRO_DEVICE_WIIMOTE_MP_CC_PRO},
      {"real", RETRO_DEVICE_REAL_WIIMOTE},
      {"gamecube", RETRO_DEVICE_GC_ON_WII},
  };

  const char* choice =
      Libretro::Options::GetCached<const char*>(Libretro::Options::wiimote::DEFAULT_DEVICE, "");
  unsigned i;

  for (i = 0; i < sizeof(devices) / sizeof(devices[0]); i++)
  {
    // With the alternative GC ports, GameCube controllers have ports 5-8 to themselves.
    if (!strcmp(choice, devices[i].name) && !(devices[i].id == RETRO_DEVICE_GC_ON_WII && altGCPorts))
      return devices[i].id;
  }

  return device;
}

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
      !Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    device = wii_port_device(device, altGCPorts);

  Libretro::Input::input_types[port] = device;

  if (device == RETRO_DEVICE_NONE)
  {
    if (system.IsWii() && port < 4)
    {
      Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::None);
      WiimoteCommon::OnSourceChanged(port, WiimoteSource::None);
    }

    if (!system.IsWii() || !altGCPorts)
    {
      Config::SetBaseOrCurrent(Config::GetInfoForSIDevice(port), SerialInterface::SIDEVICE_NONE);
    }
    else if (port > 3)
    {
      Config::SetBaseOrCurrent(Config::GetInfoForSIDevice(port - 4), SerialInterface::SIDEVICE_NONE);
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
  else if (!Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    retro_set_controller_port_device_wii(port, device);
  }
}

/* Every port's descriptors and the terminator: eight ports, none with more than 32. */
enum
{
  ALL_DESCS_MAX = 8 * 32 + 1
};
static retro_input_descriptor s_all_descs[ALL_DESCS_MAX];

void UpdateInputDescriptors()
{
  auto& system = Core::System::GetInstance();
  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);
  unsigned count = 0;

  int port_max = (system.IsWii() && altGCPorts) ? 8 : 4;

  for (int i = 0; i < port_max; i++)
  {
    retro_input_descriptor* desc;

    // The dongle adds no buttons, so a MotionPlus id wants its twin's descriptors.
    switch (wiimote_base_device(Libretro::Input::input_types[i]))
    {
    case RETRO_DEVICE_WIIMOTE_SW:
      desc = Libretro::Input::descWiimoteSideways;
      break;

    case RETRO_DEVICE_WIIMOTE_NC:
      desc = Libretro::Input::descWiimoteNunchuk;
      break;

    case RETRO_DEVICE_WIIMOTE_CC:
      desc = Libretro::Input::descWiimoteCC;
      break;

    case RETRO_DEVICE_WIIMOTE_CC_PRO:
      desc = Libretro::Input::descWiimoteCCPro;
      break;

    case RETRO_DEVICE_REAL_WIIMOTE:
    case RETRO_DEVICE_NONE:
      continue;

    case RETRO_DEVICE_GC_ON_WII:
      desc = Libretro::Input::descGC;
      break;

    case RETRO_DEVICE_GBA:
      desc = Libretro::Input::descGBA;
      break;

    default:
      if (!system.IsWii() || i > 3)
      {
        desc = Libretro::Input::descGC;
      }
      else
      {
        desc = Libretro::Input::descWiimote;
      }
      break;
    }

    for (int j = 0; desc[j].description != NULL && count < ALL_DESCS_MAX - 1; j++)
    {
      s_all_descs[count] = desc[j];
      s_all_descs[count].port = i;
      count++;
    }
  }

  memset(&s_all_descs[count], 0, sizeof(s_all_descs[count]));

  if(!Libretro::environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, s_all_descs))
  {
    WARN_LOG(COMMON, "RetroArch does not support RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS.");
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
      (WiimoteEmu::Wiimote*)Wiimote::GetConfig()->GetController(port);

  // Rebuild devJoypad here so SetDefaultDevice is always called inside this
  // function, before UpdateReferences, regardless of which load path fires.
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");

  const std::string profile_directory = ::Wiimote::GetConfig()->GetUserProfileDirectoryPath();
  char profile_key[64];
  snprintf(profile_key, sizeof(profile_key), "%sProfile%u", ::Wiimote::GetConfig()->GetProfileKey(),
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
    const auto profiles = InputProfile::GetProfilesFromSetting(profile_setting, profile_directory);
    ini_data_free(&game_ini);
    if (!profiles.empty())
    {
      ini_data profile_ini;
      ini_data_init(&profile_ini);
      if (ini_data_load(&profile_ini, profiles[0].c_str(), false))
      {
        wm->LoadConfig(ini_data_section_make_named(&profile_ini, "Profile"));
        ini_data_free(&profile_ini);
        wm->SetDefaultDevice(devJoypad);
        wm->UpdateReferences(g_controller_interface);
        refresh_all_wiimote_flags(port, device);
        ::Wiimote::GetConfig()->SaveConfig();
        return wm;  // Per-game profile loaded
      }
      ini_data_free(&profile_ini);
    }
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
      wm->UpdateReferences(g_controller_interface);
      refresh_all_wiimote_flags(port, device);
      ::Wiimote::GetConfig()->SaveConfig();
      return wm;  // WiimoteNew.ini loaded
    }
  }
  ini_data_free(&wiimote_new_ini);

  return nullptr;  // nothing found, applies hard-coded defaults
}

// returns retropad_expr on its own, with additional mouse bindings
/* Sets control index of group to the RetroPad button, or that or the mouse's button when the
 * default mouse bindings are on. */
static void BindMouse(ControllerEmu::ControlGroup* group, int index, const char* retropad,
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

  Config::SetBaseOrCurrent(Config::GetInfoForSIDevice(port > 3 ? port - 4 : port),
    system.IsTriforce() ? SerialInterface::SIDEVICE_AM_BASEBOARD : SerialInterface::SIDEVICE_GC_CONTROLLER);

  GCPad* gcPad = (GCPad*)Pad::GetConfig()->GetController(port > 3 ? port - 4 : port);
  // load an empty inifile section, clears everything
  {
    ini_section sec;
    ini_section_init(&sec);
    gcPad->LoadConfig(&sec);
    ini_section_clear(&sec);
  }
  gcPad->SetDefaultDevice(devJoypad);

  ControllerEmu::ControlGroup* gcButtons = gcPad->GetGroup(PadGroup::Buttons);
  ControllerEmu::ControlGroup* gcMainStick = gcPad->GetGroup(PadGroup::MainStick);
  ControllerEmu::ControlGroup* gcCStick = gcPad->GetGroup(PadGroup::CStick);
  ControllerEmu::ControlGroup* gcDPad = gcPad->GetGroup(PadGroup::DPad);
  ControllerEmu::ControlGroup* gcTriggers = gcPad->GetGroup(PadGroup::Triggers);
  ControllerEmu::ControlGroup* gcRumble = gcPad->GetGroup(PadGroup::Rumble);
  ControllerEmu::ControlGroup* gcOptions = gcPad->GetGroup(PadGroup::Options);
  ControllerEmu::ControlGroup* gcTriforce = gcPad->GetGroup(PadGroup::Triforce);

  if (Libretro::Input::g_has_microphone_support)
  {
    WiimoteUpdateFlags f;
    f.gcMicBtn = true;
    Libretro::Input::UpdateGCMappings(f, port, device);
  }

  gcButtons->SetControlExpression(0, "A");                          // A
  gcButtons->SetControlExpression(1, "B");                          // B
  gcButtons->SetControlExpression(2, "X");                          // X
  gcButtons->SetControlExpression(3, "Y");                          // Y
  gcButtons->SetControlExpression(4, "R");                          // Z
  gcButtons->SetControlExpression(5, "Start");                      // Start
  Libretro::Input::Bind(gcMainStick, 0, "`%s:Y0-`", devAnalog);  // Up
  Libretro::Input::Bind(gcMainStick, 1, "`%s:Y0+`", devAnalog);  // Down
  Libretro::Input::Bind(gcMainStick, 2, "`%s:X0-`", devAnalog);  // Left
  Libretro::Input::Bind(gcMainStick, 3, "`%s:X0+`", devAnalog);  // Right
  Libretro::Input::Bind(gcCStick, 0, "`%s:Y1-`", devAnalog);     // Up
  Libretro::Input::Bind(gcCStick, 1, "`%s:Y1+`", devAnalog);     // Down
  Libretro::Input::Bind(gcCStick, 2, "`%s:X1-`", devAnalog);     // Left
  Libretro::Input::Bind(gcCStick, 3, "`%s:X1+`", devAnalog);     // Right
  gcDPad->SetControlExpression(0, "Up");                            // Up
  gcDPad->SetControlExpression(1, "Down");                          // Down
  gcDPad->SetControlExpression(2, "Left");                          // Left
  gcDPad->SetControlExpression(3, "Right");                         // Right
  Libretro::Input::Bind(gcTriggers, 0, "`%s:Trigger0+`|(L2&!`%s:Trigger0+`)", devAnalog,
                        devAnalog);  // L-trigger Full Press
  Libretro::Input::Bind(gcTriggers, 1, "`%s:Trigger1+`|(R2&!`%s:Trigger1+`)", devAnalog,
                        devAnalog);                                        // R-trigger Full Press
  Libretro::Input::Bind(gcTriggers, 2, "`%s:Trigger0+`|L3", devAnalog);  // L-trigger Soft Press
  Libretro::Input::Bind(gcTriggers, 3, "`%s:Trigger1+`|R3", devAnalog);  // R-trigger Soft Press
  gcTriforce->SetControlExpression(0, "L");  // Test
  gcTriforce->SetControlExpression(1, "L3&R3"); // Service
  gcTriforce->SetControlExpression(2, "Select"); // Coin

  bool enableRumble = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ENABLE_RUMBLE);
  if (enableRumble)
    gcRumble->SetControlExpression(0, "Rumble");
  gcOptions->numeric_settings[0]->SetValue(true);  // Always Connected

  gcPad->UpdateReferences(g_controller_interface);

  bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
  if (!saveOrLoad)
    return Pad::GetConfig()->SaveConfig();
}

/* The emulated GBA on the link cable: its buttons on the port's RetroPad. */
static void retro_set_controller_port_device_gba(unsigned port)
{
  char devJoypad[Libretro::Input::DEVICE_NAME_SIZE];
  GBAPad* gbaPad;
  ControllerEmu::ControlGroup* gbaButtons;
  ControllerEmu::ControlGroup* gbaDPad;
  ini_section sec;

  /* the SI puts the GBA on the port on the CPU thread, as it polls */
  Config::SetBaseOrCurrent(Config::GetInfoForSIDevice(port),
                           SerialInterface::SIDEVICE_GC_GBA_EMULATED);

  Libretro::Input::QualifiedName(devJoypad, port, "Joypad");
  gbaPad = (GBAPad*)Pad::GetGBAConfig()->GetController(port);
  // load an empty inifile section, clears everything
  ini_section_init(&sec);
  gbaPad->LoadConfig(&sec);
  ini_section_clear(&sec);
  gbaPad->SetDefaultDevice(devJoypad);

  gbaButtons = gbaPad->GetGroup(GBAPadGroup::Buttons);
  gbaDPad = gbaPad->GetGroup(GBAPadGroup::DPad);
  gbaButtons->SetControlExpression(0, "B");       // B
  gbaButtons->SetControlExpression(1, "A");       // A
  gbaButtons->SetControlExpression(2, "L2");      // L, the RetroPad's L
  gbaButtons->SetControlExpression(3, "R2");      // R, the RetroPad's R
  gbaButtons->SetControlExpression(4, "Select");  // Select
  gbaButtons->SetControlExpression(5, "Start");   // Start
  gbaDPad->SetControlExpression(0, "Up");
  gbaDPad->SetControlExpression(1, "Down");
  gbaDPad->SetControlExpression(2, "Left");
  gbaDPad->SetControlExpression(3, "Right");

  gbaPad->UpdateReferences(g_controller_interface);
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
  const bool wantMotionPlus = wiimote_has_motion_plus(device);
  device = wiimote_base_device(device);

  if (Wiimote::GetConfig()->ControllersNeedToBeCreated())
  {
    WARN_LOG(COMMON, "No controllers have been created yet");
    return;
  }

  if (!Libretro::Input::s_sensor_init_pending && !Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    Libretro::Input::RefreshSensors(port);

  bool altGCPorts = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ALT_GC_PORTS_ON_WII);
  if (!altGCPorts) // Disconnect GC controller to avoid conflict with Wii device
  {
    Config::SetBaseOrCurrent(Config::GetInfoForSIDevice(port), SerialInterface::SIDEVICE_NONE);
  }

  WiimoteEmu::Wiimote* wm = load_saved_controller_config(port, device);

  // defaults already found, so don't overwrite
  if (wm)
    return;

  // nothing found — start fresh and apply hard-coded defaults
  wm = (WiimoteEmu::Wiimote*)Wiimote::GetConfig()->GetController(port);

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
    ControllerEmu::ControlGroup* ccButtons = wm->GetClassicGroup(ClassicGroup::Buttons);
    ControllerEmu::ControlGroup* ccTriggers = wm->GetClassicGroup(ClassicGroup::Triggers);
    ControllerEmu::ControlGroup* ccDpad = wm->GetClassicGroup(ClassicGroup::DPad);
    ControllerEmu::ControlGroup* ccLeftStick = wm->GetClassicGroup(ClassicGroup::LeftStick);
    ControllerEmu::ControlGroup* ccRightStick = wm->GetClassicGroup(ClassicGroup::RightStick);

    ccButtons->SetControlExpression(0, "A");                               // A
    ccButtons->SetControlExpression(1, "B");                               // B
    ccButtons->SetControlExpression(2, "X");                               // X
    ccButtons->SetControlExpression(3, "Y");                               // Y
    ccButtons->SetControlExpression(6, "Select");                          // -
    ccButtons->SetControlExpression(7, "Start");                           // +
    ccButtons->SetControlExpression(8, "R3");                              // Home
    if (device == RETRO_DEVICE_WIIMOTE_CC)
    {
      ccButtons->SetControlExpression(4, "L");                               // ZL
      ccButtons->SetControlExpression(5, "R");                               // ZR
      Libretro::Input::Bind(ccTriggers, 0, "`%s:Trigger0+`", devAnalog);  // L-trigger
      Libretro::Input::Bind(ccTriggers, 1, "`%s:Trigger1+`", devAnalog);  // R-trigger
      Libretro::Input::Bind(ccTriggers, 2, "`%s:Trigger0+`", devAnalog);  // L-trigger Analog
      Libretro::Input::Bind(ccTriggers, 3, "`%s:Trigger1+`", devAnalog);  // R-trigger Analog
    }
    else // Classic Controller Pro doesn't have analog triggers and L/R should be swapped with ZL/ZR
    {
      ccButtons->SetControlExpression(4, "L2"); // ZL
      ccButtons->SetControlExpression(5, "R2"); // ZR
      ccTriggers->SetControlExpression(0, "L"); // L
      ccTriggers->SetControlExpression(1, "R"); // R
    }

    ccDpad->SetControlExpression(0, "Up");    // Up
    ccDpad->SetControlExpression(1, "Down");  // Down
    ccDpad->SetControlExpression(2, "Left");  // Left
    ccDpad->SetControlExpression(3, "Right"); // Right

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
      ControllerEmu::ControlGroup* ncButtons = wm->GetNunchukGroup(NunchukGroup::Buttons);
      ControllerEmu::ControlGroup* ncStick = wm->GetNunchukGroup(NunchukGroup::Stick);
      ControllerEmu::ControlGroup* ncShake = wm->GetNunchukGroup(NunchukGroup::Shake);
      ncButtons->SetControlExpression(0, "X");                             // C
      ncButtons->SetControlExpression(1, "Y");                             // Z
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

      if (Libretro::Input::sensor_enabled[port][SENSOR_ACCELEROMETER] ||
          Libretro::Input::sensor_enabled[port][SENSOR_GYRO])
      {
        char devSensor[Libretro::Input::DEVICE_NAME_SIZE];
        Libretro::Input::QualifiedName(devSensor, port, "Sensor");

        if (Libretro::Input::sensor_enabled[port][SENSOR_ACCELEROMETER])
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
        if (Libretro::Input::sensor_enabled[port][SENSOR_GYRO])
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
    wmExtension->numeric_settings[0]->SetValue(wantMotionPlus);

  wmOptions->numeric_settings[0]->SetValue(0);      // Speaker Pan [-100, 100]
  wmOptions->numeric_settings[1]->SetValue(95);     // Battery [0, 100]
  wmOptions->numeric_settings[2]->SetValue(false);  // Upright Wiimote
  wmOptions->numeric_settings[3]->SetValue(false);  // Sideways Wiimote

  ControllerEmu::ControlGroup* wmRumble = wm->GetWiimoteGroup(WiimoteEmu::WiimoteGroup::Rumble);
  bool enableRumble = Libretro::Options::GetCached<bool>(Libretro::Options::sysconf::ENABLE_RUMBLE);
  if (enableRumble)
    wmRumble->SetControlExpression(0, "Rumble");

  switch (device)
  {
  case RETRO_DEVICE_WIIMOTE:
    wmExtension->SetSelectedAttachment(ExtensionNumber::NONE);
    Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::Emulated);
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_SW:
    wmExtension->SetSelectedAttachment(ExtensionNumber::NONE);
    wmOptions->numeric_settings[3]->SetValue(true);  // Sideways Wiimote
    Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::Emulated);
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_NC:
    wmExtension->SetSelectedAttachment(ExtensionNumber::NUNCHUK);
    Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::Emulated);
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_WIIMOTE_CC:
  case RETRO_DEVICE_WIIMOTE_CC_PRO:
    wmExtension->SetSelectedAttachment(ExtensionNumber::CLASSIC);
    Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::Emulated);
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Emulated);
    break;

  case RETRO_DEVICE_REAL_WIIMOTE:
    Config::SetBaseOrCurrent(Config::GetInfoForWiimoteSource(port), WiimoteSource::Real);
    WiimoteCommon::OnSourceChanged(port, WiimoteSource::Real);
    break;
  }

  wm->UpdateReferences(g_controller_interface);
  bool saveOrLoad = Libretro::Options::GetCached<bool>(Libretro::Options::retroarch_core::SAVE_LOAD_SETTINGS);
  if (!saveOrLoad)
    ::Wiimote::GetConfig()->SaveConfig();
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
    if (mic && Config::Get(Config::GetInfoForEXIDevice(ExpansionInterface::Slot::B))
      == ExpansionInterface::EXIDeviceType::Microphone)
    {
      auto* gc_mic = static_cast<ExpansionInterface::CEXIMic*>(mic);
      gc_mic->PollLibretroMic();
    }
  }
}

bool libretro_input_uses_vr_motion(unsigned port)
{
  return Libretro::Input::UsesVRMotion(port);
}

void libretro_input_set_vr_motion(unsigned port, const float accel[3], const float gyro[3],
                                  const float point[2])
{
  Libretro::Input::SetVRMotion(port, accel, gyro, point);
}
