/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_DIT_DATA_H
#define INPUTCOMMON_DIT_DATA_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/ImageOperations.h"

RETRO_BEGIN_DECLS

/* One emulated control and the regions of the texture showing it */
typedef struct dit_control
{
   char *name;
   input_rect_t *rects;
   size_t count;
} dit_control_t;

/* One emulated controller's controls */
typedef struct dit_controller
{
   char *name;
   dit_control_t *controls;
   size_t count;
} dit_controller_t;

/* A host device's control and the image drawn for it */
typedef struct dit_host_key
{
   char *key;
   char *image;
} dit_host_key_t;

/* A host device, "" for any, and its controls' images */
typedef struct dit_host_device
{
   char *name;
   dit_host_key_t *keys;
   size_t count;
} dit_host_device_t;

typedef struct dit_host_devices
{
   dit_host_device_t *devices;
   size_t count;
} dit_host_devices_t;

/* One texture to generate. All the strings are malloc'd. */
typedef struct dit_data
{
   char *image_name;
   char *hires_texture_name;
   char *generated_folder_name;
   dit_controller_t *controllers;
   size_t controller_count;
   dit_host_devices_t hosts;
   bool preserve_aspect_ratio;
} dit_data_t;

void dit_host_devices_free(dit_host_devices_t *hosts);
/* dst, which must be empty, a deep copy of src; false when out of memory */
bool dit_host_devices_copy(dit_host_devices_t *dst, const dit_host_devices_t *src);
void dit_data_free(dit_data_t *data);

RETRO_END_DECLS

#endif
