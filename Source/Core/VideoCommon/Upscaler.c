/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The frontend's temporal upscaler (Upscaler.h). */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "VideoCommon/Upscaler.h"

/* As many draws as a frame matches; more stand still */
#define UPSCALER_MAX_DRAWS 32768
/* As many different sets of XF's 64 position matrix rows as a frame's
 * draws with matrix indices are matched with */
#define UPSCALER_MAX_BLOCKS 2048
/* Signature tables: twice the draws, a power of two */
#define UPSCALER_TABLE_SIZE (UPSCALER_MAX_DRAWS * 2)
#define UPSCALER_SHORT_ROWS UPSCALER_PREV_SHORT_ROWS

/* A draw of a frame: its signature, and where its matrices went */
struct upscaler_draw
{
   uint64_t signature;
   float    rows[UPSCALER_SHORT_ROWS][4];
   int      block;  /* its 64 rows in the frame's blocks, -1 without */
};

/* A signature's place in a table: kept's has where its draws start in
 * the kept index and how many there are; seen's how many met so far */
struct upscaler_slot
{
   uint64_t signature;
   uint32_t start;
   uint32_t count;
   uint32_t fill;   /* kept's: listed so far, UPSCALER_UNLAID before its start is */
   uint32_t frame;  /* the frame it is for: older ones are empty */
};
#define UPSCALER_UNLAID 0xFFFFFFFFu

/* What one frame's draws keep */
struct upscaler_frame
{
   struct upscaler_draw *draws;
   float               (*blocks)[64][4];
   uint32_t              draw_count;
   uint32_t              block_count;
};

/* ---- the frontend's thread */
static const struct retro_hw_render_upscaler_interface *s_iface;
static struct retro_hw_upscaler_request s_request;
static bool s_requested;
static double s_elapsed_ms;
static bool s_frames_shown;
/* the resets the picture handed over last was drawn after */
static int s_handed_resets;
/* its frame, and whether frames were gone back over since */
static uint32_t s_handed_frame;
static bool s_rewound;

/* ---- crossing: written by the frontend's thread, read by the GPU's */
static retro_atomic_int_t s_active;
/* the jitter phase: how many frames its sequence repeats over */
static retro_atomic_int_t s_phase;
/* the mip bias's float bits */
static retro_atomic_int_t s_mip_bias;
/* resets asked for: the GPU thread starts over when it changes */
static retro_atomic_int_t s_resets;

/* ---- the GPU thread */
static unsigned s_jitter_index;
/* the jitter of the frame being drawn, the same for all its draws */
static float s_jitter_x, s_jitter_y;
/* the resets the jitter and the matching have taken in */
static int s_resets_seen;
static int s_resets_matched;
static struct upscaler_frame s_frames[2];
static unsigned s_next;  /* the frame being drawn; the other was kept */
static struct upscaler_slot *s_kept_table, *s_seen_table;
static uint32_t *s_kept_index;
static uint32_t s_table_frame = 1;  /* never 0, an empty place's */
/* the inputs of the pictures in the output queue's slots */
static struct retro_hw_upscaler_inputs s_slot_inputs[4];
static bool s_slot_has[4];
static int s_slot_resets[4];
static uint32_t s_slot_frame[4];
/* the picture about to be published */
static struct retro_hw_upscaler_image s_staged_mv, s_staged_depth;
static unsigned s_staged_flags;
static int s_staged_lend;
static bool s_staged;
/* whether the picture published last had inputs: jittered only then */
static bool s_taken = true;
/* what each place's frame was drawn under */
static struct
{
   float jitter_x, jitter_y;
   int resets;
   uint32_t frame;
} s_lent[UPSCALER_LENDS];

static void upscaler_free(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      free(s_frames[i].draws);
      free(s_frames[i].blocks);
      s_frames[i].draws       = NULL;
      s_frames[i].blocks      = NULL;
      s_frames[i].draw_count  = 0;
      s_frames[i].block_count = 0;
   }
   free(s_kept_table);
   free(s_seen_table);
   free(s_kept_index);
   s_kept_table = s_seen_table = NULL;
   s_kept_index = NULL;
}

