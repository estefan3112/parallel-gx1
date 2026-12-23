// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/IP/Top.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#ifndef _WIN32
#include <netdb.h>
#include <poll.h>
#endif

#include <cstdio>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Network.h"
#include "Common/StringUtil.h"

#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Network/ICMP.h"
#include "Core/IOS/Network/MACUtils.h"
#include "Core/IOS/Network/Socket.h"
#include "Core/System.h"
#include "Core/WC24PatchEngine.h"

#ifdef _WIN32
#include <iphlpapi.h>
#include <ws2tcpip.h>

// MinGW-w64 headers before 12.0 do not define this.
#ifndef NET_IFINDEX_UNSPECIFIED
#define NET_IFINDEX_UNSPECIFIED (NET_IFINDEX)(0)
#endif

#define MALLOC(x) HeapAlloc(GetProcessHeap(), 0, (x))
#define FREE(x) HeapFree(GetProcessHeap(), 0, (x))

#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <resolv.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#endif

static std::string DescribeHints(const addrinfo& hints)
{
  char text[128];
  snprintf(text, sizeof(text), "flags=%d, family=%d, socktype=%d, protocol=%d, addrlen=%u",
           hints.ai_flags, hints.ai_family, hints.ai_socktype, hints.ai_protocol,
           static_cast<unsigned>(hints.ai_addrlen));
  return text;
}

namespace IOS::HLE
{
enum SOResultCode : s32
{
  SO_ERROR_INVALID_REQUEST = -51,
  SO_ERROR_HOST_NOT_FOUND = -305,
};

namespace
{
const char* GaiStrError(s32 error)
{
#ifdef _WIN32
  // gai_strerror isn't thread safe on Windows
  return common_net_decode_error(error);
#else
  // Unlike Windows it doesn't return regular error codes
  // e.g. EAI_AGAIN vs errno's EAGAIN
  return gai_strerror(error);
#endif
}
}  // namespace

NetIPTopDevice::NetIPTopDevice(EmulationKernel& ios, const char* device_name)
    : EmulationDevice(ios, device_name)
{
  common_socket_context_init(&m_socket_context);
  work_queue_init(&m_work_queue, sizeof(AsyncTask));
#if defined(SKIP_NETWORK_WORKER_THREAD)
  return;
#endif

  work_queue_start(&m_work_queue, "Network Worker", RunAsyncTask, this);
}

void NetIPTopDevice::RunAsyncTask(void* user, void* item)
{
  auto* const device = static_cast<NetIPTopDevice*>(user);
  const auto* const task = static_cast<const AsyncTask*>(item);
  s32 return_value;
  if (task->ioctl_handler)
  {
    const IOCtlRequest request(device->GetSystem(), task->request.address);
    return_value = (device->*task->ioctl_handler)(request).return_value;
  }
  else
  {
    const IOCtlVRequest request(device->GetSystem(), task->request.address);
    return_value = (device->*task->ioctlv_handler)(request).return_value;
  }
  auto* async_reply = new AsyncReply{{}, task->request, return_value};
  mpsc_stack_push(&device->m_async_replies, &async_reply->link);
}

IPCReply NetIPTopDevice::QueueAsyncTask(const AsyncTask& task)
{
  void* const item = work_queue_item(&m_work_queue);
  if (item)
  {
    new (item) AsyncTask(task);
    work_queue_push(&m_work_queue, item);
  }
  return IPCReply::None();
}

NetIPTopDevice::~NetIPTopDevice()
{
  // The worker may be in a socket call: Winsock stays up until it has stopped.
  work_queue_free(&m_work_queue);
  common_socket_context_free(&m_socket_context);
}

void NetIPTopDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
}

// False when src is not a dotted IPv4 address
static bool inet_pton(const char* src, u32* out)
{
  int saw_digit = 0;
  int octets = 0;
  unsigned char tmp[4]{};
  unsigned char* tp = tmp;
  char ch;

  while ((ch = *src++) != '\0')
  {
    if (ch >= '0' && ch <= '9')
    {
      unsigned int newt = (*tp * 10) + (ch - '0');

      if (newt > 255)
        return false;
      *tp = newt;
      if (!saw_digit)
      {
        if (++octets > 4)
          return false;
        saw_digit = 1;
      }
    }
    else if (ch == '.' && saw_digit)
    {
      if (octets == 4)
        return false;
      *++tp = 0;
      saw_digit = 0;
    }
    else
    {
      return false;
    }
  }
  if (octets < 4)
    return false;
  *out = std::bit_cast<u32>(tmp);
  return true;
}

// Maps SOCKOPT level from Wii to native
static s32 MapWiiSockOptLevelToNative(u32 level)
{
  if (level == 0xFFFF)
    return SOL_SOCKET;

  INFO_LOG(IOS_NET, "SO_SETSOCKOPT: unknown level %u", level);
  return level;
}

// Maps SOCKOPT optname from native to Wii
static s32 MapWiiSockOptNameToNative(u32 optname)
{
  switch (optname)
  {
  case 0x4:
    return SO_REUSEADDR;
  case 0x80:
    return SO_LINGER;
  case 0x100:
    return SO_OOBINLINE;
  case 0x1001:
    return SO_SNDBUF;
  case 0x1002:
    return SO_RCVBUF;
  case 0x1003:
    return SO_SNDLOWAT;
  case 0x1004:
    return SO_RCVLOWAT;
  case 0x1008:
    return SO_TYPE;
  case 0x1009:
    return SO_ERROR;
  }

  INFO_LOG(IOS_NET, "SO_SETSOCKOPT: unknown optname %u", optname);
  return optname;
}

struct InterfaceRouting
{
  u32 index;
  in_addr destination;
  in_addr netmask;
  in_addr gateway;
};

// The guest's routing table buffer holds far fewer; the rest are dropped
constexpr u32 MAX_ROUTES = 32;

struct RoutingTable
{
  InterfaceRouting routes[MAX_ROUTES];
  u32 count;
};

static void AddRoute(RoutingTable* table, const InterfaceRouting& route)
{
  if (table->count < MAX_ROUTES)
    table->routes[table->count++] = route;
}

struct DefaultInterface
{
  in_addr inet;                // IPv4 address
  in_addr netmask;             // IPv4 subnet mask
  in_addr broadcast;           // IPv4 broadcast address
  RoutingTable routing_table;  // IPv4 routing table
};

