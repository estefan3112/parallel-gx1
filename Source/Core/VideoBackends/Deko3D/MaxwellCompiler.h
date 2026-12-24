/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SPIR-V to a deko3d shader module (DKSH), on the console: the vertex and
 * fragment stages VideoCommon's generators make through rslc, turned into
 * Maxwell code (MaxwellEncode.h) with its shader program header.
 *
 * What a stage binds, by descriptor set, as the shaders built for Vulkan
 * number them:
 *    set 0  uniform blocks, deko3d's uniform buffer = binding
 *    set 1  samplers and texel buffers, deko3d's texture = binding
 *    set 2  storage buffers, deko3d's storage buffer = binding
 *
 * Positions are taken as Vulkan's (y down, depth 0 to 1): on a device with
 * its origin at the lower left a picture is stored top row first. */

#ifndef VIDEOBACKENDS_DEKO3D_MAXWELLCOMPILER_H
#define VIDEOBACKENDS_DEKO3D_MAXWELLCOMPILER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Why a compile stopped; err holds the words */
enum mxw_status
{
   MXW_OK = 0,
   MXW_NO_ROOM,  /* the work block is too small: again with a larger one */
   MXW_REFUSED   /* the stage uses what is not supported, or is malformed */
};

struct mxw_module
{
   uint8_t *data;       /* the DKSH, in the work block */
   size_t   size;
   uint32_t num_ins;    /* instructions, without the padding */
   uint32_t num_gprs;
};

/* A work block that is enough for most stages */
#define MXW_WORK_SIZE (4u * 1024u * 1024u)

/* Compiles words (n of them) in work, len bytes of the caller's aligned to
 * 16, and puts the module at its start. */
enum mxw_status mxw_compile(const uint32_t *words, size_t n, void *work, size_t len,
      struct mxw_module *out, char *err, size_t err_cap);

RETRO_END_DECLS

#endif
