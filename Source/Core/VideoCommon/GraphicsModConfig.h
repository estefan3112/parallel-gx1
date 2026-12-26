/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_GRAPHICS_MOD_CONFIG_H
#define VIDEOCOMMON_GRAPHICS_MOD_CONFIG_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/Matrix.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/XFMemory.h"

RETRO_BEGIN_DECLS

/* A game's graphics mods, as their files describe them. Each struct is empty when zeroed and can be
 * moved as bytes; the strings and arrays are their own, NULL for what a file leaves out. */

enum graphics_target_kind
{
   GRAPHICS_TARGET_DRAW,           /* a draw with a texture */
   GRAPHICS_TARGET_LOAD_TEXTURE,
   GRAPHICS_TARGET_CREATE_TEXTURE,
   GRAPHICS_TARGET_EFB,
   GRAPHICS_TARGET_XFB,
   GRAPHICS_TARGET_PROJECTION
};

/* What a feature applies to */
struct graphics_target
{
   enum graphics_target_kind kind;
   /* the texture's name; a projection may have none */
   char *texture;
   /* of a copy, for the EFB and XFB */
   u32 width;
   u32 height;
   TextureFormat format;
   ProjectionType projection;
};

struct graphics_mod_group
{
   char *name;
   struct graphics_target *targets;
   u32 num_targets;
   u32 targets_capacity;
};

/* An action on a group's targets */
struct graphics_mod_feature
{
   char *group;
   char *action;
   common_vec3_t xyz; /* as move and scale take it */
};

struct graphics_mod
{
   char *title;
   bool enabled;
   u16 weight;
   char *path; /* whole, with '/' for separators */
   struct graphics_mod_group *groups;
   u32 num_groups;
   u32 groups_capacity;
   struct graphics_mod_feature *features;
   u32 num_features;
   u32 features_capacity;
};

struct graphics_mod_list
{
   struct graphics_mod *mods;
   u32 count;
   u32 capacity;
};

/* The mods a game has, by weight: those its profile lists, enabled or not as that says, and the
 * others in its folders, which are not enabled. list is to be zeroed; it stays empty where the
 * profile is broken. */
void graphics_mod_list_load(struct graphics_mod_list *list, const char *game_id);
void graphics_mod_list_free(struct graphics_mod_list *list);

RETRO_END_DECLS

#endif
