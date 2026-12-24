/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif

#include "Core/HW/EXI/BBA/BBA.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>

#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NetSocket.h"
#include "Common/Network.h"
#include "Common/Swap.h"
#include "Common/Thread.h"

#define NET_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__
#define NET_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* A network of the adapter, a router that is not there, and through it the network of the host:
 * each connection of the program is a socket here. */

#define TCP_FLAG_FIN 0x01
#define TCP_FLAG_SYN 0x02
#define TCP_FLAG_RST 0x04
#define TCP_FLAG_PSH 0x08
#define TCP_FLAG_ACK 0x10

#define PORT_DNS 53
#define PORT_DHCP 67

/* The segments sent to the program and not acknowledged, for a connection */
#define MAX_SEGMENTS 4
#define MAX_SEGMENT_DATA 440
#define MAX_DATAGRAM_DATA 1500
/* Max 10 at same time, I think most gc game had a limit of 8 in the GC framework */
#define MAX_CONNECTIONS 10

/* In milliseconds of the core's clock */
#define RESEND_TIME 1000
#define CONNECT_TIME 3000
#define POKE_TIME 100

/* What waits for the thread, the largest frames, and what is kept free of them for the rest */
#define REQUEST_RING_SIZE (64 * 1024)
#define REQUEST_RESERVE 64

typedef enum net_status
{
   NET_DONE,
   NET_NOT_READY,
   NET_DISCONNECTED,
   NET_ERROR
} net_status_t;

typedef enum tcp_state
{
   TCP_NONE,
   TCP_CONNECTING,
   TCP_CONNECTED,
   TCP_FAILED
} tcp_state_t;

/* One that is resent until it is acknowledged */
typedef struct tcp_segment
{
   u64 tick;
   u32 seq_id;
   common_net_frame_t frame;
   bool is_used;
} tcp_segment_t;

/* Addresses and ports are in network order, but for sockets' own calls (NetSocket.h) */
typedef struct net_connection
{
   u64 delay;
   u64 poke_time;
   u32 ip; /* 0 where there is none */
   int fd; /* nonblocking, or -1 */
   int protocol;
   tcp_state_t tcp_state;
   u32 seq_num;
   u32 ack_num;
   u16 local;
   u16 remote;
   u16 window_size;
   bool is_ready;
   common_mac_address_t bba_mac;
   common_mac_address_t my_mac;
   struct sockaddr_in from;
   struct sockaddr_in to;
   tcp_segment_t segments[MAX_SEGMENTS];
} net_connection_t;

typedef struct arp_entry
{
   u32 ip;
   common_mac_address_t mac;
} arp_entry_t;

/* What the CPU thread asks of the network's, each a header in the ring, and a frame's bytes */
typedef enum net_request_kind
{
   REQUEST_FRAME,
   REQUEST_START,
   REQUEST_STOP
} net_request_kind_t;

typedef struct net_request
{
   u16 kind;
   u16 size;
} net_request_t;

struct bba_builtin
{
   struct exi_ethernet *eth;
   sthread_t *thread;
   retro_spsc_t requests;
   common_flag_t is_receiving;
   common_flag_t is_stopping;

   /* All else is the thread's, while there is one */
   char *dns_address; /* owned, as local_address */
   char *local_address;
   arp_entry_t *arp_table; /* the addresses given MACs, sorted */
   u32 arp_count;
   u32 arp_capacity;
   u32 current_ip;
   u32 router_ip;
   common_mac_address_t current_mac;
   common_mac_address_t router_mac;
   int upnp_listener;
   u16 ip_frame_id;
   bool is_idle; /* nothing went to the program since it last looked for more */
   net_connection_t connections[MAX_CONNECTIONS];
   u8 request_frame[COMMON_MAX_FRAME_SIZE];
};

static u64 net_ticks(void)
{
   return (u64)DT_TO_MS(core_clock_now());
}

static u32 ip_value(const common_ip_address_t *address)
{
   u32 ip;
   memcpy(&ip, address->bytes, sizeof(ip));
   return ip;
}

/* What goes to the program */

/* The IP identification, new for each, and the checksum with it */
static void net_number_frame(struct bba_builtin *net, common_net_frame_t *frame)
{
   u8 *const ip = frame->bytes + COMMON_ETH_HEADER_SIZE;
   u16 ether_type;
   u16 header_size;

   if (!common_net_frame_ether_type(frame->bytes, frame->size, &ether_type)
         || ether_type != COMMON_IPV4_ETHERTYPE
         || frame->size < COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE)
      return;
   header_size = (u16)((ip[0] & 0xf) * 4);
   if (frame->size < COMMON_ETH_HEADER_SIZE + header_size)
      return;
   common_write_be16(ip + offsetof(common_ipv4_header_t, identification), ++net->ip_frame_id);
   common_write_be16(ip + offsetof(common_ipv4_header_t, header_checksum), 0);
   common_write_be16(ip + offsetof(common_ipv4_header_t, header_checksum),
         common_net_checksum(ip, header_size, 0));
}

/* The frame built in the adapter's room for the next one goes */
static void net_push(struct bba_builtin *net, common_net_frame_t *frame)
{
   net_number_frame(net, frame);
   if (frame->size < 64)
   {
      memset(frame->bytes + frame->size, 0, 64 - frame->size);
      frame->size = 64;
   }
   exi_ethernet_push_frame(net->eth);
   net->is_idle = false;
}

