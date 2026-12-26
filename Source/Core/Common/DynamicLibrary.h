/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_DYNAMICLIBRARY_H
#define COMMON_DYNAMICLIBRARY_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A platform-independent handle on a loaded dynamic library. A zeroed one has none open; one
 * that is open stays so until common_dynamic_library_close. */
typedef struct common_dynamic_library
{
   /* Platform-dependent data type representing a dynamic library handle; NULL when none */
   void *handle;
} common_dynamic_library_t;

/* The specified library name in platform-specific format, into out. Major/minor versions will
 * not be included if set to -1. If libname already contains the "lib" prefix, it will not be
 * added again.
 * Windows: LIBNAME-MAJOR-MINOR.dll
 * Linux: libLIBNAME.so.MAJOR.MINOR
 * Mac: libLIBNAME.MAJOR.MINOR.dylib */
void common_dynamic_library_versioned_filename(char *out, size_t size, const char *libname,
      int major, int minor);

/* Loads the specified library file name into lib, over whatever handle it held. Returns true if
 * the library was loaded and can be used. */
bool common_dynamic_library_open(common_dynamic_library_t *lib, const char *filename);

/* Unloads the library, any function pointers from this library are no longer valid. */
void common_dynamic_library_close(common_dynamic_library_t *lib);

/* The address of the specified symbol (function or variable) as an untyped pointer; NULL if the
 * specified symbol does not exist in this library. */
void *common_dynamic_library_symbol(const common_dynamic_library_t *lib, const char *name);

RETRO_END_DECLS

#endif
