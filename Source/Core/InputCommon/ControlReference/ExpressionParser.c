/* Copyright 2013 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "InputCommon/ControlReference/ExpressionParser.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "Common/ValueText.h"
#include "InputCommon/ControlReference/FunctionExpression.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

/* Keeps a node's own call out of the dispatch, so the dispatch needs no frame and tail-calls it */
#if defined(__GNUC__)
#define EXPR_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define EXPR_NOINLINE __declspec(noinline)
#else
#define EXPR_NOINLINE
#endif

/* ---- Tokens ---- */

enum token_type
{
   TOK_WHITESPACE,
   TOK_INVALID,
   TOK_EOF,
   TOK_LPAREN,
   TOK_RPAREN,
   TOK_NOT,
   TOK_CONTROL,
   TOK_LITERAL,
   TOK_VARIABLE,
   TOK_BAREWORD,
   TOK_COMMENT,
   TOK_HOTKEY,
   TOK_QUESTION,
   TOK_COLON,
   /* Binary Ops: */
   TOK_BINARY_OPS_BEGIN,
   TOK_COMPOUND_ASSIGN_OPS_BEGIN = TOK_BINARY_OPS_BEGIN,
   TOK_AND = TOK_BINARY_OPS_BEGIN,
   TOK_OR,
   TOK_XOR,
   TOK_ADD,
   TOK_SUB,
   TOK_MUL,
   TOK_DIV,
   TOK_MOD,
   TOK_COMPOUND_ASSIGN_OPS_END,
   TOK_ASSIGN = TOK_COMPOUND_ASSIGN_OPS_END,
   TOK_LTHAN,
   TOK_GTHAN,
   TOK_COMMA,
   TOK_BINARY_OPS_END
};

/* A token of an expression: its type, and its text, lent from the expression being parsed, which
 * outlives the tokens. */
typedef struct token
{
   enum token_type type;
   /* The token's own text: a control's or variable's name, a literal, the operator of a compound
    * assignment. Not terminated. */
   const char *data;
   size_t data_length;
} token_t;

/* Whether the operator is usable with assignment, e.g. += -= *= */
static bool is_compound_assignment_usable(enum token_type type)
{
   return type >= TOK_COMPOUND_ASSIGN_OPS_BEGIN && type < TOK_COMPOUND_ASSIGN_OPS_END;
}

static bool is_binary_operator(enum token_type type)
{
   return type >= TOK_BINARY_OPS_BEGIN && type < TOK_BINARY_OPS_END;
}

static enum token_type binary_operator_from_char(char c)
{
   switch (c)
   {
      case '+':
         return TOK_ADD;
      case '-':
         return TOK_SUB;
      case '*':
         return TOK_MUL;
      case '/':
         return TOK_DIV;
      case '%':
         return TOK_MOD;
      case '=':
         return TOK_ASSIGN;
      case '<':
         return TOK_LTHAN;
      case '>':
         return TOK_GTHAN;
      case ',':
         return TOK_COMMA;
      case '^':
         return TOK_XOR;
      case '&':
         return TOK_AND;
      case '|':
         return TOK_OR;
      default:
         return TOK_INVALID;
   }
}

