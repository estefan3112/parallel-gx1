/* FIFO logs (.dff) made up for fifolog.sh, which has the core play them:
 *
 *    fifolog make <case> <file>     writes the log of a case
 *    fifolog check <case> <ram>     looks in the main RAM the core left for what
 *                                   the log puts there; exits 1 when it is not
 *
 * A frame clears the screen to a color of its own with one EFB copy and has the
 * next bring that color to RAM. The cases:
 *    plain     some state between a draw and the copy, and a memory update
 *    direct    the copy right after the draw, as the frame's last command
 *    cut       the first frame ends within a command
 *    empty     no frame has any data
 *    outside   memory updates that go past the end of the RAM, or to RAM the
 *              console does not have
 *    none      no frames */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned long u32;

#define FRAMES 3
#define COPY_AT 0x00500000UL   /* the frames' copies, 1 KiB each */
#define COPY_SIZE 1024
#define UPDATE_AT 0x00600000UL /* and the first octets of their memory updates */

static u8 file[0x200000];
static size_t length;

static size_t put(const void *data, size_t size)
{
   const size_t at = length;
   if (size > sizeof(file) - length)
      exit(2);
   if (data)
      memcpy(file + length, data, size);
   length += size;
   return at;
}

/* the file's fields are little endian, a FIFO's are not */
static void set32(size_t at, u32 value)
{
   int i;
   for (i = 0; i < 4; i++)
      file[at + (size_t)i] = (u8)(value >> (8 * i));
}

static void be32(u32 value)
{
   u8 b[4];
   b[0] = (u8)(value >> 24);
   b[1] = (u8)(value >> 16);
   b[2] = (u8)(value >> 8);
   b[3] = (u8)value;
   put(b, 4);
}

static void bp(u32 reg, u32 value)
{
   put("\x61", 1);
   be32(reg << 24 | value);
}

static int red(int frame)
{
   return 0x20 + 0x30 * frame;
}

static void copy(u32 address)
{
   bp(0x49, 0);                 /* from the corner */
   bp(0x4a, 15 | 15UL << 10);   /* 16 by 16 */
   bp(0x4d, 8);                 /* 256 octets a row of blocks */
   bp(0x4b, address >> 5);
   bp(0x52, 12UL << 3 | 1UL << 11); /* RGBA8, and clears */
}

static void draw(void)
{
   static const u8 vertices[3 * 12];
   put("\x90\x00\x03", 3);
   put(vertices, sizeof(vertices));
}

static void frame_data(const char *what, int frame)
{
   const u32 address = COPY_AT + (u32)frame * COPY_SIZE;
   if (!strcmp(what, "empty"))
      return;
   bp(0x41, 0x18); /* color and alpha are written */
   bp(0x4f, 0xff00UL | (u32)red(frame));
   bp(0x50, 0x1122);
   copy(COPY_AT + 0x10000UL);
   if (!strcmp(what, "direct"))
   {
      bp(0x49, 0);
      bp(0x4b, address >> 5);
      draw();
      bp(0x52, 12UL << 3 | 1UL << 11);
      return;
   }
   draw();
   copy(address);
   if (!strcmp(what, "cut") && frame == 0)
      put("\x08\x50\x00", 3); /* half a CP register's load */
}

