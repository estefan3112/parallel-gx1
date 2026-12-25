/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_AR_DECRYPT_H
#define CORE_AR_DECRYPT_H

#include <stddef.h>

#include <retro_common_api.h>

#include "Core/ActionReplay.h"

RETRO_BEGIN_DECLS

/* An encrypted line's characters, without the dashes */
#define AR_ENCRYPTED_LINE_SIZE 13

/* The encrypted lines of a code, one right after the other, decrypted behind the code's lines */
void ar_decrypt_code(const char *encrypted_lines, size_t count, ar_code_t *code);

RETRO_END_DECLS

#endif
