// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceGecko.h"

#include <retro_miscellaneous.h>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FrameClock.h"
#include "Common/Logging/Log.h"
#include "Common/NetSocket.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"
#include "Core/Core.h"

namespace ExpansionInterface
{
u16 GeckoSockServer::server_port;
int GeckoSockServer::client_count;
sthread_t* GeckoSockServer::connectionThread = nullptr;
common_flag_t GeckoSockServer::server_running;
mpsc_stack_t GeckoSockServer::waiting_socks;
mpsc_stack_node_t* GeckoSockServer::taken_socks;
mpsc_stack_node_t* GeckoSockServer::taken_socks_last;

// Bytes held each way; the Gecko moves one at a time, so this is ample.
constexpr size_t GECKO_FIFO_SIZE = 64 * 1024;

GeckoSockServer::GeckoSockServer()
{
  retro_spsc_init(&send_fifo, GECKO_FIFO_SIZE);
  retro_spsc_init(&recv_fifo, GECKO_FIFO_SIZE);
  if (!connectionThread)
    connectionThread = sthread_create(GeckoConnectionWaiter, nullptr);
}

GeckoSockServer::~GeckoSockServer()
{
  if (clientThread)
  {
    --client_count;

    common_flag_set(&client_running, false);
    frame_clock_wake_all();
    common_join_thread(&clientThread);
  }

  if (client_count <= 0 && connectionThread)
  {
    common_flag_set(&server_running, false);
    frame_clock_wake_all();
    common_join_thread(&connectionThread);
  }

  retro_spsc_free(&send_fifo);
  retro_spsc_free(&recv_fifo);
}

void GeckoSockServer::GeckoConnectionWaiter(void*)
{
  common_set_current_thread_name("Gecko Connection Waiter");

  int server = -1;
  server_port = 0xd6ec;  // "dolphin gecko"
  for (int bind_tries = 0; bind_tries <= 10 && !common_flag_is_set(&server_running); bind_tries++)
  {
    server = net_tcp_listen(server_port);
    common_flag_set(&server_running, server >= 0);
    if (!common_flag_is_set(&server_running))
      server_port++;
  }

  if (!common_flag_is_set(&server_running))
    return;

  Core::DisplayMessage("USBGecko: Listening on TCP port %u", static_cast<unsigned>(server_port));

  while (common_flag_is_set(&server_running))
  {
    const int new_client = net_tcp_accept(server);
    if (new_client >= 0)
    {
      auto* waiting = new WaitingSock{{}, new_client};
      mpsc_stack_push(&waiting_socks, &waiting->link);
    }

    // Look for a connection once a frame.
    frame_clock_wait_until(frame_clock_now() + 1, &server_running.val);
  }
  net_close(server);
}

bool GeckoSockServer::GetAvailableSock()
{
  bool sock_filled = false;

  // The stack gives the newest first; queue them oldest first, behind those taken before.
  mpsc_stack_node_t* const drained = mpsc_stack_reverse(mpsc_stack_drain(&waiting_socks));
  if (drained)
  {
    if (taken_socks_last)
      taken_socks_last->next = drained;
    else
      taken_socks = drained;
    for (taken_socks_last = drained; taken_socks_last->next;)
      taken_socks_last = taken_socks_last->next;
  }

  if (taken_socks)
  {
    WaitingSock* const taken = reinterpret_cast<WaitingSock*>(taken_socks);
    const int next = taken->socket;
    if (clientThread)
    {
      common_flag_set(&client_running, false);
      common_join_thread(&clientThread);

      // Both ends are quiet now.
      retro_spsc_clear(&recv_fifo);
      retro_spsc_clear(&send_fifo);
    }
    client = next;
    retro_atomic_store_release_int(&client_gone, 0);
    clientThread = sthread_create(
        [](void* self) { static_cast<GeckoSockServer*>(self)->ClientThread(); }, this);
    client_count++;
    taken_socks = taken_socks->next;
    if (!taken_socks)
      taken_socks_last = nullptr;
    delete taken;
    sock_filled = true;
  }

  return sock_filled;
}

void GeckoSockServer::ClientThread()
{
  common_flag_set(&client_running, true);

  common_set_current_thread_name("Gecko Client");

  net_set_blocking(client, false);

  while (common_flag_is_set(&client_running))
  {
    bool did_nothing = true;

    {
      // what's an ideal buffer size?
      char buffer[128];
      const int got = net_tcp_recv(client, buffer, ARRAY_SIZE(buffer));
      if (got < 0)
        common_flag_set(&client_running, false);

      if (got > 0)
      {
        did_nothing = false;

        // A full ring drops the excess; a guest that stopped reading would never take it.
        retro_spsc_write(&recv_fifo, buffer, got);
      }

      if (const size_t pending = retro_spsc_read_avail(&send_fifo))
      {
        did_nothing = false;

        // Sent in the same chunks it is received in; the rest goes next pass
        char packet[1024];
        const size_t chunk = pending < sizeof(packet) ? pending : sizeof(packet);
        retro_spsc_read(&send_fifo, packet, chunk);

        if (net_tcp_send(client, packet, chunk) < 0)
          common_flag_set(&client_running, false);
      }
    }

    // Idle: look again next frame.
    if (did_nothing)
      frame_clock_wait_until(frame_clock_now() + 1, &client_running.val);
  }

  net_close(client);
  retro_atomic_store_release_int(&client_gone, 1);
}

CEXIGecko::CEXIGecko(Core::System& system) : IEXIDevice(system, EXIDeviceClass::Gecko)
{
}

void CEXIGecko::ImmReadWrite(u32& _uData, u32 _uSize)
{
  // We don't really care about _uSize
  (void)_uSize;

  if (client < 0 || retro_atomic_load_acquire_int(&client_gone))
    GetAvailableSock();

  switch (_uData >> 28)
  {
  case CMD_LED_OFF:
    Core::DisplayMessage("USBGecko: No LEDs for you!");
    break;
  case CMD_LED_ON:
    Core::DisplayMessage(
        "USBGecko: A piercing blue light is now shining in your general direction");
    break;

  case CMD_INIT:
    _uData = ident;
    break;

  // PC -> Gecko
  // |= 0x08000000 if successful
  case CMD_RECV:
  {
    u8 byte;
    if (retro_spsc_read(&recv_fifo, &byte, 1) == 1)
      _uData = 0x08000000 | (byte << 16);
    break;
  }

  // Gecko -> PC
  // |= 0x04000000 if successful
  case CMD_SEND:
  {
    const u8 byte = static_cast<u8>(_uData >> 20);
    retro_spsc_write(&send_fifo, &byte, 1);
    _uData = 0x04000000;
    break;
  }

  // Check if ok for Gecko -> PC, or FIFO full
  // |= 0x04000000 if FIFO is not full
  case CMD_CHK_TX:
    _uData = 0x04000000;
    break;

  // Check if data in FIFO for PC -> Gecko, or FIFO empty
  // |= 0x04000000 if data in recv FIFO
  case CMD_CHK_RX:
  {
    _uData = retro_spsc_read_avail(&recv_fifo) ? 0x04000000 : 0;
    break;
  }

  default:
    ERROR_LOG(EXPANSIONINTERFACE, "Unknown USBGecko command %x", _uData);
    break;
  }
}
}  // namespace ExpansionInterface
