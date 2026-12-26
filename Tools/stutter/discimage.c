/* discimage: makes discs up, writes them in every image format, and reads
 * them back through the disc readers.
 *
 *    discimage <directory> [rounds] [seed]
 *
 * It checks that
 *  - a plain image, one in parts, a CISO, GCZ, TGC, WBFS, NFS, WIA and RVZ
 *    give the bytes that went into them, read, lent, through a copy of the
 *    reader and through the cache in memory, and nothing past their end;
 *  - a Wii partition gives the data that was hashed and encrypted into it;
 *  - the files are found where they were put;
 *  - a disc made of a directory's files has them, and as an image of what it
 *    reads as is the same disc;
 *  - a WAD gives its parts, and the common key its contents were encrypted by;
 *  - a Triforce's has none where the media board has its own memory;
 *  - images that are damaged or cut short are read no further than they go;
 *  - what the discs and the WADs tell of themselves is as when the digests
 *    below were taken, which was from the C++ this came from.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <encodings/deflate.h>
#include <file/file_path.h>
#include <lrc_hash.h>
#include <retro_timers.h>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/FS/FsCore.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/IOSC.h"
#include "DiscIO/Blob.h"
#include "DiscIO/Volume.h"

#define COUNT(a)     (sizeof(a) / sizeof((a)[0]))
#define BLOCK        0x8000
#define BLOCK_HASHES 0x400
#define BLOCK_DATA   0x7C00
#define GROUP_BLOCKS 64
#define PATH_SIZE    1024

static int s_failures;
static u32 s_digest;
static const char *s_format = "";

static void fail(const char *what, u64 where)
{
   if (s_failures++ < 20)
      printf("%s: %s (%lx)\n", s_format, what, (unsigned long)where);
}

static void note(u32 v)
{
   s_digest = (s_digest ^ v) * 0x01000193;
   s_digest ^= s_digest >> 15;
}

static void note64(u64 v)
{
   note((u32)(v >> 32));
   note((u32)v);
}

static void note_bytes(const u8 *data, size_t size)
{
   size_t i;
   for (i = 0; i < size; i++)
      note(data[i]);
}

/* ---- Made-up numbers. No expression takes more than one: their order would be the compiler's. */

static u32 s_seed;

static u32 any(void)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed;
}

static u32 below(u32 n)
{
   return (any() >> 7) % n;
}

static void any_bytes(u8 *data, size_t size)
{
   size_t i;
   for (i = 0; i < size; i++)
      data[i] = (u8)(any() >> 11);
}

/* Runs of nothing, of one byte and of anything */
static void fill(u8 *data, size_t size)
{
   size_t at = 0;
   while (at < size)
   {
      const u32 length = 1 + below(0x18000);
      const size_t n   = length < size - at ? length : size - at;
      switch (below(3))
      {
      case 0:
         memset(data + at, 0, n);
         break;
      case 1:
         memset(data + at, (int)below(256), n);
         break;
      default:
         any_bytes(data + at, n);
         break;
      }
      at += n;
   }
}

/* ---- What the disc code calls */

config_bool_t MAIN_LOAD_GAME_INTO_MEMORY;
retro_atomic_64_t common_config_version = 1;
static bool s_cached;
static u8 s_common_keys[2][IOSC_NUM_COMMON_KEYS][IOSC_AES128_KEY_SIZE];

/* read anew each time */
bool config_reread_bool(config_bool_t *setting)
{
   return setting == &MAIN_LOAD_GAME_INTO_MEMORY && s_cached;
}

const uint8_t *iosc_common_key(bool is_devkit, unsigned index)
{
   return index < IOSC_NUM_COMMON_KEYS ? s_common_keys[is_devkit][index] : NULL;
}

void iosc_decrypt_shared(const iosc_t *iosc, const uint8_t *public_key, uint8_t *iv,
      uint8_t *key)
{
   (void)iosc;
   (void)public_key;
   (void)iv;
   (void)key;
}

int common_cpu_has_crc32(void)
{
   return 0;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
   return true;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

/* What the same files have for the NAND, never called here */

int common_cpu_has_crc_fold(void)
{
   return 0;
}

void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   (void)p;
   (void)data;
   (void)size;
}

