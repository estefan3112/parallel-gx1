/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * picdiff - compares pictures the stutter harness wrote (--pictures):
 *
 *   picdiff <most> <picture> <picture>
 *
 * Exits with 1 where a colour is further apart than most, printing how many
 * pixels are and by how much at worst. Alpha is not looked at. C89.
 */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
   unsigned long at = 0, bad = 0;
   int worst = 0;
   int most;
   FILE *a, *b;
   if (argc != 4)
      return 2;
   most = atoi(argv[1]);
   a    = fopen(argv[2], "rb");
   b    = fopen(argv[3], "rb");
   if (!a || !b)
   {
      printf("%s: no picture\n", a ? argv[3] : argv[2]);
      return 1;
   }
   for (;; at++)
   {
      unsigned char p[4], q[4];
      const size_t n = fread(p, 1, 4, a);
      int i, far = 0;
      if (fread(q, 1, 4, b) != n)
      {
         printf("%s: another size\n", argv[2]);
         return 1;
      }
      if (n != 4)
         break;
      for (i = 0; i < 3; i++)
      {
         const int d = p[i] > q[i] ? p[i] - q[i] : q[i] - p[i];
         if (d > worst)
            worst = d;
         far |= d > most;
      }
      bad += (unsigned long)far;
   }
   fclose(a);
   fclose(b);
   if (bad)
      printf("%s: %lu of %lu pixels differ, by %d at most\n", argv[2], bad, at, worst);
   return bad != 0;
}
