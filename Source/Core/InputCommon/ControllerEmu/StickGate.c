/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FrameClock.h"
#include "Common/StringUtil.h"
#include "Common/ValueText.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/ControllerInterface/CoreDeviceC.h"

#define CEMU_TAU 6.2831853071795865
#define CEMU_PI (CEMU_TAU / 2)

#define CALIBRATION_CONFIG_NAME "Calibration"
#define CALIBRATION_DEFAULT_VALUE 1.0
#define CALIBRATION_CONFIG_SCALE 100
#define CENTER_CONFIG_NAME "Center"
#define CENTER_CONFIG_SCALE 100

/* For relative cursor input: a speed that makes sense with the default range */
#define CURSOR_STEP_PER_SEC (0.01 * 200)
#define CURSOR_AUTO_HIDE_MS 2500
#define CURSOR_AUTO_HIDE_DEADZONE 0.001

/* The lesser and the greater as std::min and std::max pick them, and std::clamp's bounds */
static double min_d(double a, double b)
{
   return b < a ? b : a;
}

static double max_d(double a, double b)
{
   return a < b ? b : a;
}

static double clamp_d(double value, double low, double high)
{
   return min_d(max_d(value, low), high);
}

/* ---- Gates ---- */

ControlState cemu_stick_gate_radius_at_angle(const cemu_stick_gate_t *gate, double angle)
{
   switch (gate->shape)
   {
      case CEMU_GATE_OCTAGON:
      {
         const int sides = 8;
         const double sum_int_angles = (sides - 2) * CEMU_PI;
         const double half_int_angle = sum_int_angles / sides / 2;
         angle = fmod(angle, CEMU_TAU / sides);
         /* Solve ASA triangle using The Law of Sines: */
         return gate->size / sin(CEMU_PI - angle - half_int_angle) * sin(half_int_angle);
      }
      case CEMU_GATE_ROUND:
         return gate->size;
      case CEMU_GATE_SQUARE:
      default:
      {
         const double section_angle = CEMU_TAU / 4;
         return gate->size /
                cos(fmod(angle + section_angle / 2, section_angle) - section_angle / 2);
      }
   }
}

uint32_t cemu_stick_gate_ideal_sample_count(const cemu_stick_gate_t *gate)
{
   switch (gate->shape)
   {
      case CEMU_GATE_OCTAGON:
         return 8;
      case CEMU_GATE_ROUND:
         /* The "radius" is the same at every angle so a single sample is enough. */
         return 1;
      case CEMU_GATE_SQUARE:
      default:
         /* Because angle:0 points to the right we must use 8 samples for our square. */
         return 8;
   }
}

static ControlState square_radius(ControlState half_width, double angle)
{
   cemu_stick_gate_t gate;
   gate.shape = CEMU_GATE_SQUARE;
   gate.size = half_width;
   return cemu_stick_gate_radius_at_angle(&gate, angle);
}

/* ---- Geometry ---- */

/* The distance along ray to its intersection with the segment between two points; false,
 * leaving distance as it was, when there is none. */
static bool ray_line_intersection(common_dvec2_t ray, common_dvec2_t point1, common_dvec2_t point2,
                                  double *distance)
{
   const common_dvec2_t diff = common_dvec2_sub(point2, point1);
   const double dot = common_dvec2_dot(diff, common_dvec2_make(-ray.y, ray.x));
   double segment_position;
   if (fabs(dot) < 0.00001)
   {
      /* Both points are on top of each other. */
      return false;
   }

   segment_position = common_dvec2_dot(point1, common_dvec2_make(ray.y, -ray.x)) / dot;
   if (segment_position < -0.00001 || segment_position > 1.00001)
   {
      /* Ray does not pass through segment. */
      return false;
   }

   *distance = common_dvec2_cross(diff, common_dvec2_make(-point1.x, -point1.y)) / dot;
   return true;
}

static double nearest_notch(double angle, double virtual_notch_angle)
{
   const int sides = 8;
   const double rounding = CEMU_TAU / sides;
   const double closest_notch = round(angle / rounding) * rounding;
   const double angle_diff = fmod(angle - closest_notch + CEMU_PI, CEMU_TAU) - CEMU_PI;
   return fabs(angle_diff) < virtual_notch_angle / 2 ? closest_notch : angle;
}

static common_dvec2_t point_from_angle_and_length(double angle, double length)
{
   return common_dvec2_scale(common_dvec2_make(cos(angle), sin(angle)), length);
}

