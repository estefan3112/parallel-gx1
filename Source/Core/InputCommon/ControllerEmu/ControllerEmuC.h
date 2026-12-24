/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLLEREMU_CONTROLLEREMUC_H
#define INPUTCOMMON_CONTROLLEREMU_CONTROLLEREMUC_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/IniData.h"
#include "Common/Matrix.h"
#include "InputCommon/ControlReference/ControlReferenceC.h"

RETRO_BEGIN_DECLS

/* The emulated controllers' building blocks: settings, controls, the groups they make up, and the
 * containers of groups. A group's controls and settings are read on the emulation threads while
 * the configuration may change them, without a lock: bindings and calibrations are published
 * whole. */

/* ---- Settings ---- */

enum cemu_setting_type
{
   CEMU_SETTING_INT,
   CEMU_SETTING_DOUBLE,
   CEMU_SETTING_BOOL
};

/* A setting's value: its bits in one atomic 64-bit word, as an int, a double's bits or a bool, and
 * the expression that may give it instead. */
typedef struct cemu_setting_value
{
   retro_atomic_64_t value;
   control_ref_t input;
} cemu_setting_value_t;

void cemu_setting_value_init(cemu_setting_value_t *value);
void cemu_setting_value_deinit(cemu_setting_value_t *value);
/* The value, from its expression when it has one and this thread's input gate is open */
double cemu_setting_get_double(cemu_setting_value_t *value);
int cemu_setting_get_int(cemu_setting_value_t *value);
bool cemu_setting_get_bool(cemu_setting_value_t *value);
/* Whether the value is a value rather than an expression */
bool cemu_setting_is_simple(const cemu_setting_value_t *value);

/* A setting of a group: the name its value is saved under, its default, and the value it sets */
typedef struct cemu_numeric_setting
{
   cemu_setting_value_t *value;
   /* The name used in ini files, a literal the setting lends */
   const char *ini_name;
   double default_value;
   uint8_t type;
} cemu_numeric_setting_t;

/* Set to its default */
void cemu_numeric_setting_init(cemu_numeric_setting_t *setting, cemu_setting_value_t *value,
                               enum cemu_setting_type type, const char *ini_name,
                               double default_value);
/* The value, kept as the setting's type keeps it: an int truncated, a bool as not zero. The
 * expression is cleared, to use the new "simple" value. */
void cemu_numeric_setting_set_value(cemu_numeric_setting_t *setting, double value);
/* The value as the setting's type keeps it, as a double */
double cemu_numeric_setting_cached(const cemu_numeric_setting_t *setting);
void cemu_numeric_setting_load(cemu_numeric_setting_t *setting, const struct ini_section *section,
                               const char *group_name);
void cemu_numeric_setting_save(const cemu_numeric_setting_t *setting, struct ini_section *section,
                               const char *group_name);
/* A literal expression such as "7.0" becomes a regular value, with no expression */
void cemu_numeric_setting_simplify(cemu_numeric_setting_t *setting);

/* Sets ref to the expression under key, or to none when there is no key. */
void cemu_load_expression(const struct ini_section *section, const char *key, control_ref_t *ref);
/* Writes ref's expression under key on one line, removing the key when it is default_value. */
void cemu_save_expression(struct ini_section *section, const char *key, const control_ref_t *ref,
                          const char *default_value);

/* ---- Controls ---- */

enum cemu_translatability
{
   CEMU_DO_NOT_TRANSLATE,
   CEMU_TRANSLATE
};

/* An input or output of a group, bound to devices' controls by its expression */
typedef struct cemu_control
{
   control_ref_t ref;
   uint8_t translate;
   /* Literals the control lends */
   const char *name;
   const char *ui_name;
} cemu_control_t;

ControlState cemu_control_state(cemu_control_t *control);
/* The state rounded to the nearest of off and on */
bool cemu_control_pressed(cemu_control_t *control);

/* ---- Stick gates ---- */

