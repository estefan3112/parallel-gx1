// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/CoreTiming.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

#include "VideoCommon/Fifo.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoEvents.h"

#define MAX_SLICE_LENGTH 20000

static void ct_empty_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
}

/* the queued events the timing starts with room for: the hardware's, a few each */
#define CORE_TIMING_FIRST_EVENTS 64

void ct_construct(core_timing_t* ct, Core::System* system)
{
  memset(&ct->globals, 0, sizeof(ct->globals));
  ct->system = system;
  ct->downcount = NULL;
  ct->num_event_types = 0;
  ct->event_queue = NULL;
  ct->num_events = 0;
  ct->event_capacity = 0;
  ct->event_fifo_id = 0;
  mpsc_stack_init(&ct->ts_queue);
  ct->ts_pool = NULL;
  ct->last_oc_factor = 0.0f;
  ct->idled_cycles = 0;
  ct->fake_dec_start_value = 0;
  ct->fake_dec_start_ticks = 0;
  ct->is_global_timer_sane = false;
  ct->dispatch_time = 0;
  ct->ev_lost = NULL;
  ct->config_oc_factor = 1.0f;
  ct->config_oc_inv_factor = 1.0f;
  ct->config_sync_on_skip_idle = false;
}

void ct_attach(core_timing_t* ct, int* downcount)
{
  ct->downcount = downcount;
}

void ct_destroy(core_timing_t* ct)
{
  mpsc_stack_node_t* node = mpsc_stack_drain(&ct->ts_queue);
  while (node)
  {
    mpsc_stack_node_t* const next = node->next;
    object_pool_free(node);
    node = next;
  }
  object_pool_destroy(ct->ts_pool);
  free(ct->event_queue);
}

/* Earlier: sooner, or as soon and queued first. */
static bool ct_event_before(const ct_event_t* a, const ct_event_t* b)
{
  return a->time < b->time || (a->time == b->time && a->fifo_order < b->fifo_order);
}

static bool ct_reserve_events(core_timing_t* ct, u32 count)
{
  u32 capacity;
  ct_event_t* grown;
  if (count <= ct->event_capacity)
    return true;
  capacity = ct->event_capacity ? ct->event_capacity : CORE_TIMING_FIRST_EVENTS;
  while (capacity < count)
    capacity *= 2;
  grown = (ct_event_t*)realloc(ct->event_queue, capacity * sizeof(ct_event_t));
  if (!grown)
    return false;
  ct->event_queue = grown;
  ct->event_capacity = capacity;
  return true;
}

/* Up from the end to where it is no earlier than its parent. */
static void ct_push_event(core_timing_t* ct, const ct_event_t* ev)
{
  ct_event_t* queue;
  u32 i;
  if (!ct_reserve_events(ct, ct->num_events + 1))
  {
    ERROR_LOG(POWERPC, "Lost a \"%s\" event: out of memory", ev->type->name);
    return;
  }
  queue = ct->event_queue;
  i = ct->num_events++;
  while (i > 0)
  {
    const u32 parent = (i - 1) / 2;
    if (!ct_event_before(ev, &queue[parent]))
      break;
    queue[i] = queue[parent];
    i = parent;
  }
  queue[i] = *ev;
}

/* From @i down, @ev to where no child is earlier */
static void ct_sift_down(ct_event_t* queue, u32 count, u32 i, const ct_event_t* ev)
{
  for (;;)
  {
    u32 child = 2 * i + 1;
    if (child >= count)
      break;
    if (child + 1 < count && ct_event_before(&queue[child + 1], &queue[child]))
      child++;
    if (!ct_event_before(&queue[child], ev))
      break;
    queue[i] = queue[child];
    i = child;
  }
  queue[i] = *ev;
}

/* The earliest out: the last goes down from the top. */
static void ct_pop_event(core_timing_t* ct)
{
  ct_event_t last;
  if (--ct->num_events == 0)
    return;
  last = ct->event_queue[ct->num_events];
  ct_sift_down(ct->event_queue, ct->num_events, 0, &last);
}

/* The heap order, from any: each parent down from the last. */
static void ct_make_heap(core_timing_t* ct)
{
  u32 start = ct->num_events / 2;
  while (start-- > 0)
  {
    const ct_event_t ev = ct->event_queue[start];
    ct_sift_down(ct->event_queue, ct->num_events, start, &ev);
  }
}

