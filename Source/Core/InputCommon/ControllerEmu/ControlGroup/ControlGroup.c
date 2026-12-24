/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#define CEMU_TAU 6.2831853071795865

/* ---- Controls ---- */

ControlState cemu_control_state(cemu_control_t *control)
{
   return control_ref_state(&control->ref, 0);
}

bool cemu_control_pressed(cemu_control_t *control)
{
   /* Round to nearest of 0 or 1. */
   return lround(control_ref_state(&control->ref, 0)) > 0;
}

/* ---- Groups ---- */

double cemu_apply_deadzone(double input, double deadzone)
{
   const double past = fabs(input) - deadzone;
   return copysign((0.0 < past ? past : 0.0) / (1.0 - deadzone), input);
}

float cemu_apply_deadzone_f(float input, float deadzone)
{
   const float past = fabsf(input) - deadzone;
   return copysignf((0.0f < past ? past : 0.0f) / (1.0f - deadzone), input);
}

void cemu_group_init(cemu_group_t *group, const char *name, const char *ui_name,
                     enum cemu_group_type type, enum cemu_default_value default_value)
{
   memset(group, 0, sizeof(*group));
   group->name = name;
   group->ui_name = ui_name;
   group->type = (uint8_t)type;
   group->default_value = (uint8_t)default_value;
   cemu_setting_value_init(&group->enabled);
   if (default_value != CEMU_ALWAYS_ENABLED)
   {
      group->enabled_setting = (cemu_numeric_setting_t *)malloc(sizeof(cemu_numeric_setting_t));
      if (!group->enabled_setting)
         abort();
      cemu_numeric_setting_init(group->enabled_setting, &group->enabled, CEMU_SETTING_BOOL,
                                "Enabled", default_value == CEMU_ENABLED);
   }
}

static void free_group(cemu_group_t *group)
{
   cemu_group_deinit(group);
   free(group);
}

cemu_group_t *cemu_group_new(const char *name, const char *ui_name, enum cemu_group_type type,
                             enum cemu_default_value default_value)
{
   cemu_group_t *const group = (cemu_group_t *)malloc(sizeof(*group));
   if (!group)
      abort();
   cemu_group_init(group, name, ui_name, type, default_value);
   group->destroy = free_group;
   return group;
}

cemu_group_t *cemu_group_alloc(void)
{
   cemu_group_t *const group = (cemu_group_t *)malloc(sizeof(*group));
   if (!group)
      abort();
   return group;
}

cemu_group_t *cemu_group_adopt(cemu_group_t *group)
{
   group->destroy = free_group;
   return group;
}

void cemu_group_free(cemu_group_t *group)
{
   if (group)
      group->destroy(group);
}

/* The arrays grow while the group is made; a controller cannot be made without its inputs, so
 * running out of memory here ends the program. */
static void grow(void **items, int count, int *cap, int first, size_t size)
{
   void *grown;
   if (count < *cap)
      return;
   *cap = *cap ? *cap * 2 : first;
   grown = realloc(*items, (size_t)*cap * size);
   if (!grown)
      abort();
   *items = grown;
}

static void push_control(cemu_group_t *group, enum control_ref_kind kind,
                         enum cemu_translatability translate, const char *name, const char *ui_name)
{
   cemu_control_t *const control = (cemu_control_t *)malloc(sizeof(*control));
   if (!control)
      abort();
   control_ref_init(&control->ref, kind);
   control->translate = (uint8_t)translate;
   control->name = name;
   control->ui_name = ui_name;
   grow((void **)&group->controls, group->num_controls, &group->cap_controls, 8,
        sizeof(*group->controls));
   group->controls[group->num_controls++] = control;
}

void cemu_group_add_input(cemu_group_t *group, enum cemu_translatability translate,
                          const char *name, const char *ui_name)
{
   push_control(group, CONTROL_REF_INPUT, translate, name, ui_name);
}

void cemu_group_add_output(cemu_group_t *group, enum cemu_translatability translate,
                           const char *name)
{
   push_control(group, CONTROL_REF_OUTPUT, translate, name, name);
}

void cemu_group_add_setting(cemu_group_t *group, cemu_setting_value_t *value,
                            enum cemu_setting_type type, const char *ini_name, double default_value)
{
   cemu_numeric_setting_t *const setting =
         (cemu_numeric_setting_t *)malloc(sizeof(cemu_numeric_setting_t));
   if (!setting)
      abort();
   cemu_numeric_setting_init(setting, value, type, ini_name, default_value);
   grow((void **)&group->numeric_settings, group->num_numeric_settings,
        &group->cap_numeric_settings, 4, sizeof(*group->numeric_settings));
   group->numeric_settings[group->num_numeric_settings++] = setting;
}

void cemu_group_add_virtual_notch_setting(cemu_group_t *group, cemu_setting_value_t *value,
                                          double max_virtual_notch_deg)
{
   /* Snap the thumbstick position to the nearest octagonal axis, up to max_virtual_notch_deg. */
   (void)max_virtual_notch_deg;
   cemu_group_add_setting(group, value, CEMU_SETTING_DOUBLE, "Virtual Notches", 0);
}