nand_fs_result_t nand_fs_create_and_open(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_modes_t modes, uint32_t *fd)
{
   (void)fs;
   (void)uid;
   (void)gid;
   (void)path;
   (void)modes;
   (void)fd;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_close(nand_fs_t *fs, uint32_t fd)
{
   (void)fs;
   (void)fd;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_write(nand_fs_t *fs, uint32_t fd, const void *data, uint32_t size,
      uint32_t *bytes_written)
{
   (void)fs;
   (void)fd;
   (void)data;
   (void)size;
   (void)bytes_written;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_seek(nand_fs_t *fs, uint32_t fd, uint32_t offset, uint32_t whence,
      uint32_t *new_offset)
{
   (void)fs;
   (void)fd;
   (void)offset;
   (void)whence;
   (void)new_offset;
   return NAND_FS_INVALID;
}

nand_fs_result_t nand_fs_rename(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path)
{
   (void)fs;
   (void)uid;
   (void)gid;
   (void)old_path;
   (void)new_path;
   return NAND_FS_INVALID;
}

int64_t fs_core_open(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path, uint8_t mode,
      uint64_t *ticks)
{
   (void)core;
   (void)uid;
   (void)gid;
   (void)path;
   (void)mode;
   (void)ticks;
   return -1;
}

int32_t fs_core_close(fs_core_t *core, uint64_t fd, uint64_t *ticks)
{
   (void)core;
   (void)fd;
   (void)ticks;
   return -1;
}

int32_t fs_core_read(fs_core_t *core, uint64_t fd, void *data, uint32_t size, uint64_t *ticks)
{
   (void)core;
   (void)fd;
   (void)data;
   (void)size;
   (void)ticks;
   return -1;
}

/* ---- Files */

static char s_directory[PATH_SIZE / 2];

static const char *path_of(const char *name)
{
   static char paths[4][PATH_SIZE];
   static unsigned next;
   char *const path = paths[next++ % 4];
   snprintf(path, PATH_SIZE, "%s/%s", s_directory, name);
   return path;
}

static void write_file(const char *path, const u8 *data, size_t size)
{
   FILE *const file = fopen(path, "wb");
   if (!file || fwrite(data, 1, size, file) != size)
   {
      printf("cannot write %s\n", path);
      exit(1);
   }
   fclose(file);
}

/* ---- What a disc or a partition has: its headers, an apploader, an executable and files */

typedef struct made_file
{
   u32 offset;
   u32 size;
   char path[128];
} made_file_t;

typedef struct contents
{
   u8 *data;
   u32 size;
   bool is_wii;
   made_file_t files[96];
   u32 num_files;
   u8 *fst;
   u32 num_entries;
   char names[4096];
   u32 names_size;
   u32 file_area;
   bool has_boot_id;
} contents_t;

/* One of the FST's own characters and what it is in UTF-8 */
static u32 make_name(char *own, char *utf8)
{
   static const char letters[] = "abcdefgxyzABCXYZ0123456789._-";
   u32 length                  = 1 + below(10);
   u32 n                       = 0;
   *utf8                       = '\0';
   while (length--)
   {
      if (!below(12))
      {
         memcpy(own + n, "\x83\x41", 2); /* a katakana A */
         strcat(utf8, "\xE3\x82\xA2");
         n += 2;
      }
      else
      {
         const char letter[2] = {letters[below(sizeof(letters) - 1)], '\0'};
         own[n++]             = letter[0];
         strcat(utf8, letter);
      }
   }
   own[n] = '\0';
   return n + 1;
}

static u32 make_entry(contents_t *c, const char *name, u32 name_size, bool is_directory)
{
   u8 *const entry = c->fst + c->num_entries * 12;
   common_write_be32(entry, c->names_size | (is_directory ? 0x01000000 : 0));
   memcpy(c->names + c->names_size, name, name_size);
   c->names_size += name_size;
   return c->num_entries++;
}

static void make_file(contents_t *c, const char *name, u32 name_size, const char *path, u32 size)
{
   const u32 entry         = make_entry(c, name, name_size, false);
   made_file_t *const file = &c->files[c->num_files++];
   const u32 room          = c->size - c->file_area - size;
   const u32 offset        = (c->file_area + below(room)) & ~31u;
   file->offset            = offset;
   file->size              = size;
   snprintf(file->path, sizeof(file->path), "%s", path);
   common_write_be32(c->fst + entry * 12 + 4, offset >> (c->is_wii ? 2 : 0));
   common_write_be32(c->fst + entry * 12 + 8, size);
}

static void make_directory(contents_t *c, u32 index, const char *path, unsigned depth)
{
   u32 count = below(depth ? 5 : 14);
   while (count-- && c->num_files < 90)
   {
      char own[32], utf8[64], full[128];
      const u32 name_size = make_name(own, utf8);
      snprintf(full, sizeof(full), "%s%s", path, utf8);
      if (depth < 3 && !below(3))
      {
         const u32 directory = make_entry(c, own, name_size, true);
         common_write_be32(c->fst + directory * 12 + 4, index);
         strncat(full, "/", sizeof(full) - strlen(full) - 1);
         make_directory(c, directory, full, depth + 1);
         common_write_be32(c->fst + directory * 12 + 8, c->num_entries);
      }
      else
      {
         const u32 size = below(5) ? below(0x20000) : 0;
         make_file(c, own, name_size, full, size);
      }
   }
}

static void make_boot_id(u8 *out)
{
   static const u8 regions[] = {0x02, 0x08, 0x0E, 0x0C, 0x55};
   static const char makers[] = "SHNX";
   memset(out, 0, 0x1E0);
   memcpy(out, "BTID", 4);
   memcpy(out + 0x30, "SBAA", 4);
   out[0x32] = (u8)('A' + below(26));
   out[0x33] = (u8)('0' + below(10));
   out[0x38] = regions[below(COUNT(regions))];
   out[0x60] = (u8)makers[below(4)];
}

static void make_contents(contents_t *c, u32 size, bool is_wii)
{
   static const char ids[][7] = {"DTLX01", "GNHE5d", "GAAE01", "RXXP/.", "GZZJ8P"};
   const u32 dol              = 0x2440 + 0x20 + below(8) * 0x20 + 0x100;
   const u32 fst              = dol + 0x4000;
   u32 i, end;
   u8 *d;

   memset(c, 0, sizeof(*c));
   c->data   = d = (u8*)malloc(size);
   c->size   = size;
   c->is_wii = is_wii;
   c->fst    = (u8*)calloc(1, 0x4000);
   if (!c->data || !c->fst)
      exit(1);
   fill(d, size);

   memset(d, 0, 0x440);
   memcpy(d, ids[below(COUNT(ids))], 6);
   d[7] = (u8)below(0x40);
   common_write_be32(d + (is_wii ? 0x18 : 0x1C), is_wii ? DISC_WII_MAGIC : DISC_GAMECUBE_MAGIC);
   strcpy((char*)d + 0x20, "a disc that was made up");
   common_write_be32(d + 0x420, below(16) || is_wii ? dol >> (is_wii ? 2 : 0) : 0);
   common_write_be32(d + 0x424, fst >> (is_wii ? 2 : 0));
   common_write_be32(d + 0x444, below(2) ? 0x01800000 : 0);
   common_write_be32(d + 0x458, below(7));
   common_write_be32(d + 0x2440 + 0x14, below(0x80));
   common_write_be32(d + 0x2440 + 0x18, below(0x80));
   for (i = 0; i < 18; i++)
   {
      common_write_be32(d + dol + i * 4, 0x100 + below(0x1000));
      common_write_be32(d + dol + 0x90 + i * 4, below(0x1000));
   }

   c->file_area = fst + 0x5000;
   make_entry(c, "", 1, true);
   c->names_size = 0;
   if (!is_wii && !below(4))
   {
      make_file(c, "Boot.id", 8, "Boot.id", 0x1E0);
      c->has_boot_id = true;
   }
   make_directory(c, 0, "", 0);
   common_write_be32(c->fst + 8, c->num_entries);
   end = c->num_entries * 12 + ((c->names_size + 1 + 3) & ~3u);
   memcpy(d + fst, c->fst, c->num_entries * 12);
   memset(d + fst + c->num_entries * 12, 0, end - c->num_entries * 12);
   memcpy(d + fst + c->num_entries * 12, c->names, c->names_size);
   common_write_be32(d + 0x428, end >> (is_wii ? 2 : 0));
   common_write_be32(d + 0x42C, end >> (is_wii ? 2 : 0));
   if (c->has_boot_id)
      make_boot_id(d + c->files[0].offset);
}

static void free_contents(contents_t *c)
{
   free(c->data);
   free(c->fst);
}

/* ---- A disc */

typedef struct partition
{
   contents_t contents;
   u32 offset;
   u32 data_offset;
   u32 num_blocks;
   u8 key[16];
} partition_t;

typedef struct disc
{
   bool is_wii;
   u8 *data;
   u32 size;
   u8 *plain; /* a Wii disc's not encrypted, as NFS has it */
   contents_t gc;
   partition_t partitions[3];
   u32 num_partitions;
} disc_t;

/* The hashes of a group, the plain way: one block after the other */
static void hash_group(const partition_t *p, u32 group, u8 (*out)[BLOCK_HASHES])
{
   static const u8 nothing[BLOCK_DATA];
   u32 i, k;
   memset(out, 0, GROUP_BLOCKS * BLOCK_HASHES);
   for (i = 0; i < GROUP_BLOCKS; i++)
   {
      const u8 *const data =
            group + i < p->num_blocks ? p->contents.data + (group + i) * BLOCK_DATA : nothing;
      u8 hash[20];
      for (k = 0; k < 31; k++)
         SHA1Digest(data + k * 0x400, 0x400, out[i] + k * 20);
      SHA1Digest(out[i], 31 * 20, hash);
      for (k = i & ~7u; k < (i & ~7u) + 8; k++)
         memcpy(out[k] + 0x280 + i % 8 * 20, hash, 20);
      if (i % 8 != 7)
         continue;
      SHA1Digest(out[i] + 0x280, 8 * 20, hash);
      for (k = 0; k < GROUP_BLOCKS; k++)
         memcpy(out[k] + 0x340 + i / 8 * 20, hash, 20);
   }
}

static void make_ticket(u8 *ticket, u8 *key, u64 title_id, bool is_signed)
{
   const u32 devkit = below(2);
   const u32 index  = below(IOSC_NUM_COMMON_KEYS);
   struct aes_ctx aes;
   u8 iv[16] = {0};
   memset(ticket, 0, sizeof(es_ticket_t));
   common_write_be32(ticket, ES_SIGNATURE_RSA2048);
   if (is_signed)
      any_bytes(ticket + 4, 0x100);
   strcpy((char*)ticket + 0x140,
         devkit ? "Root-CA00000002-XS00000006" : "Root-CA00000001-XS00000003");
   any_bytes(key, 16);
   common_write_be32(ticket + offsetof(es_ticket_t, title_id), (u32)(title_id >> 32));
   common_write_be32(ticket + offsetof(es_ticket_t, title_id) + 4, (u32)title_id);
   ticket[offsetof(es_ticket_t, common_key_index)] = (u8)index;
   memcpy(iv, ticket + offsetof(es_ticket_t, title_id), 8);
   aes_init(&aes, s_common_keys[devkit][index], 16);
   aes_cbc_encrypt(&aes, iv, key, ticket + offsetof(es_ticket_t, title_key), 16);
}

static u32 make_tmd(u8 *tmd, u32 num_contents)
{
   const u32 size = (u32)(sizeof(es_tmd_header_t) + num_contents * sizeof(es_content_t));
   any_bytes(tmd, size);
   common_write_be32(tmd, ES_SIGNATURE_RSA2048);
   common_write_be32(tmd + offsetof(es_tmd_header_t, title_id), 0x00010001);
   memcpy(tmd + offsetof(es_tmd_header_t, title_id) + 4, below(2) ? "WAAE" : "\0\0\0\2", 4);
   common_write_be16(tmd + offsetof(es_tmd_header_t, num_contents), (u16)num_contents);
   common_write_be16(tmd + offsetof(es_tmd_header_t, region), (u16)below(6));
   return size;
}

static void encrypt_partition(disc_t *disc, const partition_t *p)
{
   static u8 hashes[GROUP_BLOCKS][BLOCK_HASHES];
   struct aes_ctx aes;
   u32 i;
   aes_init(&aes, p->key, 16);
   for (i = 0; i < p->num_blocks; i++)
   {
      u8 *const plain = disc->plain + p->data_offset + i * BLOCK;
      u8 *const out   = disc->data + p->data_offset + i * BLOCK;
      u8 iv[16]       = {0};
      if (i % GROUP_BLOCKS == 0)
         hash_group(p, i, hashes);
      memcpy(plain, hashes[i % GROUP_BLOCKS], BLOCK_HASHES);
      memcpy(plain + BLOCK_HASHES, p->contents.data + i * BLOCK_DATA, BLOCK_DATA);
      aes_cbc_encrypt(&aes, iv, plain, out, BLOCK_HASHES);
      memcpy(iv, out + 0x3D0, 16);
      aes_cbc_encrypt(&aes, iv, plain + BLOCK_HASHES, out + BLOCK_HASHES, BLOCK_DATA);
   }
}

static void make_partition(disc_t *disc, partition_t *p, u32 *end)
{
   p->offset      = *end;
   p->data_offset = p->offset + 0x20000;
   p->num_blocks  = 8 + below(below(3) ? 20 : 90);
   make_contents(&p->contents, p->num_blocks * BLOCK_DATA, true);
   *end = (p->data_offset + p->num_blocks * BLOCK + 0xFFFF) & ~0xFFFFu;
   (void)disc;
}

/* What is before the partition's data */
static void make_partition_header(u8 *data, partition_t *p, u32 type)
{
   u8 *const header = data + p->offset;
   u32 tmd_size;
   make_ticket(header, p->key, ((u64)0x00010000 << 32) | (0x52414141 + type), true);
   tmd_size = make_tmd(header + 0x2C0, 1 + below(4));
   common_write_be32(header + 0x2A4, tmd_size);
   common_write_be32(header + 0x2A8, 0x2C0 >> 2);
   common_write_be32(header + 0x2AC, 0x700);
   common_write_be32(header + 0x2B0, 0x1000 >> 2);
   common_write_be32(header + 0x2B4, 0x4000 >> 2);
   common_write_be32(header + 0x2B8, 0x20000 >> 2);
   common_write_be32(header + 0x2BC, p->num_blocks * BLOCK >> 2);
}

static void make_wii_disc(disc_t *disc)
{
   static const u32 types[] = {1, 0, 2};
   u32 end                  = 0x50000;
   u32 i;

   disc->num_partitions = 1 + below(3);
   for (i = 0; i < disc->num_partitions; i++)
      make_partition(disc, &disc->partitions[i], &end);
   disc->size  = end;
   disc->data  = (u8*)malloc(end);
   disc->plain = (u8*)malloc(end);
   if (!disc->data || !disc->plain)
      exit(1);
   fill(disc->data, end);
   memcpy(disc->data, disc->partitions[0].contents.data, 0x440);
   disc->data[0x60] = 0;
   disc->data[0x61] = 0;
   common_write_be32(disc->data + 0x4E000, below(7));
   memset(disc->data + 0x40000, 0, 0x100);
   common_write_be32(disc->data + 0x40000, disc->num_partitions);
   common_write_be32(disc->data + 0x40004, 0x40020 >> 2);
   for (i = 0; i < disc->num_partitions; i++)
   {
      const u32 type = types[(i + (disc->num_partitions == 1)) % 3];
      common_write_be32(disc->data + 0x40020 + i * 8, disc->partitions[i].offset >> 2);
      common_write_be32(disc->data + 0x40024 + i * 8, type);
      make_partition_header(disc->data, &disc->partitions[i], type);
   }
   memcpy(disc->plain, disc->data, end);
   disc->plain[0x61] = 1;
   for (i = 0; i < disc->num_partitions; i++)
      encrypt_partition(disc, &disc->partitions[i]);
}

static void make_disc(disc_t *disc, bool is_wii)
{
   memset(disc, 0, sizeof(*disc));
   disc->is_wii = is_wii;
   if (is_wii)
   {
      make_wii_disc(disc);
      return;
   }
   make_contents(&disc->gc, 0x100000 + below(0x180000), false);
   disc->data = disc->gc.data;
   disc->size = disc->gc.size;
}

static void free_disc(disc_t *disc)
{
   u32 i;
   if (!disc->is_wii)
   {
      free_contents(&disc->gc);
      return;
   }
   for (i = 0; i < disc->num_partitions; i++)
      free_contents(&disc->partitions[i].contents);
   free(disc->data);
   free(disc->plain);
}

/* ---- Reads */

static u8 s_buffer[0x300000];

/* A range within size bytes, of the sizes there are: a word, some of a block, blocks */
static void any_range(u64 size, u64 *offset, u32 *length)
{
   static const u32 most[] = {4, 0x20, 0x800, 0x8000, 0x20000, 0x280000};
   u32 n                   = 1 + below(most[below(COUNT(most))]);
   if (n > size)
      n = (u32)size;
   *offset = below((u32)(size - n) + 1);
   if (below(3))
      *offset &= ~(u64)(BLOCK - 1);
   if (!below(8))
      *offset = size - n;
   *length = n;
}

static void check_blob_reads(disc_blob_t *blob, const u8 *data, u32 size, unsigned count)
{
   while (count--)
   {
      u64 offset;
      u32 length;
      const u8 *view;
      any_range(size, &offset, &length);
      /* the headers too */
      if (!count)
         offset = 0;
      if (!disc_blob_read(blob, offset, length, s_buffer) ||
            memcmp(s_buffer, data + offset, length))
         fail("a read is wrong", offset);
      disc_blob_prefetch(blob, offset, length);
      view = disc_blob_view(blob, offset, length);
      if (view && memcmp(view, data + offset, length))
         fail("what is lent is wrong", offset);
   }
}

/* The cache in memory, while it is being filled and after that */
static void check_blob_cached(const disc_blob_t *blob, const u8 *data, u32 size, bool scrub)
{
   disc_blob_t *const cached = disc_blob_cached(disc_blob_copy(blob), scrub);
   disc_blob_t *copy;
   unsigned tries = 0;
   if (!cached)
   {
      fail("no cache", 0);
      return;
   }
   check_blob_reads(cached, data, size, 6);
   copy = disc_blob_copy(cached);
   while (!scrub && !disc_blob_view(cached, 0, size) && tries++ < 5000)
      retro_sleep(1);
   if (!scrub && tries >= 5000)
      fail("the cache is not filled", 0);
   /* what is left out of it cannot be waited for, but it is there soon */
   if (scrub)
      retro_sleep(20);
   disc_blob_close(cached);
   if (copy)
      check_blob_reads(copy, data, size, 30);
   else
      fail("no copy of a cached reader", 0);
   disc_blob_close(copy);
}

/* What path has is data, and goes on with zeros after that where its size is more */
static void check_blob(const char *path, const u8 *data, u32 size, bool has_end)
{
   disc_blob_t *const blob = disc_blob_open(path);
   disc_blob_t *copy;
   if (!blob)
   {
      fail("it does not open", 0);
      return;
   }
   check_blob_reads(blob, data, size, 12);
   copy = disc_blob_copy(blob);
   if (copy)
      check_blob_reads(copy, data, size, 6);
   else
      fail("no copy of the reader", 0);
   disc_blob_close(copy);
   if (has_end && (disc_blob_read(blob, size, 1, s_buffer) ||
                        disc_blob_read(blob, size - 1, 2, s_buffer) ||
                        disc_blob_read(blob, ~(u64)0, 2, s_buffer) ||
                        disc_blob_view(blob, size - 1, 2)))
      fail("a read past its end is done", size);
   if (has_end && !disc_blob_read(blob, size, 0, s_buffer))
      fail("a read of nothing is not done", size);
   if (has_end)
      check_blob_cached(blob, data, size, below(2) != 0);
   disc_blob_close(blob);
}

/* All that a volume tells of itself but for its data */
static void survey(const disc_volume_t *volume, bool is_wad)
{
   const u32 count = is_wad ? 0 : disc_volume_num_partitions(volume);
   u32 i, k;
   char text[256];
   u16 revision;
   u64 title_id;
   bool accurate;

   note(disc_volume_region(volume));
   note(disc_volume_platform(volume));
   note(disc_volume_is_datel(volume));
   note(disc_volume_is_directory(volume));
   note(disc_volume_has_wii_hashes(volume));
   note(disc_volume_memory_size(volume));
   note(count);
   note64(disc_volume_game_partition(volume));
   for (i = 0; i <= count; i++)
   {
      const u64 partition    = i < count ? disc_volume_partition(volume, i) : DISC_PARTITION_NONE;
      const es_blob_t *tmd    = disc_volume_tmd(volume, partition);
      const es_blob_t *ticket = disc_volume_ticket(volume, partition);
      disc_volume_game_id(volume, partition, text, sizeof(text));
      note_bytes((const u8*)text, strlen(text));
      disc_volume_gametdb_id(volume, partition, text, sizeof(text));
      note_bytes((const u8*)text, strlen(text));
      note(disc_volume_revision(volume, partition, &revision) ? revision : 0x10000);
      note64(disc_volume_title_id(volume, partition, &title_id) ? title_id : 1);
      note_bytes(tmd->bytes, tmd->size);
      note_bytes(ticket->bytes, ticket->size);
      if (is_wad)
         continue;
      for (k = 0; k < 20; k++)
      {
         const u64 offset = below(0x300000);
         u64 file_offset, end, next;
         u32 file_size;
         note64(disc_volume_raw_offset(volume, partition, offset));
         if (!disc_volume_file_at(volume, partition, offset, &file_offset, &file_size, text,
                   sizeof(text)))
            continue;
         note64(file_offset);
         note(file_size);
         note_bytes((const u8*)text, strlen(text));
         /* the byte after it is another's, or nothing's */
         end = file_offset + file_size;
         if (disc_volume_file_at(volume, partition, end, &next, &file_size, text, sizeof(text)) &&
               (next > end || next + file_size <= end))
            fail("a file is found past its end", next);
      }
   }
   note64(disc_volume_data_size(volume, &accurate));
   note(accurate);
   if (!is_wad)
      note64(disc_volume_biggest_offset(volume));
}

static void check_partition(const disc_volume_t *volume, u64 partition, const contents_t *c)
{
   unsigned i;
   char path[256];
   u64 offset;
   u32 size;
   for (i = 0; i < 20; i++)
   {
      const u8 *view;
      any_range(c->size, &offset, &size);
      if (!disc_volume_read(volume, partition, offset, size, s_buffer) ||
            memcmp(s_buffer, c->data + offset, size))
         fail("a read of a partition is wrong", offset);
      disc_volume_prefetch(volume, partition, offset, size);
      view = disc_volume_view(volume, partition, offset, size);
      if (view && memcmp(view, c->data + offset, size))
         fail("what is lent of a partition is wrong", offset);
   }
   for (i = 0; i < c->num_files; i++)
   {
      const made_file_t *const file = &c->files[i];
      u32 k;
      if (!file->size)
         continue;
      if (!disc_volume_file_at(volume, partition, file->offset + file->size - 1, &offset, &size,
                path, sizeof(path)))
      {
         fail("a file is not found", file->offset);
         continue;
      }
      /* the files are over one another */
      for (k = 0; k < c->num_files; k++)
      {
         if (!strcmp(c->files[k].path, path) && c->files[k].offset == offset &&
               c->files[k].size == size)
            break;
      }
      if (k == c->num_files)
         fail("a file is wrong", file->offset);
   }
}

static void check_volume(const char *path, const disc_t *disc)
{
   disc_volume_t *volume;
   u32 i;
   s_cached = !below(4);
   volume   = disc_volume_open_disc(path);
   if (!volume)
   {
      fail("it is no disc", 0);
      return;
   }
   survey(volume, false);
   if (!disc->is_wii)
      check_partition(volume, DISC_PARTITION_NONE, &disc->gc);
   else if (disc_volume_num_partitions(volume) != disc->num_partitions)
      fail("the count of the partitions is wrong", disc_volume_num_partitions(volume));
   for (i = 0; i < disc->num_partitions; i++)
      check_partition(volume, disc->partitions[i].offset, &disc->partitions[i].contents);
   if (disc_volume_read(volume, 0x12340, 0, 4, s_buffer))
      fail("a partition that is not there is read", 0);
   disc_volume_close(volume);
}

/* ---- Images that are damaged */

/* What has come of it is not in the digest, nor in the numbers after it */
static void damage(const char *path)
{
   FILE *file = fopen(path, "rb");
   u32 size, count, i;
   u8 *data;
   disc_volume_t *volume;
   const u32 digest = s_digest;
   const u32 seed   = s_seed;

   if (!file)
      return;
   fseek(file, 0, SEEK_END);
   size = (u32)ftell(file);
   fseek(file, 0, SEEK_SET);
   if (!size || !(data = (u8*)malloc(size)))
   {
      fclose(file);
      return;
   }
   count = (u32)fread(data, 1, size, file);
   fclose(file);
   for (i = 1 + below(12); i; i--)
   {
      static const u32 areas[] = {0x40, 0x200, 0x800, 0x8000, 0x60000};
      const u32 area           = areas[below(COUNT(areas))];
      const u32 at             = below(area < size ? area : size);
      data[at]                 = below(2) ? (u8)below(256) : below(2) ? 0xFF : 0;
   }
   if (!below(3))
      count = below(size) + 1;
   write_file(path, data, count);
   free(data);

   s_cached = !below(4);
   volume   = disc_volume_open_disc(path);
   if (volume)
   {
      survey(volume, false);
      for (i = 0; i < 30; i++)
      {
         const u32 n         = disc_volume_num_partitions(volume);
         const u32 index     = below(n + 1);
         const u64 partition = disc_volume_partition(volume, index);
         const u64 offset    = (u64)below(0x400000) << below(12);
         const u32 length    = below(0x20000);
         const u8 *view;
         disc_volume_read(volume, partition, offset, length, s_buffer);
         view = disc_volume_view(volume, partition, offset, length);
         if (view && length)
            memcpy(s_buffer, view, length);
         disc_volume_prefetch(volume, partition, offset, length);
      }
      disc_volume_close(volume);
   }
   s_digest = digest;
   s_seed   = seed;
}

static void check_image(const char *name, const disc_t *disc, const u8 *data, bool has_end)
{
   const char *const path = path_of(name);
   check_blob(path, data, disc->size, has_end);
   check_volume(path, disc);
}

/* ---- The formats */

static void put(FILE *file, const void *data, size_t size)
{
   if (size && fwrite(data, 1, size, file) != size)
   {
      printf("cannot write\n");
      exit(1);
   }
}

static FILE *create(const char *name)
{
   FILE *const file = fopen(path_of(name), "wb");
   if (!file)
   {
      printf("cannot create %s\n", name);
      exit(1);
   }
   return file;
}

static bool is_nothing(const u8 *data, size_t size)
{
   while (size && !data[size - 1])
      size--;
   return !size;
}

static void put_le32(u8 *out, u32 value)
{
   common_write_be32(out, common_swap32(value));
}

static void put_le64(u8 *out, u64 value)
{
   put_le32(out, (u32)value);
   put_le32(out + 4, (u32)(value >> 32));
}

static void test_plain(const disc_t *disc)
{
   s_format = "plain";
   write_file(path_of("a.iso"), disc->data, disc->size);
   check_image("a.iso", disc, disc->data, true);
   damage(path_of("a.iso"));
}

static void test_split(const disc_t *disc)
{
   const u32 parts = 2 + below(3);
   u32 at          = 0;
   u32 i;
   char name[32];
   s_format = "in parts";
   for (i = 0; i < parts; i++)
   {
      const u32 left = disc->size - at;
      const u32 n    = i + 1 == parts ? left : 0x100 + below(left / 2);
      snprintf(name, sizeof(name), "a.part%u.iso", (unsigned)i);
      write_file(path_of(name), disc->data + at, n);
      at += n;
   }
   check_image("a.part0.iso", disc, disc->data, true);
   for (i = 0; i < parts; i++)
   {
      snprintf(name, sizeof(name), "a.part%u.iso", (unsigned)i);
      remove(path_of(name));
   }
}

static void test_ciso(const disc_t *disc)
{
   const u32 block_size = 0x8000u << below(5);
   u8 *const header     = (u8*)calloc(1, 0x8000);
   FILE *const file     = create("a.ciso");
   u32 at;
   s_format = "CISO";
   if (!header)
      exit(1);
   memcpy(header, "CISO", 4);
   put_le32(header + 4, block_size);
   put(file, header, 0x8000);
   for (at = 0; at < disc->size; at += block_size)
   {
      const u32 left = disc->size - at;
      const u32 n    = left < block_size ? left : block_size;
      if (is_nothing(disc->data + at, n))
         continue;
      header[8 + at / block_size] = 1;
      put(file, disc->data + at, n);
      if (n < block_size)
      {
         memset(s_buffer, 0, block_size - n);
         put(file, s_buffer, block_size - n);
      }
   }
   fseek(file, 0, SEEK_SET);
   put(file, header, 0x8000);
   fclose(file);
   free(header);
   check_image("a.ciso", disc, disc->data, false);
   damage(path_of("a.ciso"));
}

/* The size when compressed; 0 when that is no less than size */
static size_t deflate_block(const u8 *data, size_t size, u8 *out)
{
   void *const stream = rdeflate_new(1 + (int)below(9), 15);
   size_t read, wrote, total = 0;
   int status;
   if (!stream)
      exit(1);
   rdeflate_set_in(stream, data, size);
   rdeflate_set_out(stream, out, size);
   do
   {
      read = wrote = 0;
      status       = rdeflate_process(stream, &read, &wrote);
      total += wrote;
   } while (status == RDEFLATE_PROCESS_NEXT && (read || wrote));
   rdeflate_free(stream);
   return status == RDEFLATE_PROCESS_END && total < size ? total : 0;
}

static void test_gcz(const disc_t *disc)
{
   const u32 block_size = 0x4000u << below(5);
   const u32 count      = (disc->size + block_size - 1) / block_size;
   u8 *const tables     = (u8*)malloc(32 + count * 12);
   u8 *const in         = (u8*)malloc(block_size * 2);
   FILE *const file     = create("a.gcz");
   u64 at               = 0;
   u32 i;
   s_format = "GCZ";
   if (!tables || !in)
      exit(1);
   fseek(file, 32 + (long)count * 12, SEEK_SET);
   for (i = 0; i < count; i++)
   {
      const u32 left = disc->size - i * block_size;
      const u8 *data = in + block_size;
      size_t size;
      memset(in, 0, block_size);
      memcpy(in, disc->data + i * block_size, left < block_size ? left : block_size);
      size = deflate_block(in, block_size, in + block_size);
      put_le64(tables + 32 + i * 8, at | (size ? 0 : (u64)1 << 63));
      if (!size)
      {
         data = in;
         size = block_size;
      }
      put_le32(tables + 32 + count * 8 + i * 4, common_hash_adler32(data, size));
      put(file, data, size);
      at += size;
   }
   put_le32(tables, 0xB10BC001);
   put_le32(tables + 4, 0);
   put_le64(tables + 8, at);
   put_le64(tables + 16, disc->size);
   put_le32(tables + 24, block_size);
   put_le32(tables + 28, count);
   fseek(file, 0, SEEK_SET);
   put(file, tables, 32 + count * 12);
   fclose(file);
   free(in);
   free(tables);
   check_image("a.gcz", disc, disc->data, true);
   damage(path_of("a.gcz"));
}

static void test_tgc(const disc_t *disc)
{
   const contents_t *const c = &disc->gc;
   const u32 header_size     = 0x8000u >> below(4);
   const u32 fst             = common_read_be32(disc->data + 0x424);
   /* the files' offsets are counted from somewhere else */
   const u32 real    = header_size + below(0x1000) * 4;
   const u32 virt    = below(0x10000) * 4;
   u8 *const data    = (u8*)calloc(1, header_size + disc->size);
   u8 *const entries = data + header_size + fst;
   u32 i;
   s_format = "TGC";
   if (!data)
      exit(1);
   memcpy(data + header_size, disc->data, disc->size);
   common_write_be32(data, 0xAE0F38A2);
   common_write_be32(data + 0x08, header_size);
   common_write_be32(data + 0x10, header_size + fst);
   common_write_be32(data + 0x14, common_read_be32(disc->data + 0x428));
   common_write_be32(data + 0x1C, common_read_be32(disc->data + 0x420) + header_size);
   common_write_be32(data + 0x24, real);
   common_write_be32(data + 0x34, virt);
   any_bytes(data + header_size + 0x420, 8);
   for (i = 0; i < c->num_entries; i++)
   {
      if (!entries[i * 12])
         common_write_be32(entries + i * 12 + 4,
               common_read_be32(entries + i * 12 + 4) + header_size - real + virt);
   }
   write_file(path_of("a.tgc"), data, header_size + disc->size);
   free(data);
   check_image("a.tgc", disc, disc->data, true);
   damage(path_of("a.tgc"));
}

static void test_wbfs(const disc_t *disc)
{
   const u32 shift        = 18 + below(4);
   const u32 cluster_size = 1u << shift;
   const u32 count        = (disc->size + cluster_size - 1) / cluster_size;
   const u32 parts        = 1 + below(3);
   u32 size               = (count + 1) * cluster_size;
   u8 *const data         = (u8*)calloc(1, size);
   u32 order[64];
   u32 at = 0;
   u32 i;
   s_format = "WBFS";
   if (!data || count > COUNT(order))
      exit(1);
   for (i = 0; i < count; i++)
      order[i] = i + 1;
   for (i = 0; i < count; i++)
   {
      const u32 with = below(count);
      const u32 own  = order[i];
      order[i]       = order[with];
      order[with]    = own;
   }
   memcpy(data, "WBFS", 4);
   common_write_be32(data + 4, size >> 9);
   data[8]  = 9;
   data[9]  = (u8)shift;
   data[12] = 1;
   memcpy(data + 0x200, disc->data, 0x100);
   for (i = 0; i < count; i++)
   {
      const u32 left = disc->size - i * cluster_size;
      common_write_be16(data + 0x300 + i * 2, (u16)order[i]);
      memcpy(data + order[i] * cluster_size, disc->data + i * cluster_size,
            left < cluster_size ? left : cluster_size);
   }
   for (i = 0; i < parts; i++)
   {
      const u32 left = size - at;
      const u32 n    = i + 1 == parts ? left : 0x80000 + below(left - 0x80000);
      char name[16]  = "a.wbfs";
      if (i)
         name[5] = (char)('0' + i);
      write_file(path_of(name), data + at, n);
      at += n;
      if (at + 0x80000 >= size && i + 1 < parts)
      {
         /* what is left is in the one after it */
         name[5] = (char)('1' + i);
         write_file(path_of(name), data + at, size - at);
         break;
      }
   }
   free(data);
   check_image("a.wbfs", disc, disc->data, false);
   damage(path_of("a.wbfs"));
   remove(path_of("a.wbf1"));
   remove(path_of("a.wbf2"));
}

/* The disc not encrypted, but the file with a key of its own */
static void test_nfs(const disc_t *disc)
{
   const u32 count = disc->size / BLOCK;
   u8 header[0x200];
   u8 *const block = (u8*)malloc(BLOCK);
   u8 key[16];
   struct aes_ctx aes;
   u32 ranges = 0;
   u32 at     = 0;
   disc_blob_t *blob;
   FILE *file;
   s_format = "NFS";
   if (!block)
      exit(1);
   path_mkdir(path_of("content"));
   path_mkdir(path_of("code"));
   any_bytes(key, sizeof(key));
   write_file(path_of("code/htk.bin"), key, sizeof(key));
   aes_init(&aes, key, 16);
   memset(header, 0, sizeof(header));
   memcpy(header, "EGGS", 4);
   file = create("content/hif_000000.nfs");
   put(file, header, sizeof(header));
   while (at < count)
   {
      /* the blocks that are nothing are left out where there is a range for the next */
      u32 end = at;
      if (ranges < 60 && is_nothing(disc->plain + at * BLOCK, BLOCK))
      {
         at++;
         continue;
      }
      while (end < count &&
             (ranges == 60 || !is_nothing(disc->plain + end * BLOCK, BLOCK)))
      {
         u8 iv[16] = {0};
         common_write_be32(iv + 12, end);
         memcpy(block, disc->plain + end * BLOCK, BLOCK);
         if (!end)
            block[0x61] = 0;
         aes_cbc_encrypt(&aes, iv, block, block, BLOCK);
         put(file, block, BLOCK);
         end++;
      }
      common_write_be32(header + 0x14 + ranges * 8, at);
      common_write_be32(header + 0x18 + ranges * 8, end - at);
      ranges++;
      at = end;
   }
   common_write_be32(header + 0x10, ranges);
   fseek(file, 0, SEEK_SET);
   put(file, header, sizeof(header));
   fclose(file);
   free(block);
   check_image("content/hif_000000.nfs", disc, disc->plain, false);
   blob = disc_blob_open(path_of("content/hif_000000.nfs"));
   if (blob)
      check_blob_cached(blob, disc->plain, disc->size, true);
   disc_blob_close(blob);
   damage(path_of("content/hif_000000.nfs"));
}

/* The blocks about the end of its first file: one of them is in two */
static void test_nfs_files(void)
{
   const u32 blocks_per_file = 0xFA00000 / BLOCK;
   u8 *const plain           = (u8*)malloc(6 * BLOCK);
   u8 *const data            = (u8*)malloc(6 * BLOCK);
   u8 header[0x200]          = {0};
   u8 key[16];
   struct aes_ctx aes;
   disc_blob_t *blob;
   FILE *file;
   u32 i;
   s_format = "NFS in files";
   if (!plain || !data)
      exit(1);
   path_mkdir(path_of("content"));
   path_mkdir(path_of("code"));
   any_bytes(key, sizeof(key));
   write_file(path_of("code/htk.bin"), key, sizeof(key));
   aes_init(&aes, key, 16);
   fill(plain, 6 * BLOCK);
   for (i = 0; i < 6; i++)
   {
      u8 iv[16] = {0};
      common_write_be32(iv + 12, blocks_per_file - 3 + i);
      aes_cbc_encrypt(&aes, iv, plain + i * BLOCK, data + i * BLOCK, BLOCK);
   }
   memcpy(header, "EGGS", 4);
   common_write_be32(header + 0x10, 1);
   common_write_be32(header + 0x18, blocks_per_file + 3);
   file = create("content/hif_000000.nfs");
   put(file, header, sizeof(header));
   fseek(file, (long)(blocks_per_file - 3) * BLOCK + 0x200, SEEK_SET);
   put(file, data, 3 * BLOCK - 0x200);
   fclose(file);
   write_file(path_of("content/hif_000001.nfs"), data + 3 * BLOCK - 0x200, 3 * BLOCK + 0x200);

   blob = disc_blob_open(path_of("content/hif_000000.nfs"));
   if (!blob)
      fail("it does not open", 0);
   for (i = 0; blob && i < 40; i++)
   {
      u64 offset;
      u32 length;
      any_range(6 * BLOCK, &offset, &length);
      if (!disc_blob_read(blob, (u64)(blocks_per_file - 3) * BLOCK + offset, length, s_buffer) ||
            memcmp(s_buffer, plain + offset, length))
         fail("a read is wrong", offset);
   }
   disc_blob_close(blob);
   remove(path_of("content/hif_000000.nfs"));
   remove(path_of("content/hif_000001.nfs"));
   free(plain);
   free(data);
}

/* A WIA or RVZ, not compressed: groups of the data that is not in partitions, and of that in them
 * without the hashes, each group after the count of what is not as it should be in these, 0 */
typedef struct rvz_file
{
   FILE *file;
   u32 chunk;
   bool is_wia;
   u32 at;
   u8 groups[0x400 * 12];
   u32 num_groups;
} rvz_file_t;

static void rvz_put(rvz_file_t *rvz, const void *data, u32 size)
{
   put(rvz->file, data, size);
   rvz->at += size;
}

static void rvz_align(rvz_file_t *rvz)
{
   rvz_put(rvz, "\0\0\0", (0 - rvz->at) & 3);
}

static void rvz_put_group(rvz_file_t *rvz, const u8 *data, u32 size, u32 lists)
{
   u8 *const entry = rvz->groups + rvz->num_groups++ * (rvz->is_wia ? 8 : 12);
   u32 start;
   rvz_align(rvz);
   start = rvz->at;
   if (!is_nothing(data, size))
   {
      if (lists)
      {
         memset(s_buffer, 0, lists * 2);
         rvz_put(rvz, s_buffer, lists * 2);
         rvz_align(rvz);
      }
      rvz_put(rvz, data, size);
   }
   common_write_be32(entry, start >> 2);
   common_write_be32(entry + 4, rvz->at - start);
   if (!rvz->is_wia)
      common_write_be32(entry + 8, 0);
}

static void test_rvz(const disc_t *disc, bool is_wia)
{
   static rvz_file_t rvz;
   u8 head[0x48], info[0xDC], raw[4 * 24], parts[3 * 48];
   u32 num_raw = 0;
   u32 from    = 0x80;
   u32 i, at;
   const char *const name = is_wia ? "a.wia" : "a.rvz";

   s_format = is_wia ? "WIA" : "RVZ";
   memset(&rvz, 0, sizeof(rvz));
   memset(head, 0, sizeof(head));
   memset(info, 0, sizeof(info));
   memset(parts, 0, sizeof(parts));
   rvz.is_wia = is_wia;
   rvz.chunk  = is_wia ? 0x200000 : (u32)BLOCK << below(7);
   rvz.file   = create(name);
   rvz_put(&rvz, head, sizeof(head));
   rvz_put(&rvz, info, sizeof(info));

   for (i = 0; i <= disc->num_partitions; i++)
   {
      const partition_t *const p = i < disc->num_partitions ? &disc->partitions[i] : NULL;
      const u32 end              = p ? p->data_offset : disc->size;
      const u32 first            = rvz.num_groups;
      const u32 per_group        = rvz.chunk / BLOCK * BLOCK_DATA;
      if (from < end)
      {
         for (at = from & ~(u32)(BLOCK - 1); at < end; at += rvz.chunk)
            rvz_put_group(&rvz, disc->data + at, end - at < rvz.chunk ? end - at : rvz.chunk, 0);
         common_write_be32(raw + num_raw * 24, 0);
         common_write_be32(raw + num_raw * 24 + 4, from);
         common_write_be32(raw + num_raw * 24 + 8, 0);
         common_write_be32(raw + num_raw * 24 + 12, end - from);
         common_write_be32(raw + num_raw * 24 + 16, first);
         common_write_be32(raw + num_raw * 24 + 20, rvz.num_groups - first);
         num_raw++;
      }
      if (!p)
         break;
      memcpy(parts + i * 48, p->key, 16);
      common_write_be32(parts + i * 48 + 16, p->data_offset / BLOCK);
      common_write_be32(parts + i * 48 + 20, p->num_blocks);
      common_write_be32(parts + i * 48 + 24, rvz.num_groups);
      for (at = 0; at < p->contents.size; at += per_group)
      {
         const u32 left = p->contents.size - at;
         rvz_put_group(&rvz, p->contents.data + at, left < per_group ? left : per_group, 1);
         common_write_be32(parts + i * 48 + 28, 1 + at / per_group);
      }
      from = p->data_offset + p->num_blocks * BLOCK;
   }

   common_write_be32(info, disc->is_wii ? 2 : 1);
   common_write_be32(info + 0x0C, rvz.chunk);
   memcpy(info + 0x10, disc->data, 0x80);
   rvz_align(&rvz);
   common_write_be32(info + 0x90, disc->num_partitions);
   common_write_be32(info + 0x94, 48);
   common_write_be32(info + 0x9C, rvz.at);
   SHA1Digest(parts, disc->num_partitions * 48, info + 0xA0);
   rvz_put(&rvz, parts, disc->num_partitions * 48);
   common_write_be32(info + 0xB4, num_raw);
   common_write_be32(info + 0xBC, rvz.at);
   common_write_be32(info + 0xC0, num_raw * 24);
   rvz_put(&rvz, raw, num_raw * 24);
   common_write_be32(info + 0xC4, rvz.num_groups);
   common_write_be32(info + 0xCC, rvz.at);
   common_write_be32(info + 0xD0, rvz.num_groups * (is_wia ? 8 : 12));
   rvz_put(&rvz, rvz.groups, rvz.num_groups * (is_wia ? 8 : 12));

   memcpy(head, is_wia ? "WIA\1" : "RVZ\1", 4);
   common_write_be32(head + 0x0C, sizeof(info));
   SHA1Digest(info, sizeof(info), head + 0x10);
   common_write_be32(head + 0x28, disc->size);
   common_write_be32(head + 0x30, rvz.at);
   SHA1Digest(head, sizeof(head) - 20, head + sizeof(head) - 20);
   fseek(rvz.file, 0, SEEK_SET);
   put(rvz.file, head, sizeof(head));
   put(rvz.file, info, sizeof(info));
   fclose(rvz.file);
   check_image(name, disc, disc->data, true);
   damage(path_of(name));
}

/* ---- A disc of a directory's files */

typedef struct tree
{
   char paths[64][128]; /* from "files/" on, as the disc has them */
   u8 *data[64];
   u32 sizes[64];
   u32 count;
   char directories[32][160];
   u32 num_directories;
} tree_t;

static void write_in(const char *root, const char *name, const u8 *data, size_t size)
{
   char path[PATH_SIZE];
   snprintf(path, sizeof(path), "%s/%s%s", s_directory, root, name);
   write_file(path, data, size);
}

static void make_dir_in(const char *root, const char *name)
{
   char path[PATH_SIZE];
   snprintf(path, sizeof(path), "%s/%s%s", s_directory, root, name);
   path_mkdir(path);
}

static void make_tree(tree_t *tree, const char *root, const char *prefix, unsigned depth)
{
   static const char *const names[] = {"alpha", "Beta", "beta.bin", "GAMMA", "a_b", "a-b", "Zeta.x",
         "zeta.y", "0", "delta"
#ifndef _WIN32
         , "\xE3\x82\xA2.tpl"
#endif
   };
   const u32 count = 1 + below(depth ? 4 : 9);
   u32 first       = below(COUNT(names));
   u32 i;
   for (i = 0; i < count && tree->count < COUNT(tree->paths); i++)
   {
      char path[128], full[160];
      const char *const name = names[(first + i) % COUNT(names)];
      snprintf(path, sizeof(path), "%s%s", prefix, name);
      snprintf(full, sizeof(full), "files/%s", path);
      if (depth < 3 && !below(3) && tree->num_directories < COUNT(tree->directories))
      {
         make_dir_in(root, full);
         strcat(path, "/");
         make_tree(tree, root, path, depth + 1);
      }
      else
      {
         const u32 size   = below(5) ? below(0x12000) : 0;
         const u32 index  = tree->count++;
         u8 *const data   = (u8*)malloc(size + 1);
         if (!data)
            exit(1);
         any_bytes(data, size);
         write_in(root, full, data, size);
         strcpy(tree->paths[index], path);
         tree->sizes[index] = size;
         tree->data[index]  = data;
      }
   }
}

static void write_partition(tree_t *tree, const char *root, bool is_wii, u8 *key)
{
   u8 header[0x440], block[0x2000];
   u32 size;
   memset(tree, 0, sizeof(*tree));
   make_dir_in(root, "");
   make_dir_in(root, "sys");
   make_dir_in(root, "files");
   memset(header, 0, sizeof(header));
   memcpy(header, "GDIR01", 6);
   header[7] = (u8)below(9);
   common_write_be32(
         header + (is_wii ? 0x18 : 0x1C), is_wii ? DISC_WII_MAGIC : DISC_GAMECUBE_MAGIC);
   write_in(root, "sys/boot.bin", header, below(3) ? sizeof(header) : 0x20 + below(0x400));
   memset(block, 0, sizeof(block));
   common_write_be32(block + 0x18, below(3));
   write_in(root, "sys/bi2.bin", block, below(4) ? sizeof(block) : below(0x40));
   size = 0x20 + below(0x1000);
   any_bytes(block, size);
   common_write_be32(block + 0x14, 0x10);
   common_write_be32(block + 0x18, size - 0x30);
   write_in(root, "sys/apploader.img", block, below(4) ? size : below(0x40));
   size = 0x100 + below(0x1F00);
   any_bytes(block, size);
   write_in(root, "sys/main.dol", block, size);
   make_tree(tree, root, "", 0);
   if (!is_wii)
      return;
   make_ticket(block, key, 0x0001000052444952, true);
   write_in(root, "ticket.bin", block, sizeof(es_ticket_t));
   write_in(root, "tmd.bin", block, make_tmd(block, 1 + below(9)));
   any_bytes(block, 0x300);
   write_in(root, "cert.bin", block, 0x300);
   if (below(2))
      write_in(root, "h3.bin", block, 0x1800);
}

/* The files are on the disc, each once */
static void check_tree(const disc_volume_t *volume, u64 partition, const tree_t *tree)
{
   u32 wanted = 0;
   u32 found  = 0;
   u64 offset = 0;
   u32 i, size;
   u64 at;
   char path[256];
   u64 end = 0;
   u32 fst_words, fst_size;
   const u32 shift = disc_volume_platform(volume) == DISC_PLATFORM_WII_DISC ? 2 : 0;

   for (i = 0; i < tree->count; i++)
      wanted += tree->sizes[i] != 0;
   if (!disc_volume_read_be32(volume, partition, 0x424, &fst_words) ||
         !disc_volume_read_be32(volume, partition, 0x428, &fst_size))
   {
      fail("no file table", 0);
      return;
   }
   offset = ((u64)fst_words + fst_size) << shift;
   for (; found < wanted && offset < 0x1000000; offset = (offset + 0x20) & ~(u64)0x1F)
   {
      if (!disc_volume_file_at(volume, partition, offset, &at, &size, path, sizeof(path)))
         continue;
      for (i = 0; i < tree->count && strcmp(tree->paths[i], path); i++)
         ;
      if (i == tree->count || size != tree->sizes[i] || at < end)
         fail("a file is wrong", offset);
      else if (!disc_volume_read(volume, partition, at, size, s_buffer) ||
               memcmp(s_buffer, tree->data[i], size))
         fail("what is in a file is wrong", offset);
      note64(at);
      note_bytes((const u8*)path, strlen(path));
      found++;
      end = offset = at + size;
   }
   if (found != wanted)
      fail("files are missing", found);
}

/* The hashes that were made for a partition's data are those of the data */
static void check_hashes(const disc_volume_t *volume, u64 partition, const u8 *whole)
{
   static u8 hashes[GROUP_BLOCKS][BLOCK_HASHES];
   const u8 *const header = whole + partition;
   const u8 *const data   = header + ((u64)common_read_be32(header + 0x2B8) << 2);
   partition_t made;
   struct aes_ctx aes;
   u8 key[16], own[BLOCK_HASHES];
   u32 i;

   memset(&made, 0, sizeof(made));
   made.num_blocks    = common_read_be32(header + 0x2BC) / (BLOCK >> 2);
   made.contents.data = (u8*)malloc((size_t)made.num_blocks * BLOCK_DATA);
   if (!made.contents.data)
      exit(1);
   if (!disc_volume_read(volume, partition, 0, (u64)made.num_blocks * BLOCK_DATA,
             made.contents.data))
      fail("a partition is not read", partition);
   es_ticket_title_key(disc_volume_ticket(volume, partition),
         es_ticket_is_devkit(disc_volume_ticket(volume, partition)), key);
   aes_init(&aes, key, 16);
   for (i = 0; i < made.num_blocks; i++)
   {
      u8 iv[16] = {0};
      if (i % GROUP_BLOCKS == 0)
         hash_group(&made, i, hashes);
      aes_cbc_decrypt(&aes, iv, data + i * BLOCK, own, BLOCK_HASHES);
      if (memcmp(own, hashes[i % GROUP_BLOCKS], BLOCK_HASHES))
         fail("a block's hashes are wrong", i);
   }
   free(made.contents.data);
}

/* Where the disc has more than one partition: the directories, and which must be the first */
static void test_directory(bool is_wii)
{
   static const char *const roots[] = {"d/DATA/", "d/UPDATE/", "d/P5/", "d/P-HA8E/", "d/channel/"};
   static tree_t trees[COUNT(roots)];
   const u32 count = is_wii ? 1 + below(COUNT(roots)) : 1;
   u8 region[0x20];
   u32 i, k, size;
   u8 key[16];
   u8 *whole;
   disc_blob_t *blob, *copy;
   disc_volume_t *volume, *image;
   bool accurate;

   s_format = is_wii ? "Wii directory" : "GameCube directory";
   common_file_delete_dir_recursively(path_of("d"));
   path_mkdir(path_of("d"));
   for (i = 0; i < count; i++)
      write_partition(&trees[i], roots[i], is_wii, key);
   if (is_wii)
   {
      make_dir_in(roots[0], "disc");
      any_bytes(region, sizeof(region));
      region[0] = region[1] = region[2] = 0;
      region[3]                         = (u8)below(5);
      write_in(roots[0], "disc/region.bin", region, below(3) ? sizeof(region) : below(8));
   }

   s_cached = false;
   volume   = disc_volume_open_disc(path_of("d/DATA/sys/main.dol"));
   blob     = disc_blob_open(path_of("d/DATA/sys/main.dol"));
   copy     = blob ? disc_blob_copy(blob) : NULL;
   if (!volume || !copy)
      fail("it does not open", 0);
   else
   {
      survey(volume, false);
      if (is_wii && disc_volume_num_partitions(volume) != count)
         fail("the count of the partitions is wrong", disc_volume_num_partitions(volume));
      size  = (u32)disc_volume_data_size(volume, &accurate);
      whole = (u8*)malloc(size);
      if (!whole || !disc_blob_read(copy, 0, size, whole))
         fail("it is not read", size);
      else
      {
         note_bytes(whole, 0x3000);
         for (i = 0x40000; is_wii && i + BLOCK <= size; i += BLOCK)
            note(common_hash_adler32(whole + i, BLOCK));
         if (disc_blob_read(blob, size, 1, s_buffer))
            fail("a read past its end is done", size);
         check_blob_reads(blob, whole, size, 20);
         check_blob_cached(blob, whole, size, below(2) != 0);
         write_file(path_of("a.iso"), whole, size);
         image = disc_volume_open_disc(path_of("a.iso"));
         if (!image)
            fail("its image is no disc", 0);
         for (i = 0; image && i < count; i++)
         {
            /* by their types: the update's, the game's, the channel's, and the rest */
            const u64 partition = is_wii ? disc_volume_partition(volume, i) : DISC_PARTITION_NONE;
            u32 index           = 0;
            if (is_wii)
            {
               u32 type;
               for (k = 0; k < 8; k++)
               {
                  const u32 at = 0x40020 + k * 8;
                  if ((u64)common_read_be32(whole + at) << 2 != partition)
                     continue;
                  type  = common_read_be32(whole + at + 4);
                  index = type == 1 ? 1 : type == 5 ? 2 : type == 2 ? 4 : type ? 3 : 0;
               }
            }
            check_tree(volume, partition, &trees[index]);
            check_tree(image, partition, &trees[index]);
            if (is_wii)
               check_hashes(image, partition, whole);
         }
         disc_volume_close(image);
      }
      free(whole);
   }
   disc_blob_close(copy);
   disc_blob_close(blob);
   disc_volume_close(volume);
   for (i = 0; i < count; i++)
   {
      for (k = 0; k < trees[i].count; k++)
         free(trees[i].data[k]);
   }
}

/* A Triforce's disc has its files close together, and none where the media board has something */
static void test_triforce_directory(u8 region, char letter, disc_region_t is_region)
{
   static tree_t tree;
   static const char *const names[] = {"files/b.bin", "files/c.bin", "files/d.bin"};
   u8 boot_id[0x1E0], small[0x30];
   disc_volume_t *volume;
   disc_blob_t *blob;
   u32 fst, i;
   u32 offsets[5];
   char id[16];
   const u32 digest = s_digest;
#ifdef _WIN32
   const u32 big = 0x20000; /* it would be written out */
#else
   const u32 big = 0x1EFFF000;
#endif
   FILE *file;

   s_format = "Triforce directory";
   s_cached = false;
   common_file_delete_dir_recursively(path_of("d"));
   path_mkdir(path_of("d"));
   write_partition(&tree, "d/DATA/", false, NULL);
   for (i = 0; i < tree.count; i++)
      free(tree.data[i]);
   common_file_delete_dir_recursively(path_of("d/DATA/files"));
   make_dir_in("d/DATA/", "files");
   make_boot_id(boot_id);
   boot_id[0x38] = region;
   boot_id[0x60] = 'N';
   write_in("d/DATA/", "files/boot.id", boot_id, sizeof(boot_id));
   file = create("d/DATA/files/a.bin");
   fseek(file, (long)big - 1, SEEK_SET);
   put(file, "a", 1);
   fclose(file);
   any_bytes(small, sizeof(small));
   for (i = 0; i < COUNT(names); i++)
      write_in("d/DATA/", names[i], small, sizeof(small));

   volume = disc_volume_open_disc(path_of("d/DATA/sys/main.dol"));
   blob   = disc_blob_open(path_of("d/DATA/sys/main.dol"));
   if (!volume || !blob || !disc_blob_read(blob, 0x424, 4, s_buffer))
      fail("it does not open", 0);
   else
   {
      if (disc_volume_platform(volume) != DISC_PLATFORM_TRIFORCE)
         fail("it is no Triforce disc", disc_volume_platform(volume));
      disc_volume_game_id(volume, DISC_PARTITION_NONE, id, sizeof(id));
      if (id[0] != 'G' || id[1] != (char)boot_id[0x32] || id[3] != letter || strcmp(id + 4, "82"))
         fail("its ID is wrong", region);
      if (disc_volume_region(volume) != is_region)
         fail("its region is wrong", region);
      fst = common_read_be32(s_buffer);
      /* the root, then a.bin, b.bin, boot.id, c.bin and d.bin */
      if (!disc_blob_read(blob, fst, 6 * 12, s_buffer))
         fail("no file table", fst);
      for (i = 0; i < COUNT(offsets); i++)
         offsets[i] = common_read_be32(s_buffer + (i + 1) * 12 + 4);
      if (offsets[4] != offsets[3] + 0x40)
         fail("the files are not close together", offsets[4]);
      for (i = 0; i < COUNT(offsets); i++)
      {
         const u32 end = offsets[i] + (i == 0 ? big : i == 2 ? 0x1E0 : 0x30);
         if (offsets[i] < 0x1F800000 && end > 0x1F000000)
            fail("a file is where the media board is", offsets[i]);
      }
      if (big > 0x1E000000 && offsets[1] < 0x1F800000 && offsets[0] < 0x1F800000)
         fail("the files do not go on after the media board", offsets[1]);
      if (!disc_blob_read(blob, offsets[4], sizeof(small), s_buffer) ||
            memcmp(s_buffer, small, sizeof(small)))
         fail("a file is wrong", offsets[4]);
   }
   disc_blob_close(blob);
   disc_volume_close(volume);
   common_file_delete_dir_recursively(path_of("d"));
   s_digest = digest;
}

/* ---- WADs */

/* What has come of it is not in the digest, nor in the numbers after it */
static void damage_wad(u8 *data, u32 size)
{
   const u32 digest = s_digest;
   const u32 seed   = s_seed;
   es_blob_t ticket = {NULL, 0};
   disc_volume_t *wad;
   u32 i;
   for (i = 0; i < 4; i++)
      data[below(below(2) ? 0x40 : size)] = (u8)below(256);
   memcpy(data + 4, "Is\0\0", 4);
   write_file(path_of("a.wad"), data, below(2) ? size : 0x40 + below(size - 0x40));
   if ((wad = disc_volume_open_wad(path_of("a.wad"))))
   {
      survey(wad, true);
      disc_wad_ticket(wad, &ticket);
      es_blob_free(&ticket);
      disc_volume_close(wad);
   }
   s_digest = digest;
   s_seed   = seed;
}

static void test_wad(void)
{
   const u32 count     = 1 + below(5);
   const u32 cert_size = below(2) ? 0xA00 : 0;
   u8 *const data      = (u8*)calloc(1, 0x40000);
   u32 at              = 0x40;
   u32 i, ticket_at, tmd_at, tmd_size;
   u32 offsets[5], sizes[5];
   u8 key[16];
   u8 right_index;
   struct aes_ctx aes;
   disc_volume_t *wad;
   es_blob_t ticket = {NULL, 0};
   const u8 *certs;
   size_t certs_size;
   const bool is_signed = below(3) == 0;

   s_format = "WAD";
   if (!data)
      exit(1);
   common_write_be32(data, 0x20);
   memcpy(data + 4, below(2) ? "Is\0\0" : "ib\0\0", 4);
   common_write_be32(data + 8, cert_size);
   any_bytes(data + at, cert_size);
   at += (cert_size + 0x3F) & ~0x3Fu;
   ticket_at = at;
   make_ticket(data + at, key, 0x0001000157414145, is_signed);
   common_write_be32(data + 0x10, sizeof(es_ticket_t));
   at += (sizeof(es_ticket_t) + 0x3F) & ~0x3Fu;
   tmd_at   = at;
   tmd_size = make_tmd(data + at, count);
   common_write_be32(data + 0x14, tmd_size);
   at += (tmd_size + 0x3F) & ~0x3Fu;
   aes_init(&aes, key, 16);
   for (i = 0; i < count; i++)
   {
      u8 *const entry  = data + tmd_at + sizeof(es_tmd_header_t) + i * sizeof(es_content_t);
      const u32 size   = below(0x4000);
      const u32 padded = (size + 0x3F) & ~0x3Fu;
      u8 iv[16]        = {0};
      any_bytes(data + at, padded);
      common_write_be32(entry, i + 7);
      common_write_be16(entry + 4, (u16)i);
      common_write_be32(entry + 8, 0);
      common_write_be32(entry + 12, size);
      SHA1Digest(data + at, size, entry + 16);
      iv[1] = (u8)i;
      aes_cbc_encrypt(&aes, iv, data + at, data + at, padded);
      offsets[i] = at;
      sizes[i]   = padded;
      at += padded;
   }
   common_write_be32(data + 0x18, at);
   /* one not signed often has a common key index that is wrong */
   right_index = data[ticket_at + offsetof(es_ticket_t, common_key_index)];
   if (!is_signed && below(2))
      data[ticket_at + offsetof(es_ticket_t, common_key_index)] =
            (u8)(below(2) ? 77 : (right_index + 1) % IOSC_NUM_COMMON_KEYS);
   write_file(path_of("a.wad"), data, at);

   wad = disc_volume_open_wad(path_of("a.wad"));
   if (!wad)
      fail("it does not open", 0);
   else
   {
      survey(wad, true);
      disc_wad_ticket(wad, &ticket);
      if (ticket.size != sizeof(es_ticket_t) ||
            ticket.bytes[offsetof(es_ticket_t, common_key_index)] != right_index)
         fail("the ticket is wrong", 0);
      es_blob_free(&ticket);
      certs = disc_wad_certs(wad, &certs_size);
      if (certs_size != cert_size || (cert_size && memcmp(certs, data + 0x40, cert_size)))
         fail("the certificates are wrong", certs_size);
      for (i = 0; i < count; i++)
      {
         u64 offset, size;
         if (!disc_wad_content_location(wad, (u16)i, &offset, &size) || offset != offsets[i] ||
               size != sizes[i] || !disc_wad_read(wad, offset, size, s_buffer) ||
               memcmp(s_buffer, data + offset, (size_t)size))
            fail("a content is wrong", i);
      }
      if (disc_wad_content_location(wad, (u16)count, NULL, NULL))
         fail("a content that is not there is found", count);
      disc_volume_close(wad);
   }

   damage_wad(data, at);
   free(data);
}

/* ---- */

typedef struct expected
{
   u32 seed;
   u32 rounds;
   u32 digest;
} expected_t;

/* The files on Windows have no name that is not ASCII */
#ifndef _WIN32
static const expected_t s_expected[] = {{1, 12, 0x973B54F4}, {7, 12, 0x3153D983}};
#endif

int main(int argc, char **argv)
{
   const u32 rounds = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 12;
   const u32 seed   = argc > 3 ? (u32)strtoul(argv[3], NULL, 0) : 1;
   u32 i;
   if (argc < 2)
   {
      printf("discimage <directory> [rounds] [seed]\n");
      return 1;
   }
   snprintf(s_directory, sizeof(s_directory), "%s", argv[1]);
   common_file_delete_dir_recursively(s_directory);
   path_mkdir(s_directory);
   s_seed   = seed * 2654435761u | 1;
   s_digest = 0x811C9DC5;
   any_bytes(&s_common_keys[0][0][0], sizeof(s_common_keys));
   test_nfs_files();
   test_triforce_directory(0x02, 'J', DISC_REGION_NTSC_J);
   test_triforce_directory(0x08, 'W', DISC_REGION_NTSC_J);
   test_triforce_directory(0x0E, 'E', DISC_REGION_NTSC_U);
   test_triforce_directory(0x0C, 'P', DISC_REGION_PAL);
   for (i = 0; i < rounds; i++)
   {
      disc_t disc;
      make_disc(&disc, i & 1);
      test_plain(&disc);
      test_split(&disc);
      test_ciso(&disc);
      test_gcz(&disc);
      test_wbfs(&disc);
      test_rvz(&disc, false);
      test_rvz(&disc, true);
      if (disc.is_wii)
         test_nfs(&disc);
      else if (common_read_be32(disc.data + 0x420))
         test_tgc(&disc);
      free_disc(&disc);
      test_directory(i & 1);
      test_wad();
   }
   parallel_for_deinit();
#ifndef _WIN32
   for (i = 0; i < COUNT(s_expected); i++)
   {
      if (s_expected[i].seed == seed && s_expected[i].rounds == rounds &&
            s_expected[i].digest != s_digest)
         fail("the digest is not what it was", s_digest);
   }
#endif
   if (argc > 4)
      printf("digest %08x\n", (unsigned)s_digest);
   printf("%s: %u rounds, %d failures\n", s_failures ? "FAIL" : "PASS", (unsigned)rounds,
         s_failures);
   return s_failures != 0;
}
