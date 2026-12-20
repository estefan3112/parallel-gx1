/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/StringUtil.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/shiftjis.h>

#ifdef _WIN32
#include <windows.h>
#include <locale.h>
#else
#include <locale.h>
#endif

#include "Common/Logging/LogC.h"

#if !defined(_WIN32) && !defined(ANDROID) && !defined(__HAIKU__) && !defined(__OpenBSD__) && \
    !defined(__NetBSD__)
#define STRING_HAVE_USELOCALE
#if defined(__APPLE__)
#include <xlocale.h>
#endif

/* Made once: two threads that both make it leak one locale between them */
static locale_t s_c_locale;

static locale_t string_c_locale(void)
{
   if (!s_c_locale)
      s_c_locale = newlocale(LC_ALL_MASK, "C", NULL);
   return s_c_locale;
}
#endif

#define UNICODE_REPLACEMENT_CHARACTER 0xfffdu
#define UNICODE_LAST_CODE_POINT       0x10ffffu
#define UNICODE_HIGH_SURROGATE        0xd800u
#define UNICODE_LOW_SURROGATE         0xdc00u
#define SURROGATE_VALUE_MASK          0x3ffu

static const char s_hex_digits[] = "0123456789abcdef";

/* Appends a character to text, when there is room for it and a terminator */
#define LOG_TEXT_PUT(text, length, c) \
   do \
   { \
      if ((length) < COMMON_LOG_TEXT_SIZE - 1) \
         (text).str[(length)++] = (char)(c); \
   } while (0)

common_log_text_t common_hex_dump(const uint8_t *data, size_t size)
{
   common_log_text_t text;
   size_t length = 0;
   size_t row_start;

   for (row_start = 0; row_start < size && length < COMMON_LOG_TEXT_SIZE - 1; row_start += 16)
   {
      char offset[16];
      size_t i;

      snprintf(offset, sizeof(offset), "%06x: ", (unsigned)row_start);
      for (i = 0; offset[i]; i++)
         LOG_TEXT_PUT(text, length, offset[i]);

      for (i = 0; i < 16; ++i)
      {
         if (row_start + i < size)
         {
            LOG_TEXT_PUT(text, length, s_hex_digits[data[row_start + i] >> 4]);
            LOG_TEXT_PUT(text, length, s_hex_digits[data[row_start + i] & 0xf]);
            LOG_TEXT_PUT(text, length, ' ');
         }
         else
         {
            LOG_TEXT_PUT(text, length, ' ');
            LOG_TEXT_PUT(text, length, ' ');
            LOG_TEXT_PUT(text, length, ' ');
         }
      }

      LOG_TEXT_PUT(text, length, ' ');

      for (i = 0; i < 16 && row_start + i < size; ++i)
      {
         const char c = (char)data[row_start + i];
         LOG_TEXT_PUT(text, length, common_char_is_printable(c) ? c : '.');
      }

      LOG_TEXT_PUT(text, length, '\n');
   }
   text.str[length] = '\0';
   return text;
}

common_log_text_t common_array_to_string(const uint8_t *data, uint32_t size, int line_len,
                                         bool spaces)
{
   common_log_text_t text;
   size_t length = 0;
   int line      = 0;

   for (; size != 0 && length < COMMON_LOG_TEXT_SIZE - 1; ++data, --size)
   {
      LOG_TEXT_PUT(text, length, s_hex_digits[*data >> 4]);
      LOG_TEXT_PUT(text, length, s_hex_digits[*data & 0xf]);
      if (line_len == ++line)
      {
         LOG_TEXT_PUT(text, length, '\n');
         line = 0;
      }
      else if (spaces)
         LOG_TEXT_PUT(text, length, ' ');
   }
   text.str[length] = '\0';
   return text;
}

common_log_text_t common_bytes_to_hex_string(const uint8_t *bytes, size_t size)
{
   common_log_text_t text;
   size_t length = 0;
   size_t i;

   for (i = 0; i < size && length < COMMON_LOG_TEXT_SIZE - 1; i++)
   {
      LOG_TEXT_PUT(text, length, s_hex_digits[bytes[i] >> 4]);
      LOG_TEXT_PUT(text, length, s_hex_digits[bytes[i] & 0xf]);
   }
   text.str[length] = '\0';
   return text;
}

common_log_text_t common_sjis_to_utf8_text(const char *in, size_t length)
{
   common_log_text_t text;

   text.str[sjis_to_utf8(text.str, sizeof(text.str), in, length)] = '\0';
   return text;
}

