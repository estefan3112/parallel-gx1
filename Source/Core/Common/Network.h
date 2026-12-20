/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_NETWORK_H
#define COMMON_NETWORK_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#if defined(__linux__) || defined(__HAIKU__)
#include <sys/socket.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct sockaddr_in;

enum common_mac_consumer
{
   COMMON_MAC_CONSUMER_BBA,
   COMMON_MAC_CONSUMER_IOS
};

#define COMMON_BBA_HARDWARE_TYPE 1
#define COMMON_MAC_ADDRESS_SIZE  6
#define COMMON_IPV4_HEADER_TYPE  8
#define COMMON_IPV4_ADDR_LEN     ((size_t)4)

#define COMMON_DHCP_MESSAGE_QUERY 1
#define COMMON_DHCP_MESSAGE_REPLY 2

#define COMMON_SSDP_PORT      1900
#define COMMON_IPV4_ETHERTYPE 0x800
#define COMMON_ARP_ETHERTYPE  0x806

/* The sizes are size_t, so that arithmetic on them is unsigned */
#define COMMON_ETH_HEADER_SIZE  ((size_t)14)
#define COMMON_IPV4_HEADER_SIZE ((size_t)20)
#define COMMON_TCP_HEADER_SIZE  ((size_t)20)
#define COMMON_UDP_HEADER_SIZE  ((size_t)8)
#define COMMON_ARP_HEADER_SIZE  ((size_t)28)
#define COMMON_DHCP_BODY_SIZE   ((size_t)240)
#define COMMON_ARP_PACKET_SIZE  (COMMON_ETH_HEADER_SIZE + COMMON_ARP_HEADER_SIZE)
#define COMMON_TCP_PACKET_MIN_SIZE \
   (COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE + COMMON_TCP_HEADER_SIZE)
#define COMMON_UDP_PACKET_MIN_SIZE \
   (COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE + COMMON_UDP_HEADER_SIZE)

/* The largest frame built or queued: the BBA's receive buffer */
#define COMMON_MAX_FRAME_SIZE        ((size_t)0x800)
#define COMMON_MAX_IPV4_OPTIONS_SIZE ((size_t)40)
#define COMMON_MAX_TCP_OPTIONS_SIZE  ((size_t)40)
#define COMMON_MAX_DHCP_OPTIONS_SIZE ((size_t)312)

/* Room for an address as text, with its terminator */
#define COMMON_IP_ADDRESS_TEXT_SIZE      16
#define COMMON_MAC_ADDRESS_TEXT_SIZE     18
#define COMMON_IPV4_PORT_RANGE_TEXT_SIZE 48

/* Text returned by value: C++ callers can pass .str on within the same full-expression; C
 * callers keep the struct in a local first. */
typedef struct common_ip_address_text
{
   char str[COMMON_IP_ADDRESS_TEXT_SIZE];
} common_ip_address_text_t;

typedef struct common_mac_address_text
{
   char str[COMMON_MAC_ADDRESS_TEXT_SIZE];
} common_mac_address_text_t;

typedef struct common_ipv4_port_range_text
{
   char str[COMMON_IPV4_PORT_RANGE_TEXT_SIZE];
} common_ipv4_port_range_text_t;

/* Pass this to all `send` calls to avoid SIGPIPE. */
#if defined(__linux__) || defined(__HAIKU__)
#define COMMON_SEND_FLAGS MSG_NOSIGNAL
#else
#define COMMON_SEND_FLAGS 0
#endif

typedef struct common_mac_address
{
   uint8_t bytes[COMMON_MAC_ADDRESS_SIZE];
} common_mac_address_t;

typedef struct common_ip_address
{
   uint8_t bytes[COMMON_IPV4_ADDR_LEN];
} common_ip_address_t;

/* The headers as they are on the wire: every multi-octet field in network byte order */
typedef struct common_eth_header
{
   common_mac_address_t destination;
   common_mac_address_t source;
   uint16_t ethertype;
} common_eth_header_t;

typedef struct common_ipv4_header
{
   uint8_t version_ihl;
   uint8_t dscp_esn;
   uint16_t total_len;
   uint16_t identification;
   uint16_t flags_fragment_offset;
   uint8_t ttl;
   uint8_t protocol;
   uint16_t header_checksum;
   common_ip_address_t source_addr;
   common_ip_address_t destination_addr;
} common_ipv4_header_t;

typedef struct common_tcp_header
{
   uint16_t source_port;
   uint16_t destination_port;
   uint32_t sequence_number;
   uint32_t acknowledgement_number;
   uint16_t properties;
   uint16_t window_size;
   uint16_t checksum;
   uint16_t urgent_pointer;
} common_tcp_header_t;

