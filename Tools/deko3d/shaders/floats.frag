#version 450
/* the float operations and their modifiers */
layout(location = 0) in vec4 v;
layout(location = 1) centroid in vec3 n;
layout(location = 0) out vec4 o;
layout(std140, set = 0, binding = 0) uniform U
{
   vec4 a[4];
   mat4 m;
   float g;
};

void main()
{
   vec4 x  = v * a[0] + vec4(1.0, -2.0, 0.123456, 3.0);
   vec4 y  = -abs(x) + abs(-a[1] * 0.7);
   vec4 z  = min(-x, abs(y)) - max(x, -y);
   vec3 u  = normalize(n + vec3(0.5, 0.25, 1.0));
   vec4 t  = m * x + y * m;
   float l = length(u.xy) + sqrt(abs(v.x)) + inversesqrt(abs(v.y) + 1.0);
   vec4 r  = round(x * 3.0) + floor(y) + ceil(z) + trunc(x) + fract(z);
   float p = pow(abs(v.x) + 0.25, 1.7) + exp2(v.y) + log2(abs(v.z) + 0.5);
   vec3 k  = cross(u, x.xyz);
   bvec4 c = lessThan(x, y);
   vec4 s  = mix(x, y, clamp(v.w, 0.0, 1.0)) + sign(z) + step(x, y);
   if (isnan(a[2].x) || any(greaterThan(z, vec4(50.0))) && !all(c))
      s = s.wzyx;
   s = mix(s, r, c);
   o = clamp(t * 0.01, -4.0, 4.0) + s * 0.1 + r * 0.01 + vec4(k, l) + p;
   o += vec4(dFdx(v.x) * 16.0, 0.0, dFdx(x.z), 0.0);
   o = o / (abs(a[3]) + 1.0) + (g != 0.0 ? 1.0 / (abs(g) + 1.0) : 0.0);
}
