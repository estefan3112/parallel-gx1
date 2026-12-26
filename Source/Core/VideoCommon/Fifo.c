/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/Fifo.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/FPURoundMode.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MemmapC.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/OpcodeDecoding.h"
#include "VideoCommon/VertexManager.h"

#define FIFO_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

#define GPU_TIME_SLOT_SIZE 1000

static u8* fifo_write_ptr(const fifo_manager_t* fifo)
{
  return (u8*)retro_atomic_load_acquire_ptr(&fifo->video_buffer_write_ptr);
}

static void fifo_set_write_ptr(fifo_manager_t* fifo, u8* ptr)
{
  retro_atomic_store_release_ptr(&fifo->video_buffer_write_ptr, ptr);
}

static u8* fifo_seen_ptr(const fifo_manager_t* fifo)
{
  return (u8*)retro_atomic_load_acquire_ptr(&fifo->video_buffer_seen_ptr);
}

static void fifo_set_seen_ptr(fifo_manager_t* fifo, u8* ptr)
{
  retro_atomic_store_release_ptr(&fifo->video_buffer_seen_ptr, ptr);
}

static bool fifo_emu_running(const fifo_manager_t* fifo)
{
  return retro_atomic_load_seq_cst_int(&fifo->emu_running) != 0;
}

/* Sync GPU: the CPU thread on, once, if it waits */
static void fifo_sync_wakeup_set(fifo_manager_t* fifo)
{
  if (!retro_atomic_exchange_int(&fifo->sync_wakeup, 1))
    retro_eventcount_notify(&fifo->sync_wakeup_wake);
}

static bool fifo_sync_wakeup_take(fifo_manager_t* fifo)
{
  return retro_atomic_load_acquire_int(&fifo->sync_wakeup) &&
         retro_atomic_exchange_int(&fifo->sync_wakeup, 0);
}

/* Sync GPU, the CPU thread: until the GPU thread lets it on */
static void fifo_sync_wakeup_wait(fifo_manager_t* fifo)
{
  while (!fifo_sync_wakeup_take(fifo))
  {
    const int key = retro_eventcount_prepare_wait(&fifo->sync_wakeup_wake);
    if (fifo_sync_wakeup_take(fifo))
    {
      retro_eventcount_cancel_wait(&fifo->sync_wakeup_wake);
      return;
    }
    retro_eventcount_commit_wait(&fifo->sync_wakeup_wake, key);
  }
}

void fifo_construct(fifo_manager_t* fifo, command_processor_t* cp, struct core_timing* timing,
                    const struct memory_manager* memory)
{
  fifo->cp = cp;
  fifo->timing = timing;
  fifo->memory = memory;
  fifo->is_dual_core = false;
  gpu_loop_init(&fifo->gpu_loop);
  fifo->gpu_loop_interrupted = false;
  retro_atomic_int_init(&fifo->stop_gpu_loop_requested, 0);
  retro_atomic_int_init(&fifo->gpu_loop_interrupt, 0);
  retro_atomic_int_init(&fifo->emu_running, 0);
  memset(fifo->fifo_aux_data, 0, sizeof(fifo->fifo_aux_data));
  fifo->fifo_aux_write_ptr = NULL;
  fifo->fifo_aux_read_ptr = NULL;
  fifo->use_deterministic_gpu_thread = false;
  fifo->event_sync_gpu = NULL;
  fifo->video_buffer = NULL;
  fifo->video_buffer_read_ptr = NULL;
  retro_atomic_ptr_init(&fifo->video_buffer_write_ptr, NULL);
  retro_atomic_ptr_init(&fifo->video_buffer_seen_ptr, NULL);
  fifo->video_buffer_pp_read_ptr = NULL;
  retro_atomic_int_init(&fifo->sync_ticks, 0);
  fifo->syncing_suspended = false;
  fifo->burst_waits = false;
  fifo->burst_slices = 0;
  retro_atomic_int_init(&fifo->sync_wakeup, 0);
  retro_eventcount_init(&fifo->sync_wakeup_wake);
  fifo->config_callback_id = COMMON_CONFIG_NO_CALLBACK;
  retro_atomic_int_init(&fifo->config_sync_gpu, 0);
  retro_atomic_int_init(&fifo->config_sync_gpu_max_distance, 0);
  retro_atomic_int_init(&fifo->config_sync_gpu_min_distance, 0);
  retro_atomic_int_init(&fifo->config_sync_gpu_overclock, 0);
}

