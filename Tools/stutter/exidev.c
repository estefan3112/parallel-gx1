/* exidev: writes a GameCube program (.dol) that does what it is given in
 * RAM with the EXI channels' registers, and is the frontend that gives it,
 * for any device in a slot.
 *
 *    exidev <out.dol>
 *    exidev <core> <content> <system dir> <save dir> <A> <B> <SP1> <mode>
 *           [seed] [rounds]
 *
 * A, B and SP1 are the numbers of the devices there, as in EXI_Types.h; the
 * core has them from its settings, and this only for what to say to them.
 * mode is
 *
 *    fuzz   random transfers of the kinds each device has, with states
 *           saved and loaded in between. A line for each round has a hash of
 *           all that was read, and of the state: the same for two cores.
 *    wild   the same with nothing kept to what a program would send. For a
 *           core built with sanitizers.
 *    mic    records from a microphone here whose samples count up, and says
 *           whether they came whole and at the rate asked for. B is 4.
 *    echo   sends back what a USB Gecko in A gets, for the rounds
 *    net    puts the broadband adapter in SP1 on its network, and takes
 *           commands: "send <hex>" for a frame of the program's, "run <n>"
 *           for n runs, each frame that comes then being a line "got <hex>",
 *           and "echo <n>", which sends each back with its two addresses
 *           swapped instead
 *    modem  dials with the modem in SP1 and sends back what comes, for the
 *           rounds, dialing again when told to by a "+"
 *
 * exidev.sh runs it.
 *
 * The program: a mailbox at MAILBOX, and a list of (address, value) pairs
 * after it, run each time the mailbox's first word is set. The value is
 * stored to the address, or with its lowest bit set loaded from the one
 * below it; 0 ends the list.
 *
 * C89, no dependencies but libretro.h: builds on Linux (with -ldl) and on
 * Windows. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <libretro.h>

typedef unsigned int u32;
typedef void (*func_t)(void);

#define LOAD_ADDRESS 0x80003100u
#define MAILBOX 0x00500000u
#define LIST 0x100u
#define LIST_MAX 4000u
#define BUFFER 0x00600000u
#define BUFFER_SIZE 0x10000u

/* The mailbox's words */
#define MAIL_GO 0x0u
#define MAIL_DONE 0x4u

/* EXI channel 0; the next is CHANNEL_SIZE on */
#define EXI_BASE 0xcc006800u
#define CHANNEL_SIZE 0x14u
#define EXI_STATUS 0x0u
#define EXI_ADDRESS 0x4u
#define EXI_LENGTH 0x8u
#define EXI_CONTROL 0xcu
#define EXI_DATA 0x10u
#define STATUS_ACK 0x80au /* all three interrupts */

/* The devices */
#define DEVICE_DUMMY 0
#define DEVICE_MEMORY_CARD 1
#define DEVICE_IPL 2
#define DEVICE_AD16 3
#define DEVICE_ETHERNET 5
#define DEVICE_MIC 4
#define DEVICE_BASEBOARD 6
#define DEVICE_GECKO 7
#define DEVICE_FOLDER 8
#define DEVICE_AGP 9
#define DEVICE_ETHERNET_XLINK 10
#define DEVICE_ETHERNET_TAP_SERVER 11
#define DEVICE_ETHERNET_BUILT_IN 12
#define DEVICE_MODEM 13
#define DEVICE_ETHERNET_IPC 14

