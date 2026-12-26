/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Disks.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <libretro.h>

#include "Core/Core.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"

static struct
{
   /* The discs' paths, each its own copy; an image added and not yet replaced is "" */
   char **paths;
   unsigned count;
   unsigned cap;
   /* The disc selected: none when it is past the end */
   unsigned index;
   bool is_ejected;
   /* The disc the frontend asked to start on, before the content is loaded: its index in the
    * playlist and its path, a copy; NULL when it asked for none */
   unsigned initial_index;
   char *initial_path;
} s_disks;

static char *copy_path(const char *path)
{
   const size_t size = strlen(path) + 1;
   char *const copy  = (char*)malloc(size);
   if (copy)
      memcpy(copy, path, size);
   return copy;
}

void libretro_disks_reset(void)
{
   unsigned i;
   for (i = 0; i < s_disks.count; i++)
      free(s_disks.paths[i]);
   free(s_disks.paths);
   s_disks.paths      = NULL;
   s_disks.count      = 0;
   s_disks.cap        = 0;
   s_disks.index      = 0;
   s_disks.is_ejected = false;
}

bool libretro_disks_append(const char *path)
{
   char *copy;
   if (s_disks.count == s_disks.cap)
   {
      const unsigned cap = s_disks.cap ? s_disks.cap * 2 : 4;
      char **const paths = (char**)realloc(s_disks.paths, cap * sizeof(*paths));
      if (!paths)
         return false;
      s_disks.paths = paths;
      s_disks.cap   = cap;
   }
   copy = copy_path(path);
   if (!copy)
      return false;
   s_disks.paths[s_disks.count++] = copy;
   return true;
}

unsigned libretro_disks_take_initial(void)
{
   s_disks.index = 0;
   if (s_disks.initial_path && s_disks.initial_index < s_disks.count
         && !strcmp(s_disks.paths[s_disks.initial_index], s_disks.initial_path))
      s_disks.index = s_disks.initial_index;
   free(s_disks.initial_path);
   s_disks.initial_path  = NULL;
   s_disks.initial_index = 0;
   return s_disks.index;
}

/* ---- The frontend's interface */

/* CPU thread: the disc out, or the selected one in */
static void apply_eject_state(void *context)
{
   dvd_interface_t *const dvd = core_system_dvd_interface(core_system_instance());
   (void)context;
   if (s_disks.is_ejected)
      dvdi_eject_disc(dvd, DVD_EJECT_USER);
   else if (s_disks.index < s_disks.count && s_disks.paths[s_disks.index][0])
      dvdi_change_disc(dvd, s_disks.paths[s_disks.index]);
}

static bool RETRO_CALLCONV set_eject_state(bool is_ejected)
{
   if (s_disks.is_ejected == is_ejected)
      return false;
   s_disks.is_ejected = is_ejected;
   libretro_finish_field();
   core_run_on_cpu_thread(core_system_instance(), apply_eject_state, NULL);
   libretro_resume_after_field();
   return true;
}

static bool RETRO_CALLCONV get_eject_state(void)
{
   return s_disks.is_ejected;
}

static unsigned RETRO_CALLCONV get_image_index(void)
{
   return s_disks.index;
}

static bool RETRO_CALLCONV set_image_index(unsigned index)
{
   if (s_disks.is_ejected)
      s_disks.index = index;
   return s_disks.is_ejected;
}

static unsigned RETRO_CALLCONV get_num_images(void)
{
   return s_disks.count;
}

static bool RETRO_CALLCONV add_image_index(void)
{
   return libretro_disks_append("");
}

static void remove_image(unsigned index)
{
   free(s_disks.paths[index]);
   memmove(s_disks.paths + index, s_disks.paths + index + 1,
         (s_disks.count - index - 1) * sizeof(*s_disks.paths));
   s_disks.count--;
   if (s_disks.index > index && s_disks.index <= s_disks.count)
      s_disks.index--;
}

/* No info, or none with a path, takes the image off the list */
static bool RETRO_CALLCONV replace_image_index(unsigned index, const struct retro_game_info *info)
{
   char *copy;
   if (index >= s_disks.count)
      return false;
   if (!info || !info->path)
   {
      remove_image(index);
      return true;
   }
   copy = copy_path(info->path);
   if (!copy)
      return false;
   free(s_disks.paths[index]);
   s_disks.paths[index] = copy;
   return true;
}

/* Called before the content is loaded, when the playlist is not known yet: the request is kept
 * and checked against it once it is (libretro_disks_take_initial). */
static bool RETRO_CALLCONV set_initial_image(unsigned index, const char *path)
{
   free(s_disks.initial_path);
   s_disks.initial_path  = path && *path ? copy_path(path) : NULL;
   s_disks.initial_index = index;
   return true;
}

static bool RETRO_CALLCONV get_image_path(unsigned index, char *path, size_t len)
{
   if (index >= s_disks.count || !s_disks.paths[index][0])
      return false;
   strlcpy(path, s_disks.paths[index], len);
   return true;
}

void libretro_disks_init(void)
{
   /* an image's label is its path */
   static const struct retro_disk_control_ext_callback callbacks = {
      set_eject_state,   get_eject_state,     get_image_index, set_image_index,
      get_num_images,    replace_image_index, add_image_index, set_initial_image,
      get_image_path,    get_image_path
   };
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, (void*)&callbacks);
}

void libretro_disks_deinit(void)
{
   libretro_disks_reset();
   free(s_disks.initial_path);
   s_disks.initial_path  = NULL;
   s_disks.initial_index = 0;
}
