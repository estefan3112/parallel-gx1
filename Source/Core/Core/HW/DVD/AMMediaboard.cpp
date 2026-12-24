// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DVD/AMMediaboard.h"

#include <cassert>
#include <cinttypes>

#include <bit>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

#include <cstdio>

#include "Common/BitUtils.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboardC.h"
#include "Core/HW/EXI/EXI_DeviceBaseboard.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Network/HostSockets.h"
#include "Core/System.h"

#include "DiscIO/CachedBlob.h"

#if defined(__linux__) or defined(__APPLE__) or defined(__FreeBSD__) or defined(__NetBSD__) or     \
    defined(__OpenBSD__) or defined(__HAIKU__)

#include <unistd.h>


static constexpr auto* closesocket = close;
static auto ioctlsocket(auto... args)
{
  return ioctl(args...);
}

static constexpr int WSAEWOULDBLOCK = 10035;
static constexpr int SOCKET_ERROR = -1;

using SOCKET = int;
using WSAPOLLFD = pollfd;

static constexpr SOCKET INVALID_SOCKET = SOCKET(~0);

static int WSAGetLastError()
{
  switch (errno)
  {
#if EAGAIN != EWOULDBLOCK
  case EAGAIN:
#endif
  case EINPROGRESS:
  case EWOULDBLOCK:
    return WSAEWOULDBLOCK;
  default:
    break;
  }

  return errno;
}

#endif

namespace AMMediaboard
{

// Written via Write_U32_Swap (LE) because PPC display code reads with lwz + manual bswap32.
static constexpr u32 TEST_OK_WORD0 = 0x54455354;  // "TEST"
static constexpr u32 TEST_OK_WORD1 = 0x204F4B00;  // " OK\0"

MediaBoardRange::MediaBoardRange(u32 start_, u32 size_, u8* buffer_, std::size_t buffer_size_)
    : start{start_}, end{start_ + (size_ < buffer_size_ ? size_ : u32(buffer_size_))},
      buffer{buffer_}, buffer_size{buffer_size_}
{
  if (size_ <= buffer_size_)
    return;
  WARN_LOG(AMMEDIABOARD,
           "Invalid MediaBoardRange: start=0x%08x, size=0x%06x, buffer_size=0x%06" PRIx64, start,
           size_, (u64)buffer_size_);
}


enum class GuestSocket : s32
{
};
static constexpr auto INVALID_GUEST_SOCKET = GuestSocket(-1);

struct TimeVal
{
  // TODO: Verify this.
  u64 seconds;
  u32 microseconds;
};

struct GuestFdSet
{
  static constexpr std::size_t BIT_COUNT = 256;

  u8 bits[BIT_COUNT / CHAR_BIT]{};

  constexpr bool IsFdSet(GuestSocket s) const
  {
    const auto index = std::size_t(s);
    assert(index < BIT_COUNT);
    return (bits[index / CHAR_BIT] & (1u << (index % CHAR_BIT))) != 0;
  }

  void SetFd(GuestSocket s, bool value = true)
  {
    const auto index = std::size_t(s);
    assert(index < BIT_COUNT);
    common_set_bit(&bits[index / CHAR_BIT], index % CHAR_BIT, value);
  }
};
static_assert(sizeof(GuestFdSet) == 32);

// This seems to be based on VxWorks sockaddr_in.
struct GuestSocketAddress
{
  // Seemingly always zero or random values ? Game bug ?
  // This is the struct size in VxWorks.
  u8 unknown_value;

  u8 ip_family;
  u16 port;  // Network byte order.
  common_ip_address_t ip_address;
  u8 padding[8];
};
static_assert(sizeof(GuestSocketAddress) == 16);

static bool s_firmware_map = false;
static bool s_test_menu = false;
static u32 s_timeouts[3] = {20000, 20000, 20000};
static u32 s_last_error = SSC_SUCCESS;

static u32 s_gcam_key_a = 0;
static u32 s_gcam_key_b = 0;
static u32 s_gcam_key_c = 0;

static RFILE* s_netcfg;
static RFILE* s_netctrl;
static RFILE* s_extra;
static RFILE* s_backup;
static RFILE* s_dimm;

static DiscIO::BlobReader* s_dimm_disc;  // owned

static u8 s_firmware[0x200000];
static u32 s_media_buffer_32[0xc0];
static u8* const s_media_buffer = reinterpret_cast<u8*>(s_media_buffer_32);

// Both Execute paths write responses to s_media_buffer, so one overwrites the other.
// Keep separate copies so each path's DMA Read returns its own response.
static u32 s_exec1_last_response[8]{};
static u32 s_exec2_last_response[8]{};

static ct_event_type_t* s_et_test_hw_phase2 = nullptr;
static u8 s_network_command_buffer[0x4ffe00];
static u8 s_network_buffer[0x80000];
static u8 s_allnet_buffer[0x1000];
static u8 s_allnet_settings[0x8500];

static common_ip_address_t s_game_modified_ip_address;

// Fake loading the game to have a chance to enter test mode
static u32 s_board_status = LoadingGameProgram;
static u32 s_load_progress = 80;

static constexpr std::size_t MAX_IPV4_STRING_LENGTH = 15;

constexpr char s_allnet_reply[] = {
    "uri=http://"
    "sega.com&host=sega.com&nickname=sega&name=sega&year=2025&month=08&day=16&hour=21&minute=10&"
    "second=12&place_id=1234&setting=0x123&region0=jap&region_name0=japan&region_name1=usa&region_"
    "name2=asia&region_name3=export&end"};

static const MediaBoardRange s_mediaboard_ranges[] = {
    {DIMMCommandVersion1, 0x40, s_media_buffer, sizeof(s_media_buffer_32)},
    {DIMMCommandVersion2, 0x60, s_media_buffer, sizeof(s_media_buffer_32)},
    {DIMMCommandVersion2_2, 0x220, s_media_buffer, sizeof(s_media_buffer_32)},
    {NetworkCommandAddress1, 0x1040, s_network_command_buffer, sizeof(s_network_command_buffer)},
    {NetworkCommandAddress2, 0x40000, s_network_command_buffer,
     sizeof(s_network_command_buffer)},  // TODO: Guesswork, verify this.
    {NetworkBufferAddress1, 0x10000, s_network_buffer, sizeof(s_network_buffer)},
    {NetworkBufferAddress2, 0x10000, s_network_buffer, sizeof(s_network_buffer)},
    {NetworkBufferAddress3, 0x50000, s_network_buffer, sizeof(s_network_buffer)},
    {NetworkBufferAddress4, 0xc0000, s_network_buffer,
     sizeof(s_network_buffer)},  // TODO: size bigger than buffer's?
    {NetworkBufferAddress5, 0x10000, s_network_buffer, sizeof(s_network_buffer)},
    {AllNetSettings, 0x8000, s_allnet_settings, sizeof(s_allnet_settings)},
    {AllNetBuffer, 0x1000, s_allnet_buffer, sizeof(s_allnet_buffer)},
};

// The host bytes behind a mediaboard address, lent; nullptr when unmapped.
static u8* GetMediaboardPointer(u32 address, std::size_t* size)
{
  for (const auto& range : s_mediaboard_ranges)
  {
    if (address >= range.start && address < range.end)
    {
      *size = range.buffer_size - (address - range.start);
      return range.buffer + (address - range.start);
    }
  }

  *size = 0;
  return nullptr;
}

struct GameMapEntry
{
  u16 triforce_id;
  GameType game_type;
};

static const GameMapEntry s_game_map[] = {
    {0x4747, FZeroAX},
    {0x4841, FZeroAXMonster},
    {0x4B50, MarioKartGP},
    {0x4B5A, MarioKartGP},
    {0x4E4A, MarioKartGP2},
    {0x4E4C, MarioKartGP2},
    {0x454A, VirtuaStriker3},
    {0x4559, VirtuaStriker3},
    {0x4C4A, VirtuaStriker4_2006},
    {0x4C4B, VirtuaStriker4_2006},
    {0x4C4C, VirtuaStriker4_2006},
    {0x484A, VirtuaStriker4},
    {0x484E, VirtuaStriker4},
    {0x485A, VirtuaStriker4},
    {0x4A41, VirtuaStriker4},
    {0x4A4A, VirtuaStriker4},
    {0x4658, KeyOfAvalon},
    {0x4A4E, KeyOfAvalon},
    {0x4758, GekitouProYakyuu},
    {0x5342, VirtuaStriker3},
    {0x3132, VirtuaStriker3},
    {0x454C, VirtuaStriker3},
    {0x3030, FirmwareUpdate},
};

// Sockets FDs are required to go from 0 to 63.
// Games use the FD as indexes so we have to workaround it.

static SOCKET s_sockets[SOCKET_FD_MAX];

// TODO: Verify this.
static constexpr u32 FIRST_VALID_FD = 1;
static u32 s_next_valid_fd = FIRST_VALID_FD;

// Flag: next 128-byte DMA Read from the media buffer should return network config
static bool s_netconfig_read_pending = false;

static GuestSocket GetAvailableGuestSocket()
{
  // TODO: This is a workaround to avoid a race.
  //
  // For some unknown reasons, the fd was:
  //  - shared between a client (connect) and a server (accept) socket.
  //  - closed but still used by the other in an invalid state.
  u32 count = SOCKET_FD_MAX;
  while (count--)
  {
    const u32 i = s_next_valid_fd;
    s_next_valid_fd = (s_next_valid_fd + 1) % SOCKET_FD_MAX;
    if (i < FIRST_VALID_FD)
      continue;
    if (s_sockets[i] == INVALID_SOCKET)
      return GuestSocket(i);
  }

  // Out of sockets.
  return INVALID_GUEST_SOCKET;
}

static SOCKET GetHostSocket(GuestSocket x)
{
  const auto index = u32(x);

  if (index < SOCKET_FD_MAX)
    return s_sockets[index];

  WARN_LOG(AMMEDIABOARD, "GC-AM: Bad GuestSocket value: %u", index);
  return INVALID_SOCKET;
}

static GuestSocket GetGuestSocket(SOCKET x)
{
  for (std::size_t i = FIRST_VALID_FD; i < SOCKET_FD_MAX; i++)
  {
    if (s_sockets[i] == x)
      return GuestSocket(i);
  }

  ERROR_LOG(AMMEDIABOARD, "GuestSocket not found. This should not happen.");
  return INVALID_GUEST_SOCKET;
}

static std::string_view GetSafeString(u32 offset, u32 max_length)
{
  std::size_t str_size;
  u8* const str_ptr = GetMediaboardPointer(offset, &str_size);

  if (!str_size)
    return {};

  // Don't exceed max_length or end of buffer.
  const std::size_t adjusted_length = max_length < str_size ? max_length : str_size;
  const auto length = strnlen(reinterpret_cast<char*>(str_ptr), adjusted_length);

  return {reinterpret_cast<char*>(str_ptr), length};
}

static bool SafeCopyToEmu(memory_manager_t& memory, u32 address, const u8* source, u64 source_size,
                          u32 offset, u32 length)
{
  if (offset > source_size || length > source_size - offset)
  {
    ERROR_LOG(AMMEDIABOARD, "GC-AM: Read overflow: offset=0x%08x, length=%u, source_size=%" PRIu64,
              offset, length, (u64)source_size);
    return false;
  }

  size_t span_size;
  mem_get_pointer_and_size(&memory, address, &span_size);
  if (length > span_size)
  {
    ERROR_LOG(AMMEDIABOARD,
              "GC-AM: Memory buffer too small: address=0x%08x, length=%u, span=%" PRIu64, address,
              length, (u64)span_size);
    return false;
  }

  mem_copy_to_emu(&memory, address, source + offset, length);
  return true;
}

static bool SafeCopyFromEmu(memory_manager_t& memory, u8* destination, u32 address,
                            u64 destination_size, u32 offset, u32 length)
{
  if (offset > destination_size || length > destination_size - offset)
  {
    ERROR_LOG(AMMEDIABOARD,
              "GC-AM: Write overflow: offset=0x%08x, length=%u, destination_size=%" PRIu64, offset,
              length, (u64)destination_size);
    return false;
  }

  size_t span_size;
  mem_get_pointer_and_size(&memory, address, &span_size);
  if (length > span_size)
  {
    ERROR_LOG(AMMEDIABOARD,
              "GC-AM: Memory buffer too small: address=0x%08x, length=%u, span=%" PRIu64, address,
              length, (u64)span_size);
    return false;
  }

  mem_copy_from_emu(&memory, destination + offset, address, length);
  return true;
}

static GuestSocket socket_(int af, int type, int protocol)
{
  const auto guest_socket = GetAvailableGuestSocket();
  if (guest_socket == INVALID_GUEST_SOCKET)
    return INVALID_GUEST_SOCKET;

  const s32 host_fd = socket(af, type, protocol);
  if (host_fd < 0)
  {
    ERROR_LOG(AMMEDIABOARD, "GC-AM: failed to create socket (%s)", common_net_str_error());
    return INVALID_GUEST_SOCKET;
  }

  common_net_set_platform_socket_options(host_fd);

  s_sockets[u32(guest_socket)] = host_fd;
  return guest_socket;
}

static GuestSocket accept_(int fd, sockaddr* addr, socklen_t* len)
{
  const auto guest_socket = GetAvailableGuestSocket();
  if (guest_socket == INVALID_GUEST_SOCKET)
    return INVALID_GUEST_SOCKET;

  const s32 host_fd = accept(fd, addr, len);
  if (host_fd < 0)
    return INVALID_GUEST_SOCKET;

  common_net_set_platform_socket_options(host_fd);

  s_sockets[u32(guest_socket)] = host_fd;
  return guest_socket;
}

static inline void PrintMBBuffer(u32 address, u32 length)
{
  const auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();

  for (u32 i = 0; i < length; i += 0x10)
  {
    DEBUG_LOG(AMMEDIABOARD, "GC-AM: %08x %08x %08x %08x", mem_read_u32(&memory, address + i),
              mem_read_u32(&memory, address + i + 4), mem_read_u32(&memory, address + i + 8),
              mem_read_u32(&memory, address + i + 12));
  }
}

void FirmwareMap(bool on)
{
  s_firmware_map = on;
}

void InitKeys(u32 key_a, u32 key_b, u32 key_c)
{
  s_gcam_key_a = key_a;
  s_gcam_key_b = key_b;
  s_gcam_key_c = key_c;
}

// The file at *file, closed first, is the one opened
static void OpenOrCreateFile(RFILE** file, const std::string& filename)
{
  rfile_close(*file);
  // Try opening for read/write first, else create new file
  *file = rfile_open(filename.c_str(), common_file_exists(filename.c_str()) ? "rb+" : "wb+");
}

static void TestHwPhase2Callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  const bool is_exec2 = (userdata != 0);
  u32* const response = is_exec2 ? s_exec2_last_response : s_exec1_last_response;