static const char *system_dir;
static const char *save_dir;
static int device_a, device_b, device_sp1;
static const char *sp1_option;
static const char *cpu_thread_option = "disabled";
static const char *aspect_option;
static int has_mic;
static unsigned char *ram;
static void (*run)(void);
static u32 list_length;
static u32 channel;
static int wild;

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
   u32 idle, next, advance, i, text_size;
   u32 to_done, to_load;
   FILE *f;

   d_form(15, 3, 0, 0xc000u | (MAILBOX >> 16));   /* lis r3, uncached */

   idle = ncode;
   d_form(32, 5, 3, MAIL_GO);                     /* a loop the core skips */
   cmpwi(5, 0);
   branch_if(BEQ, idle);

   d_form(14, 6, 3, LIST);
   next = ncode;
   d_form(32, 7, 6, 0);                           /* the address */
   d_form(32, 8, 6, 4);                           /* its value */
   cmpwi(7, 0);
   to_done = branch_if(BEQ, 0);
   d_form(28, 7, 9, 1);
   to_load = branch_if(BNE, 0);
   d_form(36, 8, 7, 0);
   advance = ncode;
   d_form(14, 6, 6, 8);
   branch(next);

   aim(to_load);
   d_form(32, 8, 7, 0xffffu);                     /* lwz r8, -1(r7) */
   d_form(36, 8, 6, 4);
   branch(advance);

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
static void *lib_open(const char *path) { return (void *)LoadLibraryA(path); }
static func_t lib_sym(void *lib, const char *name)
{
   return (func_t)GetProcAddress((HMODULE)lib, name);
}
#else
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

/* A microphone whose samples count up, as many as a frame has at its rate: from 1 to this and on
 * from 1, as the core gives 0 for want of any */
#define MIC_VALUES 0x7fffu

static int mic_rate;
static u32 mic_time; /* in 60ths of a sample */
static u32 mic_ready;
static u32 mic_next;

static retro_microphone_t *RETRO_CALLCONV mic_open(const retro_microphone_params_t *params)
{
   mic_rate = (int)params->rate;
   return (retro_microphone_t *)&mic_rate;
}
static void RETRO_CALLCONV mic_close(retro_microphone_t *mic) { (void)mic; mic_rate = 0; }
static bool RETRO_CALLCONV mic_params(const retro_microphone_t *mic, retro_microphone_params_t *p)
{
   (void)mic;
   p->rate = (unsigned)mic_rate;
   return true;
}
static bool RETRO_CALLCONV mic_set_state(retro_microphone_t *mic, bool on)
{
   (void)mic; (void)on;
   return true;
}
static bool RETRO_CALLCONV mic_get_state(const retro_microphone_t *mic) { (void)mic; return true; }
static int RETRO_CALLCONV mic_read(retro_microphone_t *mic, int16_t *samples, size_t count)
{
   size_t i;
   (void)mic;
   if (count > mic_ready)
      count = mic_ready;
   for (i = 0; i < count; i++)
      samples[i] = (int16_t)(mic_next++ % MIC_VALUES + 1u);
   mic_ready -= (u32)count;
   return (int)count;
}
static void mic_frame(void)
{
   mic_time  += (u32)mic_rate;
   mic_ready += mic_time / 60u;
   mic_time  %= 60u;
}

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
            v->value = cpu_thread_option;
         else if (aspect_option && !strcmp(v->key, "dolphin_aspect_ratio"))
            v->value = aspect_option;
         else if (!strcmp(v->key, "dolphin_shared_memory_cards"))
            v->value = "enabled";
         else if (!strcmp(v->key, "dolphin_gc_sp1"))
            v->value = sp1_option;
         else if (has_mic && !strcmp(v->key, "dolphin_enable_gamecube_mic"))
            v->value = "enabled";
         else
            return false;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE:
      {
         struct retro_microphone_interface *mic = (struct retro_microphone_interface *)data;
         if (!has_mic)
            return false;
         mic->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION;
         mic->open_mic          = mic_open;
         mic->close_mic         = mic_close;
         mic->get_params        = mic_params;
         mic->set_mic_state     = mic_set_state;
         mic->get_mic_state     = mic_get_state;
         mic->read_mic          = mic_read;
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

/* One more pair; what its value is after the run is at the place returned */
static u32 list_add(u32 address, u32 value)
{
   const u32 at = LIST + list_length * 8u;
   if (list_length < LIST_MAX)
   {
      mail_put(at, address);
      mail_put(at + 4u, value);
      list_length++;
   }
   return at + 4u;
}

static u32 reg_write(u32 offset, u32 value)
{
   return list_add(EXI_BASE + channel * CHANNEL_SIZE + offset, value);
}

static u32 reg_read(u32 offset)
{
   return list_add(EXI_BASE + channel * CHANNEL_SIZE + offset + 1u, 0);
}

static int list_run(void)
{
   const u32 done = mail_get(MAIL_DONE);
   u32 i;
   mail_put(LIST + list_length * 8u, 0);
   mail_put(MAIL_GO, 1);
   for (i = 0; i < 60; i++)
   {
      if (has_mic)
         mic_frame();
      run();
      if (mail_get(MAIL_DONE) != done)
         return 1;
   }
   printf("the program does not answer\n");
   return 0;
}

/* The transfers */

static void select_device(u32 device, u32 other_bits)
{
   reg_write(EXI_STATUS, (0x80u << device) | 0x40u | STATUS_ACK | other_bits);
}

static void deselect(void)
{
   reg_write(EXI_STATUS, STATUS_ACK);
}

static void imm_write(u32 value, u32 size)
{
   reg_write(EXI_DATA, value);
   reg_write(EXI_CONTROL, 5u | ((size - 1u) << 4));
}

static u32 imm_read(u32 size)
{
   reg_write(EXI_CONTROL, 1u | ((size - 1u) << 4));
   return reg_read(EXI_DATA);
}

static u32 imm_read_write(u32 value)
{
   reg_write(EXI_DATA, value);
   reg_write(EXI_CONTROL, 9u | 0x30u);
   return reg_read(EXI_DATA);
}

static void dma(int is_write, u32 address, u32 size)
{
   reg_write(EXI_ADDRESS, address);
   reg_write(EXI_LENGTH, size);
   reg_write(EXI_CONTROL, is_write ? 7u : 3u);
}

/* Random ones */

static u32 random_state;

static u32 rnd(u32 below)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return below ? random_state % below : random_state;
}

