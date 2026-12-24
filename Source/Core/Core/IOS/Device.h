// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/ReturnCodes.h"

namespace Core
{
class System;
}

namespace IOS::HLE
{
using ReturnCode = ios_return_code_t;

struct Request
{
  u32 address = 0;
  IPCCommandType command = IPC_CMD_OPEN;
  u32 fd = 0;
  Request(Core::System& system, u32 address);
  virtual ~Request() = default;
};

enum OpenMode : s32
{
  IOS_OPEN_NONE = 0,
  IOS_OPEN_READ = 1,
  IOS_OPEN_WRITE = 2,
  IOS_OPEN_RW = (IOS_OPEN_READ | IOS_OPEN_WRITE)
};

struct OpenRequest final : Request
{
  // IOS paths are at most 64 bytes; a longer one, which every device and the FS reject, is kept
  // only up to this length.
  static constexpr u32 MAX_PATH_LENGTH = 255;
  char path[MAX_PATH_LENGTH + 1] = {};
  OpenMode flags = IOS_OPEN_READ;
  // The UID and GID are not part of the IPC request sent from the PPC to the Starlet,
  // but they are set after they reach IOS and are dispatched to the appropriate module.
  u32 uid = 0;
  u16 gid = 0;
  OpenRequest(Core::System& system, u32 address);
};

struct ReadWriteRequest final : Request
{
  u32 buffer = 0;
  u32 size = 0;
  ReadWriteRequest(Core::System& system, u32 address);
};

enum SeekMode : s32
{
  IOS_SEEK_SET = 0,
  IOS_SEEK_CUR = 1,
  IOS_SEEK_END = 2,
};

struct SeekRequest final : Request
{
  u32 offset = 0;
  SeekMode mode = IOS_SEEK_SET;
  SeekRequest(Core::System& system, u32 address);
};

struct IOCtlRequest final : Request
{
  u32 request = 0;
  u32 buffer_in = 0;
  u32 buffer_in_size = 0;
  // Contrary to the name, the output buffer can also be used for input.
  u32 buffer_out = 0;
  u32 buffer_out_size = 0;
  IOCtlRequest(Core::System& system, u32 address);
  void Log(const char* description, int type = COMMON_LOG_IOS, int level = COMMON_LOG_LINFO) const;
  void Dump(Core::System& system, const char* description, int type = COMMON_LOG_IOS,
            int level = COMMON_LOG_LINFO) const;
  void DumpUnknown(Core::System& system, const char* description, int type = COMMON_LOG_IOS,
                   int level = COMMON_LOG_LERROR) const;

private:
  void DumpPrefixed(Core::System& system, const char* prefix, const char* description, int type,
                    int level) const;
};

struct IOCtlVRequest final : Request
{
  struct IOVector
  {
    u32 address = 0;
    u32 size = 0;
  };

  /* The most vectors of each kind a request keeps: far more than any IOS call takes */
  static constexpr u32 MAX_VECTORS = 32;

  /* A request's vectors of one kind, kept in the request: nothing is allocated for them */
  struct IOVectors
  {
    IOVector items[MAX_VECTORS];
    u32 count = 0;

    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    const IOVector& operator[](size_t i) const { return items[i]; }
    IOVector& operator[](size_t i) { return items[i]; }
    /* the vector at @i; one past the end is a request the call does not expect, logged and read
     * as an empty vector */
    const IOVector& at(size_t i) const;
    const IOVector* begin() const { return items; }
    const IOVector* end() const { return items + count; }
  };

  u32 request = 0;
  // In vectors are *mostly* used for input buffers. Sometimes they are also used as
  // output buffers (notably in the network code).
  // IO vectors are *mostly* used for output buffers. However, as indicated in the name,
  // they're also used as input buffers.
  // So both of them are technically IO vectors. But we're keeping them separated because
  // merging them into a single list would make using the first out vector more complicated.
  IOVectors in_vectors;
  IOVectors io_vectors;

  /// Returns the specified vector or nullptr if the index is out of bounds.
  const IOVector* GetVector(size_t index) const;

  IOCtlVRequest(Core::System& system, u32 address);
  bool HasNumberOfValidVectors(size_t in_count, size_t io_count) const;
  void Dump(Core::System& system, const char* description, int type = COMMON_LOG_IOS,
            int level = COMMON_LOG_LINFO) const;
  void DumpUnknown(Core::System& system, const char* description, int type = COMMON_LOG_IOS,
                   int level = COMMON_LOG_LERROR) const;

private:
  void DumpPrefixed(Core::System& system, const char* prefix, const char* description, int type,
                    int level) const;
};

class Device
{
public:
  enum class DeviceType : u32
  {
    Static,  // Devices which appear in s_device_map.
    OH0,     // OH0 child devices which are created dynamically.
  };

  // device names fit in NAME_SIZE, terminator included; a longer one is cut
  static constexpr size_t NAME_SIZE = 64;
  Device(Kernel& ios, const char* device_name, DeviceType type = DeviceType::Static);

  virtual ~Device() = default;
  virtual void DoState(struct pointer_wrap* p);

  const char* GetDeviceName() const { return m_name; }
  // Replies to Open and Close requests are sent by the IPC request handler (HandleCommand),
  // not by the devices themselves.
  virtual IPCReply Open(const OpenRequest& request);
  virtual IPCReply Close(u32 fd);
  virtual IPCReply Seek(const SeekRequest& seek) { return Unsupported(seek); }
  virtual IPCReply Read(const ReadWriteRequest& read) { return Unsupported(read); }
  virtual IPCReply Write(const ReadWriteRequest& write) { return Unsupported(write); }
  virtual IPCReply IOCtl(const IOCtlRequest& ioctl) { return Unsupported(ioctl); }
  virtual IPCReply IOCtlV(const IOCtlVRequest& ioctlv) { return Unsupported(ioctlv); }
  virtual void Update() {}
  virtual DeviceType GetDeviceType() const { return m_device_type; }
  virtual bool IsOpened() const { return m_is_active; }

protected:
  Kernel& m_ios;

  char m_name[NAME_SIZE];
  // STATE_TO_SAVE
  DeviceType m_device_type;
  bool m_is_active = false;

private:
  IPCReply Unsupported(const Request& request);
};

// Helper class for Devices that we know are only ever instantiated under an EmulationKernel.
// Deriving a Device from this allows it to access EmulationKernel-only features without runtime
// overhead, since it will know that the m_ios instance is an EmulationKernel.
class EmulationDevice : public Device
{
public:
  EmulationDevice(EmulationKernel& ios, const char* device_name,
                  DeviceType type = DeviceType::Static)
      : Device(ios, device_name, type)
  {
  }

  EmulationKernel& GetEmulationKernel() const { return static_cast<EmulationKernel&>(m_ios); }

  Core::System& GetSystem() const { return GetEmulationKernel().GetSystem(); }
};
}  // namespace IOS::HLE
