/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/VR.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <libretro.h>

#include "Common/Config/ConfigC.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/Matrix.h"
#include "Common/ValueText.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/InputC.h"
#include "VideoCommon/PresentC.h"
#include "VideoCommon/VRCamera.h"
#include "VideoCommon/VideoConfigC.h"

static bool s_views_sent;
/* heading that counts as straight ahead for the game camera */
static bool s_have_forward;
/* The identity: x, y, z and w */
static common_quat_t s_forward = {{{0.0f, 0.0f, 0.0f, 1.0f}}};
/* The frontend showed both eyes this session, then stopped: stereoscopy is off until it shows
 * both again, so the GPU doesn't draw a second eye. */
static bool s_frontend_stereo_seen;
static bool s_frontend_flat;
/* The right controller as player 1's Wiimote: its last velocity, for acceleration, and the
 * heading the cursor is measured from. */
static bool s_have_controller_velocity;
static common_vec3_t s_controller_velocity;
static int64_t s_controller_time; /* frame clock microseconds */
static bool s_have_point_forward;
static common_quat_t s_point_forward = {{{0.0f, 0.0f, 0.0f, 1.0f}}};

/* A setting of the current run, as Config::SetCurrent sets it */
static void vr_set_current(const char *section, const char *key, const char *text)
{
   config_layer_t *const layer = common_config_enter_layer(CONFIG_LAYER_CURRENT_RUN);
   const bool changed = common_config_layer_set(layer, CONFIG_SYSTEM_GFX, section, key, text);
   common_config_exit_layer();
   if (changed)
      common_config_on_changed();
}

static void vr_set_current_int(const char *section, const char *key, int value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_signed(text, sizeof(text), value);
   vr_set_current(section, key, text);
}

static void vr_set_current_bool(const char *section, const char *key, bool value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_bool(text, sizeof(text), value);
   vr_set_current(section, key, text);
}

static void vr_set_stereo_mode(int mode)
{
   vr_set_current_int("Stereoscopy", "StereoMode", mode);
}

static common_quat_t vr_to_quaternion(const float *xyzw)
{
   const common_quat_t q = common_quat_make(xyzw[3], xyzw[0], xyzw[1], xyzw[2]);
   return common_quat_normalized(&q);
}

/* v within -1 to 1; NaN stays NaN, as std::clamp left it. */
static float vr_clamp_unit(float v)
{
   return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v);
}

/* A rotation about +Y by the heading of q's forward (-Z) axis, leaving out pitch and roll. */
static common_quat_t vr_heading(const common_quat_t *q)
{
   const common_vec4_t *v = &q->data; /* x, y, z, w */
   const float yaw =
         atan2f(2.0f * (v->x * v->z + v->w * v->y), 1.0f - 2.0f * (v->x * v->x + v->y * v->y));
   return common_quat_make(cosf(yaw * 0.5f), 0.0f, sinf(yaw * 0.5f), 0.0f);
}

int libretro_vr_mode(void)
{
   const char *mode = libretro_options_get_cached_string(libretro_option_gfx_settings_vr_mode, "");
   if (!strcmp(mode, "stereo"))
      return LIBRETRO_VR_STEREO;
   if (!strcmp(mode, "immersive"))
      return LIBRETRO_VR_IMMERSIVE;
   return LIBRETRO_VR_OFF;
}

bool libretro_vr_enabled(void)
{
   return libretro_vr_mode() != LIBRETRO_VR_OFF;
}

void libretro_vr_apply_config(void)
{
   const int mode = libretro_vr_mode();
   const bool enabled = mode != LIBRETRO_VR_OFF;

   /* The headset's field of view must cover each eye's whole half of the frame. Without VR,
    * Dolphin stretches over the frame and the frontend is given the option's aspect ratio
    * (Main.cpp, FrameAspect). */
   const int aspect = mode == LIBRETRO_VR_IMMERSIVE || !enabled
                            ? VIDEO_ASPECT_STRETCH
                            : libretro_options_get_int(libretro_option_gfx_settings_aspect_ratio,
                                                       VIDEO_ASPECT_STRETCH);
   vr_set_current_int("Settings", "AspectRatio", aspect);
   vr_set_stereo_mode(enabled && !s_frontend_flat ? VIDEO_STEREO_SIDE_BY_SIDE : VIDEO_STEREO_OFF);
   vr_set_current_bool("Stereoscopy", "StereoPerEyeResolutionFull",
                       enabled && aspect != VIDEO_ASPECT_STRETCH);
}

