/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/GraphicsMods.h"

#include <retro_miscellaneous.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/Matrix.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "VideoCommon/GraphicsModConfig.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

#define MOD_INFO COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__
#define MOD_WARN COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__

/* The names of textures a draw has at most */
#define MAX_TEXTURES 8

enum mod_action_kind
{
   ACTION_PRINT,
   ACTION_SKIP,
   ACTION_MOVE,
   ACTION_SCALE,
   NUM_ACTIONS
};

static const char *const s_action_names[NUM_ACTIONS] = {"print", "skip", "move", "scale"};

struct mod_action
{
   enum mod_action_kind kind;
   common_vec3_t xyz;
};

/* What actions are looked up by: numbers are the projection's type, or a copy's width, height and
 * format. name is a texture's, empty for none; lent. */
struct mod_key
{
   enum graphics_target_kind kind;
   u32 numbers[3];
   const char *name;
};

/* An action a target has. A target's are next to each other, in the order the mods name them. */
struct mod_link
{
   struct mod_key key;
   struct mod_action action;
   u32 order;
};

/* The links from first on that share a key; none in a free slot */
struct mod_slot
{
   u32 first;
   u32 count;
};

/* Those of the enabled mods */
struct mod_links
{
   struct mod_link *links;
   u32 count;
   u32 capacity;
   /* Open-addressed, by key; a power of two in size, at least twice the links */
   struct mod_slot *slots;
   u32 num_slots;
   /* the names are lent from here */
   struct graphics_mod_list mods;
};

static struct mod_links s_mods;

/* A key's links; lent */
struct mod_actions
{
   const struct mod_link *links;
   u32 count;
};

static struct mod_key make_key(
      enum graphics_target_kind kind, u32 a, u32 b, u32 c, const char *name)
{
   struct mod_key key;
   key.kind = kind;
   key.numbers[0] = a;
   key.numbers[1] = b;
   key.numbers[2] = c;
   key.name = name ? name : "";
   return key;
}

static int compare_keys(const struct mod_key *a, const struct mod_key *b)
{
   int i;
   if (a->kind != b->kind)
      return a->kind < b->kind ? -1 : 1;
   for (i = 0; i < 3; i++)
   {
      if (a->numbers[i] != b->numbers[i])
         return a->numbers[i] < b->numbers[i] ? -1 : 1;
   }
   return strcmp(a->name, b->name);
}

static int compare_links(const void *a, const void *b)
{
   const struct mod_link *const left = (const struct mod_link *)a;
   const struct mod_link *const right = (const struct mod_link *)b;
   const int by_key = compare_keys(&left->key, &right->key);
   if (by_key)
      return by_key;
   return left->order < right->order ? -1 : left->order > right->order;
}

/* FNV-1a */
static u32 hash_key(const struct mod_key *key)
{
   u32 hash = (2166136261u ^ (u32)key->kind) * 16777619u;
   const char *c;
   int i;
   for (i = 0; i < 3; i++)
      hash = (hash ^ key->numbers[i]) * 16777619u;
   for (c = key->name; *c; c++)
      hash = (hash ^ (u8)*c) * 16777619u;
   return hash ^ (hash >> 15);
}

/* The slot of a key, or the free one it would have */
static struct mod_slot *find_slot(const struct mod_key *key)
{
   const u32 mask = s_mods.num_slots - 1;
   u32 i;
   for (i = hash_key(key) & mask; s_mods.slots[i].count; i = (i + 1) & mask)
   {
      if (!compare_keys(&s_mods.links[s_mods.slots[i].first].key, key))
         break;
   }
   return &s_mods.slots[i];
}

static struct mod_actions find_actions(
      enum graphics_target_kind kind, u32 a, u32 b, u32 c, const char *name)
{
   struct mod_actions found;
   found.links = NULL;
   found.count = 0;
   if (s_mods.count)
   {
      const struct mod_key key = make_key(kind, a, b, c, name);
      const struct mod_slot *const slot = find_slot(&key);
      found.links = s_mods.links + slot->first;
      found.count = slot->count;
   }
   return found;
}

/* ---- loading */

static const char *text_or_empty(const char *text)
{
   return text ? text : "";
}

static bool add_link(const struct graphics_target *target, const struct mod_action *action)
{
   struct mod_link *link;
   if (s_mods.count == s_mods.capacity)
   {
      const u32 capacity = s_mods.capacity ? s_mods.capacity * 2 : 32;
      struct mod_link *const links = (struct mod_link *)realloc(
            s_mods.links, capacity * sizeof(*links));
      if (!links)
         return false;
      s_mods.links = links;
      s_mods.capacity = capacity;
   }
   link = &s_mods.links[s_mods.count];
   switch (target->kind)
   {
      case GRAPHICS_TARGET_DRAW:
      case GRAPHICS_TARGET_LOAD_TEXTURE:
         link->key = make_key(target->kind, 0, 0, 0, target->texture);
         break;
      case GRAPHICS_TARGET_EFB:
         link->key = make_key(
               target->kind, target->width, target->height, (u32)target->format, NULL);
         break;
      case GRAPHICS_TARGET_PROJECTION:
         /* that of a texture named "" is another than that of none */
         link->key = make_key(
               target->kind, (u32)target->projection, target->texture != NULL, 0, target->texture);
         break;
      default:
         /* no action runs as a texture is made or for a copy to an XFB */
         return true;
   }
   link->action = *action;
   link->order = s_mods.count++;
   return true;
}

