/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Network.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#else
#include <winsock2.h>
#include <windows.h>
#endif

#include <retro_inline.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/Random.h"
#include "Common/ValueText.h"

#if defined(_MSC_VER)
#define NET_THREAD_LOCAL __declspec(thread)
#else
#define NET_THREAD_LOCAL __thread
#endif

/* The longest octet read from text; a longer one is not a number an address holds */
#define NET_OCTET_TEXT_SIZE 64

#define NET_STATIC_ASSERT(name, cond) typedef char net_assert_##name[(cond) ? 1 : -1]

NET_STATIC_ASSERT(eth_header, sizeof(common_eth_header_t) == COMMON_ETH_HEADER_SIZE);
NET_STATIC_ASSERT(ipv4_header, sizeof(common_ipv4_header_t) == COMMON_IPV4_HEADER_SIZE);
NET_STATIC_ASSERT(tcp_header, sizeof(common_tcp_header_t) == COMMON_TCP_HEADER_SIZE);
NET_STATIC_ASSERT(udp_header, sizeof(common_udp_header_t) == COMMON_UDP_HEADER_SIZE);
NET_STATIC_ASSERT(arp_header, sizeof(common_arp_header_t) == COMMON_ARP_HEADER_SIZE);
NET_STATIC_ASSERT(dhcp_body, sizeof(common_dhcp_body_t) == COMMON_DHCP_BODY_SIZE);
NET_STATIC_ASSERT(arp_packet, sizeof(common_arp_packet_t) == COMMON_ARP_PACKET_SIZE);
NET_STATIC_ASSERT(ip_address, sizeof(common_ip_address_t) == COMMON_IPV4_ADDR_LEN);
NET_STATIC_ASSERT(mac_address, sizeof(common_mac_address_t) == COMMON_MAC_ADDRESS_SIZE);

const common_ip_address_t common_ip_addr_any  = {{0, 0, 0, 0}};
const common_ip_address_t common_ip_addr_ssdp = {{239, 255, 255, 250}};

static uint16_t net_read_be16(const void *ptr)
{
   const uint8_t *bytes = (const uint8_t*)ptr;
   return (uint16_t)((bytes[0] << 8) | bytes[1]);
}

static void net_write_be16(void *ptr, uint16_t value)
{
   uint8_t *bytes = (uint8_t*)ptr;
   bytes[0]       = (uint8_t)(value >> 8);
   bytes[1]       = (uint8_t)value;
}

static uint32_t net_ip_value(const common_ip_address_t *ip_address)
{
   return ((uint32_t)ip_address->bytes[0] << 24) | ((uint32_t)ip_address->bytes[1] << 16) |
          ((uint32_t)ip_address->bytes[2] << 8) | (uint32_t)ip_address->bytes[3];
}

uint32_t common_ipv4_port_ip_value(const common_ipv4_port_t *port)
{
   return net_ip_value(&port->ip_address);
}

uint16_t common_ipv4_port_value(const common_ipv4_port_t *port)
{
   return net_read_be16(&port->port);
}

bool common_ipv4_port_range_is_match(const common_ipv4_port_range_t *range,
                                     common_ipv4_port_t subject)
{
   const uint32_t ip_u32   = net_ip_value(&subject.ip_address);
   const uint16_t port_u16 = net_read_be16(&subject.port);

   return ip_u32 >= net_ip_value(&range->first.ip_address) &&
          ip_u32 <= net_ip_value(&range->last.ip_address) &&
          port_u16 >= net_read_be16(&range->first.port) &&
          port_u16 <= net_read_be16(&range->last.port);
}

common_ip_address_text_t common_ip_address_to_string(common_ip_address_t ip_address)
{
   common_ip_address_text_t text;
   snprintf(text.str, sizeof(text.str), "%u.%u.%u.%u", ip_address.bytes[0],
            ip_address.bytes[1], ip_address.bytes[2], ip_address.bytes[3]);
   return text;
}

