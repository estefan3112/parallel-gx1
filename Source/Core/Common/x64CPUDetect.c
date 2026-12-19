/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/CPUDetect.h"

#include <stdint.h>
#include <string.h>

#ifdef _MSC_VER
#include <windows.h>
#include <immintrin.h>
#include <intrin.h>
#include <processthreadsapi.h>
#endif

#include <features/features_cpu.h>

#include "Common/Hash.h"
#ifdef _MSC_VER
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#else
#ifdef __FreeBSD__
#include <unistd.h>

#include <machine/cpufunc.h>
#include <sys/types.h>
#endif
#endif

typedef struct cpuid_regs
{
   uint32_t eax;
   uint32_t ebx;
   uint32_t ecx;
   uint32_t edx;
} cpuid_regs_t;

CPUInfo cpu_info;

static bool s_detected;
/* VPCLMULQDQ on ZMM, with the OS saving the AVX-512 state */
static bool s_crc_fold;

#ifndef _MSC_VER

#define XCR_XFEATURE_ENABLED_MASK 0

static void cpuid(cpuid_regs_t *regs, uint32_t function_id, uint32_t subfunction_id)
{
#ifdef __FreeBSD__
   /* Despite the name, this is just do_cpuid() with ECX as second input. */
   cpuid_count((u_int)function_id, (u_int)subfunction_id, (u_int*)regs);
#else
   __asm__("cpuid"
           : "=a"(regs->eax), "=b"(regs->ebx), "=c"(regs->ecx), "=d"(regs->edx)
           : "a"(function_id), "c"(subfunction_id));
#endif
}

static uint64_t xgetbv(uint32_t index)
{
   uint32_t eax, edx;
   __asm__ __volatile__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(index));
   return ((uint64_t)edx << 32) | eax;
}

#else

#define XCR_XFEATURE_ENABLED_MASK _XCR_XFEATURE_ENABLED_MASK

static void cpuid(cpuid_regs_t *regs, uint32_t function_id, uint32_t subfunction_id)
{
   int info[4];

   __cpuidex(info, (int)function_id, (int)subfunction_id);
   regs->eax = (uint32_t)info[0];
   regs->ebx = (uint32_t)info[1];
   regs->ecx = (uint32_t)info[2];
   regs->edx = (uint32_t)info[3];
}

static uint64_t xgetbv(uint32_t index)
{
   return _xgetbv(index);
}

static void cpu_warn_if_running_under_emulation(void)
{
   /* Starting with win11, arm64 windows can run x64 processes under emulation.
    * This detects such a scenario and informs the user they probably want to run a native
    * build. */
   PROCESS_MACHINE_INFORMATION info;

   memset(&info, 0, sizeof(info));
   /* Possibly we are running on version of windows which doesn't support
    * ProcessMachineTypeInfo. */
   if (!GetProcessInformation(GetCurrentProcess(), ProcessMachineTypeInfo, &info, sizeof(info)))
      return;
   /* KernelEnabled will be set if process arch matches the kernel arch - how we want people to
    * run dolphin. */
   if (info.MachineAttributes & KernelEnabled)
      return;

   /* The process is not native; could use IsWow64Process2 to get native machine type, but for
    * now we can assume it is arm64. */
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                    "This build of Dolphin is not natively compiled for your CPU.\n"
                    "Please run the ARM64 build of Dolphin for a better experience.");
}

#endif

int common_cpu_has_crc32(void)
{
   common_cpu_detect();
   return cpu_info.bCRC32;
}

int common_cpu_has_crc_fold(void)
{
   common_cpu_detect();
   return s_crc_fold;
}

