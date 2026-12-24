/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLREFERENCE_EXPRESSIONPARSER_H
#define INPUTCOMMON_CONTROLREFERENCE_EXPRESSIONPARSER_H

#include <stddef.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "InputCommon/ControllerInterface/CoreDeviceC.h"

RETRO_BEGIN_DECLS

/* A control's mapping expression: controls, variables, literals, operators and functions, parsed
 * into a tree of nodes that reads the controls bound to it or sets them. */

/* A parsed expression; the receiver of one owns it */
typedef struct expr expr_t;

enum expr_parse_status
{
   EXPR_PARSE_SUCCESSFUL,
   /* The expression could still work in this case (be valid and return a value) */
   EXPR_PARSE_SYNTAX_ERROR,
   /* Will return the default value */
   EXPR_PARSE_EMPTY_EXPRESSION
};

/* What a parse made: the expression it parsed into, null when there is none. Only a parse of a
 * whole expression gives one with an error: the bareword fallback. */
typedef struct expr_parse_result
{
   enum expr_parse_status status;
   expr_t *expr;
} expr_parse_result_t;

/* The expression is length characters, not terminated */
expr_parse_result_t expr_parse(const char *str, size_t length);

/* A variable of a controller's expressions: its name and value. Freed when neither the
 * controller's table nor a bound expression holds it any more; an expression being read by
 * another thread holds the variable it reads. */
typedef struct expr_variable
{
   retro_atomic_int_t refs;
   ControlState value;
   char *name;
} expr_variable_t;

/* One holder less: the last one frees the variable. */
void expr_variable_release(expr_variable_t *variable);

/* The variables of a controller's expressions, found by name; the table holds each of them.
 * All zeroes is an empty table. */
typedef struct expr_variables
{
   expr_variable_t **items;
   size_t count;
   size_t cap;
} expr_variables_t;

/* The table lets go of its variables, and is left empty. */
void expr_variables_free(expr_variables_t *variables);

/* What expressions are bound to: the controller's default device and its variables */
typedef struct expr_env
{
   const ciface_device_qualifier_t *default_device;
   expr_variables_t *variables;
} expr_env_t;

/* Lets go of the variables no expression holds any more. */
void expr_env_clean_unused_variables(expr_env_t *env);

ControlState expr_get_value(expr_t *expr);
void expr_set_value(expr_t *expr, ControlState state);
int expr_count_num_controls(const expr_t *expr);
/* Binds the expression's controls and variables to those of env */
void expr_update_references(expr_t *expr, expr_env_t *env);
/* Frees the expression; null is none */
void expr_free(expr_t *expr);

RETRO_END_DECLS

#endif
