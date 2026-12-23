// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceEthernet.h"

#include <fcntl.h>
#include <unistd.h>

#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"
#include "Core/HW/EXI/EXI_Device.h"

namespace ExpansionInterface
{
bool CEXIETHERNET::TAPNetworkInterface::Activate()
{
  if (IsActivated())
    return true;

  // Assumes TunTap OS X is installed, and /dev/tun0 is not in use
  // and readable / writable by the logged-in user

  if ((fd = open("/dev/tap0", O_RDWR)) < 0)
  {
    ERROR_LOG(SP1, "Couldn't open /dev/tap0, unable to init BBA");
    return false;
  }

  INFO_LOG(SP1, "BBA initialized.");
  return RecvInit();
}

void CEXIETHERNET::TAPNetworkInterface::Deactivate()
{
  close(fd);
  fd = -1;

  common_flag_set(&readEnabled, false);
  common_flag_set(&readThreadShutdown, true);
  common_join_thread(&readThread);
}

bool CEXIETHERNET::TAPNetworkInterface::IsActivated()
{
  return fd != -1;
}

bool CEXIETHERNET::TAPNetworkInterface::SendFrame(const u8* frame, u32 size)
{
  INFO_LOG(SP1, "SendFrame %u\n%s", size, common_array_to_string(frame, size, 0x10, true).str);

  const int written_bytes = write(fd, frame, size);
  if (u32(written_bytes) != size)
  {
    ERROR_LOG(SP1, "SendFrame(): expected to write %u bytes, instead wrote %d", size,
              written_bytes);
    return false;
  }
  else
  {
    m_eth_ref->SendComplete();
    return true;
  }
}

void CEXIETHERNET::TAPNetworkInterface::ReadThreadHandler(void* data)
{
  TAPNetworkInterface* const self = static_cast<TAPNetworkInterface*>(data);
  while (!common_flag_is_set(&self->readThreadShutdown))
  {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(self->fd, &rfds);

    struct timeval timeout;
    timeout.tv_sec = 0;
    timeout.tv_usec = 50000;
    if (select(self->fd + 1, &rfds, nullptr, nullptr, &timeout) <= 0)
      continue;

    const int read_bytes = read(self->fd, self->m_eth_ref->mRecvBuffer, BBA_RECV_SIZE);
    if (read_bytes < 0)
    {
      ERROR_LOG(SP1, "Failed to read from BBA, err=%d", read_bytes);
    }
    else if (common_flag_is_set(&self->readEnabled))
    {
      INFO_LOG(SP1, "Read data: %s",
               common_array_to_string(self->m_eth_ref->mRecvBuffer, read_bytes, 0x10, true).str);
      self->m_eth_ref->mRecvBufferLength = read_bytes;
      self->m_eth_ref->RecvHandlePacket();
    }
  }
}

bool CEXIETHERNET::TAPNetworkInterface::RecvInit()
{
  readThread = sthread_create(ReadThreadHandler, this);
  return true;
}

void CEXIETHERNET::TAPNetworkInterface::RecvStart()
{
  common_flag_set(&readEnabled, true);
}

void CEXIETHERNET::TAPNetworkInterface::RecvStop()
{
  common_flag_set(&readEnabled, false);
}
}  // namespace ExpansionInterface