#if !defined(_WIN32) && defined(__linux__)
// Reads the kernel's IPv4 routes through an open netlink socket.
static void ReadKernelRoutes(int sock, RoutingTable* routing_table)
{
  constexpr int BUFF_SIZE = 8192;
  unsigned int msg_seq = 0;
  /* The request and the kernel's reply. IOS calls run on the CPU thread alone, so the buffer is
   * the function's own, not 8 KiB of its stack frame. */
  alignas(nlmsghdr) static char msg_buffer[BUFF_SIZE];
  memset(msg_buffer, 0, sizeof(msg_buffer));
  auto nl_msg = reinterpret_cast<nlmsghdr*>(msg_buffer);
  auto rt_msg = reinterpret_cast<rtmsg*>(NLMSG_DATA(nl_msg));
  const unsigned int pid = getpid();

  // prepare command/netlink packet
  nl_msg->nlmsg_len = NLMSG_LENGTH(sizeof(rtmsg));  // Length of message.
  nl_msg->nlmsg_type = RTM_GETROUTE;                // Get the routes from kernel routing table .

  nl_msg->nlmsg_flags = NLM_F_DUMP | NLM_F_REQUEST;  // The message is a request for dump.
  nl_msg->nlmsg_seq = msg_seq++;                     // Sequence of the message packet.
  nl_msg->nlmsg_pid = pid;                           // PID of process sending the request.

  // ship it
  if (send(sock, nl_msg, nl_msg->nlmsg_len, 0) < 0)
  {
    ERROR_LOG(IOS_NET, "Failed to send netlink request (%s)", common_net_str_error());
    return;
  }

  // read response
  unsigned int msg_len = 0;
  memset(msg_buffer, 0, sizeof(msg_buffer));

  do
  {
    auto buf_ptr = msg_buffer + msg_len;
    const int read_len = recv(sock, buf_ptr, BUFF_SIZE - msg_len, 0);
    if (read_len < 0)
    {
      ERROR_LOG(IOS_NET, "Failed to receive netlink response (%s)", common_net_str_error());
      return;
    }

    nl_msg = reinterpret_cast<nlmsghdr*>(buf_ptr);
    if (NLMSG_OK(nl_msg, static_cast<unsigned int>(read_len)) == 0)
    {
      ERROR_LOG(IOS_NET, "Received netlink error response (%s)",
                NLMSG_OK(nl_msg, static_cast<unsigned int>(read_len)) ? "true" : "false");
      return;
    }

    if (nl_msg->nlmsg_type == NLMSG_ERROR)
    {
      auto err = reinterpret_cast<nlmsgerr*>(NLMSG_DATA(nl_msg));
      if (nl_msg->nlmsg_len < NLMSG_LENGTH(sizeof(nlmsgerr)))
      {
        ERROR_LOG(IOS_NET, "Netlink message was truncated");
      }
      else
      {
        ERROR_LOG(IOS_NET, "Received netlink error %d: %s", err->error,
                  common_net_decode_error(-err->error));
      }
      return;
    }

    // if its the last msg, we are done
    if (nl_msg->nlmsg_type == NLMSG_DONE)
    {
      break;
    }

    msg_len += read_len;
    if ((nl_msg->nlmsg_flags & NLM_F_MULTI) == 0)
    {
      break;
    }

  } while (msg_len <= BUFF_SIZE && (nl_msg->nlmsg_seq != msg_seq || nl_msg->nlmsg_pid != pid));

  // parse the response
  nl_msg = reinterpret_cast<nlmsghdr*>(msg_buffer);
  for (; NLMSG_OK(nl_msg, msg_len); nl_msg = NLMSG_NEXT(nl_msg, msg_len))
  {
    rt_msg = reinterpret_cast<rtmsg*>(NLMSG_DATA(nl_msg));

    // only parse AF_INET, as the wii is ipv4 only
    if (rt_msg->rtm_family != AF_INET)
      continue;

    auto rt_attr = reinterpret_cast<rtattr*>(RTM_RTA(rt_msg));
    auto rt_len = RTM_PAYLOAD(nl_msg);
    InterfaceRouting route = {};

    // get netmask from the destination ip length and the rest from the response
    for (; RTA_OK(rt_attr, rt_len); rt_attr = RTA_NEXT(rt_attr, rt_len))
    {
      switch (rt_attr->rta_type)
      {
      case RTA_GATEWAY:
        route.gateway.s_addr = *reinterpret_cast<unsigned int*>(RTA_DATA(rt_attr));
        break;
      case RTA_DST:
        route.destination.s_addr = *reinterpret_cast<unsigned int*>(RTA_DATA(rt_attr));
        break;
      case RTA_OIF:
      default:
        continue;
      }
    }
    const auto mask = (route.destination.s_addr == 0 && rt_msg->rtm_dst_len == 0) ?
                          0 :
                          (1 << rt_msg->rtm_dst_len) - 1;
    route.netmask.s_addr = mask;
    AddRoute(routing_table, route);
  }
}
#endif

static void GetSystemInterfaceRouting(RoutingTable* routing_table)
{
  routing_table->count = 0;

#ifdef _WIN32
  DWORD forward_table_size = 0;
  PMIB_IPFORWARDTABLE forward_table = nullptr;
  if (GetIpForwardTable(nullptr, &forward_table_size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
    forward_table = static_cast<PMIB_IPFORWARDTABLE>(std::malloc(forward_table_size));

  DWORD result = GetIpForwardTable(forward_table, &forward_table_size, FALSE);
  // can return ERROR_MORE_DATA on XP even after the first call
  while (result == NO_ERROR || result == ERROR_MORE_DATA)
  {
    for (DWORD i = 0; i < forward_table->dwNumEntries; i++)
    {
      const MIB_IPFORWARDROW& entry = forward_table->table[i];
      const InterfaceRouting route = {entry.dwForwardIfIndex,
                                      std::bit_cast<in_addr>(entry.dwForwardDest),
                                      std::bit_cast<in_addr>(entry.dwForwardMask),
                                      std::bit_cast<in_addr>(entry.dwForwardNextHop)};
      AddRoute(routing_table, route);
    }

    if (result == NO_ERROR)
      break;

    result = GetIpForwardTable(forward_table, &forward_table_size, FALSE);
  }
  std::free(forward_table);

#elif defined(__linux__)
  constexpr timeval socket_timeout{.tv_sec = 2, .tv_usec = 0};
  const int sock = socket(PF_NETLINK, SOCK_DGRAM, NETLINK_ROUTE);
  if (sock < 0)
  {
    ERROR_LOG(IOS_NET, "Failed to open netlink socket, error %s", common_net_str_error());
    return;
  }

  if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, static_cast<const void*>(&socket_timeout),
                 sizeof(socket_timeout)) < 0)
  {
    ERROR_LOG(IOS_NET, "Failed to set netlink socket recv timeout: %s", common_net_str_error());
    close(sock);
    return;
  }

  ReadKernelRoutes(sock, routing_table);
  close(sock);
#endif
}