common_ipv4_port_range_text_t
common_ipv4_port_range_to_string(const common_ipv4_port_range_t *range)
{
   common_ipv4_port_range_text_t text;
   char ip_suffix[COMMON_IP_ADDRESS_TEXT_SIZE + 1];
   const common_ip_address_text_t first_ip_text =
         common_ip_address_to_string(range->first.ip_address);
   const char *const first_ip    = first_ip_text.str;
   char *const out               = text.str;
   const size_t out_len          = sizeof(text.str);
   const uint32_t first_ip_value = net_ip_value(&range->first.ip_address);
   const uint32_t last_ip_value  = net_ip_value(&range->last.ip_address);
   uint32_t different_bits       = first_ip_value ^ last_ip_value;
   unsigned common_high_bits     = 32;

   for (; different_bits; different_bits >>= 1)
      common_high_bits--;

   ip_suffix[0] = '\0';

   if (common_high_bits == 32)
   {
      /* Identical first and last IP. */
   }
   else if ((uint32_t)((last_ip_value - first_ip_value + 1) << common_high_bits) == 0)
   {
      /* An exact network range can use CIDR notation. */
      snprintf(ip_suffix, sizeof(ip_suffix), "/%u", common_high_bits);
   }
   else if (common_high_bits >= 24)
   {
      /* Only the last octet is different. */
      snprintf(ip_suffix, sizeof(ip_suffix), "-%u",
               range->last.ip_address.bytes[COMMON_IPV4_ADDR_LEN - 1]);
   }
   else
   {
      /* Plainly specified range. */
      const common_ip_address_text_t last_ip =
            common_ip_address_to_string(range->last.ip_address);
      snprintf(ip_suffix, sizeof(ip_suffix), "-%s", last_ip.str);
   }

   if (range->first.port == 0)
      snprintf(out, out_len, "%s%s", first_ip, ip_suffix);
   else if (range->first.port == range->last.port)
      snprintf(out, out_len, "%s%s:%u", first_ip, ip_suffix,
               (unsigned)net_read_be16(&range->first.port));
   else
      snprintf(out, out_len, "%s%s:%u-%u", first_ip, ip_suffix,
               (unsigned)net_read_be16(&range->first.port),
               (unsigned)net_read_be16(&range->last.port));
   return text;
}

/* One octet, as the settings' numbers are read, from the characters of [begin, end) */
static bool net_parse_octet(const char *begin, const char *end, uint8_t *out)
{
   char text[NET_OCTET_TEXT_SIZE];
   uint64_t value;
   const size_t length = (size_t)(end - begin);

   if (length >= sizeof(text))
      return false;
   memcpy(text, begin, length);
   text[length] = '\0';
   if (!common_value_parse_unsigned(text, 0, 0xff, &value))
      return false;
   *out = (uint8_t)value;
   return true;
}

/* A run of decimal digits at *pos, no greater than max; *pos moves past it */
static bool net_parse_decimal(const char **pos, const char *end, uint32_t max, uint32_t *out)
{
   const char *p  = *pos;
   uint64_t value = 0;
   bool in_range  = true;

   if (p == end || *p < '0' || *p > '9')
      return false;
   for (; p != end && *p >= '0' && *p <= '9'; ++p)
   {
      value = value * 10 + (uint64_t)(*p - '0');
      if (value > max)
      {
         in_range = false;
         value    = max;
      }
   }
   if (!in_range)
      return false;
   *pos = p;
   *out = (uint32_t)value;
   return true;
}

