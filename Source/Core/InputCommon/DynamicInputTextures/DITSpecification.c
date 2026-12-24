/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/DynamicInputTextures/DITSpecification.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rjson.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Core/ConfigManager.h"

/* ---- Shared data ---- */

static char *dit_strndup(const char *s, size_t len)
{
   char *const copy = (char *)malloc(len + 1);
   if (copy)
   {
      memcpy(copy, s, len);
      copy[len] = '\0';
   }
   return copy;
}

static char *dit_strdup(const char *s)
{
   return dit_strndup(s, strlen(s));
}

static void dit_host_device_free(dit_host_device_t *device)
{
   size_t i;
   for (i = 0; i < device->count; i++)
   {
      free(device->keys[i].key);
      free(device->keys[i].image);
   }
   free(device->keys);
   free(device->name);
}

void dit_host_devices_free(dit_host_devices_t *hosts)
{
   size_t i;
   for (i = 0; i < hosts->count; i++)
      dit_host_device_free(&hosts->devices[i]);
   free(hosts->devices);
   hosts->devices = NULL;
   hosts->count = 0;
}

bool dit_host_devices_copy(dit_host_devices_t *dst, const dit_host_devices_t *src)
{
   size_t i;
   size_t j;
   if (!src->count)
      return true;
   dst->devices = (dit_host_device_t *)calloc(src->count, sizeof(*dst->devices));
   if (!dst->devices)
      return false;
   dst->count = src->count;
   for (i = 0; i < src->count; i++)
   {
      dit_host_device_t *const d = &dst->devices[i];
      const dit_host_device_t *const s = &src->devices[i];
      d->name = dit_strdup(s->name);
      d->keys = (dit_host_key_t *)calloc(s->count ? s->count : 1, sizeof(*d->keys));
      if (!d->name || !d->keys)
         return false;
      for (j = 0; j < s->count; j++)
      {
         d->keys[j].key = dit_strdup(s->keys[j].key);
         d->keys[j].image = dit_strdup(s->keys[j].image);
         d->count++;
         if (!d->keys[j].key || !d->keys[j].image)
            return false;
      }
   }
   return true;
}

static void dit_controller_free(dit_controller_t *controller)
{
   size_t i;
   for (i = 0; i < controller->count; i++)
   {
      free(controller->controls[i].name);
      free(controller->controls[i].rects);
   }
   free(controller->controls);
   free(controller->name);
}

static void dit_controllers_clear(dit_data_t *data)
{
   size_t i;
   for (i = 0; i < data->controller_count; i++)
      dit_controller_free(&data->controllers[i]);
   free(data->controllers);
   data->controllers = NULL;
   data->controller_count = 0;
}

void dit_data_free(dit_data_t *data)
{
   free(data->image_name);
   free(data->hires_texture_name);
   free(data->generated_folder_name);
   dit_controllers_clear(data);
   dit_host_devices_free(&data->hosts);
   memset(data, 0, sizeof(*data));
}

/* The entry named name, made at the end if there is none, as a map's [] does; NULL when out of
 * memory. array holds *count entries of size octets, each starting with its name. */
static void *dit_find_or_add(void **array, size_t *count, size_t size, const char *name,
                             size_t name_len)
{
   char *const base = (char *)*array;
   char *entry;
   size_t i;
   /* names end at a NUL, as the copies do */
   for (i = 0; i < name_len; i++)
   {
      if (!name[i])
         break;
   }
   name_len = i;
   for (i = 0; i < *count; i++)
   {
      const char *const entry_name = *(char **)(base + i * size);
      if (strlen(entry_name) == name_len && !memcmp(entry_name, name, name_len))
         return base + i * size;
   }
   entry = (char *)realloc(base, (*count + 1) * size);
   if (!entry)
      return NULL;
   *array = entry;
   entry += *count * size;
   memset(entry, 0, size);
   *(char **)entry = dit_strndup(name, name_len);
   if (!*(char **)entry)
      return NULL;
   (*count)++;
   return entry;
}

/* ---- The reader ---- */

/* A texture as the file gives it, before the file's defaults are known. */
typedef struct dit_pending
{
   char *name;
   dit_data_t data;
   dit_host_devices_t host_controls;
   bool has_image;
   bool has_emulated_controls;
   bool has_host_controls;
} dit_pending_t;