void fifo_destroy(fifo_manager_t* fifo)
{
  gpu_loop_give_up(&fifo->gpu_loop);
  gpu_loop_free(&fifo->gpu_loop);
  retro_eventcount_free(&fifo->sync_wakeup_wake);
}

static void fifo_refresh_config(void* user)
{
  fifo_manager_t* const fifo = (fifo_manager_t*)user;
  const float overclock = config_get_float(&MAIN_SYNC_GPU_OVERCLOCK);
  int bits;
  memcpy(&bits, &overclock, sizeof(bits));
  retro_atomic_store_relaxed_int(&fifo->config_sync_gpu, config_get_bool(&MAIN_SYNC_GPU));
  retro_atomic_store_relaxed_int(&fifo->config_sync_gpu_max_distance,
                                 config_get_int(&MAIN_SYNC_GPU_MAX_DISTANCE));
  retro_atomic_store_relaxed_int(&fifo->config_sync_gpu_min_distance,
                                 config_get_int(&MAIN_SYNC_GPU_MIN_DISTANCE));
  retro_atomic_store_relaxed_int(&fifo->config_sync_gpu_overclock, bits);
}

static int fifo_max_distance(const fifo_manager_t* fifo)
{
  return retro_atomic_load_relaxed_int(&fifo->config_sync_gpu_max_distance);
}

static int fifo_min_distance(const fifo_manager_t* fifo)
{
  return retro_atomic_load_relaxed_int(&fifo->config_sync_gpu_min_distance);
}

static float fifo_gpu_overclock(const fifo_manager_t* fifo)
{
  const int bits = retro_atomic_load_relaxed_int(&fifo->config_sync_gpu_overclock);
  float overclock;
  memcpy(&overclock, &bits, sizeof(overclock));
  return overclock;
}

void fifo_do_state(fifo_manager_t* fifo, pointer_wrap_t* p)
{
  const bool is_read = pointer_wrap_is_read(p);
  u8* write_ptr = fifo_write_ptr(fifo);
  pointer_wrap_do(p, fifo->video_buffer, FIFO_VIDEO_BUFFER_SIZE);
  pointer_wrap_do_offset(p, &write_ptr, fifo->video_buffer);
  pointer_wrap_do_offset(p, &fifo->video_buffer_read_ptr, fifo->video_buffer);
  if (is_read &&
      ((size_t)(write_ptr - fifo->video_buffer) > FIFO_VIDEO_BUFFER_SIZE ||
       (size_t)(fifo->video_buffer_read_ptr - fifo->video_buffer) >
           (size_t)(write_ptr - fifo->video_buffer)))
  {
    /* not a state of ours: nothing of it is in the buffer, and it fails to load */
    write_ptr = fifo->video_buffer;
    fifo->video_buffer_read_ptr = fifo->video_buffer;
    p->mode = POINTER_WRAP_MEASURE;
  }
  fifo_set_write_ptr(fifo, write_ptr);
  if (is_read && fifo->use_deterministic_gpu_thread)
  {
    /* paused */
    fifo->video_buffer_pp_read_ptr = fifo->video_buffer_read_ptr;
    fifo_set_seen_ptr(fifo, fifo->video_buffer_read_ptr);
  }

  pointer_wrap_do_atomic_int(p, &fifo->sync_ticks);
  pointer_wrap_do_bool(p, &fifo->syncing_suspended);
}

void fifo_init(fifo_manager_t* fifo)
{
  if (fifo->config_callback_id == COMMON_CONFIG_NO_CALLBACK)
    fifo->config_callback_id = common_config_add_callback(fifo_refresh_config, fifo);
  fifo_refresh_config(fifo);

  /* padded so that SIMD overreads in the vertex loader are safe */
  fifo->video_buffer = (u8*)common_allocate_memory_pages(FIFO_VIDEO_BUFFER_SIZE + 4);
  fifo_reset_video_buffer(fifo);
  if (fifo->is_dual_core)
    gpu_loop_arm(&fifo->gpu_loop);
  retro_atomic_store_release_int(&fifo->sync_ticks, 0);
}

void fifo_shutdown(fifo_manager_t* fifo)
{
  if (gpu_loop_running(&fifo->gpu_loop))
    common_msg_alert(FIFO_ALERT, "FIFO shutting down while active");

  common_free_memory_pages(fifo->video_buffer, FIFO_VIDEO_BUFFER_SIZE + 4);
  fifo->video_buffer = NULL;
  fifo_set_write_ptr(fifo, NULL);
  fifo->video_buffer_pp_read_ptr = NULL;
  fifo->video_buffer_read_ptr = NULL;
  fifo_set_seen_ptr(fifo, NULL);
  fifo->fifo_aux_write_ptr = NULL;
  fifo->fifo_aux_read_ptr = NULL;

  if (fifo->config_callback_id != COMMON_CONFIG_NO_CALLBACK)
  {
    common_config_remove_callback(fifo->config_callback_id);
    fifo->config_callback_id = COMMON_CONFIG_NO_CALLBACK;
  }
}

