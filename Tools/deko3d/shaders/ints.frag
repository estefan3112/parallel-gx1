#version 450
/* multiplies of every width, shifts, fields, bounds, division */
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
layout(std140, set = 0, binding = 0) uniform U
{
   ivec4 a[4];
   uvec4 b[4];
};

vec4 show(uvec4 x)
{
   return vec4(x & uvec4(0xFFFu)) + vec4((x >> 12) & uvec4(0xFFFu)) / 4096.0 +
         vec4(x >> 24) * 8192.0;
}

void main()
{
   ivec4 p = a[0] * a[1];
   uvec4 q = b[0] * b[1];
   int s0  = (a[2].x & 0xFF) * (a[2].y & 0xFFFF);
   int s1  = clamp(a[2].z, -1024, 1023) * clamp(a[2].w, -255, 255);
   int s2  = a[3].x * 0x12345 + a[3].z * 48;
   uvec4 r = (b[2] >> (b[3] & 31u)) ^ (b[2] << 3u) ^ uvec4(a[1] >> 5);
   uint d  = b[2].x / 16u + b[2].z % 64u;
   int e   = bitfieldExtract(a[2].x, 3, 7) + int(bitfieldExtract(b[2].y, 20, 12));
   ivec4 m = min(max(a[0], a[2]), ivec4(300)) - max(a[1], ivec4(-20));
   uvec4 n = min(b[0], b[2]) + max(b[1], uvec4(77u));
   bool t  = a[0].x < a[1].x && (b[0].y >= b[1].y || a[2].z == a[3].z) != (a[1].w > 5);
   o = show(uvec4(p)) + show(q) * 0.5 + show(r) * 0.25 + show(uvec4(m)) + show(n);
   o.x += float(s0 & 0xFFFFFF) + float(s1);
   o.y += float(s2 & 0xFFFFFF) + float(e);
   o.z += float(d & 0xFFFFFFu) + (t ? 1.0 : 0.0);
   o.w += float(~a[3].w & 0xFF) + float(abs(s1) | 1);
   o = vec4(uvec4(fract(o / 4096.0) * 255.0)) / 255.0 + v * 0.0;
}
