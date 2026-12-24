// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_Channel.h"

#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"
#include "Core/HW/MMIO.h"
#include "Core/System.h"

namespace ExpansionInterface
{
enum
{
  EXI_READ,
  EXI_WRITE,
  EXI_READWRITE
};

CEXIChannel::CEXIChannel(Core::System& system, u32 channel_id,
                         const memcard_header_data_t& memcard_header_data)
    : m_system(system), m_channel_id(channel_id), m_memcard_header_data(memcard_header_data)
{
  if (m_channel_id == 0 || m_channel_id == 1)
    m_status.EXTINT = 1;
  if (m_channel_id == 1)
    m_status.CHIP_SELECT = 1;

  for (auto& device : m_devices)
    device = EXIDevice_Create(system, EXI_DEVICE_NONE, m_channel_id, m_memcard_header_data);
}

CEXIChannel::~CEXIChannel()
{
  RemoveDevices();
}

u32 CEXIChannel::ReadStatus()
{
  // check if external device is present
  // pretty sure it is memcard only, not entirely sure
  if (m_channel_id == 2)
  {
    m_status.EXT = 0;
  }
  else
  {
    m_status.EXT = GetDevice(1)->IsPresent() ? 1 : 0;
  }

  return m_status.Hex;
}

void CEXIChannel::WriteStatus(Core::System& system, u32 val)
{
  UEXI_STATUS new_status(val);

  m_status.EXIINTMASK = new_status.EXIINTMASK;
  if (new_status.EXIINT)
    m_status.EXIINT = 0;

  m_status.TCINTMASK = new_status.TCINTMASK;
  if (new_status.TCINT)
    m_status.TCINT = 0;

  m_status.CLK = new_status.CLK;

  if (m_channel_id == 0 || m_channel_id == 1)
  {
    m_status.EXTINTMASK = new_status.EXTINTMASK;

    if (new_status.EXTINT)
      m_status.EXTINT = 0;
  }

  if (m_channel_id == 0)
    m_status.ROMDIS = new_status.ROMDIS;

  IEXIDevice* device = GetDevice(m_status.CHIP_SELECT ^ new_status.CHIP_SELECT);
  m_status.CHIP_SELECT = new_status.CHIP_SELECT;
  if (device != nullptr)
    device->SetCS(m_status.CHIP_SELECT);

  exi_update_interrupts(&system.GetExpansionInterface());
}

void CEXIChannel::WriteControl(u32 val)
{
  m_control.Hex = val;

  if (m_control.TSTART)
  {
    IEXIDevice* device = GetDevice(m_status.CHIP_SELECT);
    if (device == nullptr)
      return;

    if (m_control.DMA == 0)
    {
      // immediate data
      switch (m_control.RW)
      {
      case EXI_READ:
        m_imm_data = device->ImmRead(m_control.TLEN + 1);
        break;
      case EXI_WRITE:
        device->ImmWrite(m_imm_data, m_control.TLEN + 1);
        break;
      case EXI_READWRITE:
        device->ImmReadWrite(m_imm_data, m_control.TLEN + 1);
        break;
      default:
        DEBUG_ASSERT_MSG(EXPANSIONINTERFACE, 0, "EXI Imm: Unknown transfer type %u", m_control.RW);
      }
    }
    else
    {
      // DMA
      switch (m_control.RW)
      {
      case EXI_READ:
        device->DMARead(m_dma_memory_address, m_dma_length);
        break;
      case EXI_WRITE:
        device->DMAWrite(m_dma_memory_address, m_dma_length);
        break;
      default:
        DEBUG_ASSERT_MSG(EXPANSIONINTERFACE, 0, "EXI DMA: Unknown transfer type %u", m_control.RW);
      }
    }

    m_control.TSTART = 0;

    // Check if device needs specific timing, otherwise just complete transfer
    // immediately
    if (!device->UseDelayedTransferCompletion())
      SendTransferComplete();
  }
}

/* The MMIO's functions, the channel their context */
static u32 ReadStatusMMIO(Core::System*, uintptr_t ctx, u32)
{
  return reinterpret_cast<CEXIChannel*>(ctx)->ReadStatus();
}

static void WriteStatusMMIO(Core::System* system, uintptr_t ctx, u32, u32 val)
{
  reinterpret_cast<CEXIChannel*>(ctx)->WriteStatus(*system, val);
}

static void WriteControlMMIO(Core::System*, uintptr_t ctx, u32, u32 val)
{
  reinterpret_cast<CEXIChannel*>(ctx)->WriteControl(val);
}

void CEXIChannel::RegisterMMIO(mmio_mapping_t* mmio, u32 base)
{
  // Warning: the base is not aligned on a page boundary here. We can't use |
  // to select a register address, instead we need to use +.

  mmio_register32(mmio, base + EXI_STATUS,
                  mmio_complex_read32(ReadStatusMMIO, reinterpret_cast<uintptr_t>(this)),
                  mmio_complex_write32(WriteStatusMMIO, reinterpret_cast<uintptr_t>(this)));

  mmio_register32(mmio, base + EXI_DMA_ADDRESS,
                  mmio_direct_read32(&m_dma_memory_address, 0xFFFFFFFF),
                  mmio_direct_write32(&m_dma_memory_address, 0xFFFFFFFF));
  mmio_register32(mmio, base + EXI_DMA_LENGTH, mmio_direct_read32(&m_dma_length, 0xFFFFFFFF),
                  mmio_direct_write32(&m_dma_length, 0xFFFFFFFF));
  mmio_register32(mmio, base + EXI_DMA_CONTROL, mmio_direct_read32(&m_control.Hex, 0xFFFFFFFF),
                  mmio_complex_write32(WriteControlMMIO, reinterpret_cast<uintptr_t>(this)));

  mmio_register32(mmio, base + EXI_IMM_DATA, mmio_direct_read32(&m_imm_data, 0xFFFFFFFF),
                  mmio_direct_write32(&m_imm_data, 0xFFFFFFFF));
}

void CEXIChannel::SendTransferComplete()
{
  m_status.TCINT = 1;
  exi_update_interrupts(&m_system.GetExpansionInterface());
}

void CEXIChannel::RemoveDevices()
{
  for (auto& device : m_devices)
  {
    EXIDevice_Destroy(device);
    device = nullptr;
  }
  for (auto& device : m_ready_devices)
  {
    EXIDevice_Destroy(device);
    device = nullptr;
  }
}

static bool IsMemoryCard(exi_device_type_t type)
{
  return type == EXI_DEVICE_MEMORY_CARD || type == EXI_DEVICE_MEMORY_CARD_FOLDER;
}

// A state keeps no card's contents, so a memory card is always of the kind its slot is set to,
// whichever kind the state was made with: the game saves there.
static exi_device_type_t SlotMemoryCardType(u32 channel_id, exi_device_type_t type)
{
  exi_device_type_t set;
  if (!IsMemoryCard(type))
    return type;
  set = static_cast<exi_device_type_t>(config_get_int(&MAIN_EXI_DEVICE[channel_id]));
  return IsMemoryCard(set) ? set : type;
}

void CEXIChannel::AddDevice(exi_device_type_t device_type, const int device_num)
{
  AddDevice(TakeDevice(SlotMemoryCardType(m_channel_id, device_type), device_num), device_num);
}

IEXIDevice* CEXIChannel::TakeDevice(exi_device_type_t device_type, const int device_num)
{
  IEXIDevice* const device = m_ready_devices[device_num];

  if (!device || device->m_device_type != device_type)
    return EXIDevice_Create(m_system, device_type, m_channel_id, m_memcard_header_data);
  m_ready_devices[device_num] = nullptr;
  return device;
}

void CEXIChannel::AddDevice(IEXIDevice* device, const int device_num, bool notify_presence_changed)
{
  DEBUG_ASSERT(device_num < NUM_DEVICES);

  INFO_LOG(EXPANSIONINTERFACE,
           "Changing EXI channel %u, device %d to type %d (notify software: %s)", m_channel_id,
           device_num, static_cast<int>(device->m_device_type),
           notify_presence_changed ? "true" : "false");

  // Replace it with the new one. A memory card that is taken out is kept, to be put back as it is:
  // there is never a second one that would read or write the same files.
  IEXIDevice* const old_device = m_devices[device_num];
  if (old_device && IsMemoryCard(old_device->m_device_type) && !IsMemoryCard(device->m_device_type))
  {
    static_cast<CEXIMemoryCard*>(old_device)->TakeOut();
    EXIDevice_Destroy(m_ready_devices[device_num]);
    m_ready_devices[device_num] = old_device;
  }
  else
  {
    EXIDevice_Destroy(old_device);
  }
  m_devices[device_num] = device;

  if (notify_presence_changed)
  {
    // This means "device presence changed", software has to check
    // m_status.EXT to see if it is now present or not
    if (m_channel_id != 2)
    {
      m_status.EXTINT = 1;
      exi_update_interrupts(&m_system.GetExpansionInterface());
    }
  }
}

bool CEXIChannel::IsCausingInterrupt()
{
  if (m_channel_id != 2 && GetDevice(1)->IsInterruptSet())
    m_status.EXIINT = 1;  // Always check memcard slots
  else if (GetDevice(m_status.CHIP_SELECT))
    if (GetDevice(m_status.CHIP_SELECT)->IsInterruptSet())
      m_status.EXIINT = 1;

  if ((m_status.EXIINT & m_status.EXIINTMASK) || (m_status.TCINT & m_status.TCINTMASK) ||
      (m_status.EXTINT & m_status.EXTINTMASK))
  {
    return true;
  }
  else
  {
    return false;
  }
}

IEXIDevice* CEXIChannel::GetDevice(const u8 chip_select)
{
  switch (chip_select)
  {
  case 1:
    return m_devices[0];
  case 2:
    return m_devices[1];
  case 4:
    return m_devices[2];
  }
  return nullptr;
}

void CEXIChannel::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_status);
  POINTER_WRAP_DO(p, m_dma_memory_address);
  POINTER_WRAP_DO(p, m_dma_length);
  POINTER_WRAP_DO(p, m_control);
  POINTER_WRAP_DO(p, m_imm_data);

  // The header a state has is the one of the card in the slot, or taken out of it for now: a card
  // that has a file has the file's.
  IEXIDevice* card = m_devices[0];
  if (!IsMemoryCard(card->m_device_type))
    card = m_ready_devices[0];
  if (card && IsMemoryCard(card->m_device_type))
    static_cast<CEXIMemoryCard*>(card)->GetHeaderData(&m_memcard_header_data);

  const memcard_header_data_t old_header_data = m_memcard_header_data;
  POINTER_WRAP_DO(p, m_memcard_header_data);
  const bool other_card =
      std::memcmp(&old_header_data, &m_memcard_header_data, sizeof(old_header_data)) != 0;

  for (int device_index = 0; device_index < NUM_DEVICES; ++device_index)
  {
    IEXIDevice* const device = m_devices[device_index];
    exi_device_type_t type = device->m_device_type;
    POINTER_WRAP_DO(p, type);
    if (pointer_wrap_is_read(p))
      type = SlotMemoryCardType(m_channel_id, type);

    if (type == device->m_device_type)
    {
      device->DoState(p);
    }
    else
    {
      IEXIDevice* const save_device = TakeDevice(type, device_index);
      save_device->DoState(p);
      AddDevice(save_device, device_index, false);
    }

    if (IsMemoryCard(type) && other_card)
    {
      // We have loaded a savestate that has a memcard that is different to the virtual card that is
      // currently active. In order to prevent the game from recognizing this card as a 'different'
      // memory card and preventing saving on it, the card takes the loaded header data here, unless
      // it is a raw card that was written to.
      // We're intentionally calling ExpansionInterface::ChangeDevice() here instead of changing it
      // directly so we don't switch immediately but after a delay, as if changed in the GUI. This
      // should prevent games from assuming any stale data about the memory card, such as location
      // of the individual save blocks, which may be different on the reinitialized card.
      // Additionally, we immediately force the memory card to None so that any 'in-flight' writes
      // (if someone managed to savestate while saving...) don't happen to hit the card.
      // TODO: It might actually be enough to just switch to the card with the
      // notify_presence_changed flag set to true? Not sure how software behaves if the previous and
      // the new device type are identical in this case. I assume there is a reason we have this
      // grace period when switching in the GUI.
      AddDevice(EXI_DEVICE_NONE, device_index);
      RenewReadyCard(device_index);
      exi_change_device(&m_system.GetExpansionInterface(), m_channel_id, device_index, type,
                        CT_FROM_CPU);
    }
    else if (other_card)
    {
      // a state made while its card was out puts that one back
      RenewReadyCard(device_index);
    }
  }
}

void CEXIChannel::RenewReadyCard(const int device_num)
{
  IEXIDevice* const device = m_ready_devices[device_num];
  if (!device || !IsMemoryCard(device->m_device_type) ||
      static_cast<CEXIMemoryCard*>(device)->TakeHeader(m_memcard_header_data))
  {
    return;
  }
  // The card is made now, with the state: making it reads its files from the disk and builds the
  // whole card, which a second later would be the CPU thread stopping in the middle of a field for
  // it. The change then only puts it in. The old one is done with its files first.
  const exi_device_type_t type = device->m_device_type;
  EXIDevice_Destroy(device);
  m_ready_devices[device_num] =
      EXIDevice_Create(m_system, type, m_channel_id, m_memcard_header_data);
}

void CEXIChannel::SetEXIINT(bool exiint)
{
  m_status.EXIINT = !!exiint;
}
}  // namespace ExpansionInterface
