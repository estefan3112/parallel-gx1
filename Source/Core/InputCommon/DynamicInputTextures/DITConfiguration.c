/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/DynamicInputTextures/DITConfiguration.h"

#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"
#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "InputCommon/DynamicInputTextures/DITSpecification.h"

void dit_output_free(dit_output_t *output)
{
   size_t i;
   for (i = 0; i < output->count; i++)
   {
      free(output->images[i].folder);
      free(output->images[i].name);
      input_image_free(&output->images[i].image);
   }
   free(output->images);
   output->images = NULL;
   output->count = 0;
}

void dit_configuration_load(dit_configuration_t *config, const char *json_path)
{
   size_t dir_end = 0;
   common_path_split(json_path, strlen(json_path), &dir_end, NULL);
   config->base_path = (char *)malloc(dir_end + 1);
   if (!config->base_path)
      return;
   memcpy(config->base_path, json_path, dir_end);
   config->base_path[dir_end] = '\0';
   dit_load_specification(json_path, &config->textures, &config->count, config->base_path);
}

void dit_configuration_free(dit_configuration_t *config)
{
   size_t i;
   for (i = 0; i < config->count; i++)
      dit_data_free(&config->textures[i]);
   free(config->textures);
   free(config->base_path);
   memset(config, 0, sizeof(*config));
}

/* base and name joined, malloc'd */
static char *dit_join(const char *base, const char *name)
{
   char *const path = (char *)malloc(strlen(base) + strlen(name) + 1);
   if (path)
   {
      strcpy(path, base);
      strcat(path, name);
   }
   return path;
}

/* image under folder and name in output, replacing one there; image taken */
static void dit_output_put(dit_output_t *output, const char *folder, const char *name,
                           input_image_t *image)
{
   dit_output_image_t *entry;
   size_t i;
   for (i = 0; i < output->count; i++)
   {
      entry = &output->images[i];
      if (!strcmp(entry->folder, folder) && !strcmp(entry->name, name))
      {
         input_image_free(&entry->image);
         entry->image = *image;
         image->pixels = NULL;
         return;
      }
   }
   entry = (dit_output_image_t *)realloc(output->images,
                                         (output->count + 1) * sizeof(*output->images));
   if (!entry)
   {
      input_image_free(image);
      return;
   }
   output->images = entry;
   entry = &output->images[output->count];
   entry->folder = (char *)malloc(strlen(folder) + 1);
   entry->name = (char *)malloc(strlen(name) + 1);
   if (!entry->folder || !entry->name)
   {
      free(entry->folder);
      free(entry->name);
      input_image_free(image);
      return;
   }
   strcpy(entry->folder, folder);
   strcpy(entry->name, name);
   entry->image = *image;
   image->pixels = NULL;
   output->count++;
}

static const dit_controller_t *dit_find_controller(const dit_data_t *data, const char *name)
{
   size_t i;
   for (i = 0; i < data->controller_count; i++)
   {
      if (!strcmp(data->controllers[i].name, name))
         return &data->controllers[i];
   }
   return NULL;
}

static const dit_host_device_t *dit_find_host(const dit_data_t *data, const char *name)
{
   size_t i;
   for (i = 0; i < data->hosts.count; i++)
   {
      if (!strcmp(data->hosts.devices[i].name, name))
         return &data->hosts.devices[i];
   }
   return NULL;
}

static const char *dit_find_image(const dit_host_device_t *device, const char *key)
{
   size_t i;
   for (i = 0; i < device->count; i++)
   {
      if (!strcmp(device->keys[i].key, key))
         return device->keys[i].image;
   }
   return NULL;
}

