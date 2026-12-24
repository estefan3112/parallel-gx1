/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The frontend's temporal upscaler (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE):
 * the render size it asks for, the jitter each frame is drawn under, the
 * motion vectors a frame's draws get, and the frame's inputs handed over
 * beside its picture.
 *
 * The GameCube transforms vertices on the GPU, through XF's position
 * matrices and projection, which every draw's vertex constants carry. A
 * motion vector is the difference between where a vertex lands through
 * the matrices it is drawn with and through the ones the same draw had the
 * frame before. Each draw is matched with the draw of the frame before
 * sent with the same signature (its vertex format, primitive, vertex
 * count, textures and matrix slot), counting draws of a signature alike
 * from the start of the frame; the vertex shader takes the matched draw's
 * matrices beside its own. A draw without a match stands still.
 *
 * Threads: the interface, the request and the hand-over are the
 * frontend's thread's (retro_run); the draws, the jitter and a picture's
 * inputs are the GPU thread's. What crosses goes through atomics, and a
 * picture's inputs through the output queue's slot it is published in. */

#ifndef VIDEOCOMMON_UPSCALER_H
#define VIDEOCOMMON_UPSCALER_H

#include <stdint.h>

#include <boolean.h>
#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the frontend's thread */

/* The interface the frontend answered with, or NULL when the context went
 * or it has none: nothing below does anything then */
void upscaler_set_interface(const struct retro_hw_render_upscaler_interface *iface);

/* Once a frame, before it is run: the frontend's request, where the
 * renderer in use draws for the upscaler (wanted) and a picture of
 * base_width x base_height has a scale it takes. True when the render
 * size it asks for changed, which the EFB scale then follows
 * (upscaler_efb_scale). */
bool upscaler_poll(bool wanted, unsigned base_width, unsigned base_height);
/* Whether a request stands: frames are drawn for the upscaler */
bool upscaler_requested(void);
/* The EFB scale closest to the request's render size for a picture of
 * base_width x base_height at scale 1, within its range;
 * 0 without a request */
int upscaler_efb_scale(unsigned base_width, unsigned base_height);

/* The inputs of the picture published in slot (0-3) of the output queue,
 * handed to the frontend before the picture is (retro_video_refresh_t) */
void upscaler_hand_over(unsigned slot);
/* Once a frame, at its end: the rate its frames are shown at (the
 * emulated refresh, or the Patch Manager's unlocked one). The frame time
 * handed over with a picture is the time since the picture before. Until
 * first called, 1/60 s. */
void upscaler_frame_shown(double hz);
/* A state was loaded to go back over frames that were run before
 * (run-ahead, netplay): the next picture still follows the one before */
void upscaler_rewound(void);

/* ---- the GPU thread */

/* Whether the frames being drawn are for the upscaler: jittered, with
 * motion vectors */
bool upscaler_active(void);
/* This frame's jitter, in pixels of the render size (x right, y down):
 * (0, 0) when not active, or while its pictures go without inputs */
void upscaler_jitter(float *x, float *y);
/* The texture LOD bias to draw with, 0 when not active */
float upscaler_mip_bias(void);

/* What a draw was drawn with the frame before, as the vertex shader's
 * block of it lays it out: the projection (4 float4), rows 0-2 of its
 * position matrix (3 float4) and, where it has per-vertex matrix indices,
 * XF's 64 position matrix rows */
#define UPSCALER_PREV_SHORT_ROWS (4 + 3)
#define UPSCALER_PREV_ROWS (UPSCALER_PREV_SHORT_ROWS + 64)

/* A draw about to be drawn: its signature (upscaler_signature), and what
 * it is drawn with now, as in the vertex constants: the projection (4
 * float4), position matrix rows (3 float4) and, with indices
 * (transform != NULL), the 64 rows. Writes what the matched draw of the
 * frame before was drawn with into dst, the memory the GPU reads it from
 * (UPSCALER_PREV_ROWS float4s with indices, else UPSCALER_PREV_SHORT_ROWS):
 * what it is drawn with now where it has no match, which stands it still.
 * True when it had one. */
bool upscaler_match(uint64_t signature, const float *projection, const float *posmatrix,
      const float *transform, float (*dst)[4]);
/* A signature from the words that tell a draw from others */
uint64_t upscaler_signature(const uint32_t *words, unsigned count);
/* Places a frame's depth and motion vectors are lent from */
#define UPSCALER_LENDS 6

/* The frame's draws end (its picture was copied out): the next frame's
 * are matched against them and drawn under the next jitter. Lent from
 * place lend (0 to UPSCALER_LENDS - 1), or -1 when not, its jitter and
 * whether it follows the frame before are kept there for its picture. */
void upscaler_end_frame(int lend);

/* The motion vectors and depth (in the API's handles, the picture's size)
 * of the picture about to be handed over, lent from place lend */
void upscaler_stage(const struct retro_hw_upscaler_image *motion_vectors,
      const struct retro_hw_upscaler_image *depth, unsigned flags, int lend);
/* The picture is published in slot (0-3) of the output queue: its inputs
 * are what was staged, with its frame's jitter and a reset where its frame
 * does not follow the one before; with nothing staged it is shown without
 * upscaling. */
void upscaler_publish(unsigned slot);

/* The next frame does not follow this one (a new context, a size change,
 * a state load): the upscaler starts over */
void upscaler_reset(void);

#ifdef __cplusplus
}
#endif

#endif
