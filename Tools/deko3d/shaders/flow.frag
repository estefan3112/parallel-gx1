#version 450
/* loops left and gone on with from inside branches and switches, functions
 * that return from inside loops, and values that go around them */
layout(location = 0) in vec4 v;
layout(location = 1) flat in vec4 w;
layout(location = 0) out vec4 o;
layout(std140, set = 0, binding = 0) uniform U
{
   ivec4 a[4];
   uvec4 b[4];
   vec4  c[8];
};

int find(int key, int n)
{
   for (int i = 0; i < n; i++)
   {
      if (a[i & 3].x == key)
         return i;
      if ((i & 5) == 5)
      {
         for (int j = 0; j < 3; j++)
            if (a[j].y > key + i)
               return j + 100;
      }
   }
   return -1;
}

int kind(int k)
{
   switch (k)
   {
      case 0:
         return 7;
      case 1:
         k += 3;
      case 2:
         k *= 5;
         break;
      case 9:
         return k - 4;
      default:
         k = -k;
         break;
   }
   return k + 1;
}

void main()
{
   int n    = (a[0].z & 15) + int(v.x * 8.0);
   int sum  = 0;
   uint h   = 7u;
   vec4 acc = vec4(0.0);
   for (int i = 0; i < n; i++)
   {
      int m = (i * 7 + a[1].x) & 15;
      if (m == 3)
         continue;
      switch (m)
      {
         case 0:
            sum += 1;
            break;
         case 1:
         case 2:
            sum += 2;
            if (sum > 9)
               break;
            sum ^= 5;
            break;
         case 4:
            sum -= 3;
            continue;
         case 5:
            sum += kind(i);
         case 6:
            sum += 11;
            break;
         case 7:
            sum = sum << 1;
            break;
         default:
            h = h * 33u + uint(m);
      }
      if (sum > 200)
         break;
      if (v.y > 0.25)
      {
         if (v.z < 0.5)
            acc += c[i & 7];
         else if (i > 4)
         {
            acc.x += 1.0;
            continue;
         }
      }
      acc.yz = acc.zy + 0.5;
   }
   int k = 0;
   do
   {
      k += 3;
      if ((k & a[2].x) == 2)
         break;
   } while (k < 20);
   int f = find(a[3].x & 7, 9);
   o = vec4(float(sum) / 16.0, float(h & 255u) / 255.0, acc.x + acc.y, acc.z + float(k)) +
         vec4(float(f), float(kind(a[2].y & 15)), w.x, float(find(3, 4)));
}