enum cemu_stick_gate_shape
{
   /* Found on most Nintendo GC/Wii analog sticks; size is its circumscribed circle's radius. */
   CEMU_GATE_OCTAGON,
   /* Possibly found on 3rd-party accessories; size is its radius. */
   CEMU_GATE_ROUND,
   /* e.g. keyboard input; size is its half width. */
   CEMU_GATE_SQUARE
};

/* The plastic shell that limits an analog stick's movement, by its shape. */
typedef struct cemu_stick_gate
{
   uint8_t shape;
   ControlState size;
} cemu_stick_gate_t;

/* Angle is in radians and should be non-negative */
ControlState cemu_stick_gate_radius_at_angle(const cemu_stick_gate_t *gate, double angle);
/* The fewest calibration points that hold the gate's shape */
uint32_t cemu_stick_gate_ideal_sample_count(const cemu_stick_gate_t *gate);

/* Minimum stick distance from the center before virtual notches are applied. */
#define CEMU_MINIMUM_NOTCH_DISTANCE 0.9

/* Input radius maximums at evenly-spaced angles; none means the default shape. */
#define CEMU_CALIBRATION_MAX_SAMPLES 64
typedef struct cemu_calibration
{
   uint32_t count;
   ControlState samples[CEMU_CALIBRATION_MAX_SAMPLES];
} cemu_calibration_t;

/* ---- Groups ---- */

enum cemu_group_type
{
   CEMU_GROUP_OTHER,
   CEMU_GROUP_STICK,
   CEMU_GROUP_MIXED_TRIGGERS,
   CEMU_GROUP_BUTTONS,
   CEMU_GROUP_FORCE,
   CEMU_GROUP_ATTACHMENTS,
   CEMU_GROUP_TILT,
   CEMU_GROUP_CURSOR,
   CEMU_GROUP_TRIGGERS,
   CEMU_GROUP_SLIDER,
   CEMU_GROUP_SHAKE,
   CEMU_GROUP_IMU_ACCELEROMETER,
   CEMU_GROUP_IMU_GYROSCOPE,
   CEMU_GROUP_IMU_CURSOR,
   CEMU_GROUP_IR_PASSTHROUGH
};

/* The reshapable group a stick, force, tilt or cursor group is */
enum cemu_reshape_kind
{
   CEMU_RESHAPE_NONE,
   CEMU_RESHAPE_ANALOG_STICK,
   CEMU_RESHAPE_OCTAGON_ANALOG_STICK,
   CEMU_RESHAPE_FORCE,
   CEMU_RESHAPE_TILT,
   CEMU_RESHAPE_CURSOR
};

enum cemu_default_value
{
   CEMU_ALWAYS_ENABLED,
   CEMU_ENABLED,
   CEMU_DISABLED
};

/* Room for the hotkeys a settings-modifying button group has */
#define CEMU_MAX_HOTKEYS 8
/* Room for every Wii Remote extension */
#define CEMU_MAX_ATTACHMENTS 16
/* Room for a key: a group's prefix, a control's name and "/Range" */
#define CEMU_INI_KEY_SIZE 256

typedef struct cemu_container cemu_container_t;
typedef struct cemu_group cemu_group_t;
typedef struct cemu_controller cemu_controller_t;

typedef struct cemu_cursor_state
{
   ControlState x;
   ControlState y;
} cemu_cursor_state_t;

/* A group of controls and settings. Every type is this one struct: what a type adds lies in its
 * part of the union. */
struct cemu_group
{
   /* Literals the group lends */
   const char *name;
   const char *ui_name;
   /* Frees the group, made by whoever made it; null for one freed by its owner */
   void (*destroy)(cemu_group_t *group);
   uint8_t type;
   uint8_t default_value;
   uint8_t reshape_kind;

   cemu_setting_value_t enabled;
   /* Owned, null for a group always enabled */
   cemu_numeric_setting_t *enabled_setting;

