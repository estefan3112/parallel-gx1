/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_NAND_PATHS_H
#define COMMON_NAND_PATHS_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Large enough for every NAND path built below, terminator included */
#define COMMON_NAND_PATH_SIZE 64

#define COMMON_MII_DATABASE_PATH "/shared2/menu/FaceLib/RFL_DB.dat"

/* Paths relative to the NAND root, written to out and cut short to fit in out_size */

/* /import/%08x/%08x, for ES */
void common_nand_import_title_path(uint64_t title_id, char *out, size_t out_size);
void common_nand_ticket_file_name(uint64_t title_id, char *out, size_t out_size);
void common_nand_v1_ticket_file_name(uint64_t title_id, char *out, size_t out_size);
void common_nand_title_path(uint64_t title_id, char *out, size_t out_size);
void common_nand_title_data_path(uint64_t title_id, char *out, size_t out_size);
/* file_name inside the title's data directory */
void common_nand_title_data_file_path(uint64_t title_id, const char *file_name, char *out,
                                      size_t out_size);
void common_nand_title_content_path(uint64_t title_id, char *out, size_t out_size);
/* file_name inside the title's content directory */
void common_nand_title_content_file_path(uint64_t title_id, const char *file_name, char *out,
                                         size_t out_size);
void common_nand_tmd_file_name(uint64_t title_id, char *out, size_t out_size);

/* The size bytes at name with the characters that are invalid or have special meanings in the
 * host file system escaped, written to out and always terminated; false when it had to be cut
 * short to fit in out_size bytes. */
bool common_nand_escape_file_name(const char *name, size_t size, char *out, size_t out_size);
/* The path with each of its '/'-separated parts escaped so; false, leaving out unspecified, when
 * it does not fit in out_size bytes with its terminator. */
bool common_nand_escape_path(const char *path, char *out, size_t out_size);
/* Reverses the escaping on the length bytes at name, in place; returns the new length and
 * terminates the result. */
size_t common_nand_unescape_file_name(char *name, size_t length);

#ifdef __cplusplus
}
#endif

#endif