void cemu_group_add_deadzone_setting(cemu_group_t *group, cemu_setting_value_t *value,
                                     double maximum_deadzone)
{
   /* Input strength to ignore and remap, up to maximum_deadzone percent */
   (void)maximum_deadzone;
   cemu_group_add_setting(group, value, CEMU_SETTING_DOUBLE, "Dead Zone", 0);
}

static void free_attachments(cemu_group_t *group)
{
   uint32_t i;
   for (i = 0; i < group->u.attachments.count; i++)
      group->u.attachments.items[i]->ops->destroy(group->u.attachments.items[i]);
   cemu_setting_value_deinit(&group->u.attachments.selection_value);
}

void cemu_group_deinit(cemu_group_t *group)
{
   int i;
   if (group->type == CEMU_GROUP_ATTACHMENTS)
      free_attachments(group);
   if (group->reshape_kind != CEMU_RESHAPE_NONE)
      cemu_reshape_deinit(group);
   for (i = 0; i < group->num_numeric_settings; i++)
   {
      /* the values are the group's own, but for those of its owner */
      free(group->numeric_settings[i]);
   }
   free(group->numeric_settings);
   for (i = 0; i < group->num_controls; i++)
   {
      control_ref_deinit(&group->controls[i]->ref);
      free(group->controls[i]);
   }
   free(group->controls);
   free(group->enabled_setting);
   cemu_setting_value_deinit(&group->enabled);
   group->numeric_settings = NULL;
   group->num_numeric_settings = 0;
   group->controls = NULL;
   group->num_controls = 0;
   group->enabled_setting = NULL;

   /* The values the group's types keep in it */
   switch (group->type)
   {
      case CEMU_GROUP_STICK:
         cemu_setting_value_deinit(&group->u.stick.virtual_notch);
         cemu_setting_value_deinit(&group->u.stick.gate_size);
         break;
      case CEMU_GROUP_FORCE:
         cemu_setting_value_deinit(&group->u.force.distance);
         cemu_setting_value_deinit(&group->u.force.speed);
         cemu_setting_value_deinit(&group->u.force.return_speed);
         cemu_setting_value_deinit(&group->u.force.angle);
         break;
      case CEMU_GROUP_TILT:
         cemu_setting_value_deinit(&group->u.tilt.max_angle);
         cemu_setting_value_deinit(&group->u.tilt.max_rotational_velocity);
         break;
      case CEMU_GROUP_CURSOR:
         cemu_setting_value_deinit(&group->u.cursor.yaw);
         cemu_setting_value_deinit(&group->u.cursor.pitch);
         cemu_setting_value_deinit(&group->u.cursor.vertical_offset);
         cemu_setting_value_deinit(&group->u.cursor.relative);
         cemu_setting_value_deinit(&group->u.cursor.autohide);
         break;
      case CEMU_GROUP_SHAKE:
         cemu_setting_value_deinit(&group->u.shake.deadzone);
         cemu_setting_value_deinit(&group->u.shake.intensity);
         cemu_setting_value_deinit(&group->u.shake.frequency);
         break;
      case CEMU_GROUP_MIXED_TRIGGERS:
         cemu_setting_value_deinit(&group->u.mixed_triggers.threshold);
         cemu_setting_value_deinit(&group->u.mixed_triggers.deadzone);
         break;
      case CEMU_GROUP_TRIGGERS:
      case CEMU_GROUP_SLIDER:
         cemu_setting_value_deinit(&group->u.triggers.deadzone);
         break;
      case CEMU_GROUP_IMU_CURSOR:
         cemu_setting_value_deinit(&group->u.imu_cursor.yaw);
         cemu_setting_value_deinit(&group->u.imu_cursor.accel_weight);
         break;
      case CEMU_GROUP_IMU_GYROSCOPE:
         cemu_setting_value_deinit(&group->u.gyro.deadzone);
         cemu_setting_value_deinit(&group->u.gyro.calibration_period);
         break;
      default:
         break;
   }
}

void cemu_group_set_control_expression(cemu_group_t *group, int index, const char *expression)
{
   if (index >= 0 && index < group->num_controls)
      control_ref_set_expression(&group->controls[index]->ref, expression, strlen(expression));
}

bool cemu_group_inputs_bound(const cemu_group_t *group)
{
   int i;
   for (i = 0; i < group->num_controls; i++)
   {
      if (control_ref_bound_count(&group->controls[i]->ref) > 0)
         return true;
   }
   return false;
}

/* What every group does with its controls and settings */
void cemu_group_load_default(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char prefix[CEMU_INI_KEY_SIZE];
   char key[CEMU_INI_KEY_SIZE];
   int i;
   ini_join_key(prefix, sizeof(prefix), base, group->name, "/");

   if (group->enabled_setting)
      cemu_numeric_setting_load(group->enabled_setting, section, prefix);

   for (i = 0; i < group->num_numeric_settings; i++)
      cemu_numeric_setting_load(group->numeric_settings[i], section, prefix);

   for (i = 0; i < group->num_controls; i++)
   {
      cemu_control_t *const c = group->controls[i];
      double range = 100.0;
      /* control expression */
      ini_join_key(key, sizeof(key), prefix, c->name, "");
      cemu_load_expression(section, key, &c->ref);

      /* range */
      ini_join_key(key, sizeof(key), prefix, c->name, "/Range");
      ini_section_get_double(section, key, &range, 100.0);
      control_ref_set_range(&c->ref, range / 100);
   }
}

