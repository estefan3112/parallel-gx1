/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/HostSockets.h" /* first, for Winsock's sake */

#include "Core/HW/DVD/AMMediaboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLEC.h"
#include "Core/HW/EXI/EXI_DeviceBaseboard.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/SystemTimers.h"

#define AM_LOG(level) level, COMMON_LOG_AMMEDIABOARD, __FILE__, __LINE__
#define AM_NET_LOG(level) level, COMMON_LOG_AMMEDIABOARD_NET, __FILE__, __LINE__
#define AM_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
/* Compiled out of a release build */
#define AM_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

/* The commands of the disc interface */
#define DI_INQUIRY 0x12
#define DI_READ 0xa8
#define DI_WRITE 0xaa
#define DI_EXECUTE 0xab

/* What an inquiry is answered with: the version of the protocol */
#define PROTOCOL_VERSION_1 0x21484100u
#define PROTOCOL_VERSION_2 0x29484100u

/* The board's own commands. The names are of the ones known; not all of them are used. */
enum
{
   AM_UNKNOWN_000              = 0x000,
   AM_GET_DIMM_SIZE            = 0x001,

   AM_GET_STATUS               = 0x100,
   AM_GET_SEGABOOT_VERSION     = 0x101,
   AM_GET_SYSTEM_FLAGS         = 0x102,
   AM_GET_SERIAL               = 0x103,
   AM_GET_NETWORK_CONFIG       = 0x104,

   AM_NETWORK_REINIT           = 0x204,

   AM_TEST_HARDWARE            = 0x301,

   /* Network used by Mario Kart GPs */
   AM_ACCEPT                   = 0x401,
   AM_BIND                     = 0x402,
   AM_CLOSE_SOCKET             = 0x403,
   AM_CONNECT                  = 0x404,
   AM_GET_IP_BY_DNS            = 0x405,
   AM_INET_ADDR                = 0x406,
   AM_IOCTL                    = 0x407, /* unused */
   AM_LISTEN                   = 0x408,
   AM_RECV                     = 0x409,
   AM_SEND                     = 0x40a,
   AM_SOCKET                   = 0x40b,
   AM_SELECT                   = 0x40c,
   AM_SHUTDOWN                 = 0x40d, /* unused */
   AM_SET_SOCK_OPT             = 0x40e,
   AM_GET_SOCK_OPT             = 0x40f, /* unused */
   AM_SET_TIMEOUTS             = 0x410,
   AM_GET_LAST_ERROR           = 0x411,
   AM_ROUTE_ADD                = 0x412, /* unused */
   AM_ROUTE_DELETE             = 0x413, /* unused */
   AM_GET_PARAM_BY_DHCP_EXEC   = 0x414,
   AM_MODIFY_MY_IP_ADDR        = 0x415,
   AM_RECV_FROM                = 0x416, /* unused */
   AM_SEND_TO                  = 0x417, /* unused */
   AM_RECV_DIMM_IMAGE          = 0x418, /* unused */
   AM_SEND_DIMM_IMAGE          = 0x419, /* unused */

   /* Network used by F-Zero AX */
   AM_INIT_LINK                = 0x601,
   AM_UNKNOWN_605              = 0x605,
   AM_SETUP_LINK               = 0x606,
   AM_SEARCH_DEVICES           = 0x607,
   AM_UNKNOWN_608              = 0x608,
   AM_UNKNOWN_614              = 0x614,

   /* All.Net used by Virtua Striker 4 2006 (Japan); up to 0x704 there are more */
   AM_ALL_NET_INIT             = 0x700,

   /* The network board's, on the second path */
   AM_NET_UNKNOWN_001          = 0x001,
   AM_NET_GET_FIRMWARE_VERSION = 0x101,
   AM_NET_UNKNOWN_103          = 0x103
};
/* In the ones that acknowledge the end of another */
#define AM_COMMAND_CLEANUP 0x8000

/* The addresses */
#define AM_ADDRESS_STATUS_1 0x80000000u
#define AM_ADDRESS_STATUS_2 0x80000020u
#define AM_ADDRESS_STATUS_3 0x80000040u
#define AM_ADDRESS_FIRMWARE_STATUS_1 0x80000120u
#define AM_ADDRESS_FIRMWARE_STATUS_2 0x80000140u
#define AM_ADDRESS_BACKUP_MEMORY 0x000006a0u
#define AM_ADDRESS_DIMM_MEMORY_1 0x1f000000u
#define AM_ADDRESS_DIMM_MEMORY_2 0xff000000u
#define AM_DIMM_MEMORY_SIZE 0x00800000u
#define AM_ADDRESS_DIMM_EXTRA_SETTINGS 0x1ffeffe0u
#define AM_ADDRESS_NETWORK_CONTROL 0xffff0000u
#define AM_ADDRESS_COMMAND_V1 0x1f900000u
#define AM_ADDRESS_COMMAND_V2 0x84000000u
#define AM_ADDRESS_COMMAND_V2_2 0x89000000u
#define AM_ADDRESS_EXECUTE_1 0x84000040u
#define AM_ADDRESS_EXECUTE_2 0x88000000u
#define AM_ADDRESS_ALL_NET_BUFFER 0x89010000u
#define AM_ALL_NET_BUFFER_SIZE 0x1000u
#define AM_ADDRESS_FIRMWARE 0x84800000u
#define AM_ADDRESS_FIRMWARE_END 0x84818000u
#define AM_ADDRESS_FIRMWARE_MAPPED 0x00400000u
#define AM_ADDRESS_FIRMWARE_MAGIC_1 0x00600000u
#define AM_ADDRESS_FIRMWARE_MAGIC_2 0x00700000u
/* The end of the longest GameCube disc, which is where the DIMM's is */
#define AM_ADDRESS_DISC_END 0x57058000u

#define AM_FIRMWARE_SIZE 0x200000u
#define AM_COMMAND_SIZE 0x20u /* a command's, and its response's */
#define AM_NETWORK_CONFIG_SIZE 0x80u

#define AM_MEDIA_GD_ROM 1
#define AM_MASK_BOARD_NAND 2

enum
{
   AM_STATUS_INITIALIZING = 0,
   AM_STATUS_CHECKING_NETWORK,
   AM_STATUS_SYSTEM_DISC,
   AM_STATUS_TESTING_PROGRAM,
   AM_STATUS_LOADING_PROGRAM,
   AM_STATUS_LOADED_PROGRAM,
   AM_STATUS_ERROR
};

/* The interrupt's status, by the path the command came on */
#define AM_INTERRUPT_1 0x04
#define AM_INTERRUPT_2 0x10

/* Mario Kart GP2 has a complete list of the sockets' errors, but in japanese. They somewhat match
 * the codes of Winsock's:
 *
 * -4 abnormal argument                     -3 success, but the command is not supported
 * -2 failed to send, abnormal argument, or communication condition violation
 * -1 error termination
 *  4 EINTR: an interrupt occurred before data reception was completed
 *  9 EBADF: invalid descriptor
 * 11 send operation was blocked on a non-blocking mode socket
 * 13 EACCES: a broadcast address, which the socket does not support
 * 14 EFAULT: the name is not at an address used by the process
 * 23 system file table is full             24 EMFILE: process descriptor table is full
 * 36 EMSGSIZE: too large to be sent without splitting
 * 47 EAFNOSUPPORT: address prohibited for use on this socket
 * 48 EADDRINUSE                            49 EADDRNOTAVAIL: prohibited address
 * 50 non-socket descriptor                 51 ENETUNREACH
 * 55 ENOBUFS                               56 EISCONN
 * 57 ENOTCONN                              60 ETIMEDOUT
 * 61 ECONNREFUSED                          65 EHOSTUNREACH
 * 67 EHOSTDOWN
 * 69 non-blocking, and the last connect has not been completed
 * 70 EWOULDBLOCK: non-blocking, and the connection has not been completed; success is this too */
#define AM_ERROR_FAILED 0xffffffffu
#define AM_ERROR_FAULT 14u
#define AM_ERROR_WOULD_BLOCK 70u
#define AM_ERROR_NONE 70u

/* The descriptors the program gets are indexes here: games index with them, and so need them to be
 * less than 64.
 * TODO: Verify that 0 is none. */
#define AM_MAX_SOCKETS 64
#define AM_FIRST_SOCKET 1
#define AM_NO_SOCKET (-1)

/* A set of them, a bit each */
#define AM_FD_SET_SIZE 32

/* The program's sockaddr_in, which seems to be based on VxWorks' */
typedef struct am_socket_address
{
   u8 length; /* seemingly always zero or random. Game bug? */
   u8 family;
   u16 port;  /* network byte order */
   common_ip_address_t ip;
   u8 padding[8];
} am_socket_address_t;
typedef char am_socket_address_size[sizeof(am_socket_address_t) == 16 ? 1 : -1];

/* A timeval of the program's: 64 bits of seconds, and microseconds. TODO: Verify this. */
#define AM_TIMEVAL_SIZE 16

/* A redirection of addresses, from a range to another */
typedef struct am_redirection
{
   common_ipv4_port_range_t original;
   common_ipv4_port_range_t replacement;
} am_redirection_t;

