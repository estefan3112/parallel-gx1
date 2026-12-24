// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The devices each version of IOS has

#include "Core/IOS/IosKernel.h"

#include "Common/CommonTypes.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/DI/DI.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/DolphinDevice.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/Network/IP/Top.h"
#include "Core/IOS/Network/KD/NetKDRequest.h"
#include "Core/IOS/Network/KD/NetKDTime.h"
#include "Core/IOS/Network/NCD/Manage.h"
#include "Core/IOS/Network/SSL.h"
#include "Core/IOS/Network/Socket.h"
#include "Core/IOS/Network/WD/Command.h"
#include "Core/IOS/SDIO/SdioDevice.h"
#include "Core/IOS/STM/IosStm.h"
#include "Core/IOS/USB/Bluetooth/BTEmu.h"
#include "Core/IOS/USB/Bluetooth/BTReal.h"
#include "Core/IOS/USB/OH0/OH0.h"
#include "Core/IOS/USB/USB_HID/HIDv4.h"
#include "Core/IOS/USB/USB_HID/HIDv5.h"
#include "Core/IOS/USB/USB_KBD.h"
#include "Core/IOS/USB/USB_VEN/VEN.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/IOS/WFS/WFSI.h"
#include "Core/IOS/WFS/WFSSRV.h"

using namespace IOS::HLE;

template <class T> static void Add(ios_kernel_t* ios, const char* name)
{
  ios_kernel_add_device(ios, MakeDevice(new T(ios, name)));
}

void ios_kernel_add_devices(ios_kernel_t* ios)
{
  const u32 features = ios_version_features(ios_kernel_version(ios));

  ios_kernel_add_device(ios, ios_dolphin_device_new(ios));

  // OH1 (Bluetooth)
  ios_kernel_add_device(ios, ios_stub_device_new(ios, "/dev/usb/oh1"));
  if (!config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
    Add<BluetoothEmuDevice>(ios, "/dev/usb/oh1/57e/305");
  else
    Add<BluetoothRealDevice>(ios, "/dev/usb/oh1/57e/305");

  // Other core modules
  ios_kernel_add_device(ios, ios_stm_immediate_device_new(ios));
  ios_kernel_add_device(ios, ios_stm_eventhook_device_new(ios));
  Add<DIDevice>(ios, "/dev/di");
  ios_kernel_add_device(ios, ios_sdio_device_new(ios));
  ios_kernel_add_device(ios, ios_stub_device_new(ios, "/dev/sdio/slot1"));

  // Network modules
  if (features & (IOS_FEATURE_KD | IOS_FEATURE_SO | IOS_FEATURE_SSL))
    ios->sockets = new ios_sockets(ios);
  if (features & IOS_FEATURE_KD)
  {
    NetKDTimeDevice* const time_device = MakeDevice(new NetKDTimeDevice(ios, "/dev/net/kd/time"));
    ios_kernel_add_device(ios, time_device);
    ios_kernel_add_device(
        ios, MakeDevice(new NetKDRequestDevice(ios, "/dev/net/kd/request", time_device)));
  }
  if (features & IOS_FEATURE_NCD)
    Add<NetNCDManageDevice>(ios, "/dev/net/ncd/manage");
  if (features & IOS_FEATURE_WIFI)
    Add<NetWDCommandDevice>(ios, "/dev/net/wd/command");
  if (features & IOS_FEATURE_SO)
    Add<NetIPTopDevice>(ios, "/dev/net/ip/top");
  if (features & IOS_FEATURE_SSL)
    Add<NetSSLDevice>(ios, "/dev/net/ssl");

  // USB modules
  // OH0 is unconditionally added because this device path is registered in all cases.
  Add<OH0>(ios, "/dev/usb/oh0");
  if (features & IOS_FEATURE_NEW_USB)
  {
    Add<USB_HIDv5>(ios, "/dev/usb/hid");
    Add<USB_VEN>(ios, "/dev/usb/ven");

    // TODO(IOS): register /dev/usb/usb, /dev/usb/msc, /dev/usb/hub and /dev/usb/ehc
    //            as stubs that return IPC_EACCES.
  }
  else
  {
    if (features & IOS_FEATURE_USB_HIDV4)
      Add<USB_HIDv4>(ios, "/dev/usb/hid");
    if (features & IOS_FEATURE_USB_KBD)
      Add<USB_KBD>(ios, "/dev/usb/kbd");
  }

  if (features & IOS_FEATURE_WFS)
  {
    Add<WFSSRVDevice>(ios, "/dev/usb/wfssrv");
    Add<WFSIDevice>(ios, "/dev/wfsi");
  }
}

void ios_register_device_events(core_timing_t* timing)
{
  ESDevice::InitializeEmulationState(*timing);
  DIDevice::s_finish_executing_di_command =
      ct_register_event(timing, "FinishDICommand", DIDevice::FinishDICommandCallback);
}
