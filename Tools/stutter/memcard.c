/* memcard: writes a GameCube program (.dol) that runs memory card commands
 * it is given in RAM, and is the frontend that gives them, in between
 * saving and loading states.
 *
 *    memcard <out.dol>
 *    memcard <core> <content> <system dir> <save dir> <shared> [step]...
 *
 * shared is the value of the core option for shared memory cards. A step is
 *
 *    run=N            N retro_run calls
 *    save=FILE        save a state
 *    load=FILE        load one
 *    write=ADDR,BYTE  program the 128 bytes at ADDR (hex) of the card in
 *                     slot A
 *    fill=ADDR,N      program N pages from ADDR on, one per retro_run, each
 *                     with its number
 *    file=CODE,N,BYTE save a file of N blocks as a game does, the blocks
 *                     after the system's: the block map, the directory with
 *                     the file's entry, then its data, each block erased and
 *                     programmed page by page, all of block K with BYTE + K.
 *                     CODE is the four letters of the game; the program's
 *                     own are ID- and the first of its file name.
 *    late=CODE,N,BYTE the same, the data first and the map last
 *    stamp=CODE,N,T   the file's entry again, changed last at T (hex), as a
 *                     game ends saving
 *    delete           take the file out of the directory, then the map
 *    die              end here, as a crash does, a second after the last run:
 *                     frames go by faster here than a file is written
 *    read=ADDR        print the first 16 bytes there
 *    slot             print whether the slot has a card
 *
 * memcard.sh gives the steps and checks what they print and the files.
 *
 * The program: a mailbox at MAILBOX, and a list of (operation, value) pairs
 * after it, run each time the mailbox's first word is set: 1 stores the
 * value to the channel's status register and reads that back into it, 2
 * writes its top byte to the card, 3 reads one into it, 0 ends the list.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#include <libretro.h>

typedef unsigned int u32;
typedef void (*func_t)(void);

#define LOAD_ADDRESS 0x80003100u
#define MAILBOX 0x00500000u
#define LIST 0x100u
#define PAGE_SIZE 128u
#define BLOCK_SIZE 0x2000u
#define SYSTEM_BLOCKS 5u

/* The mailbox's words */
#define MAIL_GO 0x0u
#define MAIL_DONE 0x4u

/* EXI channel 0, from its status register on */
#define EXI_BASE 0xcc006800u
#define EXI_STATUS 0x0u
#define EXI_CONTROL 0xcu
#define EXI_DATA 0x10u
#define STATUS_PRESENT 0x1000u
#define STATUS_SELECT 0xc0u /* device 0, at 16 MHz */

#define OP_END 0u
#define OP_STATUS 1u
#define OP_WRITE 2u
#define OP_READ 3u

static const char *system_dir;
static const char *save_dir;
static const char *shared;
static unsigned char *ram;
static void (*run)(void);
static u32 list_length;

/* The program */

static u32 code[64];
static u32 ncode;

static void emit(u32 insn)
{
   if (ncode < sizeof(code) / sizeof(code[0]))
      code[ncode++] = insn;
}

/* D-form: addi 14, lis 15, andi. 28, lwz 32, stw 36 */
static void d_form(u32 op, u32 rt, u32 ra, u32 imm)
{
   emit((op << 26) | (rt << 21) | (ra << 16) | (imm & 0xffffu));
}

static void cmpwi(u32 ra, u32 imm)
{
   d_form(11, 0, ra, imm);
}

static void branch(u32 to)
{
   emit((18u << 26) | (((to - ncode) * 4u) & 0x03fffffcu));
}

/* bo_bi: beq or bne; a branch forward is aimed once its target is known */
#define BEQ 0x41820000u
#define BNE 0x40820000u

static u32 branch_if(u32 bo_bi, u32 to)
{
   emit(bo_bi | (((to - ncode) * 4u) & 0xfffcu));
   return ncode - 1;
}

static void aim(u32 at)
{
   code[at] = (code[at] & 0xffff0003u) | (((ncode - at) * 4u) & 0xfffcu);
}