static core_system_t *s_system;

static RFILE *s_netcfg;
static RFILE *s_netctrl;
static RFILE *s_extra;
static RFILE *s_backup;
static RFILE *s_dimm;
static disc_blob_t *s_dimm_disc; /* owned */
static ct_event_type_t *s_et_test_hardware;

static int s_sockets[AM_MAX_SOCKETS]; /* the host's, or -1 */

/* STATE_TO_SAVE */
static bool s_is_firmware_mapped;
static bool s_has_test_menu;
/* The next read of a network configuration's size from the media buffer is for that */
static bool s_is_netconfig_wanted;
static u32 s_timeouts[3] = { 20000, 20000, 20000 };
static u32 s_last_error  = AM_ERROR_NONE;
static u32 s_keys[3];
static u32 s_next_socket = AM_FIRST_SOCKET;
static u32 s_board_status;
static u32 s_load_progress;
static common_ip_address_t s_game_ip; /* as the game changed it to */
/* Both paths write responses to the media buffer, so one overwrites the other: a copy for each,
 * for the read of it */
static u32 s_response_1[AM_COMMAND_SIZE / 4];
static u32 s_response_2[AM_COMMAND_SIZE / 4];
static u32 s_media_words[0xc0];
static u8 *const s_media = (u8*)s_media_words;
static u8 s_firmware[AM_FIRMWARE_SIZE];
static u8 s_network_commands[0x4ffe00];
static u8 s_network_buffer[0x80000];
static u8 s_all_net_buffer[AM_ALL_NET_BUFFER_SIZE];
static u8 s_all_net_settings[0x8500];

/* What of these is at which addresses */
typedef struct am_range
{
   u32 start;
   u32 size;
   u8 *buffer;
   u32 buffer_size;
} am_range_t;

static const am_range_t am_ranges[] = {
   { AM_ADDRESS_COMMAND_V1, 0x40, (u8*)s_media_words, sizeof(s_media_words) },
   { AM_ADDRESS_COMMAND_V2, 0x60, (u8*)s_media_words, sizeof(s_media_words) },
   { AM_ADDRESS_COMMAND_V2_2, 0x220, (u8*)s_media_words, sizeof(s_media_words) },
   { 0x1f800200, 0x1040, s_network_commands, sizeof(s_network_commands) },
   /* TODO: Guesswork, verify this. */
   { 0x89040200, 0x40000, s_network_commands, sizeof(s_network_commands) },
   { 0x1fa00000, 0x10000, s_network_buffer, sizeof(s_network_buffer) },
   { 0x1fd00000, 0x10000, s_network_buffer, sizeof(s_network_buffer) },
   { 0x89100000, 0x50000, s_network_buffer, sizeof(s_network_buffer) },
   /* TODO: 0xc0000, bigger than the buffer? */
   { 0x89180000, sizeof(s_network_buffer), s_network_buffer, sizeof(s_network_buffer) },
   { 0x1fb00000, 0x10000, s_network_buffer, sizeof(s_network_buffer) },
   { 0x1eff8000, 0x8000, s_all_net_settings, sizeof(s_all_net_settings) },
   { AM_ADDRESS_ALL_NET_BUFFER, AM_ALL_NET_BUFFER_SIZE, s_all_net_buffer,
      sizeof(s_all_net_buffer) }
};

static const char am_all_net_reply[] =
   "uri=http://sega.com&host=sega.com&nickname=sega&name=sega&year=2025&month=08&day=16&hour=21&"
   "minute=10&second=12&place_id=1234&setting=0x123&region0=jap&region_name0=japan&"
   "region_name1=usa&region_name2=asia&region_name3=export&end";

/* The host bytes behind an address of the board, lent, and how many there are from there on; NULL
 * and 0 where there are none */
static u8 *am_pointer(u32 address, u32 *size)
{
   u32 i;
   for (i = 0; i < sizeof(am_ranges) / sizeof(am_ranges[0]); i++)
   {
      const am_range_t *const range = &am_ranges[i];
      const u32 offset              = address - range->start;
      if (offset < range->size)
      {
         *size = range->buffer_size - offset;
         return range->buffer + offset;
      }
   }
   *size = 0;
   return NULL;
}

/* The same for size bytes of it, or NULL, which is logged */
static u8 *am_parameter(const char *what, u32 address, u32 size)
{
   u32 available;
   u8 *const data = am_pointer(address, &available);
   if (data && size <= available)
      return data;
   common_log(AM_NET_LOG(COMMON_LOG_LERROR), "GC-AM: Bad %s address or length: %08x, %u", what,
         address, size);
   return NULL;
}

/* size bytes of emulated memory, lent, or NULL, which is logged */
static u8 *am_memory(u32 address, u32 size)
{
   size_t available;
   u8 *const data = mem_get_pointer_and_size(core_system_memory(s_system), address, &available);
   if (data && size <= available)
      return data;
   common_log(AM_LOG(COMMON_LOG_LERROR),
         "GC-AM: Memory buffer too small: address=0x%08x, length=%u, span=%lu", address, size,
         (unsigned long)available);
   return NULL;
}

static bool am_copy_to_emu(u32 address, const u8 *source, u32 source_size, u32 offset, u32 length)
{
   u8 *dest;
   if (offset > source_size || length > source_size - offset)
   {
      common_log(AM_LOG(COMMON_LOG_LERROR),
            "GC-AM: Read overflow: offset=0x%08x, length=%u, source_size=%u", offset, length,
            source_size);
      return false;
   }
   dest = am_memory(address, length);
   if (dest)
      memcpy(dest, source + offset, length);
   return dest != NULL;
}

static bool am_copy_from_emu(u8 *dest, u32 dest_size, u32 offset, u32 address, u32 length)
{
   const u8 *source;
   if (offset > dest_size || length > dest_size - offset)
   {
      common_log(AM_LOG(COMMON_LOG_LERROR),
            "GC-AM: Write overflow: offset=0x%08x, length=%u, destination_size=%u", offset,
            length, dest_size);
      return false;
   }
   source = am_memory(address, length);
   if (source)
      memcpy(dest + offset, source, length);
   return source != NULL;
}

/* Right between a file and emulated memory */
static void am_write_file(RFILE *file, u32 offset, u32 address, u32 length)
{
   const u8 *const data = am_memory(address, length);
   if (!data)
      return;
   rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(file, data, length);
   rfile_flush(file);
}

static void am_read_file(RFILE *file, u32 offset, u32 address, u32 length)
{
   u8 *const data = am_memory(address, length);
   if (!data)
      return;
   rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START);
   rfile_read(file, data, length);
}

static void am_print_memory(u32 address, u32 length)
{
#if COMMON_LOG_HAS_DEBUG
   const memory_manager_t *const memory = core_system_memory(s_system);
   u32 i;
   for (i = 0; i < length; i += 0x10)
      common_log(AM_LOG(COMMON_LOG_LDEBUG), "GC-AM: %08x %08x %08x %08x",
            mem_read_u32(memory, address + i), mem_read_u32(memory, address + i + 4),
            mem_read_u32(memory, address + i + 8), mem_read_u32(memory, address + i + 12));
#else
   (void)address;
   (void)length;
#endif
}

/* The game */

am_game_type_t am_mediaboard_game_type(void)
{
   /* The second and third letters of the real game IDs (See boot.id within the game) */
   static const struct { char id[3]; u8 type; } games[] = {
      { "GG", AM_GAME_F_ZERO_AX },
      { "HA", AM_GAME_F_ZERO_AX_MONSTER },
      { "KP", AM_GAME_MARIO_KART_GP },
      { "KZ", AM_GAME_MARIO_KART_GP },
      { "NJ", AM_GAME_MARIO_KART_GP2 },
      { "NL", AM_GAME_MARIO_KART_GP2 },
      { "EJ", AM_GAME_VIRTUA_STRIKER_3 },
      { "EY", AM_GAME_VIRTUA_STRIKER_3 },
      { "LJ", AM_GAME_VIRTUA_STRIKER_4_2006 },
      { "LK", AM_GAME_VIRTUA_STRIKER_4_2006 },
      { "LL", AM_GAME_VIRTUA_STRIKER_4_2006 },
      { "HJ", AM_GAME_VIRTUA_STRIKER_4 },
      { "HN", AM_GAME_VIRTUA_STRIKER_4 },
      { "HZ", AM_GAME_VIRTUA_STRIKER_4 },
      { "JA", AM_GAME_VIRTUA_STRIKER_4 },
      { "JJ", AM_GAME_VIRTUA_STRIKER_4 },
      { "FX", AM_GAME_KEY_OF_AVALON },
      { "JN", AM_GAME_KEY_OF_AVALON },
      { "GX", AM_GAME_GEKITOU_PRO_YAKYUU },
      { "SB", AM_GAME_VIRTUA_STRIKER_3 },
      { "12", AM_GAME_VIRTUA_STRIKER_3 },
      { "EL", AM_GAME_VIRTUA_STRIKER_3 },
      { "00", AM_GAME_FIRMWARE_UPDATE }
   };
   char game_id[CORE_GAME_ID_SIZE];
   u32 i;

   core_config_game_id(game_id, sizeof(game_id));
   if (strlen(game_id) != 6)
      return AM_GAME_VIRTUA_STRIKER_3;
   for (i = 0; i < sizeof(games) / sizeof(games[0]); i++)
      if (memcmp(games[i].id, game_id + 1, 2) == 0)
         return (am_game_type_t)games[i].type;

   common_msg_alert(AM_ALERT, "Unknown game ID:%s, using default controls.", game_id);
   return AM_GAME_VIRTUA_STRIKER_3;
}