typedef struct dit_reader
{
   rjson_t *json;
   const char *json_file;
} dit_reader_t;

static int dit_read_file(void *buf, int len, void *user)
{
   return (int)filestream_read((RFILE *)user, buf, len);
}

/* Past the value whose first token was t; false where the document is broken. */
static bool dit_skip(rjson_t *json, enum rjson_type t)
{
   unsigned depth = 0;
   for (;;)
   {
      if (t == RJSON_OBJECT || t == RJSON_ARRAY)
         depth++;
      else if (t == RJSON_OBJECT_END || t == RJSON_ARRAY_END)
         depth--;
      else if (t == RJSON_ERROR || t == RJSON_DONE)
         return false;
      if (!depth)
         return true;
      t = rjson_next(json);
   }
}

static const char *dit_text(rjson_t *json, size_t *len)
{
   return rjson_get_string(json, len);
}

static bool dit_text_is(rjson_t *json, const char *literal)
{
   size_t len;
   const char *const s = dit_text(json, &len);
   return len == strlen(literal) && !memcmp(s, literal, len);
}

/* A value as a string, as the file's host controls take any: a string's text, a number's
 * digits, true, false or null, and the kind of an array or object. malloc'd into *out. */
static bool dit_value_string(rjson_t *json, enum rjson_type t, char **out)
{
   const char *s;
   size_t len;
   switch (t)
   {
      case RJSON_STRING:
      case RJSON_NUMBER:
         s = dit_text(json, &len);
         *out = dit_strndup(s, len);
         return *out != NULL;
      case RJSON_TRUE:
         *out = dit_strdup("true");
         return *out != NULL;
      case RJSON_FALSE:
         *out = dit_strdup("false");
         return *out != NULL;
      case RJSON_NULL:
         *out = dit_strdup("null");
         return *out != NULL;
      case RJSON_ARRAY:
         *out = dit_strdup("array");
         return *out != NULL && dit_skip(json, t);
      case RJSON_OBJECT:
         *out = dit_strdup("object");
         return *out != NULL && dit_skip(json, t);
      default:
         return false;
   }
}

/* { "device": { "control": "image", ... }, ... } after its '{' */
static bool dit_read_host_controls(dit_reader_t *r, dit_host_devices_t *out)
{
   enum rjson_type t;
   while ((t = rjson_next(r->json)) == RJSON_STRING)
   {
      size_t len;
      const char *const s = dit_text(r->json, &len);
      char *const host_device = dit_strndup(s, len);
      dit_host_device_t *device;
      if (!host_device)
         return false;
      t = rjson_next(r->json);
      if (t != RJSON_OBJECT)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                    "Failed to load dynamic input json file '%s' because 'host_controls' "
                    "map key '%s' is incorrect type ",
                    r->json_file, host_device);
         free(host_device);
         return false;
      }
      device = (dit_host_device_t *)dit_find_or_add((void **)&out->devices, &out->count,
                                                    sizeof(*out->devices), host_device, len);
      free(host_device);
      if (!device)
         return false;
      while ((t = rjson_next(r->json)) == RJSON_STRING)
      {
         const char *const ks = dit_text(r->json, &len);
         dit_host_key_t *key;
         char *image_name = NULL;
         key = (dit_host_key_t *)dit_find_or_add((void **)&device->keys, &device->count,
                                                 sizeof(*device->keys), ks, len);
         if (!key || !dit_value_string(r->json, rjson_next(r->json), &image_name))
         {
            free(image_name);
            return false;
         }
         /* insert or assign: the last one wins */
         free(key->image);
         key->image = image_name;
      }
      if (t != RJSON_OBJECT_END)
         return false;
   }
   return t == RJSON_OBJECT_END;
}