static void put32(FILE *f, u32 v)
{
   unsigned char b[4];
   b[0] = (unsigned char)(v >> 24);
   b[1] = (unsigned char)(v >> 16);
   b[2] = (unsigned char)(v >> 8);
   b[3] = (unsigned char)v;
   fwrite(b, 1, 4, f);
}

static int write_program(const char *path)
{
   u32 header[64];
   u32 idle, next, wait, i, text_size;
   u32 to_done, to_status, to_go;
   FILE *f;

   d_form(15, 3, 0, 0xc000u | (MAILBOX >> 16));   /* lis r3, uncached */
   d_form(15, 4, 0, (EXI_BASE >> 16) & 0xffffu);  /* lis r4 */
   d_form(24, 4, 4, EXI_BASE);                    /* ori r4, r4 */

   idle = ncode;
   d_form(32, 5, 3, MAIL_GO);                     /* a loop the core skips */
   cmpwi(5, 0);
   branch_if(BEQ, idle);

   d_form(14, 6, 3, LIST);
   next = ncode;
   d_form(32, 7, 6, 0);                           /* the operation */
   d_form(32, 8, 6, 4);                           /* its value */
   cmpwi(7, OP_END);
   to_done = branch_if(BEQ, 0);
   cmpwi(7, OP_STATUS);
   to_status = branch_if(BEQ, 0);

   d_form(36, 8, 4, EXI_DATA);
   d_form(14, 9, 0, 5);                           /* start, write a byte */
   cmpwi(7, OP_WRITE);
   to_go = branch_if(BEQ, 0);
   d_form(14, 9, 0, 1);                           /* start, read a byte */
   aim(to_go);
   d_form(36, 9, 4, EXI_CONTROL);
   wait = ncode;
   d_form(32, 9, 4, EXI_CONTROL);
   d_form(28, 9, 9, 1);
   branch_if(BNE, wait);
   d_form(32, 8, 4, EXI_DATA);
   d_form(36, 8, 6, 4);
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_status);
   d_form(36, 8, 4, EXI_STATUS);
   d_form(32, 8, 4, EXI_STATUS);
   d_form(36, 8, 6, 4);
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_done);
   d_form(14, 5, 0, 0);
   d_form(36, 5, 3, MAIL_GO);
   d_form(32, 5, 3, MAIL_DONE);
   d_form(14, 5, 5, 1);
   d_form(36, 5, 3, MAIL_DONE);
   branch(idle);

   while (ncode % 8u)                             /* whole 32-byte blocks */
      emit(0);
   text_size = ncode * 4u;

   f = fopen(path, "wb");
   if (!f)
   {
      perror(path);
      return 1;
   }
   /* one text section: its file offset, load address and size, and the
    * entry point */
   memset(header, 0, sizeof(header));
   header[0]  = 0x100;
   header[18] = LOAD_ADDRESS;
   header[36] = text_size;
   header[56] = LOAD_ADDRESS;
   for (i = 0; i < 64; i++)
      put32(f, header[i]);
   for (i = 0; i < ncode; i++)
      put32(f, code[i]);
   fclose(f);
   return 0;
}

/* The frontend */

#ifdef _WIN32
static void wait_second(void) { Sleep(1000); }
static void *lib_open(const char *path) { return (void *)LoadLibraryA(path); }
static func_t lib_sym(void *lib, const char *name)
{
   return (func_t)GetProcAddress((HMODULE)lib, name);
}
#else
static void wait_second(void) { sleep(1); }
static void *lib_open(const char *path) { return dlopen(path, RTLD_NOW); }
static func_t lib_sym(void *lib, const char *name)
{
   /* dlsym's object pointer, as the function pointer it is */
   void *p = dlsym(lib, name);
   func_t f;
   memcpy(&f, &p, sizeof(f));
   return f;
}
#endif

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char **)data = system_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = save_dir;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         if (!strcmp(v->key, "dolphin_renderer"))
            v->value = "Software";
         else if (!strcmp(v->key, "dolphin_main_cpu_thread"))
            v->value = "disabled";
         else if (!strcmp(v->key, "dolphin_shared_memory_cards"))
            v->value = shared;
         else
            return false;
         return true;
      }
      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
         return true;
      default:
         return false;
   }
}

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch_cb(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll_cb(void) {}
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)p; (void)d; (void)i; (void)id;
   return 0;
}