static void vr_disable_camera(void)
{
   /* Take a new forward heading when the camera is next used */
   s_have_forward = false;
   if (g_libretro_vr_camera.enabled)
   {
      g_libretro_vr_camera.enabled = false;
      g_libretro_vr_camera.dirty = true;
   }
}

static void vr_clear_views(void)
{
   struct retro_video_views views;
   if (!s_views_sent)
      return;

   memset(&views, 0, sizeof(views));
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &views);
   s_views_sent = false;
}

/* fov_tan is left, right, up, down. Dolphin's projection maps view-space x / -z in [-l, r] to
 * [-1, 1] with scale 2 / (l + r) and offset (r - l) / (l + r); likewise y with up and down. */
static float vr_offset(float neg, float pos)
{
   return (pos - neg) / (neg + pos);
}

static bool vr_update_camera(const struct retro_vr_frame_state *state)
{
   const float *left = state->eyes[RETRO_VR_EYE_LEFT].fov_tan;
   const float *right = state->eyes[RETRO_VR_EYE_RIGHT].fov_tan;
   libretro_vr_camera_t *const camera = &g_libretro_vr_camera;
   float left_offset_x;
   float right_offset_x;
   common_quat_t head;
   common_quat_t from_forward;
   common_quat_t relative;
   common_quat_t to_relative;
   int i;
   for (i = 0; i < 4; ++i)
   {
      if (!(left[i] > 0.0f) || !(right[i] > 0.0f))
         return false;
   }

   left_offset_x = vr_offset(left[0], left[1]);
   right_offset_x = vr_offset(right[0], right[1]);

   camera->scale_x = 4.0f / (left[0] + left[1] + right[0] + right[1]);
   camera->offset_x = (left_offset_x + right_offset_x) * 0.5f;
   camera->eye_offset_x = (right_offset_x - left_offset_x) * 0.5f;
   camera->scale_y = 4.0f / (left[2] + left[3] + right[2] + right[3]);
   camera->offset_y = (vr_offset(left[3], left[2]) + vr_offset(right[3], right[2])) * 0.5f;

   head = vr_to_quaternion(state->eyes[RETRO_VR_EYE_LEFT].orientation);

   if (!s_have_forward || (state->flags & RETRO_VR_FRAME_RECENTERED))
   {
      s_forward = vr_heading(&head);
      s_have_forward = true;
   }
   from_forward = common_quat_conjugate(&s_forward);
   relative = common_quat_mul(&from_forward, &head);
   to_relative = common_quat_conjugate(&relative);
   camera->view = common_mat44_from_quat(&to_relative);

   camera->enabled = true;
   camera->dirty = true;
   return true;
}