/* ---- The published shape ---- */

/* Calibration and center, read on every poll and set from the configuration: published whole,
 * so a poll never sees half of a change. */
typedef struct cemu_shape
{
   quiesce_node_t node; /* first: the free callback casts it back */
   cemu_calibration_t calibration;
   common_dvec2_t center;
} cemu_shape_t;

static const cemu_shape_t s_default_shape;

static void free_shape(quiesce_node_t *node)
{
   free(node);
}

/* Only inside the input quiesce */
static const cemu_shape_t *peek_shape(const cemu_group_t *group)
{
   const cemu_shape_t *const shape =
         (const cemu_shape_t *)retro_atomic_load_acquire_ptr((retro_atomic_ptr_t *)&group->shape);
   return shape ? shape : &s_default_shape;
}

/* Swaps in a copy of the current shape with the calibration, the center, or both, replaced */
static void edit_shape(cemu_group_t *group, const cemu_calibration_t *calibration,
                       const common_dvec2_t *center)
{
   quiesce_enter(ciface_input_quiesce());
   for (;;)
   {
      void *const cur = retro_atomic_load_acquire_ptr(&group->shape);
      const cemu_shape_t *from = cur ? (const cemu_shape_t *)cur : &s_default_shape;
      cemu_shape_t *const next = (cemu_shape_t *)malloc(sizeof(*next));
      if (!next)
         abort();
      memset(&next->node, 0, sizeof(next->node));
      next->calibration = calibration ? *calibration : from->calibration;
      next->center = center ? *center : from->center;
      if (retro_atomic_cas_ptr(&group->shape, cur, next))
      {
         if (cur)
            quiesce_retire(ciface_input_quiesce(), &((cemu_shape_t *)cur)->node, free_shape);
         break;
      }
      free(next);
   }
   quiesce_exit(ciface_input_quiesce());
}

/* ---- Reshapable groups ---- */

void cemu_reshape_init(cemu_group_t *group, enum cemu_reshape_kind kind)
{
   group->reshape_kind = (uint8_t)kind;
   cemu_setting_value_init(&group->reshape_deadzone);
   /* 50 is not always enough but users can set it to more with an expression */
   cemu_group_add_deadzone_setting(group, &group->reshape_deadzone, 50);
}

void cemu_reshape_deinit(cemu_group_t *group)
{
   free(retro_atomic_exchange_ptr(&group->shape, NULL));
   cemu_setting_value_deinit(&group->reshape_deadzone);
}

ControlState cemu_reshape_deadzone_percentage(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->reshape_deadzone) / 100;
}

ControlState cemu_calibration_radius_at_angle(const cemu_calibration_t *data, double angle)
{
   const double sample_pos = angle / CEMU_TAU * data->count;
   /* Interpolate the radius between 2 calibration samples. */
   const uint32_t sample1_index = (uint32_t)sample_pos % data->count;
   const uint32_t sample2_index = (sample1_index + 1) % data->count;
   const double sample1_angle = sample1_index * CEMU_TAU / data->count;
   const double sample2_angle = sample2_index * CEMU_TAU / data->count;
   /* There is no intersection when the points are on top of each other. */
   double radius = data->samples[sample1_index];
   ray_line_intersection(point_from_angle_and_length(angle, 1.0),
                         point_from_angle_and_length(sample1_angle, data->samples[sample1_index]),
                         point_from_angle_and_length(sample2_angle, data->samples[sample2_index]),
                         &radius);
   return radius;
}

ControlState cemu_reshape_virtual_notch_size(cemu_group_t *group)
{
   if (group->reshape_kind == CEMU_RESHAPE_OCTAGON_ANALOG_STICK)
      return cemu_setting_get_double(&group->u.stick.virtual_notch) * CEMU_TAU / 360;
   return 0.0;
}

ControlState cemu_reshape_gate_radius_at_angle(cemu_group_t *group, double angle)
{
   switch (group->reshape_kind)
   {
      case CEMU_RESHAPE_OCTAGON_ANALOG_STICK:
         return cemu_stick_gate_radius_at_angle(&group->u.stick.gate, angle) *
                cemu_setting_get_double(&group->u.stick.gate_size) / 100;
      case CEMU_RESHAPE_FORCE:
         /* Just a circle of the configured distance */
         return cemu_force_max_distance(group);
      case CEMU_RESHAPE_TILT:
         return square_radius(cemu_setting_get_double(&group->u.tilt.max_angle) / 180, angle);
      case CEMU_RESHAPE_CURSOR:
         return square_radius(1.0, angle);
      case CEMU_RESHAPE_ANALOG_STICK:
      default:
         return cemu_stick_gate_radius_at_angle(&group->u.stick.gate, angle);
   }
}