void fifo_exit_gpu_loop(fifo_manager_t* fifo)
{
  cp_fifo_t* const cp_fifo = &fifo->cp->fifo;

  /* breaks the CPU thread's wait */
  cp_store_reg(&cp_fifo->bFF_GPReadEnable, 0);
  gpu_loop_notify(&fifo->gpu_loop);
  fifo_flush_gpu(fifo);

  /* ends the GPU loop */
  retro_atomic_exchange_int(&fifo->emu_running, 1);
  gpu_loop_end(&fifo->gpu_loop);
}

/* It can get here before the frontend thread has entered fifo_run_gpu_loop; the last field's
 * loop then still counts as stopped and gpu_loop_end does nothing, so the request is kept for
 * fifo_run_gpu_loop to act on. */
void fifo_stop_gpu_loop(fifo_manager_t* fifo)
{
  retro_atomic_store_release_int(&fifo->stop_gpu_loop_requested, 1);
  gpu_loop_end(&fifo->gpu_loop);
}

void fifo_emulator_state(fifo_manager_t* fifo, bool running)
{
  retro_atomic_exchange_int(&fifo->emu_running, running ? 1 : 0);
  if (running)
    gpu_loop_signal(&fifo->gpu_loop);
  else
    gpu_loop_notify(&fifo->gpu_loop);
}

void fifo_interrupt_gpu_loop(fifo_manager_t* fifo)
{
  retro_atomic_store_release_int(&fifo->gpu_loop_interrupt, 1);
  gpu_loop_end(&fifo->gpu_loop);
}

void fifo_sync_gpu(fifo_manager_t* fifo, bool may_move_read_ptr)
{
  if (!fifo->use_deterministic_gpu_thread)
    return;

  gpu_loop_wait(&fifo->gpu_loop);
  if (!gpu_loop_running(&fifo->gpu_loop))
    return;

  /* back to the start of the buffers while they are empty, so that they do not wrap around */
  if (may_move_read_ptr && fifo->fifo_aux_write_ptr != fifo->fifo_aux_read_ptr)
  {
    common_msg_alert(FIFO_ALERT, "Aux FIFO not synced (%p, %p)",
                     (const void*)fifo->fifo_aux_write_ptr, (const void*)fifo->fifo_aux_read_ptr);
  }

  memmove(fifo->fifo_aux_data, fifo->fifo_aux_read_ptr,
          fifo->fifo_aux_write_ptr - fifo->fifo_aux_read_ptr);
  fifo->fifo_aux_write_ptr -= (fifo->fifo_aux_read_ptr - fifo->fifo_aux_data);
  fifo->fifo_aux_read_ptr = fifo->fifo_aux_data;

  if (may_move_read_ptr)
  {
    u8* write_ptr = fifo_write_ptr(fifo);
    /* what is left over in the buffer */
    const size_t size = write_ptr - fifo->video_buffer_pp_read_ptr;

    memmove(fifo->video_buffer, fifo->video_buffer_pp_read_ptr, size);
    /* This always moves the pointers down. The seen pointer is written after the write pointer
     * here, and read before it in the GPU loop, so 'write_ptr > seen_ptr' there cannot become
     * true when it is not. */
    write_ptr = fifo->video_buffer + size;
    fifo_set_write_ptr(fifo, write_ptr);
    fifo->video_buffer_pp_read_ptr = fifo->video_buffer;
    fifo->video_buffer_read_ptr = fifo->video_buffer;
    fifo_set_seen_ptr(fifo, write_ptr);
  }
}

void fifo_push_aux_buffer(fifo_manager_t* fifo, const void* ptr, size_t size)
{
  if (size > (size_t)(fifo->fifo_aux_data + FIFO_VIDEO_BUFFER_SIZE - fifo->fifo_aux_write_ptr))
  {
    fifo_sync_gpu(fifo, false);
    /* the GPU is shutting down */
    if (!gpu_loop_running(&fifo->gpu_loop))
      return;
    if (size > (size_t)(fifo->fifo_aux_data + FIFO_VIDEO_BUFFER_SIZE - fifo->fifo_aux_write_ptr))
    {
      /* That syncs up to the last 32 bytes, so this short stretch of the FIFO would have to
       * point to a 2 MB display list or so. */
      common_msg_alert(FIFO_ALERT, "Absurdly large aux buffer");
      return;
    }
  }
  /* data that is not in memory is zeros, so that the GPU thread still finds what comes after */
  if (ptr)
    memcpy(fifo->fifo_aux_write_ptr, ptr, size);
  else
    memset(fifo->fifo_aux_write_ptr, 0, size);
  fifo->fifo_aux_write_ptr += size;
}