/* [left, top, right, bottom] after its '[' */
static bool dit_read_region(dit_reader_t *r, const char *controller, const char *control,
                            input_rect_t *rect)
{
   uint32_t v[4];
   uint32_t n = 0;
   bool numbers = true;
   enum rjson_type t;
   while ((t = rjson_next(r->json)) != RJSON_ARRAY_END)
   {
      if (t == RJSON_NUMBER)
      {
         if (n < 4)
            v[n] = (uint32_t)rjson_get_double(r->json);
      }
      else
      {
         numbers = false;
         if (!dit_skip(r->json, t))
            return false;
      }
      n++;
   }
   if (n != 4)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s' because emulated controller '%s' "
                 "key '%s' has a region that does not have 4 offsets (left, top, right, "
                 "bottom).",
                 r->json_file, controller, control);
      return false;
   }
   if (!numbers)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s' because emulated controller '%s' "
                 "key '%s' has a region that has the incorrect offset type.",
                 r->json_file, controller, control);
      return false;
   }
   rect->left = v[0];
   rect->top = v[1];
   rect->right = v[2];
   rect->bottom = v[3];
   return true;
}

/* "emulated_controls": { "controller": { "control": [[l, t, r, b], ...], ... }, ... } */
static bool dit_read_emulated_controls(dit_reader_t *r, dit_data_t *data)
{
   enum rjson_type t;
   while ((t = rjson_next(r->json)) == RJSON_STRING)
   {
      size_t len;
      const char *const s = dit_text(r->json, &len);
      dit_controller_t *controller;
      char *const name = dit_strndup(s, len);
      if (!name)
         return false;
      if (rjson_next(r->json) != RJSON_OBJECT)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                    "Failed to load dynamic input json file '%s' because 'emulated_controls' "
                    "map key '%s' is incorrect type.  Expected map  ",
                    r->json_file, name);
         free(name);
         return false;
      }
      controller = (dit_controller_t *)dit_find_or_add((void **)&data->controllers,
                                                       &data->controller_count,
                                                       sizeof(*data->controllers), name, len);
      free(name);
      if (!controller)
         return false;
      while ((t = rjson_next(r->json)) == RJSON_STRING)
      {
         const char *const cs = dit_text(r->json, &len);
         char *const control_name = dit_strndup(cs, len);
         input_rect_t *rects = NULL;
         size_t count = 0;
         dit_control_t *control;
         if (!control_name)
            return false;
         if (rjson_next(r->json) != RJSON_ARRAY)
         {
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                       "Failed to load dynamic input json file '%s' because emulated controller "
                       "'%s' key '%s' has incorrect value type.  Expected array ",
                       r->json_file, controller->name, control_name);
            free(control_name);
            return false;
         }
         while ((t = rjson_next(r->json)) != RJSON_ARRAY_END)
         {
            input_rect_t rect;
            input_rect_t *grown;
            if (t != RJSON_ARRAY)
            {
               common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                          "Failed to load dynamic input json file '%s' because emulated "
                          "controller '%s' key '%s' has a region with the incorrect type.  "
                          "Expected array ",
                          r->json_file, controller->name, control_name);
               free(control_name);
               free(rects);
               return false;
            }
            if (!dit_read_region(r, controller->name, control_name, &rect))
            {
               free(control_name);
               free(rects);
               return false;
            }
            grown = (input_rect_t *)realloc(rects, (count + 1) * sizeof(*rects));
            if (!grown)
            {
               free(control_name);
               free(rects);
               return false;
            }
            rects = grown;
            rects[count++] = rect;
         }
         control = (dit_control_t *)dit_find_or_add(
               (void **)&controller->controls, &controller->count, sizeof(*controller->controls),
               control_name, strlen(control_name));
         free(control_name);
         if (!control)
         {
            free(rects);
            return false;
         }
         /* insert or assign: the last one wins */
         free(control->rects);
         control->rects = rects;
         control->count = count;
      }
      if (t != RJSON_OBJECT_END)
         return false;
   }
   return t == RJSON_OBJECT_END;
}

