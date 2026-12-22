#pragma once

#include <libretro.h>

#include "DolphinLibretro/InputC.h"

#define NUM_CONTROLLERS_FOR_SENSORS LIBRETRO_INPUT_PORTS

struct WiimoteUpdateFlags
{
    bool irMode        = false;
    bool irOffset      = false; // center
    bool irYaw         = false; // width
    bool irPitch       = false; // height
    bool irDeadzone    = false;
    bool irModifier    = false;
    bool swingModifier = false;
    bool swingAngle    = false;
    bool sideways      = false; // hotkey
    bool upright       = false; // hotkey
    bool rumble        = false;
    bool gcMicBtn      = false;
    bool irPassthrough = false;

    bool any() const {
        return irMode || irOffset || irYaw || irPitch ||
               irDeadzone || irModifier || swingModifier ||
               swingAngle || sideways || rumble || gcMicBtn || irPassthrough;
    }
};

void refresh_all_wiimote_flags(unsigned port, unsigned device);
void poll_microphone();

namespace Libretro
{
namespace Input
{
static const char source[] = "Libretro";
// The C half's sensor readings under the names the devices below use
inline constexpr double (&g_accel_pos)[LIBRETRO_INPUT_PORTS][3] = libretro_input_accel_pos;
inline constexpr double (&g_accel_neg)[LIBRETRO_INPUT_PORTS][3] = libretro_input_accel_neg;
inline constexpr double (&g_gyro_pos)[LIBRETRO_INPUT_PORTS][3] = libretro_input_gyro_pos;
inline constexpr double (&g_gyro_neg)[LIBRETRO_INPUT_PORTS][3] = libretro_input_gyro_neg;
inline constexpr double (&g_point)[LIBRETRO_INPUT_PORTS][4] = libretro_input_point;

void Init();
void InitStage2();
void InitSensors();
void Update();
// From retro_run after the frame: rumble the emulation asked for goes to the frontend.
void FlushOutputs();
void Shutdown();
void ResetControllers(const WiimoteUpdateFlags& f);
void BluetoothPassthroughBind();
void UpdateWiimoteMappings(const WiimoteUpdateFlags& f, unsigned port, unsigned device);
void UpdateGCMappings(const WiimoteUpdateFlags& f, unsigned port, unsigned device);
} // namespace Input
} // namespace Libretro

class SensorDevice : public ciface::Core::Device
{
public:
  explicit SensorDevice(unsigned port) : m_port(port) {}

  const char* GetName() const override { return "Sensor"; }
  const char* GetSource() const override { return Libretro::Input::source; }
  unsigned int GetPort() const { return m_port; }
  ciface::Core::DeviceRemoval UpdateInput() override { return ciface::Core::DeviceRemoval::Keep; }

private:
  class ScalarInput : public ciface::Core::Device::Input
  {
  public:
    ScalarInput(const char* name, const double* slot) : m_name(name), m_slot(slot) {}
    const char* GetName() const override { return m_name; }
    ControlState GetState() const override { return *m_slot; }
  private:
    const char* m_name;
    const double* m_slot;
  };

public:
  /// Each axis is a PAIR of one-sided inputs: ControlExpression clamps a control
  /// to >= 0, so a lone signed input loses half its travel. The IMU groups
  /// subtract one direction from the other, rebuilding the signed value.
  void RegisterAll()
  {
    AddInput(new ScalarInput("GyroX+", &Libretro::Input::g_gyro_pos[m_port][0]));
    AddInput(new ScalarInput("GyroX-", &Libretro::Input::g_gyro_neg[m_port][0]));
    AddInput(new ScalarInput("GyroY+", &Libretro::Input::g_gyro_pos[m_port][1]));
    AddInput(new ScalarInput("GyroY-", &Libretro::Input::g_gyro_neg[m_port][1]));
    AddInput(new ScalarInput("GyroZ+", &Libretro::Input::g_gyro_pos[m_port][2]));
    AddInput(new ScalarInput("GyroZ-", &Libretro::Input::g_gyro_neg[m_port][2]));
    AddInput(new ScalarInput("AccelX+", &Libretro::Input::g_accel_pos[m_port][0]));
    AddInput(new ScalarInput("AccelX-", &Libretro::Input::g_accel_neg[m_port][0]));
    AddInput(new ScalarInput("AccelY+", &Libretro::Input::g_accel_pos[m_port][1]));
    AddInput(new ScalarInput("AccelY-", &Libretro::Input::g_accel_neg[m_port][1]));
    AddInput(new ScalarInput("AccelZ+", &Libretro::Input::g_accel_pos[m_port][2]));
    AddInput(new ScalarInput("AccelZ-", &Libretro::Input::g_accel_neg[m_port][2]));
    AddInput(new ScalarInput("PointRight", &Libretro::Input::g_point[m_port][0]));
    AddInput(new ScalarInput("PointLeft", &Libretro::Input::g_point[m_port][1]));
    AddInput(new ScalarInput("PointDown", &Libretro::Input::g_point[m_port][2]));
    AddInput(new ScalarInput("PointUp", &Libretro::Input::g_point[m_port][3]));
  }

private:
  unsigned m_port;
};

