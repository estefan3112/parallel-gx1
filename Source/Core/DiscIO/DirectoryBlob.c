/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/shiftjis.h>
#include <retro_atomic.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "Common/Align.h"
#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/ValueText.h"
#include "Core/IOS/ES/EsFormats.h"
#include "DiscIO/Volume.h"
#include "DiscIO/WiiEncryption.h"

/* ---- What is on the disc: pieces that are files, or memory, or a partition. Zeros elsewhere. */

typedef enum piece_kind
{
   PIECE_MEMORY = 0,
   PIECE_FILE,
   PIECE_PARTITION
} piece_kind_t;

typedef struct piece
{
   u64 offset;
   u64 size;
   piece_kind_t kind;
   u8 *data; /* owned; the bytes, or a file's path, or the u32 of a partition's index */
} piece_t;

/* By where they end */
typedef struct pieces
{
   piece_t *items;
   size_t count;
   size_t room;
   bool has_failed; /* there was no memory for one */
} pieces_t;

static void pieces_free(pieces_t *pieces)
{
   size_t i;
   for (i = 0; i < pieces->count; i++)
      free(pieces->items[i].data);
   free(pieces->items);
}

/* The first that ends after offset; the count when none does */
static size_t pieces_find(const pieces_t *pieces, u64 offset)
{
   size_t low  = 0;
   size_t high = pieces->count;
   while (low < high)
   {
      const size_t mid = low + (high - low) / 2;
      if (pieces->items[mid].offset + pieces->items[mid].size > offset)
         high = mid;
      else
         low = mid + 1;
   }
   return low;
}

/* Takes data, NULL being for no memory. One of no size is left out, as is a second that ends in the
 * same place. */
static void pieces_add(pieces_t *pieces, u64 offset, u64 size, piece_kind_t kind, void *data)
{
   piece_t *piece;
   size_t at;

   if (!data && size)
      pieces->has_failed = true;
   at = size ? pieces_find(pieces, offset + size - 1) : 0;
   if (!size || pieces->has_failed ||
         (at < pieces->count && pieces->items[at].offset + pieces->items[at].size == offset + size))
   {
      free(data);
      return;
   }
   if (pieces->count == pieces->room)
   {
      const size_t room    = pieces->room ? pieces->room * 2 : 16;
      piece_t *const grown = (piece_t*)realloc(pieces->items, room * sizeof(piece_t));
      if (!grown)
      {
         pieces->has_failed = true;
         free(data);
         return;
      }
      pieces->items = grown;
      pieces->room  = room;
   }
   piece = &pieces->items[at];
   memmove(piece + 1, piece, (pieces->count - at) * sizeof(piece_t));
   pieces->count++;
   piece->offset = offset;
   piece->size   = size;
   piece->kind   = kind;
   piece->data   = (u8*)data;
}

static char *copy_string(const char *string)
{
   const size_t size = strlen(string) + 1;
   char *const copy  = (char*)malloc(size);
   if (copy)
      memcpy(copy, string, size);
   return copy;
}

/* As much of the file as there is, up to max_size, which is returned */
static u64 pieces_add_file(pieces_t *pieces, u64 offset, u64 max_size, const char *path)
{
   const u64 file_size = common_file_size(path);
   const u64 size      = file_size < max_size ? file_size : max_size;
   pieces_add(pieces, offset, size, PIECE_FILE, copy_string(path));
   return size;
}

static void pieces_add_partition(pieces_t *pieces, u64 offset, u64 size, u32 index)
{
   u32 *const data = (u32*)malloc(sizeof(*data));
   if (data)
      *data = index;
   pieces_add(pieces, offset, size, PIECE_PARTITION, data);
}

/* ---- The reader */

typedef struct dir_partition
{
   u64 data_offset; /* on the disc */
   u64 data_size;
   u8 key[WII_KEY_SIZE];
   pieces_t pieces;
} dir_partition_t;

/* The disc, made when it is opened and the same from then on, for all readers copied from one
 * another; the last closed frees it. */
typedef struct dir_disc
{
   retro_atomic_int_t refs;
   u64 size;
   bool is_encrypted;
   pieces_t pieces; /* what is not in partitions: all of a GameCube disc */
   dir_partition_t *partitions;
   u32 num_partitions;
} dir_disc_t;

/* Files that were read lately stay open (and mapped where the platform maps), so that a read is a
 * copy out of the page cache rather than an open, a map, an unmap and a close */
#define NUM_FILES 16

typedef struct dir_file
{
   const piece_t *piece; /* the one it is of; NULL for none */
   dfile_t file;
} dir_file_t;

typedef struct dir_blob
{
   disc_blob_t base;
   dir_disc_t *disc;
   dir_file_t files[NUM_FILES];
   wii_encryption_t encryption;
} dir_blob_t;