void cemu_group_save_default(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char prefix[CEMU_INI_KEY_SIZE];
   char key[CEMU_INI_KEY_SIZE];
   int i;
   ini_join_key(prefix, sizeof(prefix), base, group->name, "/");

   if (group->enabled_setting)
      cemu_numeric_setting_save(group->enabled_setting, section, prefix);

   for (i = 0; i < group->num_numeric_settings; i++)
      cemu_numeric_setting_save(group->numeric_settings[i], section, prefix);

   for (i = 0; i < group->num_controls; i++)
   {
      cemu_control_t *const c = group->controls[i];
      /* control expression */
      if (ini_join_key(key, sizeof(key), prefix, c->name, ""))
         cemu_save_expression(section, key, &c->ref, "");

      /* range */
      if (ini_join_key(key, sizeof(key), prefix, c->name, "/Range"))
      {
         const double range = control_ref_get_range(&c->ref) * 100.0;
         if (range != 100.0)
            ini_section_set_double(section, key, range);
         else
            ini_section_delete(section, key, strlen(key));
      }
   }
}

static void update_references_default(cemu_group_t *group, expr_env_t *env)
{
   int i;
   if (group->enabled_setting)
      control_ref_update(&group->enabled.input, env);
   for (i = 0; i < group->num_controls; i++)
      control_ref_update(&group->controls[i]->ref, env);
   for (i = 0; i < group->num_numeric_settings; i++)
      control_ref_update(&group->numeric_settings[i]->value->input, env);
}

static void attachments_load(cemu_group_t *group, struct ini_section *section, const char *base);
static void attachments_save(cemu_group_t *group, struct ini_section *section, const char *base);

void cemu_group_load(cemu_group_t *group, struct ini_section *section, const char *base)
{
   if (group->reshape_kind != CEMU_RESHAPE_NONE)
      cemu_reshape_load(group, section, base);
   else if (group->type == CEMU_GROUP_ATTACHMENTS)
      attachments_load(group, section, base);
   else
      cemu_group_load_default(group, section, base);
}

void cemu_group_save(cemu_group_t *group, struct ini_section *section, const char *base)
{
   if (group->reshape_kind != CEMU_RESHAPE_NONE)
      cemu_reshape_save(group, section, base);
   else if (group->type == CEMU_GROUP_ATTACHMENTS)
      attachments_save(group, section, base);
   else
      cemu_group_save_default(group, section, base);
}

void cemu_group_update_references(cemu_group_t *group, expr_env_t *env)
{
   update_references_default(group, env);
   if (group->type == CEMU_GROUP_ATTACHMENTS)
   {
      uint32_t i;
      control_ref_update(&group->u.attachments.selection_value.input, env);
      for (i = 0; i < group->u.attachments.count; i++)
         cemu_container_update_references(group->u.attachments.items[i], env);
   }
}

/* ---- Buttons ---- */

void cemu_buttons_init(cemu_group_t *group, const char *ini_name, const char *ui_name)
{
   cemu_group_init(group, ini_name, ui_name, CEMU_GROUP_BUTTONS, CEMU_ALWAYS_ENABLED);
}

void cemu_buttons_get_state_u8(cemu_group_t *group, uint8_t *buttons, const uint8_t *bitmasks)
{
   int i;
   for (i = 0; i < group->num_controls; i++)
      *buttons |= (uint8_t)(bitmasks[i] * cemu_control_pressed(group->controls[i]));
}

void cemu_buttons_get_state_u16(cemu_group_t *group, uint16_t *buttons, const uint16_t *bitmasks)
{
   int i;
   for (i = 0; i < group->num_controls; i++)
      *buttons |= (uint16_t)(bitmasks[i] * cemu_control_pressed(group->controls[i]));
}

void cemu_buttons_get_state_u32(cemu_group_t *group, uint32_t *buttons, const uint32_t *bitmasks)
{
   int i;
   for (i = 0; i < group->num_controls; i++)
      *buttons |= bitmasks[i] * (uint32_t)cemu_control_pressed(group->controls[i]);
}

/* ---- Settings-modifying buttons ---- */

void cemu_modify_settings_init(cemu_group_t *group, const char *name)
{
   cemu_buttons_init(group, name, name);
}

void cemu_modify_settings_add_input(cemu_group_t *group, const char *button_name, bool toggle)
{
   if (group->num_controls >= CEMU_MAX_HOTKEYS)
      return;
   group->u.modify.hotkeys[group->num_controls].toggle = toggle;
   cemu_group_add_input(group, CEMU_TRANSLATE, button_name, button_name);
}