static void net_push_copy(struct bba_builtin *net, const u8 *data, u32 size)
{
   common_net_frame_t *const frame = exi_ethernet_frame(net->eth);
   memcpy(frame->bytes, data, size);
   frame->size = (u16)size;
   net_push(net, frame);
}

static void net_push_tcp(struct bba_builtin *net, const common_tcp_packet_t *packet)
{
   common_net_frame_t *const frame = exi_ethernet_frame(net->eth);
   if (common_tcp_packet_build(packet, frame))
      net_push(net, frame);
}

static void net_push_udp(struct bba_builtin *net, const common_udp_packet_t *packet)
{
   common_net_frame_t *const frame = exi_ethernet_frame(net->eth);
   if (common_udp_packet_build(packet, frame))
      net_push(net, frame);
}

/* The sockets */

static void connection_close_socket(net_connection_t *connection)
{
   net_close(connection->fd);
   connection->fd = -1;
}

static void socket_address(struct sockaddr_in *address, u32 ip, u16 port)
{
   memset(address, 0, sizeof(*address));
   address->sin_family      = AF_INET;
   address->sin_addr.s_addr = ip;
   address->sin_port        = htons(port);
}

/* If the socket isn't bound, the system will pick the interface to use automatically. This might
 * result in the source IP address changing when talking to the same peer and multiple interfaces or
 * IP addresses can reach the socket's peer. */
static void tcp_connect(net_connection_t *connection, u32 dest, u16 port, u32 local_ip)
{
   struct sockaddr_in address;

   connection_close_socket(connection);
   connection->tcp_state = TCP_FAILED;
   connection->fd        = (int)socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
   if (connection->fd < 0)
      return;
   net_set_blocking(connection->fd, false);
   common_net_set_platform_socket_options(connection->fd);

   socket_address(&address, local_ip, 0);
   (void)bind(connection->fd, (const struct sockaddr*)&address, sizeof(address));

   /* this goes on in the background; tcp_update_state follows it */
   socket_address(&address, dest, port);
   (void)connect(connection->fd, (const struct sockaddr*)&address, sizeof(address));
   connection->tcp_state = TCP_CONNECTING;
}

static void tcp_send(net_connection_t *connection, const u8 *data, u32 size)
{
   if (connection->fd >= 0)
      net_tcp_send(connection->fd, data, size);
}

static net_status_t tcp_receive(net_connection_t *connection, u8 *data, u32 capacity, u32 *size)
{
   int got;
   *size = 0;
   if (connection->fd < 0)
      return NET_DISCONNECTED;
   got = net_tcp_recv(connection->fd, data, capacity);
   if (got < 0)
      return NET_DISCONNECTED;
   *size = (u32)got;
   return got ? NET_DONE : NET_NOT_READY;
}

/* Whether a connect that goes on has ended, and how */
static tcp_state_t tcp_connect_result(int fd)
{
   struct timeval no_time;
   struct sockaddr_in peer;
   socklen_t size;
   fd_set write_fds;
   fd_set except_fds;
   int error = 0;

   no_time.tv_sec  = 0;
   no_time.tv_usec = 0;
   FD_ZERO(&write_fds);
   FD_ZERO(&except_fds);
   FD_SET(fd, &write_fds);
   FD_SET(fd, &except_fds);

   if (select(fd + 1, NULL, &write_fds, &except_fds, &no_time) < 0)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Failed to get BBA socket connection state: %s",
            common_net_str_error());
      return TCP_CONNECTING;
   }
   if (!FD_ISSET(fd, &write_fds) && !FD_ISSET(fd, &except_fds))
      return TCP_CONNECTING;

   size = sizeof(error);
   if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&error, &size) != 0)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Failed to get BBA socket error state: %s",
            common_net_str_error());
      return TCP_FAILED;
   }
   if (error != 0)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "BBA connect failed (err=%d): %s", error,
            common_net_decode_error(error));
      return TCP_FAILED;
   }

   /* The peer's name ensures the socket is connected */
   size = sizeof(peer);
   if (getpeername(fd, (struct sockaddr*)&peer, &size) != 0)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "BBA connect failed to get peername: %s",
            common_net_str_error());
      return TCP_FAILED;
   }
   common_log(NET_LOG(COMMON_LOG_LINFO), "BBA connect succeeded");
   return TCP_CONNECTED;
}

static bool udp_set_option(int fd, int level, int name, const void *value, size_t size,
      const char *what)
{
   if (setsockopt(fd, level, name, (const char*)value, (socklen_t)size) == 0)
      return true;
   common_log(NET_LOG(COMMON_LOG_LERROR), "setsockopt failed to %s: %s", what,
         common_net_str_error());
   return false;
}

static bool udp_bind_to(int fd, u32 ip, u16 port)
{
   struct sockaddr_in address;
   socket_address(&address, ip, port);
   return bind(fd, (const struct sockaddr*)&address, sizeof(address)) == 0;
}

/* The SSDP multicast */
static bool udp_bind_ssdp(int fd, u32 local_ip)
{
   struct ip_mreq group;
   const int on    = 1;
   const char loop = 1;
   u32 interface_ip = local_ip;

   udp_set_option(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on), "reuse SSDP address");
#ifdef SO_REUSEPORT
   udp_set_option(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on), "reuse SSDP port");