static void dir_disc_release(dir_disc_t *disc)
{
   u32 i;
   if (!disc || retro_atomic_fetch_sub_int(&disc->refs, 1) != 1)
      return;
   for (i = 0; i < disc->num_partitions; i++)
      pieces_free(&disc->partitions[i].pieces);
   free(disc->partitions);
   pieces_free(&disc->pieces);
   free(disc);
}

static void dir_close(disc_blob_t *blob)
{
   dir_blob_t *const dir = (dir_blob_t*)blob;
   unsigned i;
   for (i = 0; i < NUM_FILES; i++)
      dfile_close(&dir->files[i].file);
   wii_encryption_free(&dir->encryption);
   dir_disc_release(dir->disc);
   free(dir);
}

static bool dir_read_file(dir_blob_t *dir, const piece_t *piece, u64 offset, u64 size, u8 *out)
{
   /* where files begin is a multiple of 0x8000, or 0x20 */
   dir_file_t *const file = &dir->files[((piece->offset >> 15) ^ (piece->offset >> 5)) % NUM_FILES];
   if (file->piece != piece)
   {
      file->piece = NULL;
      if (!dfile_open(&file->file, (const char*)piece->data))
         return false;
      file->piece = piece;
   }
   return dfile_read_at(&file->file, offset, out, size);
}

static bool pieces_read(dir_blob_t *dir, const pieces_t *pieces, u64 offset, u64 size, u8 *out);

static bool dir_read_partition(dir_blob_t *dir, u32 index, u64 offset, u64 size, u8 *out)
{
   const dir_partition_t *const partition = &dir->disc->partitions[index];
   if (!dir->disc->is_encrypted)
      return pieces_read(dir, &partition->pieces, offset, size, out);
   return wii_encryption_read(&dir->encryption, &dir->base, partition->data_offset,
         partition->data_size, partition->key, offset, size, out);
}

static bool pieces_read(dir_blob_t *dir, const pieces_t *pieces, u64 offset, u64 size, u8 *out)
{
   size_t i = pieces_find(pieces, offset);
   while (size)
   {
      const piece_t *const piece = i < pieces->count ? &pieces->items[i] : NULL;
      const bool is_in           = piece && offset >= piece->offset;
      const u64 in_piece         = is_in ? offset - piece->offset : 0;
      u64 n                      = size;
      bool done                  = true;

      if (piece && n > (is_in ? piece->size - in_piece : piece->offset - offset))
         n = is_in ? piece->size - in_piece : piece->offset - offset;
      if (!is_in)
         memset(out, 0, (size_t)n);
      else if (piece->kind == PIECE_MEMORY)
         memcpy(out, piece->data + in_piece, (size_t)n);
      else if (piece->kind == PIECE_FILE)
         done = dir_read_file(dir, piece, in_piece, n, out);
      else
         done = dir_read_partition(dir, *(const u32*)piece->data, in_piece, n, out);
      if (!done)
         return false;
      offset += n;
      out += n;
      size -= n;
      while (i < pieces->count && pieces->items[i].offset + pieces->items[i].size <= offset)
         i++;
   }
   return true;
}

static bool dir_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   dir_blob_t *const dir = (dir_blob_t*)blob;
   return pieces_read(dir, &dir->disc->pieces, offset, size, out);
}

static const dir_partition_t *dir_find_partition(
      const disc_blob_t *blob, u64 data_offset, u64 offset, u64 size)
{
   const dir_disc_t *const disc = ((const dir_blob_t*)blob)->disc;
   u32 i;
   for (i = 0; i < disc->num_partitions; i++)
   {
      const dir_partition_t *const partition = &disc->partitions[i];
      if (partition->data_offset == data_offset)
         return offset <= partition->data_size && size <= partition->data_size - offset ? partition
                                                                                        : NULL;
   }
   return NULL;
}

static bool dir_has_decrypted(const disc_blob_t *blob, u64 data_offset, u64 offset, u64 size)
{
   return dir_find_partition(blob, data_offset, offset, size) != NULL;
}

static bool dir_read_decrypted(
      disc_blob_t *blob, u64 data_offset, u64 offset, u64 size, u8 *out)
{
   const dir_partition_t *const partition = dir_find_partition(blob, data_offset, offset, size);
   return partition && pieces_read((dir_blob_t*)blob, &partition->pieces, offset, size, out);
}

static disc_blob_t *dir_copy(const disc_blob_t *blob);

static const disc_blob_ops_t s_dir_ops = {
      dir_close, dir_copy, dir_read, NULL, NULL, dir_has_decrypted, dir_read_decrypted};