void cemu_modify_settings_update(cemu_group_t *group)
{
   int i;
   for (i = 0; i < group->num_controls; ++i)
   {
      const bool state = cemu_control_pressed(group->controls[i]);
      if (!group->u.modify.hotkeys[i].toggle)
         group->u.modify.hotkeys[i].active = state;
      else
      {
         /* Toggled once past the threshold, then left as it is until released (loading savestates
          * does not toggle it) */
         if (!group->u.modify.hotkeys[i].threshold_passed && state)
         {
            group->u.modify.hotkeys[i].active = !group->u.modify.hotkeys[i].active;
            common_log(COMMON_LOG_LNOTICE, COMMON_LOG_CORE, __FILE__, __LINE__, "%s: %s",
                       group->controls[i]->ui_name,
                       group->u.modify.hotkeys[i].active ? "on" : "off");
            group->u.modify.hotkeys[i].threshold_passed = true;
         }
         if (!state)
            group->u.modify.hotkeys[i].threshold_passed = false;
      }
   }
}

/* ---- Triggers ---- */

void cemu_mixed_triggers_init(cemu_group_t *group, const char *name)
{
   cemu_group_init(group, name, name, CEMU_GROUP_MIXED_TRIGGERS, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.mixed_triggers.threshold);
   cemu_setting_value_init(&group->u.mixed_triggers.deadzone);
   cemu_group_add_deadzone_setting(group, &group->u.mixed_triggers.deadzone, 25);
   /* Input strength required for activation, 1 to 100 percent */
   cemu_group_add_setting(group, &group->u.mixed_triggers.threshold, CEMU_SETTING_DOUBLE,
                          "Threshold", 90);
}

void cemu_mixed_triggers_get_state(cemu_group_t *group, uint16_t *digital, const uint16_t *bitmasks,
                                   ControlState *analog, bool adjusted)
{
   const ControlState threshold = cemu_setting_get_double(&group->u.mixed_triggers.threshold) / 100;
   ControlState deadzone = cemu_setting_get_double(&group->u.mixed_triggers.deadzone) / 100;
   const int trigger_count = group->num_controls / 2;
   int i;

   /* Raw values (used in UI) */
   if (!adjusted)
      deadzone = 0.0;

   for (i = 0; i != trigger_count; ++i)
   {
      const ControlState button_value =
            cemu_apply_deadzone(cemu_control_state(group->controls[i]), deadzone);
      ControlState analog_value =
            cemu_apply_deadzone(cemu_control_state(group->controls[trigger_count + i]), deadzone);
      if (1.0 < analog_value)
         analog_value = 1.0;

      /* Past the threshold: the analog fully on, and the button */
      if (button_value >= threshold)
      {
         analog_value = 1.0;
         *digital |= bitmasks[i];
      }
      analog[i] = analog_value;
   }
}

void cemu_triggers_init(cemu_group_t *group, const char *name)
{
   cemu_group_init(group, name, name, CEMU_GROUP_TRIGGERS, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.triggers.deadzone);
   cemu_group_add_deadzone_setting(group, &group->u.triggers.deadzone, 50);
}

void cemu_triggers_get_state(cemu_group_t *group, ControlState *out, size_t count)
{
   const size_t trigger_count = (size_t)group->num_controls;
   const ControlState deadzone = cemu_setting_get_double(&group->u.triggers.deadzone) / 100;
   size_t i;
   for (i = 0; i < count; ++i)
   {
      ControlState state = 0;
      if (i < trigger_count)
      {
         state = cemu_apply_deadzone(cemu_control_state(group->controls[i]), deadzone);
         if (state > 1.0)
            state = 1.0;
      }
      out[i] = state;
   }
}

void cemu_slider_init(cemu_group_t *group, const char *name, const char *ui_name)
{
   cemu_group_init(group, name, ui_name, CEMU_GROUP_SLIDER, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.triggers.deadzone);
   cemu_group_add_input(group, CEMU_TRANSLATE, "Left", "Left");
   cemu_group_add_input(group, CEMU_TRANSLATE, "Right", "Right");
   cemu_group_add_deadzone_setting(group, &group->u.triggers.deadzone, 50);
}

ControlState cemu_slider_get_state(cemu_group_t *group)
{
   const ControlState deadzone = cemu_setting_get_double(&group->u.triggers.deadzone) / 100;
   const ControlState state =
         cemu_control_state(group->controls[1]) - cemu_control_state(group->controls[0]);
   const ControlState value = cemu_apply_deadzone(state, deadzone);
   const ControlState low = value > -1.0 ? value : -1.0;
   return low < 1.0 ? low : 1.0;
}

/* ---- IR passthrough ---- */

void cemu_ir_passthrough_init(cemu_group_t *group, const char *name, const char *ui_name)
{
   static const char *const names[] = {
         "Object 1 X", "Object 1 Y", "Object 1 Size", "Object 2 X", "Object 2 Y", "Object 2 Size",
         "Object 3 X", "Object 3 Y", "Object 3 Size", "Object 4 X", "Object 4 Y", "Object 4 Size"};
   size_t i;
   cemu_group_init(group, name, ui_name, CEMU_GROUP_IR_PASSTHROUGH, CEMU_DISABLED);
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, names[i], names[i]);
}

