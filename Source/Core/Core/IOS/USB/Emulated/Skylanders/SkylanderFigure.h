/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_SKYLANDER_FIGURE_H
#define CORE_IOS_USB_SKYLANDER_FIGURE_H

#include <stdint.h>

#include <retro_common_api.h>
#include <streams/file_stream.h>

#include "Core/IOS/USB/Emulated/Skylanders/SkylanderList.h"

RETRO_BEGIN_DECLS

#define SKY_BLOCK_COUNT 0x40
#define SKY_BLOCK_SIZE 0x10
#define SKY_FIGURE_SIZE (SKY_BLOCK_COUNT * SKY_BLOCK_SIZE)

typedef struct sky_date_time
{
   uint8_t minute;
   uint8_t hour;
   uint8_t day;
   uint8_t month;
   uint16_t year;
} sky_date_time_t;

typedef struct sky_skylander_data
{
   uint8_t toy_code[11];
   uint16_t money;
   uint16_t hero_level;
   uint32_t playtime;
   uint16_t nickname[0x10]; /* NUL-terminated UTF-16 */
   sky_date_time_t last_reset;
   sky_date_time_t last_placed;
} sky_skylander_data_t;

typedef struct sky_trophy_data
{
   uint8_t unlocked_villains;
} sky_trophy_data_t;

/* What a figure keeps, as far as its normalized type has it */
typedef struct sky_figure_data
{
   enum sky_type normalized_type;
   uint16_t figure_id;
   uint16_t variant_id;
   union
   {
      sky_skylander_data_t skylander;
      sky_trophy_data_t trophy;
   } u;
} sky_figure_data_t;

/* A figure's SKY_FIGURE_SIZE octets, and the file they are saved to */
typedef struct sky_figure
{
   RFILE *file;
   uint8_t data[SKY_FIGURE_SIZE];
} sky_figure_t;

/* A blank figure, saved to a file made at path; NULL out of memory. Its file is NULL where path
 * could not be made. */
sky_figure_t *sky_figure_new(const char *path);
/* The figure in file, which it takes; NULL out of memory, file closed */
sky_figure_t *sky_figure_open(RFILE *file);
/* Its file closed; NULL is let be */
void sky_figure_free(sky_figure_t *figure);

/* Its data, written to its file */
void sky_figure_save(sky_figure_t *figure);
/* Its file closed, its data kept */
void sky_figure_close(sky_figure_t *figure);

/* dest, src: SKY_BLOCK_SIZE octets */
void sky_figure_get_block(const sky_figure_t *figure, uint8_t index, uint8_t *dest);
void sky_figure_set_block(sky_figure_t *figure, uint8_t index, const uint8_t *src);

/* dest: SKY_FIGURE_SIZE octets, the figure's data decrypted */
void sky_figure_decrypt(const sky_figure_t *figure, uint8_t *dest);

void sky_figure_get_data(const sky_figure_t *figure, sky_figure_data_t *out);
/* The data's fields its normalized type keeps written into the figure, which is saved */
void sky_figure_set_data(sky_figure_t *figure, const sky_figure_data_t *data);

RETRO_END_DECLS

#endif