/* Takes a reference to disc, which can be NULL */
static disc_blob_t *dir_new(dir_disc_t *disc)
{
   dir_blob_t *const dir = disc ? (dir_blob_t*)calloc(1, sizeof(*dir)) : NULL;
   if (!dir)
   {
      dir_disc_release(disc);
      return NULL;
   }
   dir->base.ops          = &s_dir_ops;
   dir->base.size         = disc->size;
   dir->base.is_accurate  = true;
   dir->base.is_directory = true;
   dir->disc              = disc;
   return &dir->base;
}

static disc_blob_t *dir_copy(const disc_blob_t *blob)
{
   dir_disc_t *const disc = ((const dir_blob_t*)blob)->disc;
   retro_atomic_fetch_add_int(&disc->refs, 1);
   return dir_new(disc);
}

/* ---- The files of a partition, for its file system */

typedef struct dir_node
{
   char *name; /* owned; in Shift-JIS once it is all scanned */
   char *path; /* owned; NULL for a directory */
   u64 size;
   struct dir_node *children; /* owned */
   u32 num_children;
   u32 num_entries; /* of a directory: all that are under it */
} dir_node_t;

static void nodes_free(dir_node_t *nodes, u32 count)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      free(nodes[i].name);
      free(nodes[i].path);
      nodes_free(nodes[i].children, nodes[i].num_children);
   }
   free(nodes);
}

static char *name_to_sjis(const char *name)
{
   const size_t size = strlen(name) + 1; /* at most an octet for each */
   char *const out   = (char*)malloc(size);
   if (out)
      utf8_to_sjis(out, size, name, size - 1);
   return out;
}

/* By the names in ASCII capitals, then as they are */
static int compare_nodes(const void *a, const void *b)
{
   const char *const name_a = ((const dir_node_t*)a)->name;
   const char *const name_b = ((const dir_node_t*)b)->name;
   size_t i                 = 0;
   for (;; i++)
   {
      unsigned char_a = (unsigned char)name_a[i];
      unsigned char_b = (unsigned char)name_b[i];
      if (char_a >= 'a' && char_a <= 'z')
         char_a -= 'a' - 'A';
      if (char_b >= 'a' && char_b <= 'z')
         char_b -= 'a' - 'A';
      if (char_a != char_b)
         return char_a < char_b ? -1 : 1;
      if (!char_a)
         return strcmp(name_a, name_b);
   }
}

static bool is_dot_name(const char *name)
{
   return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

/* The entries of the directory whose path is the first length chars of path, a buffer of
 * PATH_MAX_LENGTH where those of what is in it are made; one that does not fit is left out. What
 * they need of names and entries is added to names_size and num_entries. */
static dir_node_t *scan_directory(
      char *path, size_t length, u32 *count, u32 *names_size, u32 *num_entries)
{
   dir_node_t *nodes = NULL;
   u32 room          = 0;
   u32 i;
   struct RDIR *dir;

   *count       = 0;
   path[length] = '\0';
   if (length + 1 >= PATH_MAX_LENGTH || !(dir = retro_opendir_include_hidden(path, true)))
      return NULL;
   if (length && path[length - 1] != DIR_SEP_CHR)
      path[length++] = DIR_SEP_CHR;

   while (retro_readdir(dir))
   {
      const char *const name = retro_dirent_get_name(dir);
      dir_node_t *node;
      if (!name || is_dot_name(name) || length + strlen(name) >= PATH_MAX_LENGTH)
         continue;
      if (*count == room)
      {
         const u32 new_room      = room ? room * 2 : 16;
         dir_node_t *const grown = (dir_node_t*)realloc(nodes, new_room * sizeof(dir_node_t));
         if (!grown)
            break;
         nodes = grown;
         room  = new_room;
      }
      strlcpy(path + length, name, PATH_MAX_LENGTH - length);
      node = &nodes[*count];
      memset(node, 0, sizeof(*node));
      if (retro_dirent_is_dir(dir, NULL))
         node->name = copy_string(name);
      else
      {
         int64_t size = 0;
         node->name   = name_to_sjis(name);
         node->path   = copy_string(path);
         if (retro_dirent_stat(dir, &size, NULL) && size > 0)
            node->size = (u64)size;
         if (!node->path)
         {
            free(node->name);
            continue;
         }
      }
      if (node->name)
         ++*count;
      else
         free(node->path);
   }
   retro_closedir(dir);

   *num_entries += *count;
   for (i = 0; i < *count; i++)
   {
      dir_node_t *const node = &nodes[i];
      if (!node->path)
      {
         char *name;
         strlcpy(path + length, node->name, PATH_MAX_LENGTH - length);
         node->children = scan_directory(path, length + strlen(node->name), &node->num_children,
               names_size, &node->num_entries);
         *num_entries += node->num_entries;
         if ((name = name_to_sjis(node->name)))
         {
            free(node->name);
            node->name = name;
         }
      }
      *names_size += (u32)strlen(node->name) + 1;
   }
   if (*count)
      qsort(nodes, *count, sizeof(*nodes), compare_nodes);
   return nodes;
}

/* ---- A partition, or all of a GameCube disc */

/* The longest name, its NUL included, that is put after a root */
#define ROOT_NAME_SIZE 32

/* A directory's path, which ends with a separator, with room for a name in it after that */
typedef struct root_path
{
   char *path;
   size_t length;
} root_path_t;

static bool root_path_init(root_path_t *root, const char *path, size_t length)
{
   root->length = length;
   root->path   = (char*)malloc(length + ROOT_NAME_SIZE);
   if (!root->path)
      return false;
   memcpy(root->path, path, length);
   root->path[length] = '\0';
   return true;
}

/* The path of what has that name in it, valid until the next */
static const char *root_path_of(const root_path_t *root, const char *name)
{
   strlcpy(root->path + root->length, name, ROOT_NAME_SIZE);
   return root->path;
}

/* As many bytes of the file as there are, up to size, which is returned */
static size_t read_file(const char *path, u8 *out, size_t size)
{
   dfile_t file;
   u64 file_size;
   size_t n;
   memset(&file, 0, sizeof(file));
   dfile_open(&file, path);
   file_size = dfile_size(&file);
   n         = file_size < size ? (size_t)file_size : size;
   if (n && !dfile_read_at(&file, 0, out, n))
      n = 0;
   dfile_close(&file);
   return n;
}

/* 0xFF is an arbitrarily picked value. Note that we can't use 0x00, because that means NTSC-J */
#define INVALID_REGION 0xFF

#define FST_ENTRY_SIZE        12
#define APPLOADER_HEADER_SIZE 0x20
/* What a Wii disc and its partitions both begin with */
#define BOOT_SIZE             0x100

/* What a partition is made with */
typedef struct partition_maker
{
   pieces_t *pieces;
   unsigned offset_shift;
   bool is_triforce;
   u64 data_address; /* where the next file goes */
   u8 *fst;
   u32 num_entries;
   char *names; /* after the entries */
   u32 names_size;
} partition_maker_t;

static void log_error(const char *what, const char *path)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__, "%s: %s", what, path);
}