ControlState cemu_ir_passthrough_x(cemu_group_t *group, size_t object_index)
{
   return cemu_control_state(group->controls[object_index * 3 + 0]);
}

ControlState cemu_ir_passthrough_y(cemu_group_t *group, size_t object_index)
{
   return cemu_control_state(group->controls[object_index * 3 + 1]);
}

ControlState cemu_ir_passthrough_size(cemu_group_t *group, size_t object_index)
{
   return cemu_control_state(group->controls[object_index * 3 + 2]);
}

/* ---- IMU ---- */

static void add_inputs(cemu_group_t *group, const char *const *names, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, names[i], names[i]);
}

void cemu_imu_accelerometer_init(cemu_group_t *group, const char *name, const char *ui_name)
{
   static const char *const names[] = {"Up", "Down", "Left", "Right", "Forward", "Backward"};
   cemu_group_init(group, name, ui_name, CEMU_GROUP_IMU_ACCELEROMETER, CEMU_ALWAYS_ENABLED);
   add_inputs(group, names, 6);
}

bool cemu_imu_accelerometer_get_state(cemu_group_t *group, common_vec3_t *state)
{
   cemu_control_t **const c = group->controls;
   if (!cemu_group_inputs_bound(group))
      return false;
   state->x = (float)(cemu_control_state(c[2]) - cemu_control_state(c[3]));
   state->y = (float)(cemu_control_state(c[5]) - cemu_control_state(c[4]));
   state->z = (float)(cemu_control_state(c[0]) - cemu_control_state(c[1]));
   return true;
}

void cemu_imu_cursor_init(cemu_group_t *group, const char *name, const char *ui_name)
{
#ifdef ANDROID
   /* With an accelerometer and gyroscope it would keep touch controls, which generally work
    * better, from pointing */
   cemu_group_init(group, name, ui_name, CEMU_GROUP_IMU_CURSOR, CEMU_DISABLED);
#else
   cemu_group_init(group, name, ui_name, CEMU_GROUP_IMU_CURSOR, CEMU_ENABLED);
#endif
   cemu_setting_value_init(&group->u.imu_cursor.yaw);
   cemu_setting_value_init(&group->u.imu_cursor.accel_weight);
   cemu_group_add_input(group, CEMU_TRANSLATE, "Recenter", "Recenter");
   /* Defaults reach the screen edges in most games including the Wii Menu: clamping of rotation
    * about the yaw axis, 0 to 360 degrees */
   cemu_group_add_setting(group, &group->u.imu_cursor.yaw, CEMU_SETTING_DOUBLE, "Total Yaw", 25);
   /* Influence of accelerometer data on pitch and roll, 0 to 100 percent: higher values reduce
    * drift at the cost of noise */
   cemu_group_add_setting(group, &group->u.imu_cursor.accel_weight, CEMU_SETTING_DOUBLE,
                          "Accelerometer Influence", 2);
}

ControlState cemu_imu_cursor_total_yaw(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.imu_cursor.yaw) * CEMU_TAU / 360;
}

ControlState cemu_imu_cursor_accel_weight(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.imu_cursor.accel_weight) / 100;
}

#define MAXIMUM_CALIBRATION_DURATION ((int64_t)60 * 60 * 1000000)
#define WORST_ACCEPTABLE_CALIBRATION_UPDATE_FREQUENCY 25

static int64_t clock_now(void)
{
   return (int64_t)frame_clock_time_us();
}

void cemu_imu_gyroscope_init(cemu_group_t *group, const char *name, const char *ui_name)
{
   static const char *const names[] = {"Pitch Up",   "Pitch Down", "Roll Left",
                                       "Roll Right", "Yaw Left",   "Yaw Right"};
   cemu_group_init(group, name, ui_name, CEMU_GROUP_IMU_GYROSCOPE, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.gyro.deadzone);
   cemu_setting_value_init(&group->u.gyro.calibration_period);
   group->u.gyro.calibration_period_start = clock_now();
   add_inputs(group, names, 6);
   /* Angular velocity to ignore and remap, 0 to 180 degrees per second */
   cemu_group_add_setting(group, &group->u.gyro.deadzone, CEMU_SETTING_DOUBLE, "Dead Zone", 2);
   /* Time period of stable input to trigger calibration, 0 to 30 seconds (zero to disable) */
   cemu_group_add_setting(group, &group->u.gyro.calibration_period, CEMU_SETTING_DOUBLE,
                          "Calibration Period", 3);
}

ControlState cemu_imu_gyroscope_deadzone(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.gyro.deadzone) / 360 * CEMU_TAU;
}

static void push_running_mean(common_vec3_t *mean, size_t *count, common_vec3_t x)
{
   ++*count;
   *mean = common_vec3_add(*mean, common_vec3_div(common_vec3_sub(x, *mean), (float)*count));
}

static void gyro_restart_calibration(cemu_group_t *group)
{
   group->u.gyro.calibration_period_start = clock_now();
   memset(&group->u.gyro.running_calibration, 0, sizeof(group->u.gyro.running_calibration));
   group->u.gyro.running_calibration_count = 0;
}