/* All of it at once, with the context: nothing is allocated a frame */
static bool upscaler_alloc(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      s_frames[i].draws = (struct upscaler_draw*)malloc(UPSCALER_MAX_DRAWS
            * sizeof(struct upscaler_draw));
      s_frames[i].blocks = (float (*)[64][4])malloc(UPSCALER_MAX_BLOCKS * sizeof(float[64][4]));
      if (!s_frames[i].draws || !s_frames[i].blocks)
         return false;
   }
   s_kept_table = (struct upscaler_slot*)calloc(UPSCALER_TABLE_SIZE, sizeof(struct upscaler_slot));
   s_seen_table = (struct upscaler_slot*)calloc(UPSCALER_TABLE_SIZE, sizeof(struct upscaler_slot));
   s_kept_index = (uint32_t*)malloc(UPSCALER_MAX_DRAWS * sizeof(uint32_t));
   return s_kept_table && s_seen_table && s_kept_index;
}

static void upscaler_publish_request(void)
{
   unsigned phase = 8;
   float bias     = 0.0f;
   int bits;
   if (s_requested)
   {
      /* Halton over the phase the ratio of the sizes wants: at least 8 */
      const float ratio = (float)s_request.output_width / (float)s_request.render_width;
      phase = (unsigned)ceil(8.0 * ratio * ratio);
      phase = phase < 8 ? 8 : phase > 64 ? 64 : phase;
      bias  = s_request.mip_bias;
   }
   memcpy(&bits, &bias, sizeof(bits));
   retro_atomic_store_relaxed_int(&s_phase, (int)phase);
   retro_atomic_store_relaxed_int(&s_mip_bias, bits);
   retro_atomic_store_release_int(&s_active, s_requested ? 1 : 0);
}

void upscaler_set_interface(const struct retro_hw_render_upscaler_interface *iface)
{
   /* the GPU thread is not drawing between a context's going and the
    * next's coming: what it keeps can be made and let go here */
   upscaler_free();
   s_iface = NULL;
   if (iface && !upscaler_alloc())
   {
      upscaler_free();
      iface = NULL;
   }
   s_iface     = iface;
   s_requested = false;
   memset(&s_request, 0, sizeof(s_request));
   memset(s_slot_has, 0, sizeof(s_slot_has));
   s_jitter_x  = s_jitter_y = 0.0f;
   s_taken     = true;
   upscaler_publish_request();
   upscaler_reset();
}

/* The integer scale nearest the size request asks for, among those inside
 * the range it takes: 0 where none is, as such pictures are not upscaled */
static int upscaler_scale(const struct retro_hw_upscaler_request *request,
      unsigned base_width, unsigned base_height)
{
   int scale, best = 0;
   unsigned best_error = 0xFFFFFFFFu;
   if (!base_width || !base_height)
      return 0;
   for (scale = 1; scale <= 16; scale++)
   {
      const unsigned w     = base_width * (unsigned)scale;
      const unsigned h     = base_height * (unsigned)scale;
      const unsigned error = h > request->render_height ? h - request->render_height :
            request->render_height - h;
      if (     w < request->min_render_width || h < request->min_render_height
            || (request->max_render_width && w > request->max_render_width)
            || (request->max_render_height && h > request->max_render_height)
            || error >= best_error)
         continue;
      best_error = error;
      best       = scale;
   }
   return best;
}

bool upscaler_poll(bool wanted, unsigned base_width, unsigned base_height)
{
   struct retro_hw_upscaler_request request;
   const unsigned old_width  = s_requested ? s_request.render_width : 0;
   const unsigned old_height = s_requested ? s_request.render_height : 0;
   bool requested            = false;
   memset(&request, 0, sizeof(request));
   if (wanted && s_iface && s_iface->get_request(s_iface->handle, &request))
      requested = request.render_width > 0 && request.render_height > 0
         && request.output_width > 0 && request.output_height > 0
         && upscaler_scale(&request, base_width, base_height) > 0;
   if (requested != s_requested
         || (requested && memcmp(&request, &s_request, sizeof(request)) != 0))
   {
      s_requested = requested;
      s_request   = request;
      upscaler_publish_request();
   }
   return (requested ? s_request.render_width : 0) != old_width
      || (requested ? s_request.render_height : 0) != old_height;
}