// False when the host has no default interface to report
static bool GetSystemDefaultInterface(DefaultInterface* out)
{
  RoutingTable& routing_table = out->routing_table;
  GetSystemInterfaceRouting(&routing_table);
#ifdef _WIN32
  PMIB_IPADDRTABLE ip_table = nullptr;
  DWORD ip_table_size = 0;
  if (GetIpAddrTable(nullptr, &ip_table_size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
    ip_table = static_cast<PMIB_IPADDRTABLE>(std::malloc(ip_table_size));

  // find the interface IP used for the default route and use that
  NET_IFINDEX if_index = NET_IFINDEX_UNSPECIFIED;
  for (u32 i = 0; i < routing_table.count; i++)
  {
    if (routing_table.routes[i].destination.s_addr != 0)
      continue;

    if_index = routing_table.routes[i].index;
    break;
  }

  if (if_index != NET_IFINDEX_UNSPECIFIED &&
      GetIpAddrTable(ip_table, &ip_table_size, FALSE) == NO_ERROR)
  {
    for (DWORD i = 0; i < ip_table->dwNumEntries; ++i)
    {
      const auto& entry = ip_table->table[i];
      if (entry.dwIndex == if_index)
      {
        out->inet = std::bit_cast<in_addr>(entry.dwAddr);
        out->netmask = std::bit_cast<in_addr>(entry.dwMask);
        out->broadcast = std::bit_cast<in_addr>(entry.dwBCastAddr);
        std::free(ip_table);
        return true;
      }
    }
  }
  std::free(ip_table);
#elif defined(__ANDROID__)
  // getifaddrs() needs API 24: the fallback interface stands in
  (void)routing_table;
#else
  // Assume that the address that is used to access the Internet corresponds
  // to the default interface.
  auto get_default_address = [](in_addr* default_address) -> bool {
    const int sock = socket(AF_INET, SOCK_DGRAM, 0);

    sockaddr_in addr{};
    socklen_t length = sizeof(addr);
    addr.sin_family = AF_INET;
    // The address and port are irrelevant -- no packet is actually sent. These just need to be set
    // to a valid IP and port.
    addr.sin_addr.s_addr = inet_addr("8.8.8.8");
    addr.sin_port = htons(53);
    const bool found =
        connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != -1 &&
        getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &length) != -1;
    close(sock);
    if (found)
      *default_address = addr.sin_addr;
    return found;
  };

  auto get_addr = [](const sockaddr* addr) {
    return reinterpret_cast<const sockaddr_in*>(addr)->sin_addr;
  };

  in_addr default_interface_address;
  if (!get_default_address(&default_interface_address))
    return false;

  ifaddrs* iflist;
  if (getifaddrs(&iflist) != 0)
    return false;

  bool found = false;
  for (const ifaddrs* iface = iflist; iface && !found; iface = iface->ifa_next)
  {
    if (iface->ifa_addr && iface->ifa_addr->sa_family == AF_INET &&
        get_addr(iface->ifa_addr).s_addr == default_interface_address.s_addr)
    {
      // this isn't fully correct, but this will make calls to get the routing table at least return
      // the gateway
      if (routing_table.count == 0)
      {
        const InterfaceRouting route = {0, {}, {}, get_addr(iface->ifa_dstaddr)};
        AddRoute(&routing_table, route);
      }

      out->inet = get_addr(iface->ifa_addr);
      out->netmask = get_addr(iface->ifa_netmask);
      out->broadcast = get_addr(iface->ifa_broadaddr);
      found = true;
    }
  }
  freeifaddrs(iflist);
  if (found)
    return true;
#endif
  return false;
}

static void GetSystemDefaultInterfaceOrFallback(DefaultInterface* out)
{
  if (GetSystemDefaultInterface(out))
    return;
  out->inet = std::bit_cast<in_addr>(inet_addr("10.0.1.30"));
  out->netmask = std::bit_cast<in_addr>(inet_addr("255.255.255.0"));
  out->broadcast = std::bit_cast<in_addr>(inet_addr("10.0.1.255"));
  const InterfaceRouting route = {0, {}, {}, std::bit_cast<in_addr>(inet_addr("10.0.1.1"))};
  out->routing_table.count = 0;
  AddRoute(&out->routing_table, route);
}

IPCReply NetIPTopDevice::IOCtl(const IOCtlRequest& request)
{
  switch (request.request)
  {
  case IOCTL_SO_INITINTERFACE:
    return HandleInitInterfaceRequest(request);
  case IOCTL_SO_SOCKET:
    return HandleSocketRequest(request);
  case IOCTL_SO_ICMPSOCKET:
    return HandleICMPSocketRequest(request);
  case IOCTL_SO_CLOSE:
  case IOCTL_SO_ICMPCLOSE:
    return HandleCloseRequest(request);
  case IOCTL_SO_ACCEPT:
  case IOCTL_SO_BIND:
  case IOCTL_SO_CONNECT:
  case IOCTL_SO_FCNTL:
    return HandleDoSockRequest(request);
  case IOCTL_SO_SHUTDOWN:
    return HandleShutdownRequest(request);
  case IOCTL_SO_LISTEN:
    return HandleListenRequest(request);
  case IOCTL_SO_GETSOCKOPT:
    return HandleGetSockOptRequest(request);
  case IOCTL_SO_SETSOCKOPT:
    return HandleSetSockOptRequest(request);
  case IOCTL_SO_GETSOCKNAME:
    return HandleGetSockNameRequest(request);
  case IOCTL_SO_GETPEERNAME:
    return HandleGetPeerNameRequest(request);
  case IOCTL_SO_GETHOSTID:
    return HandleGetHostIDRequest(request);
  case IOCTL_SO_INETATON:
    return LaunchAsyncTask(&NetIPTopDevice::HandleInetAToNRequest, request);
  case IOCTL_SO_INETPTON:
    return HandleInetPToNRequest(request);
  case IOCTL_SO_INETNTOP:
    return HandleInetNToPRequest(request);
  case IOCTL_SO_POLL:
    return HandlePollRequest(request);
  case IOCTL_SO_GETHOSTBYNAME:
    return LaunchAsyncTask(&NetIPTopDevice::HandleGetHostByNameRequest, request);
  case IOCTL_SO_ICMPCANCEL:
    return HandleICMPCancelRequest(request);
  default:
    request.DumpUnknown(GetSystem(), GetDeviceName(), Common::Log::LogType::IOS_NET);
    break;
  }

  return IPCReply(IPC_SUCCESS);
}

IPCReply NetIPTopDevice::IOCtlV(const IOCtlVRequest& request)
{
  switch (request.request)
  {
  case IOCTLV_SO_GETINTERFACEOPT:
    return HandleGetInterfaceOptRequest(request);
  case IOCTLV_SO_SENDTO:
    return HandleSendToRequest(request);
  case IOCTLV_SO_RECVFROM:
    return HandleRecvFromRequest(request);
  case IOCTLV_SO_GETADDRINFO:
    return LaunchAsyncTask(&NetIPTopDevice::HandleGetAddressInfoRequest, request);
  case IOCTLV_SO_ICMPPING:
    return HandleICMPPingRequest(request);
  default:
    request.DumpUnknown(GetSystem(), GetDeviceName(), Common::Log::LogType::IOS_NET);
    break;
  }

  return IPCReply(IPC_SUCCESS);
}

void NetIPTopDevice::Update()
{
  // Oldest first, as the worker finished them.
  for (mpsc_stack_node_t* node = mpsc_stack_reverse(mpsc_stack_drain(&m_async_replies)); node;)
  {
    auto* reply = reinterpret_cast<AsyncReply*>(node);
    node = node->next;
    GetEmulationKernel().EnqueueIPCReply(reply->request, reply->return_value);
    delete reply;
  }
  GetEmulationKernel().GetSocketManager()->Update();
}

IPCReply NetIPTopDevice::HandleInitInterfaceRequest(const IOCtlRequest& request)
{
  request.Log(GetDeviceName(), Common::Log::LogType::IOS_WC24);
  return IPCReply(IPC_SUCCESS);
}

IPCReply NetIPTopDevice::HandleSocketRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 af = mem_read_u32(&memory, request.buffer_in);
  const u32 type = mem_read_u32(&memory, request.buffer_in + 4);
  const u32 prot = mem_read_u32(&memory, request.buffer_in + 8);

  const s32 return_value = GetEmulationKernel().GetSocketManager()->NewSocket(af, type, prot);
  INFO_LOG(IOS_NET,
           "IOCTL_SO_SOCKET "
           "Socket: %08x (%u,%u,%u), BufferIn: (%08x, %u), BufferOut: (%08x, %u)",
           (unsigned)return_value, af, type, prot, request.buffer_in, request.buffer_in_size,
           request.buffer_out, request.buffer_out_size);

  return IPCReply(return_value);
}

