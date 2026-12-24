/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ControlReference/FunctionExpression.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FrameClock.h"

/* Keeps a stateful function's own call out of the dispatch, which then needs no frame of its own */
#if defined(__GNUC__)
#define EXPR_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define EXPR_NOINLINE __declspec(noinline)
#else
#define EXPR_NOINLINE
#endif

/* The core's clock: elapsed time as retro_run has paced it, in microseconds */
static int64_t clock_now(void)
{
   return (int64_t)frame_clock_time_us();
}

static double dt_to_seconds(int64_t dt)
{
   return (double)dt / 1000000.0;
}

/* Truncates toward zero, as a duration cast does */
static int64_t dt_from_seconds(double seconds)
{
   return (int64_t)(seconds * 1000000.0);
}

/* The lesser and the greater as std::min and std::max pick them, NaN included */
static ControlState min_state(ControlState a, ControlState b)
{
   return b < a ? b : a;
}

static ControlState max_state(ControlState a, ControlState b)
{
   return a < b ? b : a;
}

static ControlState arg_value(expr_function_t *f, unsigned number)
{
   return expr_get_value(f->args[number]);
}

static const struct
{
   const char *name;
   uint8_t kind;
} s_functions[] = {
      {"not", EXPR_FUNCTION_NOT},         {"if", EXPR_FUNCTION_IF},
      {"abs", EXPR_FUNCTION_ABS},         {"sin", EXPR_FUNCTION_SIN},
      {"cos", EXPR_FUNCTION_COS},         {"tan", EXPR_FUNCTION_TAN},
      {"asin", EXPR_FUNCTION_ASIN},       {"acos", EXPR_FUNCTION_ACOS},
      {"atan", EXPR_FUNCTION_ATAN},       {"atan2", EXPR_FUNCTION_ATAN2},
      {"sqrt", EXPR_FUNCTION_SQRT},       {"pow", EXPR_FUNCTION_POW},
      {"min", EXPR_FUNCTION_MIN},         {"max", EXPR_FUNCTION_MAX},
      {"clamp", EXPR_FUNCTION_CLAMP},     {"timer", EXPR_FUNCTION_TIMER},
      {"toggle", EXPR_FUNCTION_TOGGLE},   {"minus", EXPR_FUNCTION_UNARY_MINUS},
      {"plus", EXPR_FUNCTION_UNARY_PLUS}, {"deadzone", EXPR_FUNCTION_DEADZONE},
      {"smooth", EXPR_FUNCTION_SMOOTH},   {"hold", EXPR_FUNCTION_HOLD},
      {"tap", EXPR_FUNCTION_TAP},         {"relative", EXPR_FUNCTION_RELATIVE},
      {"pulse", EXPR_FUNCTION_PULSE},
};

expr_function_t *expr_function_make(const char *name, size_t len)
{
   size_t i;
   for (i = 0; i < sizeof(s_functions) / sizeof(s_functions[0]); i++)
   {
      expr_function_t *f;
      if (strlen(s_functions[i].name) != len || memcmp(s_functions[i].name, name, len))
         continue;
      f = (expr_function_t *)calloc(1, sizeof(*f));
      if (!f)
         return NULL;
      f->base.kind = EXPR_FUNCTION;
      f->function_kind = s_functions[i].kind;
      switch (f->function_kind)
      {
         case EXPR_FUNCTION_TIMER:
         case EXPR_FUNCTION_SMOOTH:
         case EXPR_FUNCTION_HOLD:
         case EXPR_FUNCTION_RELATIVE:
         case EXPR_FUNCTION_PULSE:
            f->time = clock_now();
            break;
         case EXPR_FUNCTION_TAP:
            f->released = true;
            f->time = clock_now();
            break;
         default:
            break;
      }
      return f;
   }
   return NULL;
}

bool expr_function_add_argument(expr_function_t *f, expr_t *arg)
{
   if (f->arg_count == f->arg_cap)
   {
      const uint32_t cap = f->arg_cap ? f->arg_cap * 2 : 4;
      expr_t **const grown = (expr_t **)realloc(f->args, cap * sizeof(*grown));
      if (!grown)
      {
         expr_free(arg);
         return false;
      }
      f->args = grown;
      f->arg_cap = cap;
   }
   f->args[f->arg_count++] = arg;
   return true;
}

