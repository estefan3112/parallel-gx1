// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/UCodes/UCodes.h"

#include <cstddef>
#include <cstring>
#include <new>

#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/DSP/DSPCodeUtil.h"
#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPHLE/MailHandler.h"
#include "Core/HW/DSPHLE/UCodes/AESnd.h"
#include "Core/HW/DSPHLE/UCodes/ASnd.h"
#include "Core/HW/DSPHLE/UCodes/AX.h"
#include "Core/HW/DSPHLE/UCodes/AXWii.h"
#include "Core/HW/DSPHLE/UCodes/CARD.h"
#include "Core/HW/DSPHLE/UCodes/GBA.h"
#include "Core/HW/DSPHLE/UCodes/INIT.h"
#include "Core/HW/DSPHLE/UCodes/ROM.h"
#include "Core/HW/DSPHLE/UCodes/Zelda.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

namespace DSP::HLE
{
UCodeInterface::UCodeInterface(dsp_hle_t* dsphle, u32 crc)
    : m_mail_handler(dsp_hle_mail_handler(dsphle)), m_dsphle(dsphle), m_crc(crc)
{
}

UCodeInterface::~UCodeInterface() = default;

bool UCodeInterface::NeedsResumeMail()
{
  if (m_needs_resume_mail)
  {
    m_needs_resume_mail = false;
    return true;
  }
  return false;
}

void UCodeInterface::PrepareBootUCode(u32 mail)
{
  switch (m_next_ucode_steps)
  {
  case 0:
    m_next_ucode.mram_dest_addr = mail;
    break;
  case 1:
    m_next_ucode.mram_size = mail & 0xffff;
    break;
  case 2:
    m_next_ucode.mram_dram_addr = mail & 0xffff;
    break;
  case 3:
    m_next_ucode.iram_mram_addr = mail;
    break;
  case 4:
    m_next_ucode.iram_size = mail & 0xffff;
    break;
  case 5:
    m_next_ucode.iram_dest = mail & 0xffff;
    break;
  case 6:
    m_next_ucode.iram_startpc = mail & 0xffff;
    break;
  case 7:
    m_next_ucode.dram_mram_addr = mail;
    break;
  case 8:
    m_next_ucode.dram_size = mail & 0xffff;
    break;
  case 9:
    m_next_ucode.dram_dest = mail & 0xffff;
    break;
  }
  m_next_ucode_steps++;

  if (m_next_ucode_steps == 10)
  {
    m_next_ucode_steps = 0;
    m_needs_resume_mail = true;
    m_upload_setup_in_progress = false;

    auto& memory = dsp_hle_get_system(m_dsphle).GetMemory();
    const u8* pointer =
        mem_get_pointer_for_range(&memory, m_next_ucode.iram_mram_addr, m_next_ucode.iram_size);
    // code that is not in emulated memory is not booted: the current microcode stays
    if (!pointer)
    {
      ERROR_LOG(DSPHLE, "New ucode at %#010x is not in emulated memory",
                m_next_ucode.iram_mram_addr);
      return;
    }
    const u32 ector_crc = common_hash_ector(pointer, m_next_ucode.iram_size);

    if (config_get_bool(&Config::MAIN_DUMP_UCODE))
      DumpDSPCode(pointer, m_next_ucode.iram_size, ector_crc);

    DEBUG_LOG(DSPHLE, "PrepareBootUCode %#010x", ector_crc);
    DEBUG_LOG(DSPHLE, "DRAM -> MRAM: src %04x dst %08x size %04x",
              (unsigned)m_next_ucode.mram_dram_addr, m_next_ucode.mram_dest_addr,
              (unsigned)m_next_ucode.mram_size);
    DEBUG_LOG(DSPHLE, "MRAM -> IRAM: src %08x dst %04x size %04x startpc %04x",
              m_next_ucode.iram_mram_addr, (unsigned)m_next_ucode.iram_dest,
              (unsigned)m_next_ucode.iram_size, (unsigned)m_next_ucode.iram_startpc);
    DEBUG_LOG(DSPHLE, "MRAM -> DRAM: src %08x dst %04x size %04x", m_next_ucode.dram_mram_addr,
              (unsigned)m_next_ucode.dram_dest, (unsigned)m_next_ucode.dram_size);

    if (m_next_ucode.mram_size)
    {
      WARN_LOG(DSPHLE, "Trying to boot new ucode with DRAM download - not implemented");
    }
    if (m_next_ucode.dram_size)
    {
      WARN_LOG(DSPHLE, "Trying to boot new ucode with DRAM upload - not implemented");
    }

    dsp_hle_swap_ucode(m_dsphle, ector_crc);
  }
}

void UCodeInterface::DoStateShared(pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &m_upload_setup_in_progress);
  POINTER_WRAP_DO(p, m_next_ucode);
  POINTER_WRAP_DO(p, m_next_ucode_steps);
  pointer_wrap_do_bool(p, &m_needs_resume_mail);
}