static u32 mail_get(u32 offset)
{
   const unsigned char *p = ram + MAILBOX + offset;
   return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void mail_put(u32 offset, u32 v)
{
   unsigned char *p = ram + MAILBOX + offset;
   p[0] = (unsigned char)(v >> 24);
   p[1] = (unsigned char)(v >> 16);
   p[2] = (unsigned char)(v >> 8);
   p[3] = (unsigned char)v;
}

static void list_add(u32 op, u32 value)
{
   mail_put(LIST + list_length * 8u, op);
   mail_put(LIST + list_length * 8u + 4u, value);
   list_length++;
}

/* a command's first bytes: itself and the address it is for */
static void list_command(u32 command, u32 address)
{
   list_add(OP_STATUS, STATUS_SELECT);
   list_add(OP_WRITE, command << 24);
   list_add(OP_WRITE, ((address >> 17) & 0xffu) << 24);
   list_add(OP_WRITE, ((address >> 9) & 0xffu) << 24);
   list_add(OP_WRITE, ((address >> 7) & 3u) << 24);
   list_add(OP_WRITE, (address & 0x7fu) << 24);
}

static int list_run(void)
{
   const u32 done = mail_get(MAIL_DONE);
   u32 i;
   list_add(OP_STATUS, 0);
   list_add(OP_END, 0);
   mail_put(MAIL_GO, 1);
   for (i = 0; i < 60; i++)
   {
      run();
      if (mail_get(MAIL_DONE) != done)
         return 1;
   }
   printf("the program does not answer\n");
   return 0;
}

static int card_write(u32 address, u32 byte)
{
   u32 i;
   list_length = 0;
   list_command(0xf2, address);
   for (i = 0; i < PAGE_SIZE; i++)
      list_add(OP_WRITE, byte << 24);
   return list_run();
}

static void put_be16(unsigned char *p, u32 v)
{
   p[0] = (unsigned char)(v >> 8);
   p[1] = (unsigned char)v;
}

/* erases a block and programs all of it */
static int card_write_block(u32 block, const unsigned char *data)
{
   const u32 address = block * BLOCK_SIZE;
   u32 page, i;
   list_length = 0;
   list_add(OP_STATUS, STATUS_SELECT);
   list_add(OP_WRITE, 0xf1u << 24);
   list_add(OP_WRITE, ((address >> 17) & 0xffu) << 24);
   list_add(OP_WRITE, ((address >> 9) & 0xffu) << 24);
   list_add(OP_STATUS, 0);
   for (page = 0; page < BLOCK_SIZE; page += PAGE_SIZE)
   {
      list_command(0xf2, address + page);
      for (i = 0; i < PAGE_SIZE; i++)
         list_add(OP_WRITE, (u32)data[page + i] << 24);
      list_add(OP_STATUS, 0);
   }
   return list_run();
}

static u32 updates; /* of the directory and the map, which come in twos */

/* the map of blocks: each names the one after it, the last 0xffff */
static int card_write_map(u32 blocks)
{
   unsigned char block[BLOCK_SIZE];
   u32 i;
   memset(block, 0, sizeof(block));
   put_be16(block + 4, updates);
   put_be16(block + 6, 2043u - blocks);
   put_be16(block + 8, SYSTEM_BLOCKS + blocks - 1u);
   for (i = 0; i < blocks; i++)
      put_be16(block + 10 + i * 2u, i + 1u < blocks ? SYSTEM_BLOCKS + i + 1u : 0xffffu);
   return card_write_block(3u + (updates & 1u), block);
}

/* the directory, with one entry or, for no blocks, none */
static int card_write_directory(const char *code, u32 blocks, u32 time)
{
   unsigned char block[BLOCK_SIZE];
   memset(block, 0xff, sizeof(block));
   if (blocks)
   {
      memset(block, 0, 0x40);
      memcpy(block, code, 4);
      memcpy(block + 4, "01", 2);
      strcpy((char *)block + 8, "file");
      put_be16(block + 0x28, time >> 16);
      put_be16(block + 0x2a, time);
      put_be16(block + 0x36, SYSTEM_BLOCKS);
      put_be16(block + 0x38, blocks);
   }
   put_be16(block + 0x1ffa, updates);
   return card_write_block(1u + (updates & 1u), block);
}

static int card_write_data(u32 blocks, u32 byte)
{
   unsigned char block[BLOCK_SIZE];
   u32 i;
   for (i = 0; i < blocks; i++)
   {
      memset(block, (int)((byte + i) & 0xffu), sizeof(block));
      if (!card_write_block(SYSTEM_BLOCKS + i, block))
         return 0;
   }
   return 1;
}

static int card_file(const char *code, u32 blocks, u32 byte)
{
   updates++;
   return card_write_map(blocks) && card_write_directory(code, blocks, 0)
      && card_write_data(blocks, byte);
}

static int card_file_late(const char *code, u32 blocks, u32 byte)
{
   updates++;
   return card_write_data(blocks, byte) && card_write_directory(code, blocks, 0)
      && card_write_map(blocks);
}

static int card_stamp(const char *code, u32 blocks, u32 time)
{
   updates++;
   return card_write_directory(code, blocks, time);
}

static int card_delete(void)
{
   updates++;
   return card_write_directory("", 0, 0) && card_write_map(0);
}

static int card_read(u32 address)
{
   u32 i, first;
   list_length = 0;
   list_command(0x52, address);
   for (i = 0; i < 4; i++)
      list_add(OP_WRITE, 0);
   first = list_length;
   for (i = 0; i < 16; i++)
      list_add(OP_READ, 0);
   if (!list_run())
      return 0;
   printf("read %x ", address);
   for (i = 0; i < 16; i++)
      printf("%02x", mail_get(LIST + (first + i) * 8u + 4u) >> 24);
   printf("\n");
   return 1;
}

static int card_slot(void)
{
   list_length = 0;
   if (!list_run())
      return 0;
   printf("slot %s\n", mail_get(LIST + 4u) & STATUS_PRESENT ? "card" : "empty");
   return 1;
}

#define SYM(var, type, name) do { var = (type)lib_sym(core, name); \
   if (!var) { fprintf(stderr, "the core has no %s\n", name); return 2; } } while (0)