static void add_bi2(const partition_maker_t *maker, const char *path)
{
   const bool is_wii = maker->offset_shift != 0;
   u8 *const bi2     = (u8*)calloc(1, DISC_BI2_SIZE);
   if (bi2)
   {
      if (!is_wii)
         common_write_be32(bi2 + 0x18, INVALID_REGION);
      if (read_file(path, bi2, DISC_BI2_SIZE) < 0x1C && !is_wii)
         log_error("Couldn't read region", path);
   }
   pieces_add(maker->pieces, DISC_BI2_ADDRESS, DISC_BI2_SIZE, PIECE_MEMORY, bi2);
}

/* What comes after something is 32 byte aligned (plus 32 byte padding) */
static u64 next_address(u64 end)
{
   return common_align_up_u64(end + 0x20, 0x20);
}

/* The address of what comes after it is returned */
static u64 add_apploader(const partition_maker_t *maker, const char *path)
{
   const u64 size = common_file_size(path);
   u8 *const head = (u8*)calloc(1, APPLOADER_HEADER_SIZE);

   if (head && read_file(path, head, APPLOADER_HEADER_SIZE) == APPLOADER_HEADER_SIZE &&
         size == APPLOADER_HEADER_SIZE + (u64)(u32)(common_read_be32(head + 0x14) +
                                                    common_read_be32(head + 0x18)))
   {
      free(head);
      pieces_add_file(maker->pieces, DISC_APPLOADER_ADDRESS, size, path);
      return next_address(DISC_APPLOADER_ADDRESS + size);
   }
   log_error("It couldn't be read, or is the wrong size... Is it really an apploader?", path);
   /* the header alone, made sure BS2 HLE doesn't try to run the apploader */
   if (head)
      common_write_be32(head + 0x10, 0xFFFFFFFF);
   pieces_add(maker->pieces, DISC_APPLOADER_ADDRESS, APPLOADER_HEADER_SIZE, PIECE_MEMORY, head);
   return next_address(DISC_APPLOADER_ADDRESS + APPLOADER_HEADER_SIZE);
}

/* The next entry of the FST: a file's offset and size, or a directory's parent and end */
static void add_entry(partition_maker_t *maker, const char *name, bool is_directory, u32 offset,
      u32 size)
{
   u8 *const entry         = maker->fst + (size_t)maker->num_entries++ * FST_ENTRY_SIZE;
   const size_t name_bytes = strlen(name) + 1;
   common_write_be32(entry, (maker->names_size & 0xFFFFFF) | (is_directory ? 0x01000000 : 0));
   common_write_be32(entry + 4, offset);
   common_write_be32(entry + 8, size);
   memcpy(maker->names + maker->names_size, name, name_bytes);
   maker->names_size += (u32)name_bytes;
}