   /* Owned, the first num_controls and num_numeric_settings of them: made with the group */
   cemu_control_t **controls;
   int num_controls;
   int cap_controls;
   cemu_numeric_setting_t **numeric_settings;
   int num_numeric_settings;
   int cap_numeric_settings;

   /* A reshapable group's calibration and center, published whole (cemu_shape_t), and its dead
    * zone */
   retro_atomic_ptr_t shape;
   cemu_setting_value_t reshape_deadzone;

   union cemu_group_data
   {
#ifdef __cplusplus
      /* The atomics are classes in C++: the union leaves their making to the group's init */
      cemu_group_data()
      {
      }
      ~cemu_group_data()
      {
      }
#endif
      struct
      {
         cemu_stick_gate_t gate;
         cemu_setting_value_t virtual_notch;
         cemu_setting_value_t gate_size;
      } stick;
      struct
      {
         cemu_setting_value_t distance;
         cemu_setting_value_t speed;
         cemu_setting_value_t return_speed;
         cemu_setting_value_t angle;
      } force;
      struct
      {
         cemu_setting_value_t max_angle;
         cemu_setting_value_t max_rotational_velocity;
      } tilt;
      struct
      {
         /* Not adjusted by width/height/center */
         cemu_cursor_state_t state;
         /* Adjusted */
         cemu_cursor_state_t prev_result;
         int auto_hide_timer;
         int64_t last_update;
         cemu_setting_value_t yaw;
         cemu_setting_value_t pitch;
         cemu_setting_value_t vertical_offset;
         cemu_setting_value_t relative;
         cemu_setting_value_t autohide;
      } cursor;
      struct
      {
         cemu_setting_value_t deadzone;
         cemu_setting_value_t intensity;
         cemu_setting_value_t frequency;
      } shake;
      struct
      {
         cemu_setting_value_t threshold;
         cemu_setting_value_t deadzone;
      } mixed_triggers;
      /* triggers and sliders */
      struct
      {
         cemu_setting_value_t deadzone;
      } triggers;
      struct
      {
         struct
         {
            bool toggle;           /* toggled rather than held */
            bool threshold_passed; /* pressed since it last toggled */
            bool active;           /* the result */
         } hotkeys[CEMU_MAX_HOTKEYS];
      } modify;
      struct
      {
         cemu_setting_value_t yaw;
         cemu_setting_value_t accel_weight;
      } imu_cursor;
      struct
      {
         cemu_setting_value_t deadzone;
         cemu_setting_value_t calibration_period;
         common_vec3_t calibration;
         /* The mean of the running_calibration_count states pushed since the last restart */
         common_vec3_t running_calibration;
         size_t running_calibration_count;
         int64_t calibration_period_start;
      } gyro;
      struct
      {
         cemu_setting_value_t selection_value;
         /* Kept out of numeric_settings: saved by the attachment's name */
         cemu_numeric_setting_t selection_setting;
         /* Owned, the first count of them */
         cemu_container_t *items[CEMU_MAX_ATTACHMENTS];
         uint32_t count;
      } attachments;
   } u;
};

/* A plain group of a type; free with cemu_group_free */
cemu_group_t *cemu_group_new(const char *name, const char *ui_name, enum cemu_group_type type,
                             enum cemu_default_value default_value);
/* A group in storage of the caller's: zeroed, then made one of type */
void cemu_group_init(cemu_group_t *group, const char *name, const char *ui_name,
                     enum cemu_group_type type, enum cemu_default_value default_value);
/* Frees what the group holds, not the group itself */
void cemu_group_deinit(cemu_group_t *group);
/* Frees the group through its destroy, or as cemu_group_new made it */
void cemu_group_free(cemu_group_t *group);
/* Storage for a group a typed init makes; then cemu_group_adopt */
cemu_group_t *cemu_group_alloc(void);
/* The group, made in cemu_group_alloc's storage, now freed by cemu_group_free */
cemu_group_t *cemu_group_adopt(cemu_group_t *group);

/* The names are literals the controls lend */
void cemu_group_add_input(cemu_group_t *group, enum cemu_translatability translate,
                          const char *name, const char *ui_name);
