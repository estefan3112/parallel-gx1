/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_FIFOPLAYER_FIFO_PLAYER_H
#define CORE_FIFOPLAYER_FIFO_PLAYER_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/SystemC.h"
#include "VideoCommon/CPMemory.h"

RETRO_BEGIN_DECLS

/* Story time:
 * When FifoRecorder was created, efb copies weren't really used or they used efb2tex which ignored
 * the underlying memory, so FifoRecorder didn't do anything special about the memory backing efb
 * copies. This means the memory underlying efb copies go treated like regular textures and was
 * baked into the fifo log. If you recorded with efb2ram on, the result of efb2ram would be baked
 * into the fifo. If you recorded with efb2tex or efb off, random data would be included in the fifo
 * log.
 * Later the behaviour of efb2tex was changed to zero the underlying memory and check the hash of
 * that.
 * But this broke a whole lot of fifologs due to the following sequence of events:
 *    1. fifoplayer would trigger the efb copy
 *    2. Texture cache would zero the memory backing the texture and hash it.
 *    3. Time passes.
 *    4. fifoplayer would encounter the drawcall using the efb copy
 *    5. fifoplayer would overwrite the memory backing the efb copy back to it's state when
 *    recording.
 *    6. Texture cache would hash the memory and see that the hash no-longer matches
 *    7. Texture cache would load whatever data was now in memory as a texture either a baked in
 *       efb2ram copy from recording time or just random data.
 *    8. The output of fifoplayer would be wrong. */

/* To keep compatibility with old fifologs, we have this flag which signals texture cache to not
 * bother hashing the memory and just assume the hash matched.
 * At a later point proper efb copy support should be added to fiforecorder and this flag will
 * change based on the version of the .dff file, but until then it will always be true when a
 * fifolog is playing. */

/* Shitty global to fix a shitty problem */
extern bool IsPlayingBackFifologWithBrokenEFBCopies;

enum frame_part_type
{
   FRAME_PART_COMMANDS,
   FRAME_PART_PRIMITIVE_DATA,
   FRAME_PART_EFB_COPY
};

typedef struct FramePart
{
   enum frame_part_type m_type;
   u32 m_start;
   u32 m_end;
   CPState m_cpmem;
} FramePart;

/* A frame's parts in an allocation grown by doubling; the player frees it */
typedef struct analyzed_frame_info
{
   FramePart *parts;
   size_t part_count;
   size_t part_capacity;
} analyzed_frame_info_t;

/* The FIFO player: it plays a FIFO log back as the CPU core PowerPC runs */
typedef struct fifo_player
{
   cpu_core_t base; /* first: the CPU core it is */
   core_system_t *system;

   bool loop;
   /* all memory updates happen at once before the first frame */
   bool early_memory_updates;

   u32 current_frame;
   u32 frame_range_start;
   u32 frame_range_end;

   u32 object_range_start;
   u32 object_range_end;

   u64 cycles_per_frame;
   u32 elapsed_cycles;
   u32 frame_fifo_size;

   size_t config_changed_callback_id;

   fifo_data_file_t *file; /* owned */

   analyzed_frame_info_t *frame_info; /* one per frame of file */
   u32 frame_info_count;
} fifo_player_t;

void fifop_construct(fifo_player_t *fp, core_system_t *system);
void fifop_destroy(fifo_player_t *fp);

bool fifop_open(fifo_player_t *fp, const char *filename);
void fifop_close(fifo_player_t *fp);

/* The player as a CPU core that can be injected into PowerPC, valid while a log is open; NULL
 * where none with a frame is. Play/Pause/Stop are controlled via the PowerPC state. */
cpu_core_t *fifop_cpu_core(fifo_player_t *fp);

/* A log with frames is open: every log plays with fake VI updates */
static INLINE bool fifop_is_running_with_fake_vi_updates(const fifo_player_t *fp)
{
   return fp->file && fp->file->num_frames != 0;
}

/* The CPU core's calls */
void fifop_core_init(fifo_player_t *fp);
void fifop_core_shutdown(fifo_player_t *fp);
void fifop_core_clear_cache(fifo_player_t *fp);
void fifop_core_single_step(fifo_player_t *fp);
void fifop_core_run(fifo_player_t *fp);

RETRO_END_DECLS

#endif
