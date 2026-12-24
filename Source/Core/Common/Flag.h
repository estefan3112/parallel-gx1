/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FLAG_H
#define COMMON_FLAG_H

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_inline.h>

/* A flag set and read across threads. Zeroed it is clear; in C++ it is
 * zeroed when it is made. */
typedef struct common_flag
{
   retro_atomic_int_t val;
} common_flag_t;

static INLINE void common_flag_init(common_flag_t *flag, bool value)
{
   retro_atomic_int_init(&flag->val, value ? 1 : 0);
}

static INLINE void common_flag_set(common_flag_t *flag, bool value)
{
   retro_atomic_exchange_int(&flag->val, value ? 1 : 0);
}

static INLINE bool common_flag_is_set(common_flag_t *flag)
{
   return retro_atomic_load_seq_cst_int(&flag->val) != 0;
}

/* Sets it to value: true where it changed */
static INLINE bool common_flag_test_and_set(common_flag_t *flag, bool value)
{
   return retro_atomic_cas_int(&flag->val, value ? 0 : 1, value ? 1 : 0) != 0;
}

#endif