void cemu_group_add_output(cemu_group_t *group, enum cemu_translatability translate,
                           const char *name);
/* A setting of the value under ini_name; the value is the caller's, kept with the group */
void cemu_group_add_setting(cemu_group_t *group, cemu_setting_value_t *value,
                            enum cemu_setting_type type, const char *ini_name,
                            double default_value);
void cemu_group_add_virtual_notch_setting(cemu_group_t *group, cemu_setting_value_t *value,
                                          double max_virtual_notch_deg);
void cemu_group_add_deadzone_setting(cemu_group_t *group, cemu_setting_value_t *value,
                                     double maximum_deadzone);
void cemu_group_set_control_expression(cemu_group_t *group, int index, const char *expression);

/* These branch on the group's type */
void cemu_group_load(cemu_group_t *group, struct ini_section *section, const char *base);
void cemu_group_save(cemu_group_t *group, struct ini_section *section, const char *base);
void cemu_group_update_references(cemu_group_t *group, expr_env_t *env);

/* What every group does with its controls and settings, which the typed groups add to */
void cemu_group_load_default(cemu_group_t *group, struct ini_section *section, const char *base);
void cemu_group_save_default(cemu_group_t *group, struct ini_section *section, const char *base);
/* A reshapable group's own part: its dead zone setting first, its shape, its configuration */
void cemu_reshape_init(cemu_group_t *group, enum cemu_reshape_kind kind);
void cemu_reshape_deinit(cemu_group_t *group);
void cemu_reshape_load(cemu_group_t *group, struct ini_section *section, const char *base);
void cemu_reshape_save(cemu_group_t *group, struct ini_section *section, const char *base);

/* Whether any control is bound */
bool cemu_group_inputs_bound(const cemu_group_t *group);

double cemu_apply_deadzone(double input, double deadzone);
float cemu_apply_deadzone_f(float input, float deadzone);

/* ---- Typed groups: each made by its init, then a group like any other ---- */

void cemu_buttons_init(cemu_group_t *group, const char *ini_name, const char *ui_name);
/* ORs into *buttons the bitmask of each pressed control, in order */
void cemu_buttons_get_state_u8(cemu_group_t *group, uint8_t *buttons, const uint8_t *bitmasks);
void cemu_buttons_get_state_u16(cemu_group_t *group, uint16_t *buttons, const uint16_t *bitmasks);
void cemu_buttons_get_state_u32(cemu_group_t *group, uint32_t *buttons, const uint32_t *bitmasks);

void cemu_modify_settings_init(cemu_group_t *group, const char *name);
void cemu_modify_settings_add_input(cemu_group_t *group, const char *button_name, bool toggle);
void cemu_modify_settings_update(cemu_group_t *group);

void cemu_mixed_triggers_init(cemu_group_t *group, const char *name);
void cemu_mixed_triggers_get_state(cemu_group_t *group, uint16_t *digital, const uint16_t *bitmasks,
                                   ControlState *analog, bool adjusted);

void cemu_triggers_init(cemu_group_t *group, const char *name);
/* count trigger states into out, 0 for any past the group's triggers */
void cemu_triggers_get_state(cemu_group_t *group, ControlState *out, size_t count);

void cemu_slider_init(cemu_group_t *group, const char *name, const char *ui_name);
ControlState cemu_slider_get_state(cemu_group_t *group);

void cemu_ir_passthrough_init(cemu_group_t *group, const char *name, const char *ui_name);
ControlState cemu_ir_passthrough_x(cemu_group_t *group, size_t object_index);
ControlState cemu_ir_passthrough_y(cemu_group_t *group, size_t object_index);
ControlState cemu_ir_passthrough_size(cemu_group_t *group, size_t object_index);

void cemu_imu_accelerometer_init(cemu_group_t *group, const char *name, const char *ui_name);
/* False, leaving state as it was, when no input is bound */
bool cemu_imu_accelerometer_get_state(cemu_group_t *group, common_vec3_t *state);