static ct_event_type_t* ct_find_event_type(core_timing_t* ct, const char* name)
{
  u32 i;
  for (i = 0; i < ct->num_event_types; i++)
  {
    if (strcmp(ct->event_types[i].name, name) == 0)
      return &ct->event_types[i];
  }
  return NULL;
}

static int ct_downcount_to_cycles(const core_timing_t* ct, int downcount)
{
  return (int)(downcount * ct->globals.last_OC_factor_inverted);
}

static int ct_cycles_to_downcount(const core_timing_t* ct, int cycles)
{
  return (int)(cycles * ct->last_oc_factor);
}

ct_event_type_t* ct_register_event(core_timing_t* ct, const char* name, ct_callback_t callback)
{
  ct_event_type_t* event_type;
  ASSERT_MSG(POWERPC, !ct_find_event_type(ct, name),
             "CoreTiming Event \"%s\" is already registered. Events should only be registered "
             "during Init to avoid breaking save states.",
             name);
  ASSERT_MSG(POWERPC, strlen(name) < CORE_TIMING_NAME_SIZE,
             "CoreTiming Event \"%s\": name too long", name);
  ASSERT_MSG(POWERPC, ct->num_event_types < CORE_TIMING_MAX_EVENT_TYPES,
             "Too many CoreTiming Events");
  if (ct->num_event_types == CORE_TIMING_MAX_EVENT_TYPES)
    return ct->ev_lost;
  event_type = &ct->event_types[ct->num_event_types++];
  event_type->callback = callback;
  strncpy(event_type->name, name, CORE_TIMING_NAME_SIZE - 1);
  event_type->name[CORE_TIMING_NAME_SIZE - 1] = '\0';
  return event_type;
}

static void ct_refresh_config(core_timing_t* ct)
{
  ct->config_oc_factor =
      (config_get_bool(&Config::MAIN_OVERCLOCK_ENABLE) ? config_get_float(&Config::MAIN_OVERCLOCK) :
                                                         1.0f) *
      (config_get_bool(&Config::MAIN_VI_OVERCLOCK_ENABLE) ?
           config_get_float(&Config::MAIN_VI_OVERCLOCK) :
           1.0f);
  ct->config_oc_inv_factor = 1.0f / ct->config_oc_factor;
  ct->config_sync_on_skip_idle = config_get_bool(&Config::MAIN_SYNC_ON_SKIP_IDLE);
}

static void ct_config_changed(void* user)
{
  ct_refresh_config((core_timing_t*)user);
}

void ct_init(core_timing_t* ct)
{
  *ct->downcount = ct_cycles_to_downcount(ct, MAX_SLICE_LENGTH);
  ct->globals.slice_length = MAX_SLICE_LENGTH;
  ct->globals.global_timer = 0;
  ct->idled_cycles = 0;

  ct->is_global_timer_sane = true;

  ct->event_fifo_id = 0;
  ct->num_events = 0;
  ct_reserve_events(ct, CORE_TIMING_FIRST_EVENTS);
  if (!ct->ts_pool)
    ct->ts_pool = object_pool_create(sizeof(ct_thread_safe_event_t), 64);
  ct->ev_lost = ct_register_event(ct, "_lost_event", ct_empty_callback);

  ct->registered_config_callback_id =
      CPUThreadConfigCallback::AddConfigChangedCallback(ct_config_changed, ct);
  ct_refresh_config(ct);

  ct->last_oc_factor = ct->config_oc_factor;
  ct->globals.last_OC_factor_inverted = ct->config_oc_inv_factor;
}

void ct_shutdown(core_timing_t* ct)
{
  ct_move_events(ct);
  /* the pending events cleared, then the types */
  ct->num_events = 0;
  ct->num_event_types = 0;
  CPUThreadConfigCallback::RemoveConfigChangedCallback(ct->registered_config_callback_id);
}