#endif
   udp_set_option(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop), "set SSDP loopback");

   if (!udp_bind_to(fd, htonl(INADDR_ANY), COMMON_SSDP_PORT))
   {
      common_log(NET_LOG(COMMON_LOG_LWARNING), "bind with SSDP port and INADDR_ANY failed: %s",
            common_net_str_error());
      if (!udp_bind_to(fd, local_ip, COMMON_SSDP_PORT))
      {
         common_log(NET_LOG(COMMON_LOG_LERROR), "bind with SSDP port failed: %s",
               common_net_str_error());
         return false;
      }
   }

   if (!udp_set_option(fd, IPPROTO_IP, IP_MULTICAST_IF, &interface_ip, sizeof(interface_ip),
         "bind to the network interface"))
      return false;

   /* NB: Other groups aren't supported because of HLE */
   memset(&group, 0, sizeof(group));
   group.imr_multiaddr.s_addr = ip_value(&common_ip_addr_ssdp);
   group.imr_interface.s_addr = local_ip;
   if (!udp_set_option(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group),
         "subscribe to SSDP multicast group"))
      return false;
   common_log(NET_LOG(COMMON_LOG_LINFO), "SSDP multicast membership successful");
   return true;
}

/* Port 0 is any port */
static bool udp_bind(net_connection_t *connection, u16 port, u32 local_ip)
{
   connection_close_socket(connection);
   connection->fd = (int)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (connection->fd < 0)
      return false;
   net_set_blocking(connection->fd, false);

   if (port == COMMON_SSDP_PORT ? udp_bind_ssdp(connection->fd, local_ip)
                                : udp_bind_to(connection->fd, local_ip, port))
      return true;
   connection_close_socket(connection);
   return false;
}

/* The connections */

/* The one on this port of the program's, for 0 none, or else a free one; NULL where there is no
 * more */
static net_connection_t *net_find_slot(struct bba_builtin *net, u16 local)
{
   u32 i;
   if (local)
   {
      for (i = 0; i < MAX_CONNECTIONS; i++)
         if (net->connections[i].ip != 0 && net->connections[i].local == local)
            return &net->connections[i];
   }
   for (i = 0; i < MAX_CONNECTIONS; i++)
      if (net->connections[i].ip == 0)
         return &net->connections[i];
   common_log(NET_LOG(COMMON_LOG_LWARNING), "The BBA has no more than %d connections",
         MAX_CONNECTIONS);
   return NULL;
}

static net_connection_t *net_find_tcp(struct bba_builtin *net, u16 local, u16 remote, u32 ip)
{
   u32 i;
   for (i = 0; i < MAX_CONNECTIONS; i++)
   {
      net_connection_t *const connection = &net->connections[i];
      if (ip != 0 && connection->ip == ip && connection->remote == remote
            && connection->local == local)
         return connection;
   }
   return NULL;
}

static void net_clear_connections(struct bba_builtin *net)
{
   u32 i;
   for (i = 0; i < MAX_CONNECTIONS; i++)
   {
      connection_close_socket(&net->connections[i]);
      net->connections[i].ip = 0;
   }
}

static void connection_clear_segments(net_connection_t *connection)
{
   int i;
   for (i = 0; i < MAX_SEGMENTS; i++)
      connection->segments[i].is_used = false;
}

static void connection_init_packet(const net_connection_t *connection,
      common_tcp_packet_t *packet, u16 flags)
{
   common_tcp_packet_init(packet, &connection->bba_mac, &connection->my_mac, &connection->from,
         &connection->to, connection->seq_num, connection->ack_num, flags);
}

/* One with no data */
static void net_reply_tcp(struct bba_builtin *net, const net_connection_t *connection, u16 flags)
{
   common_tcp_packet_t packet;
   connection_init_packet(connection, &packet, flags);
   net_push_tcp(net, &packet);
}

static void net_finish_tcp(struct bba_builtin *net, net_connection_t *connection)
{
   net_reply_tcp(net, connection, TCP_FLAG_FIN | TCP_FLAG_ACK | TCP_FLAG_RST);
   connection_clear_segments(connection);
   connection->ip = 0;
}

/* The addresses */

/* Where ip is in the table, or is to go */
static u32 arp_find(const struct bba_builtin *net, u32 ip)
{
   u32 low  = 0;
   u32 high = net->arp_count;
   while (low < high)
   {
      const u32 mid = low + (high - low) / 2;
      if (net->arp_table[mid].ip < ip)
         low = mid + 1;
      else
         high = mid;
   }
   return low;
}

static void arp_set(struct bba_builtin *net, u32 ip, const common_mac_address_t *mac)
{
   const u32 at = arp_find(net, ip);

   if (at < net->arp_count && net->arp_table[at].ip == ip)
   {
      net->arp_table[at].mac = *mac;
      return;
   }
   if (net->arp_count == net->arp_capacity)
   {
      const u32 capacity       = net->arp_capacity ? net->arp_capacity * 2 : 64;
      arp_entry_t *const grown =
         (arp_entry_t*)realloc(net->arp_table, capacity * sizeof(*grown));
      if (!grown)
         return;
      net->arp_table    = grown;
      net->arp_capacity = capacity;
   }
   memmove(net->arp_table + at + 1, net->arp_table + at,
         (net->arp_count - at) * sizeof(*net->arp_table));
   net->arp_table[at].ip  = ip;
   net->arp_table[at].mac = *mac;
   net->arp_count++;
}