/* Normally the gate radius, unless a group does odd things with it (e.g. Tilt) */
ControlState cemu_reshape_default_input_radius_at_angle(cemu_group_t *group, double angle)
{
   switch (group->reshape_kind)
   {
      case CEMU_RESHAPE_FORCE:
         /* Just a circle of radius 1.0. */
         return 1.0;
      case CEMU_RESHAPE_TILT:
         /* Tilt uses the gate radius to adjust the tilt angle: the unadjusted square */
         return square_radius(1.0, angle);
      default:
         return cemu_reshape_gate_radius_at_angle(group, angle);
   }
}

ControlState cemu_reshape_input_radius_at_angle(cemu_group_t *group, double angle)
{
   const cemu_calibration_t *calibration;
   ControlState radius;
   quiesce_enter(ciface_input_quiesce());
   calibration = &peek_shape(group)->calibration;
   /* Handle the "default" state. */
   if (calibration->count == 0)
      radius = cemu_reshape_default_input_radius_at_angle(group, angle);
   else
      radius = cemu_calibration_radius_at_angle(calibration, angle);
   quiesce_exit(ciface_input_quiesce());
   return radius;
}

/* The modifier control of a stick or tilt group; null for others */
static cemu_control_t *modifier_input(const cemu_group_t *group)
{
   switch (group->reshape_kind)
   {
      case CEMU_RESHAPE_ANALOG_STICK:
      case CEMU_RESHAPE_OCTAGON_ANALOG_STICK:
      case CEMU_RESHAPE_TILT:
         return group->controls[4];
      default:
         return NULL;
   }
}

void cemu_reshape_set_calibration_from_gate(cemu_group_t *group, const cemu_stick_gate_t *gate)
{
   cemu_calibration_t calibration;
   const uint32_t count = cemu_stick_gate_ideal_sample_count(gate);
   uint32_t i;
   calibration.count = count < CEMU_CALIBRATION_MAX_SAMPLES ? count : CEMU_CALIBRATION_MAX_SAMPLES;
   for (i = 0; i < calibration.count; i++)
      calibration.samples[i] =
            cemu_stick_gate_radius_at_angle(gate, CEMU_TAU * i / calibration.count);
   cemu_reshape_set_calibration(group, &calibration);
}

cemu_calibration_t cemu_reshape_calibration(cemu_group_t *group)
{
   cemu_calibration_t calibration;
   quiesce_enter(ciface_input_quiesce());
   calibration = peek_shape(group)->calibration;
   quiesce_exit(ciface_input_quiesce());
   return calibration;
}

void cemu_reshape_set_calibration(cemu_group_t *group, const cemu_calibration_t *data)
{
   edit_shape(group, data, NULL);
}

common_dvec2_t cemu_reshape_center(cemu_group_t *group)
{
   common_dvec2_t center;
   quiesce_enter(ciface_input_quiesce());
   center = peek_shape(group)->center;
   quiesce_exit(ciface_input_quiesce());
   return center;
}