void ct_do_state(core_timing_t* ct, pointer_wrap_t* p)
{
  u32 count;
  u32 i;

  POINTER_WRAP_DO(p, ct->globals.slice_length);
  POINTER_WRAP_DO(p, ct->globals.global_timer);
  POINTER_WRAP_DO(p, ct->idled_cycles);
  POINTER_WRAP_DO(p, ct->fake_dec_start_value);
  POINTER_WRAP_DO(p, ct->fake_dec_start_ticks);
  POINTER_WRAP_DO(p, ct->globals.fake_TB_start_value);
  POINTER_WRAP_DO(p, ct->globals.fake_TB_start_ticks);
  POINTER_WRAP_DO(p, ct->last_oc_factor);
  ct->globals.last_OC_factor_inverted = 1.0f / ct->last_oc_factor;
  POINTER_WRAP_DO(p, ct->event_fifo_id);

  pointer_wrap_do_marker(p, "CoreTimingData");

  ct_move_events(ct);
  count = ct->num_events;
  POINTER_WRAP_DO(p, count);
  if (pointer_wrap_is_read(p) && !ct_reserve_events(ct, count))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  ct->num_events = count;
  for (i = 0; i < count; i++)
  {
    ct_event_t* const ev = &ct->event_queue[i];
    char name[CORE_TIMING_NAME_SIZE];
    u32 name_len = pointer_wrap_is_read(p) ? 0 : (u32)strlen(ev->type->name);
    POINTER_WRAP_DO(p, ev->time);
    POINTER_WRAP_DO(p, ev->fifo_order);
    POINTER_WRAP_DO(p, ev->userdata);
    POINTER_WRAP_DO(p, name_len);
    if (!pointer_wrap_is_read(p))
    {
      pointer_wrap_do(p, ev->type->name, name_len);
      continue;
    }
    if (name_len >= CORE_TIMING_NAME_SIZE)
    {
      (void)pointer_wrap_do_external(p, &name_len);
      ev->type = ct->ev_lost;
      WARN_LOG(POWERPC, "Lost event from savestate: its type's name is too long");
      continue;
    }
    pointer_wrap_do(p, name, name_len);
    name[name_len] = '\0';
    ev->type = ct_find_event_type(ct, name);
    if (!ev->type)
    {
      WARN_LOG(POWERPC,
               "Lost event from savestate because its type, \"%s\", has not been registered.",
               name);
      ev->type = ct->ev_lost;
    }
  }
  pointer_wrap_do_marker(p, "CoreTimingEvents");

  if (pointer_wrap_is_read(p))
    ct_make_heap(ct);
}

void ct_schedule_event(core_timing_t* ct, s64 cycles_into_future, ct_event_type_t* event_type,
                       u64 userdata, ct_from_t from)
{
  bool from_cpu_thread;

  ASSERT_MSG(POWERPC, event_type, "Event type is nullptr, will crash now.");

  if (from == CT_FROM_ANY)
  {
    from_cpu_thread = Core::IsCPUThread();
  }
  else
  {
    from_cpu_thread = from == CT_FROM_CPU;
    ASSERT_MSG(POWERPC, from_cpu_thread == Core::IsCPUThread(),
               "A \"%s\" event was scheduled from the wrong thread (%s)", event_type->name,
               from_cpu_thread ? "CPU" : "non-CPU");
  }

  if (from_cpu_thread)
  {
    ct_event_t ev;
    ev.time = ct_ticks(ct) + cycles_into_future;
    ev.fifo_order = ct->event_fifo_id++;
    ev.userdata = userdata;
    ev.type = event_type;

    if (!ct->is_global_timer_sane)
      ct_force_exception_check(ct, cycles_into_future);

    ct_push_event(ct, &ev);
  }
  else
  {
    ct_thread_safe_event_t* const node =
        (ct_thread_safe_event_t*)object_pool_alloc(ct->ts_pool, sizeof(ct_thread_safe_event_t));
    if (!node)
    {
      ERROR_LOG(POWERPC, "Lost a \"%s\" event: out of memory", event_type->name);
      return;
    }
    node->link.next = NULL;
    node->event.time = cycles_into_future;
    node->event.fifo_order = 0;
    node->event.userdata = userdata;
    node->event.type = event_type;
    mpsc_stack_push(&ct->ts_queue, &node->link);
  }
}

void ct_remove_event(core_timing_t* ct, ct_event_type_t* event_type)
{
  u32 i, kept = 0;
  for (i = 0; i < ct->num_events; i++)
  {
    if (ct->event_queue[i].type != event_type)
      ct->event_queue[kept++] = ct->event_queue[i];
  }

  if (kept != ct->num_events)
  {
    ct->num_events = kept;
    ct_make_heap(ct);
  }
}

