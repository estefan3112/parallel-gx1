/* The DSP's recompiler against its interpreter (dspjit.sh): made-up programs run on two DSPs, one
 * a block or some thousand cycles at a time by the recompiler, the other an instruction at a time
 * until it is in the same state, which it must come to. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/FileUtil.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPDisassembler.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"

#define ARAM_SIZE 0x10000

/* A DSP, and what of its host it can change */
typedef struct machine
{
   dsp_core_t *core;
   u8 aram[ARAM_SIZE];
   u8 memory[ARAM_SIZE];
   unsigned interrupts;
} machine_t;

CPUInfo cpu_info; /* none of the features there may be */

static machine_t s_machines[2];
static machine_t *s_now; /* the one that runs */
static unsigned s_complaints;
static unsigned s_skipped;
static u16 s_iram[DSP_IRAM_SIZE];
static u16 s_irom[DSP_IROM_SIZE];

/* ---- What the DSP needs of the rest of the core ---- */

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   va_list args;
   (void)yes_no;
   (void)style;
   (void)log_type;
   if (s_complaints++ < 5)
   {
      printf("%s:%d: ", file, line);
      va_start(args, format);
      vprintf(format, args);
      va_end(args);
      printf("\n");
   }
   return false;
}

/* those of ROMs that are known */
u32 common_hash_adler32(const u8 *data, size_t len)
{
   (void)data;
   return len == DSP_IROM_BYTE_SIZE ? 0x66f334fe : 0xf3b93527;
}

/* no state is saved, no capture made and no code dumped here */
void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   (void)p;
   (void)data;
   (void)size;
}

void pointer_wrap_do_bool(pointer_wrap_t *p, bool *x)
{
   (void)p;
   (void)x;
}

void pointer_wrap_do_atomic_int(pointer_wrap_t *p, retro_atomic_int_t *x)
{
   (void)p;
   (void)x;
}

bool common_pcap_open(common_pcap_t *pcap, const char *path, uint32_t link_type)
{
   (void)pcap;
   (void)path;
   (void)link_type;
   return false;
}

void common_pcap_close(common_pcap_t *pcap)
{
   (void)pcap;
}

void common_pcap_add_packet(common_pcap_t *pcap, const void *head, size_t head_size,
      const void *tail, size_t tail_size)
{
   (void)pcap;
   (void)head;
   (void)head_size;
   (void)tail;
   (void)tail_size;
}

const char *common_file_user_path(unsigned int dir_index)
{
   (void)dir_index;
   return "";
}

bool filestream_write_file(const char *path, const void *data, int64_t size)
{
   (void)path;
   (void)data;
   (void)size;
   return false;
}

RFILE *rfile_open(const char *path, const char *mode)
{
   (void)path;
   (void)mode;
   return NULL;
}

bool rfile_write(RFILE *file, const void *data, size_t len)
{
   (void)file;
   (void)data;
   (void)len;
   return false;
}

bool rfile_close(RFILE *file)
{
   (void)file;
   return false;
}

uint8_t dspi_read_aram(const dsp_interface_t *dspi, uint32_t address)
{
   (void)dspi;
   return s_now->aram[address % ARAM_SIZE];
}

void dspi_write_aram(dsp_interface_t *dspi, uint8_t value, uint32_t address)
{
   (void)dspi;
   s_now->aram[address % ARAM_SIZE] = value;
}

void dsp_hle_axgc_sample_read_end(dsp_accelerator_t *acc)
{
   (void)acc;
}

void dsp_hle_axwii_sample_read_end(dsp_accelerator_t *acc)
{
   (void)acc;
}

bool dsp_host_load_roms(u16 *irom, u16 *coef)
{
   (void)irom;
   (void)coef;
   return true;
}

void dsp_host_init_accelerator(dsp_accelerator_t *acc, struct sdsp *dsp)
{
   dsp_accel_init(acc, NULL, DSP_ACCEL_LLE, dsp);
}