  std::memset(response, 0, sizeof(s_exec1_last_response));
  response[0] = 0x03020000;  // sub_cmd=0x02, cmd_class=0x03
  response[1] = 2;           // testStatus = GOOD
  response[2] = 100;         // checkProgress

  DEBUG_LOG(AMMEDIABOARD,
            "GC-AM: TestHardware phase 2 (%s): sending result response "
            "(testStatus=2, checkProgress=100)",
            is_exec2 ? "Execute2" : "Execute1");
  exi_baseboard_raise_interrupt(&Core::System::GetInstance(), is_exec2 ? 0x10 : 0x04);
}

void Init()
{
  std::memset(s_media_buffer_32, 0, sizeof(s_media_buffer_32));
  std::memset(s_exec1_last_response, 0, sizeof(s_exec1_last_response));
  std::memset(s_exec2_last_response, 0, sizeof(s_exec2_last_response));
  std::memset(s_network_buffer, 0, sizeof(s_network_buffer));
  std::memset(s_network_command_buffer, 0, sizeof(s_network_command_buffer));
  std::memset(s_firmware, 0xFF, sizeof(s_firmware));
  for (SOCKET& socket : s_sockets)
    socket = SOCKET_ERROR;
  std::memset(s_allnet_buffer, 0, sizeof(s_allnet_buffer));
  std::memset(s_allnet_settings, 0, sizeof(s_allnet_settings));

  s_game_modified_ip_address = {};
  s_netconfig_read_pending = false;

  auto& core_timing = Core::System::GetInstance().GetCoreTiming();
  s_et_test_hw_phase2 =
      ct_register_event(&core_timing, "AMMediaboardTestHwPhase2", TestHwPhase2Callback);

  s_board_status = LoadingGameProgram;
  s_load_progress = 80;

  s_firmware_map = false;
  s_test_menu = false;

  s_last_error = SSC_SUCCESS;
  s_next_valid_fd = FIRST_VALID_FD;

  s_gcam_key_a = 0;
  s_gcam_key_b = 0;
  s_gcam_key_c = 0;

  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  const std::string base_path = common_file_user_path(D_TRIUSER_IDX);

  OpenOrCreateFile(&s_netcfg, base_path + "trinetcfg.bin");
  OpenOrCreateFile(&s_netctrl, base_path + "trinetctrl.bin");
  OpenOrCreateFile(&s_extra, base_path + "triextra.bin");
  OpenOrCreateFile(&s_dimm, base_path + "tridimm_" + game_id + ".bin");
  OpenOrCreateFile(&s_backup, base_path + "backup_" + game_id + ".bin");

  if (!s_netcfg)
    PanicAlert("Failed to open/create: %s", (base_path + "trinetcfg.bin").c_str());
  if (!s_netctrl)
    PanicAlert("Failed to open/create: %s", (base_path + "trinetctrl.bin").c_str());
  if (!s_extra)
    PanicAlert("Failed to open/create: %s", (base_path + "triextra.bin").c_str());
  if (!s_dimm)
    PanicAlert("Failed to open/create: %s", (base_path + "tridimm.bin").c_str());
  if (!s_backup)
    PanicAlert("Failed to open/create: %s", (base_path + "backup.bin").c_str());

  // SegaBoot is firmware, but older installations keep it alongside other Triforce data.
  const std::string system_sega_boot_filename =
      std::string(common_file_sys_directory()) + TRI_SYS_DIR DIR_SEP "segaboot.gcm";
  const std::string legacy_sega_boot_filename = base_path + "segaboot.gcm";
  RFILE* sega_boot = rfile_open(system_sega_boot_filename.c_str(), "rb");
  if (!sega_boot)
    sega_boot = rfile_open(legacy_sega_boot_filename.c_str(), "rb");

  if (!sega_boot)
  {
    PanicAlert("Failed to read segaboot.gcm, which is required for test menus. Tried %s and %s",
               system_sega_boot_filename.c_str(), legacy_sega_boot_filename.c_str());
    return;
  }

  const u64 boot_size = rfile_size(sega_boot);
  const u64 length = boot_size < sizeof(s_firmware) ? boot_size : u64(sizeof(s_firmware));
  rfile_read(sega_boot, s_firmware, length);
  rfile_close(sega_boot);

  s_test_menu = true;
}

void InitDIMM(const DiscIO::Volume& volume)
{
  // Load game into RAM, like on the actual Triforce.
  DiscIO::DestroyBlobReader(s_dimm_disc);
  s_dimm_disc = DiscIO::CreateCachedBlobReader(volume.GetBlobReader().CopyReader());
}

/* timeout_ms < 0 waits for ever */
static int PlatformPoll(WSAPOLLFD* pfds, std::size_t count, s64 timeout_ms)
{
  const int timeout = timeout_ms > 0x7fffffff ? 0x7fffffff : static_cast<int>(timeout_ms);
#if defined(_WIN32)
  return WSAPoll(pfds, ULONG(count), INT(timeout));
#else
  /* again where a signal broke it off */
  int result;
  do
    result = poll(pfds, count, timeout);
  while (result < 0 && errno == EINTR);
  return result;
#endif
}

bool ParseIPRedirection(std::string_view str, ParsedIPRedirection* parsed)
{
  // Everything after a space is the description.
  const auto ip_pair_str = str.substr(0, str.find(' '));

  // Exactly one '=' separates the two.
  const size_t separator = ip_pair_str.find('=');
  if (separator == std::string_view::npos ||
      ip_pair_str.find('=', separator + 1) != std::string_view::npos)
  {
    return false;
  }
  const std::string_view parts[2] = {ip_pair_str.substr(0, separator),
                                     ip_pair_str.substr(separator + 1)};

  const bool have_description = ip_pair_str.size() != str.size();

  parsed->original = parts[0];
  parsed->replacement = parts[1];
  parsed->description = have_description ? str.substr(ip_pair_str.size() + 1) : std::string_view{};
  return true;
}

// Caller should check if it matches first!
common_ipv4_port_t IPRedirection::Apply(common_ipv4_port_t subject) const
{
  // This logic could probably be better.
  // Ranges of different sizes will be weird in general.

  const auto replacement_first_ip_u32 = common_ipv4_port_ip_value(&replacement.first);
  const auto ip_count =
      1u + u64(common_ipv4_port_ip_value(&replacement.last)) - replacement_first_ip_u32;
  const auto result_ip =
      u32(replacement_first_ip_u32 +
          ((common_ipv4_port_ip_value(&subject) - common_ipv4_port_ip_value(&original.first)) %
           ip_count));

  const u32 result_ip_be = common_swap32(result_ip);
  std::memcpy(&subject.ip_address, &result_ip_be, sizeof(subject.ip_address));

  const auto replacement_first_port_u16 = common_ipv4_port_value(&replacement.first);
  const auto port_count =
      1u + u32(common_ipv4_port_value(&replacement.last)) - replacement_first_port_u16;

  // If the replacement includes all ports then we don't alter the port.
  // This allows "10.0.0.1:80-88=10.0.0.2" to have the expected behavior.
  if (port_count != 65536u)
  {
    const auto result_port_u16 =
        u16(replacement_first_port_u16 +
            ((common_ipv4_port_value(&subject) - common_ipv4_port_value(&original.first)) %
             port_count));
    subject.port = common_swap16(result_port_u16);
  }

  return subject;
}

common_ipv4_port_t IPRedirection::Reverse(common_ipv4_port_t subject) const
{
  // Low effort implementation..
  return IPRedirection{.original = replacement, .replacement = original}.Apply(subject);
}

std::string IPRedirection::ToString() const
{
  return std::string(common_ipv4_port_range_to_string(&original).str) + "=" +
         common_ipv4_port_range_to_string(&replacement).str;
}

