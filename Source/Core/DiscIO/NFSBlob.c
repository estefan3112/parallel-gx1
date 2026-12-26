/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>

#include "Common/Logging/LogC.h"
#include "Common/RFile.h"

/* This is the file format used for Wii games released on the Wii U eShop: the disc, decrypted, in
 * files hif_000000.nfs and on, encrypted anew by the block with a key that is in another file.
 *
 * The header, big endian: "EGGS", 3 words, the count of the ranges of blocks that there are, and
 * up to 61 of these, each the first block and the count of them. The blocks follow. */
#define NFS_HEADER_SIZE  0x200
#define NFS_RANGE_COUNT  0x10
#define NFS_RANGES       0x14
#define NFS_MAX_RANGES   61
#define NFS_BLOCK_SIZE   0x8000
#define NFS_FILE_SIZE    0xFA00000
/* An 8.5 GB disc needs 35 */
#define NFS_MAX_FILES    64
#define NFS_KEY_SIZE     16
#define NFS_NO_BLOCK     (~(u64)0)

typedef struct nfs_range
{
   u32 start;
   u32 count;
} nfs_range_t;

typedef struct nfs_blob
{
   disc_blob_t base;
   nfs_range_t ranges[NFS_MAX_RANGES];
   u32 num_ranges;
   dfile_t files[NFS_MAX_FILES];
   u32 num_files;
   struct aes_ctx aes;
   u8 key[NFS_KEY_SIZE];
   u64 block; /* the one that is decrypted, of the disc's */
   u8 decrypted[NFS_BLOCK_SIZE];
   u8 encrypted[NFS_BLOCK_SIZE];
} nfs_blob_t;

static void nfs_log_error(const char *what, const char *path)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__, "%s: %s", what, path);
}

static void nfs_close(disc_blob_t *blob)
{
   nfs_blob_t *const nfs = (nfs_blob_t*)blob;
   u32 i;
   for (i = 0; i < nfs->num_files; i++)
      dfile_close(&nfs->files[i]);
   free(nfs);
}

/* The block's place among those there are */
static u64 nfs_find_block(const nfs_blob_t *nfs, u64 block)
{
   u64 before = 0;
   u32 i;
   for (i = 0; i < nfs->num_ranges; i++)
   {
      const nfs_range_t *const range = &nfs->ranges[i];
      if (block >= range->start && block - range->start < range->count)
         return before + (block - range->start);
      before += range->count;
   }
   return NFS_NO_BLOCK;
}

/* A block as it is in the files, lent where it can be */
static const u8 *nfs_encrypted_block(nfs_blob_t *nfs, u64 index)
{
   const u32 blocks_per_file = NFS_FILE_SIZE / NFS_BLOCK_SIZE;
   const u64 file            = index / blocks_per_file;
   const u64 offset          = NFS_HEADER_SIZE + index % blocks_per_file * NFS_BLOCK_SIZE;
   const u8 *view;

   if (file >= nfs->num_files)
      return NULL;
   if (offset + NFS_BLOCK_SIZE > NFS_FILE_SIZE)
   {
      /* Because of the header at the very beginning, the last block of each file has its last
       * 0x200 bytes stored in the next file. */
      const u32 first = NFS_BLOCK_SIZE - NFS_HEADER_SIZE;
      if (file + 1 >= nfs->num_files ||
            !dfile_read_at(&nfs->files[file], offset, nfs->encrypted, first) ||
            !dfile_read_at(&nfs->files[file + 1], 0, nfs->encrypted + first, NFS_HEADER_SIZE))
         return NULL;
      return nfs->encrypted;
   }
   if ((view = dfile_view(&nfs->files[file], offset, NFS_BLOCK_SIZE)))
      return view;
   return dfile_read_at(&nfs->files[file], offset, nfs->encrypted, NFS_BLOCK_SIZE) ? nfs->encrypted
                                                                                   : NULL;
}

static bool nfs_read_block(nfs_blob_t *nfs, u64 block, u8 *out)
{
   const u64 index = nfs_find_block(nfs, block);
   if (index == NFS_NO_BLOCK)
      memset(out, 0, NFS_BLOCK_SIZE);
   else
   {
      const u8 *const in  = nfs_encrypted_block(nfs, index);
      u8 iv[NFS_KEY_SIZE] = {0};
      if (!in)
         return false;
      common_write_be32(iv + 8, (u32)(block >> 32));
      common_write_be32(iv + 12, (u32)block);
      aes_cbc_decrypt(&nfs->aes, iv, in, out, NFS_BLOCK_SIZE);
   }
   /* Small hack: Set 0x61 of the header to 1 so that the volume realizes that the disc is
    * unencrypted */
   if (!block)
      out[0x61] = 1;
   return true;
}

static bool nfs_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   nfs_blob_t *const nfs = (nfs_blob_t*)blob;
   while (size)
   {
      const u64 block    = offset / NFS_BLOCK_SIZE;
      const u32 in_block = (u32)(offset % NFS_BLOCK_SIZE);
      const u32 left     = NFS_BLOCK_SIZE - in_block;
      const u32 n        = size < left ? (u32)size : left;

      /* a whole block goes straight to the caller */
      if (n == NFS_BLOCK_SIZE && block != nfs->block)
      {
         if (!nfs_read_block(nfs, block, out))
            return false;
      }
      else
      {
         if (block != nfs->block)
         {
            nfs->block = NFS_NO_BLOCK;
            if (!nfs_read_block(nfs, block, nfs->decrypted))
               return false;
            nfs->block = block;
         }
         memcpy(out, nfs->decrypted + in_block, n);
      }
      offset += n;
      out += n;
      size -= n;
   }
   return true;
}