/* The files' paths go to their pieces */
static void add_nodes(partition_maker_t *maker, dir_node_t *nodes, u32 count, u32 parent)
{
   u32 i;
   for (i = 0; i < count; i++)
   {
      dir_node_t *const node = &nodes[i];
      if (!node->path)
      {
         const u32 index = maker->num_entries;
         add_entry(maker, node->name, true, parent, index + node->num_entries + 1);
         add_nodes(maker, node->children, node->num_children, index);
         continue;
      }
      /* Skip Triforce DIMM so the file doesn't overlap with it. Any portion of
       * a file placed in 0x1F000000-0x1F800000 would be shadowed by SRAM on the
       * AMMediaboard and read back as DIMM contents instead of disc data. */
      if (maker->is_triforce && maker->data_address < 0x1F800000 &&
            maker->data_address + node->size > 0x1F000000)
         maker->data_address = 0x1F800000;
      add_entry(maker, node->name, false, (u32)(maker->data_address >> maker->offset_shift),
            (u32)node->size);
      pieces_add(maker->pieces, maker->data_address, node->size, PIECE_FILE, node->path);
      node->path = NULL;
      /* For most files, an alignment of 0x20 is enough. But some files need 0x8000,
       * in particular all DTK audio files in GameCube games.
       * TODO: Do any Wii games need 0x8000 alignment? */
      maker->data_address = common_align_up_u64(
            maker->data_address + node->size, maker->is_triforce ? 0x20 : 0x8000);
   }
}

/* The files in the directory, and the FST that has them, at address; false when out of memory */
static bool add_files(partition_maker_t *maker, const char *directory, u64 address, u8 *header)
{
   size_t length     = strlen(directory);
   u32 names_size    = 0;
   u32 num_entries   = 1; /* the root's */
   u32 num_nodes     = 0;
   dir_node_t *nodes = NULL;
   char *const path  = (char*)malloc(PATH_MAX_LENGTH);
   u64 size;

   if (!path)
      return false;
   while (length > 1 && directory[length - 1] == DIR_SEP_CHR)
      length--;
   if (length < PATH_MAX_LENGTH)
   {
      memcpy(path, directory, length);
      nodes = scan_directory(path, length, &num_nodes, &names_size, &num_entries);
   }
   free(path);

   size       = (u64)num_entries * FST_ENTRY_SIZE;
   maker->fst = (u8*)calloc(
         1, (size_t)size + common_align_up_u32(names_size, 1u << maker->offset_shift) + 1);
   if (!maker->fst)
   {
      nodes_free(nodes, num_nodes);
      return false;
   }
   maker->names = (char*)maker->fst + size;
   size += common_align_up_u32(names_size, 1u << maker->offset_shift);
   /* 32 KiB aligned start of data on disc */
   maker->data_address = common_align_up_u64(address + size, 0x8000);
   add_entry(maker, "", true, 0, num_entries);
   maker->names_size = 0; /* the root has no name */
   add_nodes(maker, nodes, num_nodes, 0);
   nodes_free(nodes, num_nodes);

   common_write_be32(header + 0x424, (u32)(address >> maker->offset_shift));
   common_write_be32(header + 0x428, (u32)(size >> maker->offset_shift));
   common_write_be32(header + 0x42C, (u32)(size >> maker->offset_shift));
   pieces_add(maker->pieces, address, size, PIECE_MEMORY, maker->fst);
   return true;
}

/* All that the partition with that root has, and its size; false when out of memory */
static bool make_partition(pieces_t *pieces, u64 *data_size, const root_path_t *root, bool is_wii)
{
   partition_maker_t maker;
   u64 dol_address, dol_size;
   u8 *const header = (u8*)calloc(1, DISC_HEADER_SIZE);
   u8 boot_id[4];

   if (!header)
      return false;
   memset(&maker, 0, sizeof(maker));
   maker.pieces       = pieces;
   maker.offset_shift = is_wii ? 2 : 0;
   maker.is_triforce  = !is_wii &&
                       read_file(root_path_of(root, "files/boot.id"), boot_id, 4) == 4 &&
                       !memcmp(boot_id, "BTID", 4);
   if (read_file(root_path_of(root, "sys/boot.bin"), header, DISC_HEADER_SIZE) < 0x20)
      log_error("It doesn't exist or is too small", root->path);
   add_bi2(&maker, root_path_of(root, "sys/bi2.bin"));
   dol_address = add_apploader(&maker, root_path_of(root, "sys/apploader.img"));
   dol_size    = pieces_add_file(pieces, dol_address, ~(u64)0, root_path_of(root, "sys/main.dol"));
   common_write_be32(header + 0x420, (u32)(dol_address >> maker.offset_shift));
   if (!add_files(&maker, root_path_of(root, "files/"), next_address(dol_address + dol_size),
             header))
   {
      free(header);
      return false;
   }
   pieces_add(pieces, 0, DISC_HEADER_SIZE, PIECE_MEMORY, header);
   *data_size = maker.data_address;
   return !pieces->has_failed;
}