static int make(const char *what, const char *path)
{
   const int frames = strcmp(what, "none") ? FRAMES : 0;
   const int cut    = !strcmp(what, "outside");
   size_t cp, zero, updates[FRAMES], data[FRAMES], size[FRAMES], list, bytes;
   FILE *f;
   int i;

   put(NULL, 128);
   zero = put(NULL, 4096 * 4);
   cp   = put(NULL, 256 * 4);
   set32(cp + 0x50 * 4, 1UL << 9);        /* a position in each vertex */
   set32(cp + 0x70 * 4, 1UL | 4UL << 1);  /* of three floats */
   bytes = put(NULL, 0x100000);
   memset(file + bytes, 0x5a, 0x100000);
   for (i = 0; i < frames; i++)
   {
      const int n = cut ? 3 : 1;
      int j;
      data[i] = length;
      frame_data(what, i);
      size[i]    = length - data[i];
      updates[i] = put(NULL, 24 * (size_t)n);
      for (j = 0; j < n; j++)
      {
         const size_t at = updates[i] + 24 * (size_t)j;
         static const u32 where[3] = { UPDATE_AT, 0x01fffff0UL, 0x10000000UL };
         set32(at, 0);
         set32(at + 4, where[j] + (j ? 0 : (u32)i * 0x100));
         set32(at + 8, (u32)bytes);
         set32(at + 16, j ? 0x100000UL : 16);
         file[at + 20] = 1;
      }
   }
   list = put(NULL, 64 * (size_t)frames);
   for (i = 0; i < frames; i++)
   {
      const size_t at = list + 64 * (size_t)i;
      set32(at, (u32)data[i]);
      set32(at + 8, (u32)size[i]);
      set32(at + 12, 0x00400000UL);
      set32(at + 16, 0x0043ffe0UL);
      set32(at + 20, (u32)updates[i]);
      set32(at + 28, cut ? 3 : 1);
   }
   set32(0, 0x0d01f1f0UL);
   set32(4, 4);  /* version 4: the console's own RAM sizes */
   set32(8, 1);
   set32(12, (u32)zero);
   set32(20, 256);
   set32(24, (u32)cp);
   set32(32, 256);
   set32(36, (u32)zero);
   set32(44, 4096);
   set32(48, (u32)zero);
   set32(56, 88);
   set32(60, (u32)list);
   set32(68, (u32)frames);

   f = fopen(path, "wb");
   if (!f || fwrite(file, 1, length, f) != length || fclose(f))
   {
      fprintf(stderr, "cannot write %s\n", path);
      return 2;
   }
   return 0;
}

static int read_at(FILE *f, u32 address, u8 *data, size_t size)
{
   return !fseek(f, (long)address, SEEK_SET) && fread(data, 1, size, f) == size;
}

static int check(const char *what, const char *path)
{
   const int with_copies = strcmp(what, "empty") && strcmp(what, "none");
   FILE *const f         = fopen(path, "rb");
   int bad = 0, i;
   if (!f)
      return 2;
   for (i = 0; i < FRAMES && with_copies; i++)
   {
      u8 pixels[COPY_SIZE], update[16];
      int j;
      if (!read_at(f, COPY_AT + (u32)i * COPY_SIZE, pixels, sizeof(pixels))
            || !read_at(f, UPDATE_AT + (u32)i * 0x100, update, sizeof(update)))
         return 2;
      /* blocks of 4 by 4: 16 pairs of alpha and red, 16 of green and blue */
      for (j = 0; j < COPY_SIZE; j += 2)
      {
         const int is_ar = !(j & 32);
         if (pixels[j] != (is_ar ? 0xff : 0x11) || pixels[j + 1] != (is_ar ? red(i) : 0x22))
            break;
      }
      if (j < COPY_SIZE)
      {
         printf("%s: frame %d's copy is not in RAM: %02x %02x at %d\n", what, i, pixels[j],
               pixels[j + 1], j);
         bad = 1;
      }
      for (j = 0; j < 16 && update[j] == 0x5a; j++)
         ;
      if (j < 16)
      {
         printf("%s: frame %d's memory update is not in RAM\n", what, i);
         bad = 1;
      }
   }
   fclose(f);
   return bad;
}

int main(int argc, char **argv)
{
   if (argc == 4 && !strcmp(argv[1], "make"))
      return make(argv[2], argv[3]);
   if (argc == 4 && !strcmp(argv[1], "check"))
      return check(argv[2], argv[3]);
   fprintf(stderr, "usage: %s make|check <case> <file>\n", argv[0]);
   return 2;
}