static bool is_ascii_alpha(char c)
{
   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_ascii_digit(char c)
{
   return c >= '0' && c <= '9';
}

/* Splits an expression's text into tokens */
typedef struct lexer
{
   const char *expr;
   size_t length;
   size_t pos;
} lexer_t;

static token_t make_token(const lexer_t *l, enum token_type type, size_t data_start,
                          size_t data_end)
{
   token_t token;
   token.type = type;
   token.data = l->expr + data_start;
   token.data_length = data_end - data_start;
   return token;
}

static token_t delimited_token(lexer_t *l, enum token_type type, char delimiter)
{
   const size_t start = l->pos;
   while (l->pos < l->length && l->expr[l->pos] != delimiter && l->expr[l->pos] != '\n')
      l->pos++;

   if (l->pos == l->length || l->expr[l->pos] != delimiter)
      return make_token(l, TOK_INVALID, l->pos, l->pos);

   l->pos++;
   return make_token(l, type, start, l->pos - 1);
}

static void fetch_word_chars(lexer_t *l)
{
   while (l->pos < l->length && (is_ascii_alpha(l->expr[l->pos]) ||
                                 is_ascii_digit(l->expr[l->pos]) || l->expr[l->pos] == '_'))
      l->pos++;
}

/* Its first character already read */
static token_t bareword_token(lexer_t *l)
{
   const size_t start = l->pos - 1;
   fetch_word_chars(l);
   return make_token(l, TOK_BAREWORD, start, l->pos);
}

/* Its first character, a digit, already read: digits, optionally followed by '.' and more digits */
static token_t real_literal_token(lexer_t *l)
{
   const size_t start = l->pos - 1;
   size_t i = start;
   bool valid;

   while (l->pos < l->length && (is_ascii_digit(l->expr[l->pos]) || l->expr[l->pos] == '.'))
      l->pos++;

   while (i < l->pos && is_ascii_digit(l->expr[i]))
      i++;
   valid = i > start;
   if (valid && i < l->pos)
   {
      const size_t fraction = ++i;
      while (i < l->pos && is_ascii_digit(l->expr[i]))
         i++;
      valid = i > fraction && i == l->pos;
   }
   if (valid)
      return make_token(l, TOK_LITERAL, start, l->pos);

   return make_token(l, TOK_INVALID, l->pos, l->pos);
}

static token_t next_token(lexer_t *l)
{
   char c;
   enum token_type tok_type;

   if (l->pos == l->length)
      return make_token(l, TOK_EOF, l->pos, l->pos);

   c = l->expr[l->pos++];

   /* Handle C-style block comments. */
   if (c == '/' && l->pos < l->length && l->expr[l->pos] == '*')
   {
      size_t end;
      l->pos++;
      for (end = l->pos; end + 1 < l->length; end++)
      {
         if (l->expr[end] == '*' && l->expr[end + 1] == '/')
            break;
      }
      if (end + 1 >= l->length)
         return make_token(l, TOK_INVALID, l->pos, l->pos);
      l->pos = end + 2;
      return make_token(l, TOK_COMMENT, l->pos, l->pos);
   }

   tok_type = binary_operator_from_char(c);
   if (tok_type != TOK_INVALID)
   {
      /* A compound assignment op, e.g. + immediately followed by =. */
      if (is_compound_assignment_usable(tok_type) && l->pos < l->length && l->expr[l->pos] == '=')
      {
         l->pos++;
         /* the operator is the token's text */
         return make_token(l, TOK_ASSIGN, l->pos - 2, l->pos - 1);
      }
      return make_token(l, tok_type, l->pos, l->pos);
   }

   switch (c)
   {
      case ' ':
      case '\t':
      case '\n':
      case '\r':
         return make_token(l, TOK_WHITESPACE, l->pos, l->pos);
      case '(':
         return make_token(l, TOK_LPAREN, l->pos, l->pos);
      case ')':
         return make_token(l, TOK_RPAREN, l->pos, l->pos);
      case '@':
         return make_token(l, TOK_HOTKEY, l->pos, l->pos);
      case '?':
         return make_token(l, TOK_QUESTION, l->pos, l->pos);
      case ':':
         return make_token(l, TOK_COLON, l->pos, l->pos);
      case '!':
         return make_token(l, TOK_NOT, l->pos, l->pos);
      case '\'':
         return delimited_token(l, TOK_LITERAL, '\'');
      case '$':
      {
         /* a variable */
         const size_t start = l->pos;
         fetch_word_chars(l);
         return make_token(l, TOK_VARIABLE, start, l->pos);
      }
      case '`':
         return delimited_token(l, TOK_CONTROL, '`');
      default:
         if (is_ascii_alpha(c))
            return bareword_token(l);
         if (is_ascii_digit(c))
            return real_literal_token(l);
         return make_token(l, TOK_INVALID, l->pos, l->pos);
   }
}

/* At most length + 1 tokens: one for each character and EOF; false on a syntax error */
static bool tokenize(const char *expr, size_t length, token_t *tokens)
{
   lexer_t l;
   size_t count = 0;
   l.expr = expr;
   l.length = length;
   l.pos = 0;
   for (;;)
   {
      const token_t tok = next_token(&l);
      tokens[count++] = tok;
      if (tok.type == TOK_INVALID)
         return false;
      if (tok.type == TOK_EOF)
         return true;
   }
}

/* ---- Hotkey suppression ---- */

/* The inputs hotkeys hold back: while a hotkey's modifiers are pressed, its final input reads as
 * released to everything but hotkeys whose modifiers include each one holding it. One entry per
 * final input and modifier, counted, as hotkeys can share them. */
typedef struct hotkey_suppression
{
   ciface_control_t *final_input;
   ciface_control_t *modifier;
   uint32_t level;
} hotkey_suppression_t;

/* Entries no allocation is needed for: far more than the hotkeys pressed at once */
#define HOTKEY_SUPPRESSIONS_INLINE 64

static hotkey_suppression_t s_suppressions_inline[HOTKEY_SUPPRESSIONS_INLINE];
static hotkey_suppression_t *s_suppressions = s_suppressions_inline;
static size_t s_num_suppressions;
static size_t s_cap_suppressions = HOTKEY_SUPPRESSIONS_INLINE;

/* Whether the input is held back by any modifier */
static bool is_suppressed(const ciface_control_t *input)
{
   size_t i;
   for (i = 0; i < s_num_suppressions; i++)
   {
      if (s_suppressions[i].final_input == input)
         return true;
   }
   return false;
}

static void add_suppression(ciface_control_t *final_input, ciface_control_t *modifier)
{
   size_t i;
   for (i = 0; i < s_num_suppressions; i++)
   {
      if (s_suppressions[i].final_input == final_input && s_suppressions[i].modifier == modifier)
      {
         s_suppressions[i].level++;
         return;
      }
   }
   if (s_num_suppressions == s_cap_suppressions)
   {
      const size_t cap = s_cap_suppressions * 2;
      hotkey_suppression_t *const grown =
            (hotkey_suppression_t *)malloc(cap * sizeof(hotkey_suppression_t));
      if (!grown)
         return;
      memcpy(grown, s_suppressions, s_num_suppressions * sizeof(hotkey_suppression_t));
      if (s_suppressions != s_suppressions_inline)
         free(s_suppressions);
      s_suppressions = grown;
      s_cap_suppressions = cap;
   }
   s_suppressions[s_num_suppressions].final_input = final_input;
   s_suppressions[s_num_suppressions].modifier = modifier;
   s_suppressions[s_num_suppressions].level = 1;
   s_num_suppressions++;
}

static void remove_suppression(ciface_control_t *modifier, ciface_control_t *final_input)
{
   size_t i;
   for (i = 0; i < s_num_suppressions; i++)
   {
      if (s_suppressions[i].final_input == final_input && s_suppressions[i].modifier == modifier)
      {
         if (--s_suppressions[i].level == 0)
            s_suppressions[i] = s_suppressions[--s_num_suppressions];
         return;
      }
   }
}

/* ---- Nodes ---- */

/* Makes no distinction between input and output; a longer name is cut to fit */
#define CONTROL_NAME_SIZE 256

typedef struct control_qualifier
{
   bool has_device;
   ciface_device_qualifier_t device_qualifier;
   char control_name[CONTROL_NAME_SIZE];
} control_qualifier_t;

/* The name from len characters of str, cut to fit */
static void qualifier_set_control_name(control_qualifier_t *q, const char *str, size_t len)
{
   if (len >= sizeof(q->control_name))
      len = sizeof(q->control_name) - 1;
   memcpy(q->control_name, str, len);
   q->control_name[len] = '\0';
}

/* From "device:control", or a control of the default device: len characters, not terminated. */
static void qualifier_from_string(control_qualifier_t *q, const char *str, size_t len)
{
   size_t col_pos = len;
   while (col_pos && str[col_pos - 1] != ':')
      col_pos--;

   q->has_device = col_pos != 0;
   if (q->has_device)
   {
      ciface_qualifier_from_string(&q->device_qualifier, str, col_pos - 1);
      qualifier_set_control_name(q, str + col_pos, len - col_pos);
   }
   else
   {
      ciface_qualifier_from_string(&q->device_qualifier, str, 0);
      qualifier_set_control_name(q, str, len);
   }
}

typedef struct control_expr
{
   expr_t base;
   /* Held so the control pointers stay valid */
   ciface_device_t *device;
   ciface_control_t *input;
   ciface_control_t *output;
   control_qualifier_t qualifier;
} control_expr_t;

typedef struct binary_expr
{
   expr_t base;
   uint8_t op;
   /* Both owned, neither null */
   expr_t *lhs;
   expr_t *rhs;
} binary_expr_t;

typedef struct literal_expr
{
   expr_t base;
   ControlState value;
} literal_expr_t;

typedef struct variable_expr
{
   expr_t base;
   size_t name_length;
   char *name; /* owned */
   expr_variable_t *variable;
} variable_expr_t;

typedef struct hotkey_expr
{
   expr_t base;
   bool suppressing;
   bool is_blocked;
   uint32_t num_modifiers;
   /* The modifiers, then the final input: owned, in one allocation */
   control_expr_t **inputs;
   /* The modifiers and the final input as they were suppressed */
   ciface_control_t **suppressed;
   ciface_control_t *suppressed_final;
} hotkey_expr_t;

/* Proxies all calls to its left-hand child if it has bound controls, or its right-hand child. For
 * old-style barewords expressions: with a keyboard as default device, a single digit number will
 * usually resolve to a numerical key instead of a numerical value. */
typedef struct coalesce_expr
{
   expr_t base;
   /* Owned: the left never null, the right null when there is none */
   expr_t *lhs;
   expr_t *rhs;
} coalesce_expr_t;

/* Takes the qualifier's copy; null when out of memory */
static control_expr_t *control_make(const control_qualifier_t *qualifier)
{
   control_expr_t *const e = (control_expr_t *)calloc(1, sizeof(*e));
   if (!e)
      return NULL;
   e->base.kind = EXPR_CONTROL;
   e->qualifier = *qualifier;
   return e;
}

static ControlState control_value_ignoring_suppression(const control_expr_t *e)
{
   ControlState state;
   if (!e->input)
      return 0.0;
   /* Inputs may return negative values where opposing directions are activated: clamped off here.
    * Values above 1.0 are kept, for unbounded values such as raw accelerometer/gyro data. */
   state = e->input->get_state(e->input);
   return 0.0 < state ? state : 0.0;
}

static ControlState control_get_value(const control_expr_t *e)
{
   if (is_suppressed(e->input))
      return 0;
   return control_value_ignoring_suppression(e);
}

static void control_update_references(control_expr_t *e, expr_env_t *env)
{
   /* The controls are those of the device held, found once */
   if (e->device)
      ciface_device_release(e->device);
   e->device = ciface_find_device(e->qualifier.has_device ? &e->qualifier.device_qualifier
                                                          : env->default_device);
   e->input = e->device ? ciface_device_find_input(e->device, e->qualifier.control_name) : NULL;
   e->output = e->device ? ciface_device_find_output(e->device, e->qualifier.control_name) : NULL;
}

static ControlState binary_calculate(enum token_type op, ControlState lhs, ControlState rhs)
{
   ControlState result;
   switch (op)
   {
      case TOK_AND:
         return rhs < lhs ? rhs : lhs;
      case TOK_OR:
         return lhs < rhs ? rhs : lhs;
      case TOK_ADD:
         return lhs + rhs;
      case TOK_SUB:
         return lhs - rhs;
      case TOK_MUL:
         return lhs * rhs;
      case TOK_DIV:
         result = lhs / rhs;
         return isinf(result) ? 0.0 : result;
      case TOK_MOD:
         result = fmod(lhs, rhs);
         return isnan(result) ? 0.0 : result;
      case TOK_LTHAN:
         return lhs < rhs;
      case TOK_GTHAN:
         return lhs > rhs;
      case TOK_XOR:
      {
         const ControlState a = rhs < 1 - lhs ? rhs : 1 - lhs;
         const ControlState b = 1 - rhs < lhs ? 1 - rhs : lhs;
         return a < b ? b : a;
      }
      default:
         return 0;
   }
}

/* Whether the input is held back with a modifier the hotkey isn't ignoring: its own modifiers,
 * which also lets superset modifiers work */
static bool hotkey_is_suppressed_ignoring_modifiers(const hotkey_expr_t *e,
                                                    const ciface_control_t *input)
{
   size_t s;
   for (s = 0; s < s_num_suppressions; s++)
   {
      bool ignored = false;
      uint32_t i;
      if (s_suppressions[s].final_input != input)
         continue;
      for (i = 0; i < e->num_modifiers && !ignored; i++)
      {
         const ciface_control_t *const i1 = e->inputs[i]->input;
         const ciface_control_t *const i2 = s_suppressions[s].modifier;
         ignored = i1 && i2 && i1 == i2;
      }
      if (!ignored)
         return true;
   }
   return false;
}

static void hotkey_release_suppression(hotkey_expr_t *e)
{
   uint32_t i;
   if (!e->suppressing)
      return;
   for (i = 0; i < e->num_modifiers; i++)
      remove_suppression(e->suppressed[i], e->suppressed_final);
   e->suppressing = false;
}

/* Suppresses each input + modifier pair, as they are now. The pairs are kept to be released. */
static void hotkey_enable_suppression(hotkey_expr_t *e, bool force)
{
   uint32_t i;
   if (e->suppressing && !force)
      return;
   hotkey_release_suppression(e);
   if (!e->suppressed)
      return;
   e->suppressed_final = e->inputs[e->num_modifiers]->input;
   for (i = 0; i < e->num_modifiers; i++)
   {
      e->suppressed[i] = e->inputs[i]->input;
      /* Inputs might be null; don't suppress with one */
      if (e->suppressed_final && e->suppressed[i])
         add_suppression(e->suppressed_final, e->suppressed[i]);
   }
   e->suppressing = true;
}

static EXPR_NOINLINE ControlState hotkey_get_value(hotkey_expr_t *e)
{
   control_expr_t *const final_input = e->inputs[e->num_modifiers];
   /* True if we have no modifiers */
   bool modifiers_pressed = true;
   ControlState final_input_state;
   uint32_t i;
   for (i = 0; i < e->num_modifiers; i++)
   {
      if (control_get_value(e->inputs[i]) <= EXPR_CONDITION_THRESHOLD)
      {
         modifiers_pressed = false;
         break;
      }
   }

   final_input_state = control_value_ignoring_suppression(final_input);

   if (modifiers_pressed)
   {
      const bool suppressed = hotkey_is_suppressed_ignoring_modifiers(e, final_input->input);

      if (final_input_state <= EXPR_CONDITION_THRESHOLD)
         e->is_blocked = false;

      /* If some other hotkey suppressed us, require a release of final input to be ready again. */
      if (suppressed)
         e->is_blocked = true;

      if (e->is_blocked)
         return 0;

      hotkey_enable_suppression(e, false);

      /* Our modifiers are active. Pass through the final input. */
      return final_input_state;
   }

   hotkey_release_suppression(e);
   e->is_blocked = final_input_state > EXPR_CONDITION_THRESHOLD;
   return 0;
}

static expr_t *coalesce_active_child(const coalesce_expr_t *e)
{
   return expr_count_num_controls(e->lhs) > 0 ? e->lhs : e->rhs;
}

static EXPR_NOINLINE ControlState binary_get_value(expr_t *expr)
{
   binary_expr_t *const e = (binary_expr_t *)expr;
   ControlState lhs_value;
   ControlState rhs_value;
   if (e->op == TOK_ASSIGN || e->op == TOK_COMMA)
      return expr_get_value(expr_get_lvalue(expr));
   /* Strict evaluation order of lhs, rhs in case of side effects. */
   lhs_value = expr_get_value(e->lhs);
   rhs_value = expr_get_value(e->rhs);
   return binary_calculate((enum token_type)e->op, lhs_value, rhs_value);
}

static EXPR_NOINLINE ControlState compound_get_value(expr_t *expr)
{
   return expr_get_value(expr_get_lvalue(expr));
}

ControlState expr_get_value(expr_t *expr)
{
   switch (expr->kind)
   {
      case EXPR_CONTROL:
         return control_get_value((const control_expr_t *)expr);
      case EXPR_BINARY:
         return binary_get_value(expr);
      case EXPR_COMPOUND_ASSIGNMENT:
         return compound_get_value(expr);
      case EXPR_LITERAL:
         return ((const literal_expr_t *)expr)->value;
      case EXPR_VARIABLE:
      {
         const variable_expr_t *const e = (const variable_expr_t *)expr;
         return e->variable ? e->variable->value : 0;
      }
      case EXPR_HOTKEY:
         return hotkey_get_value((hotkey_expr_t *)expr);
      case EXPR_COALESCE:
         return expr_get_value(coalesce_active_child((const coalesce_expr_t *)expr));
      case EXPR_FUNCTION:
      default:
         return expr_function_get_value((expr_function_t *)expr);
   }
}

void expr_set_value(expr_t *expr, ControlState state)
{
   switch (expr->kind)
   {
      case EXPR_CONTROL:
      {
         control_expr_t *const e = (control_expr_t *)expr;
         if (e->output)
            e->output->set_state(e->output, state);
         return;
      }
      case EXPR_BINARY:
      case EXPR_COMPOUND_ASSIGNMENT:
      {
         /* Nothing special with the op: "A & B" is set as "A | B" is. */
         binary_expr_t *const e = (binary_expr_t *)expr;
         expr_set_value(e->lhs, state);
         expr_set_value(e->rhs, state);
         return;
      }
      case EXPR_VARIABLE:
      {
         variable_expr_t *const e = (variable_expr_t *)expr;
         if (e->variable)
            e->variable->value = state;
         return;
      }
      case EXPR_LITERAL:
      case EXPR_HOTKEY:
         return;
      case EXPR_COALESCE:
         expr_set_value(coalesce_active_child((const coalesce_expr_t *)expr), state);
         return;
      case EXPR_FUNCTION:
      default:
         expr_function_set_value((expr_function_t *)expr, state);
         return;
   }
}

int expr_count_num_controls(const expr_t *expr)
{
   switch (expr->kind)
   {
      case EXPR_CONTROL:
      {
         const control_expr_t *const e = (const control_expr_t *)expr;
         return (e->input || e->output) ? 1 : 0;
      }
      case EXPR_BINARY:
      case EXPR_COMPOUND_ASSIGNMENT:
      {
         const binary_expr_t *const e = (const binary_expr_t *)expr;
         return expr_count_num_controls(e->lhs) + expr_count_num_controls(e->rhs);
      }
      case EXPR_LITERAL:
      case EXPR_VARIABLE:
         return 1;
      case EXPR_HOTKEY:
      {
         const hotkey_expr_t *const e = (const hotkey_expr_t *)expr;
         int result = 0;
         uint32_t i;
         for (i = 0; i <= e->num_modifiers; i++)
            result += expr_count_num_controls(&e->inputs[i]->base);
         return result;
      }
      case EXPR_COALESCE:
         return expr_count_num_controls(coalesce_active_child((const coalesce_expr_t *)expr));
      case EXPR_FUNCTION:
      default:
         return expr_function_count_num_controls((const expr_function_t *)expr);
   }
}

/* The variable of that name, len characters terminated, which the caller now also holds; null
 * for an empty name or when out of memory. */
static expr_variable_t *env_acquire_variable(expr_env_t *env, const char *name, size_t len)
{
   expr_variables_t *const vars = env->variables;
   expr_variable_t *variable = NULL;
   size_t i;

   /* No empty name, though the parser already prevents one */
   if (!len)
      return NULL;
   for (i = 0; i < vars->count; i++)
   {
      if (!strcmp(vars->items[i]->name, name))
      {
         variable = vars->items[i];
         break;
      }
   }

   /* If new, the table holds it */
   if (!variable)
   {
      if (vars->count == vars->cap)
      {
         const size_t cap = vars->cap ? vars->cap * 2 : 8;
         expr_variable_t **const grown =
               (expr_variable_t **)realloc(vars->items, cap * sizeof(expr_variable_t *));
         if (!grown)
            return NULL;
         vars->items = grown;
         vars->cap = cap;
      }
      variable = (expr_variable_t *)calloc(1, sizeof(expr_variable_t));
      if (!variable)
         return NULL;
      variable->name = (char *)malloc(len + 1);
      if (!variable->name)
      {
         free(variable);
         return NULL;
      }
      memcpy(variable->name, name, len + 1);
      retro_atomic_store_relaxed_int(&variable->refs, 1);
      vars->items[vars->count++] = variable;
   }

   retro_atomic_fetch_add_int(&variable->refs, 1);
   return variable;
}

void expr_update_references(expr_t *expr, expr_env_t *env)
{
   switch (expr->kind)
   {
      case EXPR_CONTROL:
         control_update_references((control_expr_t *)expr, env);
         return;
      case EXPR_BINARY:
      case EXPR_COMPOUND_ASSIGNMENT:
      {
         binary_expr_t *const e = (binary_expr_t *)expr;
         expr_update_references(e->lhs, env);
         expr_update_references(e->rhs, env);
         return;
      }
      case EXPR_LITERAL:
         return;
      case EXPR_VARIABLE:
      {
         variable_expr_t *const e = (variable_expr_t *)expr;
         expr_variable_t *const variable = env_acquire_variable(env, e->name, e->name_length);
         if (e->variable)
            expr_variable_release(e->variable);
         e->variable = variable;
         return;
      }
      case EXPR_HOTKEY:
      {
         hotkey_expr_t *const e = (hotkey_expr_t *)expr;
         uint32_t i;
         for (i = 0; i <= e->num_modifiers; i++)
            control_update_references(e->inputs[i], env);
         /* The suppression must be updated with valid pointers. */
         if (e->suppressing)
            hotkey_enable_suppression(e, true);
         return;
      }
      case EXPR_COALESCE:
      {
         coalesce_expr_t *const e = (coalesce_expr_t *)expr;
         expr_update_references(e->lhs, env);
         if (e->rhs)
            expr_update_references(e->rhs, env);
         return;
      }
      case EXPR_FUNCTION:
      default:
         expr_function_update_references((expr_function_t *)expr, env);
         return;
   }
}

expr_t *expr_get_lvalue(expr_t *expr)
{
   switch (expr->kind)
   {
      case EXPR_BINARY:
      {
         binary_expr_t *const e = (binary_expr_t *)expr;
         expr_t *lvalue;
         switch (e->op)
         {
            case TOK_ASSIGN:
               lvalue = expr_get_lvalue(e->lhs);
               expr_set_value(lvalue, expr_get_value(e->rhs));
               return lvalue;
            case TOK_COMMA:
               expr_get_value(e->lhs);
               return expr_get_lvalue(e->rhs);
            default:
               return expr;
         }
      }
      case EXPR_COMPOUND_ASSIGNMENT:
      {
         binary_expr_t *const e = (binary_expr_t *)expr;
         expr_t *const lvalue = expr_get_lvalue(e->lhs);
         const ControlState lhs_val = expr_get_value(lvalue);
         const ControlState rhs_val = expr_get_value(e->rhs);
         expr_set_value(lvalue, binary_calculate((enum token_type)e->op, lhs_val, rhs_val));
         return lvalue;
      }
      case EXPR_FUNCTION:
         return expr_function_get_lvalue((expr_function_t *)expr);
      default:
         /* A node that has no l-value of its own is set itself */
         return expr;
   }
}

static void control_free(control_expr_t *e)
{
   if (e->device)
      ciface_device_release(e->device);
   free(e);
}

void expr_free(expr_t *expr)
{
   if (!expr)
      return;
   switch (expr->kind)
   {
      case EXPR_CONTROL:
         control_free((control_expr_t *)expr);
         return;
      case EXPR_BINARY:
      case EXPR_COMPOUND_ASSIGNMENT:
      {
         binary_expr_t *const e = (binary_expr_t *)expr;
         expr_free(e->lhs);
         expr_free(e->rhs);
         break;
      }
      case EXPR_VARIABLE:
      {
         variable_expr_t *const e = (variable_expr_t *)expr;
         if (e->variable)
            expr_variable_release(e->variable);
         free(e->name);
         break;
      }
      case EXPR_HOTKEY:
      {
         hotkey_expr_t *const e = (hotkey_expr_t *)expr;
         uint32_t i;
         hotkey_release_suppression(e);
         for (i = 0; i <= e->num_modifiers; i++)
            control_free(e->inputs[i]);
         free(e->inputs);
         free(e->suppressed);
         break;
      }
      case EXPR_COALESCE:
      {
         coalesce_expr_t *const e = (coalesce_expr_t *)expr;
         expr_free(e->lhs);
         expr_free(e->rhs);
         break;
      }
      case EXPR_FUNCTION:
         expr_function_free((expr_function_t *)expr);
         return;
      default:
         break;
   }
   free(expr);
}

/* ---- Variables ---- */

void expr_variable_release(expr_variable_t *variable)
{
   if (retro_atomic_fetch_sub_int(&variable->refs, 1) == 1)
   {
      free(variable->name);
      free(variable);
   }
}

void expr_variables_free(expr_variables_t *variables)
{
   size_t i;
   for (i = 0; i < variables->count; i++)
      expr_variable_release(variables->items[i]);
   free(variables->items);
   variables->items = NULL;
   variables->count = 0;
   variables->cap = 0;
}

void expr_env_clean_unused_variables(expr_env_t *env)
{
   expr_variables_t *const vars = env->variables;
   size_t kept = 0;
   size_t i;
   for (i = 0; i < vars->count; i++)
   {
      expr_variable_t *const variable = vars->items[i];
      /* Not counting the table's own reference. Only this thread acquires a variable, so one held
       * by the table alone stays so. */
      if (retro_atomic_load_acquire_int(&variable->refs) <= 1)
         expr_variable_release(variable);
      else
         vars->items[kept++] = variable;
   }
   vars->count = kept;
}

/* ---- The parser ---- */

static expr_parse_result_t parse_result(enum expr_parse_status status, expr_t *expr)
{
   expr_parse_result_t result;
   result.status = status;
   result.expr = expr;
   return result;
}

#define PARSE_ERROR parse_result(EXPR_PARSE_SYNTAX_ERROR, NULL)

typedef struct parser
{
   /* The next token: the last of them is EOF */
   const token_t *it;
} parser_t;

static bool is_inert_token(const token_t *tok)
{
   return tok->type == TOK_COMMENT || tok->type == TOK_WHITESPACE;
}

static token_t peek(parser_t *p)
{
   while (is_inert_token(p->it))
      ++p->it;
   return *p->it;
}

static token_t chew(parser_t *p)
{
   const token_t tok = peek(p);
   if (tok.type != TOK_EOF)
      ++p->it;
   return tok;
}

static int operator_precedence(enum token_type type)
{
   switch (type)
   {
      case TOK_MUL:
      case TOK_DIV:
      case TOK_MOD:
         return 1;
      case TOK_ADD:
      case TOK_SUB:
         return 2;
      case TOK_GTHAN:
      case TOK_LTHAN:
         return 3;
      case TOK_AND:
         return 4;
      case TOK_XOR:
         return 5;
      case TOK_OR:
         return 6;
      case TOK_ASSIGN:
      case TOK_QUESTION:
         return 7;
      case TOK_COMMA:
         return 8;
      default:
         return 999;
   }
}

static bool is_binary_op_with_precedence(const token_t *tok, int precedence)
{
   int tok_precedence;
   if (!is_binary_operator(tok->type))
      return false;
   tok_precedence = operator_precedence(tok->type);
   /* assignment is right to left */
   return tok_precedence < precedence || (tok->type == TOK_ASSIGN && tok_precedence <= precedence);
}

static expr_parse_result_t parse_infix_operations(parser_t *p, int precedence);
static expr_parse_result_t parse_atom(parser_t *p, const token_t *tok);

/* The node of kind with lhs and rhs, both taken: freed when out of memory */
static expr_t *binary_make(uint8_t kind, enum token_type op, expr_t *lhs, expr_t *rhs)
{
   binary_expr_t *const e = (binary_expr_t *)malloc(sizeof(*e));
   if (!e)
   {
      expr_free(lhs);
      expr_free(rhs);
      return NULL;
   }
   e->base.kind = kind;
   e->op = (uint8_t)op;
   e->lhs = lhs;
   e->rhs = rhs;
   return &e->base;
}

/* Takes the function, which is freed if its arguments cannot be parsed */
static expr_parse_result_t parse_function_arguments(parser_t *p, expr_function_t *func)
{
   if (!func)
      return PARSE_ERROR;
   if (peek(p).type != TOK_LPAREN)
   {
      /* Single argument with no parens (useful for unary ! function) */
      const token_t tok = chew(p);
      const expr_parse_result_t arg = parse_atom(p, &tok);
      if (arg.status != EXPR_PARSE_SUCCESSFUL)
      {
         expr_free(&func->base);
         return arg;
      }
      if (!expr_function_add_argument(func, arg.expr))
      {
         expr_free(&func->base);
         return PARSE_ERROR;
      }
   }
   else
   {
      /* Chew the L-Paren */
      chew(p);

      /* Check for empty argument list: */
      if (peek(p).type == TOK_RPAREN)
         chew(p);
      else
      {
         for (;;)
         {
            token_t tok;
            /* Read one argument: an expression, stopping at a comma. */
            const expr_parse_result_t arg =
                  parse_infix_operations(p, operator_precedence(TOK_COMMA));
            if (arg.status != EXPR_PARSE_SUCCESSFUL)
            {
               expr_free(&func->base);
               return arg;
            }
            if (!expr_function_add_argument(func, arg.expr))
            {
               expr_free(&func->base);
               return PARSE_ERROR;
            }

            /* Right paren is the end of our arguments. */
            tok = chew(p);
            if (tok.type == TOK_RPAREN)
               break;

            /* Comma before the next argument. */
            if (tok.type != TOK_COMMA)
            {
               expr_free(&func->base);
               return PARSE_ERROR;
            }
         }
      }
   }

   if (!expr_function_validate_arguments(func))
   {
      expr_free(&func->base);
      return PARSE_ERROR;
   }

   return parse_result(EXPR_PARSE_SUCCESSFUL, &func->base);
}

static expr_parse_result_t control_result(const char *data, size_t length)
{
   control_qualifier_t cq;
   control_expr_t *e;
   qualifier_from_string(&cq, data, length);
   e = control_make(&cq);
   return e ? parse_result(EXPR_PARSE_SUCCESSFUL, &e->base) : PARSE_ERROR;
}

static expr_parse_result_t literal_result(const token_t *tok)
{
   char small[64];
   char *const text =
         tok->data_length < sizeof(small) ? small : (char *)malloc(tok->data_length + 1);
   ControlState val = 0;
   bool parsed;
   literal_expr_t *e;
   if (!text)
      return PARSE_ERROR;
   memcpy(text, tok->data, tok->data_length);
   text[tok->data_length] = '\0';
   parsed = common_value_parse_double(text, &val);
   if (text != small)
      free(text);
   if (!parsed)
      return PARSE_ERROR;
   e = (literal_expr_t *)malloc(sizeof(*e));
   if (!e)
      return PARSE_ERROR;
   e->base.kind = EXPR_LITERAL;
   e->value = val;
   return parse_result(EXPR_PARSE_SUCCESSFUL, &e->base);
}

static expr_parse_result_t variable_result(const token_t *tok)
{
   variable_expr_t *e;
   char *name;
   if (!tok->data_length)
      return PARSE_ERROR;
   name = (char *)malloc(tok->data_length + 1);
   if (!name)
      return PARSE_ERROR;
   memcpy(name, tok->data, tok->data_length);
   name[tok->data_length] = '\0';
   e = (variable_expr_t *)malloc(sizeof(*e));
   if (!e)
   {
      free(name);
      return PARSE_ERROR;
   }
   e->base.kind = EXPR_VARIABLE;
   e->name = name;
   e->name_length = tok->data_length;
   e->variable = NULL;
   return parse_result(EXPR_PARSE_SUCCESSFUL, &e->base);
}

static expr_parse_result_t parse_parens(parser_t *p)
{
   /* lparen already chewed */
   expr_parse_result_t result = parse_infix_operations(p, 999);
   if (result.status != EXPR_PARSE_SUCCESSFUL)
      return result;
   if (chew(p).type != TOK_RPAREN)
   {
      expr_free(result.expr);
      return PARSE_ERROR;
   }
   return result;
}

static void free_controls(control_expr_t **inputs, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
      control_free(inputs[i]);
   free(inputs);
}

static expr_parse_result_t parse_hotkeys(parser_t *p)
{
   control_expr_t **inputs = NULL;
   uint32_t count = 0;
   uint32_t cap = 0;
   hotkey_expr_t *e;
   token_t tok = chew(p);
   if (tok.type != TOK_LPAREN)
      return PARSE_ERROR;

   for (;;)
   {
      control_qualifier_t cq;
      control_expr_t *input;
      tok = chew(p);

      if (tok.type != TOK_CONTROL && tok.type != TOK_BAREWORD)
      {
         free_controls(inputs, count);
         return PARSE_ERROR;
      }

      if (count == cap)
      {
         control_expr_t **grown;
         cap = cap ? cap * 2 : 4;
         grown = (control_expr_t **)realloc(inputs, cap * sizeof(*inputs));
         if (!grown)
         {
            free_controls(inputs, count);
            return PARSE_ERROR;
         }
         inputs = grown;
      }
      qualifier_from_string(&cq, tok.data, tok.data_length);
      input = control_make(&cq);
      if (!input)
      {
         free_controls(inputs, count);
         return PARSE_ERROR;
      }
      inputs[count++] = input;

      tok = chew(p);
      if (tok.type == TOK_ADD)
         continue;
      if (tok.type == TOK_RPAREN)
         break;

      free_controls(inputs, count);
      return PARSE_ERROR;
   }

   e = (hotkey_expr_t *)calloc(1, sizeof(*e));
   if (!e)
   {
      free_controls(inputs, count);
      return PARSE_ERROR;
   }
   e->base.kind = EXPR_HOTKEY;
   e->inputs = inputs;
   e->num_modifiers = count - 1;
   e->suppressed = (ciface_control_t **)calloc(count, sizeof(ciface_control_t *));
   return parse_result(EXPR_PARSE_SUCCESSFUL, &e->base);
}

static expr_parse_result_t parse_atom(parser_t *p, const token_t *tok)
{
   switch (tok->type)
   {
      case TOK_BAREWORD:
      {
         expr_function_t *const func = expr_function_make(tok->data, tok->data_length);
         /* An invalid function is a bareword control. */
         if (!func)
            return control_result(tok->data, tok->data_length);
         return parse_function_arguments(p, func);
      }
      case TOK_CONTROL:
         return control_result(tok->data, tok->data_length);
      case TOK_NOT:
         return parse_function_arguments(p, expr_function_make("not", 3));
      case TOK_LITERAL:
         return literal_result(tok);
      case TOK_VARIABLE:
         return variable_result(tok);
      case TOK_LPAREN:
         return parse_parens(p);
      case TOK_HOTKEY:
         return parse_hotkeys(p);
      case TOK_SUB:
         /* An atom was expected but we got a subtraction symbol: a unary minus. */
         return parse_function_arguments(p, expr_function_make("minus", 5));
      case TOK_ADD:
         /* An atom was expected but we got an addition symbol: a unary plus. */
         return parse_function_arguments(p, expr_function_make("plus", 4));
      default:
         return PARSE_ERROR;
   }
}

static expr_parse_result_t parse_infix_operations(parser_t *p, int precedence)
{
   const token_t first = chew(p);
   const expr_parse_result_t lhs = parse_atom(p, &first);
   /* Owned here until it is returned */
   expr_t *expr;

   if (lhs.status == EXPR_PARSE_SYNTAX_ERROR)
      return lhs;
   expr = lhs.expr;

   for (;;)
   {
      const token_t op = peek(p);
      if (is_binary_op_with_precedence(&op, precedence))
      {
         expr_parse_result_t rhs;
         chew(p);
         rhs = parse_infix_operations(p, operator_precedence(op.type));
         if (rhs.status == EXPR_PARSE_SYNTAX_ERROR)
         {
            expr_free(expr);
            return rhs;
         }

         /* A compound assignment token has its operator in its text. */
         if (op.type == TOK_ASSIGN && op.data_length)
            expr = binary_make(EXPR_COMPOUND_ASSIGNMENT, binary_operator_from_char(op.data[0]),
                               expr, rhs.expr);
         else
            expr = binary_make(EXPR_BINARY, op.type, expr, rhs.expr);
         if (!expr)
            return PARSE_ERROR;
      }
      else if (op.type == TOK_QUESTION && operator_precedence(TOK_QUESTION) <= precedence)
      {
         /* The conditional operator: (a ? b : c) */
         expr_parse_result_t true_result;
         expr_parse_result_t false_result;
         expr_function_t *conditional;
         chew(p);
         true_result = parse_infix_operations(p, operator_precedence(op.type));
         if (true_result.status != EXPR_PARSE_SUCCESSFUL)
         {
            expr_free(expr);
            return true_result;
         }

         if (chew(p).type != TOK_COLON)
         {
            expr_free(expr);
            expr_free(true_result.expr);
            return PARSE_ERROR;
         }

         false_result = parse_infix_operations(p, operator_precedence(op.type));
         if (false_result.status != EXPR_PARSE_SUCCESSFUL)
         {
            expr_free(expr);
            expr_free(true_result.expr);
            return false_result;
         }

         /* Each argument the function takes, or frees when out of memory: those not yet given
          * are freed with it. */
         conditional = expr_function_make("if", 2);
         if (!conditional)
         {
            expr_free(expr);
            expr_free(true_result.expr);
            expr_free(false_result.expr);
            return PARSE_ERROR;
         }
         if (!expr_function_add_argument(conditional, expr))
         {
            expr_free(true_result.expr);
            expr_free(false_result.expr);
            expr_free(&conditional->base);
            return PARSE_ERROR;
         }
         if (!expr_function_add_argument(conditional, true_result.expr))
         {
            expr_free(false_result.expr);
            expr_free(&conditional->base);
            return PARSE_ERROR;
         }
         if (!expr_function_add_argument(conditional, false_result.expr))
         {
            expr_free(&conditional->base);
            return PARSE_ERROR;
         }
         expr = &conditional->base;
      }
      else
         break;
   }
   return parse_result(EXPR_PARSE_SUCCESSFUL, expr);
}

static expr_parse_result_t parse_complex_expression(const char *str, size_t length)
{
   /* one token at most for each character, and EOF */
   token_t *const tokens = (token_t *)malloc((length + 1) * sizeof(token_t));
   expr_parse_result_t result;
   parser_t p;
   if (!tokens)
      return PARSE_ERROR;
   if (!tokenize(str, length, tokens))
   {
      free(tokens);
      return PARSE_ERROR;
   }
   p.it = tokens;
   result = parse_infix_operations(&p, 999);
   if (result.status == EXPR_PARSE_SUCCESSFUL && peek(&p).type != TOK_EOF)
   {
      expr_free(result.expr);
      result = PARSE_ERROR;
   }
   free(tokens);
   return result;
}

expr_parse_result_t expr_parse(const char *str, size_t length)
{
   control_qualifier_t qualifier;
   control_expr_t *bareword;
   coalesce_expr_t *coalesce;
   expr_parse_result_t complex_result;
   size_t i;
   for (i = 0; i < length; i++)
   {
      if (str[i] != ' ' && str[i] != '\t' && str[i] != '\r' && str[i] != '\n')
         break;
   }
   if (i == length)
      return parse_result(EXPR_PARSE_EMPTY_EXPRESSION, NULL);

   /* The bareword fallback: a control of the default device only */
   ciface_qualifier_init(&qualifier.device_qualifier);
   qualifier_set_control_name(&qualifier, str, length);
   qualifier.has_device = false;
   bareword = control_make(&qualifier);

   complex_result = parse_complex_expression(str, length);
   if (complex_result.status != EXPR_PARSE_SUCCESSFUL || !bareword)
   {
      /* The error status of the complex expression with the fallback barewords expression */
      expr_free(complex_result.expr);
      return parse_result(EXPR_PARSE_SYNTAX_ERROR, bareword ? &bareword->base : NULL);
   }

   coalesce = (coalesce_expr_t *)malloc(sizeof(*coalesce));
   if (!coalesce)
   {
      expr_free(complex_result.expr);
      return parse_result(EXPR_PARSE_SYNTAX_ERROR, &bareword->base);
   }
   coalesce->base.kind = EXPR_COALESCE;
   coalesce->lhs = &bareword->base;
   coalesce->rhs = complex_result.expr;
   return parse_result(EXPR_PARSE_SUCCESSFUL, &coalesce->base);
}
