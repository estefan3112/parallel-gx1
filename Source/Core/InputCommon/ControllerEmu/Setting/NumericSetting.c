/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Common/ValueText.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"

/* ---- Bits ---- */

static int64_t double_to_bits(double value)
{
   int64_t bits;
   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

static double bits_to_double(int64_t bits)
{
   double value;
   memcpy(&value, &bits, sizeof(value));
   return value;
}

/* ---- Setting values ---- */

void cemu_setting_value_init(cemu_setting_value_t *value)
{
   retro_atomic_store_relaxed_64(&value->value, 0);
   control_ref_init(&value->input, CONTROL_REF_INPUT);
}

void cemu_setting_value_deinit(cemu_setting_value_t *value)
{
   control_ref_deinit(&value->input);
}

bool cemu_setting_is_simple(const cemu_setting_value_t *value)
{
   return !control_ref_has_expression(&value->input);
}

/* Only dynamic values are updated, and only with the input gate open: otherwise every setting
 * would change to 0 when window focus is lost, which is very undesirable for things like battery
 * level or the attached extension. */
static bool reads_expression(const cemu_setting_value_t *value)
{
   return !cemu_setting_is_simple(value) && control_ref_get_input_gate();
}

double cemu_setting_get_double(cemu_setting_value_t *value)
{
   if (reads_expression(value))
      retro_atomic_store_relaxed_64(&value->value,
                                    double_to_bits(control_ref_state(&value->input, 0)));
   return bits_to_double(retro_atomic_load_relaxed_64(&value->value));
}

int cemu_setting_get_int(cemu_setting_value_t *value)
{
   if (reads_expression(value))
      retro_atomic_store_relaxed_64(&value->value,
                                    (int)lround(control_ref_state(&value->input, 0)));
   return (int)retro_atomic_load_relaxed_64(&value->value);
}

bool cemu_setting_get_bool(cemu_setting_value_t *value)
{
   if (reads_expression(value))
      retro_atomic_store_relaxed_64(&value->value,
                                    lround(control_ref_state(&value->input, 0)) > 0 ? 1 : 0);
   return retro_atomic_load_relaxed_64(&value->value) != 0;
}

/* ---- Expressions in ini files ---- */

void cemu_load_expression(const struct ini_section *section, const char *key, control_ref_t *ref)
{
   const char *const found = ini_section_get(section, key, strlen(key));
   if (found)
      control_ref_set_expression(ref, found, strlen(found));
   else
      control_ref_set_expression(ref, "", 0);
}

void cemu_save_expression(struct ini_section *section, const char *key, const control_ref_t *ref,
                          const char *default_value)
{
   char *const expression = control_ref_copy_expression(ref);
   const char *value = "";
   size_t length = 0;
   if (expression)
   {
      /* Line breaks can't be saved in a single line config; restoring them is too complicated. */
      char *c;
      for (c = expression; *c; c++)
      {
         if (*c == '\r' || *c == '\n')
            *c = ' ';
      }
      value = expression;
      length = (size_t)(c - expression);
   }
   if (strcmp(value, default_value))
      ini_section_set(section, key, strlen(key), value, length);
   else
      ini_section_delete(section, key, strlen(key));
   free(expression);
}

/* ---- Numeric settings ---- */

double cemu_numeric_setting_cached(const cemu_numeric_setting_t *setting)
{
   const int64_t bits = retro_atomic_load_relaxed_64(&setting->value->value);
   switch (setting->type)
   {
      case CEMU_SETTING_INT:
         return (int)bits;
      case CEMU_SETTING_BOOL:
         return bits != 0 ? 1 : 0;
      default:
         return bits_to_double(bits);
   }
}

void cemu_numeric_setting_set_value(cemu_numeric_setting_t *setting, double value)
{
   int64_t bits;
   switch (setting->type)
   {
      case CEMU_SETTING_INT:
         bits = (int)value;
         break;
      case CEMU_SETTING_BOOL:
         bits = value != 0 ? 1 : 0;
         break;
      default:
         bits = double_to_bits(value);
         break;
   }
   retro_atomic_store_relaxed_64(&setting->value->value, bits);

   /* Clear the expression to use our new "simple" value. */
   control_ref_set_expression(&setting->value->input, "", 0);
}

void cemu_numeric_setting_init(cemu_numeric_setting_t *setting, cemu_setting_value_t *value,
                               enum cemu_setting_type type, const char *ini_name,
                               double default_value)
{
   setting->value = value;
   setting->ini_name = ini_name;
   setting->type = (uint8_t)type;
   /* An int's or a bool's default kept as the setting keeps it */
   setting->default_value = type == CEMU_SETTING_INT    ? (double)(int)default_value
                            : type == CEMU_SETTING_BOOL ? (default_value != 0 ? 1 : 0)
                                                        : default_value;
   cemu_numeric_setting_set_value(setting, setting->default_value);
}

void cemu_numeric_setting_simplify(cemu_numeric_setting_t *setting)
{
   char *const expression = control_ref_copy_expression(&setting->value->input);
   /* The expression without the whitespace around it; none reads as empty text */
   char empty[1] = {'\0'};
   char *text = expression ? expression : empty;
   char *end = text + strlen(text);
   while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
      text++;
   while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
      end--;
   *end = '\0';
   switch (setting->type)
   {
      case CEMU_SETTING_INT:
      {
         int64_t value;
         if (common_value_parse_signed(text, 0, INT_MIN, INT_MAX, &value))
            cemu_numeric_setting_set_value(setting, (double)(int)value);
         break;
      }
      case CEMU_SETTING_BOOL:
      {
         bool value;
         if (common_value_parse_bool(text, &value))
            cemu_numeric_setting_set_value(setting, value ? 1 : 0);
         break;
      }
      default:
      {
         double value;
         if (common_value_parse_double(text, &value))
            cemu_numeric_setting_set_value(setting, value);
         break;
      }
   }
   free(expression);
}

void cemu_numeric_setting_load(cemu_numeric_setting_t *setting, const struct ini_section *section,
                               const char *group_name)
{
   char key[256];
   const char *found = NULL;
   if (ini_join_key(key, sizeof(key), group_name, setting->ini_name, ""))
      found = ini_section_get(section, key, strlen(key));
   if (found)
   {
      control_ref_set_expression(&setting->value->input, found, strlen(found));
      cemu_numeric_setting_simplify(setting);
   }
   else
      cemu_numeric_setting_set_value(setting, setting->default_value);
}

void cemu_numeric_setting_save(const cemu_numeric_setting_t *setting, struct ini_section *section,
                               const char *group_name)
{
   char key[256];
   double value;
   if (!ini_join_key(key, sizeof(key), group_name, setting->ini_name, ""))
      return;
   if (!cemu_setting_is_simple(setting->value))
   {
      cemu_save_expression(section, key, &setting->value->input, "");
      return;
   }
   value = cemu_numeric_setting_cached(setting);
   switch (setting->type)
   {
      case CEMU_SETTING_INT:
         if ((int)value != (int)setting->default_value)
            ini_section_set_int(section, key, (int)value);
         else
            ini_section_delete(section, key, strlen(key));
         break;
      case CEMU_SETTING_BOOL:
         if ((value != 0) != (setting->default_value != 0))
            ini_section_set_bool(section, key, value != 0);
         else
            ini_section_delete(section, key, strlen(key));
         break;
      default:
         if (value != setting->default_value)
            ini_section_set_double(section, key, value);
         else
            ini_section_delete(section, key, strlen(key));
         break;
   }
}