template <typename T>
static constexpr size_t StorageFor()
{
  static_assert(alignof(T) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
  return sizeof(T);
}

size_t UCodeStorageSize()
{
  const size_t sizes[] = {
      StorageFor<ROMUCode>(),   StorageFor<INITUCode>(), StorageFor<CARDUCode>(),
      StorageFor<GBAUCode>(),   StorageFor<AXUCode>(),   StorageFor<ZeldaUCode>(),
      StorageFor<AXWiiUCode>(), StorageFor<ASndUCode>(), StorageFor<AESndUCode>(),
  };
  size_t size = 0;
  for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
  {
    if (sizes[i] > size)
      size = sizes[i];
  }
  return size;
}

UCodeInterface* UCodeFactory(void* storage, u32 crc, dsp_hle_t* dsphle, bool wii)
{
  switch (crc)
  {
  case UCODE_ROM:
    INFO_LOG(DSPHLE, "Switching to ROM ucode");
    return new (storage) ROMUCode(dsphle, crc);

  case UCODE_INIT_AUDIO_SYSTEM:
    INFO_LOG(DSPHLE, "Switching to INIT ucode");
    return new (storage) INITUCode(dsphle, crc);

  case 0x65d6cc6f:  // CARD
    INFO_LOG(DSPHLE, "Switching to CARD ucode");
    return new (storage) CARDUCode(dsphle, crc);

  case 0xdd7e72d5:
    INFO_LOG(DSPHLE, "Switching to GBA ucode");
    return new (storage) GBAUCode(dsphle, crc);

  case 0x3ad3b7ac:  // Naruto 3, Paper Mario - The Thousand Year Door
  case 0x3daf59b9:  // Alien Hominid
  case 0x4e8a8b21:  // spdemo, Crazy Taxi, 18 Wheeler, Disney, Monkeyball 1/2, Cubivore, Nintendo
                    // Puzzle Collection, Wario,
  // Capcom vs. SNK 2, Naruto 2, Lost Kingdoms, Star Fox, Mario Party 4, Mortal Kombat,
  // Smugglers Run Warzone, Smash Brothers, Sonic Mega Collection, ZooCube
  // nddemo, Star Fox
  case 0x07f88145:  // bustamove, Ikaruga, F-Zero GX, Robotech Battle Cry, Star Soldier, Soul
                    // Calibur 2,
                    // Zelda:OOT, Tony Hawk, Viewtiful Joe
  case 0xe2136399:  // Billy Hatcher, Dragon Ball Z, Mario Party 5, TMNT, 1080° Avalanche
  case 0x3389a79e:  // MP1/MP2 Wii (Metroid Prime Trilogy)
    INFO_LOG(DSPHLE, "CRC %08x: AX ucode chosen", crc);
    return new (storage) AXUCode(dsphle, crc);

  case 0x86840740:  // Zelda WW - US
  case 0x6ca33a6d:  // Zelda TP GC - US
  case 0xd643001f:  // Super Mario Galaxy - US
  case 0x6ba3b3ea:  // GC IPL - PAL
  case 0x24b22038:  // GC IPL - NTSC
  case 0x2fcdf1ec:  // Zelda FSA - US
  case 0xdf059f68:  // Pikmin 1 GC - US Demo
  case 0x4be6a5cb:  // Pikmin 1 GC - US
  case 0x267fd05a:  // Pikmin 1 GC - PAL
  case 0x42f64ac4:  // Luigi's Mansion - US
  case 0x56d36052:  // Super Mario Sunshine - US
  case 0x6c3f6f94:  // Zelda TP Wii - US
  case 0xb7eb9a9c:  // Pikmin 1 New Play Control Wii - US
  case 0xeaeb38cc:  // Pikmin 2 New Play Control Wii - US
    return new (storage) ZeldaUCode(dsphle, crc);

  case 0x2ea36ce6:  // Some Wii demos
  case 0x5ef56da3:  // AX demo
  case 0x347112ba:  // Raving Rabbids
  case 0xfa450138:  // Wii Sports - PAL
  case 0xadbc06bd:  // Elebits
  case 0x4cc52064:  // Bleach: Versus Crusade
  case 0xd9c4bf34:  // Wii System Menu 1.0
  case 0x7699af32:  // Wii Startup Menu
    INFO_LOG(DSPHLE, "CRC %08x: Wii - AXWii chosen", crc);
    return new (storage) AXWiiUCode(dsphle, crc);

  case ASndUCode::HASH_2008:
  case ASndUCode::HASH_2009:
  case ASndUCode::HASH_2011:
  case ASndUCode::HASH_2020:
  case ASndUCode::HASH_2020_PAD:
  case ASndUCode::HASH_DESERT_BUS_2011:
  case ASndUCode::HASH_DESERT_BUS_2012:
  case ASndUCode::HASH_2024:
  case ASndUCode::HASH_2024_PAD:
    INFO_LOG(DSPHLE, "CRC %08x: ASnd chosen (Homebrew)", crc);
    return new (storage) ASndUCode(dsphle, crc);

  case AESndUCode::HASH_2010:
  case AESndUCode::HASH_2012:
  case AESndUCode::HASH_EDUKE32:
  case AESndUCode::HASH_2020:
  case AESndUCode::HASH_2020_PAD:
  case AESndUCode::HASH_2022_PAD:
  case AESndUCode::HASH_2023:
    INFO_LOG(DSPHLE, "CRC %08x: AESnd chosen (Homebrew)", crc);
    return new (storage) AESndUCode(dsphle, crc);

  default:
    if (wii)
    {
      PanicAlert("This title might be incompatible with DSP HLE emulation. Try using LLE if this "
                 "is homebrew.\n\n"
                 "Unknown ucode (CRC = %08x) - forcing AXWii.",
                 crc);
      return new (storage) AXWiiUCode(dsphle, crc);
    }
    else
    {
      PanicAlert("This title might be incompatible with DSP HLE emulation. Try using LLE if this "
                 "is homebrew.\n\n"
                 "DSPHLE: Unknown ucode (CRC = %08x) - forcing AX.",
                 crc);
      return new (storage) AXUCode(dsphle, crc);
    }

  case UCODE_NULL:
    break;
  }

  return nullptr;
}
}  // namespace DSP::HLE

