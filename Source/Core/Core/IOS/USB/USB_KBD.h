// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <type_traits>

#include <queues/retro_deque.h>
#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IosKernel.h"

namespace IOS::HLE
{
// A message for the next IOCtl, as the bytes copied into emulated memory
struct USBKeyboardMessage
{
  u8 bytes[16];
};
RETRO_DEQUE_DEFINE(usb_kbd_messages, USBKeyboardMessage);

class USB_KBD : public Device
{
public:
  USB_KBD(ios_kernel_t* ios, const char* device_name);
  ~USB_KBD();

  IPCReply Open(const OpenRequest& request);
  IPCReply Write(const ReadWriteRequest& request);
  IPCReply IOCtl(const IOCtlRequest& request);
  void Update();

private:
  enum class MessageType : u32
  {
    KeyboardConnect = 0,
    KeyboardDisconnect = 1,
    Event = 2
  };

#pragma pack(push, 1)
  struct MessageData
  {
    MessageType msg_type{};
    u32 unk1 = 0;
    u8 modifiers = 0;
    u8 unk2 = 0;
    u8 pressed_keys[6]{};

    // pressed_keys: 6 key codes
    MessageData(MessageType msg_type, u8 modifiers, const u8* pressed_keys);
  };
  static_assert(std::is_trivially_copyable_v<MessageData>,
                "MessageData must be trivially copyable, as it's copied into emulated memory.");
#pragma pack(pop)
  static_assert(sizeof(MessageData) == sizeof(usb_kbd_messages_value_t));
  // made with the device: a key event allocates nothing
  usb_kbd_messages_t m_message_queue;

  bool m_old_key_buffer[256]{};
  u8 m_old_modifiers = 0;

  bool IsKeyPressed(int key) const;

  // This stuff should probably die
  enum
  {
    KBD_LAYOUT_QWERTY = 0,
    KBD_LAYOUT_AZERTY = 1
  };
  int m_keyboard_layout = KBD_LAYOUT_QWERTY;
};
}  // namespace IOS::HLE