void cemu_imu_cursor_init(cemu_group_t *group, const char *name, const char *ui_name);
/* Yaw movement in radians */
ControlState cemu_imu_cursor_total_yaw(cemu_group_t *group);
ControlState cemu_imu_cursor_accel_weight(cemu_group_t *group);

void cemu_imu_gyroscope_init(cemu_group_t *group, const char *name, const char *ui_name);
common_vec3_t cemu_imu_gyroscope_raw_state(cemu_group_t *group);
/* Also updates the calibration with update. False, leaving state as it was, when no input is
 * bound. */
bool cemu_imu_gyroscope_get_state(cemu_group_t *group, common_vec3_t *state, bool update);
/* In rad/s */
ControlState cemu_imu_gyroscope_deadzone(cemu_group_t *group);

void cemu_shake_init(cemu_group_t *group, const char *name, ControlState default_intensity_scale);
common_vec3_t cemu_shake_get_state(cemu_group_t *group, bool adjusted);
ControlState cemu_shake_deadzone(cemu_group_t *group);
/* Total travel distance in meters */
ControlState cemu_shake_intensity(cemu_group_t *group);
/* Frequency in Hz */
ControlState cemu_shake_frequency(cemu_group_t *group);

/* ---- Reshapable groups ---- */

/* Angle is in radians and should be non-negative */
ControlState cemu_reshape_input_radius_at_angle(cemu_group_t *group, double angle);
ControlState cemu_reshape_deadzone_percentage(cemu_group_t *group);
ControlState cemu_reshape_virtual_notch_size(cemu_group_t *group);
ControlState cemu_reshape_gate_radius_at_angle(cemu_group_t *group, double angle);
ControlState cemu_reshape_default_input_radius_at_angle(cemu_group_t *group, double angle);
common_dvec2_t cemu_reshape_state(cemu_group_t *group, bool adjusted);
void cemu_reshape_set_calibration_from_gate(cemu_group_t *group, const cemu_stick_gate_t *gate);
ControlState cemu_calibration_radius_at_angle(const cemu_calibration_t *data, double angle);
cemu_calibration_t cemu_reshape_calibration(cemu_group_t *group);
void cemu_reshape_set_calibration(cemu_group_t *group, const cemu_calibration_t *data);
common_dvec2_t cemu_reshape_center(cemu_group_t *group);

void cemu_analog_stick_init(cemu_group_t *group, const char *name, const char *ui_name,
                            const cemu_stick_gate_t *gate);
/* An analog stick with an octagonal gate of the radius, its size a setting */
void cemu_octagon_analog_stick_init(cemu_group_t *group, const char *name, const char *ui_name,
                                    ControlState gate_radius);

void cemu_force_init(cemu_group_t *group, const char *name);
common_vec3_t cemu_force_get_state(cemu_group_t *group, bool adjusted);
/* Velocities in m/s */
ControlState cemu_force_speed(cemu_group_t *group);
ControlState cemu_force_return_speed(cemu_group_t *group);
/* Twist angle in radians */
ControlState cemu_force_twist_angle(cemu_group_t *group);
/* Swing distance in meters */
ControlState cemu_force_max_distance(cemu_group_t *group);

void cemu_tilt_init(cemu_group_t *group, const char *name);
/* Peak rotational velocity (for a complete turn) in radians/sec */
ControlState cemu_tilt_max_rotational_velocity(cemu_group_t *group);

void cemu_cursor_init(cemu_group_t *group, const char *name, const char *ui_name);
/* Modifies the state; a hidden cursor has an x of NaN */
cemu_cursor_state_t cemu_cursor_get_state(cemu_group_t *group, bool adjusted);
/* Yaw and pitch movement in radians */
ControlState cemu_cursor_total_yaw(cemu_group_t *group);
ControlState cemu_cursor_total_pitch(cemu_group_t *group);
/* Vertical offset in meters */
ControlState cemu_cursor_vertical_offset(cemu_group_t *group);

