/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Detect the CPU, so we'll know which optimizations to use */
#ifndef COMMON_CPU_DETECT_H
#define COMMON_CPU_DETECT_H

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

enum cpu_vendor
{
   CPU_VENDOR_OTHER = 0,
   CPU_VENDOR_INTEL,
   CPU_VENDOR_AMD,
   CPU_VENDOR_ARM
};

typedef struct CPUInfo
{
   int vendor; /* an enum cpu_vendor */
   int num_cores;

   bool HTT;
   bool bSSE3;
   bool bSSSE3;
   bool bSSE4_1;
   bool bSSE4_2;
   bool bLZCNT;
   bool bAVX;
   bool bBMI1;
   bool bBMI2;
   /* PDEP and PEXT are ridiculously slow on AMD Zen1, Zen1+ and Zen2 (Family 17h) */
   bool bBMI2FastParallelBitOps;
   bool bFMA;
   bool bFMA4;
   bool bAES;
   bool bMOVBE;
   /* This flag indicates that the hardware supports some mode
    * in which denormal inputs _and_ outputs are automatically set to (signed) zero. */
   bool bFlushToZero;
   bool bAtom;
   bool bCRC32;
   bool bSHA1;
   bool bSHA2;

   /* ARMv8 specific */
   bool bAFP; /* Alternate floating-point behavior */
} CPUInfo;

/* What common_cpu_detect() found; zeroes before it */
extern CPUInfo cpu_info;

/* Fills cpu_info, the first time it is called: the core's init calls it, as does anything that
 * may read cpu_info before that. */
void common_cpu_detect(void);

#ifdef __cplusplus
}
#endif

#endif