static void random_dma(u32 max_size)
{
   const u32 size = (rnd(max_size / 32u) + 1u) * 32u;
   dma(rnd(3) == 0, BUFFER + rnd((BUFFER_SIZE - size) / 32u + 1u) * 32u, size);
}

static void random_transfers(u32 count)
{
   while (count--)
   {
      const u32 size = rnd(4) + 1u;
      if (rnd(16) == 0)
         random_dma(0x200);
      else if (rnd(3) == 0)
         imm_write(rnd(0), size);
      else
         imm_read(size);
   }
}

static void random_ipl(void)
{
   u32 address;
   switch (rnd(8))
   {
      case 0:  address = rnd(0x200000);                         break;
      case 1:  address = 0x1fff00u + rnd(0x100);                break;
      case 2:  address = 0x1afe00u + rnd(0x4d000);              break;
      case 3:
      case 4:  address = 0x800000u + rnd(0x46);                 break;
      case 5:  address = 0x800400u + (rnd(2) ? 0 : rnd(0x54));  break;
      case 6:  address = 0x840020u - rnd(2);                    break;
      default: address = 0xc00000u + rnd(9);                    break;
   }
   imm_write((rnd(3) == 0 ? 0x80000000u : 0u) | (address << 6), 4);
   if (rnd(3) == 0)
      random_dma(0x4000);
   random_transfers(rnd(12));
}

