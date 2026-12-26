/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/SetupUnit.h"

#include <boolean.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "VideoBackends/Software/Clipper.h"
#include "VideoCommon/IndexGenerator.h"

void sw_setup_init(struct sw_setup *setup, u32 primitive)
{
   setup->primitive = primitive;
   setup->count = 0;
   setup->vertices[0] = &setup->storage[0];
   setup->vertices[1] = &setup->storage[1];
   setup->vertices[2] = &setup->storage[2];
   setup->next = setup->vertices[0];
}

struct sw_vertex *sw_setup_next_vertex(struct sw_setup *setup)
{
   memset(setup->next, 0, sizeof(*setup->next));
   return setup->next;
}

/* Whether a primitive of so many vertices still wants some */
static bool wants_more(struct sw_setup *setup, int vertices)
{
   if (setup->count >= vertices - 1)
      return false;
   setup->next = setup->vertices[++setup->count];
   return true;
}

static void draw_triangle(struct sw_setup *setup)
{
   sw_clip_triangle(setup->vertices[0], setup->vertices[1], setup->vertices[2]);
}

static void setup_quad(struct sw_setup *setup)
{
   struct sw_vertex *second;
   if (wants_more(setup, 3))
      return;
   draw_triangle(setup);

   /* the second triangle has the first vertex and the last two */
   setup->count = (setup->count + 1) & 3;
   setup->next = &setup->storage[setup->count & 1];
   second = setup->vertices[1];
   setup->vertices[1] = setup->vertices[2];
   setup->vertices[2] = second;
}

static void setup_triangle(struct sw_setup *setup)
{
   if (wants_more(setup, 3))
      return;
   draw_triangle(setup);
   setup->count = 0;
   setup->next = setup->vertices[0];
}

static void setup_triangle_strip(struct sw_setup *setup)
{
   if (wants_more(setup, 3))
      return;
   draw_triangle(setup);
   setup->count++;
   setup->vertices[2 - (setup->count & 1)] = setup->vertices[0];
   setup->next = setup->vertices[0];
   setup->vertices[0] = &setup->storage[(setup->count + 1) % 3];
}

static void setup_triangle_fan(struct sw_setup *setup)
{
   if (wants_more(setup, 3))
      return;
   draw_triangle(setup);
   setup->count++;
   setup->vertices[1] = setup->vertices[2];
   setup->vertices[2] = &setup->storage[2 - (setup->count & 1)];
   setup->next = setup->vertices[2];
}

static void setup_line(struct sw_setup *setup)
{
   if (wants_more(setup, 2))
      return;
   sw_clip_line(setup->vertices[0], setup->vertices[1]);
   setup->count = 0;
   setup->next = setup->vertices[0];
}

static void setup_line_strip(struct sw_setup *setup)
{
   if (wants_more(setup, 2))
      return;
   setup->count++;
   sw_clip_line(setup->vertices[0], setup->vertices[1]);
   setup->next = setup->vertices[0];
   setup->vertices[0] = setup->vertices[1];
   setup->vertices[1] = &setup->storage[setup->count & 1];
}

void sw_setup_vertex_done(struct sw_setup *setup)
{
   switch (setup->primitive)
   {
      case PRIM_QUADS_2:
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Non-standard primitive drawing command GL_DRAW_QUADS_2");
         setup_quad(setup);
         break;
      case PRIM_QUADS:
         setup_quad(setup);
         break;
      case PRIM_TRIANGLES:
         setup_triangle(setup);
         break;
      case PRIM_TRIANGLE_STRIP:
         setup_triangle_strip(setup);
         break;
      case PRIM_TRIANGLE_FAN:
         setup_triangle_fan(setup);
         break;
      case PRIM_LINES:
         setup_line(setup);
         break;
      case PRIM_LINE_STRIP:
         setup_line_strip(setup);
         break;
      case PRIM_POINTS:
         sw_clip_point(setup->vertices[0]);
         break;
      default:
         break;
   }
}
