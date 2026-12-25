/* SPDX-License-Identifier: GPL-2.0-or-later */
/* As much of libounce as MemoryUtilSwitch.c asks for, for the machine the
 * test runs on (switch2jit_test.c has the functions) */
#ifndef SWITCH2JIT_SWITCH_H
#define SWITCH2JIT_SWITCH_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t Result;
typedef uint64_t u64;
typedef enum { JitType_SetProcessMemoryPermission, JitType_CodeMemory } JitType;
typedef struct
{
   JitType type;
   size_t size;
   void *src_addr, *rx_addr, *rw_addr;
} Jit;
enum { InfoType_TotalMemorySize = 6, CUR_PROCESS_HANDLE = 1 };

#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc)    ((rc) != 0)
#define jitGetRxAddr(j) ((j)->rx_addr)
#define jitGetRwAddr(j) ((j)->rw_addr)

Result jitCreate(Jit *jit, size_t size);
Result jitClose(Jit *jit);
Result svcGetInfo(u64 *out, int type, int handle, u64 sub);
void armDCacheFlush(void *at, size_t size);
void armICacheInvalidate(void *at, size_t size);

#endif
