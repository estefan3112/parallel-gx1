/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MATRIX_H
#define COMMON_MATRIX_H

#ifdef __cplusplus
#include <cmath>
#include <functional>
#include <type_traits>
#endif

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

#ifdef __cplusplus

/* The C++ classes the functions above replace, for the callers still on them */

namespace Common
{
template <typename T>
union TVec3
{
  constexpr TVec3() = default;
  constexpr TVec3(T _x, T _y, T _z) : data{_x, _y, _z} {}

  template <typename OtherT>
  constexpr explicit TVec3(const TVec3<OtherT>& other) : TVec3(other.x, other.y, other.z)
  {
  }

  constexpr bool operator==(const TVec3& other) const
  {
    return x == other.x && y == other.y && z == other.z;
  }

  constexpr TVec3 Cross(const TVec3& rhs) const
  {
    return {(y * rhs.z) - (rhs.y * z), (z * rhs.x) - (rhs.z * x), (x * rhs.y) - (rhs.x * y)};
  }
  constexpr T Dot(const TVec3& other) const { return x * other.x + y * other.y + z * other.z; }
  constexpr T LengthSquared() const { return Dot(*this); }
  T Length() const { return std::sqrt(LengthSquared()); }
  TVec3 Normalized() const { return *this / Length(); }

  constexpr TVec3& operator+=(const TVec3& rhs)
  {
    x += rhs.x;
    y += rhs.y;
    z += rhs.z;
    return *this;
  }

  constexpr TVec3& operator-=(const TVec3& rhs)
  {
    x -= rhs.x;
    y -= rhs.y;
    z -= rhs.z;
    return *this;
  }

  constexpr TVec3& operator*=(const TVec3& rhs)
  {
    x *= rhs.x;
    y *= rhs.y;
    z *= rhs.z;
    return *this;
  }

  constexpr TVec3& operator/=(const TVec3& rhs)
  {
    x /= rhs.x;
    y /= rhs.y;
    z /= rhs.z;
    return *this;
  }

  constexpr TVec3 operator-() const { return {-x, -y, -z}; }

  // Apply function to each element and return the result.
  template <typename F>
  auto Map(F&& f) const -> TVec3<decltype(f(T{}))>
  {
    return {f(x), f(y), f(z)};
  }

  template <typename F, typename T2>
  auto Map(F&& f, const TVec3<T2>& t) const -> TVec3<decltype(f(T{}, t.x))>
  {
    return {f(x, t.x), f(y, t.y), f(z, t.z)};
  }

  template <typename F, typename T2>
  auto Map(F&& f, T2 scalar) const -> TVec3<decltype(f(T{}, scalar))>
  {
    return {f(x, scalar), f(y, scalar), f(z, scalar)};
  }

  T data[3] = {};

  struct
  {
    T x;
    T y;
    T z;
  };
};

template <typename T>
TVec3<bool> operator<(const TVec3<T>& lhs, const TVec3<T>& rhs)
{
  return lhs.Map(std::less<T>{}, rhs);
}

constexpr TVec3<bool> operator!(const TVec3<bool>& vec)
{
  return {!vec.x, !vec.y, !vec.z};
}

template <typename T>
auto operator+(const TVec3<T>& lhs, const TVec3<T>& rhs) -> TVec3<decltype(lhs.x + rhs.x)>
{
  return lhs.Map(std::plus<decltype(lhs.x + rhs.x)>{}, rhs);
}

template <typename T>
auto operator-(const TVec3<T>& lhs, const TVec3<T>& rhs) -> TVec3<decltype(lhs.x - rhs.x)>
{
  return lhs.Map(std::minus<decltype(lhs.x - rhs.x)>{}, rhs);
}

template <typename T1, typename T2>
auto operator*(const TVec3<T1>& lhs, const TVec3<T2>& rhs) -> TVec3<decltype(lhs.x * rhs.x)>
{
  return lhs.Map(std::multiplies<decltype(lhs.x * rhs.x)>{}, rhs);
}

template <typename T>
auto operator/(const TVec3<T>& lhs, const TVec3<T>& rhs) -> TVec3<decltype(lhs.x / rhs.x)>
{
  return lhs.Map(std::divides<decltype(lhs.x / rhs.x)>{}, rhs);
}

template <typename T1, typename T2>
auto operator*(const TVec3<T1>& lhs, T2 scalar) -> TVec3<decltype(lhs.x * scalar)>
{
  return lhs.Map(std::multiplies<decltype(lhs.x * scalar)>{}, scalar);
}

template <typename T1, typename T2>
auto operator/(const TVec3<T1>& lhs, T2 scalar) -> TVec3<decltype(lhs.x / scalar)>
{
  return lhs.Map(std::divides<decltype(lhs.x / scalar)>{}, scalar);
}

using Vec3 = TVec3<float>;
using DVec3 = TVec3<double>;

template <typename T>
union TVec4
{
  constexpr TVec4() = default;
  constexpr TVec4(TVec3<T> _vec, T _w) : TVec4{_vec.x, _vec.y, _vec.z, _w} {}
  constexpr TVec4(T _x, T _y, T _z, T _w) : data{_x, _y, _z, _w} {}