/* ---- A Wii disc's partitions */

#define PARTITION_GAME    0u
#define PARTITION_UPDATE  1u
#define PARTITION_CHANNEL 2u
/* There are more types used by Super Smash Bros. Brawl, but they don't have special names */

typedef struct partition_root
{
   root_path_t root;
   u32 type;
} partition_root_t;

/* The type of the partition that a directory of that name is */
static bool partition_type_of_name(const char *name, u32 *type)
{
   const size_t length = strlen(name);
   uint64_t number;

   if (string_is_equal_noncase(name, "DATA"))
      *type = PARTITION_GAME;
   else if (string_is_equal_noncase(name, "UPDATE"))
      *type = PARTITION_UPDATE;
   else if (string_is_equal_noncase(name, "CHANNEL"))
      *type = PARTITION_CHANNEL;
   else if (length < 2 || (name[0] != 'P' && name[0] != 'p'))
      return false;
   /* e.g. "P-HA8E" (normally only used for Super Smash Bros. Brawl's VC partitions) */
   else if (name[1] == '-' && length == 6)
      *type = common_read_be32(name + 2);
   /* e.g. "P0" */
   else if (strspn(name + 1, "0123456789") == length - 1 &&
            common_value_parse_unsigned(name + 1, 0, 0xFFFFFFFF, &number))
      *type = (u32)number;
   else
      return false;
   return true;
}

/* Ascending sort by partition type, except Update (1) comes before Game (0) */
static int compare_roots(const void *a, const void *b)
{
   const partition_root_t *const root_a = (const partition_root_t*)a;
   const partition_root_t *const root_b = (const partition_root_t*)b;
   const u32 type_a = root_a->type <= PARTITION_UPDATE ? root_a->type ^ 1 : root_a->type;
   const u32 type_b = root_b->type <= PARTITION_UPDATE ? root_b->type ^ 1 : root_b->type;
   if (type_a != type_b)
      return type_a < type_b ? -1 : 1;
   return strcmp(root_a->root.path, root_b->root.path);
}

/* The partitions' roots, the game's, whose path is taken, and those of the directories next to it
 * where it has the name of a partition too; the count is 0 when out of memory */
static partition_root_t *find_partitions(root_path_t *game, size_t disc_root_length, u32 *count)
{
   partition_root_t *roots = (partition_root_t*)calloc(1, sizeof(*roots));
   u32 room                = 1;
   u32 type                = PARTITION_CHANNEL;
   size_t length           = disc_root_length;
   struct RDIR *dir        = NULL;
   char *path;

   *count = 0;
   if (!roots)
      return NULL;
   roots[0].root = *game;
   game->path    = NULL;
   game          = &roots[0].root;
   *count        = 1;

   if (!(path = (char*)malloc(game->length + PATH_MAX_LENGTH)))
      return roots;
   if (disc_root_length < game->length)
   {
      const size_t name_length = game->length - disc_root_length - 1;
      memcpy(path, game->path + disc_root_length, name_length);
      path[name_length] = '\0';
      if (!partition_type_of_name(path, &type))
         type = PARTITION_CHANNEL;
   }
   memcpy(path, game->path, length);
   path[length] = '\0';
   if (type == PARTITION_GAME)
   {
      while (length > 1 && path[length - 1] == DIR_SEP_CHR)
         path[--length] = '\0';
      dir = retro_opendir_include_hidden(path, true);
      if (length && path[length - 1] != DIR_SEP_CHR)
         path[length++] = DIR_SEP_CHR;
   }
   while (dir && retro_readdir(dir))
   {
      const char *const name = retro_dirent_get_name(dir);
      size_t name_length;
      if (!name || is_dot_name(name) || !retro_dirent_is_dir(dir, NULL) ||
            !partition_type_of_name(name, &type) || type == PARTITION_GAME ||
            (name_length = strlen(name)) + 2 > PATH_MAX_LENGTH)
         continue;
      memcpy(path + length, name, name_length);
      path[length + name_length] = DIR_SEP_CHR;
      if (*count == room)
      {
         partition_root_t *const grown =
               (partition_root_t*)realloc(roots, room * 2 * sizeof(*roots));
         if (!grown)
            break;
         roots = grown;
         room *= 2;
      }
      if (!root_path_init(&roots[*count].root, path, length + name_length + 1))
         break;
      roots[(*count)++].type = type;
   }
   if (dir)
      retro_closedir(dir);
   free(path);
   qsort(roots, *count, sizeof(*roots), compare_roots);
   return roots;
}