bool upscaler_requested(void)
{
   return s_requested;
}

int upscaler_efb_scale(unsigned base_width, unsigned base_height)
{
   return s_requested ? upscaler_scale(&s_request, base_width, base_height) : 0;
}

void upscaler_hand_over(unsigned slot)
{
   struct retro_hw_upscaler_inputs *inputs;
   uint32_t frames;
   if (!s_iface)
      return;
   slot &= 3;
   if (!s_requested || !s_slot_has[slot])
   {
      s_iface->set_inputs(s_iface->handle, NULL);
      return;
   }
   inputs                = &s_slot_inputs[slot];
   inputs->frame_time_ms = s_frames_shown ? (float)s_elapsed_ms : 1000.0f / 60.0f;
   s_elapsed_ms          = 0.0;
   /* a reset stands until a picture drawn after it is handed over: the
    * first one drawn after it may never be */
   if (s_slot_resets[slot] != s_handed_resets)
      inputs->flags     |= RETRO_HW_UPSCALER_RESET;
   s_handed_resets       = s_slot_resets[slot];
   /* the motion is one frame's: as many times it as frames went by since
    * the picture handed over before, some never taken. Too many, and
    * nothing before applies. Frames gone back over do not count */
   frames                = s_rewound ? 1 : s_slot_frame[slot] - s_handed_frame;
   if (frames > 4)
      inputs->flags     |= RETRO_HW_UPSCALER_RESET;
   else if (frames > 1)
      inputs->mv_scale_x = inputs->mv_scale_y = (float)frames;
   s_handed_frame        = s_slot_frame[slot];
   s_rewound             = false;
   s_iface->set_inputs(s_iface->handle, inputs);
}

void upscaler_frame_shown(double hz)
{
   s_frames_shown = true;
   if (hz > 0.0)
      s_elapsed_ms += 1000.0 / hz;
   /* none handed over for a second: unknown, as before any picture */
   if (s_elapsed_ms > 1000.0)
      s_elapsed_ms = 0.0;
}

/* ---- the GPU thread */

bool upscaler_active(void)
{
   return retro_atomic_load_acquire_int(&s_active) != 0 && s_frames[0].draws != NULL;
}

/* Halton (2, 3), DLSS's own samples' sequence */
static float upscaler_halton(unsigned index, unsigned base)
{
   float r = 0.0f, f = 1.0f;
   for (index++; index > 0; index /= base)
   {
      f /= (float)base;
      r += f * (float)(index % base);
   }
   return r;
}

void upscaler_jitter(float *x, float *y)
{
   *x = s_jitter_x;
   *y = s_jitter_y;
}

/* The next frame's, before anything of it is drawn */
static void upscaler_next_jitter(void)
{
   unsigned i;
   if (!upscaler_active() || !s_taken)
   {
      s_jitter_x = s_jitter_y = 0.0f;
      return;
   }
   i          = s_jitter_index++ % (unsigned)retro_atomic_load_relaxed_int(&s_phase);
   s_jitter_x = upscaler_halton(i, 2) - 0.5f;
   s_jitter_y = upscaler_halton(i, 3) - 0.5f;
}

float upscaler_mip_bias(void)
{
   float bias;
   int bits;
   if (!upscaler_active())
      return 0.0f;
   bits = retro_atomic_load_relaxed_int(&s_mip_bias);
   memcpy(&bias, &bits, sizeof(bias));
   return bias;
}

