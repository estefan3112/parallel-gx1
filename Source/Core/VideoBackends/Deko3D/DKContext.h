/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's queue and memory: the command lists being
 * recorded and the ones in flight, the memory blocks images, code and
 * staging textures are cut from, the rings vertices, indices, uniforms
 * and texels are streamed through, and the descriptor sets. All of it is
 * the video thread's own, on the frontend's device. */

#ifndef VIDEOBACKENDS_DEKO3D_DKCONTEXT_H
#define VIDEOBACKENDS_DEKO3D_DKCONTEXT_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoBackends/Deko3D/DKLibrary.h"

RETRO_BEGIN_DECLS

/* Memory, by who reads and writes it */
enum deko_pool_kind
{
   DEKO_POOL_IMAGE = 0,  /* the GPU's */
   DEKO_POOL_CODE,       /* shader code */
   DEKO_POOL_WRITE,      /* written by the CPU, uncached */
   DEKO_POOL_READ,       /* read by the CPU, through its cache */
   DEKO_POOL_COUNT
};

struct deko_alloc
{
   DkMemBlock block;     /* NULL for none */
   uint32_t   offset;
   uint32_t   size;
   uint32_t   pool;      /* enum deko_pool_kind */
};

/* Rings the CPU writes and the GPU reads once */
enum deko_ring_kind
{
   DEKO_RING_VERTEX = 0,
   DEKO_RING_INDEX,
   DEKO_RING_UNIFORM,
   DEKO_RING_TEXEL,
   DEKO_RING_UPLOAD,
   DEKO_RING_COUNT
};

/* Where a ring is written next. head and tail count bytes ever written
 * and read, padding included; offsets are theirs within the size. */
struct deko_ring
{
   struct deko_alloc mem;
   uint8_t          *cpu;
   DkGpuAddr         gpu;
   uint32_t          size;
   uint32_t          offset;  /* of the reserved room */
   uint64_t          start;   /* the reserved room, as head counts */
   uint64_t          last;    /* where the last commit began */
   uint64_t          head;
   uint64_t          tail;
};

/* The Switch 2's drako3d: its GPU runs other code (Tools/deko3d defines it by
 * hand to have the pieces for it) */
#if defined(__SWITCH2__) && !defined(DEKO_SWITCH2)
#define DEKO_SWITCH2
#endif

/* The scratch memory a warp has, in bytes: deko3d's default on the Switch, as
 * none of what MaxwellCompiler makes needs any, and more for what uam2 makes.
 * In steps of 2 KB, as drako3d rounds what is between down. */
#ifdef DEKO_SWITCH2
#define DEKO_WARP_SCRATCH (32u * 1024)
#else
#define DEKO_WARP_SCRATCH (2u * 1024)
#endif

/* How far a barrier goes: each covers the ones before it */
enum deko_barrier
{
   DEKO_BARRIER_FRAGMENTS = 0, /* drawn pixels before what samples them */
   DEKO_BARRIER_IDLE,          /* all drawing before a copy */
   DEKO_BARRIER_FULL,          /* copies before drawing */
   DEKO_BARRIER_COUNT
};

/* Descriptors the sets hold: a handle's sampler has 12 bits */
#define DEKO_IMAGE_DESCRIPTORS   16384u
#define DEKO_SAMPLER_DESCRIPTORS 4096u

struct deko_context
{
   DkDevice         device;
   DkQueue          queue;
   DkCmdBuf         cmd;        /* the command list being recorded */
   uint64_t         current;    /* its number, from 1 */
   uint64_t         completed;  /* the last one the GPU is done with */
   struct deko_ring rings[DEKO_RING_COUNT];
   /* counts of the barriers recorded, by how far they go */
   uint32_t         barriers[DEKO_BARRIER_COUNT];
   uint32_t         list_barriers; /* full ones, in the list being recorded */
   bool             copied;        /* since the last full one */
   DkGpuAddr        image_set;
   DkGpuAddr        sampler_set;
};

extern struct deko_context deko;

bool deko_context_create(DkDevice device);
void deko_context_destroy(void);

/* Runs what is recorded, waiting for it when wait. Constants bound go up
 * again after it. */
void deko_submit(bool wait);
/* The fence of the last list run, signalled as it ends */
const DkFence *deko_last_fence(void);
/* Waits for a list, running it first if it is the one being recorded */
void deko_wait(uint64_t list);
/* Whether the GPU is done with a list, without waiting */
bool deko_done(uint64_t list);

void deko_barrier(enum deko_barrier kind);
/* Whether the list has as many full barriers as deko3d's control memory for
 * one takes: past its first kilobyte that is lost for good. To be run where
 * room in a ring is made. */
bool deko_list_full(void);

/* A list run ahead of the one being recorded: texture uploads that no
 * draw of this one precedes. idle: the GPU may still read what is
 * overwritten. */
DkCmdBuf deko_upload_cmd(bool idle);

bool deko_alloc(struct deko_alloc *mem, enum deko_pool_kind pool, uint32_t size,
      uint32_t align);
/* Given back once the list being recorded is done, and the frontend too
 * with the sync indices in held */
void deko_free(struct deko_alloc *mem, uint32_t held);
/* The frontend is done with what was handed to it under a sync index */
void deko_held_release(uint32_t index);
uint8_t *deko_alloc_cpu(const struct deko_alloc *mem);
DkGpuAddr deko_alloc_gpu(const struct deko_alloc *mem);

/* Room for size bytes at an offset divisible by align (any number): false
 * where even a finished GPU leaves none, and the list has to run */
bool deko_ring_reserve(struct deko_ring *ring, uint32_t size, uint32_t align);
/* deko_ring_reserve, running the list for room if need be */
bool deko_ring_room(struct deko_ring *ring, uint32_t size, uint32_t align);
void deko_ring_commit(struct deko_ring *ring, uint32_t size);

/* A slot in the image descriptor set, written from view: 0 the first time,
 * for a texture that stands in for others, and when the set is full */
uint32_t deko_image_id(const DkImageView *view);
void deko_image_id_free(uint32_t id);
/* The sampler descriptor for a state, made on first use */
uint32_t deko_sampler_id(uint32_t tm0, uint32_t tm1);

RETRO_END_DECLS

#endif