void dsp_host_dma_to_dsp(u16 *dst, u32 addr, u32 size)
{
   u32 i;
   for (i = 0; i < size / 2; i++)
      dst[i] = (u16)(s_now->memory[(addr + i * 2) % ARAM_SIZE] * 257u + i * 7u);
}

void dsp_host_dma_from_dsp(const u16 *src, u32 addr, u32 size)
{
   u32 i;
   for (i = 0; i < size; i++)
      s_now->memory[(addr + i) % ARAM_SIZE] = ((const u8*)src)[i];
}

/* so that an idle loop is run as any other */
bool dsp_host_on_thread(void)
{
   return true;
}

void dsp_host_interrupt_request(void)
{
   s_now->interrupts++;
}

u64 dsp_host_time_base(void)
{
   return 0;
}

void dsp_host_check_again(int cycles)
{
   (void)cycles;
}

void dsp_host_code_loaded(struct dsp_core *core, const u8 *code, size_t size)
{
   (void)code;
   (void)size;
   dsp_core_clear_iram(core);
   dsp_analyzer_analyze(&core->dsp.analyzer, core->dsp.iram, core->dsp.irom, core->dsp.pc);
}

void dsp_host_code_loaded_from(struct dsp_core *core, u32 addr, size_t size)
{
   (void)addr;
   dsp_host_code_loaded(core, NULL, size);
}

/* ---- The programs ---- */

static u32 s_random;

static u32 random32(void)
{
   s_random ^= s_random << 13;
   s_random ^= s_random >> 17;
   s_random ^= s_random << 5;
   return s_random;
}

static bool in_loop_group(u16 inst)
{
   return (inst & 0xffc0) == 0x0040 || (inst & 0xfe00) == 0x1000;
}

/* An instruction, more often than by chance one that loops, jumps, unmasks exceptions, sets modes,
 * or reads or writes a hardware register */
static u16 random_instruction(void)
{
   static const u16 often[] = {0x0021, 0x0040, 0x0041, 0x1003, 0x1100, 0x0060, 0x1108, 0x02df,
         0x02ff, 0x00de, 0xfffe, 0x02c0, 0x8000, 0x029c, 0x0002, 0x16fc, 0x16fd, 0x1303, 0x1305,
         0x8e00, 0x8f00, 0x8a00, 0x8b00, 0x8c00, 0x8d00, 0x00fd, 0xfffd, 0x26fe, 0x27fe, 0x02a0,
         0x03c0, 0x0080, 0x1c1e, 0x0098, 0x009e, 0x8400, 0x20dd, 0x20d3, 0x2cd3};
   if (random32() % 12 == 0)
      return often[random32() % (sizeof(often) / sizeof(often[0]))];
   return (u16)(random32() >> 7);
}

