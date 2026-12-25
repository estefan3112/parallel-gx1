/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/CustomTexture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/Image.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoConfigC.h"

/* A DDS file: its magic number, its header, which for a fourcc of "DX10" another follows, and the
 * levels, each packed but the first, whose rows may be padded. All words are little endian. */
#define DDS_MAGIC 0x20534444 /* "DDS " */

/* The header, in words */
enum
{
   DDS_SIZE = 0,
   DDS_FLAGS = 1,
   DDS_HEIGHT = 2,
   DDS_WIDTH = 3,
   DDS_PITCH = 4,
   DDS_MIP_COUNT = 6,
   DDS_PIXEL_FORMAT = 18, /* DDSPF_WORDS of them */
   DDS_CAPS2 = 27,
   DDS_WORDS = 31
};
/* Its pixel format, in words */
enum
{
   DDSPF_FLAGS = 1,
   DDSPF_FOURCC = 2,
   DDSPF_BIT_COUNT = 3,
   DDSPF_WORDS = 8
};
/* The header behind it for a DXGI format, in words */
enum
{
   DDS10_FORMAT = 0,
   DDS10_ARRAY_SIZE = 3,
   DDS10_WORDS = 5
};

#define DDS_FLAGS_TEXTURE 0x00001007 /* the caps, height, width and pixel format are there */
#define DDS_FLAGS_PITCH 0x00000008
#define DDS_FLAGS_MIPMAP 0x00020000
#define DDS_FLAGS_LINEAR_SIZE 0x00080000
#define DDS_FLAGS_VOLUME 0x00800000
#define DDS_CAPS2_CUBEMAP 0x00000200
#define DDS_CAPS2_ALL_FACES 0x0000fe00 /* that, and each of the six */
#define DDSPF_FLAGS_FOURCC 0x00000004

#define FOURCC(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)

/* What the texels of an uncompressed one take to become RGBA8 */
enum dds_conversion
{
   CONVERT_NONE,
   CONVERT_X8B8G8R8,
   CONVERT_A8R8G8B8,
   CONVERT_X8R8G8B8,
   CONVERT_R8G8B8
};

/* size, flags, fourcc, bits, and the masks of red, green, blue and alpha */
static const u32 s_uncompressed_formats[][DDSPF_WORDS] = {
      {32, 0x41, 0, 32, 0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000},
      {32, 0x40, 0, 32, 0x000000ff, 0x0000ff00, 0x00ff0000, 0x00000000},
      {32, 0x41, 0, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000},
      {32, 0x40, 0, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0x00000000},
      {32, 0x40, 0, 24, 0x00ff0000, 0x0000ff00, 0x000000ff, 0x00000000}};

struct dds_info
{
   u32 width;
   u32 height;
   u32 mip_count;
   u32 format;
   u32 block_size;
   u32 bytes_per_block;
   enum dds_conversion conversion;
   u32 first_row_length;
   size_t first_size;
   /* no array or cube map */
   bool is_single;
};

/* Blocks across an extent, one at least */
static u32 block_count(u32 extent, u32 block_size)
{
   return MAX(extent / block_size + (extent % block_size != 0), 1u);
}

static bool convert_to_rgba8(struct custom_texture_level *level, enum dds_conversion conversion)
{
   const size_t texels = (size_t)level->row_length * level->height;
   u8 *data;
   size_t i;

   switch (conversion)
   {
      case CONVERT_X8B8G8R8:
         data = level->data.data;
         for (i = 0; i < texels; i++)
            data[i * 4 + 3] = 0xff;
         break;
      case CONVERT_A8R8G8B8:
      case CONVERT_X8R8G8B8:
      {
         const u32 alpha = conversion == CONVERT_X8R8G8B8 ? 0xff000000 : 0;
         data = level->data.data;
         for (i = 0; i < texels; i++)
         {
            u32 texel;
            memcpy(&texel, data + i * 4, sizeof(texel));
            texel = (texel & 0xff00ff00) | ((texel >> 16) & 0xff) | ((texel << 16) & 0xff0000)
                  | alpha;
            memcpy(data + i * 4, &texel, sizeof(texel));
         }
         break;
      }
      case CONVERT_R8G8B8:
         /* Widened where it is, from the last texel back: each texel's four bytes start at or
          * after its three, so nothing is overwritten before it is read */
         if (!common_buffer_resize(&level->data, texels * 4))
            return false;
         data = level->data.data;
         for (i = texels; i-- > 0;)
         {
            const u8 b = data[i * 3], g = data[i * 3 + 1], r = data[i * 3 + 2];
            data[i * 4] = r;
            data[i * 4 + 1] = g;
            data[i * 4 + 2] = b;
            data[i * 4 + 3] = 0xff;
         }
         break;
      default:
         break;
   }
   return true;
}