bool expr_function_validate_arguments(const expr_function_t *f)
{
   const uint32_t n = f->arg_count;
   switch (f->function_kind)
   {
      /* usage: toggle(toggle_state_input, [clear_state_input]) */
      case EXPR_FUNCTION_TOGGLE:
         return n == 1 || n == 2;
      /* usage: atan2(y, x), pow(base, exponent), min(a, b), max(a, b), deadzone(input, amount),
       * hold(input, seconds), pulse(input, seconds) */
      case EXPR_FUNCTION_ATAN2:
      case EXPR_FUNCTION_POW:
      case EXPR_FUNCTION_MIN:
      case EXPR_FUNCTION_MAX:
      case EXPR_FUNCTION_DEADZONE:
      case EXPR_FUNCTION_HOLD:
      case EXPR_FUNCTION_PULSE:
         return n == 2;
      /* usage: clamp(value, min, max), if(condition, true_expression, false_expression) */
      case EXPR_FUNCTION_CLAMP:
      case EXPR_FUNCTION_IF:
         return n == 3;
      /* usage: smooth(input, seconds_up, seconds_down = seconds_up), tap(input, seconds, taps=2) */
      case EXPR_FUNCTION_SMOOTH:
      case EXPR_FUNCTION_TAP:
         return n == 2 || n == 3;
      /* usage: relative(input, speed, [max_abs_value, [shared_state]]) */
      case EXPR_FUNCTION_RELATIVE:
         return n >= 2 && n <= 4;
      /* usage: not, abs, sin, cos, tan, asin, acos, atan, sqrt, timer(seconds), minus, plus:
       * one expression */
      default:
         return n == 1;
   }
}

static EXPR_NOINLINE ControlState toggle_value(expr_function_t *f)
{
   const ControlState inner_value = arg_value(f, 0);

   if (inner_value < EXPR_CONDITION_THRESHOLD)
      f->released = true;
   else if (f->released && inner_value > EXPR_CONDITION_THRESHOLD)
   {
      f->released = false;
      f->state = !f->state;
   }

   if (f->arg_count == 2 && arg_value(f, 1) > EXPR_CONDITION_THRESHOLD)
      f->state = false;

   return f->state;
}

static EXPR_NOINLINE ControlState timer_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   const int64_t elapsed = now - f->time;
   const ControlState val = arg_value(f, 0);
   ControlState progress = dt_to_seconds(elapsed) / val;

   if (isinf(progress) || progress < 0.0)
   {
      /* A non-positive timer: reset it and return 0.0. */
      progress = 0.0;
      f->time = now;
   }
   else if (progress >= 1.0)
   {
      const ControlState reset_count = floor(progress);
      f->time += dt_from_seconds(val * reset_count);
      progress -= reset_count;
   }

   return progress;
}

/* seconds is seconds to change from 0.0 to 1.0 */
static EXPR_NOINLINE ControlState smooth_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   const int64_t elapsed = now - f->time;
   const ControlState desired = arg_value(f, 0);
   const ControlState smooth_up = arg_value(f, 1);
   const ControlState smooth_down = f->arg_count == 3 ? arg_value(f, 2) : smooth_up;
   const ControlState smooth = desired < f->value ? smooth_down : smooth_up;
   const ControlState max_move = dt_to_seconds(elapsed) / smooth;

   f->time = now;
   if (isinf(max_move))
      f->value = desired;
   else
   {
      const ControlState diff = desired - f->value;
      f->value += copysign(min_state(max_move, fabs(diff)), diff);
   }
   return f->value;
}

static EXPR_NOINLINE ControlState hold_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   const ControlState input = arg_value(f, 0);

   if (input < EXPR_CONDITION_THRESHOLD)
   {
      f->state = false;
      f->time = clock_now();
   }
   else if (!f->state)
   {
      const int64_t hold_time = now - f->time;
      if (dt_to_seconds(hold_time) >= arg_value(f, 1))
         f->state = true;
   }

   return f->state;
}

static EXPR_NOINLINE ControlState tap_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   const double elapsed = dt_to_seconds(now - f->time);
   const ControlState input = arg_value(f, 0);
   const ControlState seconds = arg_value(f, 1);
   const bool is_time_up = elapsed > seconds;
   const uint32_t desired_taps = f->arg_count == 3 ? (uint32_t)(arg_value(f, 2) + 0.5) : 2;

   if (input < EXPR_CONDITION_THRESHOLD)
   {
      f->released = true;
      if (f->taps > 0 && is_time_up)
         f->taps = 0;
   }
   else
   {
      if (f->released)
      {
         if (!f->taps)
            f->time = now;
         ++f->taps;
         f->released = false;
      }
      return desired_taps == f->taps;
   }

   return 0.0;
}

/* speed is max movement per second. The shared state lets two mappings, as of a stick's up and
 * down, work together: relative(`Up`, 2.0, 1.0, $y) and relative(`Down`, 2.0, -1.0, $y), the
 * latter applying its adjustments negatively. */
static EXPR_NOINLINE ControlState relative_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   double elapsed;
   ControlState input;
   ControlState speed;
   ControlState max_abs_value;
   ControlState max_move;
   ControlState diff_from_zero;
   ControlState diff_from_max;

   if (f->arg_count >= 4)
      f->value = arg_value(f, 3);

   elapsed = dt_to_seconds(now - f->time);
   f->time = now;

   input = arg_value(f, 0);
   speed = arg_value(f, 1);
   max_abs_value = f->arg_count >= 3 ? arg_value(f, 2) : 1.0;

   max_move = input * elapsed * speed;
   diff_from_zero = fabs(0.0 - f->value);
   diff_from_max = fabs(max_abs_value - f->value);

   f->value += min_state(max_state(max_move, -diff_from_zero), diff_from_max) *
               copysign(1.0, max_abs_value);

   if (f->arg_count >= 4)
      expr_set_value(f->args[3], f->value);

   return max_state(0.0, f->value * copysign(1.0, max_abs_value));
}