/* An address seen the first time gets a MAC of its own */
static common_mac_address_t arp_resolve(struct bba_builtin *net, u32 ip)
{
   const u32 at = arp_find(net, ip);
   common_mac_address_t mac;
   if (at < net->arp_count && net->arp_table[at].ip == ip)
      return net->arp_table[at].mac;
   mac = common_mac_address_generate(COMMON_MAC_CONSUMER_BBA);
   arp_set(net, ip, &mac);
   return mac;
}

/* What the program sends */

static void net_handle_arp(struct bba_builtin *net, const common_arp_packet_t *packet)
{
   const common_arp_header_t *const request = &packet->arp_header;
   common_net_frame_t *frame;
   common_arp_packet_t response;
   common_mac_address_t target;

   /* An ARP probe to itself (RFC 5227) is sometimes used to prevent IP collision */
   if (memcmp(request->sender_address.bytes, net->current_mac.bytes, COMMON_MAC_ADDRESS_SIZE) == 0
         && request->sender_ip == 0 && request->target_ip == net->current_ip)
      return;

   common_arp_packet_init(&response, &net->current_mac, &net->router_mac);
   target = arp_resolve(net, request->target_ip);
   common_arp_header_init(&response.arp_header, request->target_ip, &target, net->current_ip,
         &net->current_mac);
   frame = exi_ethernet_frame(net->eth);
   if (common_arp_packet_build(&response, frame))
      net_push(net, frame);
}

static void net_handle_dhcp(struct bba_builtin *net, const common_udp_packet_t *packet)
{
   static const u8 day[]         = { 0, 1, 0x51, 0x80 };
   static const u8 offer[]       = { 2 };
   static const u8 ack[]         = { 5 };
   static const u8 subnet_mask[] = { 255, 255, 255, 0 };
   static const u8 domain_name[] = { 0x6c, 0x61, 0x6e }; /* "lan" */
   common_dhcp_packet_t request;
   common_dhcp_packet_t reply;
   common_udp_packet_t response;
   struct sockaddr_in from;
   struct sockaddr_in to;
   u8 reply_bytes[COMMON_DHCP_BODY_SIZE + COMMON_MAX_DHCP_OPTIONS_SIZE + 4];
   u8 router[4];
   u8 broadcast[4];
   size_t reply_size;
   bool is_discover;

   common_dhcp_packet_parse(&request, packet->data, packet->data_size);
   socket_address(&from, net->router_ip, PORT_DHCP);
   socket_address(&to, net->current_ip, 0);
   to.sin_port = packet->udp_header.source_port;
   memcpy(router, &net->router_ip, sizeof(router));
   memcpy(broadcast, router, sizeof(broadcast));
   broadcast[3] = 255;

   common_dhcp_packet_init(&reply);
   common_dhcp_body_init(&reply.body, request.body.transaction_id, &net->current_mac,
         net->current_ip, net->router_ip);

   /* The first option is the message type; a discover gets an offer. The others are of our emulated
    * LAN: the server, the times of the lease, its renewal and its rebinding, the subnet mask, the
    * broadcast's address, the DNS server, the domain, the router and the end. */
   is_discover = request.options_size < 3 || request.options[1] == 0 || request.options[2] == 1;
   common_dhcp_packet_add_option(&reply, 53, is_discover ? offer : ack, 1);
   common_dhcp_packet_add_option(&reply, 54, router, sizeof(router));
   common_dhcp_packet_add_option(&reply, 51, day, sizeof(day));
   common_dhcp_packet_add_option(&reply, 58, day, sizeof(day));
   common_dhcp_packet_add_option(&reply, 59, day, sizeof(day));
   common_dhcp_packet_add_option(&reply, 1, subnet_mask, sizeof(subnet_mask));
   common_dhcp_packet_add_option(&reply, 28, broadcast, sizeof(broadcast));
   common_dhcp_packet_add_option(&reply, 6, router, sizeof(router));
   common_dhcp_packet_add_option(&reply, 15, domain_name, sizeof(domain_name));
   common_dhcp_packet_add_option(&reply, 3, router, sizeof(router));
   common_dhcp_packet_add_option(&reply, 255, NULL, 0);

   reply_size = common_dhcp_packet_build(&reply, reply_bytes, sizeof(reply_bytes));
   common_udp_packet_init(&response, &net->current_mac, &net->router_mac, &from, &to, reply_bytes,
         (u16)reply_size);
   net_push_udp(net, &response);
}

/* The program acknowledged all before ack_num: the segments of it are done with, and what is left
 * of one is all that is sent of it again */
static void connection_acknowledge(net_connection_t *connection, u32 ack_num)
{
   int i;
   for (i = 0; i < MAX_SEGMENTS; i++)
   {
      tcp_segment_t *const segment = &connection->segments[i];
      common_tcp_packet_t packet;
      common_net_frame_t trimmed;
      u16 done;

      if (!segment->is_used || segment->seq_id >= ack_num
            || !common_net_frame_tcp_packet(segment->frame.bytes, segment->frame.size, &packet))
         continue;

      if (segment->seq_id + packet.data_size <= ack_num)
      {
         segment->is_used = false;
         if (!connection->is_ready && !connection->segments[0].is_used)
            connection->is_ready = true;
         continue;
      }

      done                              = (u16)(ack_num - segment->seq_id);
      packet.data                      += done;
      packet.data_size                 -= done;
      segment->seq_id                  += done;
      packet.tcp_header.sequence_number = htonl(segment->seq_id);
      /* the data is in the segment's frame, so the new one is built aside first */
      if (common_tcp_packet_build(&packet, &trimmed))
         segment->frame = trimmed;
   }
}

