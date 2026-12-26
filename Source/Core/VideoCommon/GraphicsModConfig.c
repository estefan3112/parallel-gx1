/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/GraphicsModConfig.h"

#include <formats/rjson.h>
#include <stdlib.h>
#include <streams/file_stream.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/PathList.h"
#include "Common/StringUtil.h"
#include "Common/ValueText.h"
#include "VideoCommon/HiresTextures.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/TextureDecoder.h"

#define MOD_ERROR COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__
#define BAD_FILE "Failed to load mod configuration file, "
#define BAD_NAME BAD_FILE "value in 'texture_filename' is not valid"

/* Text, copied; NULL when out of memory */
static char *copy_text(const char *text, size_t length)
{
   char *const copy = (char *)malloc(length + 1);
   if (copy)
   {
      memcpy(copy, text, length);
      copy[length] = '\0';
   }
   return copy;
}

/* A grown array's new last element, zeroed; NULL when out of memory */
static void *add_element(void **elements, u32 *count, u32 *capacity, size_t size)
{
   char *element;
   if (*count == *capacity)
   {
      const u32 grown_capacity = *capacity ? *capacity * 2 : 4;
      void *const grown = realloc(*elements, grown_capacity * size);
      if (!grown)
         return NULL;
      *elements = grown;
      *capacity = grown_capacity;
   }
   element = (char *)*elements + size * (*count)++;
   memset(element, 0, size);
   return element;
}

static void clear_targets(struct graphics_mod_group *group)
{
   u32 i;
   for (i = 0; i < group->num_targets; i++)
      free(group->targets[i].texture);
   group->num_targets = 0;
}

static void clear_groups(struct graphics_mod *mod)
{
   u32 i;
   for (i = 0; i < mod->num_groups; i++)
   {
      clear_targets(&mod->groups[i]);
      free(mod->groups[i].targets);
      free(mod->groups[i].name);
   }
   mod->num_groups = 0;
}

static void clear_features(struct graphics_mod *mod)
{
   u32 i;
   for (i = 0; i < mod->num_features; i++)
   {
      free(mod->features[i].group);
      free(mod->features[i].action);
   }
   mod->num_features = 0;
}

static void free_mod(struct graphics_mod *mod)
{
   clear_groups(mod);
   clear_features(mod);
   free(mod->groups);
   free(mod->features);
   free(mod->title);
   free(mod->path);
}

static void clear_mods(struct graphics_mod_list *list)
{
   u32 i;
   for (i = 0; i < list->count; i++)
      free_mod(&list->mods[i]);
   list->count = 0;
}

void graphics_mod_list_free(struct graphics_mod_list *list)
{
   clear_mods(list);
   free(list->mods);
   memset(list, 0, sizeof(*list));
}

/* ---- the files, read as they are parsed. The readers take what comes after a value's first
 * token, and give false for what is not to be loaded: a broken document, or a mod that is wrong,
 * which they log */

struct document
{
   RFILE *file;
   rjson_t *json;
};

static int read_file(void *buffer, int length, void *user)
{
   return (int)filestream_read((RFILE *)user, buffer, length);
}