typedef struct common_udp_header
{
   uint16_t source_port;
   uint16_t destination_port;
   uint16_t length;
   uint16_t checksum;
} common_udp_header_t;

#pragma pack(push, 1)
typedef struct common_arp_header
{
   uint16_t hardware_type;
   uint16_t protocol_type;
   uint8_t hardware_size;
   uint8_t protocol_size;
   uint16_t opcode;
   common_mac_address_t sender_address;
   uint32_t sender_ip;
   common_mac_address_t targer_address;
   uint32_t target_ip;
} common_arp_header_t;
#pragma pack(pop)

typedef struct common_dhcp_body
{
   uint8_t message_type;
   uint8_t hardware_type;
   uint8_t hardware_addr;
   uint8_t hops;
   uint32_t transaction_id;
   uint16_t seconds;
   uint16_t boot_flag;
   uint32_t client_ip;
   uint32_t your_ip;
   uint32_t server_ip;
   uint32_t relay_ip;
   common_mac_address_t client_mac;
   unsigned char padding[10];
   unsigned char hostname[0x40];
   unsigned char boot_file[0x80];
   uint8_t magic_cookie[4];
} common_dhcp_body_t;

typedef struct common_net_frame
{
   uint16_t size;
   uint8_t bytes[COMMON_MAX_FRAME_SIZE];
} common_net_frame_t;

typedef struct common_dhcp_packet
{
   common_dhcp_body_t body;
   /* Each option's code, length and bytes, one after the other */
   uint8_t options[COMMON_MAX_DHCP_OPTIONS_SIZE];
   uint16_t options_size;
} common_dhcp_packet_t;

/* The compiler might add 2 bytes after the Ethernet header to enforce 16-bytes alignment */
#pragma pack(push, 1)
typedef struct common_arp_packet
{
   common_eth_header_t eth_header;
   common_arp_header_t arp_header;
} common_arp_packet_t;
#pragma pack(pop)

typedef struct common_tcp_packet
{
   common_eth_header_t eth_header;
   common_ipv4_header_t ip_header;
   common_tcp_header_t tcp_header;
   uint8_t ipv4_options[COMMON_MAX_IPV4_OPTIONS_SIZE];
   uint8_t ipv4_options_size;
   uint8_t tcp_options[COMMON_MAX_TCP_OPTIONS_SIZE];
   uint8_t tcp_options_size;
   /* Lent: the payload stays where it is, in the frame parsed or the caller's buffer */
   const uint8_t *data;
   uint16_t data_size;
} common_tcp_packet_t;

typedef struct common_udp_packet
{
   common_eth_header_t eth_header;
   common_ipv4_header_t ip_header;
   common_udp_header_t udp_header;
   uint8_t ipv4_options[COMMON_MAX_IPV4_OPTIONS_SIZE];
   uint8_t ipv4_options_size;
   /* Lent, as with common_tcp_packet_t's data */
   const uint8_t *data;
   uint16_t data_size;
} common_udp_packet_t;

typedef struct common_net_error_state
{
   int error;
#ifdef _WIN32
   int wsa_error;
#endif
} common_net_error_state_t;

typedef struct common_ipv4_port
{
   common_ip_address_t ip_address;
   uint16_t port; /* Network byte order. */
} common_ipv4_port_t;

typedef struct common_ipv4_port_range
{
   common_ipv4_port_t first;
   common_ipv4_port_t last;
} common_ipv4_port_range_t;

extern const common_ip_address_t common_ip_addr_any;
extern const common_ip_address_t common_ip_addr_ssdp;

/* The header's length as its own field gives it, options included */
#define COMMON_IPV4_HEADER_DEFINED_SIZE(header) ((uint8_t)(((header)->version_ihl & 0xf) * 4))

/* ether_type in host byte order; destination and source may be NULL, for zeroes */
void common_eth_header_init(common_eth_header_t *header, const common_mac_address_t *destination,
                            const common_mac_address_t *source, uint16_t ether_type);
void common_ipv4_header_init(common_ipv4_header_t *header, uint16_t data_size, uint8_t ip_proto,
                             const struct sockaddr_in *from, const struct sockaddr_in *to);
/* A header for length octets of data, checksummed with them */
void common_tcp_header_init_data(common_tcp_header_t *header, const struct sockaddr_in *from,
                                 const struct sockaddr_in *to, uint32_t seq,
                                 const uint8_t *data, uint16_t length);
void common_tcp_header_init_flags(common_tcp_header_t *header, const struct sockaddr_in *from,
                                  const struct sockaddr_in *to, uint32_t seq, uint32_t ack,
                                  uint16_t flags);