static void cpu_detect(CPUInfo *cpu)
{
   cpuid_regs_t info;
   uint32_t func_id_max;
   uint32_t ext_func_id_max;
   bool is_amd_family_17 = false;
   bool has_sse          = false;
   bool zmm_saved        = false;

   memset(cpu, 0, sizeof(*cpu));
   s_crc_fold = false;

   /* This should be much more reliable and easier than trying to get the number of cores out of
    * the CPUID data ourselves. */
   cpu->num_cores = (int)cpu_features_get_core_amount();
   if (cpu->num_cores < 1)
      cpu->num_cores = 1;

   /* Assume CPU supports the CPUID instruction. Those that don't can barely
    * boot modern OS anyway. */

   /* Detect CPU's CPUID capabilities and grab vendor string. */
   cpuid(&info, 0, 0);
   func_id_max = info.eax;

   /* "Genu" "ineI" "ntel" and "Auth" "enti" "cAMD", in ebx, edx and ecx */
   if (info.ebx == 0x756e6547 && info.edx == 0x49656e69 && info.ecx == 0x6c65746e)
      cpu->vendor = CPU_VENDOR_INTEL;
   else if (info.ebx == 0x68747541 && info.edx == 0x69746e65 && info.ecx == 0x444d4163)
      cpu->vendor = CPU_VENDOR_AMD;
   else
      cpu->vendor = CPU_VENDOR_OTHER;

   /* Detect family and other misc stuff. */
   if (func_id_max >= 1)
   {
      uint32_t version;
      uint32_t family;
      uint32_t model;

      cpuid(&info, 1, 0);
      version = info.eax;
      family  = ((version >> 8) & 0xf) + ((version >> 20) & 0xff);
      model   = ((version >> 4) & 0xf) + ((version >> 12) & 0xf0);

      /* Detect people unfortunate enough to be running Dolphin on an Atom */
      if (cpu->vendor == CPU_VENDOR_INTEL && family == 6)
      {
         switch (model)
         {
            case 0x1C:
            case 0x26:
            case 0x27:
            case 0x35:
            case 0x36:
            case 0x37:
            case 0x4A:
            case 0x4D:
            case 0x5A:
            case 0x5D:
               cpu->bAtom = true;
               break;
            default:
               break;
         }
      }

      /* Detect AMD Zen1, Zen1+ and Zen2 */
      if (cpu->vendor == CPU_VENDOR_AMD && family == 0x17)
         is_amd_family_17 = true;

      /* AMD CPUs before Zen faked this flag and didn't actually
       * implement simultaneous multithreading (SMT; Intel calls it HTT)
       * but rather some weird middle-ground between 1-2 cores */
      cpu->HTT = ((info.edx >> 28) & 1)
         && (cpu->vendor == CPU_VENDOR_INTEL
             || (cpu->vendor == CPU_VENDOR_AMD && family >= 0x17));

      has_sse      = (info.edx >> 25) & 1;
      cpu->bSSE3   = info.ecx & 1;
      cpu->bSSSE3  = (info.ecx >> 9) & 1;
      cpu->bSSE4_1 = (info.ecx >> 19) & 1;
      cpu->bSSE4_2 = (info.ecx >> 20) & 1;
      cpu->bMOVBE  = (info.ecx >> 22) & 1;
      cpu->bAES    = (info.ecx >> 25) & 1;

      /* AVX support requires 3 separate checks:
       *  - Is the AVX bit set in CPUID?
       *  - Is the XSAVE bit set in CPUID?
       *  - XGETBV result has the XCR bit set. */
      if (((info.ecx >> 28) & 1) && ((info.ecx >> 27) & 1))
      {
         /* Check that XSAVE can be used for SSE and AVX */
         const uint64_t xcr0 = xgetbv(XCR_XFEATURE_ENABLED_MASK);
         /* SSE, AVX, opmask and both halves of the ZMM registers */
         zmm_saved = (xcr0 & 0xe6) == 0xe6;
         if ((xcr0 & 6) == 6)
         {
            cpu->bAVX = true;
            cpu->bFMA = (info.ecx >> 12) & 1;
         }
      }

      if (func_id_max >= 7)
      {
         cpuid(&info, 7, 0);
         cpu->bBMI1 = (info.ebx >> 3) & 1;
         cpu->bBMI2 = (info.ebx >> 8) & 1;
         cpu->bSHA1 = (info.ebx >> 29) & 1;
         cpu->bSHA2 = cpu->bSHA1;
         /* AVX512F, BW and VL, and VPCLMULQDQ */
         s_crc_fold = zmm_saved && ((info.ebx >> 16) & 1) && ((info.ebx >> 30) & 1)
            && ((info.ebx >> 31) & 1) && ((info.ecx >> 10) & 1);
      }
   }

   cpuid(&info, 0x80000000, 0);
   ext_func_id_max = info.eax;
   if (ext_func_id_max >= 0x80000001)
   {
      /* Check for more features. */
      cpuid(&info, 0x80000001, 0);
      cpu->bLZCNT = (info.ecx >> 5) & 1;
      cpu->bFMA4  = (info.ecx >> 16) & 1;
   }

   /* Computed flags */
   cpu->bFlushToZero            = has_sse;
   cpu->bBMI2FastParallelBitOps = cpu->bBMI2 && !is_amd_family_17;
   cpu->bCRC32                  = cpu->bSSE4_2;
}

void common_cpu_detect(void)
{
   if (s_detected)
      return;

#ifdef _MSC_VER
   cpu_warn_if_running_under_emulation();
#endif
   cpu_detect(&cpu_info);
   s_detected = true;
}
