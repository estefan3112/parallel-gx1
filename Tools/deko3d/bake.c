/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Packs the stages bake.sh has the core write out, as DKBaked.c reads them:
 *
 *   bake <.inc to write> <directory of .spv files> ...
 *
 * Each directory is a group, less what the ones before it had; zstd, the
 * program, packs it.
 *
 * Built for the Switch, its own compiler (MaxwellCompiler.h) makes the
 * modules; with DEKO_SWITCH2, uam2's runtime library does. */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <encodings/xxh64.h>

#ifdef DEKO_SWITCH2
#include "VideoBackends/Deko3D/spv_drako3d.h"
#else
#include "VideoBackends/Deko3D/MaxwellCompiler.h"
#endif

#define MAX_STAGES 4096
#define WORK_SIZE  (MXW_WORK_SIZE * 16)

struct entry
{
   uint64_t key;
   uint8_t *module;
   uint32_t size;
   uint32_t offset;
   uint32_t group;
};

static struct entry s_entries[MAX_STAGES];
static size_t s_count;

static int by_key(const void *a, const void *b)
{
   const struct entry *l = (const struct entry*)a, *r = (const struct entry*)b;
   return l->key < r->key ? -1 : l->key > r->key;
}

static uint32_t *read_words(const char *path, size_t *n)
{
   FILE *f = fopen(path, "rb");
   uint32_t *words;
   long size;
   if (!f || fseek(f, 0, SEEK_END) || (size = ftell(f)) <= 0 || size % 4 || fseek(f, 0, SEEK_SET))
      return NULL;
   words = (uint32_t*)malloc((size_t)size);
   *n    = (size_t)size / 4;
   if (!words || fread(words, 4, *n, f) != *n)
      return NULL;
   fclose(f);
   return words;
}

#ifdef DEKO_SWITCH2
static uint32_t slot(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding)
{
   (void)user;
   (void)kind;
   (void)set;
   return binding;
}

static uint8_t *compile(const uint32_t *words, size_t n, uint32_t *size, char *err, size_t cap)
{
   dk2_shader m;
   uint8_t *module;
   if (!dk2_from_spirv(words, n, slot, NULL, &m, err, cap))
      return NULL;
   *size  = m.dk2_control_size + m.dk2_code_size;
   module = (uint8_t*)malloc(*size);
   memcpy(module, m.dk2_dksh, *size);
   dk2_free(&m);
   return module;
}
#else
static uint8_t *compile(const uint32_t *words, size_t n, uint32_t *size, char *err, size_t cap)
{
   static uint64_t *work;
   struct mxw_module m;
   uint8_t *module;
   if (!work && !(work = (uint64_t*)aligned_alloc(16, WORK_SIZE)))
      return NULL;
   if (mxw_compile(words, n, work, WORK_SIZE, &m, err, cap) != MXW_OK)
      return NULL;
   *size  = (uint32_t)m.size;
   module = (uint8_t*)malloc(m.size);
   memcpy(module, m.data, m.size);
   return module;
}
#endif

static bool known(uint64_t key)
{
   size_t i;
   for (i = 0; i < s_count; i++)
      if (s_entries[i].key == key)
         return true;
   return false;
}

/* The group's stages compiled; false for a directory that is not there */
static bool read_group(const char *path, uint32_t group)
{
   struct dirent *d;
   DIR *dir = opendir(path);
   if (!dir)
      return false;
   while ((d = readdir(dir)))
   {
      char file[1024], err[256];
      size_t n;
      uint32_t *words;
      struct entry *e = &s_entries[s_count];
      if (!strstr(d->d_name, ".spv") || known(strtoull(d->d_name, NULL, 16)))
         continue;
      snprintf(file, sizeof(file), "%s/%s", path, d->d_name);
      err[0] = '\0';
      if (s_count == MAX_STAGES || !(words = read_words(file, &n))
            || !(e->module = compile(words, n, &e->size, err, sizeof(err))))
      {
         fprintf(stderr, "%s: %s\n", file, err[0] ? err : "could not be read");
         exit(1);
      }
      e->key   = xxh64(words, n * 4, 0);
      e->group = group;
      free(words);
      s_count++;
   }
   closedir(dir);
   return true;
}

int main(int argc, char **argv)
{
   FILE *out;
   uint32_t groups[64][3], num_groups = 0, packed = 0, column = 0;
   int i;
   if (argc < 3 || argc > 64 || !(out = fopen(argv[1], "wb")))
   {
      fprintf(stderr, "usage: bake <.inc to write> <directory of .spv files> ...\n");
      return 2;
   }
   fprintf(out, "/* Made by Tools/deko3d/bake.sh: not to be edited */\n"
         "static const uint8_t s_packed[] = {\n");
   for (i = 2; i < argc; i++)
   {
      static const uint8_t zero[16] = {0};
      const size_t first = s_count;
      char raw[1024], command[3072];
      uint32_t at = 0;
      size_t k;
      FILE *f;
      int c;
      if (!read_group(argv[i], num_groups))
         return 1;
      if (s_count == first)
         continue;
      /* the directory's order is the system's: by key, so that a set made
       * twice is the same */
      qsort(s_entries + first, s_count - first, sizeof(s_entries[0]), by_key);
      snprintf(raw, sizeof(raw), "%s.raw", argv[1]);
      if (!(f = fopen(raw, "wb")))
         return 1;
      for (k = first; k < s_count; k++)
      {
         s_entries[k].offset = at;
         at                 += (s_entries[k].size + 15) & ~15u;
         fwrite(s_entries[k].module, 1, s_entries[k].size, f);
         fwrite(zero, 1, (16 - s_entries[k].size % 16) % 16, f);
      }
      if (fclose(f))
         return 1;
      snprintf(command, sizeof(command), "zstd -q -f --ultra -22 --no-check '%s' -o '%s.zst'", raw, raw);
      if (system(command))
         return 1;
      remove(raw);
      strcat(raw, ".zst");
      if (!(f = fopen(raw, "rb")))
         return 1;
      groups[num_groups][0] = packed;
      groups[num_groups][2] = at;
      while ((c = fgetc(f)) != EOF)
      {
         fprintf(out, "%d,%s", c, ++column % 32 ? "" : "\n");
         packed++;
      }
      fclose(f);
      remove(raw);
      groups[num_groups][1] = packed - groups[num_groups][0];
      num_groups++;
   }
   fprintf(out, "\n};\nstatic const struct baked_group s_groups[] = {\n");
   for (i = 0; i < (int)num_groups; i++)
      fprintf(out, "   {%uu, %uu, %uu},\n", (unsigned)groups[i][0], (unsigned)groups[i][1], (unsigned)groups[i][2]);
   fprintf(out, "};\nstatic const struct baked_entry s_entries[] = {\n");
   qsort(s_entries, s_count, sizeof(s_entries[0]), by_key);
   for (i = 0; i < (int)s_count; i++)
      fprintf(out, "   {0x%08xu, 0x%08xu, %uu, %uu, %uu},\n", (unsigned)(s_entries[i].key >> 32),
            (unsigned)s_entries[i].key, (unsigned)s_entries[i].group, (unsigned)s_entries[i].offset,
            (unsigned)s_entries[i].size);
   fprintf(out, "};\n");
   if (fclose(out) || !s_count)
      return 1;
   printf("%s: %u stages in %u groups, %u octets\n", argv[1], (unsigned)s_count, (unsigned)num_groups, (unsigned)packed);
   return 0;
}
