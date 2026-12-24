// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/FS/FileSystemProxy.h"

#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE
{
void FSDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  fs_core_do_state(m_ios.GetFSCore(), p);
}

IPCReply FSDevice::Open(const OpenRequest& request)
{
  u64 ticks = 0;
  const s32 result = fs_core_open_fd(m_ios.GetFSCore(), request.uid, request.gid, request.path,
                                     static_cast<u8>(request.flags & 3), request.fd, &ticks);
  return IPCReply(result, ticks);
}

IPCReply FSDevice::Close(u32 fd)
{
  u64 ticks = 0;
  const s32 result = fs_core_close(m_ios.GetFSCore(), fd, &ticks);
  return IPCReply(result, ticks);
}

IPCReply FSDevice::Read(const ReadWriteRequest& request)
{
  u64 ticks = 0;
  u8* const data =
      mem_get_pointer_for_range(&GetSystem().GetMemory(), request.buffer, request.size);
  const s32 result = fs_core_read(m_ios.GetFSCore(), request.fd, data, request.size, &ticks);
  INFO_LOG(IOS_FS, "Read(%u, 0x%08x, %u): Result %d", request.fd, request.buffer, request.size,
           result);
  return IPCReply(result, ticks);
}

IPCReply FSDevice::Write(const ReadWriteRequest& request)
{
  u64 ticks = 0;
  const u8* const data =
      mem_get_pointer_for_range(&GetSystem().GetMemory(), request.buffer, request.size);
  const s32 result = fs_core_write(m_ios.GetFSCore(), request.fd, data, request.size, &ticks);
  INFO_LOG(IOS_FS, "Write(%u, 0x%08x, %u): Result %d", request.fd, request.buffer, request.size,
           result);
  return IPCReply(result, ticks);
}

IPCReply FSDevice::Seek(const SeekRequest& request)
{
  u64 ticks = 0;
  const s32 result =
      fs_core_seek(m_ios.GetFSCore(), request.fd, request.offset, request.mode, &ticks);
  return IPCReply(result, ticks);
}

IPCReply FSDevice::IOCtl(const IOCtlRequest& request)
{
  IPCReply reply(0);
  reply.return_value =
      fs_core_ioctl(m_ios.GetFSCore(), &GetSystem().GetMemory(), request.fd, request.request,
                    {request.buffer_in, request.buffer_in_size},
                    {request.buffer_out, request.buffer_out_size}, &reply.reply_delay_ticks);
  return reply;
}

IPCReply FSDevice::IOCtlV(const IOCtlVRequest& request)
{
  IPCReply reply(0);
  fs_core_buffer_t in[2] = {};
  fs_core_buffer_t out[2] = {};
  for (size_t i = 0; i < 2 && i < request.in_vectors.size(); i++)
    in[i] = {request.in_vectors[i].address, request.in_vectors[i].size};
  for (size_t i = 0; i < 2 && i < request.io_vectors.size(); i++)
    out[i] = {request.io_vectors[i].address, request.io_vectors[i].size};
  reply.return_value = fs_core_ioctlv(m_ios.GetFSCore(), &GetSystem().GetMemory(), request.fd,
                                      request.request, in, request.in_vectors.size(), out,
                                      request.io_vectors.size(), &reply.reply_delay_ticks);
  return reply;
}
}  // namespace IOS::HLE
