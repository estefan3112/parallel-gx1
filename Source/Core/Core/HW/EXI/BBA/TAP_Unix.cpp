// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceEthernet.h"

#include <cstdio>
#include <cstring>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

#ifdef __linux__
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#endif

namespace ExpansionInterface
{
#define NOTIMPLEMENTED(Name)                                                                       \
  NOTICE_LOG(SP1, "CEXIETHERNET::%s not implemented for your UNIX", Name);

bool CEXIETHERNET::TAPNetworkInterface::Activate()
{
#ifdef __linux__
  if (IsActivated())
    return true;

  // Assumes that there is a TAP device named "Dolphin" preconfigured for
  // bridge/NAT/whatever the user wants it configured.

  if ((fd = open("/dev/net/tun", O_RDWR)) < 0)
  {
    ERROR_LOG(SP1, "Couldn't open /dev/net/tun, unable to init BBA");
    return false;
  }

  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_flags = IFF_TAP | IFF_NO_PI | IFF_ONE_QUEUE;

  const int MAX_INTERFACES = 32;
  for (int i = 0; i < MAX_INTERFACES; ++i)
  {
    snprintf(ifr.ifr_name, IFNAMSIZ, "Dolphin%d", i);

    int err;
    if ((err = ioctl(fd, TUNSETIFF, (void*)&ifr)) < 0)
    {
      if (i == (MAX_INTERFACES - 1))
      {
        close(fd);
        fd = -1;
        ERROR_LOG(SP1, "TUNSETIFF failed: Interface=%s err=%d", ifr.ifr_name, err);
        return false;
      }
    }
    else
    {
      break;
    }
  }
  ioctl(fd, TUNSETNOCSUM, 1);

  INFO_LOG(SP1, "BBA initialized with associated tap %s", ifr.ifr_name);
  return RecvInit();
#else
  NOTIMPLEMENTED("Activate");
  return false;
#endif
}

void CEXIETHERNET::TAPNetworkInterface::Deactivate()
{
#ifdef __linux__
  close(fd);
  fd = -1;

  common_flag_set(&readEnabled, false);
  common_flag_set(&readThreadShutdown, true);
  common_join_thread(&readThread);
#else
  NOTIMPLEMENTED("Deactivate");
#endif
}

bool CEXIETHERNET::TAPNetworkInterface::IsActivated()
{
#ifdef __linux__
  return fd != -1 ? true : false;
#else
  return false;
#endif
}

bool CEXIETHERNET::TAPNetworkInterface::SendFrame(const u8* frame, u32 size)
{
#ifdef __linux__
  DEBUG_LOG(SP1, "SendFrame %u\n%s", size, common_array_to_string(frame, size, 0x10, true).str);

  int writtenBytes = write(fd, frame, size);
  if ((u32)writtenBytes != size)
  {
    ERROR_LOG(SP1, "SendFrame(): expected to write %u bytes, instead wrote %d", size, writtenBytes);
    return false;
  }
  else
  {
    m_eth_ref->SendComplete();
    return true;
  }
#else
  NOTIMPLEMENTED("SendFrame");
  return false;
#endif
}

#ifdef __linux__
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

    int readBytes = read(self->fd, self->m_eth_ref->mRecvBuffer, BBA_RECV_SIZE);
    if (readBytes < 0)
    {
      ERROR_LOG(SP1, "Failed to read from BBA, err=%d", readBytes);
    }
    else if (common_flag_is_set(&self->readEnabled))
    {
      DEBUG_LOG(SP1, "Read data: %s",
                common_array_to_string(self->m_eth_ref->mRecvBuffer, readBytes, 0x10, true).str);
      self->m_eth_ref->mRecvBufferLength = readBytes;
      self->m_eth_ref->RecvHandlePacket();
    }
  }
}
#endif

bool CEXIETHERNET::TAPNetworkInterface::RecvInit()
{
#ifdef __linux__
  readThread = sthread_create(ReadThreadHandler, this);
  return true;
#else
  NOTIMPLEMENTED("RecvInit");
  return false;
#endif
}

void CEXIETHERNET::TAPNetworkInterface::RecvStart()
{
#ifdef __linux__
  common_flag_set(&readEnabled, true);
#else
  NOTIMPLEMENTED("RecvStart");
#endif
}

void CEXIETHERNET::TAPNetworkInterface::RecvStop()
{
#ifdef __linux__
  common_flag_set(&readEnabled, false);
#else
  NOTIMPLEMENTED("RecvStop");
#endif
}
}  // namespace ExpansionInterface
