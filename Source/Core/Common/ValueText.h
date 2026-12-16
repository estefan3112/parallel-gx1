/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_VALUE_TEXT_H
#define COMMON_VALUE_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Values as settings keep them in text, the same whatever the host's locale is.
 *
 * The parse forms read the whole of a terminated string; they return false, and leave the
 * output alone, for anything else. */

/* "true" or "false" in any case, or a number that is 1 or 0 */
bool common_value_parse_bool(const char *str, bool *output);
/* A number as strtoll/strtoull read it with base 0 (or the base given): decimal, 0x hex, 0
 * octal; within min and max. The unsigned form takes what strtoull takes, a '-' included. */
bool common_value_parse_signed(const char *str, int base, int64_t min, int64_t max,
                               int64_t *output);
bool common_value_parse_unsigned(const char *str, int base, uint64_t max, uint64_t *output);
/* A decimal number with '.' or ',' as the decimal separator */
bool common_value_parse_float(const char *str, float *output);
bool common_value_parse_double(const char *str, double *output);

/* The format forms write a terminated string into out, which has room for size characters;
 * COMMON_VALUE_TEXT_SIZE is enough for any of them. */
#define COMMON_VALUE_TEXT_SIZE 32

/* "True" or "False" */
void common_value_format_bool(char *out, size_t size, bool value);
/* decimal */
void common_value_format_signed(char *out, size_t size, int64_t value);
/* hex, "0x" and the digits of the type: 4 for 16 bits, 8 for 32, 16 for 64 */
void common_value_format_u16(char *out, size_t size, uint16_t value);
void common_value_format_u32(char *out, size_t size, uint32_t value);
void common_value_format_u64(char *out, size_t size, uint64_t value);
/* The shortest decimal form that reads back as the same value, always with a decimal point */
void common_value_format_float(char *out, size_t size, float value);
void common_value_format_double(char *out, size_t size, double value);

#ifdef __cplusplus
}
#endif

#endif