uint64_t upscaler_signature(const uint32_t *words, unsigned count)
{
   /* FNV-1a */
   uint64_t h = 0xcbf29ce484222325ull;
   unsigned i;
   for (i = 0; i < count; i++)
   {
      h ^= words[i];
      h *= 0x100000001b3ull;
   }
   return h;
}

static uint32_t upscaler_hash(uint64_t signature)
{
   return (uint32_t)((signature ^ (signature >> 29)) * 0x9E3779B97F4A7C15ull >> 32);
}

/* signature's place in table, made for this frame where it has none */
static struct upscaler_slot *upscaler_slot(struct upscaler_slot *table, uint64_t signature)
{
   uint32_t i = upscaler_hash(signature) & (UPSCALER_TABLE_SIZE - 1);
   struct upscaler_slot *slot;
   while (table[i].frame == s_table_frame && table[i].signature != signature)
      i = (i + 1) & (UPSCALER_TABLE_SIZE - 1);
   slot = &table[i];
   if (slot->frame != s_table_frame)
   {
      slot->frame     = s_table_frame;
      slot->signature = signature;
      slot->start     = 0;
      slot->count     = 0;
      slot->fill      = UPSCALER_UNLAID;
   }
   return slot;
}

static const struct upscaler_slot *upscaler_find(const struct upscaler_slot *table,
      uint64_t signature)
{
   uint32_t i;
   for (i = upscaler_hash(signature) & (UPSCALER_TABLE_SIZE - 1);
         table[i].frame == s_table_frame; i = (i + 1) & (UPSCALER_TABLE_SIZE - 1))
   {
      if (table[i].signature == signature)
         return &table[i];
   }
   return NULL;
}

bool upscaler_match(uint64_t signature, const float *projection, const float *posmatrix,
      const float *transform, float (*dst)[4])
{
   struct upscaler_frame *next       = &s_frames[s_next];
   struct upscaler_frame *kept       = &s_frames[s_next ^ 1];
   const struct upscaler_draw *match = NULL;
   const int resets                  = retro_atomic_load_acquire_int(&s_resets);
   struct upscaler_draw *draw        = NULL;
   uint32_t ordinal;

   if (next->draws && next->draw_count < UPSCALER_MAX_DRAWS)
   {
      /* a frame after a reset follows nothing */
      if (resets != s_resets_matched)
      {
         kept->draw_count = 0;
         s_resets_matched = resets;
      }

      /* the frame before's draw of this signature met as often before */
      ordinal = upscaler_slot(s_seen_table, signature)->count++;
      if (kept->draw_count)
      {
         const struct upscaler_slot *slot = upscaler_find(s_kept_table, signature);
         if (slot && ordinal < slot->count)
            match = &kept->draws[s_kept_index[slot->start + ordinal]];
      }

      /* this draw's, for the next frame */
      draw            = &next->draws[next->draw_count++];
      draw->signature = signature;
      draw->block     = -1;
      if (transform)
      {
         /* the rows as the draw before with them had them are not kept
          * again */
         if (next->block_count
               && !memcmp(next->blocks[next->block_count - 1], transform, sizeof(float[64][4])))
            draw->block = (int)next->block_count - 1;
         else if (next->block_count < UPSCALER_MAX_BLOCKS)
         {
            memcpy(next->blocks[next->block_count], transform, sizeof(float[64][4]));
            draw->block = (int)next->block_count++;
         }
      }
      if (match && transform && match->block < 0)
         match = NULL;
   }

   /* what the GPU reads: the match's matrices, or the draw's own, which
    * stand it still; this draw's are kept for the next frame from there */
   if (match)
   {
      memcpy(dst[0], match->rows[0], sizeof(match->rows));
      if (transform)
         memcpy(dst[UPSCALER_SHORT_ROWS], kept->blocks[match->block], sizeof(float[64][4]));
   }
   else
   {
      memcpy(dst[0], projection, sizeof(float[4][4]));
      memcpy(dst[4], posmatrix, sizeof(float[3][4]));
      if (transform)
         memcpy(dst[UPSCALER_SHORT_ROWS], transform, sizeof(float[64][4]));
   }
   if (draw)
   {
      memcpy(draw->rows[0], projection, sizeof(float[4][4]));
      memcpy(draw->rows[4], posmatrix, sizeof(float[3][4]));
   }
   return match != NULL;
}