bool am_mediaboard_has_test_menu(void)
{
   return s_has_test_menu;
}

void am_mediaboard_map_firmware(bool is_mapped)
{
   s_is_firmware_mapped = is_mapped;
}

void am_mediaboard_set_keys(u32 key_a, u32 key_b, u32 key_c)
{
   s_keys[0] = key_a;
   s_keys[1] = key_b;
   s_keys[2] = key_c;
}

void am_mediaboard_insert_dimm(disc_blob_t *disc)
{
   disc_blob_close(s_dimm_disc);
   s_dimm_disc = disc;
}

/* The host's sockets */

static int am_last_host_error(void)
{
#ifdef _WIN32
   return WSAGetLastError();
#else
   return errno;
#endif
}

static bool am_is_would_block(int error)
{
#ifdef _WIN32
   return error == WSAEWOULDBLOCK;
#else
   return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS;
#endif
}

static void am_set_blocking(int host, bool is_blocking)
{
#ifdef _WIN32
   u_long value = is_blocking ? 0 : 1;
   ioctlsocket((SOCKET)host, FIONBIO, &value);
#else
   int value = is_blocking ? 0 : 1;
   ioctl(host, FIONBIO, &value);
#endif
}

/* A timeout of less than 0 is none */
static int am_poll(host_pollfd_t *fds, u32 count, s64 timeout_ms)
{
   const int timeout = timeout_ms > 0x7fffffff ? 0x7fffffff : (int)timeout_ms;
#ifdef _WIN32
   return WSAPoll(fds, count, timeout);
#else
   int result;
   do /* again where a signal broke it off */
      result = poll(fds, count, timeout);
   while (result < 0 && errno == EINTR);
   return result;
#endif
}

static void am_host_address(struct sockaddr_in *address, u8 family, common_ip_address_t ip,
      u16 port)
{
   memset(address, 0, sizeof(*address));
   address->sin_family = family;
   address->sin_port   = port;
   memcpy(&address->sin_addr, ip.bytes, sizeof(ip.bytes));
}

/* The program's sockets */

static int am_free_socket(void)
{
   /* TODO: This is a workaround to avoid a race: not the same one again right away.
    *
    * For some unknown reasons, the fd was:
    *  - shared between a client (connect) and a server (accept) socket.
    *  - closed but still used by the other in an invalid state. */
   int count;
   for (count = 0; count < AM_MAX_SOCKETS; count++)
   {
      const u32 i   = s_next_socket;
      s_next_socket = (s_next_socket + 1) % AM_MAX_SOCKETS;
      if (i >= AM_FIRST_SOCKET && s_sockets[i] < 0)
         return (int)i;
   }
   return AM_NO_SOCKET;
}

static int am_host_socket(u32 socket)
{
   if (socket < AM_MAX_SOCKETS)
      return s_sockets[socket];
   common_log(AM_LOG(COMMON_LOG_LWARNING), "GC-AM: Bad socket: %u", socket);
   return -1;
}

static void am_close_sockets(void)
{
   u32 i;
   for (i = 0; i < AM_MAX_SOCKETS; i++)
   {
      if (s_sockets[i] >= 0)
         host_socket_close(s_sockets[i]);
      s_sockets[i] = -1;
   }
}

/* The redirections. TODO: They should be parsed elsewhere, and not each time. */

/* One is original=replacement, and all after a space its description */
static bool am_parse_redirection(const char *text, size_t length, am_redirection_t *redirection)
{
   const char *const space = (const char*)memchr(text, ' ', length);
   const size_t size       = space ? (size_t)(space - text) : length;
   const char *const equal = (const char*)memchr(text, '=', size);
   const char *end;
   if (!equal)
      return false;
   end = text + size;
   if (memchr(equal + 1, '=', (size_t)(end - equal) - 1))
      return false;
   if (common_string_to_ipv4_port_range(text, (size_t)(equal - text), &redirection->original)
         && common_string_to_ipv4_port_range(equal + 1, (size_t)(end - equal) - 1,
            &redirection->replacement))
      return true;
   common_log(AM_LOG(COMMON_LOG_LERROR), "Bad IP redirection string: %.*s", (int)length, text);
   return false;
}

/* Where subject, which is in one range, is in the other. This logic could probably be better:
 * ranges of different sizes will be weird in general. */
static common_ipv4_port_t am_translate(const common_ipv4_port_range_t *from,
      const common_ipv4_port_range_t *to, common_ipv4_port_t subject)
{
   const u32 first_ip   = common_ipv4_port_ip_value(&to->first);
   const u64 num_ips    = (u64)common_ipv4_port_ip_value(&to->last) - first_ip + 1;
   const u32 ip_offset  = common_ipv4_port_ip_value(&subject)
      - common_ipv4_port_ip_value(&from->first);
   const u32 first_port = common_ipv4_port_value(&to->first);
   const u32 num_ports  = common_ipv4_port_value(&to->last) - first_port + 1;
   const u32 ip         = htonl(first_ip + (u32)(ip_offset % num_ips));

   memcpy(subject.ip_address.bytes, &ip, sizeof(ip));
   /* All ports for a replacement leave the port as it is. This allows "10.0.0.1:80-88=10.0.0.2" to
    * have the expected behavior. */
   if (num_ports != 65536)
   {
      const u32 port_offset = (u32)common_ipv4_port_value(&subject)
         - common_ipv4_port_value(&from->first);
      subject.port = htons((u16)(first_port + port_offset % num_ports));
   }
   return subject;
}

/* By the first redirection there is for the address; false where there is none. is_reverse is
 * back to what the program knows it as. */
static bool am_redirect(common_ip_address_t *ip, u16 *port, bool is_reverse)
{
   char *const text = config_get_string(&MAIN_TRIFORCE_IP_REDIRECTIONS);
   const char *next = text;
   bool is_found    = false;
   common_ipv4_port_t subject;

   subject.ip_address = *ip;
   subject.port       = *port;
   while (next && !is_found)
   {
      const char *const comma = strchr(next, ',');
      am_redirection_t redirection;
      if (am_parse_redirection(next, comma ? (size_t)(comma - next) : strlen(next),
            &redirection))
      {
         const common_ipv4_port_range_t *const from =
            is_reverse ? &redirection.replacement : &redirection.original;
         const common_ipv4_port_range_t *const to   =
            is_reverse ? &redirection.original : &redirection.replacement;
         if (common_ipv4_port_range_is_match(from, subject))
         {
            subject  = am_translate(from, to, subject);
            is_found = true;
         }
      }
      next = comma ? comma + 1 : NULL;
   }
   free(text);

   if (is_found)
   {
      const common_ip_address_text_t ip_text = common_ip_address_to_string(subject.ip_address);
      common_log(AM_LOG(COMMON_LOG_LINFO), "GC-AM: Redirecting to: %s:%u", ip_text.str,
            (unsigned)ntohs(subject.port));
      *ip   = subject.ip_address;
      *port = subject.port;
   }
   return is_found;
}

/* The network's commands. Each has its parameters in the media buffer from the word at parameter
 * on, and leaves its result in the word after the response's first. */

static void am_reply(u32 value)
{
   s_media[1]       = s_media[8];
   s_media_words[1] = value;
}

static void am_socket(const u32 *parameter)
{
   /* The protocol is not sent (determined automatically) */
   int result = am_free_socket();
   if (result != AM_NO_SOCKET)
   {
      const int host = (int)socket((int)parameter[0], (int)parameter[1], 0);
      if (host >= 0)
      {
         common_net_set_platform_socket_options(host);
         s_sockets[result] = host;
      }
      else
      {
         common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: failed to create socket (%s)",
               common_net_str_error());
         result = AM_NO_SOCKET;
      }
   }
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: socket( %u, %u ):%d", parameter[0],
         parameter[1], result);
   s_media[1]       = 0;
   s_media_words[1] = (u32)result;
}

static void am_close_socket(const u32 *parameter)
{
   const u32 index  = parameter[0];
   const int host   = am_host_socket(index);
   const int result = host_socket_close(host);
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: closesocket( %d(%u) ):%d", host, index,
         result);
   if (index < AM_MAX_SOCKETS)
      s_sockets[index] = -1;
   s_media_words[1] = (u32)result;
   s_last_error     = AM_ERROR_NONE;
}