static void random_card(void)
{
   static const unsigned char commands[] = {
      0x00, 0x52, 0x52, 0x52, 0x81, 0x83, 0x85, 0x89, 0xf1, 0xf2, 0xf2, 0xf2, 0xf4, 0x88
   };
   u32 command = commands[rnd(sizeof(commands))];
   u32 count   = rnd(8);
   u32 i;
   if (command == 0xf4 && rnd(8))
      command = 0xf2;
   if (wild && rnd(8) == 0)
      command = rnd(256);
   imm_write(command << 24, 1);
   if (command == 0xf1 || command == 0xf2 || command == 0x52)
   {
      /* few blocks, so that they are met again */
      const u32 address = wild && rnd(4) == 0 ? rnd(0) : rnd(12) * 0x2000u + rnd(64) * 0x80u;
      imm_write(((address >> 17) << 24) | ((address >> 9 & 0xffu) << 16)
            | ((address >> 7 & 3u) << 8), command == 0xf1 ? 2 : 4);
      if (command == 0x52)
      {
         imm_write(0, 4);
         if (rnd(2))
            dma(0, BUFFER + rnd(64) * 0x200u, 0x200);
      }
      else if (command == 0xf2)
      {
         if (rnd(2))
            dma(1, BUFFER + rnd(64) * 0x80u, 0x80);
         else
            count += rnd(40);
      }
   }
   for (i = 0; i < count; i++)
   {
      if (rnd(2))
         imm_write(rnd(0), rnd(4) + 1u);
      else
         imm_read(rnd(4) + 1u);
   }
}

static void random_mic(void)
{
   static const unsigned char commands[] = { 0x00, 0x20, 0x20, 0x40, 0x40, 0x80, 0x80, 0xff };
   const u32 command = commands[rnd(sizeof(commands))];
   imm_write(command << 24, 1);
   if (wild)
      random_transfers(rnd(20));
   else if (command == 0x00)
      imm_read(4);
   else if (command == 0x20)
      random_dma(0x80);
   else if (command == 0x40)
      imm_read(2);
   else if (command == 0x80) /* not the size past the last */
      imm_write((rnd(0x10000) & ~0x4000u) << 16, 2);
}

static void random_agp(void)
{
   u32 count = 1 + rnd(4);
   if (rnd(6) == 0)
      count = 90; /* an address and data for the EEPROM, a bit each */
   if (count == 90)
   {
      imm_write(0xae090000u, 4);
      imm_read(4);
   }
   while (count--)
   {
      static const unsigned char commands[] = { 0, 1, 2, 2, 3, 4, 4, 7, 9, 10, 11, 12 };
      const u32 command = wild ? rnd(16) : commands[rnd(sizeof(commands))];
      imm_write(0xae000000u | ((count > 4 ? 12u - rnd(8) / 7u : command) << 16), 4);
      imm_write(0, 1);
      if (!wild || rnd(3))
         imm_write(rnd(0), 4);
      imm_read(rnd(8) ? 4 : rnd(4) + 1u);
      if (rnd(4) == 0)
         imm_read(4);
   }
}

static void random_baseboard(void)
{
   static const unsigned char commands[] = {
      0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x05, 0x82, 0x83, 0x86, 0x87, 0xff
   };
   const u32 command = wild ? rnd(256) : commands[rnd(sizeof(commands))];
   imm_write((command << 24) | (rnd(3) << 16) | (rnd(3) << 8) | rnd(256), 4);
   imm_read(1);
   random_transfers(rnd(4));
}

/* The broadband adapter's registers and memory */
#define BBA_NCRA 0x00u
#define BBA_NCRB 0x01u
#define BBA_IMR 0x08u
#define BBA_BP 0x0au
#define BBA_RWP 0x16u
#define BBA_RRP 0x18u
#define BBA_RHBP 0x1au
#define BBA_WRTXFIFOD 0x48u
#define BBA_PAGE 0x100u

static void bba_select(int is_write, u32 address)
{
   select_device(2, 0);
   imm_write((is_write ? 0xc0000000u : 0x80000000u) | (address << 8), 4);
}

static void random_ethernet(void)
{
   u32 address = rnd(3) ? rnd(0x50) : 0x100u + rnd(0xa00);
   if (wild)
      address = rnd(2) ? rnd(0x10000) : rnd(0x50);
   switch (rnd(4))
   {
      case 0: /* a register of the EXI side */
         address = rnd(2) ? 2u + rnd(2) : rnd(16);
         imm_write((rnd(2) ? 0x40000000u : 0u) | (address << 24), 2);
         break;
      case 1:
         imm_write(0xc0000000u | (address << 8), 4);
         break;
      case 2:
         imm_write(0xc0000000u | (BBA_WRTXFIFOD << 8), 4);
         if (rnd(2))
            dma(1, BUFFER + rnd(64) * 32u, (rnd(24) + 1u) * 32u);
         break;
      default:
         imm_write(0x80000000u | (address << 8), 4);
         if (rnd(2))
            dma(0, BUFFER + rnd(64) * 32u, (rnd(16) + 1u) * 32u);
         break;
   }
   random_transfers(rnd(8));
}