/* Both start alike, at the start of an instruction. */
static void random_state(void)
{
   sdsp_t *dsp = &s_machines[0].core->dsp;
   dsp_core_t *other = s_machines[1].core;
   unsigned i, k;

   for (i = 0; i < 4; i++)
   {
      dsp->r.ar[i] = (u16)(random32() & (random32() & 1 ? 0xffff : 0xfff));
      dsp->r.ix[i] = (u16)(random32() & (random32() & 1 ? 0xffff : 0xf));
      dsp->r.wr[i] = (u16)(random32() & 1 ? 0xffff : 0xffffu >> (random32() & 15));
      dsp->r.st[i] = (u16)((random32() & 0xfff) | (random32() & 1 ? 0x8000 : 0));
      dsp->reg_stack_ptrs[i] = (u8)(random32() & DSP_STACK_MASK);
      for (k = 0; k < DSP_STACK_DEPTH; k++)
         dsp->reg_stacks[i][k] = (u16)((random32() & 0xfff) | (random32() & 1 ? 0x8000 : 0));
   }
   dsp->r.cr             = (u16)(random32() & 0xff);
   dsp->r.sr             = (u16)(random32() & 0xffff & ~SR_100);
   dsp->r.prod.part.l    = (u16)random32();
   dsp->r.prod.part.m    = (u16)random32();
   dsp->r.prod.part.h    = (u16)(random32() & 0xff);
   dsp->r.prod.part.m2   = (u16)random32();
   for (i = 0; i < 2; i++)
   {
      /* of every size up to 40 bits */
      const s32 high     = (s32)(random32() | 1);
      dsp->r.ax[i].val   = random32();
      dsp->r.ac[i].val   = (u64)((s64)high * 256 + (s64)(random32() & 0xff));
      dsp->r.ac[i].val   = (u64)((s64)dsp->r.ac[i].val >> (random32() % 40));
   }
   do
      dsp->pc = (u16)((random32() & 0xfff) | (random32() & 1 ? 0x8000 : 0));
   while (!dsp_analyzer_is_start_of_instruction(&dsp->analyzer, dsp->pc));
   dsp->control_reg = 0;
   for (i = 0; i < DSP_DRAM_SIZE; i++)
      dsp->dram[i] = (u16)random32();
   for (i = 0; i < DSP_COEF_SIZE; i++)
      dsp->coef[i] = (u16)random32();
   for (i = 0; i < 256; i++)
      dsp->ifx_regs[i] = (u16)random32();
   dsp->ifx_regs[DSP_AMDM] = 0;
   dsp_host_init_accelerator(&dsp->accelerator, dsp);

   /* An exception raised while masked waits for its turn. */
   dsp->exceptions = 0;
   if (random32() % 4 == 0)
   {
      dsp->exceptions = (u8)(1u << (1 + random32() % 6));
      dsp->r.sr &= ~SR_INT_ENABLE;
   }

   other->dsp.r           = dsp->r;
   other->dsp.pc          = dsp->pc;
   other->dsp.control_reg = 0;
   other->dsp.exceptions  = dsp->exceptions;
   memcpy(other->dsp.reg_stack_ptrs, dsp->reg_stack_ptrs, sizeof(dsp->reg_stack_ptrs));
   memcpy(other->dsp.reg_stacks, dsp->reg_stacks, sizeof(dsp->reg_stacks));
   memcpy(other->dsp.dram, dsp->dram, DSP_DRAM_BYTE_SIZE);
   memcpy(other->dsp.coef, dsp->coef, DSP_COEF_BYTE_SIZE);
   memcpy(other->dsp.ifx_regs, dsp->ifx_regs, sizeof(dsp->ifx_regs));
   dsp_host_init_accelerator(&other->dsp.accelerator, &other->dsp);
   for (i = 0; i < 2; i++)
   {
      retro_atomic_store_release_int(&s_machines[i].core->dsp.mailbox[DSP_MAILBOX_CPU], 0);
      retro_atomic_store_release_int(&s_machines[i].core->dsp.mailbox[DSP_MAILBOX_DSP], 0);
      memset(s_machines[i].aram, 0x5a, ARAM_SIZE);
      memset(s_machines[i].memory, 0xa5, ARAM_SIZE);
      s_machines[i].interrupts = 0;
   }
}

static void load_program(void)
{
   unsigned i;

   for (i = 0; i < DSP_IRAM_SIZE; i++)
   {
      s_iram[i] = random_instruction();
      s_irom[i] = random_instruction();
   }
   for (i = 0; i < 2; i++)
   {
      dsp_core_t *core = s_machines[i].core;
      s_now            = &s_machines[i];
      common_unwrite_protect_memory(core->dsp.iram, DSP_IRAM_BYTE_SIZE, false);
      memcpy(core->dsp.iram, s_iram, DSP_IRAM_BYTE_SIZE);
      common_write_protect_memory(core->dsp.iram, DSP_IRAM_BYTE_SIZE, false);
      memcpy(core->dsp.irom, s_irom, DSP_IROM_BYTE_SIZE);
      dsp_host_code_loaded(core, NULL, DSP_IRAM_BYTE_SIZE);
   }
}

