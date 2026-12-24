/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/NetworkCapture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#endif

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/Network.h"
#include "Common/PcapFile.h"
#include "Common/RFile.h"
#include "Common/TimeUtil.h"
#include "Common/Timer.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"

/* Packets come from the CPU thread, the BBA thread and the network worker. Each one queues its
 * packet, and whichever finds no writer at work becomes it and writes everything queued, its own
 * and the others', so nobody waits on the file. */
typedef struct capture_packet
{
   mpsc_stack_node_t link; /* first: the drained chain is cast back */
   size_t size;
   uint8_t bytes[1];
} capture_packet_t;

/* A socket's TCP sequence numbers; past the table's room, sockets share the last one */
#define NUM_SEQUENCES 256
typedef struct socket_sequence
{
   int32_t socket;
   uint32_t read;
   uint32_t write;
   bool used;
} socket_sequence_t;

enum
{
   CAPTURE_CLOSED,
   CAPTURE_OPENING,
   CAPTURE_OPEN
};

typedef struct network_capture
{
   common_pcap_t file;
   mpsc_stack_t packets;
   socket_sequence_t sequences[NUM_SEQUENCES + 1];
   retro_atomic_int_t writing;
   retro_atomic_int_t file_state; /* CAPTURE_* */
} network_capture_t;

static network_capture_t s_capture;

/* Everything queued, in the order it came */
static void write_queued(void)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(mpsc_stack_drain(&s_capture.packets));
   while (node)
   {
      capture_packet_t *const packet = (capture_packet_t*)node;
      node                           = node->next;
      if (s_capture.file.fp)
         common_pcap_add_packet(&s_capture.file, packet->bytes, packet->size, NULL, 0);
      free(packet);
   }
}

/* The first thread here opens it; packets queued meanwhile wait for it */
static void open_file(void)
{
   char path[PATH_MAX_LENGTH];
   char game_id[CORE_GAME_ID_SIZE];
   char stamp[32] = "";
   struct tm local_time;

   if (retro_atomic_load_acquire_int(&s_capture.file_state) != CAPTURE_CLOSED
         || !retro_atomic_cas_int(&s_capture.file_state, CAPTURE_CLOSED, CAPTURE_OPENING))
      return;

   /* The boot's date */
   if (common_local_time((time_t)common_date_utc(), &local_time))
      strftime(stamp, sizeof(stamp), "%Y-%m-%d %Hh%Mm%Ss", &local_time);
   core_config_game_id(game_id, sizeof(game_id));
   snprintf(path, sizeof(path), "%s%s %s.pcap", common_file_user_path(D_DUMPSSL_IDX), game_id,
         stamp);
   common_pcap_open(&s_capture.file, path, COMMON_PCAP_LINK_ETHERNET);
   retro_atomic_store_release_int(&s_capture.file_state, CAPTURE_OPEN);
}

/* Whether everything is captured, to a file that is open then */
static bool captures_all(void)
{
   if (!config_get_bool(&MAIN_NETWORK_DUMP_AS_PCAP))
      return false;
   open_file();
   return true;
}

/* The socket's entry, made if it has none */
static socket_sequence_t *sequence_of(int32_t socket)
{
   uint32_t slot = (uint32_t)socket * 2654435761u % NUM_SEQUENCES;
   uint32_t i;

   for (i = 0; i < NUM_SEQUENCES; i++, slot = (slot + 1) % NUM_SEQUENCES)
   {
      socket_sequence_t *const entry = &s_capture.sequences[slot];
      if (entry->used && entry->socket == socket)
         return entry;
      if (!entry->used)
      {
         entry->used   = true;
         entry->socket = socket;
         entry->read   = 0;
         entry->write  = 0;
         return entry;
      }
   }
   return &s_capture.sequences[NUM_SEQUENCES];
}

static capture_packet_t *new_packet(size_t size)
{
   capture_packet_t *const packet =
         (capture_packet_t*)malloc(offsetof(capture_packet_t, bytes) + size);
   if (packet)
      packet->size = size;
   return packet;
}

static void queue_packet(capture_packet_t *packet)
{
   mpsc_stack_push(&s_capture.packets, &packet->link);
   /* Pairs with the writer's fence: it either sees this packet or this thread sees it gone */
   retro_atomic_thread_fence_seq_cst();

   for (;;)
   {
      if (retro_atomic_load_acquire_int(&s_capture.file_state) != CAPTURE_OPEN)
         return; /* written once the file is open */
      if (!retro_atomic_cas_int(&s_capture.writing, 0, 1))
         return; /* the writer at work takes this packet too */
      write_queued();
      retro_atomic_store_release_int(&s_capture.writing, 0);
      /* A packet queued after the drain, by a thread that saw this one still writing */
      retro_atomic_thread_fence_seq_cst();
      if (mpsc_stack_empty(&s_capture.packets))
         return;
   }
}