IPRedirections GetIPRedirections()
{
  IPRedirections result;

  char* const ip_redirections_str = config_get_string(&MAIN_TRIFORCE_IP_REDIRECTIONS);
  const std::string_view redirections{ip_redirections_str};
  size_t start = 0;
  while (start <= redirections.size())
  {
    size_t end = redirections.find(',', start);
    if (end == std::string_view::npos)
      end = redirections.size();
    const std::string_view ip_pair_str = redirections.substr(start, end - start);
    start = end + 1;
    ParsedIPRedirection parts;
    if (ParseIPRedirection(ip_pair_str, &parts))
    {
      common_ipv4_port_range_t original, replacement;
      if (common_string_to_ipv4_port_range(parts.original.data(), parts.original.size(),
                                           &original) &&
          common_string_to_ipv4_port_range(parts.replacement.data(), parts.replacement.size(),
                                           &replacement))
      {
        result.emplace_back(original, replacement);
        continue;
      }

      ERROR_LOG(AMMEDIABOARD, "Bad IP redirection string: %.*s",
                static_cast<int>(ip_pair_str.size()), ip_pair_str.data());
    }
  }
  std::free(ip_redirections_str);

  return result;
}

// Each false when no redirection applies
static bool AdjustIPv4PortFromConfig(common_ipv4_port_t subject, common_ipv4_port_t* adjusted)
{
  // TODO: We should parse this elsewhere to avoid repeated string manipulations.
  for (auto&& redirection : GetIPRedirections())
  {
    if (common_ipv4_port_range_is_match(&redirection.original, subject))
    {
      *adjusted = redirection.Apply(subject);
      return true;
    }
  }

  return false;
}

static bool ReverseAdjustIPv4PortFromConfig(common_ipv4_port_t subject,
                                            common_ipv4_port_t* adjusted)
{
  // TODO: We should parse this elsewhere to avoid repeated string manipulations.
  for (auto&& redirection : GetIPRedirections())
  {
    if (common_ipv4_port_range_is_match(&redirection.replacement, subject))
    {
      *adjusted = redirection.Reverse(subject);
      return true;
    }
  }

  return false;
}

// Ports are in host byte order.
static bool BindEphemeralPort(SOCKET host_socket, common_ip_address_t ip_address,
                              u16 first_port_value, u16 last_port_value, u32 attempt_count)
{
  std::mt19937 rng{static_cast<u32>(core_clock_now())};
  std::uniform_int_distribution<u16> port_distribution{first_port_value, last_port_value};

  sockaddr_in addr = {
      .sin_family = AF_INET,
      .sin_addr = std::bit_cast<in_addr>(ip_address),
  };

  while (attempt_count-- != 0)
  {
    const u16 port_value = port_distribution(rng);

    addr.sin_port = htons(port_value);

    const auto bind_result = bind(host_socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    const int bind_err = WSAGetLastError();

    INFO_LOG(AMMEDIABOARD, "BindEphemeralPort: bind (%s:%u) = %d (%s)",
             common_ip_address_to_string(ip_address).str, (unsigned)port_value, bind_result,
             common_net_decode_error(bind_err));

    if (bind_result == 0)
      return true;
  }

  return false;
}

// Connects a non-blocking socket, waiting for it up to the guest's timeout.
static s32 NetDIMMConnectNonBlocking(SOCKET host_socket, GuestSocket guest_socket,
                                     const sockaddr_in& addr)
{
  const int connect_result =
      connect(host_socket, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  const int err = WSAGetLastError();

  INFO_LOG(AMMEDIABOARD_NET, "NetDIMMConnect: connect( %lld(%u), (%u,%s:%u) ):%d (%d)",
           static_cast<long long>(host_socket), u32(guest_socket), (unsigned)addr.sin_family,
           inet_ntoa(addr.sin_addr), (unsigned)common_swap16(addr.sin_port), connect_result, err);

  if (connect_result == 0) [[unlikely]]
  {
    // Immediate success.
    s_last_error = SSC_SUCCESS;
    return 0;
  }

  if (err != WSAEWOULDBLOCK)
  {
    // Immediate failure (e.g. WSAECONNREFUSED)
    WARN_LOG(AMMEDIABOARD, "NetDIMMConnect: connect: %d (%s)", err, common_net_decode_error(err));

    s_last_error = SOCKET_ERROR;
    return SOCKET_ERROR;
  }

  WSAPOLLFD pfds[1]{{.fd = host_socket, .events = POLLOUT}};

  // TODO: Possible race between this socket's SetTimeOuts and others'
  const s64 timeout = s_timeouts[0] / 1000;

  // TODO: Might block if timeout is too big
  const int poll_result = PlatformPoll(pfds, 1, timeout);

  if (poll_result < 0) [[unlikely]]
  {
    // Poll failure.
    ERROR_LOG(AMMEDIABOARD, "NetDIMMConnect: PlatformPoll: %s", common_net_str_error());

    s_last_error = SOCKET_ERROR;
    return SOCKET_ERROR;
  }

  if ((pfds[0].revents & (POLLOUT | POLLERR)) == 0)
  {
    // Timeout.
    s_last_error = SSC_EWOULDBLOCK;
    return SOCKET_ERROR;
  }

  int so_error = 0;
  socklen_t optlen = sizeof(so_error);
  const int getsockopt_result =
      getsockopt(host_socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &optlen);

  if (getsockopt_result != 0) [[unlikely]]
  {
    // getsockopt failure.
    ERROR_LOG(AMMEDIABOARD, "NetDIMMConnect: getsockopt: %s", common_net_str_error());
  }
  else if (so_error == 0)
  {
    INFO_LOG(AMMEDIABOARD_NET, "NetDIMMConnect: connect( %lld(%u) ) succeeded",
             static_cast<long long>(host_socket), u32(guest_socket));
    s_last_error = SSC_SUCCESS;
    return 0;
  }

  ERROR_LOG(AMMEDIABOARD_NET, "NetDIMMConnect: connect( %lld(%u) ) failed with error %d: %s",
            static_cast<long long>(host_socket), u32(guest_socket), so_error,
            common_net_decode_error(so_error));
  s_last_error = SOCKET_ERROR;
  return SOCKET_ERROR;
}

static s32 NetDIMMConnect(GuestSocket guest_socket, const GuestSocketAddress& guest_addr)
{
  INFO_LOG(AMMEDIABOARD, "NetDIMMConnect: %s:%u",
           common_ip_address_to_string(guest_addr.ip_address).str,
           (unsigned)ntohs(guest_addr.port));

  sockaddr_in addr{
      .sin_family = guest_addr.ip_family,
  };

  // Adjust destination IP and port.
  common_ipv4_port_t adjusted_ipv4port;
  if (AdjustIPv4PortFromConfig({guest_addr.ip_address, guest_addr.port}, &adjusted_ipv4port))
  {
    addr.sin_addr = std::bit_cast<in_addr>(adjusted_ipv4port.ip_address);
    addr.sin_port = adjusted_ipv4port.port;

    INFO_LOG(AMMEDIABOARD, "NetDIMMConnect: Redirecting to: %s:%u",
             common_ip_address_to_string(adjusted_ipv4port.ip_address).str,
             (unsigned)ntohs(adjusted_ipv4port.port));
  }
  else
  {
    addr.sin_addr = std::bit_cast<in_addr>(guest_addr.ip_address);
    addr.sin_port = guest_addr.port;
  }

  const auto host_socket = GetHostSocket(guest_socket);

  // See if we have a redirection for the game modified IP.
  // If so, adjust the source IP by binding the socket.
  common_ipv4_port_t adjusted_source_ipv4port;
  if (AdjustIPv4PortFromConfig({s_game_modified_ip_address, 0}, &adjusted_source_ipv4port))
  {
    // FYI: We don't handle the situation if games bind outgoing TCP themselves.
    // But I think that's unlikely.

    const u16 first_port_value = common_ipv4_port_value(&adjusted_source_ipv4port);

    // If port zero is included then we don't care about the port number.
    const bool use_any_port = first_port_value == 0;
    const u32 attempt_count = use_any_port ? 1 : 10;

    // TODO: Handle the range properly. AdjustIPv4PortFromConfig should return a port range.
    // This magic 999 is here just to match our default config..
    const u16 last_port_value = use_any_port ? 0 : first_port_value + 999;

    const auto bind_result = BindEphemeralPort(host_socket, adjusted_source_ipv4port.ip_address,
                                               first_port_value, last_port_value, attempt_count);

    if (!bind_result)
    {
      s_last_error = SOCKET_ERROR;
      return SOCKET_ERROR;
    }
  }

  // The connect waits in non-blocking mode, then the socket goes back to blocking.
  u_long val = 1;
  ioctlsocket(host_socket, FIONBIO, &val);
  const s32 result = NetDIMMConnectNonBlocking(host_socket, guest_socket, addr);
  val = 0;
  ioctlsocket(host_socket, FIONBIO, &val);
  return result;
}

static GuestSocket NetDIMMAccept(GuestSocket guest_socket, u8* guest_addr_ptr,
                                 u8* guest_addrlen_ptr)
{
  // Either both parameters should be provided, or neither.
  if ((guest_addr_ptr != nullptr) != (guest_addrlen_ptr != nullptr))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "NetDIMMAccept: bad parmeters");

    // TODO: Not hardware tested.
    s_last_error = SSC_EFAULT;
    return INVALID_GUEST_SOCKET;
  }

  const auto host_socket = GetHostSocket(guest_socket);
  WSAPOLLFD pfds[1]{{.fd = host_socket, .events = POLLIN}};

  // FYI: Currently using a 0ms timeout to make accept calls always non-blocking.
  constexpr s64 timeout = 0;

  DEBUG_LOG(AMMEDIABOARD, "NetDIMMAccept: %lld(%d)", static_cast<long long>(host_socket),
            int(guest_socket));

  const int poll_result = PlatformPoll(pfds, 1, timeout);

  if (poll_result < 0) [[unlikely]]
  {
    // Poll failure.
    ERROR_LOG(AMMEDIABOARD, "NetDIMMAccept: PlatformPoll: %s", common_net_str_error());

    s_last_error = SOCKET_ERROR;
    return INVALID_GUEST_SOCKET;
  }

  if ((pfds[0].revents & POLLIN) == 0)
  {
    // Timeout.
    DEBUG_LOG(AMMEDIABOARD, "NetDIMMAccept: Timeout.");

    s_last_error = SSC_EWOULDBLOCK;
    return INVALID_GUEST_SOCKET;
  }

  sockaddr_in addr;
  socklen_t addrlen = sizeof(addr);
  const auto client_sock = accept_(host_socket, reinterpret_cast<sockaddr*>(&addr), &addrlen);

  if (client_sock == INVALID_GUEST_SOCKET)
  {
    ERROR_LOG(AMMEDIABOARD, "AMMBCommandAccept: accept( %lld(%d) ) failed: %s",
              static_cast<long long>(host_socket), int(guest_socket), common_net_str_error());
    s_last_error = SOCKET_ERROR;
    return INVALID_GUEST_SOCKET;
  }

  s_last_error = SSC_SUCCESS;

  NOTICE_LOG(AMMEDIABOARD, "AMMBCommandAccept: %s:%u",
             common_ip_address_to_string(std::bit_cast<common_ip_address_t>(addr.sin_addr)).str,
             (unsigned)ntohs(addr.sin_port));

  if (guest_addr_ptr == nullptr)
    return client_sock;

  GuestSocketAddress guest_addr{
      .ip_family = u8(addr.sin_family),
      .port = addr.sin_port,
      .ip_address = std::bit_cast<common_ip_address_t>(addr.sin_addr),
  };

  common_ipv4_port_t adjusted_ipv4port;
  if (ReverseAdjustIPv4PortFromConfig({guest_addr.ip_address, guest_addr.port}, &adjusted_ipv4port))
  {
    guest_addr.ip_address = adjusted_ipv4port.ip_address;
    guest_addr.port = adjusted_ipv4port.port;

    NOTICE_LOG(AMMEDIABOARD, "AMMBCommandAccept: Translating result to: %s:%u",
               common_ip_address_to_string(guest_addr.ip_address).str,
               (unsigned)ntohs(guest_addr.port));
  }

  const u32 guest_addrlen = retro_unaligned32(guest_addrlen_ptr);
  const u32 write_size =
      guest_addrlen < sizeof(guest_addr) ? guest_addrlen : u32(sizeof(guest_addr));

  // Write out the addr.
  std::memcpy(guest_addr_ptr, &guest_addr, write_size);

  // Write out the addrlen.
  *guest_addrlen_ptr = sizeof(guest_addr);

  return client_sock;
}