int main(int argc, char **argv)
{
   void *core;
   void (*p_set_environment)(retro_environment_t);
   void (*p_set_video_refresh)(retro_video_refresh_t);
   void (*p_set_audio_sample)(retro_audio_sample_t);
   void (*p_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*p_set_input_poll)(retro_input_poll_t);
   void (*p_set_input_state)(retro_input_state_t);
   void (*p_init)(void);
   bool (*p_load_game)(const struct retro_game_info *);
   size_t (*p_serialize_size)(void);
   bool (*p_serialize)(void *, size_t);
   bool (*p_unserialize)(const void *, size_t);
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   void *(*p_memory_data)(unsigned);
   struct retro_game_info game;
   int i, failed = 0;
   unsigned k;

   if (argc == 2)
      return write_program(argv[1]);
   if (argc < 6)
   {
      fprintf(stderr, "usage: memcard <out.dol>\n"
            "       memcard <core> <content> <system dir> <save dir> <shared> [step]...\n");
      return 2;
   }
   system_dir = argv[3];
   save_dir   = argv[4];
   shared     = argv[5];

   core = lib_open(argv[1]);
   if (!core)
   {
      fprintf(stderr, "cannot open %s\n", argv[1]);
      return 2;
   }
   SYM(p_set_environment, void (*)(retro_environment_t), "retro_set_environment");
   SYM(p_set_video_refresh, void (*)(retro_video_refresh_t), "retro_set_video_refresh");
   SYM(p_set_audio_sample, void (*)(retro_audio_sample_t), "retro_set_audio_sample");
   SYM(p_set_audio_sample_batch, void (*)(retro_audio_sample_batch_t),
         "retro_set_audio_sample_batch");
   SYM(p_set_input_poll, void (*)(retro_input_poll_t), "retro_set_input_poll");
   SYM(p_set_input_state, void (*)(retro_input_state_t), "retro_set_input_state");
   SYM(p_init, void (*)(void), "retro_init");
   SYM(p_load_game, bool (*)(const struct retro_game_info *), "retro_load_game");
   SYM(run, void (*)(void), "retro_run");
   SYM(p_serialize_size, size_t (*)(void), "retro_serialize_size");
   SYM(p_serialize, bool (*)(void *, size_t), "retro_serialize");
   SYM(p_unserialize, bool (*)(const void *, size_t), "retro_unserialize");
   SYM(p_unload_game, void (*)(void), "retro_unload_game");
   SYM(p_deinit, void (*)(void), "retro_deinit");
   SYM(p_memory_data, void *(*)(unsigned), "retro_get_memory_data");

   p_set_environment(env_cb);
   p_set_video_refresh(video_cb);
   p_set_audio_sample(audio_cb);
   p_set_audio_sample_batch(audio_batch_cb);
   p_set_input_poll(input_poll_cb);
   p_set_input_state(input_state_cb);
   p_init();
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   if (!p_load_game(&game))
   {
      fprintf(stderr, "the core did not load %s\n", argv[2]);
      return 1;
   }
   for (k = 0; k < 20; k++)
      run();
   ram = (unsigned char *)p_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   if (!ram)
   {
      fprintf(stderr, "the core has no RAM\n");
      return 1;
   }

   for (i = 6; i < argc && !failed; i++)
   {
      const char *a = argv[i];
      const char *v = strchr(a, '=');
      char code[5];
      unsigned x = 0, y = 0;
      v = v ? v + 1 : "";
      if (!strncmp(a, "run=", 4))
      {
         for (k = (unsigned)atoi(v); k; k--)
            run();
      }
      else if (!strncmp(a, "save=", 5) || !strncmp(a, "load=", 5))
      {
         const int load = a[0] == 'l';
         FILE *f        = fopen(v, load ? "rb" : "wb");
         size_t size    = 0;
         void *state;
         if (!load)
            size = p_serialize_size();
         else if (f && !fseek(f, 0, SEEK_END))
         {
            size = (size_t)ftell(f);
            rewind(f);
         }
         state  = malloc(size ? size : 1);
         failed = !state || !f;
         if (!failed && load)
            failed = fread(state, 1, size, f) != size || !p_unserialize(state, size);
         else if (!failed)
            failed = !p_serialize(state, size) || fwrite(state, 1, size, f) != size;
         if (f)
            fclose(f);
         free(state);
      }
      else if (!strncmp(a, "write=", 6) && sscanf(v, "%x,%x", &x, &y) == 2)
         failed = !card_write(x, y);
      else if (!strncmp(a, "fill=", 5) && sscanf(v, "%x,%u", &x, &y) == 2)
      {
         for (k = 0; k < y && !failed; k++)
            failed = !card_write(x + k * PAGE_SIZE, k & 0xffu);
      }
      else if (!strncmp(a, "file=", 5) && strlen(v) > 4 &&
            sscanf(v, "%4[^,],%u,%x", code, &x, &y) == 3)
         failed = !card_file(code, x, y);
      else if (!strncmp(a, "late=", 5) && strlen(v) > 4 &&
            sscanf(v, "%4[^,],%u,%x", code, &x, &y) == 3)
         failed = !card_file_late(code, x, y);
      else if (!strncmp(a, "stamp=", 6) && strlen(v) > 4 &&
            sscanf(v, "%4[^,],%u,%x", code, &x, &y) == 3)
         failed = !card_stamp(code, x, y);
      else if (!strcmp(a, "delete"))
         failed = !card_delete();
      else if (!strcmp(a, "die"))
      {
         fflush(stdout);
         wait_second();
         raise(SIGTERM);
      }
      else if (!strncmp(a, "read=", 5) && sscanf(v, "%x", &x) == 1)
         failed = !card_read(x);
      else if (!strcmp(a, "slot"))
         failed = !card_slot();
      else
         failed = 1;
      if (failed)
         printf("failed at %s\n", a);
   }

   p_unload_game();
   p_deinit();
   return failed;
}