/* The address a command has at address, of the size in length; false where it is not one */
static bool am_get_address(const char *what, u32 address, u32 length, am_socket_address_t *out)
{
   const u8 *data;
   if (length != sizeof(*out))
   {
      common_log(AM_NET_LOG(COMMON_LOG_LERROR), "GC-AM: %s: Unexpected length: %u", what, length);
      return false;
   }
   data = am_parameter(what, address, sizeof(*out));
   if (data)
      memcpy(out, data, sizeof(*out));
   return data != NULL;
}

/* A host port of the 1000 from first on that is free; 0 is any */
static bool am_bind_source(int host, common_ip_address_t ip, u16 first)
{
   u32 random   = (u32)core_clock_now();
   int attempts = first ? 10 : 1;
   for (; attempts; attempts--)
   {
      struct sockaddr_in address;
      u16 port = 0;
      random   = random * 1664525u + 1013904223u;
      if (first)
         port = (u16)(first + (random >> 16) % 1000);
      am_host_address(&address, AF_INET, ip, htons(port));
      if (bind(host, (const struct sockaddr*)&address, sizeof(address)) == 0)
         return true;
      common_log(AM_LOG(COMMON_LOG_LINFO), "GC-AM: bind to source port %u: %s", (unsigned)port,
            common_net_str_error());
   }
   return false;
}

/* Connects a non-blocking socket, waiting for it up to the program's timeout. Leaves the error, of
 * which success and would-block are one number. */
static bool am_connect_host(int host, const struct sockaddr_in *address)
{
   host_pollfd_t fd;
   socklen_t size = sizeof(int);
   int error      = 0;

   s_last_error = AM_ERROR_FAILED;
   if (connect(host, (const struct sockaddr*)address, sizeof(*address)) != 0)
   {
      if (!am_is_would_block(am_last_host_error()))
      {
         common_log(AM_LOG(COMMON_LOG_LWARNING), "GC-AM: connect: %s", common_net_str_error());
         return false;
      }

      /* TODO: The timeouts can be another socket's, and might block if they are too big */
      fd.fd      = host;
      fd.events  = POLLOUT;
      fd.revents = 0;
      if (am_poll(&fd, 1, s_timeouts[0] / 1000) < 0)
      {
         common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: connect: poll: %s",
               common_net_str_error());
         return false;
      }
      if (!(fd.revents & (POLLOUT | POLLERR)))
      {
         s_last_error = AM_ERROR_WOULD_BLOCK;
         return false;
      }
      if (getsockopt(host, SOL_SOCKET, SO_ERROR, (char*)&error, &size) != 0)
      {
         common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: connect: getsockopt: %s",
               common_net_str_error());
         return false;
      }
      if (error != 0)
      {
         common_log(AM_NET_LOG(COMMON_LOG_LERROR), "GC-AM: connect failed with error %d: %s",
               error, common_net_decode_error(error));
         return false;
      }
   }
   s_last_error = AM_ERROR_NONE;
   return true;
}

static void am_connect(const u32 *parameter)
{
   const int host = am_host_socket(parameter[0]);
   common_ip_address_text_t text;
   common_ip_address_t source = s_game_ip;
   u16 source_port            = 0;
   bool is_connected          = false;
   struct sockaddr_in address;
   am_socket_address_t to;

   if (!am_get_address("connect", parameter[1], parameter[2], &to))
      return;
   text = common_ip_address_to_string(to.ip);
   common_log(AM_NET_LOG(COMMON_LOG_LINFO), "GC-AM: connect( %d(%u), %s:%u )", host, parameter[0],
         text.str, (unsigned)ntohs(to.port));

   am_redirect(&to.ip, &to.port, false);
   am_host_address(&address, to.family, to.ip, to.port);

   /* Where there is a redirection for the IP the game gave itself, that is what the connection
    * comes from. FYI: We don't handle the situation if games bind outgoing TCP themselves. But I
    * think that's unlikely.
    * TODO: The end of the range of ports should be the redirection's, and not of a size that
    * matches our default config. */
   if (am_redirect(&source, &source_port, false)
         && !am_bind_source(host, source, ntohs(source_port)))
      s_last_error = AM_ERROR_FAILED;
   else
   {
      am_set_blocking(host, false);
      is_connected = am_connect_host(host, &address);
      am_set_blocking(host, true);
   }
   am_reply(is_connected ? 0 : AM_ERROR_FAILED);
}

/* A connection that waits; none is not waited for */
static int am_accept_host(int host, struct sockaddr_in *address)
{
   socklen_t size = sizeof(*address);
   host_pollfd_t fd;
   int result, client;

   fd.fd      = host;
   fd.events  = POLLIN;
   fd.revents = 0;
   if (am_poll(&fd, 1, 0) < 0)
   {
      common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: accept: poll: %s", common_net_str_error());
      s_last_error = AM_ERROR_FAILED;
      return AM_NO_SOCKET;
   }
   if (!(fd.revents & POLLIN))
   {
      s_last_error = AM_ERROR_WOULD_BLOCK;
      return AM_NO_SOCKET;
   }

   s_last_error = AM_ERROR_FAILED;
   result       = am_free_socket();
   if (result == AM_NO_SOCKET)
      return AM_NO_SOCKET;
   client = (int)accept(host, (struct sockaddr*)address, &size);
   if (client < 0)
   {
      common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: accept( %d ) failed: %s", host,
            common_net_str_error());
      return AM_NO_SOCKET;
   }
   common_net_set_platform_socket_options(client);
   s_sockets[result] = client;
   s_last_error      = AM_ERROR_NONE;
   return result;
}

static void am_accept(const u32 *parameter)
{
   const int host = am_host_socket(parameter[0]);
   common_ip_address_text_t text;
   struct sockaddr_in address;
   am_socket_address_t from;
   u8 *address_out = NULL;
   u8 *length_out;
   u32 available;
   u32 length = 0;
   int result;

   length_out = am_pointer(parameter[2], &available);
   if (available < sizeof(length))
      length_out = NULL;
   if (length_out)
   {
      memcpy(&length, length_out, sizeof(length));
      address_out = am_parameter("accept", parameter[1], length);
      if (!address_out)
      {
         /* Both are to be there, or neither. TODO: Not hardware tested. */
         s_last_error     = AM_ERROR_FAULT;
         s_media_words[1] = (u32)AM_NO_SOCKET;
         return;
      }
   }

   result           = am_accept_host(host, &address);
   s_media_words[1] = (u32)result;
   if (result == AM_NO_SOCKET)
      return;

   memset(&from, 0, sizeof(from));
   from.family = (u8)address.sin_family;
   from.port   = address.sin_port;
   memcpy(from.ip.bytes, &address.sin_addr, sizeof(from.ip.bytes));
   text = common_ip_address_to_string(from.ip);
   common_log(AM_LOG(COMMON_LOG_LNOTICE), "GC-AM: accept: %s:%u", text.str,
         (unsigned)ntohs(from.port));
   if (!address_out)
      return;

   am_redirect(&from.ip, &from.port, true);
   memcpy(address_out, &from, length < sizeof(from) ? length : sizeof(from));
   length = sizeof(from);
   memcpy(length_out, &length, sizeof(length));
}

static void am_bind(const u32 *parameter)
{
   const int host = am_host_socket(parameter[0]);
   common_ip_address_text_t text;
   struct sockaddr_in address;
   am_socket_address_t to;
   common_ip_address_t ip;
   int result;

   if (!am_get_address("bind", parameter[1], parameter[2], &to))
      return;
   text = common_ip_address_to_string(to.ip);
   common_log(AM_LOG(COMMON_LOG_LNOTICE), "GC-AM: bind( %d(%u), %s:%u )", host, parameter[0],
         text.str, (unsigned)ntohs(to.port));

   /* Any address is, for the redirections, the IP the game gave itself; it is any still where there
    * is none for that */
   ip = to.ip;
   if (memcmp(ip.bytes, common_ip_addr_any.bytes, sizeof(ip.bytes)) == 0)
      ip = s_game_ip;
   if (am_redirect(&ip, &to.port, false))
      to.ip = ip;

   am_host_address(&address, to.family, to.ip, to.port);
   result = bind(host, (const struct sockaddr*)&address, sizeof(address));
   if (result < 0)
   {
      const int error = am_last_host_error();
      text            = common_ip_address_to_string(to.ip);
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Failed to bind socket %s:%u, error %d: %s", text.str, (unsigned)ntohs(to.port),
            error, common_net_decode_error(error));
   }
   s_media_words[1] = (u32)result;
   s_last_error     = AM_ERROR_NONE;
}

/* TODO: These two might be blocking, depending on the timeouts */
static void am_transfer(const u32 *parameter, bool is_send)
{
   const char *const name = is_send ? "send" : "recv";
   const int host         = am_host_socket(parameter[0]);
   u8 *const data         = am_parameter(name, parameter[1], parameter[2]);
   const u32 length       = data ? parameter[2] : 0;
   const int result       = is_send
      ? (int)send(host, (const char*)data, length, COMMON_SEND_FLAGS)
      : (int)recv(host, (char*)data, length, 0);

   if (result < 0)
   {
      const int error = am_last_host_error();
      if (!am_is_would_block(error))
         common_log(AM_NET_LOG(COMMON_LOG_LERROR),
               "GC-AM: %s( %d(%u), 0x%08x, %u ) failed with error %d: %s", name, host,
               parameter[0], parameter[1], length, error, common_net_decode_error(error));
   }
   else if (result == 0 && !is_send)
      common_log(AM_NET_LOG(COMMON_LOG_LINFO), "GC-AM: recv( %d(%u), 0x%08x, %u ):0 shutdown "
            "received", host, parameter[0], parameter[1], length);
   am_reply((u32)result);
}