static common_ipv4_port_t GetAdjustedBindIPv4Port(common_ipv4_port_t socket_addr)
{
  auto considered_ipv4 = socket_addr;

  if (std::bit_cast<u32>(considered_ipv4.ip_address) == INADDR_ANY)
  {
    // Because the game is binding to "0.0.0.0",
    //  use the "game modified" IP for redirection purposes.
    // If no redirection applies, then we still bind "0.0.0.0".
    considered_ipv4.ip_address = s_game_modified_ip_address;
    INFO_LOG(AMMEDIABOARD, "GetAdjustedBindIPv4Port: Considering game modified IP: %s",
             common_ip_address_to_string(s_game_modified_ip_address).str);
  }

  common_ipv4_port_t adjusted_ipv4;
  if (AdjustIPv4PortFromConfig(considered_ipv4, &adjusted_ipv4))
  {
    socket_addr = adjusted_ipv4;
    INFO_LOG(AMMEDIABOARD, "GetAdjustedBindIPv4Port: Redirecting to: %s:%u",
             common_ip_address_to_string(socket_addr.ip_address).str,
             (unsigned)ntohs(socket_addr.port));
  }

  return socket_addr;
}

static u32 NetDIMMBind(GuestSocket guest_socket, const GuestSocketAddress& guest_addr)
{
  const auto host_socket = GetHostSocket(guest_socket);

  NOTICE_LOG(
      AMMEDIABOARD, "NetDIMMBind: %lld(%d) %u, %u, %s:%u", static_cast<long long>(host_socket),
      int(guest_socket), (unsigned)guest_addr.unknown_value, (unsigned)guest_addr.ip_family,
      common_ip_address_to_string(guest_addr.ip_address).str, (unsigned)ntohs(guest_addr.port));

  const auto adjusted_ipv4port = GetAdjustedBindIPv4Port({guest_addr.ip_address, guest_addr.port});

  sockaddr_in addr{
      .sin_family = guest_addr.ip_family,
      .sin_port = adjusted_ipv4port.port,
      .sin_addr = std::bit_cast<in_addr>(adjusted_ipv4port.ip_address),
  };

  const int bind_result = bind(host_socket, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
  const int err = WSAGetLastError();

  INFO_LOG(AMMEDIABOARD_NET, "NetDIMMBind: bind( %lld(%u), (%u,%s:%u) ):%d",
           static_cast<long long>(host_socket), u32(guest_socket), (unsigned)addr.sin_family,
           common_ip_address_to_string(adjusted_ipv4port.ip_address).str,
           (unsigned)common_swap16(adjusted_ipv4port.port), bind_result);

  if (bind_result < 0)
  {
    char text[64];
    snprintf(text, sizeof(text), "Failed to bind socket %s:%u",
             common_ip_address_to_string(adjusted_ipv4port.ip_address).str,
             static_cast<unsigned>(ntohs(adjusted_ipv4port.port)));
    const std::string msg = text;
    ERROR_LOG(AMMEDIABOARD, "NetDIMMBind: %s with error %d: %s", msg.c_str(), err,
              common_net_decode_error(err));
    Core::DisplayMessage("%s", msg.c_str());
  }

  return bind_result;
}

static void AMMBCommandRecv(u32 parameter_offset)
{
  const auto fd = GetHostSocket(GuestSocket(s_media_buffer_32[parameter_offset]));
  const u32 off = s_media_buffer_32[parameter_offset + 1];
  u32 len = s_media_buffer_32[parameter_offset + 2];

  std::size_t data_size;
  u8* const data_ptr = GetMediaboardPointer(off, &data_size);
  if (data_size < len)
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandRecv: Bad data offset or length: off=%08x len=%u", off,
              len);
    len = 0;
  }

  // TODO: Might be blocking depending on the timeout (see SetTimeouts command).
  const int ret = recv(fd, reinterpret_cast<char*>(data_ptr), len, 0);
  const int err = WSAGetLastError();

  if (ret < 0 && err != WSAEWOULDBLOCK)
  {
    ERROR_LOG(AMMEDIABOARD_NET, "GC-AM: recv( %lld, 0x%08x, %u ) failed with error %d: %s",
              static_cast<long long>(fd), off, len, err, common_net_decode_error(err));
  }
  else if (ret == 0)
  {
    INFO_LOG(AMMEDIABOARD_NET, "GC-AM: recv( %lld, 0x%08x, %u ):0 shutdown received",
             static_cast<long long>(fd), off, len);
  }
  else
  {
    DEBUG_LOG(AMMEDIABOARD_NET, "GC-AM: recv( %lld, 0x%08x, %u ):%d %d", static_cast<long long>(fd),
              off, len, ret, err);
  }

  s_media_buffer[1] = s_media_buffer[8];
  s_media_buffer_32[1] = ret;
}

static void AMMBCommandSend(u32 parameter_offset)
{
  const auto guest_socket = GuestSocket(s_media_buffer_32[parameter_offset]);
  const auto fd = GetHostSocket(guest_socket);
  const u32 off = s_media_buffer_32[parameter_offset + 1];
  u32 len = s_media_buffer_32[parameter_offset + 2];

  std::size_t data_size;
  u8* const data_ptr = GetMediaboardPointer(off, &data_size);
  if (data_size < len)
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandSend: Bad data offset or length: off=%08x len=%u", off,
              len);
    len = 0;
  }

  // TODO: Might be blocking depending on the timeout (see SetTimeouts command).
  const int ret = send(fd, reinterpret_cast<char*>(data_ptr), len, COMMON_SEND_FLAGS);
  const int err = WSAGetLastError();

  if (ret < 0 && err != WSAEWOULDBLOCK)
  {
    ERROR_LOG(AMMEDIABOARD_NET, "GC-AM: send( %lld(%u), 0x%08x, %u ) failed with error %d: %s",
              static_cast<long long>(fd), u32(guest_socket), off, len, err,
              common_net_decode_error(err));
  }
  else
  {
    DEBUG_LOG(AMMEDIABOARD_NET, "GC-AM: send( %lld(%u), 0x%08x, %u ): %d %d",
              static_cast<long long>(fd), u32(guest_socket), off, len, ret, err);
  }

  s_media_buffer[1] = s_media_buffer[8];
  s_media_buffer_32[1] = ret;
}

static void AMMBCommandSocket(u32 parameter_offset)
{
  // Protocol is not sent (determined automatically).
  const u32 domain = s_media_buffer_32[parameter_offset];
  const u32 type = s_media_buffer_32[parameter_offset + 1];

  const GuestSocket guest_socket = socket_(int(domain), int(type), 0);

  NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: socket( %u, %u ):%u", domain, type, u32(guest_socket));

  s_media_buffer[1] = 0;
  s_media_buffer_32[1] = u32(guest_socket);
}

static void AMMBCommandClosesocket(u32 parameter_offset)
{
  const auto guest_socket = GuestSocket(s_media_buffer_32[parameter_offset]);
  const auto fd = GetHostSocket(guest_socket);

  const int ret = closesocket(fd);

  NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: closesocket( %lld(%u) ):%d", static_cast<long long>(fd),
             u32(guest_socket), ret);

  if (u32(guest_socket) < SOCKET_FD_MAX)
    s_sockets[u32(guest_socket)] = SOCKET_ERROR;

  s_media_buffer_32[1] = ret;
  s_last_error = SSC_SUCCESS;
}

static void AMMBCommandConnect(u32 parameter_offset)
{
  const auto guest_socket = GuestSocket(s_media_buffer_32[parameter_offset + 0]);
  const u32 addr_offset = s_media_buffer_32[parameter_offset + 1];
  const u32 len = s_media_buffer_32[parameter_offset + 2];

  GuestSocketAddress addr;

  if (len != sizeof(addr))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandConnect: Unexpected length: %u", len);
    return;
  }

  std::size_t addr_size;
  u8* const addr_ptr = GetMediaboardPointer(addr_offset, &addr_size);
  if (addr_size < sizeof(addr))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandConnect: Bad address offset: %08x", addr_offset);
    return;
  }

  memcpy(&addr, addr_ptr, sizeof(addr));

  const int ret = NetDIMMConnect(guest_socket, addr);

  s_media_buffer[1] = s_media_buffer[8];
  s_media_buffer_32[1] = ret;
}

static void AMMBCommandAccept(u32 parameter_offset)
{
  const auto guest_socket = GuestSocket(s_media_buffer_32[parameter_offset]);
  const u32 addr_off = s_media_buffer_32[parameter_offset + 1];
  const u32 addrlen_off = s_media_buffer_32[parameter_offset + 2];

  std::size_t addrlen_size;
  u8* const addrlen_view = GetMediaboardPointer(addrlen_off, &addrlen_size);

  u8* addr_ptr{};
  u8* addrlen_ptr{};

  if (addrlen_size >= sizeof(u32))
  {
    addrlen_ptr = addrlen_view;
    const u32 addrlen = retro_unaligned32(addrlen_ptr);

    std::size_t addr_size;
    u8* const addr_view = GetMediaboardPointer(addr_off, &addr_size);
    if (addr_size >= addrlen)
    {
      addr_ptr = addr_view;
    }
    else
    {
      ERROR_LOG(AMMEDIABOARD_NET,
                "AMMBCommandAccept: Bad address offset or addrlen: off=%08x len=%u", addr_off,
                addrlen);
    }
  }

  const auto accept_result = NetDIMMAccept(guest_socket, addr_ptr, addrlen_ptr);

  s_media_buffer_32[1] = u32(accept_result);
}

static void AMMBCommandBind()
{
  const auto guest_socket = GuestSocket(s_media_buffer_32[2]);
  const u32 addr_offset = s_media_buffer_32[3];
  const u32 len = s_media_buffer_32[4];

  GuestSocketAddress guest_addr;

  if (len != sizeof(guest_addr))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandBind: Unexpected length: %u", len);
    return;
  }

  std::size_t addr_size;
  u8* const addr_ptr = GetMediaboardPointer(addr_offset, &addr_size);
  if (addr_size < sizeof(guest_addr))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandBind: Bad address offset: %08x", addr_offset);
    return;
  }

  memcpy(&guest_addr, addr_ptr, sizeof(guest_addr));

  const auto bind_result = NetDIMMBind(guest_socket, guest_addr);

  s_media_buffer_32[1] = bind_result;
  s_last_error = SSC_SUCCESS;
}

static void FillPollFdsFromGuestFdSet(WSAPOLLFD* pfds, std::size_t pfd_count,
                                      u32 guest_fds_offset, short requested_events)
{
  if (guest_fds_offset == 0)
    return;

  GuestFdSet guest_fds;

  std::size_t guest_fds_size;
  u8* const guest_fds_ptr = GetMediaboardPointer(guest_fds_offset, &guest_fds_size);
  if (guest_fds_size < sizeof(guest_fds))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "Bad FDSET offset: %08x", guest_fds_offset);
    return;
  }

  std::memcpy(&guest_fds, guest_fds_ptr, sizeof(guest_fds));

  for (u32 index = 0; index < pfd_count; ++index)
  {
    WSAPOLLFD& pfd = pfds[index];
    const auto guest_socket = GuestSocket(index);
    if (guest_fds.IsFdSet(guest_socket))
    {
      pfd.fd = GetHostSocket(guest_socket);
      pfd.events |= requested_events;
    }
  }
}