bool common_string_format_v(char *out, size_t size, const char *format, va_list args)
{
   int written_count;
#ifdef _WIN32
   /* You would think *printf are simple, right? Iterate on each character, if it's a format
    * specifier handle it properly, etc.
    *
    * Nooooo. Not according to the C standard.
    *
    * According to the C99 standard (7.19.6.1 "The fprintf function")
    *     The format shall be a multibyte character sequence
    *
    * Because some character encodings might have '%' signs in the middle of a multibyte
    * sequence (SJIS for example only specifies that the first byte of a 2 byte sequence is
    * "high", the second byte can be anything), printf functions have to decode the multibyte
    * sequences and try their best to not screw up.
    *
    * Unfortunately, on Windows, the locale for most languages is not UTF-8 as we would need.
    * Notably, for zh_TW, Windows chooses EUC-CN as the locale, and completely fails when
    * trying to decode UTF-8 as EUC-CN.
    *
    * On the other hand, the fix is simple: because we use UTF-8, no such multibyte handling
    * is required as we can simply assume that no '%' char will be present in the middle of a
    * multibyte sequence.
    *
    * This is why we look up the default C locale here and use _vsnprintf_l. */
   static _locale_t c_locale = NULL;
   if (!c_locale)
      c_locale = _create_locale(LC_ALL, "C");
   written_count = _vsnprintf_l(out, size, format, c_locale, args);
#else
#ifdef STRING_HAVE_USELOCALE
   locale_t previous_locale = uselocale(string_c_locale());
#endif
   written_count = vsnprintf(out, size, format, args);
#ifdef STRING_HAVE_USELOCALE
   uselocale(previous_locale);
#endif
#endif

   if (written_count > 0 && (size_t)written_count < size)
   {
      out[written_count] = '\0';
      return true;
   }

   out[size - 1] = '\0';
   return false;
}

bool common_string_format(char *out, size_t size, const char *format, ...)
{
   va_list args;
   bool formatted;

   va_start(args, format);
   formatted = common_string_format_v(out, size, format, args);
   va_end(args);
   return formatted;
}

char *common_string_format_alloc(const char *format, ...)
{
   va_list args;
   va_list copy;
   char *text;
   int length;
#ifdef STRING_HAVE_USELOCALE
   locale_t previous_locale = uselocale(string_c_locale());
#endif

   va_start(args, format);
   va_copy(copy, args);
   length = vsnprintf(NULL, 0, format, copy);
   va_end(copy);
   if (length < 0)
      length = 0;
   text = (char*)malloc((size_t)length + 1);
   if (text)
   {
      text[0] = '\0';
      if (length > 0)
         vsnprintf(text, (size_t)length + 1, format, args);
   }
   va_end(args);

#ifdef STRING_HAVE_USELOCALE
   uselocale(previous_locale);
#endif
   return text;
}

common_log_text_t common_wchar_to_utf8_text(const wchar_t *in)
{
   common_log_text_t text;

   common_wchar_to_utf8(text.str, sizeof(text.str), in, wcslen(in));
   return text;
}

void common_string_to_lower(char *str, size_t length)
{
   size_t i;

   for (i = 0; i < length; i++)
      str[i] = common_char_to_lower(str[i]);
}

bool common_string_case_equals(const char *a, size_t a_length, const char *b, size_t b_length)
{
   size_t i;

   if (a_length != b_length)
      return false;
   for (i = 0; i < a_length; i++)
   {
      if (common_char_to_lower(a[i]) != common_char_to_lower(b[i]))
         return false;
   }
   return true;
}