void cemu_reshape_load(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char prefix[CEMU_INI_KEY_SIZE];
   char key[CEMU_INI_KEY_SIZE];
   const char *found;
   char *load_str;
   /* Samples past the most a calibration holds are dropped */
   char *load_data[CEMU_CALIBRATION_MAX_SAMPLES];
   char *center_data[2];
   size_t load_count;
   cemu_calibration_t calibration;
   common_dvec2_t center;
   cemu_control_t *const modifier = modifier_input(group);
   uint32_t i;

   cemu_group_load_default(group, section, base);

   ini_join_key(prefix, sizeof(prefix), base, group->name, "/");

   /* The "Modifier" button's "Range" defaults to 50% instead of 100%. */
   if (modifier)
   {
      double range = 50.0;
      ini_join_key(key, sizeof(key), prefix, modifier->name, "/Range");
      ini_section_get_double(section, key, &range, 50.0);
      control_ref_set_range(&modifier->ref, range / 100);
   }

   ini_join_key(key, sizeof(key), prefix, CALIBRATION_CONFIG_NAME, "");
   found = ini_section_get(section, key, strlen(key));
   load_str = strdup(found ? found : "");
   if (!load_str)
      abort();
   load_count = common_string_split_in_place(load_str, strlen(load_str), ' ', load_data,
                                             CEMU_CALIBRATION_MAX_SAMPLES);
   calibration.count = load_count < CEMU_CALIBRATION_MAX_SAMPLES ? (uint32_t)load_count
                                                                 : CEMU_CALIBRATION_MAX_SAMPLES;
   for (i = 0; i < calibration.count; i++)
   {
      ControlState *const sample = &calibration.samples[i];
      *sample = CALIBRATION_DEFAULT_VALUE;
      if (common_value_parse_double(load_data[i], sample))
         *sample /= CALIBRATION_CONFIG_SCALE;
   }
   free(load_str);

   ini_join_key(key, sizeof(key), prefix, CENTER_CONFIG_NAME, "");
   found = ini_section_get(section, key, strlen(key));
   load_str = strdup(found ? found : "");
   if (!load_str)
      abort();
   center = common_dvec2_make(0, 0);
   if (common_string_split_in_place(load_str, strlen(load_str), ' ', center_data, 2) == 2)
   {
      if (common_value_parse_double(center_data[0], &center.x))
         center.x /= CENTER_CONFIG_SCALE;
      if (common_value_parse_double(center_data[1], &center.y))
         center.y /= CENTER_CONFIG_SCALE;
   }
   free(load_str);

   edit_shape(group, &calibration, &center);
}

void cemu_reshape_save(cemu_group_t *group, struct ini_section *section, const char *base)
{
   char prefix[CEMU_INI_KEY_SIZE];
   char key[CEMU_INI_KEY_SIZE];
   /* each sample as "%.2f", a space between */
   char *calibration_data;
   size_t length = 0;
   char center_data[64];
   cemu_control_t *const modifier = modifier_input(group);
   cemu_calibration_t calibration;
   common_dvec2_t center;
   uint32_t i;

   cemu_group_save_default(group, section, base);

   if (!ini_join_key(prefix, sizeof(prefix), base, group->name, "/"))
      return;

   /* The "Modifier" button's "Range" defaults to 50% instead of 100%. */
   if (modifier && ini_join_key(key, sizeof(key), prefix, modifier->name, "/Range"))
   {
      const double range = control_ref_get_range(&modifier->ref) * 100;
      if (range != 50.0)
         ini_section_set_double(section, key, range);
      else
         ini_section_delete(section, key, strlen(key));
   }

   calibration = cemu_reshape_calibration(group);
   center = cemu_reshape_center(group);
   calibration_data = (char *)malloc(calibration.count * 32 + 1);
   if (!calibration_data)
      abort();
   calibration_data[0] = '\0';
   for (i = 0; i < calibration.count; i++)
   {
      char text[32];
      common_string_format(text, sizeof(text), "%s%.2f", length ? " " : "",
                           (double)(calibration.samples[i] * CALIBRATION_CONFIG_SCALE));
      memcpy(calibration_data + length, text, strlen(text) + 1);
      length += strlen(text);
   }
   if (ini_join_key(key, sizeof(key), prefix, CALIBRATION_CONFIG_NAME, ""))
   {
      if (length)
         ini_section_set_text(section, key, calibration_data);
      else
         ini_section_delete(section, key, strlen(key));
   }
   free(calibration_data);

   /* Save center value. */
   common_string_format(center_data, sizeof(center_data), "%.2f %.2f",
                        (double)(center.x * CENTER_CONFIG_SCALE),
                        (double)(center.y * CENTER_CONFIG_SCALE));
   if (ini_join_key(key, sizeof(key), prefix, CENTER_CONFIG_NAME, ""))
   {
      if (strcmp(center_data, "0.00 0.00"))
         ini_section_set_text(section, key, center_data);
      else
         ini_section_delete(section, key, strlen(key));
   }
}