static void am_listen(const u32 *parameter)
{
   const int host   = am_host_socket(parameter[0]);
   const int result = listen(host, (int)parameter[1]);
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: listen( %d, %u ):%d", host, parameter[1],
         result);
   am_reply((u32)result);
}

/* The sockets of a set that are less than count get these events */
static void am_add_fd_set(host_pollfd_t *fds, u32 count, u32 address, short events)
{
   const u8 *const set = address ? am_parameter("fd_set", address, AM_FD_SET_SIZE) : NULL;
   u32 i;
   if (!set)
      return;
   for (i = 0; i < count; i++)
   {
      if (set[i / 8] & (1u << (i % 8)))
      {
         fds[i].fd      = am_host_socket(i);
         fds[i].events |= events;
      }
   }
}

/* The sockets that have any of these events are the set */
static void am_store_fd_set(const host_pollfd_t *fds, const u8 *sockets, u32 count, u32 address,
      short events)
{
   u8 *const set = address ? am_parameter("fd_set", address, AM_FD_SET_SIZE) : NULL;
   u32 i;
   if (!set)
      return;
   memset(set, 0, AM_FD_SET_SIZE);
   for (i = 0; i < count; i++)
      if (fds[i].revents & events)
         set[sockets[i] / 8] |= (u8)(1u << (sockets[i] % 8));
}

static void am_select(const u32 *parameter)
{
   /* Games sometimes send 256, all there are in a set */
   const u32 count = parameter[0] < AM_MAX_SOCKETS ? parameter[0] : AM_MAX_SOCKETS;
   const u32 reads = parameter[1], writes = parameter[2], excepts = parameter[3];
   host_pollfd_t fds[AM_MAX_SOCKETS];
   u8 sockets[AM_MAX_SOCKETS]; /* whose each is */
   u32 num_fds = 0;
   s64 timeout = -1;
   int result;
   u32 i;

   if (parameter[4])
   {
      const u8 *const time = am_parameter("select's timeout", parameter[4], AM_TIMEVAL_SIZE);
      if (time)
      {
         u64 seconds;
         u32 microseconds;
         memcpy(&seconds, time, sizeof(seconds));
         memcpy(&microseconds, time + sizeof(seconds), sizeof(microseconds));
         timeout = (s64)(seconds * 1000 + microseconds / 1000);
      }
   }
   if (timeout < 0)
   {
      /* TODO: We should have a way to break out of any timeout on shutdown.
       * e.g. include a "wakeup" socket in each `poll` call. */
      common_log(AM_LOG(COMMON_LOG_LWARNING), "GC-AM: select: Infinite timeout!");
   }

   for (i = 0; i < count; i++)
   {
      fds[i].fd      = -1;
      fds[i].events  = 0;
      fds[i].revents = 0;
   }
   /* TODO: There may be some edge cases where these don't map 1:1 with select's */
   am_add_fd_set(fds, count, reads, POLLIN);
   am_add_fd_set(fds, count, writes, POLLOUT);
   am_add_fd_set(fds, count, excepts, POLLPRI);

   /* Only those that are there and in a set */
   for (i = 0; i < count; i++)
   {
      if ((int)fds[i].fd >= 0)
      {
         sockets[num_fds] = (u8)i;
         fds[num_fds++]   = fds[i];
      }
   }

   result = am_poll(fds, num_fds, timeout);
   if (result >= 0)
   {
      am_store_fd_set(fds, sockets, num_fds, reads, POLLIN);
      am_store_fd_set(fds, sockets, num_fds, writes, POLLOUT);
      am_store_fd_set(fds, sockets, num_fds, excepts, POLLPRI);
   }
   else
      common_log(AM_NET_LOG(COMMON_LOG_LERROR), "GC-AM: select failed: %s",
            common_net_str_error());

   s_media[1]       = 0;
   s_media_words[1] = (u32)result;
}

static void am_set_sock_opt(const u32 *parameter)
{
   const int host   = am_host_socket(parameter[0]);
   const u8 *const value = am_parameter("setsockopt", parameter[3], parameter[4]);
   int result;
   if (!value && parameter[4])
      return;
   /* TODO: Ensure parameters are compatible with host's setsockopt */
   result = setsockopt(host, (int)parameter[1], (int)parameter[2], (const char*)value,
         (socklen_t)parameter[4]);
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: setsockopt( %d, %04x, %u, %08x, %u ):%d",
         host, parameter[1], parameter[2], parameter[3], parameter[4], result);
   am_reply((u32)result);
}

/* 0, or the host's error */
static int am_set_timeout(int host, int option, u32 timeout_ms)
{
#ifdef _WIN32
   const DWORD value = timeout_ms;
#else
   struct timeval value;
   value.tv_sec  = timeout_ms / 1000;
   value.tv_usec = timeout_ms % 1000 * 1000;
#endif
   return setsockopt(host, SOL_SOCKET, option, (const char*)&value, sizeof(value)) == 0
      ? 0 : am_last_host_error();
}

static void am_set_timeouts(const u32 *parameter)
{
   const int host = am_host_socket(parameter[0]);
   int result     = -1;

   memcpy(s_timeouts, parameter + 1, sizeof(s_timeouts));
   if (host >= 0)
   {
      result = am_set_timeout(host, SO_SNDTIMEO, s_timeouts[1]);
      if (result == 0)
         result = am_set_timeout(host, SO_RCVTIMEO, s_timeouts[2]);
   }
   common_log(AM_NET_LOG(host >= 0 ? COMMON_LOG_LINFO : COMMON_LOG_LERROR),
         "GC-AM: SetTimeOuts( %d(%u), %u, %u, %u ):%d", host, parameter[0], s_timeouts[0],
         s_timeouts[1], s_timeouts[2], result);
   am_reply((u32)result);
}

/* An address's text, at most of an address's length */
static void am_address_text(char *text, const u8 *data, u32 size)
{
   u32 length = 0;
   if (size > COMMON_IP_ADDRESS_TEXT_SIZE - 1)
      size = COMMON_IP_ADDRESS_TEXT_SIZE - 1;
   for (; length < size && data[length]; length++)
      text[length] = (char)data[length];
   text[length] = '\0';
}

static void am_modify_ip(const u32 *parameter)
{
   char text[COMMON_IP_ADDRESS_TEXT_SIZE];
   common_ipv4_port_range_t range;
   u32 size;
   const u8 *const data = am_pointer(parameter[0], &size);
   am_address_text(text, data, size);
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: modifyMyIPaddr(%s)", text);
   if (common_string_to_ipv4_port_range(text, strlen(text), &range))
      s_game_ip = range.first.ip_address;
}

/* The ones both paths have; false for any other */
static bool am_run_network_command(u32 command, const u32 *parameter)
{
   switch (command)
   {
      case AM_CLOSE_SOCKET:
         am_close_socket(parameter);
         return true;
      case AM_CONNECT:
         am_connect(parameter);
         return true;
      case AM_RECV:
         am_transfer(parameter, false);
         return true;
      case AM_SEND:
         am_transfer(parameter, true);
         return true;
      case AM_SOCKET:
         am_socket(parameter);
         return true;
      case AM_SELECT:
         am_select(parameter);
         return true;
      case AM_SET_SOCK_OPT:
         am_set_sock_opt(parameter);
         return true;
      case AM_MODIFY_MY_IP_ADDR:
         am_modify_ip(parameter);
         return true;
      case AM_INIT_LINK:
         common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: InitLink");
         return true;
      default:
         return false;
   }
}

/* The hardware's test: a first response with what is tested, and an interrupt with the result */

static void am_test_hardware_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   const bool is_second = userdata != 0;
   u32 *const response  = is_second ? s_response_2 : s_response_1;
   (void)cycles_late;

   memset(response, 0, AM_COMMAND_SIZE);
   response[0] = 0x03020000; /* the command, 0x03, and of it 0x02 */
   response[1] = 2;          /* good */
   response[2] = 100;        /* the progress */
   exi_baseboard_raise_interrupt(system, is_second ? AM_INTERRUPT_2 : AM_INTERRUPT_1);
}

/* On real systems the text at address, which is shown on the screen, has the status of the DIMM or
 * the GD-ROM. It is read with a swap. */
static void am_write_test_text(u32 address)
{
   memory_manager_t *const memory = core_system_memory(s_system);
   mem_write_u32_swap(memory, 0x54455354, address);     /* "TEST" */
   mem_write_u32_swap(memory, 0x204f4b00, address + 4); /* " OK\0" */
}