/* ---- Containers ---- */

typedef struct cemu_container_ops
{
   /* The name in config files, kept by the container */
   const char *(*name)(const cemu_container_t *container);
   /* Frees the container, made by whoever made it */
   void (*destroy)(cemu_container_t *container);
   /* A controller's state beside its groups; null for an attachment */
   cemu_controller_t *(*controller)(cemu_container_t *container);
   /* Sets a controller's defaults: its groups cleared and its own default bindings; null for
    * none beyond the clearing */
   void (*load_defaults)(cemu_container_t *container);
} cemu_container_ops_t;

/* Groups under one name: a controller, or an attachment of one */
struct cemu_container
{
   const cemu_container_ops_t *ops;
   /* Owned, the first num_groups of them: made with the container */
   cemu_group_t **groups;
   int num_groups;
   int cap_groups;
};

void cemu_container_init(cemu_container_t *container, const cemu_container_ops_t *ops);
/* Frees the groups */
void cemu_container_deinit(cemu_container_t *container);
/* Takes the group, behind those the container has */
void cemu_container_add_group(cemu_container_t *container, cemu_group_t *group);
void cemu_container_load(cemu_container_t *container, struct ini_section *section,
                         const char *base);
void cemu_container_save(cemu_container_t *container, struct ini_section *section,
                         const char *base);
void cemu_container_update_references(cemu_container_t *container, expr_env_t *env);

void cemu_attachments_init(cemu_group_t *group, const char *name);
/* Takes the attachment, behind those the group has */
void cemu_attachments_add(cemu_group_t *group, cemu_container_t *attachment);
uint32_t cemu_attachments_selected(cemu_group_t *group);
void cemu_attachments_set_selected(cemu_group_t *group, uint32_t value);

/* ---- Controllers ---- */

/* What an emulated controller keeps beside its groups: its default device and its bindings'
 * variables. The controller's container of groups is passed beside it. */
struct cemu_controller
{
   /* Only touched by the thread doing a rebind */
   expr_variables_t expression_vars;
   retro_atomic_ptr_t default_device;
   retro_atomic_int_t default_device_is_connected;
   retro_atomic_int_t rebind_requested;
   retro_atomic_int_t rebinding;
};

void cemu_controller_init(cemu_controller_t *controller);
void cemu_controller_deinit(cemu_controller_t *controller);
bool cemu_controller_default_device_connected(const cemu_controller_t *controller);
ciface_device_qualifier_t cemu_controller_default_device(const cemu_controller_t *controller);
void cemu_controller_set_default_device(cemu_controller_t *controller,
                                        const ciface_device_qualifier_t *qualifier);
/* Rebinds every control of groups to the current devices. Any thread may ask; one thread at a
 * time does the work, and one asking while it runs has its request done by that thread before it
 * stops, so nobody waits for anybody. */
void cemu_controller_update_references(cemu_controller_t *controller, cemu_container_t *groups);
/* Loads the default device and the groups from section */
void cemu_controller_load(cemu_controller_t *controller, cemu_container_t *groups,
                          struct ini_section *section);
void cemu_controller_save(cemu_controller_t *controller, cemu_container_t *groups,
                          struct ini_section *section);
/* A state in [-1, 1] onto a byte: -1 to neg_1, 0 to zero, 1 to pos_1, rounded half away from
 * zero, a value past them wrapping as a cast would */
static INLINE uint8_t cemu_map_float_u8(double input, uint8_t zero, uint8_t neg_1, uint8_t pos_1)
{
   if (input > 0)
      return (uint8_t)llround((pos_1 - zero) * input + zero);
   return (uint8_t)llround((zero - neg_1) * input + zero);
}

/* Every group cleared, and the first device as the default one */
void cemu_controller_load_defaults(cemu_controller_t *controller, cemu_container_t *groups);
/* A controller's own defaults: through its load_defaults, or cleared as above */
void cemu_container_load_defaults(cemu_container_t *container);

RETRO_END_DECLS

#endif
