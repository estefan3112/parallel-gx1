/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MATRIX_H
#define COMMON_MATRIX_H

#include <math.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

/* Tiny matrix/vector library. */

#ifdef __cplusplus
extern "C" {
#endif

typedef union common_vec2
{
   float data[2];
   struct
   {
      float x;
      float y;
   };
} common_vec2_t;

typedef union common_dvec2
{
   double data[2];
   struct
   {
      double x;
      double y;
   };
} common_dvec2_t;

typedef union common_vec3
{
   float data[3];
   struct
   {
      float x;
      float y;
      float z;
   };
} common_vec3_t;

typedef union common_vec4
{
   float data[4];
   struct
   {
      float x;
      float y;
      float z;
      float w;
   };
} common_vec4_t;

/* Plain holders of other element types */
typedef union common_vec2_u8
{
   uint8_t data[2];
   struct
   {
      uint8_t x;
      uint8_t y;
   };
} common_vec2_u8_t;

typedef union common_vec2_u16
{
   uint16_t data[2];
   struct
   {
      uint16_t x;
      uint16_t y;
   };
} common_vec2_u16_t;

typedef union common_vec2_u32
{
   uint32_t data[2];
   struct
   {
      uint32_t x;
      uint32_t y;
   };
} common_vec2_u32_t;

typedef union common_vec3_u8
{
   uint8_t data[3];
   struct
   {
      uint8_t x;
      uint8_t y;
      uint8_t z;
   };
} common_vec3_u8_t;

typedef union common_vec3_u16
{
   uint16_t data[3];
   struct
   {
      uint16_t x;
      uint16_t y;
      uint16_t z;
   };
} common_vec3_u16_t;

typedef union common_vec3_bool
{
   bool data[3];
   struct
   {
      bool x;
      bool y;
      bool z;
   };
} common_vec3_bool_t;

/* x, y, z and w in data */
typedef struct common_quat
{
   common_vec4_t data;
} common_quat_t;

/* Note: Row-major storage order. */
typedef struct common_mat33
{
   float data[9];
} common_mat33_t;

typedef struct common_mat44
{
   float data[16];
} common_mat44_t;

static INLINE common_vec2_t common_vec2_make(float x, float y)
{
   common_vec2_t v;
   v.x = x;
   v.y = y;
   return v;
}

static INLINE common_vec2_t common_vec2_add(common_vec2_t a, common_vec2_t b)
{
   a.x += b.x;
   a.y += b.y;
   return a;
}

static INLINE common_vec2_t common_vec2_sub(common_vec2_t a, common_vec2_t b)
{
   a.x -= b.x;
   a.y -= b.y;
   return a;
}

static INLINE common_vec2_t common_vec2_scale(common_vec2_t a, float scalar)
{
   a.x *= scalar;
   a.y *= scalar;
   return a;
}

static INLINE common_vec2_t common_vec2_div(common_vec2_t a, float scalar)
{
   a.x /= scalar;
   a.y /= scalar;
   return a;
}

static INLINE float common_vec2_cross(common_vec2_t a, common_vec2_t b)
{
   return (a.x * b.y) - (a.y * b.x);
}

static INLINE float common_vec2_dot(common_vec2_t a, common_vec2_t b)
{
   return (a.x * b.x) + (a.y * b.y);
}

static INLINE float common_vec2_length(common_vec2_t a)
{
   return sqrtf(common_vec2_dot(a, a));
}

static INLINE common_dvec2_t common_dvec2_make(double x, double y)
{
   common_dvec2_t v;
   v.x = x;
   v.y = y;
   return v;
}

static INLINE common_dvec2_t common_dvec2_add(common_dvec2_t a, common_dvec2_t b)
{
   a.x += b.x;
   a.y += b.y;
   return a;
}

static INLINE common_dvec2_t common_dvec2_sub(common_dvec2_t a, common_dvec2_t b)
{
   a.x -= b.x;
   a.y -= b.y;
   return a;
}

static INLINE common_dvec2_t common_dvec2_scale(common_dvec2_t a, double scalar)
{
   a.x *= scalar;
   a.y *= scalar;
   return a;
}

static INLINE common_dvec2_t common_dvec2_div(common_dvec2_t a, double scalar)
{
   a.x /= scalar;
   a.y /= scalar;
   return a;
}

static INLINE double common_dvec2_cross(common_dvec2_t a, common_dvec2_t b)
{
   return (a.x * b.y) - (a.y * b.x);
}

static INLINE double common_dvec2_dot(common_dvec2_t a, common_dvec2_t b)
{
   return (a.x * b.x) + (a.y * b.y);
}

static INLINE double common_dvec2_length(common_dvec2_t a)
{
   return sqrt(common_dvec2_dot(a, a));
}

static INLINE common_vec3_t common_vec3_make(float x, float y, float z)
{
   common_vec3_t v;
   v.x = x;
   v.y = y;
   v.z = z;
   return v;
}

static INLINE common_vec3_t common_vec3_add(common_vec3_t a, common_vec3_t b)
{
   a.x += b.x;
   a.y += b.y;
   a.z += b.z;
   return a;
}

static INLINE common_vec3_t common_vec3_sub(common_vec3_t a, common_vec3_t b)
{
   a.x -= b.x;
   a.y -= b.y;
   a.z -= b.z;
   return a;
}

/* Element by element */
static INLINE common_vec3_t common_vec3_mul(common_vec3_t a, common_vec3_t b)
{
   a.x *= b.x;
   a.y *= b.y;
   a.z *= b.z;
   return a;
}

static INLINE common_vec3_t common_vec3_scale(common_vec3_t a, float scalar)
{
   a.x *= scalar;
   a.y *= scalar;
   a.z *= scalar;
   return a;
}

static INLINE common_vec3_t common_vec3_div(common_vec3_t a, float scalar)
{
   a.x /= scalar;
   a.y /= scalar;
   a.z /= scalar;
   return a;
}

static INLINE common_vec3_t common_vec3_neg(common_vec3_t a)
{
   a.x = -a.x;
   a.y = -a.y;
   a.z = -a.z;
   return a;
}

static INLINE common_vec3_t common_vec3_cross(common_vec3_t a, common_vec3_t b)
{
   common_vec3_t v;
   v.x = (a.y * b.z) - (b.y * a.z);
   v.y = (a.z * b.x) - (b.z * a.x);
   v.z = (a.x * b.y) - (b.x * a.y);
   return v;
}

static INLINE float common_vec3_dot(common_vec3_t a, common_vec3_t b)
{
   return a.x * b.x + a.y * b.y + a.z * b.z;
}

static INLINE float common_vec3_length_squared(common_vec3_t a)
{
   return common_vec3_dot(a, a);
}

static INLINE float common_vec3_length(common_vec3_t a)
{
   return sqrtf(common_vec3_dot(a, a));
}

static INLINE common_vec3_t common_vec3_normalized(common_vec3_t a)
{
   return common_vec3_div(a, common_vec3_length(a));
}

static INLINE common_vec4_t common_vec4_make(float x, float y, float z, float w)
{
   common_vec4_t v;
   v.x = x;
   v.y = y;
   v.z = z;
   v.w = w;
   return v;
}

static INLINE float common_vec4_dot(common_vec4_t a, common_vec4_t b)
{
   return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

static INLINE common_vec4_t common_vec4_div(common_vec4_t a, float scalar)
{
   a.x /= scalar;
   a.y /= scalar;
   a.z /= scalar;
   a.w /= scalar;
   return a;
}

common_quat_t common_quat_make(float w, float x, float y, float z);
common_quat_t common_quat_identity(void);
common_quat_t common_quat_rotate_x(float rad);
common_quat_t common_quat_rotate_y(float rad);
common_quat_t common_quat_rotate_z(float rad);
common_quat_t common_quat_rotate(float rad, const common_vec3_t *axis);
float common_quat_norm(const common_quat_t *q);
common_quat_t common_quat_normalized(const common_quat_t *q);
common_quat_t common_quat_conjugate(const common_quat_t *q);
common_quat_t common_quat_inverted(const common_quat_t *q);
common_quat_t common_quat_mul(const common_quat_t *a, const common_quat_t *b);
/* vec turned by q */
common_vec3_t common_quat_rotate_vec3(const common_quat_t *q, const common_vec3_t *vec);

common_mat33_t common_mat33_identity(void);
common_mat33_t common_mat33_from_quat(const common_quat_t *q);
/* A rotation matrix around the x, y, z axis */
common_mat33_t common_mat33_rotate_x(float rad);
common_mat33_t common_mat33_rotate_y(float rad);
common_mat33_t common_mat33_rotate_z(float rad);
common_mat33_t common_mat33_rotate(float rad, const common_vec3_t *axis);
common_mat33_t common_mat33_scale(const common_vec3_t *vec);
/* result = a x b; result may be a or b */
void common_mat33_mul(const common_mat33_t *a, const common_mat33_t *b, common_mat33_t *result);
void common_mat33_mul_vec3(const common_mat33_t *a, const common_vec3_t *vec,
                           common_vec3_t *result);
float common_mat33_determinant(const common_mat33_t *m);
common_mat33_t common_mat33_inverted(const common_mat33_t *m);
common_mat33_t common_mat33_transposed(const common_mat33_t *m);

common_mat44_t common_mat44_identity(void);
common_mat44_t common_mat44_from_mat33(const common_mat33_t *m33);
common_mat44_t common_mat44_from_quat(const common_quat_t *q);
common_mat44_t common_mat44_from_array(const float *arr);
common_mat44_t common_mat44_translate(const common_vec3_t *vec);
common_mat44_t common_mat44_perspective(float fov_y, float aspect_ratio, float z_near,
                                        float z_far);
/* result = a x b; result may be a or b */
void common_mat44_mul(const common_mat44_t *a, const common_mat44_t *b, common_mat44_t *result);
void common_mat44_mul_vec4(const common_mat44_t *a, const common_vec4_t *vec,
                           common_vec4_t *result);
/* For when a vec4 isn't needed, a multiplication that takes a vec3 and w */
common_vec3_t common_mat44_transform(const common_mat44_t *m, const common_vec3_t *point,
                                     float w);
float common_mat44_determinant(const common_mat44_t *m);
common_mat44_t common_mat44_inverted(const common_mat44_t *m);
common_mat44_t common_mat44_transposed(const common_mat44_t *m);

#ifdef __cplusplus
}
#endif

#endif
