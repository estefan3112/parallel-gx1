#version 450
/* discards, depth, a storage buffer's atomics, a texel buffer, and more
 * conditions alive at once than there are predicates */
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
layout(set = 1, binding = 8) uniform usamplerBuffer b;
layout(std140, set = 0, binding = 0) uniform U
{
   ivec4 a[4];
   vec4  c[4];
};
layout(std430, set = 2, binding = 0) buffer Box
{
   int box[4];
};

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   bvec4 m = greaterThan(v, c[0]);
   bvec4 n = lessThan(v, c[1]);
   bvec4 k = equal(a[0], a[1]);
   bool  z = a[2].x > a[2].y;
   if ((m.x && n.x) || (m.y != n.y))
      discard;
   uvec4 t = texelFetch(b, p.x + a[3].x);
   atomicMin(box[0], p.x);
   atomicMax(box[1], p.x);
   atomicMin(box[2], p.y);
   atomicMax(box[3], p.y);
   float s = 0.0;
   s += m.x ? 1.0 : 2.0;
   s += n.x ? 3.0 : 5.0;
   s += k.x ? 7.0 : 11.0;
   s += m.z ? 13.0 : 17.0;
   s += n.z ? 19.0 : 23.0;
   s += k.z ? 29.0 : 31.0;
   s += m.w ? 37.0 : 41.0;
   s += n.w ? 43.0 : 47.0;
   s += k.w ? 53.0 : 59.0;
   s += z ? 61.0 : 67.0;
   s += m.x != k.w ? 71.0 : 73.0;
   if (z && a[2].z > 0)
   {
      o = vec4(t & 255u) / 255.0;
      if (o.x > 0.9)
         discard;
   }
   else
      o = vec4(s / 512.0, v.yzw);
   gl_FragDepth = gl_FragCoord.z * 0.5 + s / 1024.0;
}