static void WriteGuestFdSetFromPollFds(u32 guest_fds_offset, const WSAPOLLFD* fds,
                                       std::size_t fd_count, short returned_events)
{
  if (guest_fds_offset == 0)
    return;

  GuestFdSet guest_fds;

  std::size_t guest_fds_size;
  u8* const guest_fds_ptr = GetMediaboardPointer(guest_fds_offset, &guest_fds_size);
  if (guest_fds_size < sizeof(guest_fds))
  {
    ERROR_LOG(AMMEDIABOARD_NET, "Bad FDSET offset: %08x", guest_fds_offset);
    return;
  }

  for (std::size_t i = 0; i < fd_count; i++)
  {
    const WSAPOLLFD& fd = fds[i];
    if ((fd.revents & returned_events) == 0)
      continue;

    const auto guest_socket = GetGuestSocket(fd.fd);
    if (guest_socket == INVALID_GUEST_SOCKET)
      continue;

    guest_fds.SetFd(guest_socket);
  }

  std::memcpy(guest_fds_ptr, &guest_fds, sizeof(guest_fds));
}

static void AMMBCommandSelect(u32 parameter_offset)
{
  u32 nfds = int(s_media_buffer_32[parameter_offset]);
  const u32 readfds_offset = s_media_buffer_32[parameter_offset + 1];
  const u32 writefds_offset = s_media_buffer_32[parameter_offset + 2];
  const u32 exceptfds_offset = s_media_buffer_32[parameter_offset + 3];
  const u32 timeout_offset = s_media_buffer_32[parameter_offset + 4];

  // Games sometimes send 256 (the bit size of GuestFdSet).
  if (nfds > SOCKET_FD_MAX)
    nfds = u32(SOCKET_FD_MAX);

  s64 timeout = -1;
  if (timeout_offset != 0)
  {
    std::size_t guest_timeout_size;
    u8* const guest_timeout_ptr = GetMediaboardPointer(timeout_offset, &guest_timeout_size);

    TimeVal guest_timeout;

    if (guest_timeout_size < sizeof(guest_timeout))
    {
      ERROR_LOG(AMMEDIABOARD_NET, "AMMBCommandSelect: Bad timeout offset: %08x", timeout_offset);
    }
    else
    {
      std::memcpy(&guest_timeout, guest_timeout_ptr, sizeof(guest_timeout));

      timeout = static_cast<s64>(guest_timeout.seconds) * 1000 + guest_timeout.microseconds / 1000;
    }
  }

  if (timeout < 0)
  {
    // TODO: We should have a way to break out of any timeout on shutdown.
    // e.g. include a "wakeup" socket in each `poll` call.
    WARN_LOG(AMMEDIABOARD, "AMMBCommandSelect: Infinite timout!");
  }

  DEBUG_LOG(AMMEDIABOARD_NET, "GC-AM: select( %u, 0x%08x 0x%08x 0x%08x 0x%08x ) timeout=%" PRId64,
            nfds, readfds_offset, writefds_offset, exceptfds_offset, timeout_offset, timeout);

  // Fill with the host sockets for each guest socket less-than `nfds` in each GuestFdSet.
  WSAPOLLFD pollfds[SOCKET_FD_MAX];
  for (u32 i = 0; i < nfds; i++)
  {
    pollfds[i] = WSAPOLLFD{};
    pollfds[i].fd = INVALID_SOCKET;
  }

  FillPollFdsFromGuestFdSet(pollfds, nfds, readfds_offset, POLLIN);
  FillPollFdsFromGuestFdSet(pollfds, nfds, writefds_offset, POLLOUT);
  FillPollFdsFromGuestFdSet(pollfds, nfds, exceptfds_offset, POLLPRI);

  // Erase "INVALID" entries and also entries that weren't in any GuestFdSet.
  std::size_t pollfd_count = 0;
  for (u32 i = 0; i < nfds; i++)
  {
    if (pollfds[i].fd != INVALID_SOCKET)
      pollfds[pollfd_count++] = pollfds[i];
  }

  // TODO: There may be some edge cases where
  // poll's (POLLIN,POLLOUT,POLLPRI) don't map 1:1 with select's (readfds,writefds,exceptfds).

  DEBUG_LOG(AMMEDIABOARD, "AMMBCommandSelect: Polling with socket count: %" PRIu64,
            (u64)pollfd_count);

  const int ret = PlatformPoll(pollfds, pollfd_count, timeout);

  if (ret >= 0)
  {
    WriteGuestFdSetFromPollFds(readfds_offset, pollfds, pollfd_count, POLLIN);
    WriteGuestFdSetFromPollFds(writefds_offset, pollfds, pollfd_count, POLLOUT);
    WriteGuestFdSetFromPollFds(exceptfds_offset, pollfds, pollfd_count, POLLPRI);
    DEBUG_LOG(AMMEDIABOARD_NET, "GC-AM: select result: %d", ret);
  }
  else
  {
    ERROR_LOG(AMMEDIABOARD_NET, "GC-AM: select failed: %d (%s)", ret, common_net_str_error());
  }

  s_media_buffer[1] = 0;
  s_media_buffer_32[1] = ret;
}

static void AMMBCommandSetSockOpt(u32 parameter_offset)
{
  const auto fd = GetHostSocket(GuestSocket(s_media_buffer_32[parameter_offset]));
  const int level = static_cast<int>(s_media_buffer_32[parameter_offset + 1]);
  const int optname = static_cast<int>(s_media_buffer_32[parameter_offset + 2]);
  const u32 optval_offset = s_media_buffer_32[parameter_offset + 3];
  const u32 optlen = s_media_buffer_32[parameter_offset + 4];

  std::size_t optval_size;
  u8* const optval_ptr = GetMediaboardPointer(optval_offset, &optval_size);
  if (optval_size < optlen)
  {
    ERROR_LOG(AMMEDIABOARD_NET,
              "AMMBCommandSetSockOpt: Bad optval offset or length: off=%08x len=%u", optval_offset,
              optlen);
    return;
  }

  const char* optval = reinterpret_cast<char*>(optval_ptr);

  // TODO: Ensure parameters are compatible with host's setsockopt
  const int ret = setsockopt(fd, level, optname, optval, optlen);
  const int err = WSAGetLastError();

  NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: setsockopt( %d, %04x, %d, %p, %u ):%d (%d)",
             static_cast<int>(fd), static_cast<unsigned>(level), optname,
             static_cast<const void*>(optval), optlen, ret, err);

  s_media_buffer[1] = s_media_buffer[8];
  s_media_buffer_32[1] = ret;
}

static void AMMBCommandModifyMyIPaddr(u32 parameter_offset)
{
  const u32 ip_address_offset = s_media_buffer_32[parameter_offset];
  const auto ip_address_str = GetSafeString(ip_address_offset, MAX_IPV4_STRING_LENGTH);

  NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: modifyMyIPaddr(%.*s)",
             static_cast<int>(ip_address_str.size()), ip_address_str.data());

  common_ipv4_port_range_t parse_result;
  if (common_string_to_ipv4_port_range(ip_address_str.data(), ip_address_str.size(), &parse_result))
    s_game_modified_ip_address = parse_result.first.ip_address;
}

static void FileWriteData(memory_manager_t& memory, RFILE* file, u32 seek_pos, u32 address,
                          std::size_t length)
{
  size_t span_size;
  u8* const span_data = mem_get_pointer_and_size(&memory, address, &span_size);
  if (length <= span_size)
  {
    rfile_seek(file, seek_pos, RETRO_VFS_SEEK_POSITION_START);
    rfile_write(file, span_data, length);
    rfile_flush(file);
  }
  else
  {
    ERROR_LOG(AMMEDIABOARD,
              "GC-AM: Write overflow: address=0x%08x, length=%" PRIu64 ", span=%" PRIu64, address,
              (u64)length, (u64)span_size);
  }
}

static void FileReadData(memory_manager_t& memory, RFILE* file, u32 seek_pos, u32 address,
                         std::size_t length)
{
  size_t span_size;
  u8* const span_data = mem_get_pointer_and_size(&memory, address, &span_size);
  if (length <= span_size)
  {
    rfile_seek(file, seek_pos, RETRO_VFS_SEEK_POSITION_START);
    rfile_read(file, span_data, length);
  }
  else
  {
    ERROR_LOG(AMMEDIABOARD,
              "GC-AM: Read overflow: address=0x%08x, length=%" PRIu64 ", span=%" PRIu64, address,
              (u64)length, (u64)span_size);
  }
}