static bool string_is_whitespace(char c)
{
   return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

const char *common_string_strip_whitespace(const char *str, size_t *length)
{
   const char *end = str + *length;

   while (str != end && string_is_whitespace(*str))
      str++;
   while (end != str && string_is_whitespace(end[-1]))
      end--;
   *length = (size_t)(end - str);
   return str;
}

bool common_string_split_next(const char *str, size_t length, char delim, size_t *pos,
                              const char **piece, size_t *piece_length)
{
   const size_t start = *pos;
   const char *found;

   if (start >= length)
      return false;
   found         = (const char*)memchr(str + start, delim, length - start);
   *piece        = str + start;
   *piece_length = found ? (size_t)(found - (str + start)) : length - start;
   *pos          = start + *piece_length + 1;
   return true;
}

size_t common_string_split_in_place(char *str, size_t length, char delim, char **pieces,
                                    size_t max_pieces)
{
   const char *piece;
   size_t piece_length;
   size_t pos   = 0;
   size_t count = 0;

   while (common_string_split_next(str, length, delim, &pos, &piece, &piece_length))
   {
      /* the delim, or the terminator the text has already */
      str[(piece - str) + piece_length] = '\0';
      if (count < max_pieces)
         pieces[count] = str + (piece - str);
      count++;
   }
   return count;
}

bool common_path_split(const char *path, size_t length, size_t *dir_end, size_t *name_end)
{
   size_t dir  = length;
   size_t name = length;

   if (length == 0)
      return false;

   /* Windows needs the : included for something like just "C:" to be considered a
    * directory */
   while (dir != 0 && path[dir - 1] != '/'
#ifdef _WIN32
          && path[dir - 1] != ':'
#endif
         )
      dir--;

   /* the last '.', when it is in the name */
   while (name != dir && path[name - 1] != '.')
      name--;
   name = name == dir ? length : name - 1;

   if (dir_end)
      *dir_end = dir;
   if (name_end)
      *name_end = name;
   return true;
}

void common_path_unify_separators(char *path, size_t length)
{
#ifdef _WIN32
   size_t i;

   for (i = 0; i < length; i++)
   {
      if (path[i] == '\\')
         path[i] = '/';
   }
#else
   (void)path;
   (void)length;
#endif
}

/* The UTF-8 form of a code point at ptr, which has room for 4 bytes: its length */
static size_t string_utf8_encode(uint32_t code_point, char *ptr)
{
   size_t count;
   size_t i;

   if (code_point < 0x80u)
   {
      *ptr = (char)code_point;
      return 1;
   }

   if (code_point < 0x800u)
      count = 2;
   else if (code_point < 0x10000u)
      count = 3;
   else if (code_point <= UNICODE_LAST_CODE_POINT)
      count = 4;
   else
   {
      code_point = UNICODE_REPLACEMENT_CHARACTER;
      count      = 3;
   }

   *ptr = (char)((0xf0u << (4 - count)) | (code_point >> (6 * (count - 1))));
   for (i = count - 1; i != 0; --i)
   {
      ptr[i]       = (char)(0x80u | (code_point & 0x3fu));
      code_point >>= 6;
   }
   return count;
}

static bool string_is_surrogate(uint32_t code_point)
{
   return (code_point & 0xf800u) == UNICODE_HIGH_SURROGATE;
}

/* Appends a code point to the length characters at out, when it fits with a terminator */
static bool string_utf8_append(char *out, size_t out_size, size_t *length, uint32_t code_point)
{
   char sequence[4];
   const size_t count = string_utf8_encode(code_point, sequence);

   if (*length + count >= out_size)
      return false;
   memcpy(out + *length, sequence, count);
   *length += count;
   return true;
}

size_t common_utf16_to_utf8(char *out, size_t out_size, const uint16_t *in, size_t in_length)
{
   const uint16_t *const end = in + in_length;
   size_t length             = 0;

   if (out_size == 0)
      return 0;

   while (in != end)
   {
      uint32_t code_point = *in++;

      if (string_is_surrogate(code_point))
      {
         /* An unexpected low surrogate, a high surrogate at the end of the data or one not
          * followed by a low surrogate are not characters */
         if (code_point >= UNICODE_LOW_SURROGATE || in == end ||
             (*in & (uint16_t)~SURROGATE_VALUE_MASK) != UNICODE_LOW_SURROGATE)
            code_point = UNICODE_REPLACEMENT_CHARACTER;
         else
            code_point = ((code_point & SURROGATE_VALUE_MASK) << 10) +
                         (uint32_t)(*in++ & SURROGATE_VALUE_MASK) + 0x10000u;
      }

      if (!string_utf8_append(out, out_size, &length, code_point))
         break;
   }
   out[length] = '\0';
   return length;
}

#ifdef _WIN32
size_t common_wchar_to_utf8(char *out, size_t out_size, const wchar_t *in, size_t in_length)
{
   int size;

   if (out_size == 0)
      return 0;
   out[0] = '\0';
   /* "If cchWideChar [input buffer size] is set to 0, the function fails." -MSDN */
   if (in_length == 0)
      return 0;

   size = WideCharToMultiByte(CP_UTF8, 0, in, (int)in_length, out, (int)(out_size - 1), NULL,
                              NULL);
   if (size <= 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "WideCharToMultiByte Error: %" PRIu64, (uint64_t)GetLastError());
      return 0;
   }
   out[size] = '\0';
   return (size_t)size;
}

size_t common_utf8_to_wchar(wchar_t *out, size_t out_size, const char *in, size_t in_length)
{
   int size;

   if (out_size == 0)
      return 0;
   out[0] = L'\0';
   if (in_length == 0)
      return 0;

   size = MultiByteToWideChar(CP_UTF8, 0, in, (int)in_length, out, (int)(out_size - 1));
   if (size <= 0)
      return 0;
   out[size] = L'\0';
   return (size_t)size;
}
#else
size_t common_wchar_to_utf8(char *out, size_t out_size, const wchar_t *in, size_t in_length)
{
   /* wchar_t outside Windows: UTF-32 in host order. */
   const wchar_t *const end = in + in_length;
   size_t length            = 0;

   if (out_size == 0)
      return 0;

   while (in != end)
   {
      uint32_t code_point = (uint32_t)*in++;

      if (code_point > UNICODE_LAST_CODE_POINT || string_is_surrogate(code_point))
         code_point = UNICODE_REPLACEMENT_CHARACTER;
      if (!string_utf8_append(out, out_size, &length, code_point))
         break;
   }
   out[length] = '\0';
   return length;
}
#endif