static void vr_update_motion(void)
{
   const float G = 9.80665f;
   const float DEGREES = 180.0f / 3.14159265f;
   float accel[3];
   float gyro[3] = {0.0f, 0.0f, 0.0f};
   float point[2] = {0.0f, 0.0f};
   struct retro_vr_controller_poses poses;
   const struct retro_vr_hand_state *const hand = &poses.hands[RETRO_VR_HAND_RIGHT];
   const struct retro_vr_pose *const aim = &hand->aim;
   struct retro_vr_frame_state frame_state;
   struct retro_vr_head_pose head;
   common_quat_t remote;
   common_quat_t to_remote;
   common_quat_t from_point_forward;
   common_vec3_t acceleration;
   common_vec3_t rotation;
   common_vec3_t a;
   common_vec3_t w;
   common_vec3_t forward;
   common_vec3_t pointed;
   common_vec3_t direction;
   int64_t now;
   float yaw;
   float pitch;
   float half_yaw;
   float half_pitch;
   int ir_yaw;
   int ir_pitch;

   if (!libretro_input_uses_vr_motion(0))
      return;

   /* at rest, level */
   accel[0] = 0.0f;
   accel[1] = 0.0f;
   accel[2] = G;

   memset(&poses, 0, sizeof(poses));
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES, &poses) ||
       !(hand->flags & RETRO_VR_HAND_ACTIVE) || !(aim->flags & RETRO_VR_POSE_ORIENTATION_VALID))
   {
      s_have_controller_velocity = false;
      libretro_input_set_vr_motion(0, accel, gyro, point);
      return;
   }

   remote = vr_to_quaternion(aim->orientation);
   to_remote = common_quat_conjugate(&remote);

   acceleration = common_vec3_make(0.0f, G, 0.0f);
   now = (int64_t)frame_clock_time_us();
   if (aim->flags & RETRO_VR_POSE_LINEAR_VELOCITY_VALID)
   {
      const common_vec3_t velocity = common_vec3_make(
            aim->linear_velocity[0], aim->linear_velocity[1], aim->linear_velocity[2]);
      const float dt = (float)((double)(now - s_controller_time) / 1000000.0);
      if (s_have_controller_velocity && dt > 1.0f / 500.0f && dt < 0.1f)
         acceleration = common_vec3_add(
               acceleration, common_vec3_div(common_vec3_sub(velocity, s_controller_velocity), dt));
      s_controller_velocity = velocity;
      s_have_controller_velocity = true;
   }
   else
      s_have_controller_velocity = false;
   s_controller_time = now;

   rotation = common_vec3_make(0.0f, 0.0f, 0.0f);
   if (aim->flags & RETRO_VR_POSE_ANGULAR_VELOCITY_VALID)
      rotation = common_vec3_make(aim->angular_velocity[0], aim->angular_velocity[1],
                                  aim->angular_velocity[2]);

   /* Into the remote's axes (+X right, +Y up, +Z back), then the Wiimote's (+X left, +Y back,
    * +Z up): a rotation, so rates map the same way as accelerations. */
   a = common_quat_rotate_vec3(&to_remote, &acceleration);
   w = common_quat_rotate_vec3(&to_remote, &rotation);
   accel[0] = -a.x;
   accel[1] = a.z;
   accel[2] = a.y;
   gyro[0] = -w.x;
   gyro[1] = w.z;
   gyro[2] = w.y;

   /* The cursor is where the remoting is pointing. */
   memset(&frame_state, 0, sizeof(frame_state));
   if (libretro_environ_cb(RETRO_ENVIRONMENT_GET_VR_FRAME_STATE, &frame_state) &&
       (frame_state.flags & RETRO_VR_FRAME_RECENTERED))
      s_have_point_forward = false;
   memset(&head, 0, sizeof(head));
   if (!s_have_point_forward && libretro_environ_cb(RETRO_ENVIRONMENT_GET_VR_HEAD_POSE, &head) &&
       (head.flags & RETRO_VR_HEAD_POSE_ORIENTATION_VALID))
   {
      const common_quat_t head_orientation = vr_to_quaternion(head.orientation);
      s_point_forward = vr_heading(&head_orientation);
      s_have_point_forward = true;
   }
   forward = common_vec3_make(0.0f, 0.0f, -1.0f);
   pointed = common_quat_rotate_vec3(&remote, &forward);
   from_point_forward = common_quat_conjugate(&s_point_forward);
   direction = common_quat_rotate_vec3(&from_point_forward, &pointed);
   yaw = atan2f(direction.x, -direction.z);
   pitch = atan2f(direction.y, sqrtf(direction.x * direction.x + direction.z * direction.z));
   ir_yaw = libretro_options_get_cached_int(libretro_option_wiimote_ir_yaw, 25);
   ir_pitch = libretro_options_get_cached_int(libretro_option_wiimote_ir_pitch, 25);
   half_yaw = (ir_yaw > 1 ? ir_yaw : 1) * 0.5f;
   half_pitch = (ir_pitch > 1 ? ir_pitch : 1) * 0.5f;
   point[0] = vr_clamp_unit(yaw * DEGREES / half_yaw);
   point[1] = vr_clamp_unit(pitch * DEGREES / half_pitch);

   libretro_input_set_vr_motion(0, accel, gyro, point);
}