/* one of "output_textures": { "name": { ... } } */
static bool dit_read_texture(dit_reader_t *r, dit_pending_t *texture)
{
   enum rjson_type t;
   while ((t = rjson_next(r->json)) == RJSON_STRING)
   {
      const bool image = dit_text_is(r->json, "image");
      const bool emulated = dit_text_is(r->json, "emulated_controls");
      const bool host = dit_text_is(r->json, "host_controls");
      t = rjson_next(r->json);
      if (image && t == RJSON_STRING)
      {
         size_t len;
         const char *const s = dit_text(r->json, &len);
         free(texture->data.image_name);
         texture->data.image_name = dit_strndup(s, len);
         if (!texture->data.image_name)
            return false;
         texture->has_image = true;
      }
      else if (emulated && t == RJSON_OBJECT)
      {
         dit_controllers_clear(&texture->data);
         if (!dit_read_emulated_controls(r, &texture->data))
            return false;
         texture->has_emulated_controls = true;
      }
      else if (host && t == RJSON_OBJECT)
      {
         dit_host_devices_free(&texture->host_controls);
         if (!dit_read_host_controls(r, &texture->host_controls))
            return false;
         texture->has_host_controls = true;
      }
      else
      {
         if (image)
            texture->has_image = false;
         else if (emulated)
            texture->has_emulated_controls = false;
         else if (host)
            texture->has_host_controls = false;
         if (!dit_skip(r->json, t))
            return false;
      }
   }
   return t == RJSON_OBJECT_END;
}

static void dit_pending_free(dit_pending_t *texture)
{
   free(texture->name);
   dit_data_free(&texture->data);
   dit_host_devices_free(&texture->host_controls);
}

static void dit_pendings_free(dit_pending_t *textures, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      dit_pending_free(&textures[i]);
   free(textures);
}

/* Appends texture to *out; false when out of memory, texture then freed */
static bool dit_append(dit_data_t **out, size_t *count, dit_data_t *texture)
{
   dit_data_t *const grown = (dit_data_t *)realloc(*out, (*count + 1) * sizeof(**out));
   if (!grown)
   {
      dit_data_free(texture);
      return false;
   }
   *out = grown;
   grown[*count] = *texture;
   (*count)++;
   memset(texture, 0, sizeof(*texture));
   return true;
}