static void gyro_update_calibration(cemu_group_t *group, const common_vec3_t *state)
{
   const int64_t now = clock_now();
   const double calibration_period = cemu_setting_get_double(&group->u.gyro.calibration_period);
   int64_t calibration_duration;

   /* A zero calibration time: the user chose not to calibrate */
   if (!calibration_period)
   {
      memset(&group->u.gyro.calibration, 0, sizeof(group->u.gyro.calibration));
      gyro_restart_calibration(group);
      return;
   }

   /* With no running calibration a new gyro was just mapped or calibration was just enabled: the
    * current state is a calibration, often better than zeros. */
   if (!group->u.gyro.running_calibration_count)
      group->u.gyro.calibration = *state;
   else
   {
      const double calibration_freq =
            group->u.gyro.running_calibration_count /
            ((double)(now - group->u.gyro.calibration_period_start) / 1000000.0);
      const common_vec3_t current_difference =
            common_vec3_sub(*state, group->u.gyro.running_calibration);
      const double deadzone = cemu_imu_gyroscope_deadzone(group);
      int i;
      bool outside = false;
      for (i = 0; i < 3; i++)
      {
         if (fabsf(current_difference.data[i]) > deadzone)
            outside = true;
      }

      /* The required calibration update frequency, and the data within deadzone distance of the
       * mean stable value */
      if (calibration_freq < WORST_ACCEPTABLE_CALIBRATION_UPDATE_FREQUENCY || outside)
         gyro_restart_calibration(group);
   }

   /* Update running mean stable value. */
   push_running_mean(&group->u.gyro.running_calibration, &group->u.gyro.running_calibration_count,
                     *state);

   /* Apply calibration after configured time. */
   calibration_duration = now - group->u.gyro.calibration_period_start;
   if ((double)calibration_duration / 1000000.0 >= calibration_period)
   {
      group->u.gyro.calibration = group->u.gyro.running_calibration;
      if (calibration_duration >= MAXIMUM_CALIBRATION_DURATION)
      {
         gyro_restart_calibration(group);
         push_running_mean(&group->u.gyro.running_calibration,
                           &group->u.gyro.running_calibration_count, group->u.gyro.calibration);
      }
   }
}

common_vec3_t cemu_imu_gyroscope_raw_state(cemu_group_t *group)
{
   cemu_control_t **const c = group->controls;
   return common_vec3_make((float)(cemu_control_state(c[1]) - cemu_control_state(c[0])),
                           (float)(cemu_control_state(c[2]) - cemu_control_state(c[3])),
                           (float)(cemu_control_state(c[4]) - cemu_control_state(c[5])));
}

bool cemu_imu_gyroscope_get_state(cemu_group_t *group, common_vec3_t *out, bool update)
{
   common_vec3_t state;
   int i;
   if (!cemu_group_inputs_bound(group))
   {
      if (update)
      {
         /* Set calibration to zero. */
         memset(&group->u.gyro.calibration, 0, sizeof(group->u.gyro.calibration));
         gyro_restart_calibration(group);
      }
      return false;
   }

   state = cemu_imu_gyroscope_raw_state(group);

   /* With the input gate closed, calibration would settle on zeros */
   if (update && control_ref_get_input_gate())
      gyro_update_calibration(group, &state);

   state = common_vec3_sub(state, group->u.gyro.calibration);

   /* Apply "deadzone". */
   for (i = 0; i < 3; i++)
      state.data[i] *= fabsf(state.data[i]) > cemu_imu_gyroscope_deadzone(group);

   *out = state;
   return true;
}

/* ---- Shake ---- */

void cemu_shake_init(cemu_group_t *group, const char *name, ControlState default_intensity_scale)
{
   cemu_group_init(group, name, name, CEMU_GROUP_SHAKE, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.shake.deadzone);
   cemu_setting_value_init(&group->u.shake.intensity);
   cemu_setting_value_init(&group->u.shake.frequency);
   /* 3D axes, used when mapping motion controls */
   cemu_group_add_input(group, CEMU_TRANSLATE, "X", "X");
   cemu_group_add_input(group, CEMU_TRANSLATE, "Y", "Y");
   cemu_group_add_input(group, CEMU_TRANSLATE, "Z", "Z");
   cemu_group_add_deadzone_setting(group, &group->u.shake.deadzone, 50);
   /* Total travel distance in centimeters, -50 to 50: negative values reverse the initial
    * direction of movement */
   cemu_group_add_setting(group, &group->u.shake.intensity, CEMU_SETTING_DOUBLE, "Intensity",
                          10 * default_intensity_scale);
   /* Approximate number of up/down movements in one second, 1 to 20 */
   cemu_group_add_setting(group, &group->u.shake.frequency, CEMU_SETTING_DOUBLE, "Frequency", 6);
}

ControlState cemu_shake_deadzone(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.shake.deadzone) / 100;
}

ControlState cemu_shake_intensity(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.shake.intensity) / 100;
}

ControlState cemu_shake_frequency(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.shake.frequency);
}

