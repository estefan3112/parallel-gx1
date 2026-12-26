/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/WFS/WfsArchive.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"

/* A header, the nodes, of which the first is the root and has their number, their names, and the
 * files' octets */
#define ARCHIVE_MAGIC 0x55AA382Du
#define ARCHIVE_HEADER_SIZE 0x20u
#define ARCHIVE_NODE_SIZE 0xCu
#define ARCHIVE_MAX_DEPTH 32

static bool archive_error(const char *what, uint32_t value)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "WFS archive: %s (%#x)", what, (unsigned)value);
   return false;
}

uint8_t *wfs_archive_append(wfs_archive_t *archive, size_t size)
{
   uint8_t *appended;
   if (size > archive->capacity - archive->size)
   {
      size_t capacity = archive->capacity ? archive->capacity : 4096;
      uint8_t *grown;
      while (capacity - archive->size < size)
      {
         if (capacity > ((size_t)-1) / 2)
            return NULL;
         capacity *= 2;
      }
      grown = (uint8_t*)realloc(archive->data, capacity);
      if (!grown)
         return NULL;
      archive->data     = grown;
      archive->capacity = capacity;
   }
   appended = archive->data + archive->size;
   memset(appended, 0, size);
   archive->size += size;
   return appended;
}

void wfs_archive_free(wfs_archive_t *archive)
{
   free(archive->data);
   memset(archive, 0, sizeof(*archive));
}

bool wfs_archive_extract(const wfs_archive_t *archive, wfs_archive_file_t file, void *user)
{
   /* The open directories: the node each ends at, and the length of its path in path */
   struct
   {
      uint32_t end;
      size_t path_length;
   } directories[ARCHIVE_MAX_DEPTH];
   unsigned depth = 1;
   char path[PATH_MAX_LENGTH];
   const uint8_t *nodes;
   uint32_t num_nodes, i;
   size_t names;

   if (archive->size < ARCHIVE_HEADER_SIZE + ARCHIVE_NODE_SIZE)
      return archive_error("too small", (uint32_t)archive->size);
   if (common_read_be32(archive->data) != ARCHIVE_MAGIC)
      return archive_error("not one", common_read_be32(archive->data));
   nodes     = archive->data + ARCHIVE_HEADER_SIZE;
   num_nodes = common_read_be32(nodes + 8);
   if (num_nodes > (archive->size - ARCHIVE_HEADER_SIZE) / ARCHIVE_NODE_SIZE)
      return archive_error("more nodes than there is room for", num_nodes);
   names = ARCHIVE_HEADER_SIZE + (size_t)num_nodes * ARCHIVE_NODE_SIZE;

   directories[0].end         = num_nodes;
   directories[0].path_length = 0;
   for (i = 1; i < num_nodes; i++)
   {
      const uint8_t *const node  = nodes + (size_t)i * ARCHIVE_NODE_SIZE;
      const uint32_t name_offset = common_read_be32(node) & 0xffffff;
      const uint32_t data_offset = common_read_be32(node + 4);
      const uint32_t size        = common_read_be32(node + 8);
      const char *name;
      size_t length;

      while (depth > 1 && i >= directories[depth - 1].end)
         depth--;
      length = directories[depth - 1].path_length;

      if (name_offset >= archive->size - names)
         return archive_error("a name past the end", name_offset);
      name = (const char*)archive->data + names + name_offset;
      if (!memchr(name, '\0', archive->size - names - name_offset))
         return archive_error("a name without an end", name_offset);
      if (length != 0)
         path[length++] = '/';
      if (strlcpy(path + length, name, sizeof(path) - length) >= sizeof(path) - length - 1)
         return archive_error("a path that is too long, node", i);

      if (node[0] == 1)
      {
         if (depth == ARCHIVE_MAX_DEPTH)
            return archive_error("directories nested too deep, node", i);
         directories[depth].end         = size;
         directories[depth].path_length = length + strlen(path + length);
         depth++;
      }
      else
      {
         if (data_offset > archive->size || size > archive->size - data_offset)
            return archive_error("a file past the end, node", i);
         file(user, path, archive->data + data_offset, size);
      }
   }
   return true;
}