void* fifo_pop_aux_buffer(fifo_manager_t* fifo, size_t size)
{
  void* const ret = fifo->fifo_aux_read_ptr;
  fifo->fifo_aux_read_ptr += size;
  return ret;
}

/* How many of the FIFO's blocks the GPU loop takes at once: what is there, short of where one
 * taken at a time would have stopped or had something to tell the CPU. That is the breakpoint,
 * and the block that brings the distance to the high watermark or under the low one, where
 * SetCPStatusFromGPU changes what it reports. Taken together they are one copy from emulated
 * RAM, one run of the decoder and one update of the pointer and the distance, where each
 * block had its own.
 *
 * The most at once keeps what the CPU thread asks of the GPU (AsyncRequests) from waiting
 * longer than a run of that much. Sync GPU counts ticks a block at a time. */
static u32 fifo_blocks_to_take(fifo_manager_t* fifo, u32 read_ptr)
{
  const u32 most = 0x2000 / GATHER_PIPE_SIZE;
  const cp_fifo_t* const cp_fifo = &fifo->cp->fifo;
  /* what it covers is in RAM */
  const u32 distance = cp_load_reg_acquire(&cp_fifo->CPReadWriteDistance);
  const u32 hi_watermark = cp_load_reg(&cp_fifo->CPHiWatermark);
  const u32 lo_watermark = cp_load_reg(&cp_fifo->CPLoWatermark);
  u32 blocks = distance / GATHER_PIPE_SIZE;

  if (fifo_use_sync_gpu(fifo) || blocks <= 1)
    return 1;
  if (blocks > most)
    blocks = most;
  if (cp_load_reg(&cp_fifo->bFF_BPEnable))
  {
    const u32 breakpoint = cp_load_reg(&cp_fifo->CPBreakpoint);
    const u32 base = cp_load_reg(&cp_fifo->CPBase);
    const u32 end = cp_load_reg(&cp_fifo->CPEnd);
    /* the blocks before the breakpoint's, around the end of the FIFO if it is behind */
    u32 before = 0xFFFFFFFF;
    if (breakpoint >= read_ptr)
      before = breakpoint - read_ptr;
    else if (breakpoint >= base && read_ptr <= end)
      before = end + GATHER_PIPE_SIZE - read_ptr + breakpoint - base;
    if (before != 0xFFFFFFFF && before % GATHER_PIPE_SIZE == 0 &&
        before / GATHER_PIPE_SIZE < blocks)
    {
      blocks = before / GATHER_PIPE_SIZE;
    }
  }
  if (distance > hi_watermark)
  {
    const u32 to_high = (distance - hi_watermark + GATHER_PIPE_SIZE - 1) /
                        GATHER_PIPE_SIZE;
    if (to_high < blocks)
      blocks = to_high;
  }
  if (distance >= lo_watermark)
  {
    const u32 to_low = (distance - lo_watermark) / GATHER_PIPE_SIZE + 1;
    if (to_low < blocks)
      blocks = to_low;
  }
  return blocks ? blocks : 1;
}

/* The GPU loop and fifo_run_gpu_on_cpu take data through this: @blocks of the FIFO from
 * @read_ptr, around its end, behind what the video buffer holds. Returns where the next one
 * is. */