bool common_string_to_ipv4_port_range(const char *subject, size_t length,
                                      common_ipv4_port_range_t *range)
{
   const char *const end = subject + length;
   const char *read_pos  = subject;
   const char *octet;
   uint32_t first_port   = 0;
   uint32_t last_port    = 0;
   unsigned i;

   while (read_pos != end && *read_pos != '-' && *read_pos != '/' && *read_pos != ':')
      ++read_pos;

   /* The first IP's octets: exactly four of them. */
   {
      unsigned dots = 0;
      const char *p;
      for (p = subject; p != read_pos; ++p)
         dots += (*p == '.');
      if (dots != COMMON_IPV4_ADDR_LEN - 1)
         return false;
   }

   memset(range, 0, sizeof(*range));

   octet = subject;
   for (i = 0; i != COMMON_IPV4_ADDR_LEN; ++i)
   {
      const char *octet_end = octet;
      while (octet_end != read_pos && *octet_end != '.')
         ++octet_end;
      if (!net_parse_octet(octet, octet_end, &range->first.ip_address.bytes[i]))
         return false; /* Bad octet. */
      octet = octet_end + 1;
   }

   if (read_pos == end)
   {
      /* Last IP and ports not specified. */
      range->last.ip_address = range->first.ip_address;
      range->first.port      = 0;
      range->last.port       = 0xffff;
      return true;
   }

   if (*read_pos == '-')
   {
      /* Read last IP. Octets are copied from the first IP when less than 4 are specified,
       * which allows for syntax like: 10.0.0.1-7.255 */
      const char *last_ip_end;
      unsigned octet_count = 0;
      unsigned share_count;

      ++read_pos;
      last_ip_end = read_pos;
      while (last_ip_end != end && *last_ip_end != ':')
         ++last_ip_end;

      /* Nothing follows a '.' that ends the text */
      for (octet = read_pos; octet < last_ip_end; ++octet_count)
      {
         while (octet != last_ip_end && *octet != '.')
            ++octet;
         ++octet;
      }
      if (octet_count == 0 || octet_count > COMMON_IPV4_ADDR_LEN)
         return false; /* Too many octets. */

      share_count = COMMON_IPV4_ADDR_LEN - octet_count;
      memcpy(range->last.ip_address.bytes, range->first.ip_address.bytes, share_count);

      octet = read_pos;
      for (i = share_count; i != COMMON_IPV4_ADDR_LEN; ++i)
      {
         const char *octet_end = octet;
         while (octet_end != last_ip_end && *octet_end != '.')
            ++octet_end;
         if (!net_parse_octet(octet, octet_end, &range->last.ip_address.bytes[i]))
            return false; /* Bad octet. */
         octet = octet_end + 1;
      }

      if (memcmp(range->first.ip_address.bytes, range->last.ip_address.bytes,
                 COMMON_IPV4_ADDR_LEN) > 0)
         return false; /* Reversed range. */

      read_pos = last_ip_end;
   }
   else if (*read_pos == '/')
   {
      /* Read network prefix length. */
      uint32_t network_prefix_length;
      uint32_t net_mask;
      uint32_t first_ip;

      ++read_pos;
      if (!net_parse_decimal(&read_pos, end, 32, &network_prefix_length))
         return false; /* Bad network prefix. */

      net_mask = network_prefix_length == 0 ? 0 : 0xffffffffu >> (32 - network_prefix_length);
      memcpy(&first_ip, range->first.ip_address.bytes, sizeof(first_ip));
      first_ip &= net_mask;
      memcpy(range->first.ip_address.bytes, &first_ip, sizeof(first_ip));
      first_ip |= ~net_mask;
      memcpy(range->last.ip_address.bytes, &first_ip, sizeof(first_ip));
   }
   else
   {
      /* Last IP not specified. */
      range->last.ip_address = range->first.ip_address;
   }

   if (read_pos == end)
   {
      /* Ports not specified. */
      range->first.port = 0;
      range->last.port  = 0xffff;
      return true;
   }

   if (*read_pos != ':')
      return false; /* Unexpected character. */

   /* Read first port. */
   ++read_pos;
   if (!net_parse_decimal(&read_pos, end, 0xffff, &first_port))
      return false; /* Bad first port. */
   net_write_be16(&range->first.port, (uint16_t)first_port);

   if (read_pos == end)
   {
      /* Last port not specified. */
      range->last.port = range->first.port;
      return true;
   }

   if (*read_pos != '-')
      return false; /* Unexpected character. */

   /* Read last port. */
   ++read_pos;
   if (!net_parse_decimal(&read_pos, end, 0xffff, &last_port) || last_port < first_port)
      return false; /* Bad last port. */
   net_write_be16(&range->last.port, (uint16_t)last_port);

   return read_pos == end;
}

common_mac_address_t common_mac_address_generate(enum common_mac_consumer type)
{
   static const uint8_t oui_bba[3] = {0x00, 0x09, 0xbf};
   static const uint8_t oui_ios[3] = {0x00, 0x17, 0xab};
   common_mac_address_t mac;

   memset(&mac, 0, sizeof(mac));

   switch (type)
   {
      case COMMON_MAC_CONSUMER_BBA:
         memcpy(mac.bytes, oui_bba, sizeof(oui_bba));
         break;
      case COMMON_MAC_CONSUMER_IOS:
         memcpy(mac.bytes, oui_ios, sizeof(oui_ios));
         break;
   }

   /* Generate the 24-bit NIC-specific portion of the MAC address. */
   common_random_generate(&mac.bytes[3], 3);
   return mac;
}

common_mac_address_text_t common_mac_address_to_string(const common_mac_address_t *mac)
{
   common_mac_address_text_t text;
   snprintf(text.str, sizeof(text.str), "%02x:%02x:%02x:%02x:%02x:%02x", mac->bytes[0],
            mac->bytes[1], mac->bytes[2], mac->bytes[3], mac->bytes[4], mac->bytes[5]);
   return text;
}