  constexpr bool operator==(const TVec4& other) const
  {
    return x == other.x && y == other.y && z == other.z && w == other.w;
  }

  constexpr T Dot(const TVec4& other) const
  {
    return x * other.x + y * other.y + z * other.z + w * other.w;
  }

  constexpr TVec4& operator*=(const TVec4& rhs)
  {
    x *= rhs.x;
    y *= rhs.y;
    z *= rhs.z;
    w *= rhs.w;
    return *this;
  }

  constexpr TVec4& operator/=(const TVec4& rhs)
  {
    x /= rhs.x;
    y /= rhs.y;
    z /= rhs.z;
    w /= rhs.w;
    return *this;
  }

  constexpr TVec4& operator*=(T scalar) { return *this *= TVec4{scalar, scalar, scalar, scalar}; }
  constexpr TVec4& operator/=(T scalar) { return *this /= TVec4{scalar, scalar, scalar, scalar}; }

  T data[4] = {};

  struct
  {
    T x;
    T y;
    T z;
    T w;
  };
};

template <typename T>
constexpr TVec4<T> operator*(TVec4<T> lhs, std::common_type_t<T> scalar)
{
  return lhs *= scalar;
}

template <typename T>
constexpr TVec4<T> operator/(TVec4<T> lhs, std::common_type_t<T> scalar)
{
  return lhs /= scalar;
}

using Vec4 = TVec4<float>;
using DVec4 = TVec4<double>;

template <typename T>
union TVec2
{
  constexpr TVec2() = default;
  constexpr TVec2(T _x, T _y) : data{_x, _y} {}

  template <typename OtherT>
  constexpr explicit TVec2(const TVec2<OtherT>& other) : TVec2(other.x, other.y)
  {
  }

  constexpr bool operator==(const TVec2& other) const { return x == other.x && y == other.y; }

  constexpr T Cross(const TVec2& rhs) const { return (x * rhs.y) - (y * rhs.x); }
  constexpr T Dot(const TVec2& rhs) const { return (x * rhs.x) + (y * rhs.y); }
  constexpr T LengthSquared() const { return Dot(*this); }
  T Length() const { return std::sqrt(LengthSquared()); }
  TVec2 Normalized() const { return *this / Length(); }

  constexpr TVec2& operator+=(const TVec2& rhs)
  {
    x += rhs.x;
    y += rhs.y;
    return *this;
  }

  constexpr TVec2& operator-=(const TVec2& rhs)
  {
    x -= rhs.x;
    y -= rhs.y;
    return *this;
  }

  constexpr TVec2& operator*=(const TVec2& rhs)
  {
    x *= rhs.x;
    y *= rhs.y;
    return *this;
  }

  constexpr TVec2& operator/=(const TVec2& rhs)
  {
    x /= rhs.x;
    y /= rhs.y;
    return *this;
  }

  constexpr TVec2& operator*=(T scalar)
  {
    x *= scalar;
    y *= scalar;
    return *this;
  }

  constexpr TVec2& operator/=(T scalar)
  {
    x /= scalar;
    y /= scalar;
    return *this;
  }

  constexpr TVec2 operator-() const { return {-x, -y}; }

  T data[2] = {};