void ct_remove_all_events(core_timing_t* ct, ct_event_type_t* event_type)
{
  ct_move_events(ct);
  ct_remove_event(ct, event_type);
}

void ct_force_exception_check(core_timing_t* ct, s64 cycles)
{
  if (cycles < 0)
    cycles = 0;
  if (ct_downcount_to_cycles(ct, *ct->downcount) > cycles)
  {
    ct->globals.slice_length -= ct_downcount_to_cycles(ct, *ct->downcount) - (int)cycles;
    *ct->downcount = ct_cycles_to_downcount(ct, (int)cycles);
  }
}

void ct_move_events(core_timing_t* ct)
{
  mpsc_stack_node_t* node;

  if (mpsc_stack_empty(&ct->ts_queue))
    return;

  node = mpsc_stack_reverse(mpsc_stack_drain(&ct->ts_queue));
  while (node)
  {
    ct_thread_safe_event_t* const ts_event = (ct_thread_safe_event_t*)node;
    ct_event_t ev = ts_event->event;
    node = node->next;
    object_pool_free(ts_event);

    ev.fifo_order = ct->event_fifo_id++;
    ev.time += ct->globals.global_timer;
    ct_push_event(ct, &ev);
  }
}

void ct_advance(core_timing_t* ct)
{
  Core::System& system = *ct->system;
  power_pc_t* const power_pc = system.GetPowerPC();
  int cycles_executed;

  CPUThreadConfigCallback::CheckForConfigChanges();

  /* what went into the FIFO a block at a time without the GPU being told */
  fifo_signal_burst(&system.GetFifo());

  ct_move_events(ct);

  cycles_executed = ct->globals.slice_length - ct_downcount_to_cycles(ct, *ct->downcount);
  ct->globals.global_timer += cycles_executed;
  ct->last_oc_factor = ct->config_oc_factor;
  ct->globals.last_OC_factor_inverted = ct->config_oc_inv_factor;
  ct->globals.slice_length = MAX_SLICE_LENGTH;

  ct->is_global_timer_sane = true;

  while (ct->num_events && ct->event_queue[0].time <= ct->globals.global_timer)
  {
    const ct_event_t evt = ct->event_queue[0];
    ct_pop_event(ct);
    ct->dispatch_time = (u64)evt.time;
    evt.type->callback(system, evt.userdata, ct->globals.global_timer - evt.time);
  }

  ct->is_global_timer_sane = false;

  if (ct->num_events)
  {
    const s64 until = ct->event_queue[0].time - ct->globals.global_timer;
    ct->globals.slice_length = (int)(until < MAX_SLICE_LENGTH ? until : MAX_SLICE_LENGTH);
  }

  *ct->downcount = ct_cycles_to_downcount(ct, ct->globals.slice_length);

  ppc_check_external_exceptions(power_pc);
}

void ct_adjust_event_queue_times(core_timing_t* ct, u32 new_ppc_clock, u32 old_ppc_clock)
{
  const s64 ticks = ct->globals.global_timer;
  u32 i;
  for (i = 0; i < ct->num_events; i++)
  {
    ct_event_t* const ev = &ct->event_queue[i];
    const s64 ev_ticks = (ev->time - ticks) * new_ppc_clock / old_ppc_clock;
    ev->time = ticks + ev_ticks;
  }
}

void ct_idle(core_timing_t* ct)
{
  Core::System& system = *ct->system;
  PowerPC::PowerPCState& ppc_state = system.GetPPCState();

  if (ct->config_sync_on_skip_idle)
    fifo_flush_gpu(&system.GetFifo());

  PowerPC::UpdatePerformanceMonitor(ppc_state.downcount, 0, 0, ppc_state);
  ct->idled_cycles += ct_downcount_to_cycles(ct, ppc_state.downcount);
  ppc_state.downcount = 0;
}

void ct_global_advance(void)
{
  ct_advance(&Core::System::GetInstance().GetCoreTiming());
}

void ct_global_idle(void)
{
  ct_idle(&Core::System::GetInstance().GetCoreTiming());
}