static void random_modem(void)
{
   static const u32 texts[] = { 0x41545a0du, 0x4154440du, 0x41544830u, 0x0d0a4154u };
   const u32 buffer = rnd(3) ? 0x03000000u : 0x08000000u;
   u32 size         = rnd(24) + 1u;
   switch (rnd(4))
   {
      case 0:
         imm_write(rnd(0x20) << 24, 4);
         imm_read(rnd(4) + 1u);
         break;
      case 1:
         imm_write(0x40000000u | (rnd(0x20) << 24), 4);
         imm_write(rnd(0), rnd(4) + 1u);
         break;
      case 2:
         imm_write(0x60000000u | buffer | (size << 8), 4);
         if (rnd(4) == 0)
            dma(1, BUFFER + rnd(64) * 32u, 32);
         for (; size >= 4; size -= 4)
            imm_write(buffer == 0x03000000u ? texts[rnd(4)] : rnd(0) | 0x7e00u, 4);
         break;
      default:
         imm_write(0x20000000u | buffer | (size << 8), 4);
         if (rnd(4) == 0)
            dma(0, BUFFER + rnd(64) * 32u, 32);
         for (; size >= 4; size -= 4)
            imm_read(4);
         break;
   }
   if (wild)
      random_transfers(rnd(8));
}

static void random_round(void)
{
   const u32 where = rnd(8);
   u32 device      = 0;
   int type;
   channel = 0;
   if (where < 3)
      type = device_a;
   else if (where < 4)
   {
      channel = 1;
      type    = device_b;
   }
   else if (where < 6)
   {
      device = 1;
      type   = DEVICE_IPL;
   }
   else
   {
      device = 2;
      type   = device_sp1;
   }

   if (rnd(16) == 0) /* the registers alone */
   {
      reg_write(EXI_STATUS, rnd(0));
      reg_read(EXI_STATUS);
      deselect();
   }
   select_device(device, rnd(4) == 0 ? rnd(0) & 0x405u : 0);
   switch (type)
   {
      case DEVICE_MEMORY_CARD:
      case DEVICE_FOLDER:    random_card();      break;
      case DEVICE_IPL:       random_ipl();       break;
      case DEVICE_MIC:       random_mic();       break;
      case DEVICE_AGP:       random_agp();       break;
      case DEVICE_BASEBOARD: random_baseboard(); break;
      case DEVICE_AD16:
         imm_write((rnd(4) ? 0xa0u + rnd(2) * 2u : rnd(2) * 0x11u) << 24, 1);
         random_transfers(rnd(4) + 1u);
         break;
      case DEVICE_GECKO:
         imm_read_write((7u + rnd(7)) << 28 | rnd(0x10000000));
         break;
      case DEVICE_ETHERNET:
      case DEVICE_ETHERNET_XLINK:
      case DEVICE_ETHERNET_TAP_SERVER:
      case DEVICE_ETHERNET_BUILT_IN:
      case DEVICE_ETHERNET_IPC:
         random_ethernet();
         break;
      case DEVICE_MODEM:     random_modem();     break;
      default:
         random_transfers(rnd(6));
         break;
   }
   reg_read(EXI_STATUS);
   reg_read(EXI_CONTROL);
   /* the microphone's status is two bytes, and a program sends no more */
   if (rnd(8) || (type == DEVICE_MIC && !wild))
      deselect();
}

static u32 hash(u32 h, const unsigned char *data, size_t size)
{
   while (size--)
      h = (h ^ *data++) * 0x01000193u;
   return h;
}

static size_t (*p_serialize_size)(void);
static bool (*p_serialize)(void *, size_t);
static bool (*p_unserialize)(const void *, size_t);