static void net_open_tcp(struct bba_builtin *net, const common_tcp_packet_t *packet)
{
   const common_tcp_header_t *const tcp_header = &packet->tcp_header;
   const u32 ip                        = ip_value(&packet->ip_header.destination_addr);
   net_connection_t *const connection  = net_find_slot(net, 0);

   if (!connection || ip == 0)
      return;
   connection->delay       = net_ticks();
   connection->poke_time   = 0;
   connection->local       = tcp_header->source_port;
   connection->remote      = tcp_header->destination_port;
   connection->ack_num     = ntohl(tcp_header->sequence_number) + 1;
   connection->seq_num     = 0x1000000;
   connection->window_size = ntohs(tcp_header->window_size);
   connection->protocol    = IPPROTO_TCP;
   connection_clear_segments(connection);
   socket_address(&connection->from, ip, 0);
   connection->from.sin_port = tcp_header->destination_port;
   socket_address(&connection->to, ip_value(&packet->ip_header.source_addr), 0);
   connection->to.sin_port   = tcp_header->source_port;
   connection->bba_mac       = net->current_mac;
   connection->my_mac        = arp_resolve(net, ip);
   connection->is_ready      = false;
   connection->ip            = ip;

   tcp_connect(connection, ip, ntohs(tcp_header->destination_port), net->current_ip);
}

static void net_handle_tcp(struct bba_builtin *net, const common_tcp_packet_t *packet)
{
   const common_ipv4_header_t *const ip_header = &packet->ip_header;
   const common_tcp_header_t *const tcp_header = &packet->tcp_header;
   const u32 seq_num = ntohl(tcp_header->sequence_number);
   const u16 flags   = ntohs(tcp_header->properties) & 0xfff;
   net_connection_t *const connection = net_find_tcp(net, tcp_header->source_port,
         tcp_header->destination_port, ip_value(&ip_header->destination_addr));

   if (!connection)
   {
      if ((flags & (TCP_FLAG_SYN | TCP_FLAG_ACK | TCP_FLAG_FIN | TCP_FLAG_RST)) == TCP_FLAG_SYN)
         net_open_tcp(net, packet);
      return;
   }

   if (flags & (TCP_FLAG_FIN | TCP_FLAG_RST))
   {
      connection->ack_num += 1 + (u32)packet->data_size;
      net_finish_tcp(net, connection);
      if (packet->data_size)
         tcp_send(connection, packet->data, packet->data_size);
      connection_close_socket(connection);
   }
   else if (flags == (TCP_FLAG_SYN | TCP_FLAG_ACK))
   {
      connection->seq_num++;
      connection->ack_num  = seq_num + 1;
      connection->is_ready = true;
      net_reply_tcp(net, connection, TCP_FLAG_ACK);
   }
   else if (!(flags & TCP_FLAG_SYN))
   {
      const int size = ntohs(ip_header->total_len) - COMMON_IPV4_HEADER_DEFINED_SIZE(ip_header)
         - common_tcp_header_size(tcp_header);
      if (size > 0)
      {
         if ((s32)(seq_num - connection->ack_num) >= 0 && packet->data_size >= size)
         {
            tcp_send(connection, packet->data, (u32)size);
            connection->ack_num += (u32)size;
         }
         net_reply_tcp(net, connection, TCP_FLAG_ACK);
      }
      connection->window_size = ntohs(tcp_header->window_size);
      if (flags & TCP_FLAG_ACK)
         connection_acknowledge(connection, ntohl(tcp_header->acknowledgement_number));
   }
}

/* A UDP one, on a port of the program's */
static void connection_init_udp(struct bba_builtin *net, net_connection_t *connection, u32 ip,
      u16 local, u16 remote, u32 from_ip, u32 to_ip)
{
   connection->ip       = ip;
   connection->local    = local;
   connection->remote   = remote;
   connection->protocol = IPPROTO_UDP;
   connection->bba_mac  = net->current_mac;
   connection->my_mac   = net->router_mac;
   socket_address(&connection->from, from_ip, 0);
   connection->from.sin_port = remote;
   socket_address(&connection->to, to_ip, 0);
   connection->to.sin_port   = local;
}

/* This is a little hack, some games open a UDP port and listen to it. We open it on our side
 * manually. */
static void net_listen_udp(struct bba_builtin *net, u16 port)
{
   net_connection_t *const connection = net_find_slot(net, htons(port));
   if (!connection || connection->ip != 0)
      return;
   connection_init_udp(net, connection, net->router_ip, htons(port), htons(port), 0,
         net->current_ip);
   if (!udp_bind(connection, port, net->current_ip))
      common_msg_alert(NET_ALERT,
            "Couldn't open port %u. This might stop the game's LAN mode from working properly.",
            (unsigned)port);
}