static bool dds_set_compressed(struct dds_info *info, u32 fourcc, u32 dxgi_format)
{
   info->block_size = 4;
   if (fourcc == FOURCC('D', 'X', 'T', '1') || dxgi_format == 71)
      info->format = GFX_TEXFMT_DXT1;
   else if (fourcc == FOURCC('D', 'X', 'T', '3') || dxgi_format == 74)
      info->format = GFX_TEXFMT_DXT3;
   else if (fourcc == FOURCC('D', 'X', 'T', '5') || dxgi_format == 77)
      info->format = GFX_TEXFMT_DXT5;
   else if (dxgi_format == 98)
      info->format = GFX_TEXFMT_BPTC;
   else
      return false;
   info->bytes_per_block = info->format == GFX_TEXFMT_DXT1 ? 8 : 16;
   return info->format == GFX_TEXFMT_BPTC ? g_backend_info.bSupportsBPTCTextures :
                                            g_backend_info.bSupportsST3CTextures;
}

static bool dds_set_uncompressed(struct dds_info *info, const u32 *pixel_format)
{
   u32 i;
   for (i = 0; i < ARRAY_SIZE(s_uncompressed_formats); i++)
   {
      if (memcmp(pixel_format, s_uncompressed_formats[i], sizeof(s_uncompressed_formats[i])))
         continue;
      info->conversion = (enum dds_conversion)i;
      info->format = GFX_TEXFMT_RGBA8;
      info->block_size = 1;
      info->bytes_per_block = pixel_format[DDSPF_BIT_COUNT] / 8;
      return true;
   }
   return false;
}

/* The header at the start of the file, which is left at the first level */
static bool dds_read_header(RFILE *file, struct dds_info *info)
{
   u32 magic;
   u32 header[DDS_WORDS];
   u32 header10[DDS10_WORDS];
   const u32 *pixel_format = header + DDS_PIXEL_FORMAT;
   u32 array_size = 1;
   bool is_cube;
   u32 blocks_wide;
   u32 blocks_high;

   if (!rfile_read(file, &magic, sizeof(magic)) || magic != DDS_MAGIC
         || !rfile_read(file, header, sizeof(header)) || header[DDS_SIZE] < sizeof(header)
         || (header[DDS_FLAGS] & DDS_FLAGS_TEXTURE) != DDS_FLAGS_TEXTURE
         || (header[DDS_FLAGS] & DDS_FLAGS_VOLUME))
      return false;

   info->width = header[DDS_WIDTH];
   info->height = header[DDS_HEIGHT];
   if (!info->width || !info->height)
      return false;

   info->mip_count = 1;
   if (header[DDS_FLAGS] & DDS_FLAGS_MIPMAP)
   {
      info->mip_count = header[DDS_MIP_COUNT];
      if (!info->mip_count)
      {
         /* down to 1x1 */
         u32 extent = MAX(info->width, info->height);
         for (info->mip_count = 1; extent > 1; extent /= 2)
            info->mip_count++;
      }
   }

   is_cube = (header[DDS_CAPS2] & DDS_CAPS2_CUBEMAP) != 0;
   info->conversion = CONVERT_NONE;
   header10[DDS10_FORMAT] = 0;
   if (!(pixel_format[DDSPF_FLAGS] & DDSPF_FLAGS_FOURCC))
   {
      if (!dds_set_uncompressed(info, pixel_format))
         return false;
   }
   else
   {
      if (pixel_format[DDSPF_FOURCC] == FOURCC('D', 'X', '1', '0'))
      {
         if (!rfile_read(file, header10, sizeof(header10)))
            return false;
         array_size = header10[DDS10_ARRAY_SIZE];
         is_cube = false;
      }
      if (!dds_set_compressed(info, pixel_format[DDSPF_FOURCC], header10[DDS10_FORMAT]))
         return false;
   }
   if (is_cube && (header[DDS_CAPS2] & DDS_CAPS2_ALL_FACES) != DDS_CAPS2_ALL_FACES)
      return false;
   info->is_single = array_size == 1 && !is_cube;

   /* Levels smaller than a block take a whole one */
   blocks_wide = block_count(info->width, info->block_size);
   blocks_high = block_count(info->height, info->block_size);
   if ((header[DDS_FLAGS] & DDS_FLAGS_PITCH) && (header[DDS_FLAGS] & DDS_FLAGS_LINEAR_SIZE))
   {
      const u32 pitch_blocks = header[DDS_PITCH] / info->bytes_per_block;
      /* Rows shorter than the texture is wide would be read past their end */
      if (pitch_blocks < blocks_wide)
         return false;
      blocks_wide = pitch_blocks;
   }
   info->first_row_length = blocks_wide * info->block_size;
   info->first_size = (size_t)blocks_wide * info->bytes_per_block * blocks_high;
   return true;
}