/* The header's length with its options, from its data offset */
uint8_t common_tcp_header_size(const common_tcp_header_t *header);
void common_udp_header_init(common_udp_header_t *header, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, uint16_t data_length);
void common_arp_header_init(common_arp_header_t *header, uint32_t from_ip,
                            const common_mac_address_t *from_mac, uint32_t to_ip,
                            const common_mac_address_t *to_mac);
/* A reply's body */
void common_dhcp_body_init(common_dhcp_body_t *body, uint32_t transaction,
                           const common_mac_address_t *client_address, uint32_t new_ip,
                           uint32_t serv_ip);

/* An empty packet: a zeroed body with its magic cookie, and no options */
void common_dhcp_packet_init(common_dhcp_packet_t *packet);
/* The packet in size octets of data; an empty one when they are too few */
void common_dhcp_packet_parse(common_dhcp_packet_t *packet, const uint8_t *data, size_t size);
void common_dhcp_packet_add_option(common_dhcp_packet_t *packet, uint8_t fnc,
                                   const uint8_t *params, size_t size);
/* The packet's size, 0 when it does not fit in capacity */
size_t common_dhcp_packet_build(const common_dhcp_packet_t *packet, uint8_t *out,
                                size_t capacity);

void common_arp_packet_init(common_arp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source);
bool common_arp_packet_build(const common_arp_packet_t *packet, common_net_frame_t *out);

void common_tcp_packet_init(common_tcp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, uint32_t seq, uint32_t ack,
                            uint16_t flags);
/* False when the packet does not fit in a frame */
bool common_tcp_packet_build(const common_tcp_packet_t *packet, common_net_frame_t *out);
uint16_t common_tcp_packet_size(const common_tcp_packet_t *packet);
void common_tcp_packet_set_tcp_options(common_tcp_packet_t *packet, const uint8_t *bytes,
                                       size_t size);

/* payload is lent to the packet */
void common_udp_packet_init(common_udp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, const uint8_t *payload,
                            uint16_t payload_size);
bool common_udp_packet_build(const common_udp_packet_t *packet, common_net_frame_t *out);
uint16_t common_udp_packet_size(const common_udp_packet_t *packet);

/* What a frame of size octets holds: each false when the frame is too short for it. The
 * packets' data is lent from the frame. */
bool common_net_frame_ether_type(const uint8_t *frame, size_t size, uint16_t *ether_type);
bool common_net_frame_arp_packet(const uint8_t *frame, size_t size, common_arp_packet_t *packet);
bool common_net_frame_ip_proto(const uint8_t *frame, size_t size, uint8_t *ip_proto);
bool common_net_frame_tcp_packet(const uint8_t *frame, size_t size, common_tcp_packet_t *packet);
bool common_net_frame_udp_packet(const uint8_t *frame, size_t size, common_udp_packet_t *packet);

/* These convert to host byte order. */
uint32_t common_ipv4_port_ip_value(const common_ipv4_port_t *port);
uint16_t common_ipv4_port_value(const common_ipv4_port_t *port);

bool common_ipv4_port_range_is_match(const common_ipv4_port_range_t *range,
                                     common_ipv4_port_t subject);
/* The range in common_string_to_ipv4_port_range's syntax */
common_ipv4_port_range_text_t
common_ipv4_port_range_to_string(const common_ipv4_port_range_t *range);

/* Dotted decimal */
common_ip_address_text_t common_ip_address_to_string(common_ip_address_t ip_address);

/* Syntax is: first_ip[-last_ip|/network_prefix_length][:first_port[-last_port]], in length
 * characters of subject */
bool common_string_to_ipv4_port_range(const char *subject, size_t length,
                                      common_ipv4_port_range_t *range);

common_mac_address_t common_mac_address_generate(enum common_mac_consumer type);

/* aa:bb:cc:dd:ee:ff */
common_mac_address_text_t common_mac_address_to_string(const common_mac_address_t *mac);
/* out is left alone when the length characters of mac_string are not a MAC address */
bool common_string_to_mac_address(const char *mac_string, size_t length,
                                  common_mac_address_t *out);

uint16_t common_net_checksum(const void *data, uint16_t length, uint32_t initial_value);
uint16_t common_net_tcp_checksum(const common_ip_address_t *from, const common_ip_address_t *to,
                                 const void *data, uint16_t length, uint8_t protocol);

common_net_error_state_t common_net_error_state_save(void);
void common_net_error_state_restore(const common_net_error_state_t *state);
/* Each lends text that lasts until the thread's next call of either */
const char *common_net_decode_error(int32_t error_code);
const char *common_net_str_error(void);

/* Sets SO_NOSIGPIPE when available. */
bool common_net_set_platform_socket_options(int fd);

#ifdef __cplusplus
}
#endif

#endif