static common_dvec2_t reshape(cemu_group_t *group, ControlState x, ControlState y,
                              ControlState modifier, ControlState clamp)
{
   common_dvec2_t center;
   ControlState angle;
   ControlState input_max_dist;
   ControlState gate_max_dist;
   ControlState max_dist;
   ControlState dist;
   double virtual_notch_size;

   quiesce_enter(ciface_input_quiesce());
   center = peek_shape(group)->center;
   quiesce_exit(ciface_input_quiesce());
   x -= center.x;
   y -= center.y;

   /* Run even if both x and y are zero: atan2(0, 0) is a valid non-NaN value, and with dist zero
    * the exact one (which depends on the signs) does not matter. The AtAngle functions take no
    * negative angles. */
   angle = atan2(y, x) + CEMU_TAU;

   input_max_dist = cemu_reshape_input_radius_at_angle(group, angle);
   gate_max_dist = cemu_reshape_gate_radius_at_angle(group, angle);

   /* A zero input radius (from calibration) applies no scaling, rather than dividing by zero. */
   max_dist = input_max_dist ? input_max_dist : gate_max_dist;

   dist = common_dvec2_length(common_dvec2_make(x, y)) / max_dist;

   virtual_notch_size = cemu_reshape_virtual_notch_size(group);

   if (virtual_notch_size > 0.0 && dist >= CEMU_MINIMUM_NOTCH_DISTANCE)
   {
      angle = nearest_notch(angle, virtual_notch_size);
      gate_max_dist = cemu_reshape_gate_radius_at_angle(group, angle);
   }

   /* A pressed modifier scales the distance by its value, which its "range" setting, 50% by
    * default, affects. */
   if (modifier)
      dist *= modifier;

   /* Apply deadzone as a percentage of the user-defined calibration shape/size: */
   dist = cemu_apply_deadzone(dist, cemu_reshape_deadzone_percentage(group));

   /* Scale to the gate shape/radius: */
   dist *= gate_max_dist;

   return common_dvec2_make(clamp_d(cos(angle) * dist, -clamp, clamp),
                            clamp_d(sin(angle) * dist, -clamp, clamp));
}

common_dvec2_t cemu_reshape_state(cemu_group_t *group, bool adjusted)
{
   cemu_control_t **const c = group->controls;
   const ControlState y = cemu_control_state(c[0]) - cemu_control_state(c[1]);
   const ControlState x = cemu_control_state(c[3]) - cemu_control_state(c[2]);
   cemu_control_t *modifier;

   /* Raw values (used in UI) */
   if (!adjusted)
      return common_dvec2_make(x, y);

   modifier = modifier_input(group);
   return reshape(group, x, y, modifier ? cemu_control_state(modifier) : 0.0, 1.0);
}

/* ---- Analog sticks ---- */

static void add_directions(cemu_group_t *group)
{
   static const char *const directions[] = {"Up", "Down", "Left", "Right"};
   int i;
   for (i = 0; i < 4; i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, directions[i], directions[i]);
}

static void stick_init(cemu_group_t *group, const char *name, const char *ui_name,
                       const cemu_stick_gate_t *gate, enum cemu_reshape_kind kind)
{
   cemu_group_init(group, name, ui_name, CEMU_GROUP_STICK, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.stick.virtual_notch);
   cemu_setting_value_init(&group->u.stick.gate_size);
   group->u.stick.gate = *gate;
   cemu_reshape_init(group, kind);
   add_directions(group);
   cemu_group_add_input(group, CEMU_TRANSLATE, "Modifier", "Modifier");
}

void cemu_analog_stick_init(cemu_group_t *group, const char *name, const char *ui_name,
                            const cemu_stick_gate_t *gate)
{
   stick_init(group, name, ui_name, gate, CEMU_RESHAPE_ANALOG_STICK);
}

void cemu_octagon_analog_stick_init(cemu_group_t *group, const char *name, const char *ui_name,
                                    ControlState gate_radius)
{
   cemu_stick_gate_t gate;
   gate.shape = CEMU_GATE_OCTAGON;
   gate.size = 1.0;
   stick_init(group, name, ui_name, &gate, CEMU_RESHAPE_OCTAGON_ANALOG_STICK);
   cemu_group_add_virtual_notch_setting(group, &group->u.stick.virtual_notch, 45);
   /* Adjusts target radius of simulated stick gate, 0.01 to 100 percent */
   cemu_group_add_setting(group, &group->u.stick.gate_size, CEMU_SETTING_DOUBLE, "Gate Size",
                          gate_radius * 100);
}

/* ---- Force ---- */