static int fuzz(u32 rounds)
{
   const size_t size    = p_serialize_size();
   unsigned char *state = (unsigned char *)calloc(1, size);
   u32 round, i;
   int has_state        = 0;

   if (!state)
      return 1;
   for (i = 0; i < BUFFER_SIZE; i++)
      ram[BUFFER + i] = (unsigned char)rnd(0);

   for (round = 0; round < rounds; round++)
   {
      u32 h = 0x811c9dc5u;
      list_length = 0;
      for (i = rnd(8) + 1u; i; i--)
         random_round();
      if (!list_run())
         break;
      h = hash(h, ram + MAILBOX + LIST, list_length * 8u);
      h = hash(h, ram + BUFFER, BUFFER_SIZE);
      printf("%u %08x", round, h);
      if (rnd(8) == 0)
      {
         has_state = p_serialize(state, size);
         printf(" state %08x", has_state ? hash(0x811c9dc5u, state, size) : 0u);
      }
      else if (has_state && rnd(12) == 0)
         printf(" load %d", (int)p_unserialize(state, size));
      printf("\n");
   }
   free(state);
   return round != rounds;
}

/* Records at each rate with each size, a buffer when its interrupt is there */
static int record(void)
{
   u32 rate, size;
   int failed = 0;
   channel    = 1;
   for (rate = 0; rate < 3; rate++)
   {
      for (size = 0; size < 3; size++)
      {
         const u32 samples = 16u << size;
         u32 frame, last = 0, total = 0, breaks = 0;
         mic_next = mic_ready = mic_time = 0;
         list_length = 0;
         select_device(0, 0);
         imm_write(0x80000000u, 1);
         imm_write(0x80000000u | (rate << 27) | (size << 29), 2);
         deselect();
         if (!list_run())
            return 1;
         for (frame = 0; frame < 120; frame++)
         {
            /* what a frame has at the most */
            const u32 reads = (11025u << rate) / 60u / samples + 1u;
            u32 at[64], i, k;
            u32 left = reads;
            while (left)
            {
               const u32 now = left < 64 ? left : 64;
               list_length   = 0;
               for (i = 0; i < now; i++)
               {
                  select_device(0, 0);
                  imm_write(0x20000000u, 1);
                  at[i] = list_length;
                  for (k = 0; k < samples; k += 2)
                     imm_read(4);
                  deselect();
               }
               if (!list_run())
                  return 1;
               for (i = 0; i < now; i++)
               {
                  for (k = 0; k < samples; k++)
                  {
                     /* two pairs a read: the second has two samples */
                     const u32 pair  = mail_get(LIST + (at[i] + k / 2u * 2u + 1u) * 8u + 4u);
                     const u32 value = (k & 1u) ? pair & 0xffffu : pair >> 16;
                     u32 step;
                     if (!value) /* silence, for want of a buffer */
                        break;
                     step = (value + MIC_VALUES - last) % MIC_VALUES;
                     if (step > 1u)
                        breaks++;
                     total += step;
                     last   = value;
                  }
               }
               left -= now;
            }
         }
         list_length = 0;
         select_device(0, 0);
         imm_write(0x80000000u, 1);
         imm_write(0, 2);
         deselect();
         if (!list_run())
            return 1;
         /* three quarters of what was recorded, to leave the start and the end room */
         if (breaks || total * 4u < (11025u << rate) * 2u * 3u)
            failed = 1;
         printf("rate %u size %u: %u samples, %u breaks\n", 11025u << rate, samples * 2u, total,
               breaks);
      }
   }
   return failed;
}