/* The data as an IP packet in an Ethernet frame */
static void capture_ipv4(bool is_read, const void *data, uint16_t length, int32_t socket,
      const struct sockaddr_in *from, const struct sockaddr_in *to)
{
   common_eth_header_t eth_header;
   common_ipv4_header_t ip_header;
   common_tcp_header_t tcp_header;
   common_udp_header_t udp_header;
   common_mac_address_t mac;
   const void *header;
   size_t header_size;
   capture_packet_t *packet;
   char *wireless_mac;
   uint8_t *out;
   int socket_type;
   socklen_t option_length = sizeof(socket_type);

   if (getsockopt(socket, SOL_SOCKET, SO_TYPE, (char*)&socket_type, &option_length) != 0
         || (socket_type != SOCK_STREAM && socket_type != SOCK_DGRAM))
      return;

   common_eth_header_init(&eth_header, NULL, NULL, COMMON_IPV4_ETHERTYPE);
   wireless_mac = config_get_string(&MAIN_WIRELESS_MAC);
   if (common_string_to_mac_address(wireless_mac, strlen(wireless_mac), &mac))
      *(is_read ? &eth_header.destination : &eth_header.source) = mac;
   free(wireless_mac);

   if (socket_type == SOCK_STREAM)
   {
      socket_sequence_t *const entry = sequence_of(socket);
      uint32_t *const sequence       = is_read ? &entry->read : &entry->write;

      common_tcp_header_init_data(&tcp_header, from, to, *sequence, (const uint8_t*)data, length);
      *sequence  += length;
      header      = &tcp_header;
      header_size = COMMON_TCP_HEADER_SIZE;
   }
   else
   {
      common_udp_header_init(&udp_header, from, to, length);
      header      = &udp_header;
      header_size = COMMON_UDP_HEADER_SIZE;
   }
   common_ipv4_header_init(&ip_header, (uint16_t)(header_size + length),
         socket_type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP, from, to);

   packet = new_packet(COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE + header_size + length);
   if (!packet)
      return;
   out = packet->bytes;
   memcpy(out, &eth_header, COMMON_ETH_HEADER_SIZE);
   out += COMMON_ETH_HEADER_SIZE;
   memcpy(out, &ip_header, COMMON_IPV4_HEADER_SIZE);
   out += COMMON_IPV4_HEADER_SIZE;
   memcpy(out, header, header_size);
   memcpy(out + header_size, data, length);
   queue_packet(packet);
}

static void capture(bool is_read, const void *data, size_t length, int32_t socket,
      const struct sockaddr *other)
{
   /* The caller has yet to look at what the socket did */
   const common_net_error_state_t state = common_net_error_state_save();
   struct sockaddr_in here;
   struct sockaddr_in peer;
   socklen_t here_size = sizeof(here);
   socklen_t peer_size = sizeof(peer);

   if (getsockname(socket, (struct sockaddr*)&here, &here_size) == 0
         && (other || getpeername(socket, (struct sockaddr*)&peer, &peer_size) == 0))
   {
      if (other)
         memcpy(&peer, other, sizeof(peer));
      capture_ipv4(is_read, data, (uint16_t)length, socket, is_read ? &peer : &here,
            is_read ? &here : &peer);
   }
   common_net_error_state_restore(&state);
}

static void append_raw(const char *suffix, const void *data, size_t length)
{
   char path[PATH_MAX_LENGTH];
   char game_id[CORE_GAME_ID_SIZE];

   core_config_game_id(game_id, sizeof(game_id));
   snprintf(path, sizeof(path), "%s%s%s", common_file_user_path(D_DUMPSSL_IDX), game_id, suffix);
   rfile_append(path, data, length);
}

void network_capture_new_socket(int32_t socket)
{
   if (captures_all())
   {
      socket_sequence_t *const entry = sequence_of(socket);
      entry->read                    = 0;
      entry->write                   = 0;
   }
}

void network_capture_ssl_read(const void *data, size_t length, int32_t socket)
{
   const bool all = captures_all();
   if (!config_get_bool(&MAIN_NETWORK_SSL_DUMP_READ))
      return;
   if (all)
      capture(true, data, length, socket, NULL);
   else
      append_raw("_read.bin", data, length);
}

void network_capture_ssl_write(const void *data, size_t length, int32_t socket)
{
   const bool all = captures_all();
   if (!config_get_bool(&MAIN_NETWORK_SSL_DUMP_WRITE))
      return;
   if (all)
      capture(false, data, length, socket, NULL);
   else
      append_raw("_write.bin", data, length);
}

void network_capture_read(const void *data, size_t length, int32_t socket,
      const struct sockaddr *from)
{
   if (captures_all())
      capture(true, data, length, socket, from);
}

void network_capture_write(const void *data, size_t length, int32_t socket,
      const struct sockaddr *to)
{
   if (captures_all())
      capture(false, data, length, socket, to);
}

void network_capture_frame(const void *data, size_t length)
{
   capture_packet_t *packet;

   if (!captures_all() || !config_get_bool(&MAIN_NETWORK_DUMP_BBA))
      return;
   packet = new_packet(length);
   if (!packet)
      return;
   memcpy(packet->bytes, data, length);
   queue_packet(packet);
}

void network_capture_close(void)
{
   uint32_t i;

   write_queued();
   common_pcap_close(&s_capture.file);
   retro_atomic_store_release_int(&s_capture.file_state, CAPTURE_CLOSED);
   for (i = 0; i <= NUM_SEQUENCES; i++)
      s_capture.sequences[i].used = false;
}