static void net_handle_udp(struct bba_builtin *net, const common_udp_packet_t *packet)
{
   const common_udp_header_t *const udp_header = &packet->udp_header;
   const u32 destination = ip_value(&packet->ip_header.destination_addr);
   /* no address is a DNS request */
   const u32 ip          = destination ? destination : net->router_ip;
   const u16 remote      = ntohs(udp_header->destination_port);
   net_connection_t *const connection = net_find_slot(net, udp_header->source_port);
   u32 target = destination;

   if (!connection)
      return;

   if (connection->ip == 0)
   {
      const u16 local = ntohs(udp_header->source_port);
      connection_init_udp(net, connection, ip, udp_header->source_port,
            udp_header->destination_port, ip, ip_value(&packet->ip_header.source_addr));
      if (!udp_bind(connection, local, net->current_ip))
      {
         common_msg_alert(NET_ALERT,
               "Port %u is already in use. This might stop the game's LAN mode from working "
               "properly.", (unsigned)local);
         if (!udp_bind(connection, 0, net->current_ip))
         {
            common_log(NET_LOG(COMMON_LOG_LERROR), "Couldn't open UDP socket");
            return;
         }
         if (remote == COMMON_SSDP_PORT && ntohs(udp_header->length) > 150)
         {
            /* Quick hack to unlock the connection, throw it back at him */
            common_udp_packet_t reply        = *packet;
            reply.eth_header.destination     = packet->eth_header.source;
            reply.eth_header.source          = packet->eth_header.destination;
            reply.ip_header.destination_addr = packet->ip_header.source_addr;
            memcpy(reply.ip_header.source_addr.bytes, &ip, sizeof(ip));
            net_push_udp(net, &reply);
         }
      }
   }

   if (remote == PORT_DNS && !net_resolve_ipv4(net->dns_address, &target))
      target = 0;
   if (connection->fd >= 0)
      net_udp_sendto(connection->fd, packet->data, packet->data_size, target, remote);
}

static void net_handle_frame(struct bba_builtin *net, const u8 *frame, u32 size)
{
   u16 ether_type = 0;
   u8 protocol    = 0;

   if (!common_net_frame_ether_type(frame, size, &ether_type))
      return;
   if (ether_type == COMMON_ARP_ETHERTYPE)
   {
      common_arp_packet_t packet;
      if (common_net_frame_arp_packet(frame, size, &packet))
         net_handle_arp(net, &packet);
      else
         common_log(NET_LOG(COMMON_LOG_LERROR), "Unable to send frame with invalid ARP header");
      return;
   }

   if (!common_net_frame_ip_proto(frame, size, &protocol))
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Unable to send frame with invalid IP header");
      return;
   }
   switch (protocol)
   {
      case IPPROTO_UDP:
      {
         common_udp_packet_t packet;
         if (!common_net_frame_udp_packet(frame, size, &packet))
            common_log(NET_LOG(COMMON_LOG_LERROR),
                  "Unable to send frame with invalid UDP header");
         else if (ntohs(packet.udp_header.destination_port) == PORT_DHCP)
            net_handle_dhcp(net, &packet);
         else
            net_handle_udp(net, &packet);
         break;
      }
      case IPPROTO_TCP:
      {
         common_tcp_packet_t packet;
         if (common_net_frame_tcp_packet(frame, size, &packet))
            net_handle_tcp(net, &packet);
         else
            common_log(NET_LOG(COMMON_LOG_LERROR),
                  "Unable to send frame with invalid TCP header");
         break;
      }
      case IPPROTO_IGMP:
         /* Acknowledge IGMP packet */
         net_push_copy(net, frame, size);
         break;
      default:
         common_log(NET_LOG(COMMON_LOG_LERROR), "Unsupported IP protocol %u", (unsigned)protocol);
         break;
   }
}

/* What comes for it, each looked for where there is room to give it to the program */

static void net_poll_udp(struct bba_builtin *net, net_connection_t *connection)
{
   u8 data[MAX_DATAGRAM_DATA];
   common_udp_packet_t packet;
   u32 ip   = 0;
   u16 port = 0;
   int size;

   if (connection->fd < 0)
      return;
   size = net_udp_recvfrom(connection->fd, data, sizeof(data), &ip, &port);
   if (size <= 0)
      return;
   connection->from.sin_port        = htons(port);
   connection->from.sin_addr.s_addr = ip;
   connection->my_mac               = arp_resolve(net, ip);
   common_udp_packet_init(&packet, &connection->bba_mac, &connection->my_mac, &connection->from,
         &connection->to, data, (u16)size);
   net_push_udp(net, &packet);
}

/* The connect ended: true where it did not fail, and the program is told either way */
static bool net_end_connect(struct bba_builtin *net, net_connection_t *connection)
{
   static const u8 options[] = {
      0x02, 0x04, 0x05, 0xb4, /* Maximum segment size: 1460 bytes */
      0x01, 0x01, 0x01, 0x01  /* NOPs */
   };
   tcp_segment_t *const segment = &connection->segments[0];
   common_tcp_packet_t packet;

   if (connection->tcp_state == TCP_FAILED)
   {
      net_reply_tcp(net, connection, TCP_FLAG_RST | TCP_FLAG_ACK);
      connection->ip = 0;
      connection_close_socket(connection);
      return false;
   }

   connection_init_packet(connection, &packet, TCP_FLAG_SYN | TCP_FLAG_ACK);
   common_tcp_packet_set_tcp_options(&packet, options, sizeof(options));
   if (!common_tcp_packet_build(&packet, &segment->frame))
      segment->frame.size = 0;
   segment->seq_id  = connection->seq_num++;
   segment->tick    = net_ticks() - (RESEND_TIME - 100); /* soon */
   segment->is_used = true;
   return true;
}

