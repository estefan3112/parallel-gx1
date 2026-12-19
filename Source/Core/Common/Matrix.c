/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Matrix.h"

#include <math.h>
#include <string.h>

/* Multiply a NxM matrix by a MxP matrix, of floats. out may alias a or b. */
#define MATRIX_MULTIPLY(N, M, P, a, b, out) \
   do \
   { \
      float mm_result[(N) * (P)]; \
      int mm_n, mm_m, mm_p; \
      for (mm_n = 0; mm_n != (N); ++mm_n) \
      { \
         for (mm_p = 0; mm_p != (P); ++mm_p) \
         { \
            float mm_temp = 0; \
            for (mm_m = 0; mm_m != (M); ++mm_m) \
               mm_temp += (a)[mm_n * (M) + mm_m] * (b)[mm_m * (P) + mm_p]; \
            mm_result[mm_n * (P) + mm_p] = mm_temp; \
         } \
      } \
      memcpy(out, mm_result, sizeof(mm_result)); \
   } while (0)

/* Row x, column y */
#define M3(x, y)    (m->data[(y) + (x) * 3])
#define MINV3(x, y) (result.data[(y) + (x) * 3])
#define M4(x, y)    (m->data[(y) + (x) * 4])
#define MINV4(x, y) (result.data[(y) + (x) * 4])

common_quat_t common_quat_make(float w, float x, float y, float z)
{
   common_quat_t q;
   q.data.x = x;
   q.data.y = y;
   q.data.z = z;
   q.data.w = w;
   return q;
}

common_quat_t common_quat_identity(void)
{
   return common_quat_make(1, 0, 0, 0);
}

common_quat_t common_quat_rotate(float rad, const common_vec3_t *axis)
{
   const float sin_angle_2 = sinf(rad / 2);

   return common_quat_make(cosf(rad / 2), axis->x * sin_angle_2, axis->y * sin_angle_2,
                           axis->z * sin_angle_2);
}

common_quat_t common_quat_rotate_x(float rad)
{
   const common_vec3_t axis = {{1, 0, 0}};
   return common_quat_rotate(rad, &axis);
}

common_quat_t common_quat_rotate_y(float rad)
{
   const common_vec3_t axis = {{0, 1, 0}};
   return common_quat_rotate(rad, &axis);
}

common_quat_t common_quat_rotate_z(float rad)
{
   const common_vec3_t axis = {{0, 0, 1}};
   return common_quat_rotate(rad, &axis);
}

float common_quat_norm(const common_quat_t *q)
{
   return sqrtf(common_vec4_dot(q->data, q->data));
}

common_quat_t common_quat_normalized(const common_quat_t *q)
{
   common_quat_t result;
   result.data = common_vec4_div(q->data, common_quat_norm(q));
   return result;
}

common_quat_t common_quat_conjugate(const common_quat_t *q)
{
   return common_quat_make(q->data.w, -1 * q->data.x, -1 * q->data.y, -1 * q->data.z);
}

common_quat_t common_quat_inverted(const common_quat_t *q)
{
   const common_quat_t normalized = common_quat_normalized(q);
   return common_quat_conjugate(&normalized);
}

common_quat_t common_quat_mul(const common_quat_t *lhs, const common_quat_t *rhs)
{
   const common_vec4_t a = lhs->data;
   const common_vec4_t b = rhs->data;
   common_quat_t result;

   result.data.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
   result.data.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
   result.data.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
   result.data.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
   return result;
}

common_vec3_t common_quat_rotate_vec3(const common_quat_t *q, const common_vec3_t *vec)
{
   const common_quat_t point     = common_quat_make(0, vec->x, vec->y, vec->z);
   const common_quat_t conjugate = common_quat_conjugate(q);
   const common_quat_t turned    = common_quat_mul(q, &point);
   const common_quat_t result    = common_quat_mul(&turned, &conjugate);

   return common_vec3_make(result.data.x, result.data.y, result.data.z);
}