/* The ucodes for C (DSPHLE.h): a dsp_ucode_t is a DSP::HLE::UCodeInterface */
static DSP::HLE::UCodeInterface* dsp_ucode_cpp(dsp_ucode_t* ucode)
{
  return reinterpret_cast<DSP::HLE::UCodeInterface*>(ucode);
}

size_t dsp_ucode_storage_size(void)
{
  return DSP::HLE::UCodeStorageSize();
}

dsp_ucode_t* dsp_ucode_build(void* storage, uint32_t crc, dsp_hle_t* hle, bool wii)
{
  return reinterpret_cast<dsp_ucode_t*>(DSP::HLE::UCodeFactory(storage, crc, hle, wii));
}

void dsp_ucode_destroy(dsp_ucode_t* ucode)
{
  dsp_ucode_cpp(ucode)->~UCodeInterface();
}

void dsp_ucode_initialize(dsp_ucode_t* ucode)
{
  dsp_ucode_cpp(ucode)->Initialize();
}

void dsp_ucode_handle_mail(dsp_ucode_t* ucode, uint32_t mail)
{
  dsp_ucode_cpp(ucode)->HandleMail(mail);
}

void dsp_ucode_update(dsp_ucode_t* ucode)
{
  dsp_ucode_cpp(ucode)->Update();
}

uint32_t dsp_ucode_crc(const dsp_ucode_t* ucode)
{
  return DSP::HLE::UCodeInterface::GetCRC(
      reinterpret_cast<DSP::HLE::UCodeInterface*>(const_cast<dsp_ucode_t*>(ucode)));
}