static u32 fifo_read_data(fifo_manager_t* fifo, u32 read_ptr, u32 blocks)
{
  const size_t size = (size_t)blocks * GATHER_PIPE_SIZE;
  const cp_fifo_t* const cp_fifo = &fifo->cp->fifo;
  u8* write_ptr = fifo_write_ptr(fifo);
  if (size > (size_t)(fifo->video_buffer + FIFO_VIDEO_BUFFER_SIZE - write_ptr))
  {
    const size_t existing_len = write_ptr - fifo->video_buffer_read_ptr;
    if (size > (size_t)(FIFO_VIDEO_BUFFER_SIZE - existing_len))
    {
      common_msg_alert(FIFO_ALERT, "FIFO out of bounds (existing %u + new %u > %u)",
                       (unsigned)existing_len, (unsigned)size, (unsigned)FIFO_VIDEO_BUFFER_SIZE);
      return read_ptr;
    }
    memmove(fifo->video_buffer, fifo->video_buffer_read_ptr, existing_len);
    write_ptr = fifo->video_buffer + existing_len;
    fifo->video_buffer_read_ptr = fifo->video_buffer;
  }
  while (blocks)
  {
    const u32 end = cp_load_reg(&cp_fifo->CPEnd);
    /* up to the FIFO's last block in one piece */
    u32 run = blocks;
    if (read_ptr <= end && (end - read_ptr) / GATHER_PIPE_SIZE + 1 < run)
      run = (end - read_ptr) / GATHER_PIPE_SIZE + 1;
    else if (read_ptr > end)
      run = 1;
    mem_copy_from_emu(fifo->memory, write_ptr, read_ptr, (size_t)run * GATHER_PIPE_SIZE);
    write_ptr += (size_t)run * GATHER_PIPE_SIZE;
    read_ptr += (run - 1) * GATHER_PIPE_SIZE;
    if (read_ptr == end)
      read_ptr = cp_load_reg(&cp_fifo->CPBase);
    else
      read_ptr += GATHER_PIPE_SIZE;
    blocks -= run;
  }
  fifo_set_write_ptr(fifo, write_ptr);
  return read_ptr;
}

/* The deterministic GPU thread's: the CPU thread copies and preprocesses a block */
static void fifo_read_data_on_cpu(fifo_manager_t* fifo, u32 read_ptr)
{
  u8* write_ptr = fifo_write_ptr(fifo);
  if (GATHER_PIPE_SIZE >
      (size_t)(fifo->video_buffer + FIFO_VIDEO_BUFFER_SIZE - write_ptr))
  {
    /* It cannot wrap around while the GPU is working on the data: rare, as fifo_sync_gpu goes
     * back to the start. */
    fifo_sync_gpu(fifo, true);
    /* the GPU is shutting down, so what is checked next may not hold */
    if (!gpu_loop_running(&fifo->gpu_loop))
      return;

    if (fifo->video_buffer_pp_read_ptr != fifo->video_buffer_read_ptr)
    {
      common_msg_alert(FIFO_ALERT, "Desynced read pointers");
      return;
    }
    write_ptr = fifo_write_ptr(fifo);
    {
      const size_t existing_len = write_ptr - fifo->video_buffer_pp_read_ptr;
      if (GATHER_PIPE_SIZE > (size_t)(FIFO_VIDEO_BUFFER_SIZE - existing_len))
      {
        common_msg_alert(FIFO_ALERT, "FIFO out of bounds (existing %u + new %u > %u)",
                         (unsigned)existing_len, (unsigned)GATHER_PIPE_SIZE,
                         (unsigned)FIFO_VIDEO_BUFFER_SIZE);
        return;
      }
    }
  }
  mem_copy_from_emu(fifo->memory, write_ptr, read_ptr, GATHER_PIPE_SIZE);
  fifo->video_buffer_pp_read_ptr = opcode_decoder_preprocess_fifo(
      fifo->video_buffer_pp_read_ptr, write_ptr + GATHER_PIPE_SIZE);
  /* the GPU loop polls it */
  fifo_set_write_ptr(fifo, write_ptr + GATHER_PIPE_SIZE);
}

void fifo_reset_video_buffer(fifo_manager_t* fifo)
{
  fifo->video_buffer_read_ptr = fifo->video_buffer;
  fifo_set_write_ptr(fifo, fifo->video_buffer);
  fifo_set_seen_ptr(fifo, fifo->video_buffer);
  fifo->video_buffer_pp_read_ptr = fifo->video_buffer;
  fifo->fifo_aux_write_ptr = fifo->fifo_aux_data;
  fifo->fifo_aux_read_ptr = fifo->fifo_aux_data;
}