static int echo(u32 rounds)
{
   u32 count = 0;
   channel   = 0;
   while (rounds--)
   {
      u32 at[200];
      u32 bytes = 0;
      u32 i;
      static unsigned char pending[200];
      static u32 num_pending;
      list_length = 0;
      select_device(0, 0);
      for (i = 0; i < num_pending; i++)
         imm_read_write(0xb0000000u | ((u32)pending[i] << 20));
      for (i = 0; i < 200; i++)
         at[i] = imm_read_write(0xa0000000u);
      deselect();
      if (!list_run())
         return 1;
      for (i = 0; i < 200; i++)
      {
         const u32 value = mail_get(at[i]);
         if (value & 0x08000000u)
            pending[bytes++] = (unsigned char)(value >> 16);
      }
      num_pending = bytes;
      count      += bytes;
   }
   printf("%u bytes\n", count);
   return 0;
}

/* The modem: an AT command, then its reply printed */
static int modem_command(const char *text)
{
   const u32 size = (u32)strlen(text);
   u32 at[8], i;
   list_length = 0;
   select_device(2, 0);
   imm_write(0x63000000u | (size << 8), 4);
   for (i = 0; i < size; i++)
      imm_write((u32)(unsigned char)text[i] << 24, 1);
   deselect();
   select_device(2, 0);
   imm_write(0x23000000u | (32u << 8), 4);
   for (i = 0; i < 8; i++)
      at[i] = imm_read(4);
   deselect();
   if (!list_run())
      return 0;
   for (i = 0; i < 32; i++)
   {
      const int c = (int)(mail_get(at[i / 4]) >> (24 - i % 4 * 8)) & 0xff;
      putchar(c == '\r' ? ' ' : c >= 0x20 && c < 0x7f ? c : '.');
   }
   printf("\n");
   fflush(stdout);
   return 1;
}

static int modem(u32 rounds)
{
   channel = 0;
   if (!modem_command("ATDT1\r"))
      return 1;
   while (rounds--)
   {
      u32 at, size;
      list_length = 0;
      select_device(2, 0);
      imm_write(0x0b000000u, 4);
      at = imm_read(2);
      deselect();
      if (!list_run())
         return 1;
      size = mail_get(at) >> 16;
      if (!size)
         continue;
      list_length = 0;
      select_device(2, 0);
      imm_write(0x28000000u | (size << 8), 4);
      dma(0, BUFFER, size);
      deselect();
      select_device(2, 0);
      imm_write(0x68000000u | (size << 8), 4);
      dma(1, BUFFER, size);
      deselect();
      if (!list_run())
         return 1;
      if (memchr(ram + BUFFER, '+', size)
            && (!modem_command("ATH0\r") || !modem_command("ATDT1\r")))
         return 1;
   }
   return 0;
}

static void bba_write(u32 address, u32 value, u32 size)
{
   bba_select(1, address);
   imm_write(value << ((4u - size) * 8u), size);
   deselect();
}

static int net_send(const unsigned char *frame, u32 size)
{
   u32 i;
   list_length = 0;
   bba_select(1, BBA_WRTXFIFOD);
   for (i = 0; i < size; i += 4)
   {
      const u32 left = size - i;
      u32 word       = 0;
      u32 k;
      for (k = 0; k < 4; k++)
         word = (word << 8) | (k < left ? frame[i + k] : 0u);
      imm_write(word, left < 4 ? left : 4);
   }
   deselect();
   bba_write(BBA_NCRA, 0x0c, 1);
   return list_run();
}

/* A frame that came into frame; its size, 0 for none, or -1 */
static int net_receive(unsigned char *frame)
{
   u32 at, page, last, size;
   list_length = 0;
   bba_select(0, BBA_RWP);
   at = imm_read(4);
   deselect();
   if (!list_run())
      return -1;
   /* two little-endian registers */
   last = ram[MAILBOX + at];
   page = ram[MAILBOX + at + 2];
   if (last == page)
      return 0;

   list_length = 0;
   bba_select(0, page * BBA_PAGE);
   dma(0, BUFFER, (0x10u - page) * BBA_PAGE);
   deselect();
   bba_select(0, BBA_PAGE);
   dma(0, BUFFER + (0x10u - page) * BBA_PAGE, 0x800u);
   deselect();
   if (!list_run())
      return -1;
   last = ram[BUFFER] | ((ram[BUFFER + 1] & 0xfu) << 8);
   size = (ram[BUFFER + 1] >> 4) | ((u32)ram[BUFFER + 2] << 4);
   if (size < 4 || size > 0x804u)
   {
      printf("a descriptor of %u bytes\n", size);
      return -1;
   }
   memcpy(frame, ram + BUFFER + 4, size - 4);

   list_length = 0;
   bba_write(BBA_RRP, last << 8, 2);
   reg_write(EXI_STATUS, STATUS_ACK);
   return list_run() ? (int)size - 4 : -1;
}