/* Whether a feature that names key means a group: by its name, or by "<its mod's title>.<name>",
 * which takes a group with targets */
static bool group_matches(
      const struct graphics_mod *mod, const struct graphics_mod_group *group, const char *key)
{
   const char *const title = text_or_empty(mod->title);
   const char *const name = text_or_empty(group->name);
   const size_t title_length = strlen(title);
   if (!strcmp(name, key))
      return true;
   return group->num_targets && !strncmp(key, title, title_length) && key[title_length] == '.'
         && !strcmp(key + title_length + 1, name);
}

/* Gives a feature's action to the targets of every mod's groups that key means. NULL for the action
 * only finds the groups. Whether there are any; *ok is false once out of memory. */
static bool link_groups(const char *key, const struct mod_action *action, bool *ok)
{
   bool found = false;
   u32 m, g, t;
   for (m = 0; m < s_mods.mods.count; m++)
   {
      const struct graphics_mod *const mod = &s_mods.mods.mods[m];
      for (g = 0; g < mod->num_groups; g++)
      {
         const struct graphics_mod_group *const group = &mod->groups[g];
         if (!group_matches(mod, group, key))
            continue;
         found = true;
         for (t = 0; action && *ok && t < group->num_targets; t++)
            *ok = add_link(&group->targets[t], action);
      }
   }
   return found;
}

/* A group's name that an earlier one has too: a feature means both then */
static void warn_of_shared_names(void)
{
   u32 m, g, n, h;
   for (m = 0; m < s_mods.mods.count; m++)
   {
      const struct graphics_mod *const mod = &s_mods.mods.mods[m];
      for (g = 0; g < mod->num_groups; g++)
      {
         const char *const name = text_or_empty(mod->groups[g].name);
         bool shared = false;
         for (n = 0; n <= m && !shared; n++)
         {
            const struct graphics_mod *const other = &s_mods.mods.mods[n];
            const u32 count = n == m ? g : other->num_groups;
            for (h = 0; h < count && !shared; h++)
               shared = group_matches(other, &other->groups[h], name);
         }
         if (shared)
            common_log(MOD_WARN,
                  "Specified graphics mod group '%s' for mod '%s' is already specified by "
                  "another mod.",
                  name, text_or_empty(mod->title));
      }
   }
}

static bool link_feature(const struct graphics_mod *mod, const struct graphics_mod_feature *feature)
{
   const char *const title = text_or_empty(mod->title);
   const char *const name = text_or_empty(feature->group);
   const char *const action_name = text_or_empty(feature->action);
   /* its own mod's groups before another's */
   char *const own = common_string_format_alloc("%s.%s", title, name);
   const char *key = own;
   struct mod_action action;
   bool ok = own != NULL;
   int kind;

   if (!ok)
      return false;
   if (!link_groups(key, NULL, &ok))
      key = link_groups(name, NULL, &ok) ? name : NULL;

   for (kind = 0; kind < NUM_ACTIONS && strcmp(action_name, s_action_names[kind]); kind++)
   {
   }
   if (!key)
      common_log(
            MOD_WARN, "Specified graphics mod group '%s' was not found for mod '%s'", name, title);
   else if (kind == NUM_ACTIONS)
      common_log(MOD_WARN, "Failed to create action '%s' for group '%s'.", action_name, name);
   else if (mod->enabled)
   {
      action.kind = (enum mod_action_kind)kind;
      action.xyz = feature->xyz;
      link_groups(key, &action, &ok);
   }
   free(own);
   return ok;
}

static bool build_slots(void)
{
   u32 i;
   if (!s_mods.count)
      return true;
   s_mods.num_slots = 16;
   while (s_mods.num_slots < s_mods.count * 2)
      s_mods.num_slots *= 2;
   s_mods.slots = (struct mod_slot *)calloc(s_mods.num_slots, sizeof(*s_mods.slots));
   if (!s_mods.slots)
      return false;
   qsort(s_mods.links, s_mods.count, sizeof(*s_mods.links), compare_links);
   for (i = 0; i < s_mods.count; i++)
   {
      struct mod_slot *const slot = find_slot(&s_mods.links[i].key);
      if (!slot->count)
         slot->first = i;
      slot->count++;
   }
   return true;
}

void graphics_mods_free(void)
{
   free(s_mods.links);
   free(s_mods.slots);
   graphics_mod_list_free(&s_mods.mods);
   memset(&s_mods, 0, sizeof(s_mods));
}

