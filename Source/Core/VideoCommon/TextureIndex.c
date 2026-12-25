/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/TextureIndex.h"

#include <stdlib.h>

#include "VideoCommon/TextureCache.h"

/* A treap over pooled nodes. A node's priority is drawn when it goes in; rotations keep the order
 * of the keys and of those equal, so a node another loop holds stays where it is. */

#define CHUNK_NODES 128

struct texture_index_chunk
{
   struct texture_index_chunk *next;
   struct texture_index_node nodes[CHUNK_NODES];
};

static void replace_node(
      struct texture_index *index, struct texture_index_node *node, struct texture_index_node *with)
{
   struct texture_index_node *const parent = node->parent;
   with->parent = parent;
   if (!parent)
      index->root = with;
   else if (parent->left == node)
      parent->left = with;
   else
      parent->right = with;
}

/* node's right child takes its place */
static void rotate_left(struct texture_index *index, struct texture_index_node *node)
{
   struct texture_index_node *const right = node->right;
   node->right = right->left;
   if (right->left)
      right->left->parent = node;
   replace_node(index, node, right);
   right->left = node;
   node->parent = right;
}

/* node's left child takes its place */
static void rotate_right(struct texture_index *index, struct texture_index_node *node)
{
   struct texture_index_node *const left = node->left;
   node->left = left->right;
   if (left->right)
      left->right->parent = node;
   replace_node(index, node, left);
   left->right = node;
   node->parent = left;
}

bool texture_index_grow(struct texture_index *index)
{
   struct texture_index_chunk *chunk = (struct texture_index_chunk *)malloc(sizeof(*chunk));
   u32 i;
   if (!chunk)
      return false;
   chunk->next = index->chunks;
   index->chunks = chunk;
   for (i = 0; i < CHUNK_NODES; i++)
   {
      struct texture_index_node *const fresh = &chunk->nodes[i];
      fresh->entry = NULL;
      fresh->left = index->free_nodes;
      index->free_nodes = fresh;
   }
   return true;
}

struct texture_index_node *texture_index_insert(
      struct texture_index *index, u64 key, struct tcache_entry *entry)
{
   struct texture_index_node *node;
   struct texture_index_node *parent = NULL;
   struct texture_index_node *cur = index->root;
   u32 seed;

   if (!index->free_nodes && !texture_index_grow(index))
      return NULL;
   node = index->free_nodes;
   index->free_nodes = node->left;

   /* xorshift32, from any number but 0 */
   seed = index->seed ? index->seed : 0x9e3779b9u;
   seed ^= seed << 13;
   seed ^= seed >> 17;
   seed ^= seed << 5;
   index->seed = seed;

   node->left = NULL;
   node->right = NULL;
   node->key = key;
   node->priority = seed;
   tcache_entry_set(&node->entry, entry);

   while (cur)
   {
      parent = cur;
      cur = key < cur->key ? cur->left : cur->right;
   }
   node->parent = parent;
   if (!parent)
      index->root = node;
   else if (key < parent->key)
      parent->left = node;
   else
      parent->right = node;

   while (node->parent && node->priority < node->parent->priority)
   {
      if (node->parent->left == node)
         rotate_right(index, node->parent);
      else
         rotate_left(index, node->parent);
   }
   return node;
}

struct texture_index_node *texture_index_erase(
      struct texture_index *index, struct texture_index_node *node)
{
   struct texture_index_node *const next = texture_index_next(node);

   /* down to a leaf, the child of lower priority rising */
   while (node->left || node->right)
   {
      if (!node->right || (node->left && node->left->priority < node->right->priority))
         rotate_right(index, node);
      else
         rotate_left(index, node);
   }
   if (!node->parent)
      index->root = NULL;
   else if (node->parent->left == node)
      node->parent->left = NULL;
   else
      node->parent->right = NULL;

   /* the entry may go with it, after the node is out */
   tcache_entry_set(&node->entry, NULL);
   node->left = index->free_nodes;
   index->free_nodes = node;
   return next;
}

struct texture_index_node *texture_index_first(const struct texture_index *index)
{
   struct texture_index_node *node = index->root;
   if (node)
      while (node->left)
         node = node->left;
   return node;
}

struct texture_index_node *texture_index_next(const struct texture_index_node *node)
{
   if (node->right)
   {
      struct texture_index_node *next = node->right;
      while (next->left)
         next = next->left;
      return next;
   }
   while (node->parent && node->parent->right == node)
      node = node->parent;
   return node->parent;
}

struct texture_index_node *texture_index_lower_bound(const struct texture_index *index, u64 key)
{
   struct texture_index_node *found = NULL;
   struct texture_index_node *cur = index->root;
   while (cur)
   {
      if (cur->key >= key)
      {
         found = cur;
         cur = cur->left;
      }
      else
         cur = cur->right;
   }
   return found;
}

struct texture_index_node *texture_index_upper_bound(const struct texture_index *index, u64 key)
{
   struct texture_index_node *found = NULL;
   struct texture_index_node *cur = index->root;
   while (cur)
   {
      if (cur->key > key)
      {
         found = cur;
         cur = cur->left;
      }
      else
         cur = cur->right;
   }
   return found;
}

void texture_index_clear(struct texture_index *index)
{
   struct texture_index_node *node = texture_index_first(index);
   /* unlinked first, then let go. A visited node's left is not looked at
    * again by the walk, so the list goes through it. */
   struct texture_index_node *list = NULL;
   while (node)
   {
      struct texture_index_node *const next = texture_index_next(node);
      node->left = list;
      list = node;
      node = next;
   }
   index->root = NULL;
   while (list)
   {
      struct texture_index_node *const next = list->left;
      tcache_entry_set(&list->entry, NULL);
      list->left = index->free_nodes;
      index->free_nodes = list;
      list = next;
   }
}

void texture_index_free(struct texture_index *index)
{
   texture_index_clear(index);
   while (index->chunks)
   {
      struct texture_index_chunk *const next = index->chunks->next;
      free(index->chunks);
      index->chunks = next;
   }
   index->free_nodes = NULL;
}