void cemu_force_init(cemu_group_t *group, const char *name)
{
   static const char *const names[] = {"Up", "Down", "Left", "Right", "Forward", "Backward"};
   int i;
   cemu_group_init(group, name, name, CEMU_GROUP_FORCE, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.force.distance);
   cemu_setting_value_init(&group->u.force.speed);
   cemu_setting_value_init(&group->u.force.return_speed);
   cemu_setting_value_init(&group->u.force.angle);
   cemu_reshape_init(group, CEMU_RESHAPE_FORCE);
   for (i = 0; i < 6; i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, names[i], names[i]);

   /* Distance of travel from neutral position, 1 to 100 cm */
   cemu_group_add_setting(group, &group->u.force.distance, CEMU_SETTING_DOUBLE, "Distance", 50);
   /* The speeds give a maximum jerk (change in acceleration), over a travel distance of 1 meter;
    * values result in an exponentially increasing jerk. 40 m/s is about the speed of the head of
    * a golf club, and games seem not even to detect motions that fast. Peak velocity of outward
    * swing movements, 1 to 40 m/s: */
   cemu_group_add_setting(group, &group->u.force.speed, CEMU_SETTING_DOUBLE, "Speed", 16);
   /* Peak velocity of movements to neutral position, 1 to 40 m/s: a "slow return" that won't
    * trigger additional actions */
   cemu_group_add_setting(group, &group->u.force.return_speed, CEMU_SETTING_DOUBLE, "Return Speed",
                          2);
   /* Rotation applied at extremities of swing, 1 to 180 degrees */
   cemu_group_add_setting(group, &group->u.force.angle, CEMU_SETTING_DOUBLE, "Angle", 90);
}

ControlState cemu_force_speed(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.force.speed);
}

ControlState cemu_force_return_speed(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.force.return_speed);
}

ControlState cemu_force_twist_angle(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.force.angle) * CEMU_TAU / 360;
}

ControlState cemu_force_max_distance(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.force.distance) / 100;
}

common_vec3_t cemu_force_get_state(cemu_group_t *group, bool adjusted)
{
   const common_dvec2_t state = cemu_reshape_state(group, adjusted);
   ControlState z = cemu_control_state(group->controls[4]) - cemu_control_state(group->controls[5]);
   if (adjusted)
   {
      /* Apply deadzone to z and scale. */
      z = cemu_apply_deadzone(z, cemu_reshape_deadzone_percentage(group)) *
          cemu_force_max_distance(group);
   }
   return common_vec3_make((float)state.x, (float)state.y, (float)z);
}

/* ---- Tilt ---- */

void cemu_tilt_init(cemu_group_t *group, const char *name)
{
   static const char *const names[] = {"Forward", "Backward", "Left", "Right", "Modifier"};
   int i;
   cemu_group_init(group, name, name, CEMU_GROUP_TILT, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.tilt.max_angle);
   cemu_setting_value_init(&group->u.tilt.max_rotational_velocity);
   cemu_reshape_init(group, CEMU_RESHAPE_TILT);
   for (i = 0; i < 5; i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, names[i], names[i]);
   /* Maximum tilt angle, 0 to 180 degrees */
   cemu_group_add_setting(group, &group->u.tilt.max_angle, CEMU_SETTING_DOUBLE, "Angle", 85);
   /* Peak angular velocity, 1 to 50 turns per second */
   cemu_group_add_setting(group, &group->u.tilt.max_rotational_velocity, CEMU_SETTING_DOUBLE,
                          "Velocity", 7);
}

ControlState cemu_tilt_max_rotational_velocity(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.tilt.max_rotational_velocity) * CEMU_TAU;
}

/* ---- Cursor ---- */