static void am_test_hardware(u32 type, u32 text_address, bool is_second)
{
   core_timing_t *const timing = core_system_timing(s_system);
   if (text_address)
      am_write_test_text(text_address);
   s_media_words[1] = type;

   ct_remove_event(timing, s_et_test_hardware);
   ct_schedule_event(timing, st_ticks_per_second(core_system_timers(s_system)) / 10000, /* 100us */
         s_et_test_hardware, is_second, CT_FROM_CPU);
}

/* The commands of the first path. Theirs are in the media buffer from its second 0x20 bytes on,
 * and their response in the first. */

/* The ones that are the same however they come; false for any other */
static bool am_run_board_command(u32 command, u8 segaboot_minor)
{
   switch (command)
   {
      case AM_UNKNOWN_000:
         s_media_words[1] = 1;
         return true;
      case AM_GET_DIMM_SIZE:
         s_media_words[1] = 0x20000000;
         return true;
      case AM_GET_SEGABOOT_VERSION:
         s_media[4]       = 0x03;
         s_media[5]       = segaboot_minor;
         s_media[6]       = 1; /* unknown, as all after it */
         s_media_words[2] = 1;
         s_media_words[4] = 0xff;
         return true;
      case AM_GET_SYSTEM_FLAGS:
         s_media[4] = 1;
         s_media[5] = AM_MEDIA_GD_ROM;
         /* Enable development mode (Sega Boot). This also allows region free booting. */
         s_media[6] = 1;
         s_media[8] = 0; /* the access count */
         return true;
      case AM_GET_SERIAL:
         memcpy(s_media + 4, "A89E-27A50364511", 16);
         return true;
      case AM_GET_NETWORK_CONFIG:
         s_media[4] = 1;
         return true;
      default:
         return false;
   }
}

static void am_begin_command_1(void)
{
   memset(s_media, 0, AM_COMMAND_SIZE);
   /* The counter and the command, and that it is done */
   s_media_words[0] = s_media_words[8] | 0x80000000;
}

static void am_end_command_1(void)
{
   memset(s_media + AM_COMMAND_SIZE, 0, AM_COMMAND_SIZE);
   memcpy(s_response_1, s_media_words, sizeof(s_response_1));
}

/* One started by a write */
static void am_run_command_1(void)
{
   const u32 command = s_media_words[8] >> 16;

   am_begin_command_1();
   if (command == AM_GET_STATUS)
   {
      s_media_words[1] = AM_STATUS_LOADED_PROGRAM;
      s_media_words[2] = 100;
   }
   else if (command == AM_TEST_HARDWARE)
      am_test_hardware(s_media_words[9], s_media_words[10], false);
   else if (!am_run_board_command(command, 0x09) && !(command & AM_COMMAND_CLEANUP))
   {
      common_log(AM_LOG(COMMON_LOG_LERROR), "Unhandled Media Board Command:%04x", command);
      common_msg_alert(AM_ALERT, "Unhandled Media Board Command:%04x", command);
   }
   am_end_command_1();
   exi_baseboard_raise_interrupt(s_system, AM_INTERRUPT_1);
}

static u32 am_media_be16(u32 offset)
{
   return ((u32)s_media[offset] << 8) | s_media[offset + 1];
}

static void am_setup_link(void)
{
   /* the size, the port, two bytes that are the number of the link and unknown, an unknown word,
    * then the IP, the target's, and two addresses in memory */
   common_ip_address_text_t text[2];
   int i;
   for (i = 0; i < 2; i++)
   {
      common_ip_address_t ip;
      memcpy(ip.bytes, &s_media_words[12 + i], sizeof(ip.bytes));
      text[i] = common_ip_address_to_string(ip);
   }
   common_log(AM_NET_LOG(COMMON_LOG_LNOTICE),
         "GC-AM: SetupLink: size %u, port %u, link %02x %02x, %04x, IP %s, target %s, %08x %08x",
         s_media[0x24] | ((unsigned)s_media[0x25] << 8),
         s_media[0x26] | ((unsigned)s_media[0x27] << 8), (unsigned)s_media[0x28],
         (unsigned)s_media[0x2a], am_media_be16(0x2c), text[0].str, text[1].str,
         common_swap32(s_media_words[14]), common_swap32(s_media_words[15]));
   s_media_words[1] = 0;
}

/* This sends a UDP packet to the target of the link */
static void am_search_devices(void)
{
   const u32 address = s_media_words[10] + (s_media[0x26] | ((u32)s_media[0x27] << 8));
   const u8 *const data = am_parameter("SearchDevices", address, 0x20);
   if (!data)
      return;
   if (COMMON_LOG_LNOTICE <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
   {
      u32 words[8];
      memcpy(words, data, sizeof(words));
      common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: SearchDevices: (%u) at %08x: "
            "%08x %08x %08x %08x %08x %08x %08x %08x", am_media_be16(0x24), address, words[0],
            words[1], words[2], words[3], words[4], words[5], words[6], words[7]);
   }
   s_media_words[1] = 0;
}

/* One the disc interface's own command is for */
static void am_execute_command_1(u32 command)
{
   am_begin_command_1();
   switch (command)
   {
      case AM_GET_STATUS:
         s_media_words[1] = s_board_status;
         s_media_words[2] = s_load_progress;
         if (s_load_progress < 100)
            s_load_progress++;
         else
            s_board_status = AM_STATUS_LOADED_PROGRAM;
         break;
      case AM_NETWORK_REINIT:
         break;
      case AM_TEST_HARDWARE:
         /* The type, 1 for the media board and 4 for the network, is in the 11th word too */
         am_write_test_text(s_media_words[12]);
         s_media_words[1] = s_media_words[9];
         break;
      case AM_UNKNOWN_605:
      case AM_UNKNOWN_608:
      case AM_UNKNOWN_614:
         common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: 0x%03x( %u )", command,
               s_media_words[10]);
         break;
      case AM_SETUP_LINK:
         am_setup_link();
         break;
      case AM_SEARCH_DEVICES:
         am_search_devices();
         break;
      default:
         if (!am_run_board_command(command, 0x11)
               && !am_run_network_command(command, s_media_words + 10))
            common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: Execute buffer UNKNOWN:%04x", command);
         break;
   }
   am_end_command_1();
}

/* The commands of the second path, started by a read. Theirs are at 0x200 in the media buffer, and
 * moved to where their response is to be. */
static void am_run_command_2(void)
{
   const u32 command          = s_media[0x202] | ((u32)s_media[0x203] << 8);
   const u32 *const parameter = s_media_words + 2;

   memcpy(s_media, s_media + 0x200, AM_COMMAND_SIZE);
   memset(s_media + 0x200, 0, AM_COMMAND_SIZE);
   s_media[0x204] = 1;

   switch (command)
   {
      case AM_NET_UNKNOWN_001:
         s_media_words[1] = 1;
         break;
      case AM_NET_GET_FIRMWARE_VERSION:
         s_media_words[1] = 0x1305; /* 13.05 */
         s_media[6]       = 1;      /* VxWorks */
         break;
      case AM_GET_SYSTEM_FLAGS:
         s_media[4] = 1;
         s_media[6] = AM_MASK_BOARD_NAND;
         s_media[7] = 1;
         break;
      case AM_GET_NETWORK_CONFIG:
         s_media[4]            = 1;
         s_is_netconfig_wanted = true;
         break;
      case AM_NET_UNKNOWN_103:
      case AM_NETWORK_REINIT:
         break;
      case AM_TEST_HARDWARE:
         am_test_hardware(s_media_words[1], s_media_words[2], true);
         break;
      case AM_ACCEPT:
         am_accept(parameter);
         break;
      case AM_BIND:
         am_bind(parameter);
         break;
      case AM_INET_ADDR:
      {
         char text[COMMON_IP_ADDRESS_TEXT_SIZE];
         am_address_text(text, s_network_commands, sizeof(s_network_commands));
         common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: InetAddr( %s )", text);
         am_reply(inet_addr(text));
         break;
      }
      case AM_LISTEN:
         am_listen(parameter);
         break;
      case AM_SET_TIMEOUTS:
         am_set_timeouts(parameter);
         break;
      case AM_GET_PARAM_BY_DHCP_EXEC:
         common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: GetParambyDHCPExec(%u)",
               parameter[0]);
         s_media[1]       = 0;
         s_media_words[1] = 0;
         break;
      case AM_GET_LAST_ERROR:
         /* Good enough, assuming it's called for the same socket right after an error.
          * TODO: Implement something similar per socket. */
         am_reply(s_last_error);
         break;
      case AM_ALL_NET_INIT:
         common_log(AM_NET_LOG(COMMON_LOG_LNOTICE), "GC-AM: AllNetInit");
         break;
      default:
         if (!am_run_network_command(command, parameter) && !(command & AM_COMMAND_CLEANUP))
            common_log(AM_LOG(COMMON_LOG_LERROR), "GC-AM: Command Unhandled: %04x", command);
         break;
   }

   s_media[3] |= 0x80; /* that it is done */
   memcpy(s_response_2, s_media_words, sizeof(s_response_2));
}

/* The disc interface's commands */

