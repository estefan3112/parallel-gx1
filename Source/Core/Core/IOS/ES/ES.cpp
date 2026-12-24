// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/ES.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/NandPaths.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/Boot/Boot.h"
#include "Core/CommonTitles.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/Uids.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/System.h"
#include "DiscIO/Enums.h"

#include "DolphinLibretro/Common/Globals.h"

namespace IOS::HLE
{
namespace
{
constexpr const char LAUNCH_FILE_PATH[] = "/sys/launch.sys";
constexpr const char SPACE_FILE_PATH[] = "/sys/space.sys";
constexpr size_t SPACE_FILE_SIZE = sizeof(u64) + sizeof(es_ticket_view_t) + ES_MAX_TMD_SIZE;

ct_event_type_t* s_finish_init_event;
ct_event_type_t* s_reload_ios_for_ppc_launch_event;
ct_event_type_t* s_bootstrap_ppc_for_launch_event;

constexpr u64 GetESBootTicks(u32 ios_version)
{
  if (ios_version < 28)
    return ST_TB_TICKS(22000000);

  // Starting from IOS28, ES needs to load additional modules when it starts
  // since the main ELF only contains the kernel and core modules.
  if (ios_version < 57)
    return ST_TB_TICKS(33000000);

  // These versions have extra modules that make them noticeably slower to load.
  if (ios_version == 57 || ios_version == 58 || ios_version == 59)
    return ST_TB_TICKS(39000000);

  return ST_TB_TICKS(37000000);
}
}  // namespace

ESDevice::ESDevice(EmulationKernel& ios, const char* device_name)
    : EmulationDevice(ios, device_name), m_core(*ios.GetES())
{
  for (auto& context : m_contexts)
    context.ipc_fd = -1;

  auto& system = ios.GetSystem();
  if (Core::IsRunning(system))
  {
    auto& core_timing = system.GetCoreTiming();
    ct_remove_event(&core_timing, s_finish_init_event);
    ct_schedule_event(&core_timing, GetESBootTicks(ios.GetVersion()), s_finish_init_event, 0,
                      CT_FROM_CPU);
  }
  else
  {
    FinishInit();
  }
}

ESDevice::~ESDevice()
{
  for (auto& context : m_contexts)
    es_transfer_free(&context.transfer);
}

void ESDevice::InitializeEmulationState(core_timing_t& core_timing)
{
  s_finish_init_event =
      ct_register_event(&core_timing, "IOS-ESFinishInit", [](Core::System& system_, u64, s64) {
        system_.GetIOS()->GetESDevice()->FinishInit();
      });
  s_reload_ios_for_ppc_launch_event = ct_register_event(
      &core_timing, "IOS-ESReloadIOSForPPCLaunch", [](Core::System& system_, u64 ios_id, s64) {
        system_.GetIOS()->GetESDevice()->LaunchTitle(ios_id, HangPPC::Yes);
      });
  s_bootstrap_ppc_for_launch_event = ct_register_event(
      &core_timing, "IOS-ESBootstrapPPCForLaunch",
      [](Core::System& system_, u64, s64) { system_.GetIOS()->GetESDevice()->BootstrapPPC(); });
}

void ESDevice::FinalizeEmulationState()
{
  s_finish_init_event = nullptr;
  s_reload_ios_for_ppc_launch_event = nullptr;
  s_bootstrap_ppc_for_launch_event = nullptr;
}

void ESDevice::FinishInit()
{
  GetEmulationKernel().InitIPC();

  u64 pending_launch_title_id = 0;
  bool has_pending_launch = false;

  {
    const auto launch_file =
        FS::OpenFile(GetEmulationKernel().GetFS(), LAUNCH_FILE_PATH, NAND_FS_READ);
    if (launch_file)
      has_pending_launch = launch_file.Read(&pending_launch_title_id, 1);
  }

  if (has_pending_launch)
  {
    NOTICE_LOG(IOS, "Re-launching title %016" PRIx64 " after IOS reload.", pending_launch_title_id);
    LaunchTitle(pending_launch_title_id, HangPPC::No);
  }
}

void ESDevice::SetActiveTitle(const es_blob_t& tmd, const es_blob_t& ticket,
                              disc_platform_t platform)
{
  es_set_active_title(&m_core, &tmd, &ticket);

  // Interesting title changes (channel or disc game launch) always happen after an IOS reload.
  if (m_first_title)
  {
    boot_set_running_title(m_core.tmd, platform);
    Core::OnESTitleChanged(GetSystem());
    m_first_title = false;
  }
}

static bool UpdateUIDAndGID(EmulationKernel& kernel, es_uid_map_t* uid_map, const es_blob_t& tmd)
{
  const u64 title_id = es_tmd_title_id(&tmd);
  const u32 uid = es_uid_map_get(uid_map, kernel.GetFS(), title_id);
  if (uid == 0)
  {
    ERROR_LOG(IOS_ES, "Failed to get UID for title %016" PRIx64, (u64)title_id);
    return false;
  }
  kernel.SetUidForPPC(uid);
  kernel.SetGidForPPC(es_tmd_group_id(&tmd));
  return true;
}

static bool UpdateUIDAndGID(EmulationKernel& kernel, const es_blob_t& tmd)
{
  es_uid_map_t uid_map;
  es_uid_map_load(&uid_map, kernel.GetFSCore(), nullptr);
  const bool updated = UpdateUIDAndGID(kernel, &uid_map, tmd);
  es_uid_map_free(&uid_map);
  return updated;
}

static ReturnCode CheckIsAllowedToSetUID(EmulationKernel& kernel, es_uid_map_t* uid_map,
                                         const u32 caller_uid)
{
  const u32 system_menu_uid = es_uid_map_get(uid_map, kernel.GetFS(), Titles::SYSTEM_MENU);
  if (!system_menu_uid)
    return ES_SHORT_READ;

  if (caller_uid == system_menu_uid)
    return IPC_SUCCESS;

  if (kernel.GetVersion() == 62)
  {
    // The Wii U Transfer Tool, the Wii System Transfer, and what the latter is in wagoncompat
    const u64 title_id = es_active_title_id(kernel.GetES()) | 0xff;
    if (title_id == 0x00010001'484353ff || title_id == 0x00010001'484354ff ||
        title_id == 0x00010008'48435aff)
    {
      return IPC_SUCCESS;
    }
  }

  return ES_EINVAL;
}

IPCReply ESDevice::SetUID(u32 uid, const es_request_t& request)
{
  if (!es_request_has(&request, 1, 0) || request.in[0].size != 8)
    return IPCReply(ES_EINVAL);

  const u64 title_id = mem_read_u64(request.memory, request.in[0].address);

  auto& kernel = GetEmulationKernel();
  es_uid_map_t uid_map;
  es_uid_map_load(&uid_map, kernel.GetFSCore(), nullptr);
  const s32 ret = CheckIsAllowedToSetUID(kernel, &uid_map, uid);
  if (ret < 0)
  {
    es_uid_map_free(&uid_map);
    ERROR_LOG(IOS_ES, "SetUID: Permission check failed with error %d", ret);
    return IPCReply(ret);
  }

  // The IPCReply delay is what it takes to find the TMD.
  // No clue if this is close to accurate, but our default delay of 4000
  //  isn't enough time to actually do the work and is too hard to emulate at 100% speed.
  u64 delay_ticks = 0;

  ES::TMDReader tmd;
  es_find_tmd(&m_core, title_id, tmd.GetBlob(), &delay_ticks);
  const bool updated = tmd.IsValid() && UpdateUIDAndGID(kernel, &uid_map, tmd);
  es_uid_map_free(&uid_map);
  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT, delay_ticks);

  if (!updated)
  {
    ERROR_LOG(IOS_ES, "SetUID: Failed to get UID for title %016" PRIx64, (u64)title_id);
    return IPCReply(ES_SHORT_READ, delay_ticks);
  }

  return IPCReply(IPC_SUCCESS, delay_ticks);
}

bool ESDevice::LaunchTitle(u64 title_id, HangPPC hang_ppc)
{
  es_clear_active_title(&m_core);

  NOTICE_LOG(IOS_ES, "Launching title %016" PRIx64 "...", (u64)title_id);

  if ((title_id == Titles::SHOP || title_id == Titles::KOREAN_SHOP) &&
      iosc_has_default_id(GetEmulationKernel().GetIOSC()))
  {
    ERROR_LOG(IOS_ES, "Refusing to launch the shop channel with default device credentials");
    CriticalAlert("You cannot use the Wii Shop Channel without using your own device credentials."
                  "\nPlease refer to the NAND usage guide for setup instructions: "
                  "https://dolphin-emu.org/docs/guides/nand-usage-guide/");

    // Send the user back to the system menu instead of returning an error, which would
    // likely make the system menu crash. Doing this is okay as anyone who has the shop
    // also has the system menu installed, and this behaviour is consistent with what
    // ES does when its DRM system refuses the use of a particular title.
    return LaunchTitle(Titles::SYSTEM_MENU, hang_ppc);
  }

  if (es_title_is_type(title_id, ES_TITLE_SYSTEM) && title_id != Titles::SYSTEM_MENU)
    return LaunchIOS(title_id, hang_ppc);
  return LaunchPPCTitle(title_id);
}

bool ESDevice::LaunchIOS(u64 ios_title_id, HangPPC hang_ppc)
{
  // A real Wii goes through several steps before getting to MIOS.
  //
  // * The System Menu detects a GameCube disc and launches BC (1-100) instead of the game.
  // * BC (similar to boot1) lowers the clock speed to the Flipper's and then launches boot2.
  // * boot2 sees the lowered clock speed and launches MIOS (1-101) instead of the System Menu.
  //
  // Because we don't have boot1 and boot2, and BC is only ever used to launch MIOS
  // (indirectly via boot2), we can just launch MIOS when BC is launched.
  if (ios_title_id == Titles::BC)
  {
    NOTICE_LOG(IOS, "BC: Launching MIOS...");
    return LaunchIOS(Titles::MIOS, hang_ppc);
  }

  // IOS checks whether the system title is installed and returns an error if it isn't.
  // Unfortunately, we can't rely on titles being installed as we don't require system titles,
  // so only have this check for MIOS (for which having the binary is *required*).
  if (ios_title_id == Titles::MIOS)
  {
    ES::TMDReader tmd;
    ES::TicketReader ticket;
    es_find_tmd(&m_core, ios_title_id, tmd.GetBlob(), nullptr);
    es_find_ticket(&m_core, ios_title_id, ES_ANY_TICKET_VERSION, ticket.GetBlob());
    es_content_t content;
    char content_path[COMMON_NAND_PATH_SIZE];
    bool launched =
        tmd.IsValid() && ticket.IsValid() && tmd.GetContent(tmd.GetBootIndex(), &content);
    if (launched)
    {
      // A shared content missing from the map boots without a binary, as it always did.
      if (!es_content_path(&m_core, ios_title_id, &content, content_path, sizeof(content_path),
                           nullptr))
      {
        content_path[0] = '\0';
      }
      launched = GetEmulationKernel().BootIOS(ios_title_id, hang_ppc, content_path);
    }
    if (!launched)
    {
      PanicAlert("Could not launch IOS %016" PRIx64 " because it is missing from the NAND.\n"
                 "The emulated software will likely hang now.",
                 (u64)ios_title_id);
      return false;
    }
    return true;
  }

  return GetEmulationKernel().BootIOS(ios_title_id, hang_ppc);
}

s32 ESDevice::WriteLaunchFile(const es_blob_t& tmd, u64* ticks)
{
  fs_core_delete(GetEmulationKernel().GetFSCore(), PID_KERNEL, PID_KERNEL, SPACE_FILE_PATH, ticks);

  const size_t launch_size = sizeof(u64) + sizeof(es_ticket_view_t) + tmd.size;
  u8* const launch_data = static_cast<u8*>(std::calloc(1, launch_size));
  if (!launch_data)
    return ES_EIO;
  const u64 title_id = es_tmd_title_id(&tmd);
  std::memcpy(launch_data, &title_id, sizeof(title_id));
  // We're supposed to write a ticket view here, but we don't use it for anything (other than
  // to take up space in the NAND and slow down launches) so don't bother.
  std::memcpy(launch_data + sizeof(u64) + sizeof(es_ticket_view_t), tmd.bytes, tmd.size);
  const s32 ret =
      es_write_system_file(&m_core, LAUNCH_FILE_PATH, launch_data, u32(launch_size), ticks);
  std::free(launch_data);
  return ret;
}

bool ESDevice::LaunchPPCTitle(u64 title_id)
{
  u64 ticks = 0;

  ES::TMDReader tmd;
  ES::TicketReader ticket;
  es_find_tmd(&m_core, title_id, tmd.GetBlob(), &ticks);
  es_find_ticket(&m_core, title_id, ES_ANY_TICKET_VERSION, ticket.GetBlob());

  if (!tmd.IsValid() || !ticket.IsValid())
  {
    if (title_id == Titles::SYSTEM_MENU)
    {
      PanicAlert("Could not launch the Wii Menu because it is missing from the NAND.\n"
                 "The emulated software will likely hang now.");
    }
    else
    {
      PanicAlert("Could not launch title %016" PRIx64 " because it is missing from the NAND.\n"
                 "The emulated software will likely hang now.",
                 (u64)title_id);
    }
    // Only the disc is booted, so leaving it (HOME menu to Wii Menu) would hang on a
    // black screen. Ask the frontend to close the game instead, as a real Wii returns to its menu.
    Libretro::RequestShutdown();
    return false;
  }

  auto& system = GetSystem();
  auto& core_timing = system.GetCoreTiming();

  // Before launching a title, IOS first reads the TMD and reloads into the specified IOS version,
  // even when that version is already running. After it has reloaded, ES_Launch will be called
  // again and the PPC will be bootstrapped then.
  //
  // To keep track of the PPC title launch, a temporary launch file (LAUNCH_FILE_PATH) is used
  // to store the title ID of the title to launch and its TMD.
  // The launch file not existing means an IOS reload is required.
  auto& kernel = GetEmulationKernel();
  fs_core_t* const fs_core = kernel.GetFSCore();
  const s64 launch_file_fd =
      fs_core_open(fs_core, PID_KERNEL, PID_KERNEL, LAUNCH_FILE_PATH, NAND_FS_READ, &ticks);
  if (launch_file_fd < 0)
  {
    if (WriteLaunchFile(tmd, &ticks) != IPC_SUCCESS)
    {
      PanicAlert("LaunchPPCTitle: Failed to write launch file");
      return false;
    }

    const u64 required_ios = tmd.GetIOSId();
    if (!Core::IsRunning(system))
      return LaunchTitle(required_ios, HangPPC::Yes);
    ct_remove_event(&core_timing, s_reload_ios_for_ppc_launch_event);
    ct_schedule_event(&core_timing, ticks, s_reload_ios_for_ppc_launch_event, required_ios,
                      CT_FROM_CPU);
    return true;
  }

  fs_core_close(fs_core, launch_file_fd, &ticks);

  // Otherwise, assume that the PPC title can now be launched directly.
  // Unlike IOS, we won't bother checking the title ID in the launch file. (It's not useful.)
  fs_core_delete(fs_core, PID_KERNEL, PID_KERNEL, LAUNCH_FILE_PATH, &ticks);
  {
    u8* const space = static_cast<u8*>(std::calloc(1, SPACE_FILE_SIZE));
    if (space)
      es_write_system_file(&m_core, SPACE_FILE_PATH, space, u32(SPACE_FILE_SIZE), &ticks);
    std::free(space);
  }

  SetActiveTitle(tmd, ticket, DISC_PLATFORM_WII_WAD);

  // Note: the UID/GID is also updated for IOS titles, but since we have no guarantee IOS titles
  // are installed, we can only do this for PPC titles.
  if (!UpdateUIDAndGID(kernel, m_core.tmd))
  {
    es_clear_active_title(&m_core);
    return false;
  }

  es_content_t content;
  if (!tmd.GetContent(tmd.GetBootIndex(), &content))
    return false;

  if (!es_content_path(&m_core, tmd.GetTitleId(), &content, m_pending_ppc_boot_content_path,
                       sizeof(m_pending_ppc_boot_content_path), nullptr))
  {
    m_pending_ppc_boot_content_path[0] = '\0';
  }
  if (!Core::IsRunning(system))
    return BootstrapPPC();

  ct_remove_event(&core_timing, s_bootstrap_ppc_for_launch_event);
  ct_schedule_event(&core_timing, ticks, s_bootstrap_ppc_for_launch_event, 0, CT_FROM_CPU);
  return true;
}

bool ESDevice::BootstrapPPC()
{
  const bool result = GetEmulationKernel().BootstrapPPC(m_pending_ppc_boot_content_path);
  m_pending_ppc_boot_content_path[0] = '\0';
  return result;
}

void ESDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  es_core_do_state(&m_core, p);
  for (auto& context : m_contexts)
    es_context_do_state(&context, p);