void cemu_cursor_init(cemu_group_t *group, const char *name, const char *ui_name)
{
   cemu_group_init(group, name, ui_name, CEMU_GROUP_CURSOR, CEMU_ALWAYS_ENABLED);
   cemu_setting_value_init(&group->u.cursor.yaw);
   cemu_setting_value_init(&group->u.cursor.pitch);
   cemu_setting_value_init(&group->u.cursor.vertical_offset);
   cemu_setting_value_init(&group->u.cursor.relative);
   cemu_setting_value_init(&group->u.cursor.autohide);
   group->u.cursor.auto_hide_timer = CURSOR_AUTO_HIDE_MS;
   group->u.cursor.last_update = (int64_t)frame_clock_time_us();
   cemu_reshape_init(group, CEMU_RESHAPE_CURSOR);

   add_directions(group);
   cemu_group_add_input(group, CEMU_TRANSLATE, "Hide", "Hide");
   cemu_group_add_input(group, CEMU_TRANSLATE, "Recenter", "Recenter");
   cemu_group_add_input(group, CEMU_TRANSLATE, "Relative Input Hold", "Relative Input Hold");

   /* Defaults reach the screen edges in most games including the Wii Menu. A positional offset
    * of the emulated remote, -100 to 100 cm: */
   cemu_group_add_setting(group, &group->u.cursor.vertical_offset, CEMU_SETTING_DOUBLE,
                          "Vertical Offset", 10);
   /* Total rotation about the yaw axis, 0 to 360 degrees */
   cemu_group_add_setting(group, &group->u.cursor.yaw, CEMU_SETTING_DOUBLE, "Total Yaw", 25);
   /* Total rotation about the pitch axis, 0 to 360 degrees */
   cemu_group_add_setting(group, &group->u.cursor.pitch, CEMU_SETTING_DOUBLE, "Total Pitch", 20);
   cemu_group_add_setting(group, &group->u.cursor.relative, CEMU_SETTING_BOOL, "Relative Input", 0);
   cemu_group_add_setting(group, &group->u.cursor.autohide, CEMU_SETTING_BOOL, "Auto-Hide", 0);
}

static cemu_cursor_state_t cursor_update_state(cemu_group_t *group, common_dvec2_t input)
{
   /* Uses the core's clock, not the host's */
   const int64_t now = (int64_t)frame_clock_time_us();
   const int64_t ms_since_update = (now - group->u.cursor.last_update) / 1000;
   const double max_step = CURSOR_STEP_PER_SEC / 1000.0 * ms_since_update;
   cemu_cursor_state_t result;
   bool autohide;

   group->u.cursor.last_update = now;

   /* Relative input: */
   if (cemu_setting_get_bool(&group->u.cursor.relative) ^ cemu_control_pressed(group->controls[6]))
   {
      /* Recenter: */
      if (cemu_control_pressed(group->controls[5]))
      {
         group->u.cursor.state.x = 0.0;
         group->u.cursor.state.y = 0.0;
      }
      else
      {
         group->u.cursor.state.x = clamp_d(group->u.cursor.state.x + input.x * max_step, -1.0, 1.0);
         group->u.cursor.state.y = clamp_d(group->u.cursor.state.y + input.y * max_step, -1.0, 1.0);
      }
   }
   /* Absolute input: */
   else
   {
      group->u.cursor.state.x = input.x;
      group->u.cursor.state.y = input.y;
   }

   result = group->u.cursor.state;
   autohide = cemu_setting_get_bool(&group->u.cursor.autohide);

   /* Auto-hide timer (Z movement does not reset it) */
   if (!autohide || fabs(group->u.cursor.prev_result.x - result.x) > CURSOR_AUTO_HIDE_DEADZONE ||
       fabs(group->u.cursor.prev_result.y - result.y) > CURSOR_AUTO_HIDE_DEADZONE)
      group->u.cursor.auto_hide_timer = CURSOR_AUTO_HIDE_MS;
   else if (group->u.cursor.auto_hide_timer)
   {
      const int elapsed = (int)ms_since_update;
      group->u.cursor.auto_hide_timer -=
            elapsed < group->u.cursor.auto_hide_timer ? elapsed : group->u.cursor.auto_hide_timer;
   }

   group->u.cursor.prev_result = result;

   /* Hidden once auto-hide time is up, with the hide button held, or with the input gate closed:
    * the gate is checked itself, as with it closed (e.g. the window not focused with background
    * input disabled) the hide button always reads as released. */
   if (!group->u.cursor.auto_hide_timer || !control_ref_get_input_gate() ||
       cemu_control_pressed(group->controls[4]))
   {
      result.x = NAN;
      result.y = 0;
   }

   return result;
}

cemu_cursor_state_t cemu_cursor_get_state(cemu_group_t *group, bool adjusted)
{
   const common_dvec2_t input = cemu_reshape_state(group, adjusted);
   cemu_cursor_state_t state;
   if (adjusted)
      return cursor_update_state(group, input);
   state.x = input.x;
   state.y = input.y;
   return state;
}

ControlState cemu_cursor_total_yaw(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.cursor.yaw) * CEMU_TAU / 360;
}

ControlState cemu_cursor_total_pitch(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.cursor.pitch) * CEMU_TAU / 360;
}

ControlState cemu_cursor_vertical_offset(cemu_group_t *group)
{
   return cemu_setting_get_double(&group->u.cursor.vertical_offset) / 100;
}
