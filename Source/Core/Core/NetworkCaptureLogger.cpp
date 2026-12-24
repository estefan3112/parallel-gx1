// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/NetworkCaptureLogger.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <cstdio>
#include <string>

#include "Common/FileUtil.h"
#include "Common/Network.h"
#include "Common/PcapFile.h"
#include "Common/RFile.h"
#include "Common/TimeUtil.h"
#include "Common/Timer.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"

namespace Core
{
static NetworkCaptureLogger s_none_logger(NetworkCaptureType::None);
static NetworkCaptureLogger s_raw_logger(NetworkCaptureType::Raw);
static NetworkCaptureLogger s_pcap_logger(NetworkCaptureType::PCAP);

NetworkCaptureLogger* NetworkLogger()
{
  if (config_get_bool(&MAIN_NETWORK_DUMP_AS_PCAP))
  {
    s_pcap_logger.OpenPCAP();
    return &s_pcap_logger;
  }
  if (config_get_bool(&MAIN_NETWORK_SSL_DUMP_READ) || config_get_bool(&MAIN_NETWORK_SSL_DUMP_WRITE))
  {
    return &s_raw_logger;
  }
  return &s_none_logger;
}

void ResetNetworkLogger()
{
  s_pcap_logger.Close();
}

void NetworkCaptureLogger::OpenPCAP()
{
  char stamp[32] = "";
  // the first thread here opens it; packets queued meanwhile wait for it
  if (retro_atomic_load_acquire_int(&m_file_state) != PCAP_CLOSED ||
      !retro_atomic_cas_int(&m_file_state, PCAP_CLOSED, PCAP_OPENING))
  {
    return;
  }
  std::tm local_time;
  // the boot's date
  if (common_local_time(static_cast<std::time_t>(common_date_utc()), &local_time))
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %Hh%Mm%Ss", &local_time);
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string filepath =
      std::string(common_file_user_path(D_DUMPSSL_IDX)) + game_id + " " + stamp + ".pcap";
  common_pcap_open(&m_file, filepath.c_str(), COMMON_PCAP_LINK_ETHERNET);
  retro_atomic_store_release_int(&m_file_state, PCAP_OPEN);
}

void NetworkCaptureLogger::Close()
{
  // Nothing logs any more; write what is still queued.
  WriteQueued();
  common_pcap_close(&m_file);
  retro_atomic_store_release_int(&m_file_state, PCAP_CLOSED);
  for (u32 i = 0; i <= SOCKET_SEQUENCES; i++)
    m_sequences[i].used = false;
}

/* The socket's entry, made if it has none */
NetworkCaptureLogger::SocketSequence* NetworkCaptureLogger::Sequence(s32 socket)
{
  u32 i, slot = static_cast<u32>(socket) * 2654435761u % SOCKET_SEQUENCES;
  for (i = 0; i < SOCKET_SEQUENCES; i++, slot = (slot + 1) % SOCKET_SEQUENCES)
  {
    SocketSequence* const entry = &m_sequences[slot];
    if (entry->used && entry->socket == socket)
      return entry;
    if (!entry->used)
    {
      entry->used = true;
      entry->socket = socket;
      entry->read = 0;
      entry->write = 0;
      return entry;
    }
  }
  return &m_sequences[SOCKET_SEQUENCES];
}

void NetworkCaptureLogger::OnNewSocket(s32 socket)
{
  if (m_type != NetworkCaptureType::PCAP)
    return;
  SocketSequence* const entry = Sequence(socket);
  entry->read = 0;
  entry->write = 0;
}

static void AppendRawSSL(const char* suffix, const void* data, std::size_t length)
{
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string filename = std::string(common_file_user_path(D_DUMPSSL_IDX)) + game_id + suffix;
  rfile_append(filename.c_str(), data, length);
}

void NetworkCaptureLogger::LogSSLRead(const void* data, std::size_t length, s32 socket)
{
  if (m_type == NetworkCaptureType::None || !config_get_bool(&MAIN_NETWORK_SSL_DUMP_READ))
    return;
  if (m_type == NetworkCaptureType::Raw)
    AppendRawSSL("_read.bin", data, length);
  else
    Log(LogType::Read, data, length, socket, nullptr);
}

void NetworkCaptureLogger::LogSSLWrite(const void* data, std::size_t length, s32 socket)
{
  if (m_type == NetworkCaptureType::None || !config_get_bool(&MAIN_NETWORK_SSL_DUMP_WRITE))
    return;
  if (m_type == NetworkCaptureType::Raw)
    AppendRawSSL("_write.bin", data, length);
  else
    Log(LogType::Write, data, length, socket, nullptr);
}

void NetworkCaptureLogger::LogRead(const void* data, std::size_t length, s32 socket, sockaddr* from)
{
  if (m_type == NetworkCaptureType::PCAP)
    Log(LogType::Read, data, length, socket, from);
}

void NetworkCaptureLogger::LogWrite(const void* data, std::size_t length, s32 socket, sockaddr* to)
{
  if (m_type == NetworkCaptureType::PCAP)
    Log(LogType::Write, data, length, socket, to);
}

void NetworkCaptureLogger::LogBBA(const void* data, std::size_t length)
{
  Packet* packet;
  if (m_type != NetworkCaptureType::PCAP || !config_get_bool(&MAIN_NETWORK_DUMP_BBA))
    return;

  // CEXIETHERNET's RecvHandlePacket and SendFromDirectFIFO run on different threads.
  packet = NewPacket(length);
  if (!packet)
    return;
  std::memcpy(packet->bytes, data, length);
  Queue(packet);
}

NetworkCaptureLogger::Packet* NetworkCaptureLogger::NewPacket(std::size_t size)
{
  Packet* const packet = static_cast<Packet*>(std::malloc(offsetof(Packet, bytes) + size));
  if (packet)
    packet->size = size;
  return packet;
}

/* Everything queued, written in the order it came */
void NetworkCaptureLogger::WriteQueued()
{
  for (mpsc_stack_node_t* node = mpsc_stack_reverse(mpsc_stack_drain(&m_packets)); node;)
  {
    Packet* const packet = reinterpret_cast<Packet*>(node);
    node = node->next;
    if (m_file.fp)
      common_pcap_add_packet(&m_file, packet->bytes, packet->size, nullptr, 0);
    std::free(packet);
  }
}

void NetworkCaptureLogger::Queue(Packet* packet)
{
  mpsc_stack_push(&m_packets, &packet->link);
  // Pairs with the writer's fence: it either sees this packet or this thread sees it gone.
  retro_atomic_thread_fence_seq_cst();

  for (;;)
  {
    if (retro_atomic_load_acquire_int(&m_file_state) != PCAP_OPEN)
      return;  // written once the file is open
    if (!retro_atomic_cas_int(&m_writing, 0, 1))
      return;  // the writer at work takes this packet too
    WriteQueued();
    retro_atomic_store_release_int(&m_writing, 0);
    // A packet queued after the drain, by a thread that saw this one still writing.
    retro_atomic_thread_fence_seq_cst();
    if (mpsc_stack_empty(&m_packets))
      return;
  }
}

void NetworkCaptureLogger::Log(LogType log_type, const void* data, std::size_t length, s32 socket,
                               sockaddr* other)
{
  const common_net_error_state_t state = common_net_error_state_save();
  sockaddr_in sock;
  sockaddr_in peer;
  sockaddr_in* from;
  sockaddr_in* to;
  socklen_t sock_len = sizeof(sock);
  socklen_t peer_len = sizeof(sock);

  if (getsockname(socket, reinterpret_cast<sockaddr*>(&sock), &sock_len) != 0 ||
      (other == nullptr && getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peer_len) != 0))
  {
    common_net_error_state_restore(&state);
    return;
  }