u32 ExecuteCommand(u32* dicmd_buf, u32* diimm_buf, u32 address, u32 length)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();

  dicmd_buf[0] ^= s_gcam_key_a;
  dicmd_buf[1] ^= s_gcam_key_b;
  dicmd_buf[2] ^= s_gcam_key_c;

  const u32 seed = dicmd_buf[0] >> 16;

  s_gcam_key_a *= seed;
  s_gcam_key_b *= seed;
  s_gcam_key_c *= seed;

  // Key setup for Triforce IPL:
  // These RAM offsets always hold the key for the next command. Since two dummy commands are sent
  // before any real ones, you can just use the key from RAM without missing a real command.

  if (s_gcam_key_a == 0)
  {
    if (mem_read_u32(&memory, 0))
    {
      HLE::Patch(system, 0x813048B8, "OSReport");
      HLE::Patch(system, 0x8130095C, "OSReport");  // Apploader

      InitKeys(mem_read_u32(&memory, 0), mem_read_u32(&memory, 4), mem_read_u32(&memory, 8));
    }
  }

  const u32 command = dicmd_buf[0] << 24;
  const u32 offset = dicmd_buf[1] << 2;

  DEBUG_LOG(AMMEDIABOARD, "GC-AM: %08x %08x DMA=addr:%08x,len:%08x Keys: %08x %08x %08x", command,
            offset, address, length, s_gcam_key_a, s_gcam_key_b, s_gcam_key_c);

  // Test mode
  if (offset == 0x0002440)
  {
    // Set by OSResetSystem
    if (mem_read_u32(&memory, 0x811FFF00) == 1)
    {
      // Don't map firmware while in SegaBoot
      if (mem_read_u32(&memory, 0x8006BF70) != 0x0A536567)
      {
        s_firmware_map = true;
      }
    }
  }

  switch (AMMBDICommand(command >> 24))
  {
  case AMMBDICommand::Inquiry:
    if (s_firmware_map)
    {
      s_firmware_map = false;
    }

    // Returned value is used to set the protocol version.
    switch (GetGameType())
    {
    default:
      *diimm_buf = Version1;
      return 0;
    case VirtuaStriker4_2006:
    case KeyOfAvalon:
    case MarioKartGP:
    case MarioKartGP2:
    case FirmwareUpdate:
      *diimm_buf = Version2;
      return 0;
    }
    break;
  case AMMBDICommand::Read:
    if ((offset & 0x8FFF0000) == 0x80000000)
    {
      switch (offset)
      {
      case MediaBoardStatus1:
        mem_write_u16(&memory, 1, address);
        break;
      case MediaBoardStatus2:
        mem_memset(&memory, address, 0, length);
        break;
      case MediaBoardStatus3:
        mem_memset(&memory, address, 0xFF, length);
        // DIMM size (512MB)
        mem_write_u32_swap(&memory, 0x20000000, address);
        // GCAM signature
        mem_write_u32(&memory, 0x4743414D, address + 4);
        break;
      case 0x80000100:
        mem_write_u32_swap(&memory, 0x001F1F1F, address);
        break;
      case FirmwareStatus1:
        mem_write_u32_swap(&memory, 0x01FA, address);
        break;
      case FirmwareStatus2:
        mem_write_u32_swap(&memory, 1, address);
        break;
      case 0x80000160:
        mem_write_u32(&memory, 0x00001E00, address);
        break;
      case 0x80000180:
        mem_write_u32(&memory, 0, address);
        break;
      case 0x800001A0:
        mem_write_u32(&memory, 0xFFFFFFFF, address);
        break;
      default:
        PrintMBBuffer(address, length);
        ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Read: offset=%08x length=%08x",
                  static_cast<unsigned>(offset), static_cast<unsigned>(length));
        PanicAlert("Unhandled Media Board Read: offset=%08x length=%08x",
                   static_cast<unsigned>(offset), static_cast<unsigned>(length));
        break;
      }
      return 0;
    }

    // Network configuration
    if (offset == 0x00000000 && length == 0x80)
    {
      FileReadData(memory, s_netcfg, 0, address, length);
      return 0;
    }

    // Media crc check on/off
    if (offset == DIMMExtraSettings && length == 0x20)
    {
      FileReadData(memory, s_extra, 0, address, length);
      return 0;
    }

    // DIMM memory (8MB)
    if (offset >= DIMMMemory && offset < 0x1F800000)
    {
      FileReadData(memory, s_dimm, offset - DIMMMemory, address, length);
      return 0;
    }

    // DIMM memory (8MB)
    if (offset >= DIMMMemory2 && offset < 0xFF800000)
    {
      FileReadData(memory, s_dimm, offset - DIMMMemory2, address, length);
      return 0;
    }

    if (offset == NetworkControl && length == 0x20)
    {
      FileReadData(memory, s_netctrl, 0, address, length);
      return 0;
    }

    if (offset >= AllNetBuffer && offset < 0x89011000)
    {
      INFO_LOG(AMMEDIABOARD, "GC-AM: Read All.Net Buffer (%08x,%u)", offset, length);
      // Fake reply
      SafeCopyToEmu(memory, address, reinterpret_cast<const u8*>(s_allnet_reply),
                    sizeof(s_allnet_reply), offset - AllNetBuffer, sizeof(s_allnet_reply));
      return 0;
    }

    // Intercept 128-byte read after GetNetworkConfig: serve network config from trinetcfg.bin
    if (s_netconfig_read_pending && length == 0x80)
    {
      std::size_t mediaboard_size;
      if (GetMediaboardPointer(offset, &mediaboard_size))
      {
        s_netconfig_read_pending = false;

        u8 config[0x80] = {};
        if (s_netcfg)
        {
          rfile_seek(s_netcfg, 0, RETRO_VFS_SEEK_POSITION_START);
          rfile_read(s_netcfg, config, sizeof(config));
        }

        // config[0] is used as a menu table index. Entry 0 is NULL,
        // which causes a NULL dereference. Default to 2 (valid entry).
        if (config[0] == 0)
          config[0] = 2;

        DEBUG_LOG(AMMEDIABOARD, "GC-AM: NetConfig Read (intercepted) offset=%08x config[0]=%u",
                  offset, (unsigned)config[0]);
        mem_copy_to_emu(&memory, address, config, sizeof(config));
        return 0;
      }
    }

    // Return saved response for each Execute path (they share s_media_buffer).
    if (offset == DIMMCommandVersion2 && length == 0x20)
    {
      DEBUG_LOG(AMMEDIABOARD, "GC-AM: Read Execute1 response (saved)");
      mem_copy_to_emu(&memory, address, reinterpret_cast<const u8*>(s_exec1_last_response),
                      sizeof(s_exec1_last_response));
      return 0;
    }
    if (offset == DIMMCommandVersion2_2 && length == 0x20)
    {
      DEBUG_LOG(AMMEDIABOARD, "GC-AM: Read Execute2 response (saved)");
      mem_copy_to_emu(&memory, address, reinterpret_cast<const u8*>(s_exec2_last_response),
                      sizeof(s_exec2_last_response));
      return 0;
    }

    std::size_t mediaboard_size;
    if (u8* const mediaboard_ptr = GetMediaboardPointer(offset, &mediaboard_size))
    {
      DEBUG_LOG(AMMEDIABOARD, "GC-AM: Read MediaBoard (%08x,%08x)", offset, length);
      SafeCopyToEmu(memory, address, mediaboard_ptr, mediaboard_size, 0, length);
      PrintMBBuffer(address, length);
      return 0;
    }

    if (offset == DIMMCommandExecute2)
    {
      const AMMBCommand ammb_command = AMMBCommand(retro_unaligned16(s_media_buffer + 0x202));

      DEBUG_LOG(AMMEDIABOARD, "GC-AM: Execute command: (2)%04X",
                (unsigned)(static_cast<u16>(ammb_command)));

      memcpy(s_media_buffer, s_media_buffer + 0x200, 0x20);
      memset(s_media_buffer + 0x200, 0, 0x20);
      s_media_buffer[0x204] = 1;

      switch (ammb_command)
      {
      case AMMBCommand::Unknown_001:
        s_media_buffer_32[1] = 1;
        break;
      case AMMBCommand::GetNetworkFirmVersion:
        s_media_buffer_32[1] = 0x1305;  // Version: 13.05
        s_media_buffer[6] = 1;          // Type: VxWorks
        break;
      case AMMBCommand::GetSystemFlags:
        s_media_buffer[4] = 1;
        s_media_buffer[6] = NANDMaskBoardNAND;
        s_media_buffer[7] = 1;
        break;
      // Empty reply
      case AMMBCommand::Unknown_103:
        break;
      case AMMBCommand::GetNetworkConfig:
        s_media_buffer[4] = 1;
        // The game will do a 128-byte DMA Read for the network config.
        // We intercept that read and provide data from trinetcfg.bin.
        s_netconfig_read_pending = true;
        break;
      case AMMBCommand::NetworkReInit:
        break;
      case AMMBCommand::TestHardware:
      {
        // Execute2 layout: buf[1] = test type, buf[2] = string pointer
        // (differs from Execute1 where they're at indices 11 and 12)
        const u32 test_type = s_media_buffer_32[1];
        const u32 string_ptr = s_media_buffer_32[2];

        DEBUG_LOG(AMMEDIABOARD, "GC-AM: TestHardware (Execute2): type=%08x str_ptr=%08x", test_type,
                  string_ptr);

        if (string_ptr != 0)
        {
          mem_write_u32_swap(&memory, TEST_OK_WORD0, string_ptr);
          mem_write_u32_swap(&memory, TEST_OK_WORD1, string_ptr + 4);
        }

        // Phase 1: Echo test_type back. The 0x80 flag is set below in the generic path.
        s_media_buffer_32[1] = test_type;

        // Schedule phase 2 result after a short delay.
        {
          auto& core_timing = system.GetCoreTiming();
          ct_remove_event(&core_timing, s_et_test_hw_phase2);
          // ~100us
          const s64 phase2_delay = st_ticks_per_second(&system.GetSystemTimers()) / 10000;
          ct_schedule_event(&core_timing, phase2_delay, s_et_test_hw_phase2, 1,
                            CT_FROM_CPU);  // 1 = Execute2
        }

        break;
      }
      case AMMBCommand::Accept:
        AMMBCommandAccept(2);
        break;
      case AMMBCommand::Bind:
        AMMBCommandBind();
        break;
      case AMMBCommand::Closesocket:
        AMMBCommandClosesocket(2);
        break;
      case AMMBCommand::Connect:
        AMMBCommandConnect(2);
        break;
      case AMMBCommand::InetAddr:
      {
        const char* ip_address = reinterpret_cast<char*>(s_network_command_buffer);

        // IP address shouldn't be longer than 15
        // TODO: Shouldn't this look at 16 characters for lack of null-termination?
        if (strnlen(ip_address, MAX_IPV4_STRING_LENGTH) > MAX_IPV4_STRING_LENGTH)
        {
          ERROR_LOG(AMMEDIABOARD_NET, "GC-AM: Invalid size for address: InetAddr():%" PRIu64,
                    (u64)strlen(ip_address));
          break;
        }

        const u32 ip = inet_addr(ip_address);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: InetAddr( %s )", ip_address);

        s_media_buffer[1] = s_media_buffer[8];
        s_media_buffer_32[1] = ip;
        break;
      }
      case AMMBCommand::Listen:
      {
        const auto fd = GetHostSocket(GuestSocket(s_media_buffer_32[2]));
        const u32 backlog = s_media_buffer_32[3];

        const int ret = listen(fd, backlog);

        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: listen( %lld, %u ):%d", static_cast<long long>(fd),
                   backlog, ret);

        s_media_buffer[1] = s_media_buffer[8];
        s_media_buffer_32[1] = ret;
        break;
      }
      case AMMBCommand::Recv:
        AMMBCommandRecv(2);
        break;
      case AMMBCommand::Send:
        AMMBCommandSend(2);
        break;
      case AMMBCommand::Socket:
        AMMBCommandSocket(2);
        break;
      case AMMBCommand::Select:
        AMMBCommandSelect(2);
        break;
      case AMMBCommand::SetSockOpt:
        AMMBCommandSetSockOpt(2);
        break;
      case AMMBCommand::SetTimeOuts:
      {
        const auto guest_socket = GuestSocket(s_media_buffer_32[2]);
        const auto host_socket = GetHostSocket(guest_socket);
        const u32 timeout_a = s_media_buffer_32[3];
        const u32 timeout_b = s_media_buffer_32[4];
        const u32 timeout_c = s_media_buffer_32[5];

        s_timeouts[0] = timeout_a;
        s_timeouts[1] = timeout_b;
        s_timeouts[2] = timeout_c;

        int ret = SOCKET_ERROR;

        if (host_socket != INVALID_SOCKET)
        {
          ret = setsockopt(host_socket, SOL_SOCKET, SO_SNDTIMEO,
                           reinterpret_cast<const char*>(&timeout_b), sizeof(int));
          if (ret < 0)
          {
            ret = WSAGetLastError();
          }
          else
          {
            ret = setsockopt(host_socket, SOL_SOCKET, SO_RCVTIMEO,
                             reinterpret_cast<const char*>(&timeout_c), sizeof(int));
            if (ret < 0)
              ret = WSAGetLastError();
          }

          INFO_LOG(AMMEDIABOARD_NET, "GC-AM: SetTimeOuts( %lld(%d), %u, %u, %u ):%d",
                   static_cast<long long>(host_socket), int(guest_socket), timeout_a, timeout_b,
                   timeout_c, ret);
        }
        else
        {
          ERROR_LOG(AMMEDIABOARD_NET,
                    "GC-AM: Invalid Socket: SetTimeOuts( %lld(%d), %u, %u, %u ):%d",
                    static_cast<long long>(host_socket), int(guest_socket), timeout_a, timeout_b,
                    timeout_c, ret);
        }

        s_media_buffer[1] = s_media_buffer[8];
        s_media_buffer_32[1] = ret;
        break;
      }
      case AMMBCommand::GetParambyDHCPExec:
      {
        const u32 value = s_media_buffer_32[2];

        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: GetParambyDHCPExec(%u)", value);

        s_media_buffer[1] = 0;
        s_media_buffer_32[1] = 0;
        break;
      }
      case AMMBCommand::ModifyMyIPaddr:
        AMMBCommandModifyMyIPaddr(2);
        break;
      case AMMBCommand::GetLastError:
      {
        const auto guest_socket = GuestSocket(s_media_buffer_32[2]);
        const auto host_socket = GetHostSocket(guest_socket);

        if (s_last_error == SSC_EWOULDBLOCK)
        {
          // Prevent spamming
          DEBUG_LOG(AMMEDIABOARD_NET, "GC-AM: GetLastError( %lld(%d) ):EWOULDBLOCK",
                    static_cast<long long>(host_socket), int(guest_socket));
        }
        else
        {
          NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: GetLastError( %lld(%d) ):%d",
                     static_cast<long long>(host_socket), int(guest_socket), int(s_last_error));
        }

        // Good enough, assuming it's called for the same socket right after an error.
        // TODO: Implement something similar per socket.
        s_media_buffer[1] = s_media_buffer[8];
        s_media_buffer_32[1] = s_last_error;
      }
      break;
      case AMMBCommand::InitLink:
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: InitLink");
        break;
      case AMMBCommand::AllNetInit:
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: AllNetInit");
        break;
      default:
        // Commands with 0x80 in the high byte are cleanup acknowledgments.
        if (static_cast<u16>(ammb_command) & 0x8000)
        {
          DEBUG_LOG(AMMEDIABOARD, "GC-AM: Cleanup command %04x (Execute2)",
                    (unsigned)(static_cast<u16>(ammb_command)));
        }
        else
        {
          ERROR_LOG(AMMEDIABOARD, "GC-AM: Command:%04x",
                    (unsigned)(static_cast<u16>(ammb_command)));
          ERROR_LOG(AMMEDIABOARD, "GC-AM: Command Unhandled!");
        }
        break;
      }

      s_media_buffer[3] |= 0x80;  // Command complete flag

      // Save Execute2 response before it gets clobbered by subsequent operations
      memcpy(s_exec2_last_response, s_media_buffer_32, sizeof(s_exec2_last_response));

      mem_memset(&memory, address, 0, length);

      exi_baseboard_raise_interrupt(&Core::System::GetInstance(), 0x10);
      return 0;
    }

    // Max GC disc offset
    if (offset >= 0x57058000)
    {
      ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Read: offset=%08x length=%08x",
                static_cast<unsigned>(offset), static_cast<unsigned>(length));
      PanicAlert("Unhandled Media Board Read: offset=%08x length=%08x",
                 static_cast<unsigned>(offset), static_cast<unsigned>(length));
      return 0;
    }

    if (s_firmware_map)
    {
      if (!SafeCopyToEmu(memory, address, s_firmware, sizeof(s_firmware), offset, length))
      {
        ERROR_LOG(AMMEDIABOARD, "GC-AM: Invalid firmware buffer range: offset=%u, length=%u",
                  offset, length);
      }
      return 0;
    }

    {
      size_t span_size;
      u8* const span_data = mem_get_pointer_and_size(&memory, address, &span_size);
      if (span_size < length)
      {
        ERROR_LOG(AMMEDIABOARD, "GC-AM: Invalid DIMM Disc read from: offset=%u, length=%u", offset,
                  length);
      }
      else if (s_dimm_disc->Read(offset, length, span_data))
      {
        return 0;
      }
    }

    return 1;
    break;
  case AMMBDICommand::Write:

    // These two magic writes allow a new firmware to be programmed
    if (offset == FirmwareMagicWrite1 && length == 0x20)
    {
      s_firmware_map = true;
      return 0;
    }

    if (offset == FirmwareMagicWrite2 && length == 0x20)
    {
      s_firmware_map = true;
      return 0;
    }

    if (s_firmware_map)
    {
      // Firmware memory (2MB)
      if (offset >= 0x00400000 && offset <= 0x600000)
      {
        const u32 fw_offset = offset - 0x00400000;
        if (!SafeCopyFromEmu(memory, s_firmware, address, sizeof(s_firmware), fw_offset, length))
        {
          ERROR_LOG(AMMEDIABOARD, "GC-AM: Invalid firmware write: offset=%u, length=%u", fw_offset,
                    length);
        }
        return 0;
      }
    }

    // Network configuration
    if (offset == 0x00000000 && length == 0x80)
    {
      FileWriteData(memory, s_netcfg, 0, address, length);
      return 0;
    }

    // media crc check on/off
    if (offset == DIMMExtraSettings && length == 0x20)
    {
      FileWriteData(memory, s_extra, 0, address, length);
      return 0;
    }

    // Backup memory (8MB)
    if (offset >= BackupMemory && offset < 0x00800000)
    {
      FileWriteData(memory, s_backup, 0, address, length);
      return 0;
    }

    // DIMM memory (8MB)
    if (offset >= DIMMMemory && offset < 0x1F800000)
    {
      FileWriteData(memory, s_dimm, offset - DIMMMemory, address, length);
      return 0;
    }

    // Firmware Write
    if (offset >= FirmwareAddress && offset < 0x84818000)
    {
      INFO_LOG(AMMEDIABOARD, "GC-AM: Write Firmware (%08x)", offset);
      PrintMBBuffer(address, length);
      return 0;
    }

    // DIMM memory (8MB)
    if (offset >= DIMMMemory2 && offset < 0xFF800000)
    {
      FileWriteData(memory, s_dimm, offset - DIMMMemory2, address, length);
      return 0;
    }

    if (offset == NetworkControl && length == 0x20)
    {
      FileWriteData(memory, s_netctrl, 0, address, length);
      return 0;
    }

    if (offset == DIMMCommandExecute1 && length == 0x20)
    {
      if (mem_read_u8(&memory, address) == 1)
      {
        const AMMBCommand ammb_command = AMMBCommand(retro_unaligned16(s_media_buffer + 0x22));

        DEBUG_LOG(AMMEDIABOARD, "GC-AM: Execute command: (1):%04X",
                  (unsigned)(static_cast<u16>(ammb_command)));

        memset(s_media_buffer, 0, 0x20);

        // Counter/Command
        s_media_buffer_32[0] = s_media_buffer_32[8] | 0x80000000;  // Set command okay flag

        // Handle command
        switch (ammb_command)
        {
        case AMMBCommand::Unknown_000:
          s_media_buffer_32[1] = 1;
          break;
        case AMMBCommand::GetDIMMSize:
          s_media_buffer_32[1] = 0x20000000;
          break;
        case AMMBCommand::GetMediaBoardStatus:
          s_media_buffer_32[1] = LoadedGameProgram;
          s_media_buffer_32[2] = 100;
          break;
          // SegaBoot version: 3.09
        case AMMBCommand::GetSegaBootVersion:
          // Version
          s_media_buffer[4] = 0x03;
          s_media_buffer[5] = 0x09;
          // Unknown
          s_media_buffer[6] = 1;
          s_media_buffer_32[2] = 1;
          s_media_buffer_32[4] = 0xFF;
          break;
        case AMMBCommand::GetSystemFlags:
          s_media_buffer[4] = 1;
          s_media_buffer[5] = GDROM;
          // Enable development mode (Sega Boot)
          // This also allows region free booting
          s_media_buffer[6] = 1;
          s_media_buffer[8] = 0;  // Access Count
          break;
        case AMMBCommand::GetMediaBoardSerial:
          memcpy(s_media_buffer + 4, "A89E-27A50364511", 16);
          break;
        case AMMBCommand::GetNetworkConfig:
          s_media_buffer[4] = 1;
          break;
        case AMMBCommand::TestHardware:
        {
          // Execute1 command buffer layout (result slot at +0x20):
          //   [8] = command word, [9] = test_type, [10] = string_ptr
          const u32 test_type = s_media_buffer_32[9];
          const u32 string_ptr = s_media_buffer_32[10];

          DEBUG_LOG(AMMEDIABOARD, "GC-AM: TestHardware (Execute1 inner): type=%08x str_ptr=%08x",
                    test_type, string_ptr);

          if (string_ptr != 0)
          {
            mem_write_u32_swap(&memory, TEST_OK_WORD0, string_ptr);
            mem_write_u32_swap(&memory, TEST_OK_WORD1, string_ptr + 4);
          }

          // Phase 1: Echo test_type back. The 0x80 flag is set below.
          s_media_buffer_32[1] = test_type;

          // Schedule phase 2 via CoreTiming.
          {
            auto& core_timing = system.GetCoreTiming();
            ct_remove_event(&core_timing, s_et_test_hw_phase2);
            const s64 phase2_delay =
                st_ticks_per_second(&system.GetSystemTimers()) / 10000;         // ~100us
            ct_schedule_event(&core_timing, phase2_delay, s_et_test_hw_phase2, 0,
                              CT_FROM_CPU);  // 0 = Execute1
          }
          break;
        }
        default:
          // Commands with 0x80 in the high byte are cleanup acknowledgments.
          if (static_cast<u16>(ammb_command) & 0x8000)
          {
            DEBUG_LOG(AMMEDIABOARD, "GC-AM: Cleanup command %04x (Execute1)",
                      (unsigned)(static_cast<u16>(ammb_command)));
          }
          else
          {
            ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Command:%04x",
                      (unsigned)(static_cast<u16>(ammb_command)));
            PanicAlert("Unhandled Media Board Command:%04x",
                       (unsigned)(static_cast<u16>(ammb_command)));
          }
          break;
        }

        memset(s_media_buffer + 0x20, 0, 0x20);

        // Save Execute1 response before it gets clobbered by Execute2 operations
        memcpy(s_exec1_last_response, s_media_buffer_32, sizeof(s_exec1_last_response));

        exi_baseboard_raise_interrupt(&Core::System::GetInstance(), 0x04);
        return 0;
      }
    }

    std::size_t write_size;
    if (u8* const write_ptr = GetMediaboardPointer(offset, &write_size))
    {
      // Persist network config to trinetcfg.bin for SET IP ADDRESS.
      // The DMA Write (0x80 bytes) arrives before the corresponding command (0x0204),
      // so we detect it here by size and non-zero status byte.
      if (length == 0x80 && mem_read_u8(&memory, address) != 0 && s_netcfg)
      {
        DEBUG_LOG(AMMEDIABOARD, "GC-AM: NetConfig persist to trinetcfg.bin (status=%u)",
                  (unsigned)mem_read_u8(&memory, address));
        FileWriteData(memory, s_netcfg, 0, address, length);
      }

      DEBUG_LOG(AMMEDIABOARD, "GC-AM: Write MediaBoard (%08x,%08x)", offset, length);
      SafeCopyFromEmu(memory, write_ptr, address, write_size, 0, length);
      PrintMBBuffer(address, length);
      return 0;
    }

    // Max GC disc offset
    if (offset >= 0x57058000)
    {
      PrintMBBuffer(address, length);
      ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Write: offset=%08x length=%08x",
                static_cast<unsigned>(offset), static_cast<unsigned>(length));
      PanicAlert("Unhandled Media Board Write: offset=%08x length=%08x",
                 static_cast<unsigned>(offset), static_cast<unsigned>(length));
    }
    break;
  case AMMBDICommand::Execute:
  {
    const auto ammb_command = static_cast<AMMBCommand>(s_media_buffer_32[8] >> 16);
    if (ammb_command == AMMBCommand::Unknown_000)
      break;

    if (offset == 0 && length == 0)
    {
      memset(s_media_buffer, 0, 0x20);

      // Counter/Command
      s_media_buffer_32[0] = s_media_buffer_32[8] | 0x80000000;  // Set command okay flag

      switch (ammb_command)
      {
      case AMMBCommand::Unknown_000:
        s_media_buffer_32[1] = 1;
        break;
      case AMMBCommand::GetDIMMSize:
        s_media_buffer_32[1] = 0x20000000;
        break;
      case AMMBCommand::GetMediaBoardStatus:
      {
        s_media_buffer_32[1] = s_board_status;
        s_media_buffer_32[2] = s_load_progress;
        if (s_load_progress < 100)
        {
          s_load_progress++;
        }
        else
        {
          s_board_status = LoadedGameProgram;
        }
      }
      break;
      // SegaBoot version: 3.11
      case AMMBCommand::GetSegaBootVersion:
        // Version
        s_media_buffer[4] = 0x03;
        s_media_buffer[5] = 0x11;
        // Unknown
        s_media_buffer[6] = 1;
        s_media_buffer_32[2] = 1;
        s_media_buffer_32[4] = 0xFF;
        break;
      case AMMBCommand::GetSystemFlags:
        s_media_buffer[4] = 1;
        s_media_buffer[5] = GDROM;
        // Enable development mode (Sega Boot)
        // This also allows region free booting
        s_media_buffer[6] = 1;
        s_media_buffer[8] = 0;  // Access Count
        break;
      case AMMBCommand::GetMediaBoardSerial:
        memcpy(s_media_buffer + 4, "A89E-27A50364511", 16);
        break;
      case AMMBCommand::GetNetworkConfig:
        s_media_buffer[4] = 1;
        break;
      case AMMBCommand::NetworkReInit:
        break;
      case AMMBCommand::TestHardware:
        // Test type

        // 0x01: Media board
        // 0x04: Network

        DEBUG_LOG(AMMEDIABOARD, "GC-AM: TestHardware: (%08x)", s_media_buffer_32[11]);
        // Pointer to a memory address that is directly displayed on screen as a string
        DEBUG_LOG(AMMEDIABOARD, "GC-AM:               (%08x)", s_media_buffer_32[12]);

        // On real systems it shows the status about the DIMM/GD-ROM here
        mem_write_u32_swap(&memory, TEST_OK_WORD0, s_media_buffer_32[12]);
        mem_write_u32_swap(&memory, TEST_OK_WORD1, s_media_buffer_32[12] + 4);

        s_media_buffer_32[1] = s_media_buffer_32[9];
        break;
      case AMMBCommand::Closesocket:
        AMMBCommandClosesocket(10);
        break;
      case AMMBCommand::Connect:
        AMMBCommandConnect(10);
        break;
      case AMMBCommand::Recv:
        AMMBCommandRecv(10);
        break;
      case AMMBCommand::Send:
        AMMBCommandSend(10);
        break;
      case AMMBCommand::Socket:
        AMMBCommandSocket(10);
        break;
      case AMMBCommand::Select:
        AMMBCommandSelect(10);
        break;
      case AMMBCommand::SetSockOpt:
        AMMBCommandSetSockOpt(10);
        break;
      case AMMBCommand::ModifyMyIPaddr:
        AMMBCommandModifyMyIPaddr(10);
        break;
      // Empty reply
      case AMMBCommand::InitLink:
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: InitLink");
        break;
      case AMMBCommand::Unknown_605:
        NOTICE_LOG(AMMEDIABOARD, "GC-AM: 0x605");
        break;
      case AMMBCommand::SetupLink:
      {
        const auto addra = std::bit_cast<common_ip_address_t>(s_media_buffer_32[12]);
        const auto addrb = std::bit_cast<common_ip_address_t>(s_media_buffer_32[13]);

        const u16 size = s_media_buffer[0x24] | s_media_buffer[0x25] << 8;
        const u16 port = common_swap16(s_media_buffer[0x27] | s_media_buffer[0x26] << 8);
        const u16 unknown = s_media_buffer[0x2D] | s_media_buffer[0x2C] << 8;

        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: SetupLink:");
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:  Size: (%u) ", (unsigned)size);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:  Port: (%u)", (unsigned)port);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:LinkNum:(%02x)", (unsigned)s_media_buffer[0x28]);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:        (%02x)", (unsigned)s_media_buffer[0x2A]);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:        (%04x)", (unsigned)unknown);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:   IP:  (%s)",
                   common_ip_address_to_string(addra).str);  // IP ?
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:   IP:  (%s)",
                   common_ip_address_to_string(addrb).str);  // Target IP
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:        (%08x)",
                   common_swap32(s_media_buffer_32[14]));  // some RAM address
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:        (%08x)",
                   common_swap32(s_media_buffer_32[15]));  // some RAM address

        s_media_buffer_32[1] = 0;
      }
      break;
      // This sends a UDP packet to previously defined Target IP/Port
      case AMMBCommand::SearchDevices:
      {
        const u16 unknown = s_media_buffer[0x25] | s_media_buffer[0x24] << 8;
        const u16 off = s_media_buffer[0x26] | s_media_buffer[0x27] << 8;
        const u32 addr = s_media_buffer_32[10];

        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: SearchDevices: (%u)", (unsigned)unknown);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:        Offset: (%04x)", (unsigned)off);
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM:                (%08x)", addr);

        std::size_t data_size;
        u8* const data_ptr = GetMediaboardPointer(off + addr, &data_size);
        if (data_size < 0x20)
        {
          ERROR_LOG(AMMEDIABOARD_NET, "SearchDevices: Bad data offset: %08x", off + addr);
          break;
        }

        const u8* const data = data_ptr;

        for (u32 i = 0; i < 0x20; i += 0x10)
        {
          u32 data_u32[4];
          std::memcpy(data_u32, data + i, sizeof(data_u32));
          NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: %08x %08x %08x %08x", data_u32[0], data_u32[1],
                     data_u32[2], data_u32[3]);
        }

        s_media_buffer_32[1] = 0;
      }
      break;
      case AMMBCommand::Unknown_608:
      {
        const u32 ip = s_media_buffer_32[10];
        const u16 port = common_swap16(s_media_buffer[6] | s_media_buffer[7] << 8);
        const u16 flag = s_media_buffer[10] | s_media_buffer[11] << 8;

        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: 0x608( %u %u %u )", ip, (unsigned)port,
                   (unsigned)flag);
      }
      break;
      case AMMBCommand::Unknown_614:
        NOTICE_LOG(AMMEDIABOARD_NET, "GC-AM: 0x614");
        break;
      default:
        ERROR_LOG(AMMEDIABOARD, "GC-AM: Execute buffer UNKNOWN:%04x",
                  (unsigned)(static_cast<u16>(ammb_command)));
        break;
      }

      memset(s_media_buffer + 0x20, 0, 0x20);

      // Save Execute1 response for DI Execute path
      memcpy(s_exec1_last_response, s_media_buffer_32, sizeof(s_exec1_last_response));
      return 0;
    }

    ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Execute:%04x",
              (unsigned)(static_cast<u16>(ammb_command)));
    PanicAlert("Unhandled Media Board Execute:%04x", (unsigned)(static_cast<u16>(ammb_command)));
    break;
  }
  default:
    ERROR_LOG(AMMEDIABOARD, "Unhandled Media Board Command:%02x", command);
    PanicAlert("Unhandled Media Board Command:%02x", command);
    break;
  }

  return 0;
}

