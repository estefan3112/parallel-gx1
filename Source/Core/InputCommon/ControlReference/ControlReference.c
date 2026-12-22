/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ControlReference/ControlReferenceC.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Quiesce.h"

#if defined(_MSC_VER)
#define CONTROL_REF_THREAD_LOCAL __declspec(thread)
#else
#define CONTROL_REF_THREAD_LOCAL __thread
#endif

/* Off where this thread's inputs read as released; per thread */
static CONTROL_REF_THREAD_LOCAL int s_input_gate_closed;

void control_ref_set_input_gate(bool enable)
{
   s_input_gate_closed = !enable;
}

bool control_ref_get_input_gate(void)
{
   return !s_input_gate_closed;
}

/* An expression with what it was parsed into, in one block. Never changed once published. */
typedef struct binding
{
   quiesce_node_t node; /* first: the free callback casts it back */
   /* Owned, null when there is none */
   expr_t *parsed;
   size_t expression_length;
   char expression[1]; /* terminated, allocated to fit */
} binding_t;

/* Null when out of memory */
static binding_t *new_binding(const char *expr, size_t length)
{
   binding_t *const b = (binding_t *)malloc(offsetof(binding_t, expression) + length + 1);
   if (!b)
      return NULL;
   memset(&b->node, 0, sizeof(b->node));
   memcpy(b->expression, expr, length);
   b->expression[length] = '\0';
   b->expression_length = length;
   b->parsed = expr_parse(b->expression, length).expr;
   return b;
}

static void delete_binding(binding_t *binding)
{
   if (!binding)
      return;
   expr_free(binding->parsed);
   free(binding);
}

static void free_binding(quiesce_node_t *node)
{
   delete_binding((binding_t *)node);
}

/* Only inside the input quiesce */
static binding_t *peek_binding(const control_ref_t *ref)
{
   return (binding_t *)retro_atomic_load_acquire_ptr((retro_atomic_ptr_t *)&ref->binding);
}

void control_ref_init(control_ref_t *ref, enum control_ref_kind kind)
{
   memset(ref, 0, sizeof(*ref));
   ref->kind = kind;
   control_ref_set_range(ref, 1.0);
}

void control_ref_deinit(control_ref_t *ref)
{
   delete_binding((binding_t *)retro_atomic_exchange_ptr(&ref->binding, NULL));
}

void control_ref_update(control_ref_t *ref, expr_env_t *env)
{
   quiesce_enter(ciface_input_quiesce());
   for (;;)
   {
      binding_t *const cur = peek_binding(ref);
      binding_t *next;
      if (!cur || !cur->parsed)
         break;

      /* A fresh parse to bind, leaving the published one untouched for its readers. */
      next = new_binding(cur->expression, cur->expression_length);
      if (!next)
         break;
      if (next->parsed)
         expr_update_references(next->parsed, env);

      /* Lost to a set_expression or another rebind meanwhile: bind what is there now. */
      if (retro_atomic_cas_ptr(&ref->binding, cur, next))
      {
         quiesce_retire(ciface_input_quiesce(), &cur->node, free_binding);
         break;
      }
      delete_binding(next);
   }
   quiesce_exit(ciface_input_quiesce());
}

int control_ref_bound_count(const control_ref_t *ref)
{
   const binding_t *b;
   int count;
   quiesce_enter(ciface_input_quiesce());
   b = peek_binding(ref);
   count = b && b->parsed ? expr_count_num_controls(b->parsed) : 0;
   quiesce_exit(ciface_input_quiesce());
   return count;
}

char *control_ref_copy_expression(const control_ref_t *ref)
{
   const binding_t *b;
   char *copy = NULL;
   quiesce_enter(ciface_input_quiesce());
   b = peek_binding(ref);
   if (b && b->expression_length)
   {
      copy = (char *)malloc(b->expression_length + 1);
      if (copy)
         memcpy(copy, b->expression, b->expression_length + 1);
   }
   quiesce_exit(ciface_input_quiesce());
   return copy;
}

bool control_ref_has_expression(const control_ref_t *ref)
{
   return retro_atomic_load_acquire_int((retro_atomic_int_t *)&ref->has_expression) != 0;
}

void control_ref_set_expression(control_ref_t *ref, const char *expr, size_t length)
{
   binding_t *const binding = new_binding(expr, length);
   void *old;
   if (!binding)
      return;
   retro_atomic_store_release_int(&ref->has_expression, binding->expression_length != 0);
   old = retro_atomic_exchange_ptr(&ref->binding, binding);
   if (old)
      quiesce_retire(ciface_input_quiesce(), &((binding_t *)old)->node, free_binding);
}

ControlState control_ref_get_range(const control_ref_t *ref)
{
   const uint64_t bits =
         (uint64_t)retro_atomic_load_acquire_64((retro_atomic_64_t *)&ref->range_bits);
   ControlState range;
   memcpy(&range, &bits, sizeof(range));
   return range;
}

void control_ref_set_range(control_ref_t *ref, ControlState range)
{
   uint64_t bits;
   memcpy(&bits, &range, sizeof(bits));
   retro_atomic_store_release_64(&ref->range_bits, (int64_t)bits);
}

ControlState control_ref_state(control_ref_t *ref, ControlState state)
{
   const binding_t *b;
   ControlState value = 0.0;
   if (ref->kind == CONTROL_REF_OUTPUT)
   {
      quiesce_enter(ciface_input_quiesce());
      b = peek_binding(ref);
      if (b && b->parsed)
         expr_set_value(b->parsed, state * control_ref_get_range(ref));
      quiesce_exit(ciface_input_quiesce());
      return 0.0;
   }

   if (s_input_gate_closed)
      return 0.0;
   quiesce_enter(ciface_input_quiesce());
   b = peek_binding(ref);
   if (b && b->parsed)
      value = expr_get_value(b->parsed) * control_ref_get_range(ref);
   quiesce_exit(ciface_input_quiesce());
   return value;
}
