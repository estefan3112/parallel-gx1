#version 450
/* attributes, a vertex pulled from a storage buffer, clip distances */
layout(location = 0) in vec4 p;
layout(location = 3) in uvec4 q;
layout(location = 5) in vec2 t;
layout(location = 0) out Out
{
   vec4  color;
   vec3  tex[2];
   float d;
} vs;
out gl_PerVertex
{
   vec4  gl_Position;
   float gl_ClipDistance[2];
};
layout(std140, set = 0, binding = 1) uniform U
{
   mat4  m;
   vec4  pos[64];
   uint  stride;
};
layout(std430, set = 2, binding = 1) readonly buffer B
{
   uint data[];
};

void main()
{
   uint at      = uint(gl_VertexIndex) * (stride & 31u);
   uvec4 raw    = uvec4(data[at], data[at + 1u], data[at + 2u], data[3]);
   uint row     = q.x & 63u;
   vec4 x       = vec4(dot(pos[row], p), dot(pos[(row + 1u) & 63u], p), p.z, 1.0);
   gl_Position  = m * x;
   gl_ClipDistance[0] = gl_Position.z + gl_Position.w;
   gl_ClipDistance[1] = -gl_Position.z;
   vs.color     = vec4(raw & 255u) / 255.0;
   for (int i = 0; i < 2; i++)
      vs.tex[i] = vec3(t * float(i + 1), uintBitsToFloat(raw.w));
   vs.d         = float(q.y);
}