// This is checking for the real game IDs (See boot.id within the game)
u32 GetGameType()
{
  u16 triforce_id = 0;
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));

  if (std::strlen(game_id) == 6)
  {
    triforce_id = game_id[1] << 8 | game_id[2];
  }
  else
  {
    triforce_id = 0x454A;  // Fallback (VirtuaStriker3)
  }

  for (const GameMapEntry& entry : s_game_map)
  {
    if (entry.triforce_id == triforce_id)
      return entry.game_type;
  }

  PanicAlert("Unknown game ID:%08x, using default controls.", (unsigned)triforce_id);
  return VirtuaStriker3;  // Fallback
}

bool GetTestMenu()
{
  return s_test_menu;
}

static void CloseAllSockets()
{
  for (u32 i = FIRST_VALID_FD; i < SOCKET_FD_MAX; ++i)
  {
    if (s_sockets[i] != INVALID_SOCKET)
    {
      closesocket(s_sockets[i]);
      s_sockets[i] = SOCKET_ERROR;
    }
  }
}

void Shutdown()
{
  rfile_close(s_netcfg);
  s_netcfg = nullptr;
  rfile_close(s_netctrl);
  s_netctrl = nullptr;
  rfile_close(s_extra);
  s_extra = nullptr;
  rfile_close(s_backup);
  s_backup = nullptr;
  rfile_close(s_dimm);
  s_dimm = nullptr;

  DiscIO::DestroyBlobReader(s_dimm_disc);
  s_dimm_disc = nullptr;

  CloseAllSockets();
}

