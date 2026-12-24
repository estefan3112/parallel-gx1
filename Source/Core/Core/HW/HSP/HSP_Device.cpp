// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HSP/HSP_Device.h"

#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/HSP/HSP.h"

/* The port's host (HSP_Device.h, HSP.h) */
int hsp_host_configured_device(void)
{
  return config_get_int(&MAIN_HSP_DEVICE);
}

uint32_t hsp_host_aram_expansion_size(void)
{
  return config_get_uint(&MAIN_ARAM_EXPANSION_SIZE);
}

void hsp_do_state(hsp_t* hsp, pointer_wrap_t* p)
{
  const int current_type = hsp->device->type;
  int state_type = current_type;
  POINTER_WRAP_DO(p, state_type);

  // If the type doesn't match, switch to the right device type
  if (state_type != current_type)
    hsp_set_device(hsp, state_type);

  switch (hsp->device->type)
  {
  case HSP_DEVICE_ARAM_EXPANSION:
  {
    u32 size;
    u8* const ptr = hsp_aram_expansion_memory(hsp->device, &size);
    pointer_wrap_do(p, ptr, size);
    break;
  }
  case HSP_DEVICE_GBPLAYER:
    hsp_gbplayer_do_state(hsp->device, p);
    break;
  default:
    break;
  }
}
