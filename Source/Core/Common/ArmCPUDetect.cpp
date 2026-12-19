// Copyright 2013 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/CPUDetect.h"
#include "Common/FPURoundMode.h"
#include "Common/Hash.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __APPLE__
#include <sys/sysctl.h>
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
// clang-format off
#include <sys/types.h>
#include <sys/sysctl.h>
// clang-format on
#endif

#ifdef IPHONEOS
#include <sys/utsname.h>
#include <unistd.h>
#endif

#include <features/features_cpu.h>

#include "Common/CommonTypes.h"

#if defined(_WIN32)

static constexpr char SUBKEY_CORE0[] = R"(HARDWARE\DESCRIPTION\System\CentralProcessor\0)";

// Read cached register values from the registry
static bool ReadPrivilegedCPReg(u64* value, u32 reg)
{
  // Not sure if the value name is padded or not
  char name[16];
  snprintf(name, sizeof(name), "CP %x", reg);
  return common_registry_read_u64(value, SUBKEY_CORE0, name);
}

static bool Read_ID_AA64ISAR0_EL1(u64* value)
{
  return ReadPrivilegedCPReg(value, ARM64_SYSREG(0b11, 0, 0, 0b0110, 0));
}

static bool Read_ID_AA64MMFR1_EL1(u64* value)
{
  return ReadPrivilegedCPReg(value, ARM64_SYSREG(0b11, 0, 0, 0b0111, 1));
}

#endif

#if defined(__linux__) || defined(HAVE_ELF_AUX_INFO)

static u32 ReadHwCap(u32 type)
{
#if defined(__linux__)
  return getauxval(type);
#elif defined(HAVE_ELF_AUX_INFO)
  u_long hwcap = 0;
  elf_aux_info(type, &hwcap, sizeof(hwcap));
  return hwcap;
#endif
}

#endif

CPUInfo cpu_info;

static bool s_detected;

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

static void Detect(CPUInfo* cpu)
{
  memset(cpu, 0, sizeof(*cpu));
  cpu->vendor = CPU_VENDOR_ARM;
  cpu->bFMA = true;
  cpu->bFlushToZero = true;

  cpu->num_cores = (int)cpu_features_get_core_amount();
  if (cpu->num_cores < 1)
    cpu->num_cores = 1;

#ifdef __APPLE__
  // M-series CPUs have all of these
  // Apparently the world has accepted that these can be assumed supported "for all time".
  // see https://github.com/golang/go/issues/42747
  cpu->bAES = true;
  cpu->bSHA1 = true;
  cpu->bSHA2 = true;
  cpu->bCRC32 = true;

#ifdef IPHONEOS
  //
  // Check for CRC32 intrinsics support via the device's model. (Apple doesn't provide a better way
  // to do this.) A10 processors and above should support this.
  //
  // These include:
  //
  // iPhone9,1 and above
  // iPad7,1 and above
  // iPod9,1 and above
  // AppleTV6,2 and above
  //

  utsname system_info;
  uname(&system_info);

  const char* model = system_info.machine;
  const char* number = strpbrk(model, "0123456789");
  if (number)
  {
    const long model_number = strtol(number, nullptr, 10);
    long minimum_model = 99;  // impossible value, in case a new type of device comes along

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
#endif
#elif defined(_WIN32)
  // NOTE All this info is from cpu core 0 only.

  u64 reg = 0;
  // Attempt to be forward-compatible: perform inverted check against disabled feature states.
  if (Read_ID_AA64ISAR0_EL1(&reg))
  {
    cpu->bAES = ((reg >> 4) & 0xf) != 0;
    cpu->bSHA1 = ((reg >> 8) & 0xf) != 0;
    cpu->bSHA2 = ((reg >> 12) & 0xf) != 0;
    cpu->bCRC32 = ((reg >> 16) & 0xf) != 0;
  }
  if (Read_ID_AA64MMFR1_EL1(&reg))
  {
    // Introduced in Armv8.7, where AFP must be supported if AdvSIMD and FP both are.
    cpu->bAFP = ((reg >> 44) & 0xf) != 0;
  }
#elif defined(__linux__) || defined(HAVE_ELF_AUX_INFO)
  // Linux, Android, FreeBSD and OpenBSD with elf_aux_info

  const u32 hwcap = ReadHwCap(AT_HWCAP);
  cpu->bAES = hwcap & HWCAP_AES;
  cpu->bCRC32 = hwcap & HWCAP_CRC32;
  cpu->bSHA1 = hwcap & HWCAP_SHA1;
  cpu->bSHA2 = hwcap & HWCAP_SHA2;

#if defined(AT_HWCAP2) && defined(HWCAP2_AFP)
  const u32 hwcap2 = ReadHwCap(AT_HWCAP2);
  cpu->bAFP = hwcap2 & HWCAP2_AFP;
#endif

#elif defined(__OpenBSD__)
  // OpenBSD
  int mib[2];
  size_t len;
  uint64_t isar0;

  mib[0] = CTL_MACHDEP;
  mib[1] = CPU_ID_AA64ISAR0;
  len = sizeof(isar0);
  if (sysctl(mib, 2, &isar0, &len, nullptr, 0) != -1)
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
#endif
}

void common_cpu_detect(void)
{
  if (s_detected)
    return;
  Detect(&cpu_info);
  s_detected = true;
}