IPCReply NetIPTopDevice::HandleICMPSocketRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 pf = mem_read_u32(&memory, request.buffer_in);

  const s32 return_value =
      GetEmulationKernel().GetSocketManager()->NewSocket(pf, SOCK_RAW, IPPROTO_ICMP);
  INFO_LOG(IOS_NET, "IOCTL_SO_ICMPSOCKET(%x) %d", pf, return_value);
  return IPCReply(return_value);
}

IPCReply NetIPTopDevice::HandleCloseRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 fd = mem_read_u32(&memory, request.buffer_in);
  const s32 return_value = GetEmulationKernel().GetSocketManager()->DeleteSocket(fd);
  const char* const close_fn =
      request.request == IOCTL_SO_ICMPCLOSE ? "IOCTL_SO_ICMPCLOSE" : "IOCTL_SO_CLOSE";

  INFO_LOG(IOS_NET, "%s(%x) %x", close_fn, fd, (unsigned)return_value);

  return IPCReply(return_value);
}

IPCReply NetIPTopDevice::HandleDoSockRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 fd = mem_read_u32(&memory, request.buffer_in);
  GetEmulationKernel().GetSocketManager()->DoSock(fd, request,
                                                  static_cast<NET_IOCTL>(request.request));
  return IPCReply::None();
}

IPCReply NetIPTopDevice::HandleShutdownRequest(const IOCtlRequest& request)
{
  if (request.buffer_in == 0 || request.buffer_in_size < 8)
  {
    ERROR_LOG(IOS_NET, "IOCTL_SO_SHUTDOWN = EINVAL, BufferIn: (%08x, %u)", request.buffer_in,
              request.buffer_in_size);
    return IPCReply(-SO_EINVAL);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 fd = mem_read_u32(&memory, request.buffer_in);
  const u32 how = mem_read_u32(&memory, request.buffer_in + 4);
  const s32 return_value = GetEmulationKernel().GetSocketManager()->ShutdownSocket(fd, how);

  INFO_LOG(IOS_NET, "IOCTL_SO_SHUTDOWN(fd=%u, how=%u) = %d", fd, how, return_value);
  return IPCReply(return_value);
}

IPCReply NetIPTopDevice::HandleListenRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.buffer_in);
  u32 BACKLOG = mem_read_u32(&memory, request.buffer_in + 0x04);
  auto socket_manager = GetEmulationKernel().GetSocketManager();
  u32 ret = listen(socket_manager->GetHostSocket(fd), BACKLOG);

  request.Log(GetDeviceName(), Common::Log::LogType::IOS_WC24);
  return IPCReply(socket_manager->GetNetErrorCode(ret, "SO_LISTEN", false));
}

IPCReply NetIPTopDevice::HandleGetSockOptRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.buffer_out);
  u32 level = mem_read_u32(&memory, request.buffer_out + 4);
  u32 optname = mem_read_u32(&memory, request.buffer_out + 8);

  request.Log(GetDeviceName(), Common::Log::LogType::IOS_WC24);

  // Do the level/optname translation
  int nat_level = MapWiiSockOptLevelToNative(level);
  int nat_optname = MapWiiSockOptNameToNative(optname);

  u8 optval[20];
  u32 optlen = 4;

  auto socket_manager = GetEmulationKernel().GetSocketManager();
  int ret = getsockopt(socket_manager->GetHostSocket(fd), nat_level, nat_optname, (char*)&optval,
                       (socklen_t*)&optlen);
  const s32 return_value = socket_manager->GetNetErrorCode(ret, "SO_GETSOCKOPT", false);

  mem_write_u32(&memory, optlen, request.buffer_out + 0xC);
  mem_copy_to_emu(&memory, request.buffer_out + 0x10, optval, optlen);

  if (optname == SO_ERROR)
  {
    s32 last_error = socket_manager->GetLastNetError();

    mem_write_u32(&memory, sizeof(s32), request.buffer_out + 0xC);
    mem_write_u32(&memory, last_error, request.buffer_out + 0x10);
  }

  return IPCReply(return_value);
}

IPCReply NetIPTopDevice::HandleSetSockOptRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 fd = mem_read_u32(&memory, request.buffer_in);
  const u32 level = mem_read_u32(&memory, request.buffer_in + 4);
  const u32 optname = mem_read_u32(&memory, request.buffer_in + 8);
  u32 optlen = mem_read_u32(&memory, request.buffer_in + 0xc);
  u8 optval[20];
  optlen = std::min(optlen, (u32)sizeof(optval));
  mem_copy_from_emu(&memory, optval, request.buffer_in + 0x10, optlen);

  INFO_LOG(IOS_NET,
           "IOCTL_SO_SETSOCKOPT(%08x, %08x, %08x, %08x) "
           "BufferIn: (%08x, %u), BufferOut: (%08x, %u)"
           "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
           "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
           fd, level, optname, optlen, request.buffer_in, request.buffer_in_size,
           request.buffer_out, request.buffer_out_size, (unsigned)optval[0], (unsigned)optval[1],
           (unsigned)optval[2], (unsigned)optval[3], (unsigned)optval[4], (unsigned)optval[5],
           (unsigned)optval[6], (unsigned)optval[7], (unsigned)optval[8], (unsigned)optval[9],
           (unsigned)optval[10], (unsigned)optval[11], (unsigned)optval[12], (unsigned)optval[13],
           (unsigned)optval[14], (unsigned)optval[15], (unsigned)optval[16], (unsigned)optval[17],
           (unsigned)optval[18], (unsigned)optval[19]);

  // TODO: bug booto about this, 0x2005 most likely timeout related, default value on Wii is ,
  // 0x2001 is most likely tcpnodelay
  if (level == 6 && (optname == 0x2005 || optname == 0x2001))
    return IPCReply(0);

  // Do the level/optname translation
  const int nat_level = MapWiiSockOptLevelToNative(level);
  const int nat_optname = MapWiiSockOptNameToNative(optname);

  auto socket_manager = GetEmulationKernel().GetSocketManager();
  const int ret = setsockopt(socket_manager->GetHostSocket(fd), nat_level, nat_optname,
                             reinterpret_cast<char*>(optval), optlen);
  return IPCReply(socket_manager->GetNetErrorCode(ret, "SO_SETSOCKOPT", false));
}

