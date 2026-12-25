/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture cache's entries in the order of a key, their address or hash; those of one key in the
 * order they went in. A node stays where it is while others come and go, and comes from a pool kept
 * with the index. */
#ifndef VIDEOCOMMON_TEXTURE_INDEX_H
#define VIDEOCOMMON_TEXTURE_INDEX_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct tcache_entry;

struct texture_index_node
{
   struct texture_index_node *left;
   struct texture_index_node *right;
   struct texture_index_node *parent;
   u64                        key;
   struct tcache_entry       *entry; /* held */
   u32                        priority;
};

struct texture_index_chunk;
/* Zeroed it is empty */
struct texture_index
{
   struct texture_index_node  *root;
   struct texture_index_node  *free_nodes;
   struct texture_index_chunk *chunks;
   u32                         seed;
};

/* Room for more entries, without memory having to be found for them later */
bool texture_index_grow(struct texture_index *index);
void texture_index_free(struct texture_index *index);
/* Lets go of every entry; the nodes are kept for reuse. */
void texture_index_clear(struct texture_index *index);

/* Behind those of the same key; NULL out of memory */
struct texture_index_node *texture_index_insert(struct texture_index *index, u64 key,
      struct tcache_entry *entry);
/* Lets go of the node's entry; the node behind it */
struct texture_index_node *texture_index_erase(struct texture_index *index,
      struct texture_index_node *node);

struct texture_index_node *texture_index_first(const struct texture_index *index);
struct texture_index_node *texture_index_next(const struct texture_index_node *node);
/* The first node whose key is not below key, or is above it */
struct texture_index_node *texture_index_lower_bound(const struct texture_index *index, u64 key);
struct texture_index_node *texture_index_upper_bound(const struct texture_index *index, u64 key);

RETRO_END_DECLS

#endif