static bool document_open(struct document *document, const char *path)
{
   document->file = filestream_open(
         path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   document->json = document->file ? rjson_open_user(read_file, document->file, 4096) : NULL;
   return document->json != NULL;
}

static void document_close(struct document *document)
{
   if (document->json)
      rjson_free(document->json);
   if (document->file)
      filestream_close(document->file);
}

static void log_parse_error(rjson_t *json, const char *what, const char *path)
{
   common_log(MOD_ERROR, "Failed to load %s json file '%s' due to parse error: %s at line %lu:%lu",
         what, path, rjson_get_error(json), (unsigned long)rjson_get_source_line(json),
         (unsigned long)rjson_get_source_column(json));
}

/* Past the value whose first token was type */
static bool skip_value(rjson_t *json, enum rjson_type type)
{
   unsigned depth = 0;
   for (;;)
   {
      if (type == RJSON_OBJECT || type == RJSON_ARRAY)
         depth++;
      else if (type == RJSON_OBJECT_END || type == RJSON_ARRAY_END)
         depth--;
      else if (type == RJSON_ERROR || type == RJSON_DONE)
         return false;
      if (!depth)
         return true;
      type = rjson_next(json);
   }
}

/* The next member of an object: its name's index in names, count for another one, and its value's
 * first token; -1 where there is none, and *type is RJSON_OBJECT_END unless the document is
 * broken. */
static int next_member(rjson_t *json, const char *const *names, int count, enum rjson_type *type)
{
   const char *name;
   size_t length;
   int i;

   *type = rjson_next(json);
   if (*type != RJSON_STRING)
      return -1;
   name = rjson_get_string(json, &length);
   for (i = 0; i < count; i++)
   {
      if (strlen(names[i]) == length && !memcmp(names[i], name, length))
         break;
   }
   *type = rjson_next(json);
   return i;
}

/* The string just read, in place of *out */
static bool take_string(rjson_t *json, char **out)
{
   size_t length;
   const char *const text = rjson_get_string(json, &length);
   char *const copy = copy_text(text, length);
   if (!copy)
      return false;
   free(*out);
   *out = copy;
   return true;
}

/* A string, which it has to be */
static bool read_string(rjson_t *json, enum rjson_type type, char **out, const char *what)
{
   if (type == RJSON_STRING)
      return take_string(json, out);
   common_log(MOD_ERROR, BAD_FILE "specified %s is not a string", what);
   return false;
}

/* A target's member: there or not, and its text where it is a string */
struct field
{
   bool present;
   char *text;
};

static bool read_field(rjson_t *json, enum rjson_type type, struct field *field)
{
   field->present = true;
   if (type == RJSON_STRING)
      return take_string(json, &field->text);
   free(field->text);
   field->text = NULL;
   return skip_value(json, type);
}

static const char *field_text(const struct field *field, const char *name)
{
   if (!field->present)
      common_log(MOD_ERROR, BAD_FILE "option '%s' not found", name);
   else if (!field->text)
      common_log(MOD_ERROR, BAD_FILE "option '%s' is not a string type", name);
   return field->text;
}

/* ---- targets */

static bool has_prefix(const char *text, const char *prefix)
{
   return !strncmp(text, prefix, strlen(prefix));
}

/* The number that length bytes at text are, all of them */
static bool parse_u32(const char *text, size_t length, u32 *out)
{
   uint64_t value;
   bool parsed;
   char *const copy = copy_text(text, length);
   if (!copy)
      return false;
   parsed = common_value_parse_unsigned(copy, 0, UINT32_MAX, &value);
   if (parsed)
      *out = (u32)value;
   free(copy);
   return parsed;
}

/* A copy's name, "efb1_<...>_<width>x<height>_<format>", with anything after one more underscore,
 * into its numbers */
static bool parse_copy_name(struct graphics_target *target, const char *text)
{
   const char *name, *end, *cross, *width, *underscore, *format;
   u32 number;

   /* the prefix and the character after it, whatever they are, are not looked at */
   if (strlen(text) < sizeof(EFB_COPY_NAME_PREFIX))
   {
      common_log(MOD_ERROR, BAD_NAME);
      return false;
   }
   name = text + sizeof(EFB_COPY_NAME_PREFIX);
   end = name + strlen(name);
   /* one at the very end counts for nothing, here and below */
   underscore = strchr(name, '_');
   if (name != end && (!underscore || underscore == end - 1))
   {
      common_log(MOD_ERROR, BAD_NAME);
      return false;
   }
   cross = strchr(name, 'x');
   if (cross == end - 1)
      cross = NULL;
   if (cross && end[-1] == 'x')
      end--;
   if (!cross || memchr(cross + 1, 'x', (size_t)(end - cross - 1)))
   {
      common_log(
            MOD_ERROR, BAD_NAME ", width and height separator found more matches than expected");
      return false;
   }

   for (width = cross; width != name && width[-1] != '_'; width--)
   {
   }
   if (!parse_u32(width, (size_t)(cross - width), &target->width))
   {
      common_log(MOD_ERROR, BAD_NAME ", width not a number");
      return false;
   }
   underscore = (const char *)memchr(cross + 1, '_', (size_t)(end - cross - 1));
   if (!underscore || underscore == end - 1)
   {
      common_log(MOD_ERROR, BAD_NAME ", underscore after height is missing or incomplete");
      return false;
   }
   if (!parse_u32(cross + 1, (size_t)(underscore - cross - 1), &target->height))
   {
      common_log(MOD_ERROR, BAD_NAME ", height not a number");
      return false;
   }
   format = underscore + 1;
   underscore = (const char *)memchr(format, '_', (size_t)(end - format));
   if (!parse_u32(format, (size_t)((underscore ? underscore : end) - format), &number))
   {
      common_log(MOD_ERROR, BAD_NAME ", texture format is not a number");
      return false;
   }
   if (!texture_format_is_valid((TextureFormat)number))
   {
      common_log(MOD_ERROR, BAD_NAME ", texture format is not valid");
      return false;
   }
   target->format = (TextureFormat)number;
   return true;
}

/* A texture's name, taken from field; that of a copy of the EFB or to an XFB loses its count
 * ("_n<count>") */
static bool take_texture_name(struct graphics_target *target, struct field *field)
{
   const bool is_efb = field->text && has_prefix(field->text, EFB_COPY_NAME_PREFIX);
   char *count, *after;

   if (!field_text(field, "texture_filename"))
      return false;
   target->texture = field->text;
   field->text = NULL;
   if (!is_efb && !has_prefix(target->texture, XFB_COPY_NAME_PREFIX))
      return true;

   count = strstr(target->texture, "_n");
   if (!count)
   {
      common_log(MOD_ERROR, BAD_FILE "value in 'texture_filename' is %s without a count",
            is_efb ? "an efb" : "a xfb");
      return false;
   }
   after = strchr(count + 2, '_');
   if (after)
      memmove(count, after, strlen(after) + 1);
   else
      *count = '\0';
   return true;
}

enum
{
   FIELD_TYPE,
   FIELD_TEXTURE,
   FIELD_VALUE,
   NUM_FIELDS
};

static bool make_target(struct graphics_target *target, struct field fields[NUM_FIELDS])
{
   static const char *const kinds[] = {
         "draw_started", "load_texture", "create_texture", "efb", "xfb", "projection"};
   struct field *const texture = &fields[FIELD_TEXTURE];
   const char *const type = field_text(&fields[FIELD_TYPE], "type");
   const char *value;
   int kind;

   if (!type)
      return false;
   for (kind = GRAPHICS_TARGET_DRAW; kind <= GRAPHICS_TARGET_PROJECTION; kind++)
   {
      if (!strcmp(type, kinds[kind]))
         break;
   }
   target->kind = (enum graphics_target_kind)kind;

   switch (kind)
   {
      case GRAPHICS_TARGET_DRAW:
      case GRAPHICS_TARGET_LOAD_TEXTURE:
      case GRAPHICS_TARGET_CREATE_TEXTURE:
         return take_texture_name(target, texture);
      case GRAPHICS_TARGET_EFB:
      case GRAPHICS_TARGET_XFB:
         return field_text(texture, "texture_filename") && parse_copy_name(target, texture->text);
      case GRAPHICS_TARGET_PROJECTION:
         if (texture->present && !take_texture_name(target, texture))
            return false;
         value = field_text(&fields[FIELD_VALUE], "value");
         if (!value)
            return false;
         if (!strcmp(value, "2d"))
            target->projection = PROJECTION_TYPE_ORTHOGRAPHIC;
         else if (!strcmp(value, "3d"))
            target->projection = PROJECTION_TYPE_PERSPECTIVE;
         else
         {
            common_log(MOD_ERROR,
                  BAD_FILE "option 'value' is not a valid value, valid values are: 2d, 3d");
            return false;
         }
         return true;
      default:
         common_log(MOD_ERROR, BAD_FILE "option 'type' is not a valid value");
         return false;
   }
}

/* { "type": ..., "texture_filename": ..., "value": ... } */
static bool read_target(rjson_t *json, struct graphics_mod_group *group)
{
   static const char *const names[NUM_FIELDS] = {"type", "texture_filename", "value"};
   struct field fields[NUM_FIELDS];
   enum rjson_type type;
   bool ok = true;
   int i;

   memset(fields, 0, sizeof(fields));
   while (ok && (i = next_member(json, names, NUM_FIELDS, &type)) >= 0)
      ok = i < NUM_FIELDS ? read_field(json, type, &fields[i]) : skip_value(json, type);
   ok = ok && type == RJSON_OBJECT_END;
   if (ok)
   {
      struct graphics_target *const target = (struct graphics_target *)add_element(
            (void **)&group->targets, &group->num_targets, &group->targets_capacity,
            sizeof(*target));
      ok = target && make_target(target, fields);
   }
   for (i = 0; i < NUM_FIELDS; i++)
      free(fields[i].text);
   return ok;
}

/* ---- the rest of a mod's metadata.json */

/* { "name": ..., "targets": [...] } */
static bool read_group(rjson_t *json, struct graphics_mod *mod)
{
   static const char *const names[] = {"name", "targets"};
   struct graphics_mod_group *const group = (struct graphics_mod_group *)add_element(
         (void **)&mod->groups, &mod->num_groups, &mod->groups_capacity, sizeof(*group));
   enum rjson_type type;
   int i;

   if (!group)
      return false;
   while ((i = next_member(json, names, 2, &type)) >= 0)
   {
      if (i == 0)
      {
         if (!read_string(json, type, &group->name, "group's name"))
            return false;
      }
      else if (i == 1)
      {
         if (type != RJSON_ARRAY)
         {
            common_log(MOD_ERROR, BAD_FILE "specified group's targets is not an array");
            return false;
         }
         clear_targets(group);
         while ((type = rjson_next(json)) != RJSON_ARRAY_END)
         {
            if (type != RJSON_OBJECT)
            {
               common_log(MOD_ERROR, BAD_FILE "specified target is not a json object");
               return false;
            }
            if (!read_target(json, group))
               return false;
         }
      }
      else if (!skip_value(json, type))
         return false;
   }
   return type == RJSON_OBJECT_END;
}

/* { "X": ..., "Y": ..., "Z": ... }; what is not a number is 0 */
static bool read_xyz(rjson_t *json, common_vec3_t *xyz)
{
   static const char *const names[] = {"X", "Y", "Z"};
   enum rjson_type type;
   int i;
   while ((i = next_member(json, names, 3, &type)) >= 0)
   {
      if (i < 3)
         xyz->data[i] = type == RJSON_NUMBER ? (float)rjson_get_double(json) : 0.0f;
      if (!skip_value(json, type))
         return false;
   }
   return type == RJSON_OBJECT_END;
}

/* { "group": ..., "action": ..., "action_data": ... } */
static bool read_feature(rjson_t *json, struct graphics_mod *mod)
{
   static const char *const names[] = {"group", "action", "action_data"};
   struct graphics_mod_feature *const feature = (struct graphics_mod_feature *)add_element(
         (void **)&mod->features, &mod->num_features, &mod->features_capacity, sizeof(*feature));
   enum rjson_type type;
   int i;

   if (!feature)
      return false;
   while ((i = next_member(json, names, 3, &type)) >= 0)
   {
      bool ok;
      if (i == 0)
         ok = read_string(json, type, &feature->group, "feature's group");
      else if (i == 1)
         ok = read_string(json, type, &feature->action, "feature's action");
      else
      {
         if (i == 2)
            feature->xyz = common_vec3_make(0.0f, 0.0f, 0.0f);
         ok = i == 2 && type == RJSON_OBJECT ? read_xyz(json, &feature->xyz) :
                                               skip_value(json, type);
      }
      if (!ok)
         return false;
   }
   return type == RJSON_OBJECT_END;
}

/* The groups or the features: objects, each through read */
static bool read_objects(rjson_t *json, enum rjson_type type, struct graphics_mod *mod,
      const char *what, bool (*read)(rjson_t *json, struct graphics_mod *mod))
{
   if (type != RJSON_ARRAY)
      return skip_value(json, type);
   while ((type = rjson_next(json)) != RJSON_ARRAY_END)
   {
      if (type != RJSON_OBJECT)
      {
         common_log(MOD_ERROR, BAD_FILE "specified %s is not a json object", what);
         return false;
      }
      if (!read(json, mod))
         return false;
   }
   return true;
}

/* { "title": ..., ... }; the author and description are not used */
static bool read_meta(rjson_t *json, struct graphics_mod *mod)
{
   static const char *const names[] = {"title"};
   enum rjson_type type;
   int i;
   while ((i = next_member(json, names, 1, &type)) >= 0)
   {
      if (!(i == 0 && type == RJSON_STRING ? take_string(json, &mod->title) :
                                             skip_value(json, type)))
         return false;
   }
   return type == RJSON_OBJECT_END;
}

static bool read_mod(rjson_t *json, struct graphics_mod *mod)
{
   static const char *const names[] = {"meta", "groups", "features"};
   enum rjson_type type = rjson_next(json);
   int i;

   if (type != RJSON_OBJECT)
      return skip_value(json, type);
   while ((i = next_member(json, names, 3, &type)) >= 0)
   {
      bool ok;
      if (i == 0 && type == RJSON_OBJECT)
         ok = read_meta(json, mod);
      else if (i == 1)
      {
         if (type == RJSON_ARRAY)
            clear_groups(mod);
         ok = read_objects(json, type, mod, "group", read_group);
      }
      else if (i == 2)
      {
         if (type == RJSON_ARRAY)
            clear_features(mod);
         ok = read_objects(json, type, mod, "feature", read_feature);
      }
      else
         ok = skip_value(json, type);
      if (!ok)
         return false;
   }
   return type == RJSON_OBJECT_END;
}

/* The mod whose file is path, which is taken, at the end of list; NULL with the problem logged and
 * nothing added for a file that is none */
static struct graphics_mod *add_mod(struct graphics_mod_list *list, char *path)
{
   struct graphics_mod *const mod = path ? (struct graphics_mod *)add_element((void **)&list->mods,
                                                 &list->count, &list->capacity, sizeof(*mod)) :
                                           NULL;
   struct document document;
   bool ok;

   if (!mod)
   {
      free(path);
      return NULL;
   }
   mod->path = path;
   common_path_unify_separators(path, strlen(path));

   ok = document_open(&document, path);
   if (!ok)
      common_log(MOD_ERROR, "Failed to load graphics mod json file '%s'", path);
   else
   {
      ok = read_mod(document.json, mod);
      if (!ok && *rjson_get_error(document.json))
         log_parse_error(document.json, "graphics mod", path);
   }
   document_close(&document);
   if (ok)
      return mod;
   free_mod(mod);
   list->count--;
   return NULL;
}

/* ---- a game's profile, which lists mods */

/* How many elements an array has */
static bool count_elements(rjson_t *json, long *count)
{
   enum rjson_type type;
   *count = 0;
   while ((type = rjson_next(json)) != RJSON_ARRAY_END)
   {
      ++*count;
      if (!skip_value(json, type))
         return false;
   }
   return true;
}

/* { "source": ..., "path": ..., ... }: the mod it names, where that loads. Whether it is enabled,
 * and its weight, count only while the mod has as many groups and features as it did. */
static bool read_profile_mod(rjson_t *json, struct graphics_mod_list *list)
{
   static const char *const names[] = {"source", "path", "groups", "features", "enabled", "weight"};
   struct field source, path;
   long counts[2];
   bool enabled = false;
   double weight = 0.0;
   enum rjson_type type;
   bool ok = true;
   int i;

   memset(&source, 0, sizeof(source));
   memset(&path, 0, sizeof(path));
   counts[0] = -1;
   counts[1] = -1;
   while (ok && (i = next_member(json, names, 6, &type)) >= 0)
   {
      switch (i)
      {
         case 0:
            ok = read_field(json, type, &source);
            break;
         case 1:
            ok = read_field(json, type, &path);
            break;
         case 2:
         case 3:
            counts[i - 2] = -1;
            ok = type == RJSON_ARRAY ? count_elements(json, &counts[i - 2]) :
                                       skip_value(json, type);
            break;
         default:
            if (i == 4)
               enabled = type == RJSON_TRUE;
            else if (i == 5)
               weight = type == RJSON_NUMBER ? rjson_get_double(json) : 0.0;
            ok = skip_value(json, type);
            break;
      }
   }
   ok = ok && type == RJSON_OBJECT_END;

   if (ok && source.present && path.text)
   {
      const bool is_system = source.text && !strcmp(source.text, "system");
      struct graphics_mod *const mod = add_mod(list,
            is_system ?
                  common_string_format_alloc("%s" LOAD_DIR DIR_SEP GRAPHICSMOD_DIR DIR_SEP "%s",
                        common_file_sys_directory(), path.text) :
                  common_string_format_alloc(
                        "%s%s", common_file_user_path(D_GRAPHICSMOD_IDX), path.text));
      if (mod && (counts[0] < 0 || (u32)counts[0] == mod->num_groups)
            && (counts[1] < 0 || (u32)counts[1] == mod->num_features))
      {
         mod->enabled = enabled;
         mod->weight = weight > 0.0 ? (weight < 65535.0 ? (u16)weight : 65535) : 0;
      }
   }
   free(source.text);
   free(path.text);
   return ok;
}

static bool read_profile(rjson_t *json, struct graphics_mod_list *list, const char *path)
{
   static const char *const names[] = {"mods"};
   enum rjson_type type = rjson_next(json);
   int i;

   if (type != RJSON_OBJECT && type != RJSON_ERROR)
   {
      common_log(MOD_ERROR,
            "Failed to load graphics mod group json file '%s' due to root not being an object!",
            path);
      return false;
   }
   while (type != RJSON_ERROR && (i = next_member(json, names, 1, &type)) >= 0)
   {
      bool ok = true;
      if (i == 0 && type == RJSON_ARRAY)
      {
         clear_mods(list);
         while (ok && (type = rjson_next(json)) != RJSON_ARRAY_END)
            ok = type == RJSON_OBJECT ? read_profile_mod(json, list) : skip_value(json, type);
      }
      else
         ok = skip_value(json, type);
      if (!ok)
         break;
   }
   if (type == RJSON_OBJECT_END)
      return true;
   log_parse_error(json, "graphics mod group", path);
   return false;
}

/* False where there is a profile, and it is broken */
static bool load_profile(struct graphics_mod_list *list, const char *game_id)
{
   char *const path = common_string_format_alloc(
         "%s" GRAPHICSMOD_CONFIG_DIR "/%s.json", common_file_user_path(D_CONFIG_IDX), game_id);
   bool ok = true;
   if (path && common_file_exists(path))
   {
      struct document document;
      ok = document_open(&document, path);
      if (ok)
         ok = read_profile(document.json, list, path);
      else
         common_log(MOD_ERROR, "Failed to load graphics mod group json file '%s'", path);
      document_close(&document);
   }
   free(path);
   return ok;
}

/* ---- the folders */

static bool is_listed(const struct graphics_mod_list *list, u32 count, const char *path)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      if (!strcmp(list->mods[i].path, path))
         return true;
   }
   return false;
}

