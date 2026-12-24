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
// Records the field that was run, with so many fields a second
void poll_microphone(double field_rate);

namespace Libretro
{
namespace Input
{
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