static int net(void)
{
   static char line[0x1400];
   static unsigned char frame[0x900];
   channel     = 0;
   list_length = 0;
   bba_write(BBA_NCRB, 0x11, 1);          /* any frame */
   bba_write(BBA_BP, 0x0100, 2);
   bba_write(BBA_RHBP, 0x0f00, 2);
   bba_write(BBA_RWP, 0x0100, 2);
   bba_write(BBA_RRP, 0x0100, 2);
   bba_write(BBA_IMR, 0x06, 1);
   bba_write(BBA_NCRA, 0x01, 1);          /* reset, then receive */
   bba_write(BBA_NCRA, 0x08, 1);
   if (!list_run())
      return 1;
   printf("ready\n");
   fflush(stdout);

   while (fgets(line, sizeof(line), stdin))
   {
      const int is_echo = !strncmp(line, "echo ", 5);
      if (!strncmp(line, "send ", 5))
      {
         u32 size = 0;
         unsigned byte;
         while (size < sizeof(frame) && sscanf(line + 5 + size * 2, "%2x", &byte) == 1)
            frame[size++] = (unsigned char)byte;
         if (!net_send(frame, size))
            return 1;
      }
      else if (is_echo || !strncmp(line, "run ", 4))
      {
         int runs = atoi(line + 4);
         for (; runs > 0; runs--)
         {
            int size;
            while ((size = net_receive(frame)) > 0)
            {
               int i;
               if (is_echo)
               {
                  for (i = 0; i < 6; i++)
                  {
                     const unsigned char byte = frame[i];
                     frame[i]     = frame[i + 6];
                     frame[i + 6] = byte;
                  }
                  if (!net_send(frame, (u32)size))
                     return 1;
                  continue;
               }
               printf("got ");
               for (i = 0; i < size; i++)
                  printf("%02x", frame[i]);
               printf("\n");
            }
            if (size < 0)
               return 1;
         }
         printf("done\n");
         fflush(stdout);
      }
   }
   return 0;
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
   void (*p_unload_game)(void);
   void (*p_deinit)(void);
   void *(*p_memory_data)(unsigned);
   struct retro_game_info game;
   const char *mode;
   u32 rounds;
   int k, failed;

   if (argc == 2)
      return write_program(argv[1]);
   if (argc < 9)
   {
      fprintf(stderr, "usage: exidev <out.dol>\n"
            "       exidev <core> <content> <system dir> <save dir> <A> <B> <SP1> <mode>"
            " [seed] [rounds]\n");
      return 2;
   }
   system_dir   = argv[3];
   save_dir     = argv[4];
   device_a     = atoi(argv[5]);
   device_b     = atoi(argv[6]);
   device_sp1   = atoi(argv[7]);
   sp1_option   = argv[7];
   mode         = argv[8];
   random_state = (argc > 9 ? (u32)atoi(argv[9]) : 1u) * 2654435761u | 1u;
   rounds       = argc > 10 ? (u32)atoi(argv[10]) : 200u;
   has_mic      = !strcmp(mode, "mic");
   wild         = !strcmp(mode, "wild");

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

   if (has_mic)
      failed = record();
   else if (!strcmp(mode, "net"))
      failed = net();
   else if (!strcmp(mode, "modem"))
      failed = modem(rounds);
   else if (!strcmp(mode, "echo"))
      failed = echo(rounds);
   else
      failed = fuzz(rounds);

   p_unload_game();
   p_deinit();
   return failed;
}