static disc_blob_t *nfs_copy(const disc_blob_t *blob);

static const disc_blob_ops_t s_nfs_ops = {nfs_close, nfs_copy, nfs_read, NULL, NULL, NULL, NULL};

static nfs_blob_t *nfs_new(const u8 *key)
{
   nfs_blob_t *const nfs = (nfs_blob_t*)calloc(1, sizeof(*nfs));
   if (!nfs)
      return NULL;
   nfs->base.ops        = &s_nfs_ops;
   nfs->base.is_endless = true;
   nfs->base.block_size = NFS_BLOCK_SIZE;
   nfs->block           = NFS_NO_BLOCK;
   memcpy(nfs->key, key, NFS_KEY_SIZE);
   aes_init(&nfs->aes, nfs->key, NFS_KEY_SIZE);
   return nfs;
}

static disc_blob_t *nfs_copy(const disc_blob_t *blob)
{
   const nfs_blob_t *const nfs = (const nfs_blob_t*)blob;
   nfs_blob_t *const copy      = nfs_new(nfs->key);
   if (!copy)
      return NULL;
   memcpy(copy->ranges, nfs->ranges, sizeof(copy->ranges));
   copy->num_ranges = nfs->num_ranges;
   copy->base.size  = nfs->base.size;
   while (copy->num_files < nfs->num_files)
   {
      if (!dfile_duplicate(&copy->files[copy->num_files], &nfs->files[copy->num_files]))
      {
         nfs_close(&copy->base);
         return NULL;
      }
      copy->num_files++;
   }
   return &copy->base;
}

/* Where the last name in the first length chars of path starts */
static size_t name_start(const char *path, size_t length)
{
   while (length > 0 && path[length - 1] != '/'
#ifdef _WIN32
         && path[length - 1] != '\\' && path[length - 1] != ':'
#endif
   )
      length--;
   return length;
}

/* The key is in ../code/htk.bin of the directory, which is the first length chars of path, its '/'
 * included, and is called "content" */
static bool nfs_read_key(const char *path, size_t length, u8 *key)
{
   static const char content[]  = "content";
   static const char key_name[] = "code/htk.bin";
   const size_t parent          = length ? name_start(path, length - 1) : 0;
   char *key_path;
   bool done;

   if (!length || length - 1 - parent != sizeof(content) - 1 ||
         memcmp(path + parent, content, sizeof(content) - 1))
   {
      nfs_log_error("Not in a directory named 'content'", path);
      return false;
   }
   if (!(key_path = (char*)malloc(parent + sizeof(key_name))))
      return false;
   memcpy(key_path, path, parent);
   memcpy(key_path + parent, key_name, sizeof(key_name));
   done = rfile_read_first(key_path, key, NFS_KEY_SIZE);
   if (!done)
      nfs_log_error("Failed to read", key_path);
   free(key_path);
   return done;
}

/* The files after the first, in the directory that is the first length chars of path */
static bool nfs_open_files(nfs_blob_t *nfs, const char *path, size_t length, u64 needed)
{
   const u64 count       = (needed + NFS_FILE_SIZE - 1) / NFS_FILE_SIZE;
   u64 total             = dfile_size(&nfs->files[0]);
   char *const file_path = count > NFS_MAX_FILES ? NULL : (char*)malloc(length + 32);

   if (!file_path)
   {
      nfs_log_error("Too many files are needed", path);
      return false;
   }
   memcpy(file_path, path, length);
   while (nfs->num_files < count)
   {
      dfile_t *const file = &nfs->files[nfs->num_files];
      snprintf(file_path + length, 32, "hif_%06u.nfs", (unsigned)nfs->num_files);
      if (!dfile_open(file, file_path))
      {
         nfs_log_error("Failed to open", file_path);
         break;
      }
      nfs->num_files++;
      total += dfile_size(file);
   }
   free(file_path);
   if (nfs->num_files < count)
      return false;
   if (total < needed)
      nfs_log_error("The files are too small", path);
   return total >= needed;
}

disc_blob_t *disc_blob_open_nfs(dfile_t *file, const char *path)
{
   const size_t length = name_start(path, strlen(path));
   u8 key[NFS_KEY_SIZE];
   u8 header[NFS_HEADER_SIZE];
   nfs_blob_t *nfs;
   u64 blocks = 0;
   u64 end    = 0;
   u32 i;

   if (strcmp(path + length, "hif_000000.nfs") || !nfs_read_key(path, length, key) ||
         !dfile_read_at(file, 0, header, sizeof(header)) || memcmp(header, "EGGS", 4) ||
         !(nfs = nfs_new(key)))
   {
      dfile_close(file);
      return NULL;
   }
   dfile_move(&nfs->files[0], file);
   nfs->num_files  = 1;
   nfs->num_ranges = common_read_be32(header + NFS_RANGE_COUNT);
   if (nfs->num_ranges > NFS_MAX_RANGES)
      nfs->num_ranges = NFS_MAX_RANGES;
   for (i = 0; i < nfs->num_ranges; i++)
   {
      nfs_range_t *const range = &nfs->ranges[i];
      range->start             = common_read_be32(header + NFS_RANGES + i * 8);
      range->count             = common_read_be32(header + NFS_RANGES + i * 8 + 4);
      blocks += range->count;
      if (end < (u64)range->start + range->count)
         end = (u64)range->start + range->count;
   }
   nfs->base.size = end * NFS_BLOCK_SIZE;
   if (nfs_open_files(nfs, path, length, NFS_HEADER_SIZE + blocks * NFS_BLOCK_SIZE))
      return &nfs->base;
   nfs_close(&nfs->base);
   return NULL;
}
