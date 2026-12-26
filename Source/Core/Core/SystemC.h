/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_SYSTEM_C_H
#define CORE_SYSTEM_C_H

#if defined(__MINGW32__)
/* __MINGW_PRINTF_FORMAT */
#include <stdio.h>
#endif

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* The emulated console */
typedef struct core_system core_system_t;

struct audio_interface;
struct boot_parameters;
struct command_processor;
struct core_timing;
struct cpu_manager;
struct dsp_interface;
struct dvd_interface;
struct dvd_thread;
struct exi;
struct fifo_manager;
struct fifo_player;
struct geometry_shader_manager;
struct gp_fifo;
struct hsp;
struct infinity_base;
struct interpreter;
struct ios_kernel;
struct jit_interface;
struct memory_interface;
struct memory_manager;
struct mmu;
struct pixel_engine;
struct pixel_shader_manager;
struct power_pc;
struct processor_interface;
struct serial_interface;
struct sky_portal;
struct sram;
struct symbol_db;
struct system_timers;
struct usb_scan;
struct vertex_shader_manager;
struct video_interface;
struct wii_ipc;
struct xf_state;

/* The one there is, from core_system_create to core_system_destroy: the frontend's thread calls
 * these as it starts and ends the core */
core_system_t *core_system_instance(void);
void core_system_create(void);
void core_system_destroy(void);

/* Its parts */
struct memory_manager *core_system_memory(core_system_t *system);
struct memory_interface *core_system_memory_interface(core_system_t *system);
struct core_timing *core_system_timing(core_system_t *system);
struct cpu_manager *core_system_cpu(core_system_t *system);
struct system_timers *core_system_timers(core_system_t *system);
struct dvd_interface *core_system_dvd_interface(core_system_t *system);
struct dvd_thread *core_system_dvd_thread(core_system_t *system);
struct exi *core_system_exi(core_system_t *system);
struct hsp *core_system_hsp(core_system_t *system);
struct sram *core_system_sram(core_system_t *system);
struct processor_interface *core_system_processor_interface(core_system_t *system);
struct audio_interface *core_system_audio_interface(core_system_t *system);
struct command_processor *core_system_command_processor(core_system_t *system);
struct dsp_interface *core_system_dsp(core_system_t *system);
struct fifo_manager *core_system_fifo(core_system_t *system);
struct fifo_player *core_system_fifo_player(core_system_t *system);
struct gp_fifo *core_system_gp_fifo(core_system_t *system);
struct pixel_engine *core_system_pixel_engine(core_system_t *system);
struct video_interface *core_system_video_interface(core_system_t *system);
struct serial_interface *core_system_serial_interface(core_system_t *system);
struct wii_ipc *core_system_wii_ipc(core_system_t *system);
struct power_pc *core_system_ppc(core_system_t *system);
/* What the CPU's addresses are called */
struct symbol_db *core_system_ppc_symbols(core_system_t *system);
struct mmu *core_system_mmu(core_system_t *system);
struct interpreter *core_system_interpreter(core_system_t *system);
struct jit_interface *core_system_jit_interface(core_system_t *system);
struct pixel_shader_manager *core_system_pixel_shader_manager(core_system_t *system);
struct vertex_shader_manager *core_system_vertex_shader_manager(core_system_t *system);
struct geometry_shader_manager *core_system_geometry_shader_manager(core_system_t *system);
struct xf_state *core_system_xf_state(core_system_t *system);
struct usb_scan *core_system_usb_scan(core_system_t *system);
struct sky_portal *core_system_skylander_portal(core_system_t *system);
struct infinity_base *core_system_infinity_base(core_system_t *system);
/* The running IOS, NULL when there is none */
struct ios_kernel *core_system_ios(const core_system_t *system);
/* Takes the kernel, NULL for none, and frees the one before after that */
void core_system_set_ios(core_system_t *system, struct ios_kernel *ios);

/* What the emulated console is */
bool core_system_is_wii(void);
bool core_system_is_triforce(void);
bool core_system_is_mios(void);
void core_system_set_is_wii(bool is_wii);
void core_system_set_is_triforce(bool is_triforce);
void core_system_set_is_mios(bool is_mios);
/* The settings a system takes when it starts */
void core_system_initialize(void);
/* Of those, whether the CPU has a thread of its own, whether the MMU is emulated, whether the CPU
 * stops at a panic alert, and the MEM1 size the game asks for */
bool core_system_is_dual_core(const core_system_t *system);
bool core_system_is_mmu_enabled(const core_system_t *system);
bool core_system_is_pause_on_panic(const core_system_t *system);
u32 core_system_simulated_memory_size(const core_system_t *system);

/* Gets the core ready to run boot, which it takes, on the emulation thread */
bool core_init(struct boot_parameters *boot);
/* Whether the caller is the CPU thread */
bool core_is_cpu_thread(void);
/* Whether it runs or is paused, and whether nothing is set up */
bool core_is_running(core_system_t *system);
bool core_is_uninitialized(core_system_t *system);
/* Whether it is being shut down */
bool core_is_stopping(core_system_t *system);
/* Has the CPU thread run it, and waits until it did; runs it right here where there is no CPU
 * thread. Never on a thread the CPU thread waits for. */
void core_run_on_cpu_thread(core_system_t *system, void (*run)(void *context), void *context);
/* Emulation reached a title the emulator boots itself */
void core_on_title_directly_booted(core_system_t *system);
/* ES changed the title, which comes to the former as well */
void core_on_es_title_changed(core_system_t *system);

/* The CPU thread, at a field's boundary: its audio is sealed, and in dual core the CPU waits until
 * the frontend wants the next */
void core_on_new_field(core_system_t *system);
/* The frame gate (dual core), where the CPU thread parks until the frontend wants the next field,
 * or it is asked to stop. Whether it left the gate without, and owes a wait. */
void core_frame_gate_wait(core_system_t *system, bool leave_for_jobs);
bool core_frame_gate_owed(void);
/* Any thread that asks the CPU thread to stop: wakes it from the gate */
void core_frame_gate_kick(void);
/* Single core: running, for one field */
void core_step_frame(core_system_t *system);
/* The CPU thread, before the controllers are polled: whether they are, as the frontend's window has
 * the focus */
void core_update_input_gate(bool require_focus, bool require_full_focus);
/* Any thread: whether a FIFO log plays, whose video mode is made up (vi_fake_update) */
bool core_has_fake_video_mode(core_system_t *system);

/* Logs a message meant for the user; the core draws nothing over the game */
void core_display_message(const char *format, ...) DOLPHIN_PRINTF_ATTR(1, 2);

RETRO_END_DECLS

#endif