bool common_string_to_mac_address(const char *mac_string, size_t length,
                                  common_mac_address_t *out)
{
   common_mac_address_t mac;
   size_t i;
   int x = 0;

   memset(&mac, 0, sizeof(mac));

   for (i = 0; i < length && x < (COMMON_MAC_ADDRESS_SIZE * 2); ++i)
   {
      char c = mac_string[i];
      int nibble;

      if (c >= '0' && c <= '9')
         nibble = c - '0';
      else if (c >= 'a' && c <= 'f')
         nibble = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F')
         nibble = c - 'A' + 10;
      else
         continue;
      mac.bytes[x / 2] |= (uint8_t)(nibble << ((x & 1) ? 0 : 4));
      ++x;
   }

   /* A valid 48-bit MAC address consists of 6 octets, where each nibble is a character in
    * the MAC address, making 12 characters in total. */
   if (x / 2 != COMMON_MAC_ADDRESS_SIZE)
      return false;

   *out = mac;
   return true;
}

/* Compute the network checksum with a 32-bit accumulator using the "Normal" order, see
 * RFC 1071 for more details. */
uint16_t common_net_checksum(const void *data, uint16_t length, uint32_t initial_value)
{
   const uint8_t *bytes = (const uint8_t*)data;
   uint32_t checksum    = initial_value;
   size_t i;

   for (i = 0; i + 1 < length; i += 2)
      checksum += ((uint32_t)bytes[i] << 8) + bytes[i + 1];
   if (i < length)
      checksum += (uint32_t)bytes[i] << 8;
   while (checksum > 0xFFFF)
      checksum = (checksum >> 16) + (checksum & 0xFFFF);
   return (uint16_t)~checksum;
}

/* Compute the TCP checksum with its pseudo header */
uint16_t common_net_tcp_checksum(const common_ip_address_t *from, const common_ip_address_t *to,
                                 const void *data, uint16_t length, uint8_t protocol)
{
   const uint32_t source_addr      = net_ip_value(from);
   const uint32_t destination_addr = net_ip_value(to);
   const uint32_t initial_value    = (source_addr >> 16) + (source_addr & 0xFFFF) +
                                     (destination_addr >> 16) + (destination_addr & 0xFFFF) +
                                     protocol + length;
   return htons(common_net_checksum(data, length, initial_value));
}

void common_eth_header_init(common_eth_header_t *header, const common_mac_address_t *destination,
                            const common_mac_address_t *source, uint16_t ether_type)
{
   memset(header, 0, sizeof(*header));
   if (destination)
      header->destination = *destination;
   if (source)
      header->source = *source;
   header->ethertype = htons(ether_type);
}

void common_ipv4_header_init(common_ipv4_header_t *header, uint16_t data_size, uint8_t ip_proto,
                             const struct sockaddr_in *from, const struct sockaddr_in *to)
{
   memset(header, 0, sizeof(*header));
   header->version_ihl           = 0x45;
   header->total_len             = htons((uint16_t)(COMMON_IPV4_HEADER_SIZE + data_size));
   header->flags_fragment_offset = htons(0x4000);
   header->ttl                   = 0x40;
   header->protocol              = ip_proto;
   memcpy(header->source_addr.bytes, &from->sin_addr, COMMON_IPV4_ADDR_LEN);
   memcpy(header->destination_addr.bytes, &to->sin_addr, COMMON_IPV4_ADDR_LEN);

   header->header_checksum = htons(common_net_checksum(header, COMMON_IPV4_HEADER_SIZE, 0));
}

void common_tcp_header_init_data(common_tcp_header_t *header, const struct sockaddr_in *from,
                                 const struct sockaddr_in *to, uint32_t seq,
                                 const uint8_t *data, uint16_t length)
{
   uint32_t source_addr;
   uint32_t destination_addr;
   uint32_t initial_value;
   uint32_t tcp_checksum;

   memset(header, 0, sizeof(*header));
   memcpy(&header->source_port, &from->sin_port, 2);
   memcpy(&header->destination_port, &to->sin_port, 2);
   header->sequence_number = htonl(seq);

   /* Write data offset */
   memset(&header->properties, 0x50, 1);

   header->window_size = 0xFFFF;

   /* Compute the TCP checksum with its pseudo header */
   source_addr      = ntohl(from->sin_addr.s_addr);
   destination_addr = ntohl(to->sin_addr.s_addr);
   initial_value    = (source_addr >> 16) + (source_addr & 0xFFFF) + (destination_addr >> 16) +
                      (destination_addr & 0xFFFF) + IPPROTO_TCP + COMMON_TCP_HEADER_SIZE + length;
   tcp_checksum     = common_net_checksum(header, COMMON_TCP_HEADER_SIZE, initial_value);
   tcp_checksum    += common_net_checksum(data, length, 0);
   while (tcp_checksum > 0xFFFF)
      tcp_checksum = (tcp_checksum >> 16) + (tcp_checksum & 0xFFFF);
   header->checksum = htons((uint16_t)tcp_checksum);
}