void DoState(pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &s_firmware_map);
  pointer_wrap_do_bool(p, &s_test_menu);
  POINTER_WRAP_DO(p, s_timeouts);
  POINTER_WRAP_DO(p, s_last_error);
  POINTER_WRAP_DO(p, s_gcam_key_a);
  POINTER_WRAP_DO(p, s_gcam_key_b);
  POINTER_WRAP_DO(p, s_gcam_key_c);
  POINTER_WRAP_DO(p, s_firmware);
  POINTER_WRAP_DO(p, s_media_buffer_32);
  POINTER_WRAP_DO(p, s_exec1_last_response);
  POINTER_WRAP_DO(p, s_exec2_last_response);
  POINTER_WRAP_DO(p, s_network_command_buffer);
  POINTER_WRAP_DO(p, s_network_buffer);
  POINTER_WRAP_DO(p, s_allnet_buffer);
  POINTER_WRAP_DO(p, s_allnet_settings);
  POINTER_WRAP_DO(p, s_next_valid_fd);

  POINTER_WRAP_DO(p, s_game_modified_ip_address);
  pointer_wrap_do_bool(p, &s_netconfig_read_pending);

  POINTER_WRAP_DO(p, s_board_status);
  POINTER_WRAP_DO(p, s_load_progress);

  // TODO: Handle the files better.
  // Data corruption is probably currently possible.

  // s_netcfg
  // s_netctrl
  // s_extra
  // s_backup
  // s_dimm

  // TODO: Handle sockets better.
  // For now, we just recreate a TCP socket for any socket that existed.
  // We should probably re-bind sockets and handle UDP sockets.

  GuestFdSet created_sockets{};
  if (p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_VERIFY)
  {
    for (u32 i = FIRST_VALID_FD; i < SOCKET_FD_MAX; ++i)
    {
      if (s_sockets[i] != INVALID_SOCKET)
        created_sockets.SetFd(GuestSocket(i));
    }
  }

  POINTER_WRAP_DO(p, created_sockets);

  if (pointer_wrap_is_read(p))
  {
    CloseAllSockets();

    for (u32 i = FIRST_VALID_FD; i < SOCKET_FD_MAX; ++i)
    {
      if (!created_sockets.IsFdSet(GuestSocket(i)))
        continue;

      s_sockets[i] = socket(AF_INET, SOCK_STREAM, 0);
    }
  }
}

}  // namespace AMMediaboard

bool am_mediaboard_game_wants_newer_firmware(void)
{
  const u32 game_type = AMMediaboard::GetGameType();
  return game_type == AMMediaboard::VirtuaStriker4 || game_type == AMMediaboard::GekitouProYakyuu;
}
