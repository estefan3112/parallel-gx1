/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLREFERENCE_FUNCTIONEXPRESSION_H
#define INPUTCOMMON_CONTROLREFERENCE_FUNCTIONEXPRESSION_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/ControlReference/ExpressionParser.h"

RETRO_BEGIN_DECLS

/* The expression nodes the parser and the functions share */

#define EXPR_CONDITION_THRESHOLD 0.5

/* The node an expression is, which its calls branch on */
enum expr_kind
{
   EXPR_CONTROL,
   EXPR_BINARY,
   EXPR_COMPOUND_ASSIGNMENT,
   EXPR_LITERAL,
   EXPR_VARIABLE,
   EXPR_HOTKEY,
   EXPR_COALESCE,
   EXPR_FUNCTION
};

struct expr
{
   uint8_t kind;
};

/* The node to set: an expression's own for an assignment, a comma or a conditional, otherwise the
 * expression itself; side effects on the way happen. */
expr_t *expr_get_lvalue(expr_t *expr);

enum expr_function_kind
{
   EXPR_FUNCTION_TOGGLE,
   EXPR_FUNCTION_NOT,
   EXPR_FUNCTION_ABS,
   EXPR_FUNCTION_SIN,
   EXPR_FUNCTION_COS,
   EXPR_FUNCTION_TAN,
   EXPR_FUNCTION_ASIN,
   EXPR_FUNCTION_ACOS,
   EXPR_FUNCTION_ATAN,
   EXPR_FUNCTION_ATAN2,
   EXPR_FUNCTION_SQRT,
   EXPR_FUNCTION_POW,
   EXPR_FUNCTION_MIN,
   EXPR_FUNCTION_MAX,
   EXPR_FUNCTION_CLAMP,
   EXPR_FUNCTION_TIMER,
   EXPR_FUNCTION_IF,
   EXPR_FUNCTION_UNARY_MINUS,
   EXPR_FUNCTION_UNARY_PLUS,
   EXPR_FUNCTION_DEADZONE,
   EXPR_FUNCTION_SMOOTH,
   EXPR_FUNCTION_HOLD,
   EXPR_FUNCTION_TAP,
   EXPR_FUNCTION_RELATIVE,
   EXPR_FUNCTION_PULSE
};

/* A function of its arguments, with the state the stateful ones keep between reads */
typedef struct expr_function
{
   expr_t base; /* first: an expr_t casts back to it */
   uint8_t function_kind;
   bool released;
   bool state;
   uint32_t taps;
   uint32_t arg_count;
   uint32_t arg_cap;
   /* The arguments, which the function owns */
   expr_t **args;
   ControlState value;
   /* A start, a last update or a release, on the core's clock in microseconds */
   int64_t time;
} expr_function_t;

/* The function of that name, len characters, which the caller owns; null for none. */
expr_function_t *expr_function_make(const char *name, size_t len);
/* The function takes the argument, behind those it has; false when out of memory, the argument
 * freed. */
bool expr_function_add_argument(expr_function_t *function, expr_t *arg);
/* Whether the function was given the arguments it takes */
bool expr_function_validate_arguments(const expr_function_t *function);
ControlState expr_function_get_value(expr_function_t *function);
void expr_function_set_value(expr_function_t *function, ControlState value);
expr_t *expr_function_get_lvalue(expr_function_t *function);
int expr_function_count_num_controls(const expr_function_t *function);
void expr_function_update_references(expr_function_t *function, expr_env_t *env);
/* Frees the function and its arguments */
void expr_function_free(expr_function_t *function);

RETRO_END_DECLS

#endif