/* The disc's own header, which is as a partition's is but for the 2 bytes that tell of hashes and
 * encryption; what disc/header.bin does not have is as in boot.bin. */
static void add_disc_header(dir_disc_t *disc, const root_path_t *game, const u8 *boot)
{
   u8 *const header = (u8*)malloc(BOOT_SIZE);
   if (header)
   {
      size_t size;
      memcpy(header, boot, BOOT_SIZE);
      size = read_file(root_path_of(game, "disc/header.bin"), header, BOOT_SIZE);
      if (size <= 0x60)
         header[0x60] = 0;
      if (size <= 0x61)
         header[0x61] = 0;
      disc->is_encrypted = common_read_be32(header + 0x60) == 0;
   }
   pieces_add(&disc->pieces, 0, BOOT_SIZE, PIECE_MEMORY, header);
}

static void add_region_data(dir_disc_t *disc, const root_path_t *game)
{
   u8 *const region = (u8*)malloc(WII_REGION_DATA_SIZE);
   if (region)
   {
      size_t size;
      memset(region, 0, 0x10);
      memset(region + 0x10, 0x80, WII_REGION_DATA_SIZE - 0x10);
      common_write_be32(region, INVALID_REGION);
      size = read_file(root_path_of(game, "disc/region.bin"), region, WII_REGION_DATA_SIZE);
      if (size < 4)
         log_error("Couldn't read region", game->path);
      else if (size < WII_REGION_DATA_SIZE)
         log_error("Couldn't read age ratings", game->path);
   }
   pieces_add(&disc->pieces, WII_REGION_DATA_ADDRESS, WII_REGION_DATA_SIZE, PIECE_MEMORY, region);
}

/* Where these are from a partition's start */
#define TMD_OFFSET  0x2C0
#define H3_OFFSET   0x4000
#define DATA_OFFSET 0x20000

/* What comes before the partition's data */
static void add_partition_header(dir_disc_t *disc, dir_partition_t *partition,
      const root_path_t *root, u64 address)
{
   pieces_t *const pieces = &disc->pieces;
   u8 *const header       = (u8*)malloc(WII_PARTITION_HEADER_SIZE - WII_PARTITION_TICKET_SIZE);
   es_blob_t ticket       = {NULL, 0};
   u64 ticket_size, tmd_size, certs_offset, certs_size;

   ticket_size = pieces_add_file(pieces, address, WII_PARTITION_TICKET_SIZE,
         root_path_of(root, "ticket.bin"));
   if (es_blob_resize(&ticket, (size_t)ticket_size))
   {
      read_file(root->path, ticket.bytes, ticket.size);
      if (es_ticket_is_valid(&ticket))
         es_ticket_title_key(&ticket, es_ticket_is_devkit(&ticket), partition->key);
      es_blob_free(&ticket);
   }
   tmd_size     = pieces_add_file(pieces, address + TMD_OFFSET, ES_MAX_TMD_SIZE,
         root_path_of(root, "tmd.bin"));
   certs_offset = common_align_up_u64(TMD_OFFSET + tmd_size, 0x20);
   certs_size   = pieces_add_file(pieces, address + certs_offset,
         certs_offset < H3_OFFSET ? H3_OFFSET - certs_offset : 0, root_path_of(root, "cert.bin"));
   pieces_add_file(pieces, address + H3_OFFSET, WII_PARTITION_H3_SIZE,
         root_path_of(root, "h3.bin"));

   if (header)
   {
      common_write_be32(header, (u32)tmd_size);
      common_write_be32(header + 0x04, TMD_OFFSET >> 2);
      common_write_be32(header + 0x08, (u32)certs_size);
      common_write_be32(header + 0x0C, (u32)(certs_offset >> 2));
      common_write_be32(header + 0x10, H3_OFFSET >> 2);
      common_write_be32(header + 0x14, DATA_OFFSET >> 2);
      common_write_be32(header + 0x18,
            (u32)(partition->data_size / DISC_WII_BLOCK_DATA_SIZE * WII_BLOCK_SIZE >> 2));
   }
   pieces_add(pieces, address + WII_PARTITION_TICKET_SIZE,
         WII_PARTITION_HEADER_SIZE - WII_PARTITION_TICKET_SIZE, PIECE_MEMORY, header);
}

/* The table is in two: up to 3 partitions, of the types that have names, and the rest */
#define TABLE_ADDRESS       0x40000
#define TABLE_FIRST_ENTRIES 0x20
#define TABLE_REST_ENTRIES  0x40

