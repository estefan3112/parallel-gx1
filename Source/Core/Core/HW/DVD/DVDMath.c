/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DVD/DVDMath.h"

#include <math.h>

/* The size of the first Wii disc layer in bytes (2294912 sectors, 2048 bytes per sector) */
#define WII_DISC_LAYER_SIZE UINT64_C(0x118240000)

#define DVD_INNER_RADIUS     0.024      /* 24 mm */
#define WII_DVD_OUTER_RADIUS 0.058      /* 58 mm */
#define GC_DVD_OUTER_RADIUS  0.038      /* 38 mm */
#define DVD_TRACK_PITCH      0.00000074 /* 0.74 um */

/* Approximate read speeds at the inner and outer locations of Wii and GC discs, in bytes a second.
 * These speeds are approximations of speeds measured on real Wiis. */
#define GC_DISC_INNER_READ_SPEED  (1024 * 1024 * 2.1)
#define GC_DISC_OUTER_READ_SPEED  (1024 * 1024 * 3.325)
#define WII_DISC_INNER_READ_SPEED (1024 * 1024 * 3.48)
#define WII_DISC_OUTER_READ_SPEED (1024 * 1024 * 8.41)

/* The speed at which discs rotate. These have not been directly measured on hardware - rather, the
 * read speeds above have been matched to the closest standard DVD speed (3x for GC and 6x for Wii)
 * and the rotational speeds of those have been used. */
#define GC_ROTATIONS_PER_SECOND  28.5
#define WII_ROTATIONS_PER_SECOND 57.0

/* Experimentally measured seek constants. The time to seek appears to be linear, but short seeks
 * appear to be lower velocity. */
#define SHORT_SEEK_MAX_DISTANCE     0.001 /* 1 mm */
#define SHORT_SEEK_CONSTANT         0.035 /* seconds */
#define SHORT_SEEK_VELOCITY_INVERSE 50.0  /* inverse: s/m */
#define LONG_SEEK_CONSTANT          0.075 /* seconds */
#define LONG_SEEK_VELOCITY_INVERSE  4.5   /* inverse: s/m */

/* How far from the disc's center an offset is, in meters.
 *
 * We can approximate the relationship between a byte offset on disc and its radial distance from
 * the center by using an approximation for the length of a rolled material, which is the area of
 * the material divided by the pitch (ie: assume that you can squish and deform the area of the
 * disc into a rectangle as thick as the track pitch).
 *
 * In practice this yields good-enough numbers as a more exact formula involving the integral over
 * a polar equation (too complex to describe here) or the approximation of a DVD as a set of
 * concentric circles (which is a better approximation, but makes further derivations more
 * complicated than they need to be).
 *
 * From the area approximation, we end up with this formula:
 *
 * L = pi*(r.outer^2-r.inner^2)/pitch
 *
 * Where:
 *   L = the data track's physical length
 *   r.{inner,outer} = the inner/outer radii (24 mm and 58 mm)
 *   pitch = the track pitch (.74 um)
 *
 * We can then use this equation to compute the radius for a given sector in the disc by mapping it
 * along the length to a linear position and inverting the equation and solving for r.outer (using
 * the DVD's r.inner and pitch) given that linear position:
 *
 * r.outer = sqrt(L * pitch / pi + r.inner^2)
 *
 * Where:
 *   L = the offset's linear position, as offset/density
 *   r.outer = the radius for the offset
 *   r.inner and pitch are the same as before.
 *
 * The data density of the disc is just the number of bytes addressable on a DVD, divided by the
 * spiral length holding that data. offset/density yields the linear position for a given offset.
 *
 * When we put it all together and simplify, we can compute the radius for a given byte offset as a
 * drastically simplified:
 *
 * r = sqrt(offset/total_bytes*(r.outer^2-r.inner^2) + r.inner^2) */
static double physical_position(u64 offset)
{
   /* Just in case someone has an overly large disc image that can't exist in reality... */
   offset %= WII_DISC_LAYER_SIZE * 2;

   /* Assumption: the layout on the second disc layer is opposite of the first, ie layer 2 starts
    * where layer 1 ends and goes backwards. */
   if (offset > WII_DISC_LAYER_SIZE)
      offset = WII_DISC_LAYER_SIZE * 2 - offset;

   /* Note that because Wii and GC discs have identical data densities we can simply use the Wii
    * numbers in both cases */
   return sqrt((double)offset / (double)WII_DISC_LAYER_SIZE *
               (WII_DVD_OUTER_RADIUS * WII_DVD_OUTER_RADIUS - DVD_INNER_RADIUS * DVD_INNER_RADIUS) +
         DVD_INNER_RADIUS * DVD_INNER_RADIUS);
}

/* Based on hardware testing, this appears to be a function of the linear distance between the
 * radius of the first and second positions on the disc, though the head speed varies depending on
 * the length of the seek. */
double dvd_seek_time(u64 offset_from, u64 offset_to)
{
   const double position_from = physical_position(offset_from);
   const double position_to   = physical_position(offset_to);

   /* Seek time is roughly linear based on head distance travelled */
   const double distance = fabs(position_from - position_to);

   if (distance < SHORT_SEEK_MAX_DISTANCE)
      return distance * SHORT_SEEK_VELOCITY_INVERSE + SHORT_SEEK_CONSTANT;
   return distance * LONG_SEEK_VELOCITY_INVERSE + LONG_SEEK_CONSTANT;
}

/* The data track on the disc is modelled as an Archimedean spiral.
 *
 * We assume that the inserted disc is spinning constantly, which is not always true (especially
 * not when no disc is inserted), but doesn't lead to any problems in practice. It's as if every
 * newly inserted disc is inserted at such an angle that it ends up rotating identically to a disc
 * inserted at boot.
 *
 * To make the calculations simpler, the angles go up to 1, not tau. */
double dvd_rotational_latency(u64 offset, double time, bool wii_disc)
{
   const double rotations_per_second =
         wii_disc ? WII_ROTATIONS_PER_SECOND : GC_ROTATIONS_PER_SECOND;
   const double target_angle = fmod(physical_position(offset) / DVD_TRACK_PITCH, 1.0);
   const double start_angle  = fmod(time * rotations_per_second, 1.0);

   /* 1 is added so that fmod can't get a negative argument */
   return fmod(target_angle + 1.0 - start_angle, 1.0) / rotations_per_second;
}

/* The Wii/GC have a CAV drive and the data has a constant pit length regardless of location on
 * disc. This means we can linearly interpolate speed from the inner to outer radius. This matches
 * a hardware test. We're just picking a point halfway into the read as our benchmark for read
 * speed as speeds don't change materially in this small window. */
double dvd_raw_read_time(u64 offset, u64 length, bool wii_disc)
{
   const double position = physical_position(offset + length / 2);
   double speed;

   if (wii_disc)
      speed = (position - DVD_INNER_RADIUS) / (WII_DVD_OUTER_RADIUS - DVD_INNER_RADIUS) *
                  (WII_DISC_OUTER_READ_SPEED - WII_DISC_INNER_READ_SPEED) +
            WII_DISC_INNER_READ_SPEED;
   else
      speed = (position - DVD_INNER_RADIUS) / (GC_DVD_OUTER_RADIUS - DVD_INNER_RADIUS) *
                  (GC_DISC_OUTER_READ_SPEED - GC_DISC_INNER_READ_SPEED) +
            GC_DISC_INNER_READ_SPEED;

   return (double)length / speed;
}