common_mat33_t common_mat33_identity(void)
{
   common_mat33_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0] = 1.0f;
   mtx.data[4] = 1.0f;
   mtx.data[8] = 1.0f;
   return mtx;
}

common_mat33_t common_mat33_from_quat(const common_quat_t *q)
{
   const float qx = q->data.x;
   const float qy = q->data.y;
   const float qz = q->data.z;
   const float qw = q->data.w;
   common_mat33_t mtx;

   mtx.data[0] = 1 - 2 * qy * qy - 2 * qz * qz;
   mtx.data[1] = 2 * qx * qy - 2 * qz * qw;
   mtx.data[2] = 2 * qx * qz + 2 * qy * qw;
   mtx.data[3] = 2 * qx * qy + 2 * qz * qw;
   mtx.data[4] = 1 - 2 * qx * qx - 2 * qz * qz;
   mtx.data[5] = 2 * qy * qz - 2 * qx * qw;
   mtx.data[6] = 2 * qx * qz - 2 * qy * qw;
   mtx.data[7] = 2 * qy * qz + 2 * qx * qw;
   mtx.data[8] = 1 - 2 * qx * qx - 2 * qy * qy;
   return mtx;
}

common_mat33_t common_mat33_rotate_x(float rad)
{
   const float s = sinf(rad);
   const float c = cosf(rad);
   common_mat33_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0] = 1;
   mtx.data[4] = c;
   mtx.data[5] = -s;
   mtx.data[7] = s;
   mtx.data[8] = c;
   return mtx;
}

common_mat33_t common_mat33_rotate_y(float rad)
{
   const float s = sinf(rad);
   const float c = cosf(rad);
   common_mat33_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0] = c;
   mtx.data[2] = s;
   mtx.data[4] = 1;
   mtx.data[6] = -s;
   mtx.data[8] = c;
   return mtx;
}

common_mat33_t common_mat33_rotate_z(float rad)
{
   const float s = sinf(rad);
   const float c = cosf(rad);
   common_mat33_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0] = c;
   mtx.data[1] = -s;
   mtx.data[3] = s;
   mtx.data[4] = c;
   mtx.data[8] = 1;
   return mtx;
}

common_mat33_t common_mat33_rotate(float rad, const common_vec3_t *axis)
{
   const float s = sinf(rad);
   const float c = cosf(rad);
   common_mat33_t mtx;
   mtx.data[0] = axis->x * axis->x * (1 - c) + c;
   mtx.data[1] = axis->x * axis->y * (1 - c) - axis->z * s;
   mtx.data[2] = axis->x * axis->z * (1 - c) + axis->y * s;
   mtx.data[3] = axis->y * axis->x * (1 - c) + axis->z * s;
   mtx.data[4] = axis->y * axis->y * (1 - c) + c;
   mtx.data[5] = axis->y * axis->z * (1 - c) - axis->x * s;
   mtx.data[6] = axis->z * axis->x * (1 - c) - axis->y * s;
   mtx.data[7] = axis->z * axis->y * (1 - c) + axis->x * s;
   mtx.data[8] = axis->z * axis->z * (1 - c) + c;
   return mtx;
}

common_mat33_t common_mat33_scale(const common_vec3_t *vec)
{
   common_mat33_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0] = vec->x;
   mtx.data[4] = vec->y;
   mtx.data[8] = vec->z;
   return mtx;
}

void common_mat33_mul(const common_mat33_t *a, const common_mat33_t *b, common_mat33_t *result)
{
   MATRIX_MULTIPLY(3, 3, 3, a->data, b->data, result->data);
}

void common_mat33_mul_vec3(const common_mat33_t *a, const common_vec3_t *vec,
                           common_vec3_t *result)
{
   MATRIX_MULTIPLY(3, 3, 1, a->data, vec->data, result->data);
}

