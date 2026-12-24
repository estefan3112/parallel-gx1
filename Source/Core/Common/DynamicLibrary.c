/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/DynamicLibrary.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#elif defined(__SWITCH__)
/* everything is linked in */
#define RTLD_NOW 0
#define dlopen(name, flags) ((void)(name), (void*)NULL)
#define dlclose(handle) ((void)(handle))
#define dlsym(handle, name) ((void)(handle), (void)(name), (void*)NULL)
#else
#include <dlfcn.h>
#endif
#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

void common_dynamic_library_versioned_filename(char *out, size_t size, const char *libname,
      int major, int minor)
{
#if defined(_WIN32)
   if (major >= 0 && minor >= 0)
      snprintf(out, size, "%s-%d-%d.dll", libname, major, minor);
   else if (major >= 0)
      snprintf(out, size, "%s-%d.dll", libname, major);
   else
      snprintf(out, size, "%s.dll", libname);
#elif defined(__APPLE__)
   const char *prefix = strncmp(libname, "lib", 3) ? "lib" : "";
   if (major >= 0 && minor >= 0)
      snprintf(out, size, "%s%s.%d.%d.dylib", prefix, libname, major, minor);
   else if (major >= 0)
      snprintf(out, size, "%s%s.%d.dylib", prefix, libname, major);
   else
      snprintf(out, size, "%s%s.dylib", prefix, libname);
#else
   const char *prefix = strncmp(libname, "lib", 3) ? "lib" : "";
   if (major >= 0 && minor >= 0)
      snprintf(out, size, "%s%s.so.%d.%d", prefix, libname, major, minor);
   else if (major >= 0)
      snprintf(out, size, "%s%s.so.%d", prefix, libname, major);
   else
      snprintf(out, size, "%s%s.so", prefix, libname);
#endif
}

bool common_dynamic_library_open(common_dynamic_library_t *lib, const char *filename)
{
#ifdef _WIN32
   lib->handle = (void*)LoadLibraryA(filename);
#else
   lib->handle = dlopen(filename, RTLD_NOW);
#endif
   return lib->handle != NULL;
}

void common_dynamic_library_close(common_dynamic_library_t *lib)
{
   if (!lib->handle)
      return;

#ifdef _WIN32
   FreeLibrary((HMODULE)lib->handle);
#else
   dlclose(lib->handle);
#endif
   lib->handle = NULL;
}

void *common_dynamic_library_symbol(const common_dynamic_library_t *lib, const char *name)
{
   void *address;
#ifdef _WIN32
   /* a function pointer, given back as the untyped pointer it is on every target here */
   FARPROC proc = GetProcAddress((HMODULE)lib->handle, name);
   memcpy(&address, &proc, sizeof(address));
#else
   address = dlsym(lib->handle, name);
#endif
   return address;
}
