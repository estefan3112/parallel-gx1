// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The devices each version of IOS has

#include "Core/IOS/IosKernel.h"

#include "Common/CommonTypes.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/DI/DiDevice.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/DolphinDevice.h"
#include "Core/IOS/Network/IP/IpTopDevice.h"
#include "Core/IOS/Network/IosSockets.h"
#include "Core/IOS/Network/KD/KdDevice.h"
#include "Core/IOS/Network/KD/KdTimeDevice.h"
#include "Core/IOS/Network/NCD/NcdDevice.h"
#include "Core/IOS/Network/SslDevice.h"
#include "Core/IOS/Network/WD/WdDevice.h"
#include "Core/IOS/SDIO/SdioDevice.h"
#include "Core/IOS/STM/IosStm.h"
#include "Core/IOS/USB/Bluetooth/BluetoothEmu.h"
#include "Core/IOS/USB/Bluetooth/BluetoothReal.h"
#include "Core/IOS/USB/HidV4Device.h"
#include "Core/IOS/USB/Oh0Device.h"
#include "Core/IOS/USB/UsbKeyboard.h"
#include "Core/IOS/USB/UsbV5Device.h"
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
    ios_kernel_add_device(ios, ios_bluetooth_emu_device_new(ios));
  else
    ios_kernel_add_device(ios, ios_bluetooth_real_device_new(ios));

  // Other core modules
  ios_kernel_add_device(ios, ios_stm_immediate_device_new(ios));
  ios_kernel_add_device(ios, ios_stm_eventhook_device_new(ios));
  ios_kernel_add_device(ios, ios_di_device_new(ios));
  ios_kernel_add_device(ios, ios_sdio_device_new(ios));
  ios_kernel_add_device(ios, ios_stub_device_new(ios, "/dev/sdio/slot1"));

  // Network modules
  if (features & (IOS_FEATURE_KD | IOS_FEATURE_SO | IOS_FEATURE_SSL))
    ios->sockets = ios_sockets_new(ios);
  if (features & IOS_FEATURE_KD)
  {
    ios_device_t* const time_device = ios_kd_time_device_new(ios);
    ios_kernel_add_device(ios, time_device);
    if (time_device)
      ios_kernel_add_device(ios, ios_kd_device_new(ios, time_device));
  }
  if (features & IOS_FEATURE_NCD)
    ios_kernel_add_device(ios, ios_ncd_device_new(ios));
  if (features & IOS_FEATURE_WIFI)
    ios_kernel_add_device(ios, ios_wd_device_new(ios));
  if (features & IOS_FEATURE_SO)
    ios_kernel_add_device(ios, ios_ip_top_device_new(ios));
  if (features & IOS_FEATURE_SSL)
    ios_kernel_add_device(ios, ios_ssl_device_new(ios));

  // USB modules
  // OH0 is unconditionally added because this device path is registered in all cases.
  ios_kernel_add_device(ios, ios_oh0_host_new(ios));
  if (features & IOS_FEATURE_NEW_USB)
  {
    ios_kernel_add_device(ios, ios_hid_v5_device_new(ios));
    ios_kernel_add_device(ios, ios_usb_ven_device_new(ios));

    // TODO(IOS): register /dev/usb/usb, /dev/usb/msc, /dev/usb/hub and /dev/usb/ehc
    //            as stubs that return IPC_EACCES.
  }
  else
  {
    if (features & IOS_FEATURE_USB_HIDV4)
      ios_kernel_add_device(ios, ios_hid_v4_device_new(ios));
    if (features & IOS_FEATURE_USB_KBD)
      ios_kernel_add_device(ios, ios_keyboard_device_new(ios));
  }

  if (features & IOS_FEATURE_WFS)
  {
    Add<WFSSRVDevice>(ios, "/dev/usb/wfssrv");
    Add<WFSIDevice>(ios, "/dev/wfsi");
  }
}