/* The host key image drawn over each of the control's regions; false when it does not load */
static bool dit_draw_control(const dit_configuration_t *config, const dit_data_t *data,
                             const dit_control_t *control, const char *image_name,
                             input_image_t *image_to_write)
{
   const input_pixel_t clear = {0, 0, 0, 0};
   char *const full_image_path = dit_join(config->base_path, image_name);
   input_image_t host_key_image = {NULL, 0, 0};
   size_t i;
   if (!full_image_path)
      return false;
   if (!input_image_load(&host_key_image, full_image_path))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load image '%s' needed for dynamic input texture generation",
                 full_image_path);
      free(full_image_path);
      return false;
   }
   free(full_image_path);

   for (i = 0; i < control->count; i++)
   {
      const input_rect_t *const rect = &control->rects[i];
      const uint32_t width = input_rect_width(rect);
      const uint32_t height = input_rect_height(rect);
      input_image_t resized = {NULL, 0, 0};
      const input_image_t *pixel_data;
      input_rect_t from;
      if (host_key_image.width == width && host_key_image.height == height)
         pixel_data = &host_key_image;
      else
      {
         if (data->preserve_aspect_ratio)
            input_image_resize_keep_aspect_ratio(&resized, &host_key_image, width, height, clear);
         else
            input_image_resize(&resized, &host_key_image, width, height);
         pixel_data = &resized;
      }
      from.left = 0;
      from.top = 0;
      from.right = width;
      from.bottom = height;
      if (pixel_data->pixels)
         input_image_copy_region(pixel_data, image_to_write, &from, rect);
      input_image_free(&resized);
   }
   input_image_free(&host_key_image);
   return true;
}

static void dit_generate_texture(const dit_configuration_t *config, const struct ini_data *file,
                                 const char *const *controller_names, size_t controller_count,
                                 const dit_data_t *data, dit_output_t *output)
{
   /* Two copies of the loaded texture: the first is the fallback where a key or device isn't
    * mapped, the second the image to write to the textures directory */
   input_image_t original_image = {NULL, 0, 0};
   input_image_t image_to_write = {NULL, 0, 0};
   char *const image_path = dit_join(config->base_path, data->image_name);
   bool dirty = false;
   size_t c;

   if (!image_path || !input_image_load(&original_image, image_path))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load image '%s' needed for dynamic input texture generation",
                 data->image_name);
      free(image_path);
      return;
   }
   free(image_path);
   if (!input_image_copy(&image_to_write, &original_image))
   {
      input_image_free(&original_image);
      return;
   }
   input_image_free(&original_image);

   for (c = 0; c < controller_count; c++)
   {
      const char *const controller_name = controller_names[c];
      const struct ini_section *const sec = ini_data_section_named(file, controller_name);
      const char *device_name;
      const dit_controller_t *controller;
      const dit_host_device_t *host;
      size_t k;
      if (!sec)
         continue;
      device_name = ini_section_get(sec, "Device", 6);
      if (!device_name)
         continue;
      controller = dit_find_controller(data, controller_name);
      if (!controller)
         continue;

      /* Failing the exact device, the creator may not care (a single player game) and have
       * used a wildcard for any device */
      host = dit_find_host(data, device_name);
      if (!host)
         host = dit_find_host(data, "");

      for (k = 0; k < controller->count; k++)
      {
         const dit_control_t *const control = &controller->controls[k];
         const char *found_key;
         const char *image_name;
         if (!host)
         {
            /* the controller is set to a device not exposed to the pack */
            dirty = true;
            continue;
         }
         found_key = ini_section_get(sec, control->name, strlen(control->name));
         image_name = dit_find_image(host, found_key ? found_key : "");
         if (!image_name)
            dirty = true;
         else if (dit_draw_control(config, data, control, image_name, &image_to_write) &&
                  control->count)
            dirty = true;
      }
   }

   if (dirty)
      dit_output_put(output, data->generated_folder_name, data->hires_texture_name,
                     &image_to_write);
   input_image_free(&image_to_write);
}

void dit_configuration_generate(const dit_configuration_t *config, const struct ini_data *file,
                                const char *const *controller_names, size_t controller_count,
                                dit_output_t *output)
{
   size_t i;
   for (i = 0; i < config->count; i++)
      dit_generate_texture(config, file, controller_names, controller_count, &config->textures[i],
                           output);
}