IPCReply NetIPTopDevice::HandleGetSockNameRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.buffer_in);

  request.Log(GetDeviceName(), Common::Log::LogType::IOS_WC24);

  sockaddr sa{};
  socklen_t sa_len = sizeof(sa);
  const int ret =
      getsockname(GetEmulationKernel().GetSocketManager()->GetHostSocket(fd), &sa, &sa_len);

  if (request.buffer_out_size < 2 + sizeof(sa.sa_data))
    WARN_LOG(IOS_NET, "IOCTL_SO_GETSOCKNAME output buffer is too small. Truncating");

  if (request.buffer_out_size > 0)
    mem_write_u8(&memory, request.buffer_out_size, request.buffer_out);
  if (request.buffer_out_size > 1)
    mem_write_u8(&memory, sa.sa_family & 0xFF, request.buffer_out + 1);
  if (request.buffer_out_size > 2)
  {
    mem_copy_to_emu(&memory, request.buffer_out + 2, &sa.sa_data,
                    std::min<size_t>(sizeof(sa.sa_data), request.buffer_out_size - 2));
  }

  return IPCReply(ret);
}

IPCReply NetIPTopDevice::HandleGetPeerNameRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.buffer_in);

  sockaddr sa{};
  socklen_t sa_len = sizeof(sa);
  const int ret =
      getpeername(GetEmulationKernel().GetSocketManager()->GetHostSocket(fd), &sa, &sa_len);

  if (request.buffer_out_size < 2 + sizeof(sa.sa_data))
    WARN_LOG(IOS_NET, "IOCTL_SO_GETPEERNAME output buffer is too small. Truncating");

  if (request.buffer_out_size > 0)
    mem_write_u8(&memory, request.buffer_out_size, request.buffer_out);
  if (request.buffer_out_size > 1)
    mem_write_u8(&memory, AF_INET, request.buffer_out + 1);
  if (request.buffer_out_size > 2)
  {
    mem_copy_to_emu(&memory, request.buffer_out + 2, &sa.sa_data,
                    std::min<size_t>(sizeof(sa.sa_data), request.buffer_out_size - 2));
  }

  INFO_LOG(IOS_NET, "IOCTL_SO_GETPEERNAME(%x)", fd);
  return IPCReply(ret);
}

IPCReply NetIPTopDevice::HandleGetHostIDRequest(const IOCtlRequest& request)
{
  DefaultInterface net_interface;
  GetSystemDefaultInterfaceOrFallback(&net_interface);
  const u32 host_ip = ntohl(net_interface.inet.s_addr);
  INFO_LOG(IOS_NET, "IOCTL_SO_GETHOSTID = %u.%u.%u.%u", host_ip >> 24, (host_ip >> 16) & 0xFF,
           (host_ip >> 8) & 0xFF, host_ip & 0xFF);
  return IPCReply(host_ip);
}

IPCReply NetIPTopDevice::HandleInetAToNRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const std::string hostname = mem_get_string(&memory, request.buffer_in, 0);
  hostent* remoteHost = gethostbyname(hostname.c_str());

  if (remoteHost == nullptr || remoteHost->h_addr_list == nullptr ||
      remoteHost->h_addr_list[0] == nullptr)
  {
    INFO_LOG(IOS_NET,
             "IOCTL_SO_INETATON = -1 "
             "%s, BufferIn: (%08x, %u), BufferOut: (%08x, %u), IP Found: None",
             hostname.c_str(), request.buffer_in, request.buffer_in_size, request.buffer_out,
             request.buffer_out_size);

    return IPCReply(0);
  }

  const auto ip = common_read_be32(reinterpret_cast<u8*>(remoteHost->h_addr_list[0]));
  mem_write_u32(&memory, ip, request.buffer_out);

  INFO_LOG(IOS_NET,
           "IOCTL_SO_INETATON = 0 "
           "%s, BufferIn: (%08x, %u), BufferOut: (%08x, %u), IP Found: %08X",
           hostname.c_str(), request.buffer_in, request.buffer_in_size, request.buffer_out,
           request.buffer_out_size, ip);

  return IPCReply(1);
}

IPCReply NetIPTopDevice::HandleInetPToNRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const std::string address = mem_get_string(&memory, request.buffer_in, 0);
  INFO_LOG(IOS_NET, "IOCTL_SO_INETPTON (Translating: %s)", address.c_str());

  u32 result;
  if (!inet_pton(address.c_str(), &result))
    return IPCReply(0);

  mem_copy_to_emu(&memory, request.buffer_out + 4, &result, sizeof(u32));
  return IPCReply(1);
}

IPCReply NetIPTopDevice::HandleInetNToPRequest(const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // u32 af = mem_read_u32(&memory, BufferIn);
  // u32 validAddress = mem_read_u32(&memory, request.buffer_in + 4);
  // u32 src = mem_read_u32(&memory, request.buffer_in + 8);

  char ip_s[16]{};
  snprintf(ip_s, sizeof(ip_s), "%u.%u.%u.%u", mem_read_u8(&memory, request.buffer_in + 8),
           mem_read_u8(&memory, request.buffer_in + 8 + 1),
           mem_read_u8(&memory, request.buffer_in + 8 + 2),
           mem_read_u8(&memory, request.buffer_in + 8 + 3));

  INFO_LOG(IOS_NET, "IOCTL_SO_INETNTOP %s", ip_s);
  mem_copy_to_emu(&memory, request.buffer_out, reinterpret_cast<u8*>(ip_s), std::strlen(ip_s));
  return IPCReply(0);
}