static EXPR_NOINLINE ControlState pulse_value(expr_function_t *f)
{
   const int64_t now = clock_now();
   const ControlState input = arg_value(f, 0);

   if (input < EXPR_CONDITION_THRESHOLD)
      f->released = true;
   else if (f->released)
   {
      const int64_t seconds = dt_from_seconds(arg_value(f, 1));
      f->released = false;
      if (f->state)
         f->time += seconds;
      else
      {
         f->state = true;
         f->time = now + seconds;
      }
   }

   if (f->state && now >= f->time)
      f->state = false;

   return f->state;
}

ControlState expr_function_get_value(expr_function_t *f)
{
   ControlState a;
   ControlState b;
   ControlState c;
   switch (f->function_kind)
   {
      case EXPR_FUNCTION_TOGGLE:
         return toggle_value(f);
      case EXPR_FUNCTION_NOT:
         return 1.0 - arg_value(f, 0);
      case EXPR_FUNCTION_ABS:
         return fabs(arg_value(f, 0));
      case EXPR_FUNCTION_SIN:
         return sin(arg_value(f, 0));
      case EXPR_FUNCTION_COS:
         return cos(arg_value(f, 0));
      case EXPR_FUNCTION_TAN:
         return tan(arg_value(f, 0));
      case EXPR_FUNCTION_ASIN:
         return asin(arg_value(f, 0));
      case EXPR_FUNCTION_ACOS:
         return acos(arg_value(f, 0));
      case EXPR_FUNCTION_ATAN:
         return atan(arg_value(f, 0));
      case EXPR_FUNCTION_ATAN2:
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         return atan2(a, b);
      case EXPR_FUNCTION_SQRT:
         return sqrt(arg_value(f, 0));
      case EXPR_FUNCTION_POW:
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         return pow(a, b);
      case EXPR_FUNCTION_MIN:
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         return min_state(a, b);
      case EXPR_FUNCTION_MAX:
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         return max_state(a, b);
      case EXPR_FUNCTION_CLAMP:
         /* as libstdc++'s std::clamp picks, a low bound above the high one included: the lesser
          * of the high bound and the greater of the value and the low bound */
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         c = arg_value(f, 2);
         return min_state(max_state(a, b), c);
      case EXPR_FUNCTION_TIMER:
         return timer_value(f);
      case EXPR_FUNCTION_IF:
         return expr_get_value(expr_function_get_lvalue(f));
      case EXPR_FUNCTION_UNARY_MINUS:
         /* Subtraction for clarity: */
         return 0.0 - arg_value(f, 0);
      case EXPR_FUNCTION_UNARY_PLUS:
         return arg_value(f, 0);
      case EXPR_FUNCTION_DEADZONE:
         a = arg_value(f, 0);
         b = arg_value(f, 1);
         return copysign(max_state(0.0, fabs(a) - b) / (1.0 - b), a);
      case EXPR_FUNCTION_SMOOTH:
         return smooth_value(f);
      case EXPR_FUNCTION_HOLD:
         return hold_value(f);
      case EXPR_FUNCTION_TAP:
         return tap_value(f);
      case EXPR_FUNCTION_RELATIVE:
         return relative_value(f);
      case EXPR_FUNCTION_PULSE:
      default:
         return pulse_value(f);
   }
}

void expr_function_set_value(expr_function_t *f, ControlState value)
{
   /* Only not() passes a value on; setting any other function does nothing */
   if (f->function_kind == EXPR_FUNCTION_NOT)
      expr_set_value(f->args[0], 1.0 - value);
}

expr_t *expr_function_get_lvalue(expr_function_t *f)
{
   if (f->function_kind == EXPR_FUNCTION_IF)
      return arg_value(f, 0) > EXPR_CONDITION_THRESHOLD ? f->args[1] : f->args[2];
   return &f->base;
}

int expr_function_count_num_controls(const expr_function_t *f)
{
   int result = 0;
   uint32_t i;
   for (i = 0; i < f->arg_count; i++)
      result += expr_count_num_controls(f->args[i]);
   return result;
}

void expr_function_update_references(expr_function_t *f, expr_env_t *env)
{
   uint32_t i;
   for (i = 0; i < f->arg_count; i++)
      expr_update_references(f->args[i], env);
}

void expr_function_free(expr_function_t *f)
{
   uint32_t i;
   for (i = 0; i < f->arg_count; i++)
      expr_free(f->args[i]);
   free(f->args);
   free(f);
}