common_vec3_t cemu_shake_get_state(cemu_group_t *group, bool adjusted)
{
   const float x = (float)cemu_control_state(group->controls[0]);
   const float y = (float)cemu_control_state(group->controls[1]);
   const float z = (float)cemu_control_state(group->controls[2]);
   common_vec3_t result = common_vec3_make(x, y, z);
   /* Unadjusted values are used in UI. */
   if (adjusted)
   {
      int i;
      for (i = 0; i < 3; i++)
         result.data[i] = cemu_apply_deadzone_f(result.data[i], (float)cemu_shake_deadzone(group));
   }
   return result;
}

/* ---- Containers ---- */

void cemu_container_init(cemu_container_t *container, const cemu_container_ops_t *ops)
{
   container->ops = ops;
   container->groups = NULL;
   container->num_groups = 0;
   container->cap_groups = 0;
}

void cemu_container_deinit(cemu_container_t *container)
{
   int i;
   for (i = 0; i < container->num_groups; i++)
      cemu_group_free(container->groups[i]);
   free(container->groups);
   container->groups = NULL;
   container->num_groups = 0;
}

void cemu_container_add_group(cemu_container_t *container, cemu_group_t *group)
{
   grow((void **)&container->groups, container->num_groups, &container->cap_groups, 16,
        sizeof(*container->groups));
   container->groups[container->num_groups++] = group;
}

void cemu_container_load(cemu_container_t *container, struct ini_section *section, const char *base)
{
   int i;
   for (i = 0; i < container->num_groups; i++)
      cemu_group_load(container->groups[i], section, base);
}

void cemu_container_save(cemu_container_t *container, struct ini_section *section, const char *base)
{
   int i;
   for (i = 0; i < container->num_groups; i++)
      cemu_group_save(container->groups[i], section, base);
}

void cemu_container_update_references(cemu_container_t *container, expr_env_t *env)
{
   int i;
   for (i = 0; i < container->num_groups; i++)
      cemu_group_update_references(container->groups[i], env);
}

/* ---- Attachments ---- */

void cemu_attachments_init(cemu_group_t *group, const char *name)
{
   cemu_group_init(group, name, name, CEMU_GROUP_ATTACHMENTS, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.attachments.selection_value);
   cemu_numeric_setting_init(&group->u.attachments.selection_setting,
                             &group->u.attachments.selection_value, CEMU_SETTING_INT, "", 0);
}

void cemu_attachments_add(cemu_group_t *group, cemu_container_t *attachment)
{
   if (group->u.attachments.count < CEMU_MAX_ATTACHMENTS)
      group->u.attachments.items[group->u.attachments.count++] = attachment;
   else
      attachment->ops->destroy(attachment);
}

uint32_t cemu_attachments_selected(cemu_group_t *group)
{
   /* This is originally an int, treat it as such */
   const int value = cemu_setting_get_int(&group->u.attachments.selection_value);
   if (value > 0 && (uint32_t)value < group->u.attachments.count)
      return (uint32_t)value;
   return 0;
}

void cemu_attachments_set_selected(cemu_group_t *group, uint32_t value)
{
   cemu_numeric_setting_set_value(&group->u.attachments.selection_setting, value);
}

static void attachments_load(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char key[CEMU_INI_KEY_SIZE];
   const char *attachment_text;
   uint32_t n;
   cemu_group_load_default(group, section, base);

   cemu_attachments_set_selected(group, 0);

   ini_join_key(key, sizeof(key), base, group->name, "");
   attachment_text = ini_section_get(section, key, strlen(key));
   if (!attachment_text)
      attachment_text = "";

   /* First the attachment string as an expression; one matching the name of one of the
    * attachments overrides that below. */
   control_ref_set_expression(&group->u.attachments.selection_value.input, attachment_text,
                              strlen(attachment_text));

   for (n = 0; n < group->u.attachments.count; n++)
   {
      cemu_container_t *const ai = group->u.attachments.items[n];
      const char *const attachment_name = ai->ops->name(ai);
      ini_join_key(key, sizeof(key), base, attachment_name, "/");
      cemu_container_load(ai, section, key);

      if (!strcmp(attachment_name, attachment_text))
         cemu_attachments_set_selected(group, n);
   }
}

static void attachments_save(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char key[CEMU_INI_KEY_SIZE];
   uint32_t i;
   cemu_group_save_default(group, section, base);

   if (!ini_join_key(key, sizeof(key), base, group->name, ""))
   {
   }
   else if (cemu_setting_is_simple(&group->u.attachments.selection_value))
   {
      cemu_container_t *const selected =
            group->u.attachments.items[cemu_attachments_selected(group)];
      const char *const attachment_name = selected->ops->name(selected);
      if (strcmp(attachment_name, "None"))
         ini_section_set_text(section, key, attachment_name);
      else
         ini_section_delete(section, key, strlen(key));
   }
   else
      cemu_save_expression(section, key, &group->u.attachments.selection_value.input, "None");

   for (i = 0; i < group->u.attachments.count; i++)
   {
      cemu_container_t *const ai = group->u.attachments.items[i];
      if (ini_join_key(key, sizeof(key), base, ai->ops->name(ai), "/"))
         cemu_container_save(ai, section, key);
   }
}

/* ---- Controllers ---- */

