/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLREFERENCE_CONTROLREFERENCEC_H
#define INPUTCOMMON_CONTROLREFERENCE_CONTROLREFERENCEC_H

#include <stddef.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "InputCommon/ControlReference/ExpressionParser.h"

RETRO_BEGIN_DECLS

/* What a control of an emulated controller is mapped to: an expression, bound to devices and
 * controls by control_ref_update. An input reads its bound controls; an output sets them. The
 * binding is replaced whole, so a thread reading the old one is never disturbed. */

enum control_ref_kind
{
   CONTROL_REF_INPUT,
   CONTROL_REF_OUTPUT
};

typedef struct control_ref
{
   retro_atomic_ptr_t binding;
   retro_atomic_int_t has_expression;
   /* The range as the bits of a double, 1.0 until set */
   retro_atomic_64_t range_bits;
   enum control_ref_kind kind;
} control_ref_t;

/* Whether this thread's inputs read their controls; per thread, on until turned off */
void control_ref_set_input_gate(bool enable);
bool control_ref_get_input_gate(void);

void control_ref_init(control_ref_t *ref, enum control_ref_kind kind);
void control_ref_deinit(control_ref_t *ref);

/* An input's value, or, for an output, 0 once its controls are set to state */
ControlState control_ref_state(control_ref_t *ref, ControlState state);
int control_ref_bound_count(const control_ref_t *ref);
/* Binds the expression to the devices in env. Builds a new binding and swaps it in. */
void control_ref_update(control_ref_t *ref, expr_env_t *env);
/* A malloc'd copy of the expression for the caller to free, null when there is none */
char *control_ref_copy_expression(const control_ref_t *ref);
/* Whether there is an expression at all, without copying it */
bool control_ref_has_expression(const control_ref_t *ref);
/* The expression is length characters, not terminated */
void control_ref_set_expression(control_ref_t *ref, const char *expr, size_t length);
ControlState control_ref_get_range(const control_ref_t *ref);
void control_ref_set_range(control_ref_t *ref, ControlState range);

RETRO_END_DECLS

#endif
