/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ControllerInterface/CoreDeviceC.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static quiesce_t s_input_quiesce;

quiesce_t *ciface_input_quiesce(void)
{
   return &s_input_quiesce;
}

void ciface_device_init(ciface_device_t *device, const ciface_device_ops_t *ops, const char *name,
                        const char *source)
{
   memset(device, 0, sizeof(*device));
   device->ops = ops;
   device->name = name;
   device->source = source;
   retro_atomic_store_relaxed_int(&device->refs, 1);
}

void ciface_device_deinit(ciface_device_t *device)
{
   free(device->inputs);
   free(device->outputs);
   device->inputs = NULL;
   device->outputs = NULL;
}

void ciface_device_release(ciface_device_t *device)
{
   if (retro_atomic_fetch_sub_int(&device->refs, 1) != 1)
      return;
   ciface_device_deinit(device);
   device->ops->destroy(device);
}

/* control at the end of the list of *count, growing it from first */
static void control_list_add(ciface_control_t ***list, int *count, int *cap, int first,
                             ciface_control_t *control)
{
   if (*count == *cap)
   {
      const int grown_cap = *cap ? *cap * 2 : first;
      ciface_control_t **const grown =
            (ciface_control_t **)realloc(*list, grown_cap * sizeof(*grown));
      if (!grown)
         abort();
      *list = grown;
      *cap = grown_cap;
   }
   (*list)[(*count)++] = control;
}

void ciface_device_add_input(ciface_device_t *device, ciface_control_t *input)
{
   control_list_add(&device->inputs, &device->num_inputs, &device->cap_inputs, 32, input);
}

void ciface_device_add_output(ciface_device_t *device, ciface_control_t *output)
{
   control_list_add(&device->outputs, &device->num_outputs, &device->cap_outputs, 4, output);
}

static ciface_control_t *control_list_find(ciface_control_t *const *list, int count,
                                           const char *name)
{
   int i;
   for (i = 0; i < count; i++)
   {
      if (!strcmp(list[i]->name, name))
         return list[i];
   }
   return NULL;
}

ciface_control_t *ciface_device_find_input(const ciface_device_t *device, const char *name)
{
   return control_list_find(device->inputs, device->num_inputs, name);
}

ciface_control_t *ciface_device_find_output(const ciface_device_t *device, const char *name)
{
   return control_list_find(device->outputs, device->num_outputs, name);
}

void ciface_qualifier_init(ciface_device_qualifier_t *qualifier)
{
   qualifier->source[0] = '\0';
   qualifier->cid = -1;
   qualifier->name[0] = '\0';
}

size_t ciface_qualifier_to_string(const ciface_device_qualifier_t *qualifier, char *buf,
                                  size_t size)
{
   int len;
   if (!qualifier->source[0] && qualifier->cid < 0 && !qualifier->name[0])
   {
      if (size)
         buf[0] = '\0';
      return 0;
   }
   if (qualifier->cid > -1)
      len = snprintf(buf, size, "%s/%d/%s", qualifier->source, qualifier->cid, qualifier->name);
   else
      len = snprintf(buf, size, "%s//%s", qualifier->source, qualifier->name);
   return len > 0 ? (size_t)len : 0;
}

/* The len characters of text, terminated, as much as fits in the buffer of size characters */
static void assign_text(char *buffer, size_t size, const char *text, size_t len)
{
   if (len >= size)
      len = size - 1;
   memcpy(buffer, text, len);
   buffer[len] = '\0';
}

void ciface_qualifier_from_string(ciface_device_qualifier_t *qualifier, const char *str, size_t len)
{
   const char *const end = str + len;
   const char *first;
   const char *second;
   const char *p;
   unsigned value = 0;
   bool negative = false;

   /* "source/cid/name"; the name may itself contain '/' */
   first = (const char *)memchr(str, '/', len);
   assign_text(qualifier->source, sizeof(qualifier->source), str,
               first ? (size_t)(first - str) : len);
   qualifier->cid = -1;
   qualifier->name[0] = '\0';
   if (!first)
      return;
   second = (const char *)memchr(first + 1, '/', (size_t)(end - first - 1));
   if (!second)
      second = end;

   /* the cid as atoi reads it: after whitespace, a sign, then the digits */
   p = first + 1;
   while (p < second && (*p == ' ' || (*p >= '\t' && *p <= '\r')))
      p++;
   if (p < second && (*p == '+' || *p == '-'))
      negative = *p++ == '-';
   while (p < second && *p >= '0' && *p <= '9')
      value = value * 10 + (unsigned)(*p++ - '0');
   qualifier->cid = (int)(negative ? 0u - value : value);

   if (second != end)
      assign_text(qualifier->name, sizeof(qualifier->name), second + 1, (size_t)(end - second - 1));
}

void ciface_qualifier_from_device(ciface_device_qualifier_t *qualifier,
                                  const ciface_device_t *device)
{
   assign_text(qualifier->name, sizeof(qualifier->name), device->name, strlen(device->name));
   qualifier->cid = device->id;
   assign_text(qualifier->source, sizeof(qualifier->source), device->source,
               strlen(device->source));
}

bool ciface_qualifier_matches(const ciface_device_qualifier_t *qualifier,
                              const ciface_device_t *device)
{
   return device->id == qualifier->cid && !strcmp(device->name, qualifier->name) &&
          !strcmp(device->source, qualifier->source);
}

bool ciface_qualifier_equals(const ciface_device_qualifier_t *a, const ciface_device_qualifier_t *b)
{
   return a->cid == b->cid && !strcmp(a->name, b->name) && !strcmp(a->source, b->source);
}