static void net_poll_tcp(struct bba_builtin *net, net_connection_t *connection)
{
   tcp_segment_t *segment = NULL;
   net_status_t status    = NET_DONE;
   u8 data[MAX_SEGMENT_DATA];
   u32 size = 0;
   int i;

   if (connection->tcp_state != TCP_CONNECTED)
   {
      if (connection->tcp_state == TCP_CONNECTING)
         connection->tcp_state = tcp_connect_result(connection->fd);
      if (connection->tcp_state == TCP_NONE || connection->tcp_state == TCP_CONNECTING
            || !net_end_connect(net, connection))
         return;
   }

   for (i = 0; i < MAX_SEGMENTS && !segment; i++)
      if (!connection->segments[i].is_used)
         segment = &connection->segments[i];

   if (segment && connection->is_ready
         && (net_ticks() - connection->poke_time > POKE_TIME || connection->window_size > 2000))
      status = tcp_receive(connection, data, sizeof(data), &size);

   if (size)
   {
      common_tcp_packet_t packet;
      connection_init_packet(connection, &packet, TCP_FLAG_ACK | TCP_FLAG_PSH);
      packet.data      = data;
      packet.data_size = (u16)size;
      if (!common_tcp_packet_build(&packet, &segment->frame))
         return;
      segment->seq_id       = connection->seq_num;
      segment->tick         = net_ticks();
      segment->is_used      = true;
      connection->seq_num  += size;
      connection->poke_time = segment->tick;
      net_push_copy(net, segment->frame.bytes, segment->frame.size);
   }
   else if (status == NET_DISCONNECTED && net_ticks() - connection->delay > CONNECT_TIME)
   {
      connection_close_socket(connection);
      net_finish_tcp(net, connection);
   }
}

static void net_poll_connections(struct bba_builtin *net)
{
   u32 i;
   int k;
   for (i = 0; i < MAX_CONNECTIONS; i++)
   {
      net_connection_t *const connection = &net->connections[i];
      if (connection->ip == 0)
         continue;

      if (connection->protocol == IPPROTO_TCP)
      {
         for (k = 0; k < MAX_SEGMENTS && !exi_ethernet_is_full(net->eth); k++)
         {
            tcp_segment_t *const segment = &connection->segments[k];
            if (!segment->is_used || net_ticks() - segment->tick <= RESEND_TIME)
               continue;
            segment->tick = net_ticks();
            net_push_copy(net, segment->frame.bytes, segment->frame.size);
         }
      }

      if (exi_ethernet_is_full(net->eth))
         return;
      if (connection->protocol == IPPROTO_TCP)
         net_poll_tcp(net, connection);
      else
         net_poll_udp(net, connection);
   }
}

/* A client of the UPnP server the program has */
static void net_poll_upnp(struct bba_builtin *net)
{
   /* Based on Nintendont packet capture of Mario Kart: Double Dash!! */
   static const u8 options[] = {
      0x02, 0x04, 0x05, 0xb4, /* Maximum segment size: 1460 bytes */
      0x01,                   /* NOP */
      0x03, 0x03, 0x08,       /* Window scale: 8 (multiply by 256) */
      0x01, 0x01,             /* NOPs */
      0x04, 0x02              /* SACK permitted */
   };
   common_tcp_packet_t packet;
   net_connection_t *connection;
   socklen_t from_size = sizeof(connection->from);
   socklen_t to_size   = sizeof(connection->to);
   const int fd        = net->upnp_listener >= 0 ? net_tcp_accept(net->upnp_listener) : -1;

   if (fd < 0)
      return;
   connection = net_find_slot(net, 0);
   if (!connection)
   {
      net_close(fd);
      return;
   }
   if (getpeername(fd, (struct sockaddr*)&connection->from, &from_size) != 0
         || getsockname(fd, (struct sockaddr*)&connection->to, &to_size) != 0)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Failed to accept new UPnP client: %s",
            common_net_str_error());
      net_close(fd);
      return;
   }
   if (net->current_ip == connection->from.sin_addr.s_addr)
   {
      common_log(NET_LOG(COMMON_LOG_LWARNING), "Ignoring UPnP request to itself");
      net_close(fd);
      return;
   }

   connection_close_socket(connection);
   net_set_blocking(fd, false);
   connection->fd          = fd;
   connection->tcp_state   = TCP_CONNECTED;
   connection->delay       = net_ticks();
   connection->poke_time   = 0;
   connection->ip          = connection->from.sin_addr.s_addr;
   connection->local       = connection->to.sin_port;
   connection->remote      = connection->from.sin_port;
   connection->ack_num     = 0;
   connection->seq_num     = 0x1000000;
   connection->window_size = 8192;
   connection->protocol    = IPPROTO_TCP;
   connection_clear_segments(connection);
   connection->bba_mac     = net->current_mac;
   connection->my_mac      = arp_resolve(net, connection->ip);
   connection->is_ready    = false;

   connection_init_packet(connection, &packet, TCP_FLAG_SYN);
   common_tcp_packet_set_tcp_options(&packet, options, sizeof(options));
   net_push_tcp(net, &packet);
}

/* The thread */

static void net_run_requests(struct bba_builtin *net)
{
   net_request_t request;
   while (retro_spsc_read(&net->requests, &request, sizeof(request)) == sizeof(request))
   {
      switch (request.kind)
      {
         case REQUEST_FRAME:
            retro_spsc_read(&net->requests, net->request_frame, request.size);
            net_handle_frame(net, net->request_frame, request.size);
            break;
         case REQUEST_START:
            net_listen_udp(net, 26502); /* Kirby Air Ride */
            net_listen_udp(net, 26512); /* Mario Kart: Double Dash!! and 1080 Avalanche */
            break;
         case REQUEST_STOP:
            net_clear_connections(net);
            break;
         default:
            break;
      }
   }
}