float common_mat33_determinant(const common_mat33_t *m)
{
   return M3(0, 0) * (M3(1, 1) * M3(2, 2) - M3(2, 1) * M3(1, 2))
      - M3(0, 1) * (M3(1, 0) * M3(2, 2) - M3(1, 2) * M3(2, 0))
      + M3(0, 2) * (M3(1, 0) * M3(2, 1) - M3(1, 1) * M3(2, 0));
}

common_mat33_t common_mat33_inverted(const common_mat33_t *m)
{
   const float invdet = 1 / common_mat33_determinant(m);
   common_mat33_t result;

   MINV3(0, 0) = (M3(1, 1) * M3(2, 2) - M3(2, 1) * M3(1, 2)) * invdet;
   MINV3(0, 1) = (M3(0, 2) * M3(2, 1) - M3(0, 1) * M3(2, 2)) * invdet;
   MINV3(0, 2) = (M3(0, 1) * M3(1, 2) - M3(0, 2) * M3(1, 1)) * invdet;
   MINV3(1, 0) = (M3(1, 2) * M3(2, 0) - M3(1, 0) * M3(2, 2)) * invdet;
   MINV3(1, 1) = (M3(0, 0) * M3(2, 2) - M3(0, 2) * M3(2, 0)) * invdet;
   MINV3(1, 2) = (M3(1, 0) * M3(0, 2) - M3(0, 0) * M3(1, 2)) * invdet;
   MINV3(2, 0) = (M3(1, 0) * M3(2, 1) - M3(2, 0) * M3(1, 1)) * invdet;
   MINV3(2, 1) = (M3(2, 0) * M3(0, 1) - M3(0, 0) * M3(2, 1)) * invdet;
   MINV3(2, 2) = (M3(0, 0) * M3(1, 1) - M3(1, 0) * M3(0, 1)) * invdet;
   return result;
}

common_mat33_t common_mat33_transposed(const common_mat33_t *m)
{
   common_mat33_t result;

   result.data[0] = m->data[0];
   result.data[1] = m->data[3];
   result.data[2] = m->data[6];
   result.data[3] = m->data[1];
   result.data[4] = m->data[4];
   result.data[5] = m->data[7];
   result.data[6] = m->data[2];
   result.data[7] = m->data[5];
   result.data[8] = m->data[8];
   return result;
}

common_mat44_t common_mat44_identity(void)
{
   common_mat44_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0]  = 1.0f;
   mtx.data[5]  = 1.0f;
   mtx.data[10] = 1.0f;
   mtx.data[15] = 1.0f;
   return mtx;
}

common_mat44_t common_mat44_from_mat33(const common_mat33_t *m33)
{
   common_mat44_t mtx;
   int i, j;

   for (i = 0; i < 3; ++i)
   {
      for (j = 0; j < 3; ++j)
         mtx.data[i * 4 + j] = m33->data[i * 3 + j];
   }

   for (i = 0; i < 3; ++i)
   {
      mtx.data[i * 4 + 3] = 0;
      mtx.data[i + 12]    = 0;
   }
   mtx.data[15] = 1.0f;
   return mtx;
}

common_mat44_t common_mat44_from_quat(const common_quat_t *q)
{
   const common_mat33_t m33 = common_mat33_from_quat(q);
   return common_mat44_from_mat33(&m33);
}

common_mat44_t common_mat44_from_array(const float *arr)
{
   common_mat44_t mtx;
   memcpy(mtx.data, arr, sizeof(mtx.data));
   return mtx;
}

common_mat44_t common_mat44_translate(const common_vec3_t *vec)
{
   common_mat44_t mtx = common_mat44_identity();
   mtx.data[3]  = vec->x;
   mtx.data[7]  = vec->y;
   mtx.data[11] = vec->z;
   return mtx;
}

common_mat44_t common_mat44_perspective(float fov_y, float aspect_ratio, float z_near,
                                        float z_far)
{
   const float tan_half_fov_y = tanf(fov_y / 2);
   common_mat44_t mtx;
   memset(&mtx, 0, sizeof(mtx));
   mtx.data[0]  = 1 / (aspect_ratio * tan_half_fov_y);
   mtx.data[5]  = 1 / tan_half_fov_y;
   mtx.data[10] = -(z_far + z_near) / (z_far - z_near);
   mtx.data[11] = -(2 * z_far * z_near) / (z_far - z_near);
   mtx.data[14] = -1;
   return mtx;
}