  if (log_type == LogType::Read)
  {
    from = other ? reinterpret_cast<sockaddr_in*>(other) : &peer;
    to = &sock;
  }
  else
  {
    from = &sock;
    to = other ? reinterpret_cast<sockaddr_in*>(other) : &peer;
  }

  LogIPv4(log_type, static_cast<const u8*>(data), static_cast<u16>(length), socket, *from, *to);
  common_net_error_state_restore(&state);
}

void NetworkCaptureLogger::LogIPv4(LogType log_type, const u8* data, u16 length, s32 socket,
                                   const sockaddr_in& from, const sockaddr_in& to)
{
  int socket_type;
  socklen_t option_length = sizeof(int);
  Packet* packet;
  u8* out;

  if (getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&socket_type),
                 &option_length) != 0 ||
      (socket_type != SOCK_STREAM && socket_type != SOCK_DGRAM))
  {
    return;
  }

  common_eth_header_t ethernet_header;
  common_eth_header_init(&ethernet_header, nullptr, nullptr, COMMON_IPV4_ETHERTYPE);
  common_mac_address_t mac;
  char* const wireless_mac = config_get_string(&MAIN_WIRELESS_MAC);
  const bool mac_valid =
      common_string_to_mac_address(wireless_mac, std::strlen(wireless_mac), &mac);
  std::free(wireless_mac);
  if (mac_valid)
  {
    auto& mac_address =
        (log_type == LogType::Write) ? ethernet_header.source : ethernet_header.destination;
    mac_address = mac;
  }

  if (socket_type == SOCK_STREAM)
  {
    SocketSequence* const entry = Sequence(socket);
    u32& sequence_number = (log_type == LogType::Read) ? entry->read : entry->write;
    common_tcp_header_t tcp_header;
    common_tcp_header_init_data(&tcp_header, &from, &to, sequence_number, data, length);
    sequence_number += static_cast<u32>(length);
    common_ipv4_header_t ip_header;
    common_ipv4_header_init(&ip_header, COMMON_TCP_HEADER_SIZE + length, IPPROTO_TCP, &from, &to);
    packet = NewPacket(COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE + COMMON_TCP_HEADER_SIZE +
                       length);
    if (!packet)
      return;
    out = packet->bytes;
    std::memcpy(out, &ethernet_header, COMMON_ETH_HEADER_SIZE);
    out += COMMON_ETH_HEADER_SIZE;
    std::memcpy(out, &ip_header, COMMON_IPV4_HEADER_SIZE);
    out += COMMON_IPV4_HEADER_SIZE;
    std::memcpy(out, &tcp_header, COMMON_TCP_HEADER_SIZE);
    out += COMMON_TCP_HEADER_SIZE;
  }
  else
  {
    common_udp_header_t udp_header;
    common_udp_header_init(&udp_header, &from, &to, length);
    common_ipv4_header_t ip_header;
    common_ipv4_header_init(&ip_header, COMMON_UDP_HEADER_SIZE + length, IPPROTO_UDP, &from, &to);
    packet = NewPacket(COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE + COMMON_UDP_HEADER_SIZE +
                       length);
    if (!packet)
      return;
    out = packet->bytes;
    std::memcpy(out, &ethernet_header, COMMON_ETH_HEADER_SIZE);
    out += COMMON_ETH_HEADER_SIZE;
    std::memcpy(out, &ip_header, COMMON_IPV4_HEADER_SIZE);
    out += COMMON_IPV4_HEADER_SIZE;
    std::memcpy(out, &udp_header, COMMON_UDP_HEADER_SIZE);
    out += COMMON_UDP_HEADER_SIZE;
  }

  std::memcpy(out, data, length);
  Queue(packet);
}
}  // namespace Core
