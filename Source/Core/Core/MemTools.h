/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_MEM_TOOLS_H
#define CORE_MEM_TOOLS_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The handler of the host's faults, which gives a JIT those of its code (jiti_handle_fault) */
void emm_install_exception_handler(void);
void emm_uninstall_exception_handler(void);
bool emm_is_exception_handler_supported(void);

RETRO_END_DECLS

#endif