static bool add_partitions(dir_disc_t *disc, const partition_root_t *roots, u32 count)
{
   u64 address   = 0x50000; /* where an update partition usually is */
   u32 num_first = 0;
   u32 i, table_size;
   u8 *table;

   while (num_first < count && num_first < 3 && roots[num_first].type <= PARTITION_CHANNEL)
      num_first++;
   table_size       = TABLE_REST_ENTRIES + (count - num_first) * 8;
   table            = (u8*)calloc(1, table_size);
   disc->partitions = (dir_partition_t*)calloc(count, sizeof(*disc->partitions));
   if (!table || !disc->partitions)
   {
      free(table);
      return false;
   }
   common_write_be32(table, num_first);
   common_write_be32(table + 4, (TABLE_ADDRESS + TABLE_FIRST_ENTRIES) >> 2);
   if (count > num_first)
   {
      common_write_be32(table + 8, count - num_first);
      common_write_be32(table + 12, (TABLE_ADDRESS + TABLE_REST_ENTRIES) >> 2);
   }

   for (i = 0; i < count; i++)
   {
      dir_partition_t *const partition = &disc->partitions[disc->num_partitions++];
      u8 *const entry                  = table + (i < num_first
                                                      ? TABLE_FIRST_ENTRIES + i * 8
                                                      : TABLE_REST_ENTRIES + (i - num_first) * 8);
      u64 raw_size;
      if (!make_partition(&partition->pieces, &partition->data_size, &roots[i].root, true))
      {
         free(table);
         return false;
      }
      /* where a game partition usually is */
      if (roots[i].type == PARTITION_GAME && address < 0xF800000)
         address = 0xF800000;
      common_write_be32(entry, (u32)(address >> 2));
      common_write_be32(entry + 4, roots[i].type);

      partition->data_offset = address + DATA_OFFSET;
      partition->data_size =
            (partition->data_size + DISC_WII_BLOCK_DATA_SIZE - 1) / DISC_WII_BLOCK_DATA_SIZE *
            DISC_WII_BLOCK_DATA_SIZE;
      raw_size = partition->data_size / DISC_WII_BLOCK_DATA_SIZE * WII_BLOCK_SIZE;
      add_partition_header(disc, partition, &roots[i].root, address);
      pieces_add_partition(&disc->pieces, partition->data_offset, raw_size, i);
      address = common_align_up_u64(partition->data_offset + raw_size, 0x10000);
   }
   disc->size = address;
   pieces_add(&disc->pieces, TABLE_ADDRESS, table_size, PIECE_MEMORY, table);
   return !disc->pieces.has_failed;
}

/* ---- */

static bool is_separator(char c)
{
#ifdef _WIN32
   return c == '/' || c == '\\';
#else
   return c == '/';
#endif
}

/* The length of the path of the root of what has path as its sys/main.dol; 0 when it is not that */
static size_t game_root_length(const char *path)
{
   static const char name[] = "/sys/main.dol";
   const size_t length      = strlen(path);
   const size_t name_length = sizeof(name) - 1;
   size_t i;
   if (length < name_length)
      return 0;
   for (i = 0; i < name_length; i++)
   {
      const char c = path[length - name_length + i];
      if (c != name[i] && !(is_separator(c) && is_separator(name[i])))
         return 0;
   }
   return length - name_length + 1;
}

disc_blob_t *disc_blob_open_directory(const char *path)
{
   const size_t root_length = game_root_length(path);
   root_path_t root;
   u8 boot[BOOT_SIZE] = {0};
   dir_disc_t *disc;
   bool is_wii;
   bool done = false;

   if (!root_length || !root_path_init(&root, path, root_length))
      return NULL;
   if (read_file(root_path_of(&root, "sys/boot.bin"), boot, sizeof(boot)) < 0x20 ||
         !(disc = (dir_disc_t*)calloc(1, sizeof(*disc))))
   {
      free(root.path);
      return NULL;
   }
   retro_atomic_int_init(&disc->refs, 1);

   is_wii = common_read_be32(boot + DISC_WII_MAGIC_ADDRESS) == DISC_WII_MAGIC;
   if (is_wii == (common_read_be32(boot + DISC_GAMECUBE_MAGIC_ADDRESS) == DISC_GAMECUBE_MAGIC))
      log_error("Couldn't detect disc type based on disc header", root.path);
   if (!is_wii)
      done = make_partition(&disc->pieces, &disc->size, &root, false);
   else
   {
      partition_root_t *roots;
      size_t disc_root_length = root_length >= 2 ? root_length - 1 : strlen(path);
      u32 count, i;
      while (disc_root_length && !is_separator(path[disc_root_length - 1]))
         disc_root_length--;
      add_disc_header(disc, &root, boot);
      add_region_data(disc, &root);
      root_path_of(&root, "");
      roots = find_partitions(&root, disc_root_length, &count);
      done  = roots && add_partitions(disc, roots, count);
      for (i = 0; i < count; i++)
         free(roots[i].root.path);
      free(roots);
   }
   free(root.path);
   if (done)
      return dir_new(disc);
   dir_disc_release(disc);
   return NULL;
}