/* One turn of the GPU loop: keeps the hardware told of the CPU-GPU distance */
static void fifo_gpu_loop_step(void* user)
{
  fifo_manager_t* const fifo = (fifo_manager_t*)user;

  if (retro_atomic_load_acquire_int(&fifo->stop_gpu_loop_requested))
    gpu_loop_end(&fifo->gpu_loop);
  else if (retro_atomic_exchange_int(&fifo->gpu_loop_interrupt, 0))
  {
    fifo->gpu_loop_interrupted = true;
    gpu_loop_end(&fifo->gpu_loop);
  }

  /* what the CPU thread asked */
  async_requests_pull();

  /* nothing while paused */
  if (!fifo_emu_running(fifo))
    return;

  if (fifo->use_deterministic_gpu_thread)
  {
    /* the FIFO and CP are the CPU's: only the decoder runs here. Seen before write, as in
     * fifo_sync_gpu. */
    u8* const seen_ptr = fifo_seen_ptr(fifo);
    u8* const write_ptr = fifo_write_ptr(fifo);
    if (write_ptr > seen_ptr)
    {
      fifo->video_buffer_read_ptr =
          opcode_decoder_run_fifo(fifo->video_buffer_read_ptr, write_ptr, NULL);
      fifo_set_seen_ptr(fifo, write_ptr);
    }
    return;
  }

  {
    command_processor_t* const command_processor = fifo->cp;
    cp_fifo_t* const cp_fifo = &command_processor->fifo;
    cp_set_status_from_gpu(command_processor);

    while (!cp_is_interrupt_waiting(command_processor) &&
           cp_load_reg_acquire(&cp_fifo->bFF_GPReadEnable) &&
           cp_load_reg(&cp_fifo->CPReadWriteDistance) && !fifo_at_breakpoint(cp_fifo))
    {
      u32 cycles_executed = 0;
      u32 read_ptr;
      u32 blocks;
      u8* write_ptr;

      if (fifo_use_sync_gpu(fifo) &&
          retro_atomic_load_seq_cst_int(&fifo->sync_ticks) < fifo_min_distance(fifo))
        break;

      read_ptr = cp_load_reg(&cp_fifo->CPReadPointer);
      blocks = fifo_blocks_to_take(fifo, read_ptr);
      read_ptr = fifo_read_data(fifo, read_ptr, blocks);

      write_ptr = fifo_write_ptr(fifo);
      fifo->video_buffer_read_ptr =
          opcode_decoder_run_fifo(fifo->video_buffer_read_ptr, write_ptr, &cycles_executed);

      cp_store_reg(&cp_fifo->CPReadPointer, read_ptr);
      retro_atomic_fetch_add_seq_cst_int(&cp_fifo->CPReadWriteDistance,
                                         -(int)(blocks * GATHER_PIPE_SIZE));
      if (write_ptr == fifo->video_buffer_read_ptr)
        cp_store_reg(&cp_fifo->SafeCPReadPointer, cp_load_reg(&cp_fifo->CPReadPointer));

      cp_set_status_from_gpu(command_processor);

      if (fifo_use_sync_gpu(fifo))
      {
        int old;
        cycles_executed = (u32)(int)(cycles_executed / fifo_gpu_overclock(fifo));
        old = retro_atomic_fetch_add_seq_cst_int(&fifo->sync_ticks, -(int)cycles_executed);
        if (old >= fifo_max_distance(fifo) &&
            old - (int)cycles_executed < fifo_max_distance(fifo))
        {
          fifo_sync_wakeup_set(fifo);
        }
      }

      /* Dual core, this must run in the loop: otherwise a swap or EFB access asked for stays
       * asked, and the CPU thread waits for it. */
      async_requests_pull();
    }

    /* the rest of the GPU's time skipped where the FIFO is empty */
    if (retro_atomic_load_seq_cst_int(&fifo->sync_ticks) > 0)
    {
      const int old = retro_atomic_exchange_int(&fifo->sync_ticks, 0);
      if (old >= fifo_max_distance(fifo))
        fifo_sync_wakeup_set(fifo);
    }

    /* more is unlikely soon: what was gathered is drawn, and the EFB copies the CPU reads are
     * renewed */
    vertex_manager_flush();
    fbm_refresh_peeks();
  }
}

void fifo_arm_gpu_loop(fifo_manager_t* fifo)
{
  gpu_loop_arm(&fifo->gpu_loop);
}

int fifo_run_gpu_loop(fifo_manager_t* fifo, s64 wedge_us)
{
  fifo->gpu_loop_interrupted = false;
  gpu_loop_run(&fifo->gpu_loop, fifo_gpu_loop_step, fifo, wedge_us);
  /* a field's end that came while the loop was interrupted or idle too long is kept for the
   * next run, which then finishes that field */
  if (fifo->gpu_loop_interrupted)
    return FIFO_GPU_LOOP_INTERRUPTED;
  if (gpu_loop_timed_out(&fifo->gpu_loop))
    return FIFO_GPU_LOOP_WEDGED;
  retro_atomic_store_release_int(&fifo->stop_gpu_loop_requested, 0);
  return FIFO_GPU_LOOP_FIELD;
}