void common_tcp_header_init_flags(common_tcp_header_t *header, const struct sockaddr_in *from,
                                  const struct sockaddr_in *to, uint32_t seq, uint32_t ack,
                                  uint16_t flags)
{
   memset(header, 0, sizeof(*header));
   header->source_port            = from->sin_port;
   header->destination_port       = to->sin_port;
   header->sequence_number        = htonl(seq);
   header->acknowledgement_number = htonl(ack);
   header->properties             = htons(flags);
   header->window_size            = 0x7c;
}

uint8_t common_tcp_header_size(const common_tcp_header_t *header)
{
   return (uint8_t)((ntohs(header->properties) & 0xf000) >> 10);
}

void common_udp_header_init(common_udp_header_t *header, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, uint16_t data_length)
{
   memset(header, 0, sizeof(*header));
   memcpy(&header->source_port, &from->sin_port, 2);
   memcpy(&header->destination_port, &to->sin_port, 2);
   header->length = htons((uint16_t)(COMMON_UDP_HEADER_SIZE + data_length));
}

void common_arp_header_init(common_arp_header_t *header, uint32_t from_ip,
                            const common_mac_address_t *from_mac, uint32_t to_ip,
                            const common_mac_address_t *to_mac)
{
   header->hardware_type  = htons(COMMON_BBA_HARDWARE_TYPE);
   header->protocol_type  = COMMON_IPV4_HEADER_TYPE;
   header->hardware_size  = COMMON_MAC_ADDRESS_SIZE;
   header->protocol_size  = COMMON_IPV4_ADDR_LEN;
   header->opcode         = 0x200;
   header->sender_address = *from_mac;
   header->sender_ip      = from_ip;
   header->targer_address = *to_mac;
   header->target_ip      = to_ip;
}

void common_dhcp_body_init(common_dhcp_body_t *body, uint32_t transaction,
                           const common_mac_address_t *client_address, uint32_t new_ip,
                           uint32_t serv_ip)
{
   static const uint8_t magic_cookie[4] = {0x63, 0x82, 0x53, 0x63};

   memset(body, 0, sizeof(*body));
   memcpy(body->magic_cookie, magic_cookie, sizeof(magic_cookie));
   if (!client_address)
      return;
   body->transaction_id = transaction;
   body->message_type   = COMMON_DHCP_MESSAGE_REPLY;
   body->hardware_type  = COMMON_BBA_HARDWARE_TYPE;
   body->hardware_addr  = COMMON_MAC_ADDRESS_SIZE;
   body->client_mac     = *client_address;
   body->your_ip        = new_ip;
   body->server_ip      = serv_ip;
}

void common_dhcp_packet_init(common_dhcp_packet_t *packet)
{
   common_dhcp_body_init(&packet->body, 0, NULL, 0, 0);
   packet->options_size = 0;
}

void common_dhcp_packet_parse(common_dhcp_packet_t *packet, const uint8_t *data, size_t size)
{
   size_t offset = COMMON_DHCP_BODY_SIZE;

   common_dhcp_packet_init(packet);
   if (size < COMMON_DHCP_BODY_SIZE)
      return;
   memcpy(&packet->body, data, COMMON_DHCP_BODY_SIZE);

   while (offset < size - 1)
   {
      const uint8_t fnc = data[offset];
      const uint8_t *opt_begin;
      uint8_t len;

      if (fnc == 0)
      {
         ++offset;
         continue;
      }
      if (fnc == 255)
         break;
      len       = data[offset + 1];
      opt_begin = data + offset;
      offset   += 2 + len;
      if (offset > size || packet->options_size + 2u + len > sizeof(packet->options))
         break;
      memcpy(packet->options + packet->options_size, opt_begin, 2u + len);
      packet->options_size = (uint16_t)(packet->options_size + 2 + len);
   }
}

void common_dhcp_packet_add_option(common_dhcp_packet_t *packet, uint8_t fnc,
                                   const uint8_t *params, size_t size)
{
   if (size > 255 || packet->options_size + 2 + size > sizeof(packet->options))
      return;
   packet->options[packet->options_size]     = fnc;
   packet->options[packet->options_size + 1] = (uint8_t)size;
   if (size)
      memcpy(packet->options + packet->options_size + 2, params, size);
   packet->options_size = (uint16_t)(packet->options_size + 2 + size);
}