static void am_unhandled(const char *what, u32 address, u32 length)
{
   am_print_memory(address, length);
   common_log(AM_LOG(COMMON_LOG_LERROR), "Unhandled Media Board %s: offset=%08x length=%08x", what,
         address, length);
   common_msg_alert(AM_ALERT, "Unhandled Media Board %s: offset=%08x length=%08x", what, address,
         length);
}

static void am_read_status(u32 offset, u32 address, u32 length)
{
   memory_manager_t *const memory = core_system_memory(s_system);
   switch (offset)
   {
      case AM_ADDRESS_STATUS_1:
         mem_write_u16(memory, 1, address);
         break;
      case AM_ADDRESS_STATUS_2:
         mem_memset(memory, address, 0, length);
         break;
      case AM_ADDRESS_STATUS_3:
         mem_memset(memory, address, 0xff, length);
         mem_write_u32_swap(memory, 0x20000000, address); /* the DIMM's size, 512MB */
         mem_write_u32(memory, 0x4743414d, address + 4);  /* GCAM, a signature */
         break;
      case 0x80000100:
         mem_write_u32_swap(memory, 0x001f1f1f, address);
         break;
      case AM_ADDRESS_FIRMWARE_STATUS_1:
         mem_write_u32_swap(memory, 0x01fa, address);
         break;
      case AM_ADDRESS_FIRMWARE_STATUS_2:
         mem_write_u32_swap(memory, 1, address);
         break;
      case 0x80000160:
         mem_write_u32(memory, 0x00001e00, address);
         break;
      case 0x80000180:
         mem_write_u32(memory, 0, address);
         break;
      case 0x800001a0:
         mem_write_u32(memory, 0xffffffff, address);
         break;
      default:
         am_unhandled("Read", offset, length);
         break;
   }
}

static void am_read_network_config(u32 address)
{
   u8 *const config = am_memory(address, AM_NETWORK_CONFIG_SIZE);
   if (!config)
      return;
   memset(config, 0, AM_NETWORK_CONFIG_SIZE);
   rfile_seek(s_netcfg, 0, RETRO_VFS_SEEK_POSITION_START);
   rfile_read(s_netcfg, config, AM_NETWORK_CONFIG_SIZE);
   /* The first is an index of a menu's table, whose entry 0 is NULL and would be followed: 2 is a
    * valid one */
   if (config[0] == 0)
      config[0] = 2;
}

/* The two places the DIMM's 8MB of memory are at; what is at offset in it */
static bool am_is_dimm_memory(u32 offset, u32 *dimm_offset)
{
   *dimm_offset = offset - AM_ADDRESS_DIMM_MEMORY_1;
   if (*dimm_offset < AM_DIMM_MEMORY_SIZE)
      return true;
   *dimm_offset = offset - AM_ADDRESS_DIMM_MEMORY_2;
   return *dimm_offset < AM_DIMM_MEMORY_SIZE;
}

/* False where it fails */
static bool am_read(u32 offset, u32 address, u32 length)
{
   u32 dimm_offset, size;
   const u8 *board;
   u8 *data;

   if ((offset & 0x8fff0000) == 0x80000000)
   {
      am_read_status(offset, address, length);
      return true;
   }
   if (offset == 0 && length == AM_NETWORK_CONFIG_SIZE)
   {
      am_read_file(s_netcfg, 0, address, length);
      return true;
   }
   if (offset == AM_ADDRESS_DIMM_EXTRA_SETTINGS && length == 0x20)
   {
      /* whether the media's CRC is checked */
      am_read_file(s_extra, 0, address, length);
      return true;
   }
   if (am_is_dimm_memory(offset, &dimm_offset))
   {
      am_read_file(s_dimm, dimm_offset, address, length);
      return true;
   }
   if (offset == AM_ADDRESS_NETWORK_CONTROL && length == 0x20)
   {
      am_read_file(s_netctrl, 0, address, length);
      return true;
   }

   if (offset - AM_ADDRESS_ALL_NET_BUFFER < AM_ALL_NET_BUFFER_SIZE)
   {
      /* A fake reply, as much of it as is asked for */
      const u32 start = offset - AM_ADDRESS_ALL_NET_BUFFER;
      const u32 left  = start < sizeof(am_all_net_reply)
         ? (u32)sizeof(am_all_net_reply) - start : 0;
      common_log(AM_LOG(COMMON_LOG_LINFO), "GC-AM: Read All.Net Buffer (%08x,%u)", offset, length);
      am_copy_to_emu(address, (const u8*)am_all_net_reply, sizeof(am_all_net_reply),
            left ? start : 0, length < left ? length : left);
      return true;
   }

   board = am_pointer(offset, &size);
   if (board && s_is_netconfig_wanted && length == AM_NETWORK_CONFIG_SIZE)
   {
      s_is_netconfig_wanted = false;
      am_read_network_config(address);
      return true;
   }
   if (offset == AM_ADDRESS_COMMAND_V2 && length == AM_COMMAND_SIZE)
   {
      am_copy_to_emu(address, (const u8*)s_response_1, sizeof(s_response_1), 0, length);
      return true;
   }
   if (offset == AM_ADDRESS_COMMAND_V2_2 && length == AM_COMMAND_SIZE)
   {
      am_copy_to_emu(address, (const u8*)s_response_2, sizeof(s_response_2), 0, length);
      return true;
   }
   if (board)
   {
      am_copy_to_emu(address, board, size, 0, length);
      am_print_memory(address, length);
      return true;
   }

   if (offset == AM_ADDRESS_EXECUTE_2)
   {
      am_run_command_2();
      mem_memset(core_system_memory(s_system), address, 0, length);
      exi_baseboard_raise_interrupt(s_system, AM_INTERRUPT_2);
      return true;
   }

   if (offset >= AM_ADDRESS_DISC_END)
   {
      am_unhandled("Read", offset, length);
      return true;
   }
   if (s_is_firmware_mapped)
   {
      am_copy_to_emu(address, s_firmware, sizeof(s_firmware), offset, length);
      return true;
   }

   data = am_memory(address, length);
   return data && s_dimm_disc && disc_blob_read(s_dimm_disc, offset, length, data);
}

static void am_write(u32 offset, u32 address, u32 length)
{
   const memory_manager_t *const memory = core_system_memory(s_system);
   u32 dimm_offset, size;
   u8 *board;

   /* These two magic writes allow a new firmware to be programmed */
   if ((offset == AM_ADDRESS_FIRMWARE_MAGIC_1 || offset == AM_ADDRESS_FIRMWARE_MAGIC_2)
         && length == 0x20)
      s_is_firmware_mapped = true;
   else if (s_is_firmware_mapped
         && offset - AM_ADDRESS_FIRMWARE_MAPPED <= AM_FIRMWARE_SIZE)
      am_copy_from_emu(s_firmware, sizeof(s_firmware), offset - AM_ADDRESS_FIRMWARE_MAPPED,
            address, length);
   else if (offset == 0 && length == AM_NETWORK_CONFIG_SIZE)
      am_write_file(s_netcfg, 0, address, length);
   else if (offset == AM_ADDRESS_DIMM_EXTRA_SETTINGS && length == 0x20)
      am_write_file(s_extra, 0, address, length);
   else if (offset >= AM_ADDRESS_BACKUP_MEMORY && offset < 0x00800000)
      am_write_file(s_backup, 0, address, length);
   else if (am_is_dimm_memory(offset, &dimm_offset))
      am_write_file(s_dimm, dimm_offset, address, length);
   else if (offset >= AM_ADDRESS_FIRMWARE && offset < AM_ADDRESS_FIRMWARE_END)
   {
      common_log(AM_LOG(COMMON_LOG_LINFO), "GC-AM: Write Firmware (%08x)", offset);
      am_print_memory(address, length);
   }
   else if (offset == AM_ADDRESS_NETWORK_CONTROL && length == 0x20)
      am_write_file(s_netctrl, 0, address, length);
   else if (offset == AM_ADDRESS_EXECUTE_1 && length == 0x20 && mem_read_u8(memory, address) == 1)
      am_run_command_1();
   else if ((board = am_pointer(offset, &size)) != NULL)
   {
      /* A new network configuration, for SET IP ADDRESS, is told by its size and a status that is
       * not zero: the command it is for (0x204) comes only after it */
      if (length == AM_NETWORK_CONFIG_SIZE && s_netcfg && mem_read_u8(memory, address) != 0)
         am_write_file(s_netcfg, 0, address, length);
      am_copy_from_emu(board, size, 0, address, length);
      am_print_memory(address, length);
   }
   else if (offset >= AM_ADDRESS_DISC_END)
      am_unhandled("Write", offset, length);
}