static void net_thread(void *user)
{
   struct bba_builtin *const net = (struct bba_builtin*)user;
   bool was_full                 = false;

   while (!common_flag_is_set(&net->is_stopping))
   {
      if (net->is_idle)
      {
         /* Look again next frame, or sooner when the program sends or makes room */
         const u64 next = frame_clock_now() + 1;
         const int key  = frame_clock_prepare_wait();
         if (common_flag_is_set(&net->is_stopping) || retro_spsc_read_avail(&net->requests)
               || (was_full && !exi_ethernet_is_full(net->eth)) || frame_clock_now() >= next)
            frame_clock_cancel_wait();
         else
            frame_clock_commit_wait(key);
      }

      net->is_idle = true;
      net_run_requests(net);
      was_full = exi_ethernet_is_full(net->eth);
      if (common_flag_is_set(&net->is_receiving) && !was_full)
      {
         net_poll_connections(net);
         if (!exi_ethernet_is_full(net->eth))
            net_poll_upnp(net);
      }
   }
}

/* The CPU thread */

static char *net_copy_text(const char *text)
{
   const size_t size = strlen(text) + 1;
   char *const copy  = (char*)malloc(size);
   if (!copy)
      abort();
   memcpy(copy, text, size);
   return copy;
}

struct bba_builtin *bba_builtin_new(struct exi_ethernet *eth, const char *dns_address,
      const char *local_address)
{
   struct bba_builtin *const net = (struct bba_builtin*)calloc(1, sizeof(*net));
   u32 i;
   if (!net || !retro_spsc_init(&net->requests, REQUEST_RING_SIZE))
      abort();
   net->eth           = eth;
   net->dns_address   = net_copy_text(dns_address);
   net->local_address = net_copy_text(local_address);
   net->upnp_listener = -1;
   for (i = 0; i < MAX_CONNECTIONS; i++)
      net->connections[i].fd = -1;
   return net;
}

void bba_builtin_free(struct bba_builtin *net)
{
   if (net->thread)
   {
      common_flag_set(&net->is_stopping, true);
      frame_clock_wake_all();
      common_join_thread(&net->thread);
   }
   net_clear_connections(net);
   net_close(net->upnp_listener);
   retro_spsc_free(&net->requests);
   free(net->arp_table);
   free(net->dns_address);
   free(net->local_address);
   free(net);
}

bool bba_builtin_activate(struct bba_builtin *net)
{
   u32 ip;

   if (net->thread)
      return true;

   /* Workaround to get the host IP (might not be accurate) */
   if (!net_resolve_ipv4(net->local_address, &ip) && !net_local_ipv4(&ip))
      ip = 0;
   net->current_ip  = ip;
   net->current_mac = exi_ethernet_mac_address(net->eth);
   net->router_mac  = common_mac_address_generate(COMMON_MAC_CONSUMER_BBA);
   memcpy(&net->router_ip, &ip, sizeof(ip));
   ((u8*)&net->router_ip)[3] = 1;
   arp_set(net, net->current_ip, &net->current_mac);
   arp_set(net, net->router_ip, &net->router_mac);

   net_close(net->upnp_listener);
   net->upnp_listener = net_tcp_listen_on(ip, COMMON_SSDP_PORT);
   net->thread        = sthread_create(net_thread, net);
   return net->thread != NULL;
}

static bool net_request(struct bba_builtin *net, net_request_kind_t kind, const u8 *frame,
      u32 size)
{
   net_request_t request;
   request.kind = (u16)kind;
   request.size = (u16)size;
   if (retro_spsc_write_avail(&net->requests)
         < sizeof(request) + size + (kind == REQUEST_FRAME ? REQUEST_RESERVE : 0))
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "The BBA sends more than its network can take");
      return false;
   }
   retro_spsc_write_pair(&net->requests, &request, sizeof(request), frame, size);
   frame_clock_wake_all();
   return true;
}

bool bba_builtin_send(struct bba_builtin *net, const u8 *frame, u32 size)
{
   u16 ether_type;
   if (!common_net_frame_ether_type(frame, size, &ether_type))
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Unable to send frame with invalid ethernet header");
      return false;
   }
   if (ether_type != COMMON_IPV4_ETHERTYPE && ether_type != COMMON_ARP_ETHERTYPE)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Unsupported EtherType %#06x",
            (unsigned)ether_type);
      return false;
   }
   if (size > COMMON_MAX_FRAME_SIZE || !net->thread)
   {
      common_log(NET_LOG(COMMON_LOG_LERROR), "Unable to send a frame of %u bytes", size);
      return false;
   }
   /* one there is no room for is lost, as on any network */
   net_request(net, REQUEST_FRAME, frame, size);
   exi_ethernet_send_complete(net->eth);
   return true;
}

void bba_builtin_set_receiving(struct bba_builtin *net, bool receiving)
{
   if (common_flag_is_set(&net->is_receiving) == receiving)
      return;
   net_request(net, receiving ? REQUEST_START : REQUEST_STOP, NULL, 0);
   common_flag_set(&net->is_receiving, receiving);
}