size_t common_dhcp_packet_build(const common_dhcp_packet_t *packet, uint8_t *out,
                                size_t capacity)
{
   static const uint8_t no_option[] = {255, 0, 0, 0};
   const size_t size = COMMON_DHCP_BODY_SIZE + packet->options_size + sizeof(no_option);

   if (size > capacity)
      return 0;
   memcpy(out, &packet->body, COMMON_DHCP_BODY_SIZE);
   memcpy(out + COMMON_DHCP_BODY_SIZE, packet->options, packet->options_size);
   memcpy(out + COMMON_DHCP_BODY_SIZE + packet->options_size, no_option, sizeof(no_option));
   return size;
}

/* Appends size bytes to the frame */
static INLINE void net_frame_append(common_net_frame_t *frame, const void *bytes, size_t size)
{
   if (size)
      memcpy(frame->bytes + frame->size, bytes, size);
   frame->size = (uint16_t)(frame->size + size);
}

void common_arp_packet_init(common_arp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source)
{
   memset(packet, 0, sizeof(*packet));
   packet->eth_header.destination = *destination;
   packet->eth_header.source      = *source;
   packet->eth_header.ethertype   = htons(COMMON_ARP_ETHERTYPE);
}

bool common_arp_packet_build(const common_arp_packet_t *packet, common_net_frame_t *out)
{
   out->size = 0;
   net_frame_append(out, &packet->eth_header, sizeof(packet->eth_header));
   net_frame_append(out, &packet->arp_header, sizeof(packet->arp_header));
   return true;
}

void common_tcp_packet_init(common_tcp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, uint32_t seq, uint32_t ack,
                            uint16_t flags)
{
   common_eth_header_init(&packet->eth_header, destination, source, COMMON_IPV4_ETHERTYPE);
   common_ipv4_header_init(&packet->ip_header, COMMON_TCP_HEADER_SIZE, IPPROTO_TCP, from, to);
   common_tcp_header_init_flags(&packet->tcp_header, from, to, seq, ack, flags);
   packet->ipv4_options_size = 0;
   packet->tcp_options_size  = 0;
   packet->data              = NULL;
   packet->data_size         = 0;
}

/* The lengths and checksums of a frame's IPv4 header and of what it carries: length octets
 * at payload_ptr, whose checksum is at checksum_offset */
static void net_frame_finish(const common_ipv4_header_t *ip_header, uint8_t *ip_ptr,
                             uint16_t ip_header_size, uint8_t *payload_ptr, uint16_t length,
                             size_t checksum_offset, uint8_t protocol)
{
   uint16_t checksum;

   net_write_be16(ip_ptr + offsetof(common_ipv4_header_t, total_len),
                  (uint16_t)(ip_header_size + length));

   memset(ip_ptr + offsetof(common_ipv4_header_t, header_checksum), 0, 2);
   net_write_be16(ip_ptr + offsetof(common_ipv4_header_t, header_checksum),
                  common_net_checksum(ip_ptr, ip_header_size, 0));

   memset(payload_ptr + checksum_offset, 0, 2);
   checksum = common_net_tcp_checksum(&ip_header->source_addr, &ip_header->destination_addr,
                                      payload_ptr, length, protocol);
   memcpy(payload_ptr + checksum_offset, &checksum, 2);
}

bool common_tcp_packet_build(const common_tcp_packet_t *packet, common_net_frame_t *out)
{
   uint8_t *ip_ptr;
   uint8_t *tcp_ptr;
   uint16_t tcp_length;
   uint16_t tcp_properties;

   if (common_tcp_packet_size(packet) > sizeof(out->bytes))
      return false;

   /* Copy data */
   out->size = 0;
   net_frame_append(out, &packet->eth_header, sizeof(packet->eth_header));
   ip_ptr = out->bytes + out->size;
   net_frame_append(out, &packet->ip_header, sizeof(packet->ip_header));
   net_frame_append(out, packet->ipv4_options, packet->ipv4_options_size);
   tcp_ptr = out->bytes + out->size;
   net_frame_append(out, &packet->tcp_header, sizeof(packet->tcp_header));
   net_frame_append(out, packet->tcp_options, packet->tcp_options_size);
   net_frame_append(out, packet->data, packet->data_size);

   /* Adjust size and checksum fields */
   tcp_length     = (uint16_t)(COMMON_TCP_HEADER_SIZE + packet->tcp_options_size +
                               packet->data_size);
   tcp_properties = (uint16_t)(
         (ntohs(packet->tcp_header.properties) & 0xfff) |
         ((uint16_t)((packet->tcp_options_size + COMMON_TCP_HEADER_SIZE) & 0x3c) << 10));
   net_write_be16(tcp_ptr + offsetof(common_tcp_header_t, properties), tcp_properties);

   net_frame_finish(&packet->ip_header, ip_ptr,
                    (uint16_t)(COMMON_IPV4_HEADER_SIZE + packet->ipv4_options_size), tcp_ptr,
                    tcp_length, offsetof(common_tcp_header_t, checksum), IPPROTO_TCP);
   return true;
}