/* The GPU has taken what is left in the FIFO, or cannot now */
static int fifo_taken_or_held(void* user)
{
  fifo_manager_t* const fifo = (fifo_manager_t*)user;
  command_processor_t* const command_processor = fifo->cp;
  const cp_fifo_t* const cp_fifo = &command_processor->fifo;
  return !cp_load_reg(&cp_fifo->CPReadWriteDistance) || !cp_load_reg(&cp_fifo->bFF_GPReadEnable) ||
         fifo_at_breakpoint(cp_fifo) || cp_is_interrupt_waiting(command_processor) ||
         !fifo_emu_running(fifo);
}

/* Blocks the loop was not told of yet */
static void fifo_signal_waiting_burst(fifo_manager_t* fifo)
{
  if (fifo->burst_waits)
  {
    fifo->burst_waits = false;
    gpu_loop_signal(&fifo->gpu_loop);
  }
}

void fifo_wait_for_gpu_to_take_fifo(fifo_manager_t* fifo)
{
  if (!fifo->is_dual_core || fifo->use_deterministic_gpu_thread ||
      fifo_use_sync_gpu(fifo))
    return;

  fifo_signal_waiting_burst(fifo);
  gpu_loop_wait_until(&fifo->gpu_loop, fifo_taken_or_held, fifo);
}

void fifo_flush_gpu(fifo_manager_t* fifo)
{
  if (!fifo->is_dual_core || fifo->use_deterministic_gpu_thread)
    return;

  fifo_signal_waiting_burst(fifo);
  gpu_loop_wait(&fifo->gpu_loop);
}

bool fifo_at_breakpoint(const cp_fifo_t* cp_fifo)
{
  return cp_load_reg(&cp_fifo->bFF_BPEnable) &&
         (cp_load_reg(&cp_fifo->CPReadPointer) == cp_load_reg(&cp_fifo->CPBreakpoint));
}

void fifo_run_gpu_burst(fifo_manager_t* fifo)
{
  if (fifo->is_dual_core && !fifo->use_deterministic_gpu_thread &&
      !fifo_use_sync_gpu(fifo) &&
      cp_load_reg(&fifo->cp->fifo.CPReadWriteDistance) < FIFO_BURST_SIGNAL_AT)
  {
    if (!fifo->burst_waits)
    {
      fifo->burst_waits = true;
      fifo->burst_slices = 0;
    }
    return;
  }
  fifo_run_gpu(fifo);
}

void fifo_run_gpu(fifo_manager_t* fifo)
{
  const bool is_dual_core = fifo->is_dual_core;

  fifo->burst_waits = false;

  /* wakes the GPU thread */
  if (is_dual_core && !fifo->use_deterministic_gpu_thread)
    gpu_loop_signal(&fifo->gpu_loop);

  /* wakes the sync GPU callback where it is suspended */
  if ((!is_dual_core || fifo->use_deterministic_gpu_thread || fifo_use_sync_gpu(fifo)) &&
      fifo->syncing_suspended)
  {
    fifo->syncing_suspended = false;
    ct_schedule_event(fifo->timing, GPU_TIME_SLOT_SIZE, fifo->event_sync_gpu,
                      GPU_TIME_SLOT_SIZE, CT_FROM_CPU);
  }
}

static int fifo_run_gpu_on_cpu(fifo_manager_t* fifo, int ticks)
{
  command_processor_t* const command_processor = fifo->cp;
  cp_fifo_t* const cp_fifo = &command_processor->fifo;
  bool reset_simd_state = false;
  int available_ticks = (int)(ticks * fifo_gpu_overclock(fifo)) +
                        retro_atomic_load_seq_cst_int(&fifo->sync_ticks);
  while (cp_load_reg(&cp_fifo->bFF_GPReadEnable) && cp_load_reg(&cp_fifo->CPReadWriteDistance) &&
         !fifo_at_breakpoint(cp_fifo) && available_ticks >= 0)
  {
    if (fifo->use_deterministic_gpu_thread)
    {
      fifo_read_data_on_cpu(fifo, cp_load_reg(&cp_fifo->CPReadPointer));
      gpu_loop_signal(&fifo->gpu_loop);
    }
    else
    {
      u32 cycles = 0;
      if (!reset_simd_state)
      {
        common_fpu_save_simd_state();
        common_fpu_load_default_simd_state();
        reset_simd_state = true;
      }
      fifo_read_data(fifo, cp_load_reg(&cp_fifo->CPReadPointer), 1);
      fifo->video_buffer_read_ptr =
          opcode_decoder_run_fifo(fifo->video_buffer_read_ptr, fifo_write_ptr(fifo), &cycles);
      available_ticks -= cycles;
    }

    if (cp_load_reg(&cp_fifo->CPReadPointer) == cp_load_reg(&cp_fifo->CPEnd))
      cp_store_reg(&cp_fifo->CPReadPointer, cp_load_reg(&cp_fifo->CPBase));
    else
      retro_atomic_fetch_add_int(&cp_fifo->CPReadPointer, GATHER_PIPE_SIZE);

    retro_atomic_fetch_sub_int(&cp_fifo->CPReadWriteDistance, GATHER_PIPE_SIZE);
  }

  cp_set_status_from_gpu(command_processor);

  if (reset_simd_state)
    common_fpu_load_simd_state();

  /* nothing more to do: the ticks left go */
  retro_atomic_store_release_int(&fifo->sync_ticks, MIN(available_ticks, 0));

  /* the GPU is idle: the callback is dropped */
  if (available_ticks >= 0)
    return -1;

  /* at least GPU_TIME_SLOT_SIZE cycles */
  return -available_ticks + GPU_TIME_SLOT_SIZE;
}