typedef struct default_device
{
   quiesce_node_t node; /* first: the free callback casts it back */
   ciface_device_qualifier_t qualifier;
} default_device_t;

static void free_default_device(quiesce_node_t *node)
{
   free(node);
}

void cemu_controller_init(cemu_controller_t *controller)
{
   memset(controller, 0, sizeof(*controller));
}

void cemu_controller_deinit(cemu_controller_t *controller)
{
   free(retro_atomic_exchange_ptr(&controller->default_device, NULL));
   /* the expressions still bound hold their variables */
   expr_variables_free(&controller->expression_vars);
}

bool cemu_controller_default_device_connected(const cemu_controller_t *controller)
{
   return retro_atomic_load_acquire_int(
                (retro_atomic_int_t *)&controller->default_device_is_connected) != 0;
}

ciface_device_qualifier_t cemu_controller_default_device(const cemu_controller_t *controller)
{
   ciface_device_qualifier_t qualifier;
   const default_device_t *d;
   quiesce_enter(ciface_input_quiesce());
   d = (const default_device_t *)retro_atomic_load_acquire_ptr(
         (retro_atomic_ptr_t *)&controller->default_device);
   if (d)
      qualifier = d->qualifier;
   else
      ciface_qualifier_init(&qualifier);
   quiesce_exit(ciface_input_quiesce());
   return qualifier;
}

void cemu_controller_set_default_device(cemu_controller_t *controller,
                                        const ciface_device_qualifier_t *qualifier)
{
   default_device_t *const d = (default_device_t *)calloc(1, sizeof(*d));
   void *old;
   if (!d)
      return;
   d->qualifier = *qualifier;
   old = retro_atomic_exchange_ptr(&controller->default_device, d);
   if (old)
      quiesce_retire(ciface_input_quiesce(), &((default_device_t *)old)->node, free_default_device);
}

static void rebind_now(cemu_controller_t *controller, cemu_container_t *groups)
{
   const ciface_device_qualifier_t default_device = cemu_controller_default_device(controller);
   expr_env_t env;
   retro_atomic_store_release_int(&controller->default_device_is_connected,
                                  ciface_has_connected_device(&default_device));
   env.default_device = &default_device;
   env.variables = &controller->expression_vars;
   cemu_container_update_references(groups, &env);
   expr_env_clean_unused_variables(&env);
}

void cemu_controller_update_references(cemu_controller_t *controller, cemu_container_t *groups)
{
   retro_atomic_store_release_int(&controller->rebind_requested, 1);
   /* Pairs with the fence below: either this thread finds the role free, or the thread that held
    * it sees the request. */
   retro_atomic_thread_fence_seq_cst();
   for (;;)
   {
      /* Someone else is rebinding: they see the request before they stop. */
      if (!retro_atomic_cas_int(&controller->rebinding, 0, 1))
         return;
      while (retro_atomic_exchange_int(&controller->rebind_requested, 0))
         rebind_now(controller, groups);
      retro_atomic_store_release_int(&controller->rebinding, 0);
      /* A request that came in after the last check, while this thread still held the role. */
      retro_atomic_thread_fence_seq_cst();
      if (!retro_atomic_load_seq_cst_int(&controller->rebind_requested))
         return;
   }
}

void cemu_controller_load(cemu_controller_t *controller, cemu_container_t *groups,
                          struct ini_section *section)
{
   const char *const defdev = ini_section_get(section, "Device", 6);
   if (defdev && *defdev)
   {
      ciface_device_qualifier_t qualifier;
      ciface_qualifier_from_string(&qualifier, defdev, strlen(defdev));
      cemu_controller_set_default_device(controller, &qualifier);
   }
   cemu_container_load(groups, section, "");
}

void cemu_controller_save(cemu_controller_t *controller, cemu_container_t *groups,
                          struct ini_section *section)
{
   const ciface_device_qualifier_t device = cemu_controller_default_device(controller);
   char text[256];
   const size_t len = ciface_qualifier_to_string(&device, text, sizeof(text));

   if (!len)
      ini_section_delete(section, "Device", 6);
   else if (len < sizeof(text))
      ini_section_set(section, "Device", 6, text, len);
   else
   {
      /* a name too long for the stack */
      char *const long_text = (char *)malloc(len + 1);
      if (long_text)
      {
         ciface_qualifier_to_string(&device, long_text, len + 1);
         ini_section_set(section, "Device", 6, long_text, len);
         free(long_text);
      }
   }

   cemu_container_save(groups, section, "");
}

void cemu_controller_load_defaults(cemu_controller_t *controller, cemu_container_t *groups)
{
   /* an empty section clears everything */
   struct ini_section section;
   ciface_device_qualifier_t default_device;
   ini_section_init(&section);
   cemu_controller_load(controller, groups, &section);
   ini_section_clear(&section);

   if (ciface_get_default_device(&default_device))
      cemu_controller_set_default_device(controller, &default_device);
}

void cemu_container_load_defaults(cemu_container_t *container)
{
   if (container->ops->load_defaults)
      container->ops->load_defaults(container);
   else
      cemu_controller_load_defaults(container->ops->controller(container), container);
}
