/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_THREAD_H
#define COMMON_THREAD_H

#include <stddef.h>

#include <boolean.h>
#include <rthreads/rthreads.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The host's id of the calling thread where it has one cheaply (Windows, macOS); 0 elsewhere */
int common_current_thread_id(void);

void common_set_current_thread_name(const char *name);

void common_lower_current_thread_priority(void);

/* A thread running entry(data) that nobody joins; false where none could be made */
bool common_start_detached_thread(void (*entry)(void *), void *data);

/* Joins *thread, if there is one, and forgets it */
void common_join_thread(sthread_t **thread);

#ifdef __cplusplus
}
#endif

#endif
