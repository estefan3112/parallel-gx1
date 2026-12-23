/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MEMORYUTIL_H
#define COMMON_MEMORYUTIL_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#ifdef IPHONEOS
#include <libretro.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* This is purposely not a full wrapper for virtualalloc/mmap, but it provides exactly the
 * primitive operations that Dolphin needs. */

void *common_allocate_executable_memory(size_t size);

#ifdef IPHONEOS
/* Where executable memory is asked of the frontend */
void common_memory_set_environment(retro_environment_t cb);
#endif

#if defined(IPHONEOS) || (defined(__APPLE__) && defined(__aarch64__) && !TARGET_OS_IPHONE)
ptrdiff_t common_allocate_writable_region_and_get_diff(void *rx_ptr, size_t size);
void common_free_writable_region(void *rx_ptr, size_t size, ptrdiff_t diff);
void common_free_executable_memory(void *ptr, size_t size);
#endif

/* Certain platforms (Mac OS on ARM) enforce that a single thread can only have write or
 * execute permissions to pages at any given point of time; on iOS a JIT region without a
 * dual mapping is switched as a whole. These two toggle between them for the JIT region
 * holding ptr (ptr only matters on iOS).
 *
 * The default state of these allocations in Dolphin is for them to be executable, but not
 * writeable. So, functions that are updating these pages should wrap their writes like below:
 *
 *   common_jit_page_write_enable_execute_disable(ptr);
 *   PrepareInstructionStreamForJIT();
 *   common_jit_page_write_disable_execute_enable(ptr);
 *
 * These can be nested, in which case execution will only be enabled after the call to
 * common_jit_page_write_disable_execute_enable from the top most nesting level. */
void common_jit_page_write_enable_execute_disable(void *ptr);
void common_jit_page_write_disable_execute_enable(void *ptr);

void *common_allocate_memory_pages(size_t size);
bool common_free_memory_pages(void *ptr, size_t size);
void *common_allocate_aligned_memory(size_t size, size_t alignment);
void common_free_aligned_memory(void *ptr);
bool common_write_protect_memory(void *ptr, size_t size, bool allow_execute);
bool common_unwrite_protect_memory(void *ptr, size_t size, bool allow_execute);
size_t common_mem_physical(void);

#ifdef __cplusplus
}

namespace Common
{
/* Writes to the JIT region holding region allowed, and execution not, for as long as it lives */
struct ScopedJITPageWriteAndNoExecute
{
  explicit ScopedJITPageWriteAndNoExecute(uint8_t* region) : ptr(region)
  {
    common_jit_page_write_enable_execute_disable(ptr);
  }
  ~ScopedJITPageWriteAndNoExecute() { common_jit_page_write_disable_execute_enable(ptr); }
  ScopedJITPageWriteAndNoExecute(const ScopedJITPageWriteAndNoExecute&) = delete;
  ScopedJITPageWriteAndNoExecute& operator=(const ScopedJITPageWriteAndNoExecute&) = delete;

  void* ptr;
};
}  // namespace Common
#endif

#endif