/* The level's texels, from where the file is */
static bool dds_read_level(RFILE *file, const struct dds_info *info,
      struct custom_texture_level *level, u32 width, u32 height, u32 row_length, size_t size)
{
   level->width = width;
   level->height = height;
   level->format = info->format;
   level->row_length = row_length;
   /* nothing is allocated for what the file cannot hold */
   if (size <= rfile_size(file) && common_buffer_reset(&level->data, size)
         && rfile_read(file, level->data.data, size) && convert_to_rgba8(level, info->conversion))
      return true;
   common_buffer_free(&level->data);
   return false;
}

/* The first level of the DDS file at path into level, number, and those behind it in the file into
 * the next of most; how many there were */
static u32 load_dds(const char *path, struct custom_texture_level *level, u32 number, u32 most)
{
   struct dds_info info;
   u32 count = 0;
   RFILE *file = rfile_open(path, "rb");

   if (!file)
      return 0;
   if (dds_read_header(file, &info))
   {
      if (number == 0 && !info.is_single)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "DDS texture %s is an array or a cube map, as no texture of a game's is.", path);
      /* D3D11 takes no compressed texture whose first level is not whole blocks */
      else if (number == 0 && (info.width % info.block_size || info.height % info.block_size))
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Invalid dimensions for DDS texture %s. For compressed textures of this format, "
               "the width/height of the first mip level must be a multiple of %u.",
               path, info.block_size);
      else if (dds_read_level(file, &info, level, info.width, info.height, info.first_row_length,
                     info.first_size))
         count = 1;

      /* where there are fewer than it says, there may be a file for each */
      while (count && count < most && count < info.mip_count)
      {
         const u32 width = MAX(level[count - 1].width / 2, 1u);
         const u32 height = MAX(level[count - 1].height / 2, 1u);
         const u32 blocks_wide = block_count(width, info.block_size);
         const u32 blocks_high = block_count(height, info.block_size);
         if (!dds_read_level(file, &info, &level[count], width, height,
                   blocks_wide * info.block_size,
                   (size_t)blocks_wide * info.bytes_per_block * blocks_high))
            break;
         count++;
      }
   }
   rfile_close(file);
   return count;
}

/* rpng decodes straight into the buffer user points at */
static uint8_t *alloc_buffer(void *user, size_t size)
{
   common_buffer_t *buffer = (common_buffer_t *)user;
   return common_buffer_reset(buffer, size) ? buffer->data : NULL;
}

static bool load_png(const char *path, struct custom_texture_level *level)
{
   rfile_loan_t file;
   uint32_t width = 0;
   uint32_t height = 0;
   bool loaded = rfile_loan_begin(&file, path)
         && common_load_png(
               file.data, (size_t)file.size, alloc_buffer, &level->data, &width, &height)
         && level->data.size;

   rfile_loan_end(&file);
   if (!loaded)
   {
      common_buffer_free(&level->data);
      return false;
   }
   level->width = width;
   level->height = height;
   level->format = GFX_TEXFMT_RGBA8;
   level->row_length = width;
   return true;
}