/* The mods under directory that the profile, which the first listed are of, does not list */
static void add_directory(struct graphics_mod_list *list, u32 listed, const char *directory)
{
   path_list_t files;
   unsigned i;

   path_list_init(&files);
   common_file_search_one(directory, ".json", true, &files);
   for (i = 0; i < files.count; i++)
   {
      const char *const found = path_list_get(&files, i);
      size_t directory_end = 0;
      size_t name_end = 0;
      char *path;

      common_path_split(found, strlen(found), &directory_end, &name_end);
      if (name_end - directory_end != strlen("metadata")
            || memcmp(found + directory_end, "metadata", strlen("metadata")))
         continue;
      path = copy_text(found, strlen(found));
      if (path)
         common_path_unify_separators(path, strlen(path));
      if (path && is_listed(list, listed, path))
         free(path);
      else
         add_mod(list, path);
   }
   path_list_free(&files);
}

static void add_directories(
      struct graphics_mod_list *list, u32 listed, const char *root, const char *game_id)
{
   path_list_t directories;
   unsigned i;
   path_list_init(&directories);
   hires_texture_directories(root, game_id, &directories);
   for (i = 0; i < directories.count; i++)
      add_directory(list, listed, path_list_get(&directories, i));
   path_list_free(&directories);
}

void graphics_mod_list_load(struct graphics_mod_list *list, const char *game_id)
{
   char *system_root;
   u32 listed;
   u32 i, j;

   if (!load_profile(list, game_id))
   {
      graphics_mod_list_free(list);
      return;
   }
   listed = list->count;
   add_directories(list, listed, common_file_user_path(D_GRAPHICSMOD_IDX), game_id);
   system_root = common_string_format_alloc(
         "%s" LOAD_DIR DIR_SEP GRAPHICSMOD_DIR DIR_SEP, common_file_sys_directory());
   if (system_root)
      add_directories(list, listed, system_root, game_id);
   free(system_root);

   /* by weight; mods of one weight stay in the order they were found in */
   for (i = 1; i < list->count; i++)
   {
      const struct graphics_mod mod = list->mods[i];
      for (j = i; j > 0 && list->mods[j - 1].weight > mod.weight; j--)
         list->mods[j] = list->mods[j - 1];
      list->mods[j] = mod;
   }
}
