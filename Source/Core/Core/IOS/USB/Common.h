// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"

#ifdef __MINGW32__
#undef interface
#endif

namespace IOS::HLE::USB
{
constexpr u8 DEFAULT_CONFIG_NUM = 0;

enum StandardDeviceRequestCodes
{
  REQUEST_GET_DESCRIPTOR = 6,
  REQUEST_SET_CONFIGURATION = 9,
  REQUEST_GET_INTERFACE = 10,
  REQUEST_SET_INTERFACE = 11,
};

enum ControlRequestTypes
{
  DIR_HOST2DEVICE = 0,
  DIR_DEVICE2HOST = 1,
  TYPE_STANDARD = 0,
  TYPE_CLASS = 1,
  TYPE_VENDOR = 2,
  TYPE_RESERVED = 3,
  REC_DEVICE = 0,
  REC_INTERFACE = 1,
  REC_ENDPOINT = 2,
  REC_OTHER = 3,
};

constexpr u16 USBHDR(u8 dir, u8 type, u8 recipient, u8 request)
{
  return static_cast<u16>(((dir << 7 | type << 5 | recipient) << 8) | request);
}

struct DeviceDescriptor
{
  void Swap();
  u8 bLength;
  u8 bDescriptorType;
  u16 bcdUSB;
  u8 bDeviceClass;
  u8 bDeviceSubClass;
  u8 bDeviceProtocol;
  u8 bMaxPacketSize0;
  u16 idVendor;
  u16 idProduct;
  u16 bcdDevice;
  u8 iManufacturer;
  u8 iProduct;
  u8 iSerialNumber;
  u8 bNumConfigurations;
};

// The most descriptors of each kind a device reports
constexpr size_t MAX_CONFIGS = 8;
constexpr size_t MAX_INTERFACES = 32;
constexpr size_t MAX_ENDPOINTS = 32;

// Copies up to max of count descriptors of size bytes each; returns how many it copied
size_t CopyDescriptors(void* out, size_t max, const void* src, size_t count, size_t size);

struct ConfigDescriptor
{
  void Swap();
  u8 bLength;
  u8 bDescriptorType;
  u16 wTotalLength;
  u8 bNumInterfaces;
  u8 bConfigurationValue;
  u8 iConfiguration;
  u8 bmAttributes;
  u8 MaxPower;
};

struct InterfaceDescriptor
{
  void Swap();
  u8 bLength;
  u8 bDescriptorType;
  u8 bInterfaceNumber;
  u8 bAlternateSetting;
  u8 bNumEndpoints;
  u8 bInterfaceClass;
  u8 bInterfaceSubClass;
  u8 bInterfaceProtocol;
  u8 iInterface;
};

struct EndpointDescriptor
{
  void Swap();
  u8 bLength;
  u8 bDescriptorType;
  u8 bEndpointAddress;
  u8 bmAttributes;
  u16 wMaxPacketSize;
  u8 bInterval;
};

struct TransferCommand
{
  Request ios_request;
  u32 data_address = 0;

  TransferCommand(ios_kernel_t* ios, const Request& ios_request_, u32 data_address_)
      : ios_request(ios_request_), data_address(data_address_), m_ios(ios)
  {
  }
  virtual ~TransferCommand() = default;

  ios_kernel_t* GetKernel() const { return m_ios; }
  // Called after a transfer has completed to reply to the IPC request.
  // This can be overridden for additional processing before replying.
  virtual void OnTransferComplete(s32 return_value) const;
  void ScheduleTransferCompletion(s32 return_value, u32 expected_time_us) const;
  // A copy of the guest buffer, freed with std::free
  u8* MakeBuffer(size_t size) const;
  void FillBuffer(const u8* src, size_t size) const;

protected:
  ios_kernel_t* m_ios;
};

struct CtrlMessage : TransferCommand
{
  u8 request_type = 0;
  u8 request = 0;
  u16 value = 0;
  u16 index = 0;
  u16 length = 0;
  using TransferCommand::TransferCommand;
};

struct BulkMessage : TransferCommand
{
  u32 length = 0;
  u8 endpoint = 0;
  using TransferCommand::TransferCommand;
};

struct IntrMessage : TransferCommand
{
  u32 length = 0;
  u8 endpoint = 0;
  using TransferCommand::TransferCommand;
};

struct IsoMessage : TransferCommand
{
  u32 packet_sizes_addr = 0;
  u16 packet_sizes[256] = {};  // num_packets is a u8
  u32 length = 0;
  u8 num_packets = 0;
  u8 endpoint = 0;
  using TransferCommand::TransferCommand;
  void SetPacketReturnValue(size_t packet_num, u16 return_value) const;
  u16 SetPacketsReturnValueFromSize(u16 data_size) const;

private:
  inline void SetPacketReturnValue(size_t packet_num, u16 return_value,
                                   memory_manager_t& memory) const;
};

// Shared between the scan thread's list and the hosts': each holder keeps a reference.
class Device
{
public:
  virtual ~Device();
  void AddRef();
  // Deletes the device once the last reference goes
  void Release();
  u64 GetId() const;
  u16 GetVid() const;
  u16 GetPid() const;
  bool HasClass(u8 device_class) const;

  virtual DeviceDescriptor GetDeviceDescriptor() const = 0;
  // Each fills out with up to max descriptors and returns how many it filled
  virtual size_t GetConfigurations(ConfigDescriptor* out, size_t max) const = 0;
  virtual size_t GetInterfaces(u8 config, InterfaceDescriptor* out, size_t max) const = 0;
  virtual size_t GetEndpoints(u8 config, u8 iface, u8 alt, EndpointDescriptor* out,
                              size_t max) const = 0;

  virtual std::string GetErrorName(int error_code) const;
  /// Ensure the device is ready to use.
  virtual bool Attach() = 0;
  /// Ensure the device is ready to use and change the active interface (if needed).
  ///
  /// This may reset the active alt setting, so prefer using Attach when interface changes
  /// are unnecessary (e.g. for control requests).
  virtual bool AttachAndChangeInterface(u8 iface) = 0;
  virtual int CancelTransfer(u8 endpoint) = 0;
  virtual int ChangeInterface(u8 iface) = 0;
  virtual int GetNumberOfAltSettings(u8 iface) = 0;
  virtual int SetAltSetting(u8 alt_setting) = 0;
  // Each takes message, freeing it with delete once done with it
  virtual int SubmitTransfer(CtrlMessage* message) = 0;
  virtual int SubmitTransfer(BulkMessage* message) = 0;
  virtual int SubmitTransfer(IntrMessage* message) = 0;
  virtual int SubmitTransfer(IsoMessage* message) = 0;

protected:
  u64 m_id = 0xFFFFFFFFFFFFFFFF;

private:
  retro_atomic_int_t m_refs{1};
};
}  // namespace IOS::HLE::USB