bool am_mediaboard_execute(u32 *command_buffer, u32 *immediate_buffer, u32 address, u32 length)
{
   const memory_manager_t *const memory = core_system_memory(s_system);
   u32 seed, command, offset;
   int i;

   for (i = 0; i < 3; i++)
      command_buffer[i] ^= s_keys[i];
   seed = command_buffer[0] >> 16;
   for (i = 0; i < 3; i++)
      s_keys[i] *= seed;

   /* Key setup for Triforce IPL:
    * These RAM offsets always hold the key for the next command. Since two dummy commands are sent
    * before any real ones, you can just use the key from RAM without missing a real command. */
   if (s_keys[0] == 0 && mem_read_u32(memory, 0))
   {
      hle_patch(s_system, 0x813048b8, "OSReport");
      hle_patch(s_system, 0x8130095c, "OSReport"); /* Apploader */
      for (i = 0; i < 3; i++)
         s_keys[i] = mem_read_u32(memory, (u32)i * 4);
   }

   command = command_buffer[0] & 0xff;
   offset  = command_buffer[1] << 2;
   if (AM_HAS_DEBUG)
      common_log(AM_LOG(COMMON_LOG_LDEBUG),
            "GC-AM: %02x %08x DMA=addr:%08x,len:%08x Keys: %08x %08x %08x", command, offset,
            address, length, s_keys[0], s_keys[1], s_keys[2]);

   /* Test mode, which OSResetSystem sets. The firmware is not mapped while in SegaBoot. */
   if (offset == 0x2440 && mem_read_u32(memory, 0x811fff00) == 1
         && mem_read_u32(memory, 0x8006bf70) != 0x0a536567)
      s_is_firmware_mapped = true;

   switch (command)
   {
      case DI_INQUIRY:
         s_is_firmware_mapped = false;
         switch (am_mediaboard_game_type())
         {
            case AM_GAME_VIRTUA_STRIKER_4_2006:
            case AM_GAME_KEY_OF_AVALON:
            case AM_GAME_MARIO_KART_GP:
            case AM_GAME_MARIO_KART_GP2:
            case AM_GAME_FIRMWARE_UPDATE:
               *immediate_buffer = PROTOCOL_VERSION_2;
               break;
            default:
               *immediate_buffer = PROTOCOL_VERSION_1;
               break;
         }
         return true;

      case DI_READ:
         return am_read(offset, address, length);

      case DI_WRITE:
         am_write(offset, address, length);
         return true;

      case DI_EXECUTE:
      {
         const u32 board_command = s_media_words[8] >> 16;
         if (board_command == AM_UNKNOWN_000)
            return true;
         if (offset == 0 && length == 0)
         {
            am_execute_command_1(board_command);
            return true;
         }
         common_log(AM_LOG(COMMON_LOG_LERROR), "Unhandled Media Board Execute:%04x",
               board_command);
         common_msg_alert(AM_ALERT, "Unhandled Media Board Execute:%04x", board_command);
         return true;
      }

      default:
         common_log(AM_LOG(COMMON_LOG_LERROR), "Unhandled Media Board Command:%02x", command);
         common_msg_alert(AM_ALERT, "Unhandled Media Board Command:%02x", command);
         return true;
   }
}

/* The file of that name in the Triforce's folder is *file from here on, for both reading and
 * writing, made where it is not there. path has room for PATH_MAX_LENGTH. */
static void am_open_file(RFILE **file, char *path, const char *name)
{
   rfile_close(*file);
   snprintf(path, PATH_MAX_LENGTH, "%s%s", common_file_user_path(D_TRIUSER_IDX), name);
   *file = rfile_open(path, common_file_exists(path) ? "rb+" : "wb+");
   if (!*file)
      common_msg_alert(AM_ALERT, "Failed to open/create: %s", path);
}

/* SegaBoot is firmware, but older installations keep it alongside other Triforce data */
static bool am_load_segaboot(char *path)
{
   RFILE *file;
   u64 size;

   snprintf(path, PATH_MAX_LENGTH, "%s" TRI_SYS_DIR DIR_SEP "segaboot.gcm",
         common_file_sys_directory());
   file = rfile_open(path, "rb");
   if (!file)
   {
      snprintf(path, PATH_MAX_LENGTH, "%ssegaboot.gcm", common_file_user_path(D_TRIUSER_IDX));
      file = rfile_open(path, "rb");
   }
   if (!file)
   {
      common_msg_alert(AM_ALERT,
            "Failed to read segaboot.gcm, which is required for test menus. Tried %s"
            TRI_SYS_DIR DIR_SEP " and %s", common_file_sys_directory(), path);
      return false;
   }

   size = rfile_size(file);
   rfile_read(file, s_firmware, size < sizeof(s_firmware) ? (size_t)size : sizeof(s_firmware));
   rfile_close(file);
   return true;
}

void am_mediaboard_init(core_system_t *system)
{
   char *const path = (char*)malloc(PATH_MAX_LENGTH);
   char game_id[CORE_GAME_ID_SIZE];
   char name[CORE_GAME_ID_SIZE + 16];
   u32 i;

   if (!path)
      abort();
   s_system = system;
   memset(s_media_words, 0, sizeof(s_media_words));
   memset(s_response_1, 0, sizeof(s_response_1));
   memset(s_response_2, 0, sizeof(s_response_2));
   memset(s_network_buffer, 0, sizeof(s_network_buffer));
   memset(s_network_commands, 0, sizeof(s_network_commands));
   memset(s_all_net_buffer, 0, sizeof(s_all_net_buffer));
   memset(s_all_net_settings, 0, sizeof(s_all_net_settings));
   memset(s_firmware, 0xff, sizeof(s_firmware));
   memset(&s_game_ip, 0, sizeof(s_game_ip));
   for (i = 0; i < AM_MAX_SOCKETS; i++)
      s_sockets[i] = -1;

   /* The game is loading still, to have a chance to enter test mode */
   s_board_status        = AM_STATUS_LOADING_PROGRAM;
   s_load_progress       = 80;
   s_is_firmware_mapped  = false;
   s_is_netconfig_wanted = false;
   s_last_error          = AM_ERROR_NONE;
   s_next_socket         = AM_FIRST_SOCKET;
   am_mediaboard_set_keys(0, 0, 0);

   s_et_test_hardware = ct_register_event(core_system_timing(system), "AMMediaboardTestHwPhase2",
         am_test_hardware_callback);

   core_config_game_id(game_id, sizeof(game_id));
   am_open_file(&s_netcfg, path, "trinetcfg.bin");
   am_open_file(&s_netctrl, path, "trinetctrl.bin");
   am_open_file(&s_extra, path, "triextra.bin");
   snprintf(name, sizeof(name), "tridimm_%s.bin", game_id);
   am_open_file(&s_dimm, path, name);
   snprintf(name, sizeof(name), "backup_%s.bin", game_id);
   am_open_file(&s_backup, path, name);

   s_has_test_menu = am_load_segaboot(path);
   free(path);
}

void am_mediaboard_shutdown(void)
{
   RFILE **const files[] = { &s_netcfg, &s_netctrl, &s_extra, &s_backup, &s_dimm };
   u32 i;
   for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
   {
      rfile_close(*files[i]);
      *files[i] = NULL;
   }
   am_mediaboard_insert_dimm(NULL);
   am_close_sockets();
}

void am_mediaboard_do_state(struct pointer_wrap *p)
{
   u8 sockets[AM_FD_SET_SIZE];
   u32 i;

   pointer_wrap_do_bool(p, &s_is_firmware_mapped);
   pointer_wrap_do_bool(p, &s_has_test_menu);
   POINTER_WRAP_DO(p, s_timeouts);
   POINTER_WRAP_DO(p, s_last_error);
   POINTER_WRAP_DO(p, s_keys);
   POINTER_WRAP_DO(p, s_firmware);
   POINTER_WRAP_DO(p, s_media_words);
   POINTER_WRAP_DO(p, s_response_1);
   POINTER_WRAP_DO(p, s_response_2);
   POINTER_WRAP_DO(p, s_network_commands);
   POINTER_WRAP_DO(p, s_network_buffer);
   POINTER_WRAP_DO(p, s_all_net_buffer);
   POINTER_WRAP_DO(p, s_all_net_settings);
   POINTER_WRAP_DO(p, s_next_socket);
   POINTER_WRAP_DO(p, s_game_ip);
   pointer_wrap_do_bool(p, &s_is_netconfig_wanted);
   POINTER_WRAP_DO(p, s_board_status);
   POINTER_WRAP_DO(p, s_load_progress);

   /* TODO: Handle the files better: they are not in the state, and data corruption is probably
    * currently possible.
    *
    * TODO: Handle sockets better. For now, there is a new TCP socket for any that existed. We
    * should probably re-bind sockets and handle UDP sockets. */
   memset(sockets, 0, sizeof(sockets));
   for (i = 0; i < AM_MAX_SOCKETS; i++)
      if (s_sockets[i] >= 0)
         sockets[i / 8] |= (u8)(1u << (i % 8));
   POINTER_WRAP_DO(p, sockets);

   if (pointer_wrap_is_read(p))
   {
      s_next_socket %= AM_MAX_SOCKETS;
      am_close_sockets();
      for (i = AM_FIRST_SOCKET; i < AM_MAX_SOCKETS; i++)
         if (sockets[i / 8] & (1u << (i % 8)))
            s_sockets[i] = (int)socket(AF_INET, SOCK_STREAM, 0);
   }
}