void fifo_update_deterministic_gpu_thread(fifo_manager_t* fifo, bool is_dual_core)
{
  /* Paused, or not running yet, so it can change. Auto followed determinism, which only a
   * movie wanted. */
  const bool gpu_thread = main_gpu_is_deterministic() && is_dual_core;

  fifo->is_dual_core = is_dual_core;

  if (fifo->use_deterministic_gpu_thread != gpu_thread)
  {
    fifo->use_deterministic_gpu_thread = gpu_thread;
    if (gpu_thread)
    {
      /* not kept up in non-deterministic mode */
      fifo->video_buffer_pp_read_ptr = fifo->video_buffer_read_ptr;
      fifo_set_seen_ptr(fifo, fifo->video_buffer_read_ptr);
      opcode_decoder_start_preprocessing();
    }
  }
}

/* Sync GPU: the emulated CPU-GPU distance, called by the CPU thread every so often. May wake
 * the GPU, or have the CPU wait for it. @ticks: the CPU's time gone. Returns when to be called
 * next. */
static int fifo_wait_for_gpu_thread(fifo_manager_t* fifo, int ticks)
{
  const int old = retro_atomic_fetch_add_seq_cst_int(&fifo->sync_ticks, ticks);
  const int now = old + ticks;

  /* the GPU is idle: no more polling */
  if (old >= 0 && gpu_loop_caught_up(&fifo->gpu_loop))
    return -1;

  /* wakes the GPU */
  if (old < fifo_min_distance(fifo) && now >= fifo_min_distance(fifo))
    fifo_run_gpu(fifo);

  /* the GPU still asleep: longer */
  if (now < fifo_min_distance(fifo))
    return GPU_TIME_SLOT_SIZE + fifo_min_distance(fifo) - now;

  /* waits for the GPU */
  if (now >= fifo_max_distance(fifo))
    fifo_sync_wakeup_wait(fifo);

  return GPU_TIME_SLOT_SIZE;
}

static void fifo_sync_gpu_callback(core_system_t* system, u64 ticks, s64 cycles_late)
{
  fifo_manager_t* const fifo = core_system_fifo(system);
  int next = -1;

  ticks += cycles_late;
  if (!fifo->is_dual_core || fifo->use_deterministic_gpu_thread)
    next = fifo_run_gpu_on_cpu(fifo, (int)ticks);
  else if (fifo_use_sync_gpu(fifo))
    next = fifo_wait_for_gpu_thread(fifo, (int)ticks);

  fifo->syncing_suspended = next < 0;
  if (!fifo->syncing_suspended)
    ct_schedule_event(fifo->timing, next, fifo->event_sync_gpu, next, CT_FROM_CPU);
}

void fifo_sync_gpu_for_register_access(fifo_manager_t* fifo)
{
  fifo_sync_gpu(fifo, true);

  if (!fifo->is_dual_core || fifo->use_deterministic_gpu_thread)
    fifo_run_gpu_on_cpu(fifo, GPU_TIME_SLOT_SIZE);
  else if (fifo_use_sync_gpu(fifo))
    fifo_wait_for_gpu_thread(fifo, GPU_TIME_SLOT_SIZE);
}

/* Starts the GPU-CPU syncing: the deterministic way to start the GPU thread */
void fifo_prepare(fifo_manager_t* fifo)
{
  fifo->event_sync_gpu =
      ct_register_event(fifo->timing, "SyncGPUCallback", fifo_sync_gpu_callback);
  fifo->syncing_suspended = true;
}
