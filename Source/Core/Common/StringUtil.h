/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_STRING_UTIL_H
#define COMMON_STRING_UTIL_H

#if defined(__MINGW32__)
/* for __MINGW_PRINTF_FORMAT */
#include <stdio.h>
#endif

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include <boolean.h>
#include <retro_inline.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The longest text one log message shows */
#define COMMON_LOG_TEXT_SIZE 1024

/* Text for a log message, returned by value: C++ callers can pass .str on within the same
 * full-expression; C callers keep the struct in a local first. What does not fit is cut, as
 * the log would cut it. */
typedef struct common_log_text
{
   char str[COMMON_LOG_TEXT_SIZE];
} common_log_text_t;

/* printf into out, which has room for size characters, in the C locale whatever the frontend
 * set: for text that is stored. False, with out cut and terminated, when the text is empty or
 * does not fit. */
bool common_string_format_v(char *out, size_t size, const char *format, va_list args);
bool common_string_format(char *out, size_t size, const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 3, 4)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 3, 4)))
#endif
   ;

/* printf into memory from malloc, for text of any length, in the C locale where the host can
 * switch to it for one call. NULL when there is no memory. */
char *common_string_format_alloc(const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 1, 2)))
#endif
   ;

/* A hexdump-like representation of a binary data blob: 16 bytes a line, each with its offset
 * and its printable characters */
common_log_text_t common_hex_dump(const uint8_t *data, size_t size);
/* The bytes in hex, line_len of them a line (never a new line for 0 or less), with a space
 * between them when spaces is set */
common_log_text_t common_array_to_string(const uint8_t *data, uint32_t size, int line_len,
                                         bool spaces);
/* The bytes in hex, with nothing between them */
common_log_text_t common_bytes_to_hex_string(const uint8_t *bytes, size_t size);
/* Shift-JIS text as UTF-8 */
common_log_text_t common_sjis_to_utf8_text(const char *text, size_t length);

/* A terminated string of the host's wide characters as UTF-8 */
common_log_text_t common_wchar_to_utf8_text(const wchar_t *text);

/* The characters of the C locale, whatever the frontend set */
static INLINE bool common_char_is_printable(char c)
{
   return c >= 0x20 && c <= 0x7e;
}

static INLINE bool common_char_is_upper(char c)
{
   return c >= 'A' && c <= 'Z';
}

static INLINE bool common_char_is_alnum(char c)
{
   return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static INLINE bool common_char_is_xdigit(char c)
{
   return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

static INLINE char common_char_to_lower(char c)
{
   return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static INLINE char common_char_to_upper(char c)
{
   return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

void common_string_to_lower(char *str, size_t length);
bool common_string_case_equals(const char *a, size_t a_length, const char *b, size_t b_length);

/* The length characters at str without the spaces, tabs and line ends around them: where
 * they start, with *length made their count */
const char *common_string_strip_whitespace(const char *str, size_t *length);

/* The pieces of the length characters at str that delim separates, one a call: *pos is 0
 * before the first call. A piece may be empty, but none follows a delim that ends the text.
 * False when there are no more. */
bool common_string_split_next(const char *str, size_t length, char delim, size_t *pos,
                              const char **piece, size_t *piece_length);
/* The same pieces, each terminated where its delim was: the first max_pieces of them are
 * stored in pieces. Returns how many there are in all. */
size_t common_string_split_in_place(char *str, size_t length, char delim, char **pieces,
                                    size_t max_pieces);

/* "C:/Windows/winhelp.exe" is "C:/Windows/", "winhelp" and ".exe": the directory is the first
 * *dir_end characters, the name goes on to *name_end, and the extension is the rest. Either
 * may be NULL. This requires forward slashes to be used for the path separators, even on
 * Windows. False for an empty path. */
bool common_path_split(const char *path, size_t length, size_t *dir_end, size_t *name_end);

/* Converts the path separators of a path into forward slashes on Windows, which is assumed to
 * be true for paths at various places in the codebase. */
void common_path_unify_separators(char *path, size_t length);

/* UTF-16 as UTF-8, each invalid sequence as a replacement character: writes up to out_size
 * with the terminator (3 * in_length + 1 always fits), and returns the length written. */
size_t common_utf16_to_utf8(char *out, size_t out_size, const uint16_t *in, size_t in_length);
/* The same for the host's wide characters (4 * in_length + 1 always fits) */
size_t common_wchar_to_utf8(char *out, size_t out_size, const wchar_t *in, size_t in_length);
#ifdef _WIN32
/* UTF-8 as wide characters: writes up to out_size of them with the terminator (in_length + 1
 * always fits), and returns the count written; 0 when the text is not UTF-8. */
size_t common_utf8_to_wchar(wchar_t *out, size_t out_size, const char *in, size_t in_length);
#endif

#ifdef __cplusplus
}
#endif

#endif
