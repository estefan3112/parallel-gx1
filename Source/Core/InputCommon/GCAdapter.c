/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/GCAdapter.h"

void gc_adapter_init(void)
{
}

void gc_adapter_shutdown(void)
{
}

void gc_adapter_reset_rumble(void)
{
}

void gc_adapter_output(int chan, uint8_t rumble_command)
{
   (void)chan;
   (void)rumble_command;
}

bool gc_adapter_device_connected(int chan)
{
   (void)chan;
   return false;
}

void gc_adapter_reset_device_type(int chan)
{
   (void)chan;
}