static bool same_registers(const sdsp_t *a, const sdsp_t *b)
{
   return a->pc == b->pc && a->control_reg == b->control_reg && a->exceptions == b->exceptions &&
         !memcmp(&a->r, &b->r, sizeof(a->r)) &&
         !memcmp(a->reg_stack_ptrs, b->reg_stack_ptrs, sizeof(a->reg_stack_ptrs));
}

static const char *difference(const machine_t *a, const machine_t *b)
{
   const sdsp_t *x = &a->core->dsp;
   const sdsp_t *y = &b->core->dsp;
   if (memcmp(x->reg_stacks, y->reg_stacks, sizeof(x->reg_stacks)))
      return "the stacks differ";
   if (memcmp(x->dram, y->dram, DSP_DRAM_BYTE_SIZE))
      return "the data memory differs";
   if (memcmp(x->iram, y->iram, DSP_IRAM_BYTE_SIZE))
      return "the instruction memory differs";
   if (memcmp(x->ifx_regs, y->ifx_regs, sizeof(x->ifx_regs)) ||
         sdsp_peek_mailbox(x, 0) != sdsp_peek_mailbox(y, 0) ||
         sdsp_peek_mailbox(x, 1) != sdsp_peek_mailbox(y, 1) ||
         x->accelerator.current_address != y->accelerator.current_address ||
         x->accelerator.reads_stopped != y->accelerator.reads_stopped ||
         x->accelerator.yn1 != y->accelerator.yn1 || x->accelerator.yn2 != y->accelerator.yn2)
      return "the hardware registers differ";
   if (memcmp(a->aram, b->aram, ARAM_SIZE) || memcmp(a->memory, b->memory, ARAM_SIZE))
      return "the memory outside differs";
   if (a->interrupts != b->interrupts)
      return "the interrupts differ";
   return NULL;
}

static void show(const sdsp_t *dsp, const char *name)
{
   printf("   %s: pc %04x sr %04x st %04x %04x %04x %04x ar %04x %04x %04x %04x exceptions %02x\n"
          "      ac %08x%08x %08x%08x ax %08x %08x prod %08x%08x\n",
         name, (unsigned)dsp->pc, (unsigned)dsp->r.sr, (unsigned)dsp->r.st[0],
         (unsigned)dsp->r.st[1], (unsigned)dsp->r.st[2], (unsigned)dsp->r.st[3],
         (unsigned)dsp->r.ar[0], (unsigned)dsp->r.ar[1], (unsigned)dsp->r.ar[2],
         (unsigned)dsp->r.ar[3], (unsigned)dsp->exceptions,
         (unsigned)(dsp->r.ac[0].val >> 32), (unsigned)dsp->r.ac[0].val,
         (unsigned)(dsp->r.ac[1].val >> 32), (unsigned)dsp->r.ac[1].val,
         (unsigned)dsp->r.ax[0].val, (unsigned)dsp->r.ax[1].val,
         (unsigned)(dsp->r.prod.val >> 32), (unsigned)dsp->r.prod.val);
}

/* Both go on from somewhere new. */
static bool restart(void)
{
   s_skipped++;
   load_program();
   random_state();
   return true;
}

