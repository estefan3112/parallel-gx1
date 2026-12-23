// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include "Common/CommonTypes.h"

struct pointer_wrap;
namespace Core
{
class System;
}
typedef struct system_timers system_timers_t;

namespace SerialInterface
{
// Devices can reply with these
constexpr u32 SI_ERROR_NO_RESPONSE = 0x0008;  // Nothing is attached
constexpr u32 SI_ERROR_UNKNOWN = 0x0040;      // Unknown device is attached
constexpr u32 SI_ERROR_BUSY = 0x0080;         // Still detecting

// Device types
constexpr u32 SI_TYPE_MASK = 0x18000000;  // ???
constexpr u32 SI_TYPE_GC = 0x08000000;

// GC Controller types
constexpr u32 SI_GC_NOMOTOR = 0x20000000;  // No rumble motor
constexpr u32 SI_GC_STANDARD = 0x01000000;

// SI Device IDs for emulator use
enum TSIDevices : u32
{
  SI_NONE = SI_ERROR_NO_RESPONSE,
  SI_N64_MIC = 0x00010000,
  SI_N64_KEYBOARD = 0x00020000,
  SI_N64_MOUSE = 0x02000000,
  SI_N64_CONTROLLER = 0x05000000,
  SI_GBA = 0x00040000,
  SI_GC_CONTROLLER = (SI_TYPE_GC | SI_GC_STANDARD),
  SI_GC_KEYBOARD = (SI_TYPE_GC | 0x00200000),
  SI_GC_STEERING =
      SI_TYPE_GC,  // (shuffle2)I think the "chainsaw" is the same (Or else it's just standard)
  SI_DANCEMAT = (SI_TYPE_GC | SI_GC_STANDARD | 0x00000300),
  SI_AM_BASEBOARD = 0x10110800  // gets ORd with dipswitch state
};

// Commands
enum class EBufferCommands : u8
{
  CMD_STATUS = 0x00,
  CMD_READ_GBA = 0x14,
  CMD_WRITE_GBA = 0x15,
  CMD_SET_GAME_ID = 0x1d,
  CMD_DIRECT = 0x40,
  CMD_ORIGIN = 0x41,
  CMD_RECALIBRATE = 0x42,
  CMD_DIRECT_KB = 0x54,
  CMD_AM_BASEBOARD = 0x70,
  CMD_RESET = 0xFF
};

enum class EDirectCommands : u8
{
  CMD_FORCE = 0x30,
  CMD_WRITE = 0x40,
  CMD_POLL = 0x54
};

union UCommand
{
  u32 hex = 0;
  struct
  {
    u32 parameter1 : 8;
    u32 parameter2 : 8;
    u32 command : 8;
    u32 : 8;
  };
  UCommand() = default;
  UCommand(u32 value) : hex{value} {}
};

// For configuration use, since some devices can have the same SI Device ID
enum SIDevices : int
{
  SIDEVICE_NONE,
  SIDEVICE_N64_MIC,
  SIDEVICE_N64_KEYBOARD,
  SIDEVICE_N64_MOUSE,
  SIDEVICE_N64_CONTROLLER,
  SIDEVICE_GC_GBA,
  SIDEVICE_GC_CONTROLLER,
  SIDEVICE_GC_KEYBOARD,
  SIDEVICE_GC_STEERING,
  SIDEVICE_DANCEMAT,
  SIDEVICE_GC_TARUKONGA,
  SIDEVICE_AM_BASEBOARD,
  SIDEVICE_WIIU_ADAPTER,
  SIDEVICE_GC_GBA_EMULATED,
  // Not a valid device. Used for checking whether enum values are valid.
  SIDEVICE_COUNT,
};

enum class DataResponse
{
  NoData,
  Success,
  ErrorNoResponse,
};

// The class a device is, which its calls branch on
enum class SIDeviceClass : u8
{
  Null,
  GCController,
  TaruKonga,
  GCAdapter,
  DanceMat,
  GCSteeringWheel,
  GBA,
  GBAEmu,
  Keyboard,
  AMBaseboard,
};

class ISIDevice
{
public:
  ISIDevice(const ISIDevice&) = delete;
  ISIDevice& operator=(const ISIDevice&) = delete;

  int GetDeviceNumber() const;
  SIDevices GetDeviceType() const;

  // These branch to the device this is.

  // Run the SI Buffer
  // Return value:
  //  positive: The response length.
  //  0: Response not ready, we will try again `TransferInterval()` cycles later.
  //  -1: No response.
  int RunBuffer(u8* buffer, int request_length);

  int TransferInterval();

  DataResponse GetData(u32& hi, u32& low);

  // Send a command directly (no detour per buffer)
  void SendCommand(u32 command, u8 poll);

  // Savestate support
  void DoState(struct pointer_wrap* p);

  // Schedulable event
  void OnEvent(u64 userdata, s64 cycles_late);

  const SIDeviceClass device_class;

protected:
  ISIDevice(Core::System& system, SIDeviceClass device_class, SIDevices device_type,
            int device_number);
  ~ISIDevice();

  // What a device that has no call of its own does
  int RunBufferDefault(u8* buffer, int request_length);
  int TransferIntervalDefault() { return 0; }
  void DoStateDefault(struct pointer_wrap*) {}
  void OnEventDefault(u64, s64) {}

  // Only the three high bytes of `si_device_id` are used.
  static int CreateStatusResponse(u32 si_device_id, u8* buffer);

  Core::System& m_system;

  int m_device_number;
  SIDevices m_device_type;
};

int SIDevice_GetGBATransferTime(const system_timers_t* timers,
                                EBufferCommands cmd);
bool SIDevice_IsGCController(SIDevices type);

// Made with new; freed with SIDevice_Destroy as the device it is
ISIDevice* SIDevice_Create(Core::System& system, SIDevices device, int port_number);
void SIDevice_Destroy(ISIDevice* device);
}  // namespace SerialInterface
