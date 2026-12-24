#version 450
/* arrays indexed as it runs: of variables, uniforms and textures */
layout(location = 0) in vec3 v;
layout(location = 0, index = 0) out vec4 o;
layout(location = 0, index = 1) out vec4 o1;
layout(set = 1, binding = 0) uniform sampler2DArray s[8];
layout(std140, set = 0, binding = 0) uniform U
{
   ivec4 a[8];
   vec4  c[8];
};
struct State
{
   ivec4 reg[4];
   bool  on[3];
   float f;
};

void set_reg(inout State t, int i, ivec4 x)
{
   t.reg[i & 3] = x;
   t.on[2]      = !t.on[2];
}

void main()
{
   State t;
   for (int i = 0; i < 4; i++)
      t.reg[i] = ivec4(i, i + 1, i + 2, i + 3);
   t.on[0] = t.on[1] = false;
   t.on[2] = true;
   t.f     = 0.0;
   for (int i = 0; i < 6; i++)
   {
      set_reg(t, a[i].x, a[i & 1] + t.reg[(a[i].y >> 1) & 3].wzyx);
      if (t.on[i % 3])
         t.f += c[a[i].z & 7][i & 3];
   }
   vec4 q = texture(s[a[0].w & 7], v) + textureLod(s[a[1].w & 7], v, 2.0) +
         texelFetch(s[3], ivec3(ivec2(v.xy * 64.0), 0), 1);
   q     += texture(s[1], v, c[1].x * 0.01);
   o  = vec4(t.reg[0] + t.reg[1] * 2 + t.reg[2] * 3 + t.reg[3]) / 64.0 + q + t.f;
   o1 = vec4(textureSize(s[5], a[2].w & 3), 1) / 64.0 + (t.on[2] ? 1.0 : 0.0);
}
