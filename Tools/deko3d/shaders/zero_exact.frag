#version 450
/* every output is zero: what the reference compiler only comes near to or
 * has wrong - division, products of negative constants, differences down the
 * screen - checked against itself */
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
layout(set = 1, binding = 0) uniform sampler2DArray s[8];
layout(std140, set = 0, binding = 0) uniform U
{
   ivec4 a[4];
   uvec4 b[4];
};

uint bad_u(uint n, uint d)
{
   uint q = n / d;
   uint r = n % d;
   return (q * d + r == n && r < d) ? 0u : 1u;
}

uint bad_s(int n, int d)
{
   int q = n / d;
   int r = n - q * d;
   bool sign_ok = r == 0 || (r < 0) == (n < 0);
   return (abs(r) < abs(d) && sign_ok) ? 0u : 1u;
}

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   uint  n = 0u;
   n += bad_u(b[0].x, max(b[1].x, 1u));
   n += bad_u(b[0].y * 0x10203u, max(b[1].y & 0xFFFu, 1u));
   n += bad_u(b[0].z | 0xF0000000u, max(b[1].z & 0xFu, 1u));
   n += bad_u(0xFFFFFFFFu, max(b[1].w, 1u));
   n += bad_u(b[2].x, 7u) + bad_u(b[2].x * 0x01010101u, 255u) + bad_u(b[2].y, 0x80000001u);
   n += bad_s(a[0].x - a[1].x, max(a[2].x & 0x7FF, 1));
   n += bad_s(a[0].y - a[1].y, -max(a[2].y & 0x7FF, 1));
   n += (a[3].y * -7 + (a[3].y << 3) == a[3].y) ? 0u : 1u;
   n += (a[3].z * -30000 + a[3].z * 30001 == a[3].z) ? 0u : 1u;
   n += ((a[0].w % 5 + 5) % 5 == a[0].w - 5 * int(floor(float(a[0].w & 0xFFFF) / 5.0)) ||
         a[0].w < 0 || a[0].w > 0xFFFF) ? 0u : 1u;
   o.x = float(n);
   /* the rows of the picture go up with y */
   o.y = abs(dFdy(gl_FragCoord.y) - 1.0) + abs(dFdy(gl_FragCoord.x)) +
         abs(dFdx(gl_FragCoord.x) - 1.0) + abs(dFdx(gl_FragCoord.y));
   o.z = (p.y & 1) == 0 ? dFdy(float(p.y * 3)) - 3.0 : dFdy(float(p.y * 5)) - 5.0;
   /* the test's textures are 64 by 32, with four levels */
   o.w = float(abs(textureSize(s[a[2].w & 7], 1).x - 32) + abs(textureQueryLevels(s[2]) - 4));
}