void common_mat44_mul(const common_mat44_t *a, const common_mat44_t *b, common_mat44_t *result)
{
   MATRIX_MULTIPLY(4, 4, 4, a->data, b->data, result->data);
}

void common_mat44_mul_vec4(const common_mat44_t *a, const common_vec4_t *vec,
                           common_vec4_t *result)
{
   MATRIX_MULTIPLY(4, 4, 1, a->data, vec->data, result->data);
}

common_vec3_t common_mat44_transform(const common_mat44_t *m, const common_vec3_t *v, float w)
{
   float point[4];
   float result[4];

   point[0] = v->x;
   point[1] = v->y;
   point[2] = v->z;
   point[3] = w;
   MATRIX_MULTIPLY(4, 4, 1, m->data, point, result);
   return common_vec3_make(result[0], result[1], result[2]);
}

float common_mat44_determinant(const common_mat44_t *mtx)
{
   const float *m = mtx->data;
   return m[12] * m[9] * m[6] * m[3] - m[8] * m[13] * m[6] * m[3] - m[12] * m[5] * m[10] * m[3] +
      m[4] * m[13] * m[10] * m[3] + m[8] * m[5] * m[14] * m[3] - m[4] * m[9] * m[14] * m[3] -
      m[12] * m[9] * m[2] * m[7] + m[8] * m[13] * m[2] * m[7] + m[12] * m[1] * m[10] * m[7] -
      m[0] * m[13] * m[10] * m[7] - m[8] * m[1] * m[14] * m[7] + m[0] * m[9] * m[14] * m[7] +
      m[12] * m[5] * m[2] * m[11] - m[4] * m[13] * m[2] * m[11] - m[12] * m[1] * m[6] * m[11] +
      m[0] * m[13] * m[6] * m[11] + m[4] * m[1] * m[14] * m[11] - m[0] * m[5] * m[14] * m[11] -
      m[8] * m[5] * m[2] * m[15] + m[4] * m[9] * m[2] * m[15] + m[8] * m[1] * m[6] * m[15] -
      m[0] * m[9] * m[6] * m[15] - m[4] * m[1] * m[10] * m[15] + m[0] * m[5] * m[10] * m[15];
}