void libretro_vr_update(float eye_aspect_ratio)
{
   unsigned status = 0;
   bool frontend_stereo;
   bool frontend_flat;
   bool stereo;
   unsigned width;
   unsigned height;
   unsigned eye_width;
   struct retro_video_view views[2];
   struct retro_video_views map;
   struct retro_vr_frame_state frame_state;
   const int mode = libretro_vr_mode();

   vr_update_motion();

   if (mode == LIBRETRO_VR_OFF)
   {
      vr_disable_camera();
      vr_clear_views();
      s_frontend_stereo_seen = false;
      s_frontend_flat = false;
      return;
   }

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status))
      status = 0;

   frontend_stereo = (status & RETRO_VIDEO_VIEWS_STATUS_STEREO) != 0;
   s_frontend_stereo_seen |= frontend_stereo;
   frontend_flat = s_frontend_stereo_seen && !frontend_stereo;
   if (frontend_flat != s_frontend_flat)
   {
      s_frontend_flat = frontend_flat;
      common_log(COMMON_LOG_LINFO, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                 "VR: frontend %s both eyes, stereoscopy %s",
                 frontend_flat ? "stopped showing" : "shows", frontend_flat ? "off" : "on");
      vr_set_stereo_mode(frontend_flat ? VIDEO_STEREO_OFF : VIDEO_STEREO_SIDE_BY_SIDE);
   }

   video_present_backbuffer_size(&width, &height);

   if (!(status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS) || width < 2 || height == 0)
   {
      vr_disable_camera();
      vr_clear_views();
      return;
   }

   stereo = video_config_active_side_by_side();
   eye_width = stereo ? width / 2 : width;

   memset(views, 0, sizeof(views));
   memset(&map, 0, sizeof(map));
   map.views = views;
   map.reference_space = RETRO_VR_REFERENCE_SPACE_LOCAL;

   views[0].width = eye_width;
   views[0].height = height;
   views[0].aspect_ratio = eye_aspect_ratio;
   if (stereo && (status & RETRO_VIDEO_VIEWS_STATUS_STEREO))
   {
      views[0].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
      views[1] = views[0];
      views[1].x = eye_width;
      views[1].eye = RETRO_VIDEO_VIEW_EYE_RIGHT;
      map.num_views = 2;
   }
   else
   {
      views[0].eye = RETRO_VIDEO_VIEW_EYE_NONE;
      map.num_views = 1;
   }

   g_libretro_vr_camera.display_aspect = eye_aspect_ratio;

   memset(&frame_state, 0, sizeof(frame_state));
   if (mode == LIBRETRO_VR_IMMERSIVE && map.num_views == 2 &&
       (status & RETRO_VIDEO_VIEWS_STATUS_HMD) &&
       libretro_environ_cb(RETRO_ENVIRONMENT_GET_VR_FRAME_STATE, &frame_state) &&
       vr_update_camera(&frame_state))
      map.flags = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
   else
      vr_disable_camera();

   libretro_environ_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS, &map);
   s_views_sent = true;
}

void libretro_vr_shutdown(void)
{
   vr_disable_camera();
   g_libretro_vr_camera.applied = false;
   g_libretro_vr_camera.game_tan_x = 0.0f;
   g_libretro_vr_camera.game_tan_y = 0.0f;
   s_views_sent = false;
   s_frontend_stereo_seen = false;
   s_frontend_flat = false;
   s_have_controller_velocity = false;
   s_have_point_forward = false;
}