void upscaler_end_frame(int lend)
{
   struct upscaler_frame *kept;
   uint32_t i;
   const int resets = retro_atomic_load_acquire_int(&s_resets);
   if (!s_frames[0].draws)
      return;

   /* what the frame's picture is handed over with, then the next jitter */
   if (lend >= 0 && lend < UPSCALER_LENDS)
   {
      s_lent[lend].jitter_x = s_jitter_x;
      s_lent[lend].jitter_y = s_jitter_y;
      s_lent[lend].resets   = resets;
      s_lent[lend].frame    = s_table_frame;
   }
   if (resets != s_resets_seen)
   {
      s_resets_seen  = resets;
      s_jitter_index = 0;
   }
   upscaler_next_jitter();

   /* what was drawn becomes the kept frame; a frame after a reset matches
    * nothing */
   s_next ^= 1;
   kept    = &s_frames[s_next ^ 1];
   s_frames[s_next].draw_count  = 0;
   s_frames[s_next].block_count = 0;


   /* the tables are this frame's from here: places of older ones read
    * empty */
   if (++s_table_frame == 0)
   {
      memset(s_kept_table, 0, UPSCALER_TABLE_SIZE * sizeof(struct upscaler_slot));
      memset(s_seen_table, 0, UPSCALER_TABLE_SIZE * sizeof(struct upscaler_slot));
      s_table_frame = 1;
   }

   /* the kept draws by signature: counted, the starts laid out in the
    * order signatures were first drawn, then listed in the order drawn */
   for (i = 0; i < kept->draw_count; i++)
      upscaler_slot(s_kept_table, kept->draws[i].signature)->count++;
   {
      uint32_t start = 0;
      for (i = 0; i < kept->draw_count; i++)
      {
         struct upscaler_slot *slot = upscaler_slot(s_kept_table, kept->draws[i].signature);
         if (slot->fill == UPSCALER_UNLAID)
         {
            slot->start = start;
            slot->fill  = 0;
            start      += slot->count;
         }
         s_kept_index[slot->start + slot->fill++] = i;
      }
   }
}

void upscaler_stage(const struct retro_hw_upscaler_image *motion_vectors,
      const struct retro_hw_upscaler_image *depth, unsigned flags, int lend)
{
   if (lend < 0 || lend >= UPSCALER_LENDS)
      return;
   s_staged_mv    = *motion_vectors;
   s_staged_depth = *depth;
   s_staged_flags = flags;
   s_staged_lend  = lend;
   s_staged       = true;
}

void upscaler_publish(unsigned slot)
{
   struct retro_hw_upscaler_inputs *inputs;
   const bool staged = s_staged;
   slot &= 3;
   s_slot_has[slot] = false;
   s_staged         = false;
   s_taken          = staged;
   if (!staged || !upscaler_active())
      return;
   inputs = &s_slot_inputs[slot];
   memset(inputs, 0, sizeof(*inputs));
   inputs->flags = s_staged_flags;
   s_slot_resets[slot]    = s_lent[s_staged_lend].resets;
   s_slot_frame[slot]     = s_lent[s_staged_lend].frame;
   inputs->motion_vectors = s_staged_mv;
   inputs->depth          = s_staged_depth;
   inputs->jitter_x       = s_lent[s_staged_lend].jitter_x;
   inputs->jitter_y       = s_lent[s_staged_lend].jitter_y;
   inputs->mv_scale_x     = 1.0f;
   inputs->mv_scale_y     = 1.0f;
   inputs->pre_exposure   = 1.0f;
   inputs->exposure_scale = 1.0f;
   s_slot_has[slot]       = true;
}

void upscaler_rewound(void)
{
   s_rewound = true;
}

void upscaler_reset(void)
{
   retro_atomic_fetch_add_int(&s_resets, 1);
}
