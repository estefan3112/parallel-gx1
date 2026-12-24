/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_DIT_CONFIGURATION_H
#define INPUTCOMMON_DIT_CONFIGURATION_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/DynamicInputTextures/DITData.h"
#include "InputCommon/ImageOperations.h"

RETRO_BEGIN_DECLS

struct ini_data;

/* A generated image, by its folder and name; malloc'd strings */
typedef struct dit_output_image
{
   char *folder;
   char *name;
   input_image_t image;
} dit_output_image_t;

/* What a generation makes: a later image of the same folder and name replaces the earlier */
typedef struct dit_output
{
   dit_output_image_t *images;
   size_t count;
} dit_output_t;

void dit_output_free(dit_output_t *output);

/* One specification file's textures */
typedef struct dit_configuration
{
   dit_data_t *textures;
   size_t count;
   char *base_path;
} dit_configuration_t;

/* config, all zeroes, read from json_path; a file that does not read leaves no textures */
void dit_configuration_load(dit_configuration_t *config, const char *json_path);
void dit_configuration_free(dit_configuration_t *config);
/* Draws each texture with the host controls file maps to the named controllers */
void dit_configuration_generate(const dit_configuration_t *config, const struct ini_data *file,
                                const char *const *controller_names, size_t controller_count,
                                dit_output_t *output);

RETRO_END_DECLS

#endif