void dsp_ucode_do_state(dsp_ucode_t* ucode, pointer_wrap_t* p)
{
  dsp_ucode_cpp(ucode)->DoState(p);
}

/* The HLE's host (DSPHLE.h) */
uint32_t dsp_hle_host_ticks_per_second(void* system)
{
  return st_ticks_per_second(&static_cast<Core::System*>(system)->GetSystemTimers());
}

uint64_t dsp_hle_host_fake_time_base(void* system)
{
  return st_fake_time_base(&static_cast<Core::System*>(system)->GetSystemTimers());
}

void dsp_hle_host_force_exception_check(void* system, int cycles)
{
  ct_force_exception_check(&static_cast<Core::System*>(system)->GetCoreTiming(), cycles);
}

void dsp_hle_host_alert_dsp_mailbox_write(uint16_t value)
{
  PanicAlert("CPU can't write %08x to DSP mailbox", (unsigned)value);
}

/* The mail handler's (MailHandler.h) */
void dsp_mail_do_state(dsp_mail_handler_t* mh, pointer_wrap_t* p)
{
  /* As a std::deque of pairs was: the count, then each mail and its interrupt flag. */
  u32 size = (u32)dsp_pending_mails_count(&mh->pending_mails);
  u32 i;
  POINTER_WRAP_DO(p, size);
  if (pointer_wrap_is_read(p))
  {
    dsp_pending_mails_clear(&mh->pending_mails);
    for (i = 0; i < size; i++)
    {
      dsp_pending_mail_t pending;
      pending.mail = 0;
      pending.interrupt = false;
      POINTER_WRAP_DO(p, pending.mail);
      pointer_wrap_do_bool(p, &pending.interrupt);
      dsp_pending_mails_push_back_growing(&mh->pending_mails, &pending);
    }
  }
  else
  {
    for (i = 0; i < size; i++)
    {
      dsp_pending_mail_t* const pending = dsp_pending_mails_at(&mh->pending_mails, i);
      POINTER_WRAP_DO(p, pending->mail);
      pointer_wrap_do_bool(p, &pending->interrupt);
    }
  }
  POINTER_WRAP_DO(p, mh->last_mail);
  pointer_wrap_do_bool(p, &mh->halted);
}

void dsp_hle_do_state(dsp_hle_t* hle, pointer_wrap_t* p)
{
  bool is_hle = true;
  u32 ucode_crc, ucode_crc_before_load, last_ucode_crc, last_ucode_crc_before_load;
  bool same_ucode, same_last_ucode;
  pointer_wrap_do_bool(p, &is_hle);
  if (!is_hle && pointer_wrap_is_read(p))
  {
    Core::DisplayMessage("State is incompatible with current DSP engine. Aborting load state.");
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }

  POINTER_WRAP_DO(p, hle->dsp_control);
  POINTER_WRAP_DO(p, hle->control_reg_init_code_clear_time);
  POINTER_WRAP_DO(p, hle->dsp_state);

  ucode_crc = dsp_ucode_crc(hle->ucode);
  ucode_crc_before_load = ucode_crc;
  last_ucode_crc = dsp_ucode_crc(hle->last_ucode);
  last_ucode_crc_before_load = last_ucode_crc;

  POINTER_WRAP_DO(p, ucode_crc);
  POINTER_WRAP_DO(p, last_ucode_crc);

  /* if a different type of ucode was being used when the savestate was created, we have to
   * reconstruct the old type of ucode so that we have a valid thing to call DoState on. */
  same_ucode = ucode_crc == ucode_crc_before_load;
  same_last_ucode = last_ucode_crc == last_ucode_crc_before_load;
  /* a ucode replaced is destroyed first, its slot then free for the one built */
  if (!same_ucode)
    dsp_hle_destroy_ucode(&hle->ucode);
  if (!same_last_ucode)
    dsp_hle_destroy_ucode(&hle->last_ucode);
  if (!same_ucode)
    hle->ucode = dsp_hle_build_ucode(hle, ucode_crc);
  if (!same_last_ucode)
    hle->last_ucode = dsp_hle_build_ucode(hle, last_ucode_crc);

  if (hle->ucode)
    dsp_ucode_do_state(hle->ucode, p);
  if (hle->last_ucode)
    dsp_ucode_do_state(hle->last_ucode, p);

  dsp_mail_do_state(&hle->mail_handler, p);
}