  // As a string was: its length, then its characters.
  u32 path_length = static_cast<u32>(std::strlen(m_pending_ppc_boot_content_path));
  POINTER_WRAP_DO(p, path_length);
  if (path_length >= sizeof(m_pending_ppc_boot_content_path))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, m_pending_ppc_boot_content_path, path_length);
  m_pending_ppc_boot_content_path[path_length] = '\0';
}

es_context_t* ESDevice::FindActiveContext(s32 fd)
{
  for (auto& context : m_contexts)
  {
    if (context.ipc_fd == fd && context.active)
      return &context;
  }
  return nullptr;
}

IPCReply ESDevice::Open(const OpenRequest& request)
{
  for (auto& context : m_contexts)
  {
    if (context.active)
      continue;
    context.active = true;
    context.uid = request.uid;
    context.gid = request.gid;
    context.ipc_fd = request.fd;
    return Device::Open(request);
  }
  return IPCReply{ES_FD_EXHAUSTED};
}

IPCReply ESDevice::Close(u32 fd)
{
  es_context_t* const context = FindActiveContext(fd);
  if (!context)
    return IPCReply(ES_EINVAL);

  context->active = false;
  context->ipc_fd = -1;

  INFO_LOG(IOS_ES, "ES: Close");
  m_is_active = false;
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::IOCtlV(const IOCtlVRequest& request)
{
  DEBUG_LOG(IOS_ES, "%s (%#x)", GetDeviceName(), request.request);
  es_context_t* const context = FindActiveContext(request.fd);
  if (!context)
    return IPCReply(ES_EINVAL);

  IPCReply reply(IPC_SUCCESS);
  es_request_t es_request = {&GetSystem().GetMemory(), request.request,
                             request.in_vectors.items, request.in_vectors.count,
                             request.io_vectors.items, request.io_vectors.count,
                             reply.reply_delay_ticks};
  switch (request.request)
  {
  case ES_COMMAND_LAUNCH:
    return Launch(es_request);
  case ES_COMMAND_LAUNCH_BC:
    return LaunchBC(es_request);
  case ES_COMMAND_SET_UID:
    return SetUID(context->uid, es_request);

  case 0x41:
  case 0x42:
    PanicAlert("IOS-ES: Unimplemented ioctlv %#x (%u in vectors, %u io vectors)", request.request,
               request.in_vectors.count, request.io_vectors.count);
    request.DumpUnknown(GetSystem(), GetDeviceName(), COMMON_LOG_IOS_ES, COMMON_LOG_LERROR);
    return IPCReply(IPC_EINVAL);

  default:
    break;
  }

  reply.return_value = es_core_ioctlv(&m_core, context, &es_request);
  reply.reply_delay_ticks = es_request.ticks;
  INFO_LOG(IOS_ES, "Command %#x: Result %d", request.request, reply.return_value);

  // Only the disc is booted, so the Wii Menu has no ticket. A game that returns to it (HOME menu to
  // Wii Menu, OSReturnToMenu) asks for its ticket views first and stalls on none, a black screen.
  // Ask the frontend to close the game instead, as a real Wii returns to its menu.
  if (request.request == ES_COMMAND_GET_VIEW_COUNT && reply.return_value == IPC_SUCCESS &&
      mem_read_u64(es_request.memory, es_request.in[0].address) == Titles::SYSTEM_MENU &&
      mem_read_u32(es_request.memory, es_request.out[0].address) == 0)
  {
    NOTICE_LOG(IOS_ES, "The Wii Menu is not installed; asking the frontend to close the game");
    Libretro::RequestShutdown();
  }
  return reply;
}

IPCReply ESDevice::Launch(const es_request_t& request)
{
  if (!es_request_has(&request, 2, 0))
    return IPCReply(ES_EINVAL);

  const u64 title_id = mem_read_u64(request.memory, request.in[0].address);
  const u32 view = mem_read_u32(request.memory, request.in[1].address);
  const u64 ticketid = mem_read_u64(request.memory, request.in[1].address + 4);
  const u32 devicetype = mem_read_u32(request.memory, request.in[1].address + 12);
  const u64 titleid = mem_read_u64(request.memory, request.in[1].address + 16);
  const u16 access = mem_read_u16(request.memory, request.in[1].address + 24);

  INFO_LOG(IOS_ES, "IOCTL_ES_LAUNCH %016" PRIx64 " %08x %016" PRIx64 " %08x %016" PRIx64 " %04x",
           (u64)title_id, view, (u64)ticketid, devicetype, (u64)titleid, (unsigned)access);

  // Prevent loading installed IOSes that are not emulated.
  if (!ios_title_is_emulated(title_id))
    return IPCReply(FS_ENOENT);

  // IOS replies to the request through the mailbox on failure, and acks if the launch succeeds.
  // Note: Launch will potentially reset the whole IOS state -- including this ES instance.
  if (!LaunchTitle(title_id))
    return IPCReply(FS_ENOENT);

  // ES_LAUNCH involves restarting IOS, which results in two acknowledgements in a row
  // (one from the previous IOS for this IPC request, and one from the new one as it boots).
  // Nothing should be written to the command buffer if the launch succeeded for obvious reasons.
  return IPCReply::None();
}

IPCReply ESDevice::LaunchBC(const es_request_t& request)
{
  if (!es_request_has(&request, 0, 0))
    return IPCReply(ES_EINVAL);

  // Here, IOS checks the clock speed and prevents ioctlv 0x25 from being used in GC mode.
  // An alternative way to do this is to check whether the current active IOS is MIOS.
  if (GetEmulationKernel().GetVersion() == IOS_VERSION_MIOS)
    return IPCReply(ES_EINVAL);

  if (!LaunchTitle(Titles::BC))
    return IPCReply(FS_ENOENT);

  return IPCReply::None();
}

ReturnCode ESDevice::DIVerify(const es_blob_t& tmd, const es_blob_t& ticket)
{
  es_clear_active_title(&m_core);

  if (!es_tmd_is_valid(&tmd) || !es_ticket_is_valid(&ticket))
    return ES_EINVAL;

  const u64 title_id = es_tmd_title_id(&tmd);
  if (title_id != es_ticket_title_id(&ticket))
    return ES_EINVAL;

  SetActiveTitle(tmd, ticket, DISC_PLATFORM_WII_DISC);

  // XXX: We are supposed to verify the TMD and ticket here, but cannot because
  // this may cause issues with custom/patched games.

  const s32 ret = es_install_disc_tmd(&m_core, &tmd);
  if (ret != IPC_SUCCESS)
    return static_cast<ReturnCode>(ret);

  auto& kernel = GetEmulationKernel();
  if (!UpdateUIDAndGID(kernel, m_core.tmd))
    return ES_SHORT_READ;

  return static_cast<ReturnCode>(
      es_create_data_directory(&m_core, title_id, kernel.GetUidForPPC(), kernel.GetGidForPPC()));
}
}  // namespace IOS::HLE