uint16_t common_tcp_packet_size(const common_tcp_packet_t *packet)
{
   return (uint16_t)(COMMON_TCP_PACKET_MIN_SIZE + packet->data_size +
                     packet->ipv4_options_size + packet->tcp_options_size);
}

void common_tcp_packet_set_tcp_options(common_tcp_packet_t *packet, const uint8_t *bytes,
                                       size_t size)
{
   if (size > sizeof(packet->tcp_options))
      size = sizeof(packet->tcp_options);
   memcpy(packet->tcp_options, bytes, size);
   packet->tcp_options_size = (uint8_t)size;
}

void common_udp_packet_init(common_udp_packet_t *packet, const common_mac_address_t *destination,
                            const common_mac_address_t *source, const struct sockaddr_in *from,
                            const struct sockaddr_in *to, const uint8_t *payload,
                            uint16_t payload_size)
{
   common_eth_header_init(&packet->eth_header, destination, source, COMMON_IPV4_ETHERTYPE);
   common_ipv4_header_init(&packet->ip_header, (uint16_t)(payload_size + COMMON_UDP_HEADER_SIZE),
                           IPPROTO_UDP, from, to);
   common_udp_header_init(&packet->udp_header, from, to, payload_size);
   packet->ipv4_options_size = 0;
   packet->data              = payload;
   packet->data_size         = payload_size;
}

bool common_udp_packet_build(const common_udp_packet_t *packet, common_net_frame_t *out)
{
   uint8_t *ip_ptr;
   uint8_t *udp_ptr;
   uint16_t udp_length;

   if (common_udp_packet_size(packet) > sizeof(out->bytes))
      return false;

   /* Copy data */
   out->size = 0;
   net_frame_append(out, &packet->eth_header, sizeof(packet->eth_header));
   ip_ptr = out->bytes + out->size;
   net_frame_append(out, &packet->ip_header, sizeof(packet->ip_header));
   net_frame_append(out, packet->ipv4_options, packet->ipv4_options_size);
   udp_ptr = out->bytes + out->size;
   net_frame_append(out, &packet->udp_header, sizeof(packet->udp_header));
   net_frame_append(out, packet->data, packet->data_size);

   /* Adjust size and checksum fields */
   udp_length = (uint16_t)(COMMON_UDP_HEADER_SIZE + packet->data_size);
   net_write_be16(udp_ptr + offsetof(common_udp_header_t, length), udp_length);

   net_frame_finish(&packet->ip_header, ip_ptr,
                    (uint16_t)(COMMON_IPV4_HEADER_SIZE + packet->ipv4_options_size), udp_ptr,
                    udp_length, offsetof(common_udp_header_t, checksum), IPPROTO_UDP);
   return true;
}

uint16_t common_udp_packet_size(const common_udp_packet_t *packet)
{
   return (uint16_t)(COMMON_UDP_PACKET_MIN_SIZE + packet->data_size +
                     packet->ipv4_options_size);
}

bool common_net_frame_ether_type(const uint8_t *frame, size_t size, uint16_t *ether_type)
{
   if (size < COMMON_ETH_HEADER_SIZE)
      return false;
   *ether_type = net_read_be16(frame + offsetof(common_eth_header_t, ethertype));
   return true;
}

bool common_net_frame_arp_packet(const uint8_t *frame, size_t size, common_arp_packet_t *packet)
{
   if (size < COMMON_ARP_PACKET_SIZE)
      return false;
   memcpy(packet, frame, sizeof(*packet));
   return true;
}

bool common_net_frame_ip_proto(const uint8_t *frame, size_t size, uint8_t *ip_proto)
{
   if (size < COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE)
      return false;
   *ip_proto = frame[COMMON_ETH_HEADER_SIZE + offsetof(common_ipv4_header_t, protocol)];
   return true;
}

/* The Ethernet and IPv4 headers of a frame with its IPv4 options, and where what follows
 * them starts; false when that leaves less than next_size octets */