static bool load_levels(struct custom_texture *texture, const char *path)
{
   const size_t length = strlen(path);
   size_t name_end = length;
   bool is_dds;
   char *mip_path;

   common_path_split(path, length, NULL, &name_end);
   is_dds = common_string_case_equals(path + name_end, length - name_end, ".dds", 4);
   if (is_dds)
      texture->level_count = load_dds(path, texture->levels, 0, CUSTOM_TEXTURE_MAX_LEVELS);
   else if (common_string_case_equals(path + name_end, length - name_end, ".png", 4))
      texture->level_count = load_png(path, texture->levels);
   if (!texture->level_count)
      return false;

   /* <directory><name>_mip<N><extension>, up to the first one missing */
   mip_path = (char *)malloc(length + 24);
   if (!mip_path)
      return false;
   while (texture->level_count < CUSTOM_TEXTURE_MAX_LEVELS)
   {
      const u32 number = texture->level_count;
      struct custom_texture_level *level = &texture->levels[number];
      snprintf(mip_path, length + 24, "%.*s_mip%u%s", (int)name_end, path, number, path + name_end);
      if (!common_file_exists(mip_path))
         break;
      if (is_dds ? !load_dds(mip_path, level, number, 1) : !load_png(mip_path, level))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Custom mipmap '%s' failed to load", mip_path);
         free(mip_path);
         return false;
      }
      texture->level_count++;
   }
   free(mip_path);
   return true;
}

/* Drops the levels from the first one on that is not half the one before; false where they are
 * not all of one format */
static bool check_levels(struct custom_texture *texture, const char *path)
{
   u32 width = texture->levels[0].width;
   u32 height = texture->levels[0].height;
   u32 count;
   u32 i;

   for (count = 1; count < texture->level_count; count++)
   {
      const struct custom_texture_level *level = &texture->levels[count];
      if (width == 1 && height == 1)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Custom texture %s has too many 1x1 mipmaps. Skipping extra levels.", path);
         break;
      }
      width = MAX(width / 2, 1u);
      height = MAX(height / 2, 1u);
      if (level->width != width || level->height != height)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Invalid size %ux%u for custom texture %s. Mipmap level %u must be %ux%u.",
               level->width, level->height, path, count, width, height);
         break;
      }
   }
   while (texture->level_count > count)
      common_buffer_free(&texture->levels[--texture->level_count].data);

   for (i = 1; i < count; i++)
   {
      if (texture->levels[i].format != texture->levels[0].format)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Custom texture %s has inconsistent formats across mip levels.", path);
         return false;
      }
   }
   return true;
}

struct custom_texture *custom_texture_load(const char *path)
{
   struct custom_texture *texture = (struct custom_texture *)calloc(1, sizeof(*texture));
   u32 i;

   if (!texture)
      return NULL;
   if (!load_levels(texture, path) || !check_levels(texture, path))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Custom texture '%s' could not be loaded", path);
      custom_texture_free(texture);
      return NULL;
   }
   for (i = 0; i < texture->level_count; i++)
      texture->bytes += texture->levels[i].data.size;
   return texture;
}

void custom_texture_free(struct custom_texture *texture)
{
   u32 i;
   if (!texture)
      return;
   for (i = 0; i < texture->level_count; i++)
      common_buffer_free(&texture->levels[i].data);
   free(texture);
}

void custom_texture_check_size(
      const struct custom_texture *texture, const char *path, u32 native_width, u32 native_height)
{
   const u32 width = texture->levels[0].width;
   const u32 height = texture->levels[0].height;

   /* Neither keeps it from being used: packs have always got away with it */
   if (width * native_height != height * native_width)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Invalid texture data size %ux%u for '%s'. The aspect differs from the native size "
            "%ux%u.",
            width, height, path, native_width, native_height);
   if (native_width && native_height && (width % native_width || height % native_height))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Invalid texture data size %ux%u for '%s'. Please use an integer upscaling factor "
            "based on the native size %ux%u.",
            width, height, path, native_width, native_height);
}