void graphics_mods_load(void)
{
   char game_id[CORE_GAME_ID_SIZE];
   bool ok = true;
   u32 m, f;

   graphics_mods_free();
   core_config_game_id(game_id, sizeof(game_id));
   graphics_mod_list_load(&s_mods.mods, game_id);

   warn_of_shared_names();
   for (m = 0; m < s_mods.mods.count; m++)
   {
      const struct graphics_mod *const mod = &s_mods.mods.mods[m];
      for (f = 0; ok && f < mod->num_features; f++)
         ok = link_feature(mod, &mod->features[f]);
   }
   if (ok && build_slots())
      return;
   graphics_mods_free();
   common_log(MOD_WARN, "Not enough memory for the graphics mods");
}

void graphics_mods_init(void)
{
   graphics_mods_free();
   if (g_ActiveConfig.bGraphicMods)
      graphics_mods_load();
}

/* ---- running them */

/* A projection's actions, then those each texture has with it */
static u32 projection_actions(
      struct mod_actions lists[1 + MAX_TEXTURES], const char *const *textures, u32 num_textures)
{
   const u32 type = (u32)xfmem.projection.type;
   u32 i;
   num_textures = MIN(num_textures, MAX_TEXTURES);
   lists[0] = find_actions(GRAPHICS_TARGET_PROJECTION, type, false, 0, NULL);
   for (i = 0; i < num_textures; i++)
      lists[1 + i] = find_actions(GRAPHICS_TARGET_PROJECTION, type, true, 0, textures[i]);
   return 1 + num_textures;
}

bool graphics_mods_have_projection(const char *const *textures, u32 num_textures)
{
   struct mod_actions lists[1 + MAX_TEXTURES];
   u32 count, i;
   if (!s_mods.count)
      return false;
   count = projection_actions(lists, textures, num_textures);
   for (i = 0; i < count && !lists[i].count; i++)
   {
   }
   return i < count;
}

static void change_projection(const struct mod_action *action, common_mat44_t *matrix)
{
   switch (action->kind)
   {
      case ACTION_MOVE:
      {
         const common_mat44_t translation = common_mat44_translate(&action->xyz);
         common_mat44_mul(matrix, &translation, matrix);
         break;
      }
      case ACTION_SCALE:
         matrix->data[0] *= action->xyz.x;
         matrix->data[5] *= action->xyz.y;
         break;
      case ACTION_PRINT:
         common_log(MOD_INFO, "OnProjection Called");
         break;
      default:
         break;
   }
}

void graphics_mods_on_projection(
      const char *const *textures, u32 num_textures, common_mat44_t *matrix)
{
   struct mod_actions lists[1 + MAX_TEXTURES];
   const u32 count = projection_actions(lists, textures, num_textures);
   u32 i, a;
   for (i = 0; i < count; i++)
   {
      for (a = 0; a < lists[i].count; a++)
         change_projection(&lists[i].links[a].action, matrix);
   }
}

bool graphics_mods_before_efb(
      u32 width, u32 height, TextureFormat format, u32 *scaled_width, u32 *scaled_height)
{
   const struct mod_actions found = find_actions(
         GRAPHICS_TARGET_EFB, width, height, (u32)format, NULL);
   bool skip = false;
   u32 i;
   for (i = 0; i < found.count; i++)
   {
      const struct mod_action *const action = &found.links[i].action;
      if (action->kind == ACTION_SKIP)
         skip = true;
      else if (action->kind == ACTION_SCALE)
      {
         if (action->xyz.x > 0)
            *scaled_width = (u32)(width * action->xyz.x);
         if (action->xyz.y > 0)
            *scaled_height = (u32)(height * action->xyz.y);
      }
      else if (action->kind == ACTION_PRINT)
         common_log(MOD_INFO, "OnEFB Called. Original [%u, %u], Scaled [%u, %u]", (unsigned)width,
               (unsigned)height, (unsigned)*scaled_width, (unsigned)*scaled_height);
   }
   return skip;
}

bool graphics_mods_skip_draw(const char *const *textures, u32 num_textures)
{
   bool skip = false;
   u32 i, a;
   for (i = 0; i < num_textures; i++)
   {
      const struct mod_actions found = find_actions(GRAPHICS_TARGET_DRAW, 0, 0, 0, textures[i]);
      for (a = 0; a < found.count; a++)
      {
         if (found.links[a].action.kind == ACTION_SKIP)
            skip = true;
         else if (found.links[a].action.kind == ACTION_PRINT)
            common_log(MOD_INFO, "OnDrawStarted Called");
      }
   }
   return skip;
}

void graphics_mods_on_texture_load(const char *name)
{
   const struct mod_actions found = find_actions(GRAPHICS_TARGET_LOAD_TEXTURE, 0, 0, 0, name);
   u32 i;
   for (i = 0; i < found.count; i++)
   {
      if (found.links[i].action.kind == ACTION_PRINT)
         common_log(MOD_INFO, "OnTextureLoad Called.  Texture: %s", name);
   }
}