bool dit_load_specification(const char *json_file, dit_data_t **textures, size_t *count,
                            const char *base_path)
{
   RFILE *const file =
         filestream_open(json_file, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   dit_pending_t *pending = NULL;
   size_t pending_count = 0;
   dit_host_devices_t defaults = {NULL, 0};
   char game_id[CORE_GAME_ID_SIZE];
   char *generated_folder_name;
   double specification = 1;
   bool preserve_aspect_ratio = true;
   bool has_output_textures = false;
   bool ok = false;
   dit_reader_t r;
   size_t i;

   if (!file)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s': cannot read it", json_file);
      return false;
   }
   core_config_game_id(game_id, sizeof(game_id));
   generated_folder_name = (char *)malloc(strlen(game_id) + sizeof("_Generated"));
   if (!generated_folder_name)
   {
      filestream_close(file);
      return false;
   }
   strcpy(generated_folder_name, game_id);
   strcat(generated_folder_name, "_Generated");

   r.json = rjson_open_user(dit_read_file, file, 4096);
   r.json_file = json_file;
   if (r.json && rjson_next(r.json) == RJSON_OBJECT)
   {
      enum rjson_type t;
      ok = true;
      while (ok && (t = rjson_next(r.json)) == RJSON_STRING)
      {
         const bool output = dit_text_is(r.json, "output_textures");
         const bool defs = dit_text_is(r.json, "default_host_controls");
         const bool spec = dit_text_is(r.json, "specification");
         const bool aspect = dit_text_is(r.json, "preserve_aspect_ratio");
         const bool folder = dit_text_is(r.json, "generated_folder_name");
         t = rjson_next(r.json);
         if (output)
            has_output_textures = false;
         if (spec && t == RJSON_NUMBER)
            specification = rjson_get_double(r.json);
         else if (aspect && (t == RJSON_TRUE || t == RJSON_FALSE))
            preserve_aspect_ratio = t == RJSON_TRUE;
         else if (folder && t == RJSON_STRING)
         {
            size_t len;
            const char *const s = dit_text(r.json, &len);
            char *const copy = dit_strndup(s, len);
            if (copy)
            {
               free(generated_folder_name);
               generated_folder_name = copy;
            }
            else
               ok = false;
         }
         else if (defs && t == RJSON_OBJECT)
         {
            dit_host_devices_free(&defaults);
            ok = dit_read_host_controls(&r, &defaults);
         }
         else if (output && t == RJSON_OBJECT)
         {
            has_output_textures = true;
            dit_pendings_free(pending, pending_count);
            pending = NULL;
            pending_count = 0;
            while (ok && (t = rjson_next(r.json)) == RJSON_STRING)
            {
               size_t len;
               const char *const s = dit_text(r.json, &len);
               dit_pending_t *const grown =
                     (dit_pending_t *)realloc(pending, (pending_count + 1) * sizeof(*pending));
               dit_pending_t *texture;
               if (!grown)
               {
                  ok = false;
                  break;
               }
               pending = grown;
               texture = &pending[pending_count++];
               memset(texture, 0, sizeof(*texture));
               texture->name = dit_strndup(s, len);
               if (!texture->name)
               {
                  ok = false;
                  break;
               }
               t = rjson_next(r.json);
               if (t != RJSON_OBJECT)
                  ok = dit_skip(r.json, t);
               else
                  ok = dit_read_texture(&r, texture);
            }
            ok = ok && t == RJSON_OBJECT_END;
         }
         else
            ok = dit_skip(r.json, t);
      }
   }
   if (r.json && rjson_get_error(r.json)[0])
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s' due to parse error: %s", json_file,
                 rjson_get_error(r.json));
      ok = false;
   }
   if (r.json)
      rjson_free(r.json);
   filestream_close(file);

   if (ok && (specification < 0.0 || specification > 255.0))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s', specification '%g' is not within "
                 "bounds",
                 json_file, specification);
      ok = false;
   }
   else if (ok && (uint8_t)specification != 1)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s', specification '%u' is invalid",
                 json_file, (unsigned)(uint8_t)specification);
      ok = false;
   }
   else if (ok && !has_output_textures)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "Failed to load dynamic input json file '%s' because 'output_textures' is "
                 "missing or was not of type object",
                 json_file);
      ok = false;
   }

   if (ok)
   {
      /* in the order of their names, as the textures were taken before: a stable sort */
      for (i = 1; i < pending_count; i++)
      {
         const dit_pending_t moving = pending[i];
         size_t j = i;
         while (j > 0 && strcmp(moving.name, pending[j - 1].name) < 0)
         {
            pending[j] = pending[j - 1];
            j--;
         }
         pending[j] = moving;
      }
      for (i = 0; ok && i < pending_count; i++)
      {
         dit_pending_t *const texture = &pending[i];
         dit_data_t *const data = &texture->data;
         char *image_full_path;
         data->hires_texture_name = dit_strdup(texture->name);
         if (!data->hires_texture_name)
         {
            ok = false;
            break;
         }
         if (!texture->has_image || !texture->has_emulated_controls)
         {
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                       "Failed to load dynamic input json file '%s' because required fields "
                       "'image', or 'emulated_controls' are either "
                       "missing or the incorrect type",
                       json_file);
            ok = false;
            break;
         }
         data->preserve_aspect_ratio = preserve_aspect_ratio;
         data->generated_folder_name = dit_strdup(generated_folder_name);
         image_full_path = (char *)malloc(strlen(base_path) + strlen(data->image_name) + 1);
         if (!data->generated_folder_name || !image_full_path)
         {
            free(image_full_path);
            ok = false;
            break;
         }
         strcpy(image_full_path, base_path);
         strcat(image_full_path, data->image_name);
         if (!common_file_exists(image_full_path))
         {
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                       "Failed to load dynamic input json file '%s' because the image '%s' "
                       "could not be loaded",
                       json_file, image_full_path);
            free(image_full_path);
            ok = false;
            break;
         }
         free(image_full_path);

         /* Default to the default controls but overwrite if the creator has provided something
          * specific */
         dit_host_devices_free(&data->hosts);
         if (texture->has_host_controls)
         {
            data->hosts = texture->host_controls;
            texture->host_controls.devices = NULL;
            texture->host_controls.count = 0;
         }
         else if (!dit_host_devices_copy(&data->hosts, &defaults))
         {
            ok = false;
            break;
         }
         if (!data->hosts.count)
         {
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                       "Failed to load dynamic input json file '%s' because field "
                       "'host_controls' is missing ",
                       json_file);
            ok = false;
            break;
         }
         if (!dit_append(textures, count, data))
            ok = false;
      }
   }

   dit_pendings_free(pending, pending_count);
   dit_host_devices_free(&defaults);
   free(generated_folder_name);
   return ok;
}