IPCReply NetIPTopDevice::HandlePollRequest(const IOCtlRequest& request)
{
  auto sm = GetEmulationKernel().GetSocketManager();

  if (!request.buffer_in || !request.buffer_out)
    return IPCReply(-SO_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // Negative timeout indicates wait forever
  const s64 timeout = static_cast<s64>(mem_read_u64(&memory, request.buffer_in));

  const u32 nfds = request.buffer_out_size / 0xc;
  if (nfds == 0 || nfds > WII_SOCKET_FD_MAX)
  {
    ERROR_LOG(IOS_NET, "IOCTL_SO_POLL failed: Invalid array size %u, ret=%d", nfds, -SO_EINVAL);
    return IPCReply(-SO_EINVAL);
  }

  WiiSockMan::PollCommand command;
  command.request_addr = request.address;
  command.buffer_out = request.buffer_out;
  command.wii_fd_count = nfds;
  command.timeout = timeout;
  pollfd_t* const ufds = command.wii_fds;

  for (u32 i = 0; i < nfds; ++i)
  {
    const s32 wii_fd = mem_read_u32(&memory, request.buffer_out + 0xc * i);
    ufds[i].fd = sm->GetHostSocket(wii_fd);                                // fd
    const int events = mem_read_u32(&memory, request.buffer_out + 0xc * i + 4);  // events
    ufds[i].revents = 0;

    // Translate Wii to native events
    ufds[i].events = WiiSockMan::ConvertEvents(events, WiiSockMan::ConvertDirection::WiiToNative);
    DEBUG_LOG(IOS_NET,
              "IOCTL_SO_POLL(%u) "
              "Sock: %08x, Events: %08x, "
              "NativeEvents: %08x",
              i, (unsigned)wii_fd, (unsigned)events, (int)ufds[i].events);

    // Do not pass return-only events to the native poll
    ufds[i].events &= ~(POLLERR | POLLHUP | POLLNVAL | UNSUPPORTED_WSAPOLL);
  }

  // Prevents blocking emulation on a blocking poll
  if (!sm->AddPollCommand(command))
    return IPCReply(-SO_ENOMEM);
  return IPCReply::None();
}

IPCReply NetIPTopDevice::HandleGetHostByNameRequest(const IOCtlRequest& request)
{
  if (request.buffer_out_size != 0x460)
  {
    ERROR_LOG(IOS_NET, "Bad buffer size for IOCTL_SO_GETHOSTBYNAME");
    return IPCReply(-1);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const std::string hostname = mem_get_string(&memory, request.buffer_in, 0);
  hostent* remoteHost = gethostbyname(hostname.c_str());

  INFO_LOG(IOS_NET,
           "IOCTL_SO_GETHOSTBYNAME "
           "Address: %s, BufferIn: (%08x, %u), BufferOut: (%08x, %u)",
           hostname.c_str(), request.buffer_in, request.buffer_in_size, request.buffer_out,
           request.buffer_out_size);

  if (remoteHost == nullptr)
    return IPCReply(-1);

  for (int i = 0; remoteHost->h_aliases[i]; ++i)
  {
    DEBUG_LOG(IOS_NET, "alias%d:%s", i, remoteHost->h_aliases[i]);
  }

  for (int i = 0; remoteHost->h_addr_list[i]; ++i)
  {
    const u32 ip = common_swap32(*(u32*)(remoteHost->h_addr_list[i]));
    char text[64];
    snprintf(text, sizeof(text), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xff, (ip >> 8) & 0xff,
             ip & 0xff);
    const std::string ip_s = text;
    DEBUG_LOG(IOS_NET, "addr%d:%s", i, ip_s.c_str());
  }

  // Host name; located immediately after struct
  static constexpr u32 GETHOSTBYNAME_STRUCT_SIZE = 0x10;
  static constexpr u32 GETHOSTBYNAME_IP_LIST_OFFSET = 0x110;
  // Limit host name length to avoid buffer overflow.
  const auto name_length = static_cast<u32>(strlen(remoteHost->h_name)) + 1;
  if (name_length > (GETHOSTBYNAME_IP_LIST_OFFSET - GETHOSTBYNAME_STRUCT_SIZE))
  {
    ERROR_LOG(IOS_NET, "Hostname too long in IOCTL_SO_GETHOSTBYNAME");
    return IPCReply(-1);
  }
  mem_copy_to_emu(&memory, request.buffer_out + GETHOSTBYNAME_STRUCT_SIZE, remoteHost->h_name,
                  name_length);
  mem_write_u32(&memory, request.buffer_out + GETHOSTBYNAME_STRUCT_SIZE, request.buffer_out);

  // IP address list; located at offset 0x110.
  u32 num_ip_addr = 0;
  while (remoteHost->h_addr_list[num_ip_addr])
    num_ip_addr++;
  // Limit number of IP addresses to avoid buffer overflow.
  // (0x460 - 0x340) / sizeof(pointer) == 72
  static const u32 GETHOSTBYNAME_MAX_ADDRESSES = 71;
  num_ip_addr = std::min(num_ip_addr, GETHOSTBYNAME_MAX_ADDRESSES);
  for (u32 i = 0; i < num_ip_addr; ++i)
  {
    u32 addr = request.buffer_out + GETHOSTBYNAME_IP_LIST_OFFSET + i * 4;
    mem_write_u32_swap(&memory, *(u32*)(remoteHost->h_addr_list[i]), addr);
  }

  // List of pointers to IP addresses; located at offset 0x340.
  // This must be exact: PPC code to convert the struct hardcodes
  // this offset.
  static const u32 GETHOSTBYNAME_IP_PTR_LIST_OFFSET = 0x340;
  mem_write_u32(&memory, request.buffer_out + GETHOSTBYNAME_IP_PTR_LIST_OFFSET,
                request.buffer_out + 12);
  for (u32 i = 0; i < num_ip_addr; ++i)
  {
    u32 addr = request.buffer_out + GETHOSTBYNAME_IP_PTR_LIST_OFFSET + i * 4;
    mem_write_u32(&memory, request.buffer_out + GETHOSTBYNAME_IP_LIST_OFFSET + i * 4, addr);
  }
  mem_write_u32(&memory, 0,
                request.buffer_out + GETHOSTBYNAME_IP_PTR_LIST_OFFSET + num_ip_addr * 4);

  // Aliases - empty. (Hardware doesn't return anything.)
  mem_write_u32(&memory, request.buffer_out + GETHOSTBYNAME_IP_PTR_LIST_OFFSET + num_ip_addr * 4,
                request.buffer_out + 4);

  // Returned struct must be ipv4.
  ASSERT_MSG(IOS_NET, remoteHost->h_addrtype == AF_INET && remoteHost->h_length == sizeof(u32),
             "returned host info is not IPv4");
  mem_write_u16(&memory, AF_INET, request.buffer_out + 8);
  mem_write_u16(&memory, sizeof(u32), request.buffer_out + 10);

  return IPCReply(0);
}

IPCReply NetIPTopDevice::HandleICMPCancelRequest(const IOCtlRequest& request)
{
  ERROR_LOG(IOS_NET, "IOCTL_SO_ICMPCANCEL");
  return IPCReply(0);
}

IPCReply NetIPTopDevice::HandleGetInterfaceOptRequest(const IOCtlVRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 param = mem_read_u32(&memory, request.in_vectors[0].address);
  const u32 param2 = mem_read_u32(&memory, request.in_vectors[0].address + 4);
  const u32 param3 = mem_read_u32(&memory, request.io_vectors[0].address);
  const u32 param4 = mem_read_u32(&memory, request.io_vectors[1].address);
  u32 param5 = 0;

  if (param != 0xfffe)
  {
    WARN_LOG(IOS_NET, "GetInterfaceOpt: received invalid request with param0=%08x", param);
    return IPCReply(SO_ERROR_INVALID_REQUEST);
  }

  if (request.io_vectors[0].size >= 8)
  {
    param5 = mem_read_u32(&memory, request.io_vectors[0].address + 4);
  }

  INFO_LOG(IOS_NET,
           "IOCTLV_SO_GETINTERFACEOPT(%08X, %08X, %X, %X, %X) "
           "BufferIn: (%08x, %u), BufferIn2: (%08x, %u) ",
           param, param2, param3, param4, param5, request.in_vectors[0].address,
           request.in_vectors[0].size,
           request.in_vectors.size() > 1 ? request.in_vectors[1].address : 0,
           request.in_vectors.size() > 1 ? request.in_vectors[1].size : 0);

  switch (param2)
  {
  case 0xb003:  // dns server table
  {
    const u32 default_main_dns_resolver = ntohl(::inet_addr("8.8.8.8"));
    const u32 default_backup_dns_resolver = ntohl(::inet_addr("8.8.4.4"));
    u32 address = 0;
#ifdef _WIN32
    {
      PIP_ADAPTER_ADDRESSES AdapterAddresses = nullptr;
      ULONG OutBufferLength = 0;
      ULONG RetVal = 0, i;
      for (i = 0; i < 5; ++i)
      {
        RetVal = GetAdaptersAddresses(AF_INET, 0, nullptr, AdapterAddresses, &OutBufferLength);

        if (RetVal != ERROR_BUFFER_OVERFLOW)
        {
          break;
        }

        if (AdapterAddresses != nullptr)
        {
          FREE(AdapterAddresses);
        }

        AdapterAddresses = (PIP_ADAPTER_ADDRESSES)MALLOC(OutBufferLength);
        if (AdapterAddresses == nullptr)
        {
          RetVal = GetLastError();
          break;
        }
      }
      if (RetVal == NO_ERROR)
      {
        unsigned long dwBestIfIndex = 0;
        IPAddr dwDestAddr = static_cast<IPAddr>(default_main_dns_resolver);
        // If successful, output some information from the data we received
        PIP_ADAPTER_ADDRESSES AdapterList = AdapterAddresses;
        if (GetBestInterface(dwDestAddr, &dwBestIfIndex) == NO_ERROR)
        {
          while (AdapterList)
          {
            if (AdapterList->IfIndex == dwBestIfIndex && AdapterList->FirstDnsServerAddress &&
                AdapterList->OperStatus == IfOperStatusUp)
            {
              INFO_LOG(IOS_NET, "Name of valid interface: %s",
                       common_wchar_to_utf8_text(AdapterList->FriendlyName).str);
              INFO_LOG(
                  IOS_NET, "DNS: %u.%u.%u.%u",
                  (unsigned)u8(AdapterList->FirstDnsServerAddress->Address.lpSockaddr->sa_data[2]),
                  (unsigned)u8(AdapterList->FirstDnsServerAddress->Address.lpSockaddr->sa_data[3]),
                  (unsigned)u8(AdapterList->FirstDnsServerAddress->Address.lpSockaddr->sa_data[4]),
                  (unsigned)u8(AdapterList->FirstDnsServerAddress->Address.lpSockaddr->sa_data[5]));
              address = common_swap32(
                  *(u32*)(&AdapterList->FirstDnsServerAddress->Address.lpSockaddr->sa_data[2]));
              break;
            }
            AdapterList = AdapterList->Next;
          }
        }
      }
      if (AdapterAddresses != nullptr)
      {
        FREE(AdapterAddresses);
      }
    }
#elif (defined(__linux__) && !defined(ANDROID)) || defined(__APPLE__) || defined(__FreeBSD__) ||   \
    defined(__OpenBSD__) || defined(__NetBSD__) || defined(__HAIKU__)
    {
      if (res_init() == 0)
      {
        for (int i = 0; i < _res.nscount; i++)
        {
          // Find the first available IPv4 nameserver.
          sockaddr_in current = _res.nsaddr_list[i];
          if (current.sin_family == AF_INET)
          {
            address = ntohl(_res.nsaddr_list[i].sin_addr.s_addr);
            break;
          }
        }
      }
      else
      {
        WARN_LOG(IOS_NET, "Call to res_init failed");
      }
    }
#endif
    if (address == 0)
      address = default_main_dns_resolver;

    INFO_LOG(IOS_NET, "Primary DNS: %X", address);
    INFO_LOG(IOS_NET, "Secondary DNS: %X", default_backup_dns_resolver);

    mem_write_u32(&memory, address, request.io_vectors[0].address);
    mem_write_u32(&memory, default_backup_dns_resolver, request.io_vectors[0].address + 4);
    break;
  }
  case 0x1003:  // error
    mem_write_u32(&memory, 0, request.io_vectors[0].address);
    break;

  case 0x1004:  // mac address
  {
    const common_mac_address_t address = IOS::Net::GetMACAddress();
    mem_copy_to_emu(&memory, request.io_vectors[0].address, address.bytes, sizeof(address.bytes));
    break;
  }

  case 0x1005:  // link state
    mem_write_u32(&memory, 1, request.io_vectors[0].address);
    break;

  case 0x3001:  // hardcoded value
    mem_write_u32(&memory, 0x10, request.io_vectors[0].address);
    break;

  case 0x4002:  // ip addr numberHandle
    mem_write_u32(&memory, 1, request.io_vectors[0].address);
    break;

  case 0x4003:  // ip addr table
  {
    // XXX: this isn't exactly right; the buffer can be larger than 12 bytes,
    // in which case, depending on some interface settings, SO can write 12 more bytes
    mem_write_u32(&memory, 0xC, request.io_vectors[1].address);
    DefaultInterface net_interface;
    GetSystemDefaultInterfaceOrFallback(&net_interface);
    mem_write_u32(&memory, ntohl(net_interface.inet.s_addr), request.io_vectors[0].address);
    mem_write_u32(&memory, ntohl(net_interface.netmask.s_addr), request.io_vectors[0].address + 4);
    mem_write_u32(&memory, ntohl(net_interface.broadcast.s_addr),
                  request.io_vectors[0].address + 8);
    break;
  }

  case 0x4005:
    // get routing table size, which is almost always hardcoded to be 0x20 in IOS
    // on pc its often around 0x20 too so... meh
    mem_write_u32(&memory, 0x20, request.io_vectors[0].address);
    break;

  case 0x4006:  // get routing table
  {
    DefaultInterface net_interface;
    GetSystemDefaultInterfaceOrFallback(&net_interface);
    for (u32 i = 0; i < net_interface.routing_table.count; i++)
    {
      const InterfaceRouting& route = net_interface.routing_table.routes[i];
      mem_write_u32(&memory, ntohl(route.destination.s_addr),
                    request.io_vectors[0].address + param5);
      mem_write_u32(&memory, ntohl(route.netmask.s_addr),
                    request.io_vectors[0].address + param5 + 4);
      mem_write_u32(&memory, ntohl(route.gateway.s_addr),
                    request.io_vectors[0].address + param5 + 8);

      // write flags. unknown what they do but when gateway was 0 bit 0 was always 0
      mem_write_u32(&memory, route.gateway.s_addr == 0 ? 0 : 1,
                    request.io_vectors[0].address + param5 + 12);

      // some unknown
      mem_write_u64(&memory, 0x00, request.io_vectors[0].address + param5 + 16);
      param5 += 24;
      if (param5 >= param4)
        break;
    }

    mem_write_u32(&memory, param5, request.io_vectors[1].address);
    break;
  }

  case 0x6003:  // hardcoded value
    mem_write_u32(&memory, 0x80, request.io_vectors[0].address);
    break;

  case 0x600a:  // hardcoded value
    mem_write_u32(&memory, 0x80, request.io_vectors[0].address);
    break;

  case 0x600c:  // hardcoded value
    mem_write_u32(&memory, 0x80, request.io_vectors[0].address);
    break;

  case 0xb002:  // hardcoded value
    mem_write_u32(&memory, 2, request.io_vectors[0].address);
    break;

  default:
    ERROR_LOG(IOS_NET, "Unknown param2: %08X", param2);
    break;
  }

  return IPCReply(0);
}

IPCReply NetIPTopDevice::HandleSendToRequest(const IOCtlVRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.in_vectors[1].address);
  GetEmulationKernel().GetSocketManager()->DoSock(fd, request, IOCTLV_SO_SENDTO);
  return IPCReply::None();
}

IPCReply NetIPTopDevice::HandleRecvFromRequest(const IOCtlVRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 fd = mem_read_u32(&memory, request.in_vectors[0].address);
  GetEmulationKernel().GetSocketManager()->DoSock(fd, request, IOCTLV_SO_RECVFROM);
  return IPCReply::None();
}

IPCReply NetIPTopDevice::HandleGetAddressInfoRequest(const IOCtlVRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  addrinfo hints;
  const bool hints_valid = request.in_vectors.size() > 2 && request.in_vectors[2].size;

  if (hints_valid)
  {
    hints.ai_flags = mem_read_u32(&memory, request.in_vectors[2].address);
    hints.ai_family = mem_read_u32(&memory, request.in_vectors[2].address + 0x4);
    hints.ai_socktype = mem_read_u32(&memory, request.in_vectors[2].address + 0x8);
    hints.ai_protocol = mem_read_u32(&memory, request.in_vectors[2].address + 0xC);
    hints.ai_addrlen = mem_read_u32(&memory, request.in_vectors[2].address + 0x10);
    hints.ai_canonname = nullptr;
    hints.ai_addr = nullptr;
    hints.ai_next = nullptr;
  }

  // getaddrinfo allows a null pointer for the nodeName or serviceName strings
  // So we have to do a bit of juggling here.
  std::string nodeNameStr;
  const char* pNodeName = nullptr;
  if (!request.in_vectors.empty() && request.in_vectors[0].size > 0)
  {
    nodeNameStr =
        mem_get_string(&memory, request.in_vectors[0].address, request.in_vectors[0].size);
    if (const char* const patch =
            WC24PatchEngine::GetNetworkPatch(nodeNameStr.data(), nodeNameStr.size(), false))
    {
      nodeNameStr = patch;
    }
    pNodeName = nodeNameStr.c_str();
  }

  std::string serviceNameStr;
  const char* pServiceName = nullptr;
  if (request.in_vectors.size() > 1 && request.in_vectors[1].size > 0)
  {
    serviceNameStr =
        mem_get_string(&memory, request.in_vectors[1].address, request.in_vectors[1].size);
    pServiceName = serviceNameStr.c_str();
  }

  addrinfo* result = nullptr;
  int ret = getaddrinfo(pNodeName, pServiceName, hints_valid ? &hints : nullptr, &result);
  if (ret == 0)
  {
    u32 addr = request.io_vectors[0].address;
    u32 sockoffset = addr + 0x460;
    constexpr size_t WII_ADDR_INFO_SIZE = 0x20;
    for (addrinfo* result_iter = result; result_iter != nullptr; result_iter = result_iter->ai_next)
    {
      mem_write_u32(&memory, result_iter->ai_flags, addr);
      mem_write_u32(&memory, result_iter->ai_family, addr + 0x04);
      mem_write_u32(&memory, result_iter->ai_socktype, addr + 0x08);
      mem_write_u32(&memory, result_iter->ai_protocol, addr + 0x0C);
      mem_write_u32(&memory, (u32)result_iter->ai_addrlen, addr + 0x10);
      // what to do? where to put? the buffer of 0x834 doesn't allow space for this
      mem_write_u32(&memory, /*result->ai_cannonname*/ 0, addr + 0x14);

      if (result_iter->ai_addr)
      {
        mem_write_u32(&memory, sockoffset, addr + 0x18);
        mem_write_u8(&memory, result_iter->ai_addrlen & 0xFF, sockoffset);
        mem_write_u8(&memory, result_iter->ai_addr->sa_family & 0xFF, sockoffset + 0x01);
        mem_copy_to_emu(&memory, sockoffset + 0x2, result_iter->ai_addr->sa_data,
                        sizeof(result_iter->ai_addr->sa_data));
        sockoffset += 0x1C;
      }
      else
      {
        mem_write_u32(&memory, 0, addr + 0x18);
      }

      if (result_iter->ai_next)
      {
        mem_write_u32(&memory, addr + WII_ADDR_INFO_SIZE, addr + 0x1C);
      }
      else
      {
        mem_write_u32(&memory, 0, addr + 0x1C);
      }

      addr += WII_ADDR_INFO_SIZE;
    }

    freeaddrinfo(result);
  }
  else
  {
    const char* const hostname = pNodeName ? pNodeName : "(null)";
    const char* const service = pServiceName ? pServiceName : "(null)";
    const std::string hints_description{hints_valid ? DescribeHints(hints) : "(null)"};
    ERROR_LOG(IOS_NET,
              "getaddrinfo failed with error %d: %s\n"
              " - hostname: %s\n"
              " - service: %s\n"
              " - hints: %s",
              ret, GaiStrError(ret), hostname, service, hints_description.c_str());
    ret = SO_ERROR_HOST_NOT_FOUND;
  }

  request.Dump(system, GetDeviceName(), Common::Log::LogType::IOS_NET,
               Common::Log::LogLevel::LINFO);
  return IPCReply(ret);
}

IPCReply NetIPTopDevice::HandleICMPPingRequest(const IOCtlVRequest& request)
{
  struct
  {
    u8 length;
    u8 addr_family;
    u16 icmp_id;
    u32 ip;
  } ip_info;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 fd = mem_read_u32(&memory, request.in_vectors[0].address);
  const u32 num_ip = mem_read_u32(&memory, request.in_vectors[0].address + 4);
  const u64 timeout = mem_read_u64(&memory, request.in_vectors[0].address + 8);

  if (num_ip != 1)
  {
    INFO_LOG(IOS_NET, "IOCTLV_SO_ICMPPING %u IPs", num_ip);
  }

  ip_info.length = mem_read_u8(&memory, request.in_vectors[0].address + 16);
  ip_info.addr_family = mem_read_u8(&memory, request.in_vectors[0].address + 17);
  ip_info.icmp_id = mem_read_u16(&memory, request.in_vectors[0].address + 18);
  ip_info.ip = mem_read_u32(&memory, request.in_vectors[0].address + 20);

  if (ip_info.length != 8 || ip_info.addr_family != AF_INET)
  {
    INFO_LOG(IOS_NET,
             "IOCTLV_SO_ICMPPING strange IPInfo:\n"
             "length %x addr_family %x",
             (unsigned)ip_info.length, (unsigned)ip_info.addr_family);
  }

  INFO_LOG(IOS_NET, "IOCTLV_SO_ICMPPING %x", ip_info.ip);

  sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = common_swap32(ip_info.ip);
  memset(addr.sin_zero, 0, 8);

  u8 data[0x20];
  memset(data, 0, sizeof(data));
  s32 icmp_length = sizeof(data);

  if (request.in_vectors.size() > 1 && request.in_vectors[1].size == sizeof(data))
  {
    mem_copy_from_emu(&memory, data, request.in_vectors[1].address, request.in_vectors[1].size);
  }
  else
  {
    // TODO sequence number is incremented either statically, by
    // port, or by socket. Doesn't seem to matter, so we just leave
    // it 0
    ((u16*)data)[0] = common_swap16(ip_info.icmp_id);
    icmp_length = 22;
  }

  auto socket_manager = GetEmulationKernel().GetSocketManager();
  int ret = icmp_echo_req(socket_manager->GetHostSocket(fd), &addr, data, icmp_length);
  if (ret == icmp_length)
  {
    ret = icmp_echo_rep(socket_manager->GetHostSocket(fd), &addr, static_cast<u32>(timeout),
                        icmp_length);
  }

  // TODO proper error codes
  return IPCReply(0);
}
}  // namespace IOS::HLE