common_mat44_t common_mat44_inverted(const common_mat44_t *m)
{
   const float invdet = 1 / common_mat44_determinant(m);
   common_mat44_t result;
   double A2323, A1323, A1223, A0323, A0223, A0123, A2313, A1313, A1213, A2312, A1312,
          A1212, A0313, A0213, A0312, A0212, A0113, A0112;

   A2323 = M4(2, 2) * M4(3, 3) - M4(2, 3) * M4(3, 2);
   A1323 = M4(2, 1) * M4(3, 3) - M4(2, 3) * M4(3, 1);
   A1223 = M4(2, 1) * M4(3, 2) - M4(2, 2) * M4(3, 1);
   A0323 = M4(2, 0) * M4(3, 3) - M4(2, 3) * M4(3, 0);
   A0223 = M4(2, 0) * M4(3, 2) - M4(2, 2) * M4(3, 0);
   A0123 = M4(2, 0) * M4(3, 1) - M4(2, 1) * M4(3, 0);
   A2313 = M4(1, 2) * M4(3, 3) - M4(1, 3) * M4(3, 2);
   A1313 = M4(1, 1) * M4(3, 3) - M4(1, 3) * M4(3, 1);
   A1213 = M4(1, 1) * M4(3, 2) - M4(1, 2) * M4(3, 1);
   A2312 = M4(1, 2) * M4(2, 3) - M4(1, 3) * M4(2, 2);
   A1312 = M4(1, 1) * M4(2, 3) - M4(1, 3) * M4(2, 1);
   A1212 = M4(1, 1) * M4(2, 2) - M4(1, 2) * M4(2, 1);
   A0313 = M4(1, 0) * M4(3, 3) - M4(1, 3) * M4(3, 0);
   A0213 = M4(1, 0) * M4(3, 2) - M4(1, 2) * M4(3, 0);
   A0312 = M4(1, 0) * M4(2, 3) - M4(1, 3) * M4(2, 0);
   A0212 = M4(1, 0) * M4(2, 2) - M4(1, 2) * M4(2, 0);
   A0113 = M4(1, 0) * M4(3, 1) - M4(1, 1) * M4(3, 0);
   A0112 = M4(1, 0) * M4(2, 1) - M4(1, 1) * M4(2, 0);

   MINV4(0, 0) = invdet * (M4(1, 1) * A2323 - M4(1, 2) * A1323 + M4(1, 3) * A1223);
   MINV4(0, 1) = invdet * -(M4(0, 1) * A2323 - M4(0, 2) * A1323 + M4(0, 3) * A1223);
   MINV4(0, 2) = invdet * (M4(0, 1) * A2313 - M4(0, 2) * A1313 + M4(0, 3) * A1213);
   MINV4(0, 3) = invdet * -(M4(0, 1) * A2312 - M4(0, 2) * A1312 + M4(0, 3) * A1212);
   MINV4(1, 0) = invdet * -(M4(1, 0) * A2323 - M4(1, 2) * A0323 + M4(1, 3) * A0223);
   MINV4(1, 1) = invdet * (M4(0, 0) * A2323 - M4(0, 2) * A0323 + M4(0, 3) * A0223);
   MINV4(1, 2) = invdet * -(M4(0, 0) * A2313 - M4(0, 2) * A0313 + M4(0, 3) * A0213);
   MINV4(1, 3) = invdet * (M4(0, 0) * A2312 - M4(0, 2) * A0312 + M4(0, 3) * A0212);
   MINV4(2, 0) = invdet * (M4(1, 0) * A1323 - M4(1, 1) * A0323 + M4(1, 3) * A0123);
   MINV4(2, 1) = invdet * -(M4(0, 0) * A1323 - M4(0, 1) * A0323 + M4(0, 3) * A0123);
   MINV4(2, 2) = invdet * (M4(0, 0) * A1313 - M4(0, 1) * A0313 + M4(0, 3) * A0113);
   MINV4(2, 3) = invdet * -(M4(0, 0) * A1312 - M4(0, 1) * A0312 + M4(0, 3) * A0112);
   MINV4(3, 0) = invdet * -(M4(1, 0) * A1223 - M4(1, 1) * A0223 + M4(1, 2) * A0123);
   MINV4(3, 1) = invdet * (M4(0, 0) * A1223 - M4(0, 1) * A0223 + M4(0, 2) * A0123);
   MINV4(3, 2) = invdet * -(M4(0, 0) * A1213 - M4(0, 1) * A0213 + M4(0, 2) * A0113);
   MINV4(3, 3) = invdet * (M4(0, 0) * A1212 - M4(0, 1) * A0212 + M4(0, 2) * A0112);
   return result;
}

common_mat44_t common_mat44_transposed(const common_mat44_t *m)
{
   common_mat44_t result;

   result.data[0]  = m->data[0];
   result.data[1]  = m->data[4];
   result.data[2]  = m->data[8];
   result.data[3]  = m->data[12];
   result.data[4]  = m->data[1];
   result.data[5]  = m->data[5];
   result.data[6]  = m->data[9];
   result.data[7]  = m->data[13];
   result.data[8]  = m->data[2];
   result.data[9]  = m->data[6];
   result.data[10] = m->data[10];
   result.data[11] = m->data[14];
   result.data[12] = m->data[3];
   result.data[13] = m->data[7];
   result.data[14] = m->data[11];
   result.data[15] = m->data[15];
   return result;
}