/* One run of both; false when they differ */
static bool compare(int cycles, unsigned seed, unsigned run)
{
   machine_t *by_step = &s_machines[0];
   machine_t *by_jit  = &s_machines[1];
   sdsp_t *dsp        = &by_step->core->dsp;
   const u16 start    = dsp->pc;
   const int limit    = cycles * 2 + 1200;
   const char *what   = "it does not come to the recompiler's registers";
   int i;

   s_now = by_jit;
   dsp_core_run_cycles(by_jit->core, cycles);

   s_now = by_step;
   for (i = 0; i < limit && !(dsp->control_reg & CR_HALT); i++)
   {
      const u16 inst     = sdsp_read_imem(dsp, dsp->pc);
      const u16 counter  = dsp->r.st[DSP_STACK_LOOP_COUNTER];
      const u8 depth     = dsp->reg_stack_ptrs[DSP_STACK_LOOP_COUNTER];
      const u8 exceptions = dsp->exceptions;

      /* the recompiler can stop between taking an exception and its first instruction */
      if (sdsp_check_exceptions(dsp) && same_registers(dsp, &by_jit->core->dsp) &&
            !(what = difference(by_step, by_jit)))
         return true;
      if (dsp->exceptions != exceptions)
      {
         i--;
         continue;
      }
      dspint_step(&by_step->core->interpreter);
      /* a loop can have the same registers more than once */
      if (same_registers(dsp, &by_jit->core->dsp) && !(what = difference(by_step, by_jit)))
         return true;

      /* A loop that ends in a jump or in another loop is not told apart in the same way by the
       * two, and no program has one. */
      if (((dsp_opcode(inst)->flags & DSP_OP_BRANCH) || in_loop_group(inst)) &&
            (dsp->reg_stack_ptrs[DSP_STACK_LOOP_COUNTER] == ((depth - 1) & DSP_STACK_MASK) ||
                  (dsp->reg_stack_ptrs[DSP_STACK_LOOP_COUNTER] == depth &&
                        dsp->r.st[DSP_STACK_LOOP_COUNTER] == (u16)(counter - 1))))
         return restart();
   }
   /* The block that writes over the code ends as it was. */
   if (memcmp(s_iram, by_jit->core->dsp.iram, DSP_IRAM_BYTE_SIZE))
      return restart();
   if (!what)
      what = "it stops elsewhere";

   printf("program %u, run %u of %d cycles from %04x: %s\n", seed, run, cycles, (unsigned)start,
         what);
   show(dsp, "interpreter");
   show(&by_jit->core->dsp, "recompiler ");
   {
      u16 pc = start;
      char line[DSP_DISASSEMBLER_LINE_SIZE];
      static u8 code[DSP_IRAM_BYTE_SIZE];
      const u16 *words = start & 0x8000 ? dsp->irom : dsp->iram;
      for (i = 0; i < DSP_IRAM_SIZE; i++)
      {
         code[i * 2]     = (u8)(words[i] >> 8);
         code[i * 2 + 1] = (u8)words[i];
      }
      for (i = 0; i < 12 && dsp_disassemble(line, code, DSP_IRAM_SIZE, &pc); i++)
         printf("   %s\n", line);
   }
   return false;
}

int main(int argc, char **argv)
{
   static const int cycles[] = {1, 1, 1, 30, 400, 3000};
   const unsigned programs   = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200;
   unsigned failures = 0;
   unsigned runs     = 0;
   unsigned seed, i;

   for (i = 0; i < 2; i++)
   {
      s_machines[i].core = dsp_core_new();
      s_now              = &s_machines[i];
      if (!s_machines[i].core || !dsp_core_initialize(s_machines[i].core, i == 1, NULL))
      {
         printf("out of memory\n");
         return 1;
      }
   }
   if (!dsp_core_is_jit_created(s_machines[1].core))
   {
      printf("there is no recompiler for this processor\n");
      return 1;
   }

   for (seed = 1; seed <= programs && failures < 10; seed++)
   {
      s_random = seed * 2654435761u + 1;
      load_program();
      random_state();
      for (i = 0; i < 300 && failures < 10; i++)
      {
         if (i % 30 == 29 || (s_machines[0].core->dsp.control_reg & CR_HALT))
         {
            /* the DMA has changed the code */
            load_program();
            random_state();
         }
         runs++;
         if (!compare(cycles[random32() % (sizeof(cycles) / sizeof(cycles[0]))], seed, i))
         {
            failures++;
            load_program();
            random_state();
         }
      }
   }

   for (i = 0; i < 2; i++)
      dsp_core_delete(s_machines[i].core);
   printf("%u programs, %u runs, %u of them not compared, %u failures, %u complaints\n", programs,
         runs, s_skipped, failures, s_complaints);
   return failures || s_complaints;
}