  struct
  {
    T x;
    T y;
  };
};

template <typename T>
constexpr TVec2<bool> operator<(const TVec2<T>& lhs, const TVec2<T>& rhs)
{
  return {lhs.x < rhs.x, lhs.y < rhs.y};
}

constexpr TVec2<bool> operator!(const TVec2<bool>& vec)
{
  return {!vec.x, !vec.y};
}

template <typename T>
constexpr TVec2<T> operator+(TVec2<T> lhs, const TVec2<T>& rhs)
{
  return lhs += rhs;
}

template <typename T>
constexpr TVec2<T> operator-(TVec2<T> lhs, const TVec2<T>& rhs)
{
  return lhs -= rhs;
}

template <typename T>
constexpr TVec2<T> operator*(TVec2<T> lhs, const TVec2<T>& rhs)
{
  return lhs *= rhs;
}

template <typename T>
constexpr TVec2<T> operator/(TVec2<T> lhs, const TVec2<T>& rhs)
{
  return lhs /= rhs;
}

template <typename T, typename T2>
constexpr auto operator*(TVec2<T> lhs, T2 scalar)
{
  return TVec2<decltype(lhs.x * scalar)>(lhs) *= scalar;
}

template <typename T, typename T2>
constexpr auto operator/(TVec2<T> lhs, T2 scalar)
{
  return TVec2<decltype(lhs.x / scalar)>(lhs) /= scalar;
}

using Vec2 = TVec2<float>;
using DVec2 = TVec2<double>;

class Matrix33;

class Quaternion
{
public:
  static Quaternion Identity();

  static Quaternion RotateX(float rad);
  static Quaternion RotateY(float rad);
  static Quaternion RotateZ(float rad);

  // Returns a quaternion with rotations about each axis simultaneously (e.g processing gyroscope
  // input)

  static Quaternion Rotate(float rad, const Vec3& axis);

  Quaternion() = default;
  Quaternion(float w, float x, float y, float z);

  float Norm() const;
  Quaternion Normalized() const;
  Quaternion Conjugate() const;
  Quaternion Inverted() const;

  Quaternion& operator*=(const Quaternion& rhs);

  Vec4 data;
};

Quaternion operator*(Quaternion lhs, const Quaternion& rhs);
Vec3 operator*(const Quaternion& lhs, const Vec3& rhs);

class Matrix33
{
public:
  static Matrix33 Identity();
  static Matrix33 FromQuaternion(const Quaternion&);

  // Return a rotation matrix around the x,y,z axis
  static Matrix33 RotateX(float rad);
  static Matrix33 RotateY(float rad);
  static Matrix33 RotateZ(float rad);

  static Matrix33 Rotate(float rad, const Vec3& axis);

  static Matrix33 Scale(const Vec3& vec);

  // set result = a x b
  static void Multiply(const Matrix33& a, const Matrix33& b, Matrix33* result);
  static void Multiply(const Matrix33& a, const Vec3& vec, Vec3* result);

  float Determinant() const;
  Matrix33 Inverted() const;
  Matrix33 Transposed() const;

  Matrix33& operator*=(const Matrix33& rhs)
  {
    Multiply(*this, rhs, this);
    return *this;
  }

  // Note: Row-major storage order.
  float data[9];
};

inline Matrix33 operator*(Matrix33 lhs, const Matrix33& rhs)
{
  return lhs *= rhs;
}

inline Vec3 operator*(const Matrix33& lhs, Vec3 rhs)
{
  Matrix33::Multiply(lhs, rhs, &rhs);
  return rhs;
}

class Matrix44
{
public:
  static Matrix44 Identity();
  static Matrix44 FromMatrix33(const Matrix33& m33);
  static Matrix44 FromQuaternion(const Quaternion& q);
  static Matrix44 FromArray(const float* arr);

  static Matrix44 Translate(const Vec3& vec);
  static Matrix44 Perspective(float fov_y, float aspect_ratio, float z_near, float z_far);

  static void Multiply(const Matrix44& a, const Matrix44& b, Matrix44* result);
  static void Multiply(const Matrix44& a, const Vec4& vec, Vec4* result);

  // For when a vec4 isn't needed a multiplication function that takes a Vec3 and w:
  Vec3 Transform(const Vec3& point, float w) const;

  float Determinant() const;
  Matrix44 Inverted() const;
  Matrix44 Transposed() const;

  Matrix44& operator*=(const Matrix44& rhs)
  {
    Multiply(*this, rhs, this);
    return *this;
  }

  // Note: Row-major storage order.
  float data[16];
};

inline Matrix44 operator*(Matrix44 lhs, const Matrix44& rhs)
{
  return lhs *= rhs;
}

inline Vec4 operator*(const Matrix44& lhs, Vec4 rhs)
{
  Matrix44::Multiply(lhs, rhs, &rhs);
  return rhs;
}

}  // namespace Common

#endif

#endif