static bool net_frame_ip_headers(const uint8_t *frame, size_t size, common_eth_header_t *eth,
                                 common_ipv4_header_t *ip, uint8_t *options,
                                 uint8_t *options_size, size_t next_size, uint16_t *next)
{
   uint16_t offset;

   memcpy(eth, frame, sizeof(*eth));
   memcpy(ip, frame + COMMON_ETH_HEADER_SIZE, sizeof(*ip));
   offset = (uint16_t)(COMMON_IPV4_HEADER_DEFINED_SIZE(ip) + COMMON_ETH_HEADER_SIZE);
   if (size < offset + next_size)
      return false;
   if (offset - COMMON_ETH_HEADER_SIZE - COMMON_IPV4_HEADER_SIZE > COMMON_MAX_IPV4_OPTIONS_SIZE)
      return false;
   *options_size = (uint8_t)(offset - COMMON_ETH_HEADER_SIZE - COMMON_IPV4_HEADER_SIZE);
   memcpy(options, frame + COMMON_ETH_HEADER_SIZE + COMMON_IPV4_HEADER_SIZE, *options_size);
   *next = offset;
   return true;
}

bool common_net_frame_tcp_packet(const uint8_t *frame, size_t size, common_tcp_packet_t *packet)
{
   uint16_t offset;
   uint16_t data_offset;
   size_t end;

   if (size < COMMON_TCP_PACKET_MIN_SIZE)
      return false;
   if (!net_frame_ip_headers(frame, size, &packet->eth_header, &packet->ip_header,
                             packet->ipv4_options, &packet->ipv4_options_size,
                             COMMON_TCP_HEADER_SIZE, &offset))
      return false;
   memcpy(&packet->tcp_header, frame + offset, sizeof(packet->tcp_header));
   data_offset = (uint16_t)(common_tcp_header_size(&packet->tcp_header) + offset);

   end = (size_t)COMMON_ETH_HEADER_SIZE + ntohs(packet->ip_header.total_len);

   if (size < end || end < data_offset)
      return false;

   if (data_offset < offset + COMMON_TCP_HEADER_SIZE ||
       data_offset - offset - COMMON_TCP_HEADER_SIZE > COMMON_MAX_TCP_OPTIONS_SIZE)
      return false;
   packet->tcp_options_size = (uint8_t)(data_offset - offset - COMMON_TCP_HEADER_SIZE);
   memcpy(packet->tcp_options, frame + offset + COMMON_TCP_HEADER_SIZE,
          packet->tcp_options_size);
   packet->data      = frame + data_offset;
   packet->data_size = (uint16_t)(end - data_offset);

   return true;
}

bool common_net_frame_udp_packet(const uint8_t *frame, size_t size, common_udp_packet_t *packet)
{
   uint16_t offset;
   uint16_t data_offset;
   size_t end;

   if (size < COMMON_UDP_PACKET_MIN_SIZE)
      return false;
   if (!net_frame_ip_headers(frame, size, &packet->eth_header, &packet->ip_header,
                             packet->ipv4_options, &packet->ipv4_options_size,
                             COMMON_UDP_HEADER_SIZE, &offset))
      return false;
   memcpy(&packet->udp_header, frame + offset, sizeof(packet->udp_header));
   data_offset = (uint16_t)(COMMON_UDP_HEADER_SIZE + offset);

   end = (size_t)offset + ntohs(packet->udp_header.length);

   if (size < end || end < data_offset)
      return false;

   packet->data      = frame + data_offset;
   packet->data_size = (uint16_t)(end - data_offset);

   return true;
}

common_net_error_state_t common_net_error_state_save(void)
{
   common_net_error_state_t state;
   state.error     = errno;
#ifdef _WIN32
   state.wsa_error = WSAGetLastError();
#endif
   return state;
}

void common_net_error_state_restore(const common_net_error_state_t *state)
{
   errno = state->error;
#ifdef _WIN32
   WSASetLastError(state->wsa_error);
#endif
}

const char *common_net_decode_error(int32_t error_code)
{
   static NET_THREAD_LOCAL char buffer[1024];

#ifdef _WIN32
   FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
                     FORMAT_MESSAGE_MAX_WIDTH_MASK,
                  NULL, error_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buffer,
                  sizeof(buffer), NULL);
   return buffer;
#else
   return common_strerror_r(error_code, buffer, sizeof(buffer));
#endif
}

const char *common_net_str_error(void)
{
#ifdef _WIN32
   const int32_t error_code = WSAGetLastError();
#else
   const int32_t error_code = errno;
#endif
   return common_net_decode_error(error_code);
}

bool common_net_set_platform_socket_options(int fd)
{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__)
   int opt_no_sigpipe = 1;
   if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &opt_no_sigpipe, sizeof(opt_no_sigpipe)) < 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "Failed to set SO_NOSIGPIPE on socket: %s", common_net_str_error());
      return false;
   }
#else
   (void)fd;
#endif
   return true;
}
