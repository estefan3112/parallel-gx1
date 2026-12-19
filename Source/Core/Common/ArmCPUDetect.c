/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/CPUDetect.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#elif defined(_WIN32)
#include <windows.h>
#include <arm64intr.h>
#include "Common/WindowsRegistry.h"
#elif defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#elif defined(HAVE_ELF_AUX_INFO)
#include <sys/auxv.h>
#elif defined(__OpenBSD__)
#include <machine/armreg.h>
#include <machine/cpu.h>
#endif

#ifdef __OpenBSD__
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

#ifdef IPHONEOS
#include <sys/utsname.h>
#include <unistd.h>
#endif

#include <features/features_cpu.h>

#include "Common/FPURoundMode.h"
#include "Common/Hash.h"

CPUInfo cpu_info;

static bool s_detected;

#if defined(_WIN32)

#define CPU_SUBKEY_CORE0 "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0"

/* Read cached register values from the registry */
static bool cpu_read_privileged_reg(uint64_t *value, uint32_t reg)
{
   /* Not sure if the value name is padded or not */
   char name[16];
   snprintf(name, sizeof(name), "CP %x", (unsigned)reg);
   return common_registry_read_u64(value, CPU_SUBKEY_CORE0, name);
}

/* ID_AA64ISAR0_EL1 and ID_AA64MMFR1_EL1 */
#define CPU_REG_ID_AA64ISAR0_EL1 ARM64_SYSREG(3, 0, 0, 6, 0)
#define CPU_REG_ID_AA64MMFR1_EL1 ARM64_SYSREG(3, 0, 0, 7, 1)

#endif

#if defined(__linux__) || defined(HAVE_ELF_AUX_INFO)

static uint32_t cpu_read_hwcap(uint32_t type)
{
#if defined(__linux__)
   return (uint32_t)getauxval(type);
#else
   u_long hwcap = 0;
   elf_aux_info(type, &hwcap, sizeof(hwcap));
   return (uint32_t)hwcap;
#endif
}

#endif

int common_cpu_has_crc32(void)
{
   common_cpu_detect();
   return cpu_info.bCRC32;
}

int common_cpu_has_afp(void)
{
   common_cpu_detect();
   return cpu_info.bAFP;
}

static void cpu_detect(CPUInfo *cpu)
{
   memset(cpu, 0, sizeof(*cpu));
   cpu->vendor       = CPU_VENDOR_ARM;
   cpu->bFMA         = true;
   cpu->bFlushToZero = true;

   cpu->num_cores = (int)cpu_features_get_core_amount();
   if (cpu->num_cores < 1)
      cpu->num_cores = 1;

#ifdef __APPLE__
   /* M-series CPUs have all of these
    * Apparently the world has accepted that these can be assumed supported "for all time".
    * see https://github.com/golang/go/issues/42747 */
   cpu->bAES   = true;
   cpu->bSHA1  = true;
   cpu->bSHA2  = true;
   cpu->bCRC32 = true;

#ifdef IPHONEOS
   /* Check for CRC32 intrinsics support via the device's model. (Apple doesn't provide a better
    * way to do this.) A10 processors and above should support this.
    *
    * These include:
    *
    * iPhone9,1 and above
    * iPad7,1 and above
    * iPod9,1 and above
    * AppleTV6,2 and above */
   {
      struct utsname system_info;
      const char *model;
      const char *number;

      uname(&system_info);
      model  = system_info.machine;
      number = strpbrk(model, "0123456789");
      if (number)
      {
         const long model_number = strtol(number, NULL, 10);
         /* impossible value, in case a new type of device comes along */
         long minimum_model = 99;

         if (strstr(model, "iPhone"))
            minimum_model = 9;
         else if (strstr(model, "iPad"))
            minimum_model = 7;
         else if (strstr(model, "iPod"))
            minimum_model = 9;
         else if (strstr(model, "AppleTV"))
            minimum_model = 6;

         cpu->bCRC32 = model_number >= minimum_model;
      }
   }
#endif
#elif defined(_WIN32)
   /* NOTE All this info is from cpu core 0 only. */
   {
      uint64_t reg = 0;

      /* Attempt to be forward-compatible: perform inverted check against disabled feature
       * states. */
      if (cpu_read_privileged_reg(&reg, CPU_REG_ID_AA64ISAR0_EL1))
      {
         cpu->bAES   = ((reg >> 4) & 0xf) != 0;
         cpu->bSHA1  = ((reg >> 8) & 0xf) != 0;
         cpu->bSHA2  = ((reg >> 12) & 0xf) != 0;
         cpu->bCRC32 = ((reg >> 16) & 0xf) != 0;
      }
      /* Introduced in Armv8.7, where AFP must be supported if AdvSIMD and FP both are. */
      if (cpu_read_privileged_reg(&reg, CPU_REG_ID_AA64MMFR1_EL1))
         cpu->bAFP = ((reg >> 44) & 0xf) != 0;
   }
#elif defined(__linux__) || defined(HAVE_ELF_AUX_INFO)
   /* Linux, Android, FreeBSD and OpenBSD with elf_aux_info */
   {
      const uint32_t hwcap = cpu_read_hwcap(AT_HWCAP);

      cpu->bAES   = (hwcap & HWCAP_AES) != 0;
      cpu->bCRC32 = (hwcap & HWCAP_CRC32) != 0;
      cpu->bSHA1  = (hwcap & HWCAP_SHA1) != 0;
      cpu->bSHA2  = (hwcap & HWCAP_SHA2) != 0;
#if defined(AT_HWCAP2) && defined(HWCAP2_AFP)
      cpu->bAFP = (cpu_read_hwcap(AT_HWCAP2) & HWCAP2_AFP) != 0;
#endif
   }
#elif defined(__OpenBSD__)
   {
      int mib[2];
      size_t len;
      uint64_t isar0;

      mib[0] = CTL_MACHDEP;
      mib[1] = CPU_ID_AA64ISAR0;
      len    = sizeof(isar0);
      if (sysctl(mib, 2, &isar0, &len, NULL, 0) != -1)
      {
         if (ID_AA64ISAR0_AES(isar0) >= ID_AA64ISAR0_AES_BASE)
            cpu->bAES = true;
         if (ID_AA64ISAR0_SHA1(isar0) >= ID_AA64ISAR0_SHA1_BASE)
            cpu->bSHA1 = true;
         if (ID_AA64ISAR0_SHA2(isar0) >= ID_AA64ISAR0_SHA2_BASE)
            cpu->bSHA2 = true;
         if (ID_AA64ISAR0_CRC32(isar0) >= ID_AA64ISAR0_CRC32_BASE)
            cpu->bCRC32 = true;
      }
   }
#endif
}

void common_cpu_detect(void)
{
   if (s_detected)
      return;
   cpu_detect(&cpu_info);
   s_detected = true;
}
