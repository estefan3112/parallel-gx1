/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/PostProcessing.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoConfigC.h"

/* The shaders' text, in pieces short enough for any compiler */

static const char *const s_uniform_block[] = {
   "UBO_BINDING(std140, 1) uniform PSBlock {\n"
   "  float4 resolution;\n"
   "  float4 target_resolution;\n"
   "  float4 window_resolution;\n"
   "  int2 stereo_views;\n"
   "  float4 src_rect;\n"
   "  int src_layer;\n"
   "  uint time;\n"
   "  int graphics_api;\n"
   "  int intermediary_buffer;\n"
   "  int correct_color_space;\n"
   "  int game_color_space;\n"
   "  int correct_gamma;\n"
   "  float game_gamma;\n"
   "  int sdr_display_gamma_sRGB;\n"
   "  float sdr_display_custom_gamma;\n"
   "  int linear_space_output;\n"
   "  int hdr_output;\n"
   "  float hdr_paper_white_nits;\n",
   "  float hdr_sdr_white_nits;\n"
   "};\n"
};

static const char *const s_pixel_header[] = {
   "SAMPLER_BINDING(0) uniform sampler2DArray samp0;\n"
   "SAMPLER_BINDING(1) uniform sampler2DArray samp1;\n"
   "FRAGMENT_OUTPUT_LOCATION(0) out float4 ocol0;\n"
   "\n"
   "float4 Sample() { return texture(samp0, v_tex0); }\n"
   "float2 GetWindowResolution() { return window_resolution.xy; }\n"
   "float2 GetInvWindowResolution() { return window_resolution.zw; }\n"
   "float2 GetResolution() { return resolution.xy; }\n"
   "float2 GetInvResolution() { return resolution.zw; }\n"
   "void SetOutput(float4 color) { ocol0 = color; }\n"
   "\n",
   "#define OptionEnabled(x) ((x) != 0)\n"
};

static const char *const s_copy_pixel_shader[] = { "void main() { SetOutput(Sample()); }\n" };

/* Resampling, gamut and gamma correction and HDR scaling for the final pass */
static const char *const s_correction_pixel_shader[] = {
   "/***** COLOR CORRECTION *****/\n"
   "\n"
   "// Color Space references:\n"
   "// https://www.unravel.com.au/understanding-color-spaces\n"
   "\n"
   "// SMPTE 170M - BT.601 (NTSC-M) -> BT.709\n"
   "mat3 from_NTSCM = transpose(mat3(\n"
   "\t0.939497225737661,\t\t0.0502268452914346,\t\t0.0102759289709032,\n"
   "\t0.0177558637510127,\t\t0.965824605885027,\t\t0.0164195303639603,\n"
   "\t-0.00162163209967010,\t-0.00437400622653655,\t1.00599563832621));\n"
   "\n"
   "// ARIB TR-B9 (9300K+27MPCD with chromatic adaptation) (NTSC-J) -> BT.709\n",
   "mat3 from_NTSCJ = transpose(mat3(\n"
   "\t0.768497526,\t\t-0.210804164,\t  0.000297427177,\n"
   "\t0.0397904068,\t\t1.04825413,\t\t\t0.00555809540,\n"
   "\t0.00147510506,\t0.0328789241,\t\t1.36515128));\n"
   "\n"
   "// EBU - BT.470BG/BT.601 (PAL) -> BT.709\n"
   "mat3 from_PAL = transpose(mat3(\n"
   "\t1.04408168421813,\t\t-0.0440816842181253,\t0.000000000000000,\n"
   "\t0.000000000000000,\t1.00000000000000,\t\t\t0.000000000000000,\n"
   "\t0.000000000000000,\t0.0118044782106489,\t\t0.988195521789351));\n"
   "\n"
   "float3 LinearTosRGBGamma(float3 color)\n"
   "{\n",
   "\tconst float a = 0.055;\n"
   "\n"
   "\tfor (int i = 0; i < 3; ++i)\n"
   "\t{\n"
   "\t\tfloat x = color[i];\n"
   "\t\tif (x <= 0.0031308)\n"
   "\t\t\tx = x * 12.92;\n"
   "\t\telse\n"
   "\t\t\tx = (1.0 + a) * pow(x, 1.0 / 2.4) - a;\n"
   "\t\tcolor[i] = x;\n"
   "\t}\n"
   "\n"
   "\treturn color;\n"
   "}\n"
   "\n"
   "float3 Rec709_Luminance = float3(0.2126, 0.7152, 0.0722);\n"
   "\n"
   "float Luminance(float3 color, bool native_color_space)\n"
   "{\n"
   "\tif (native_color_space && OptionEnabled(correct_color_space))\n"
   "\t{\n"
   "\t\tif (game_color_space == 0)\n"
   "\t\t\tcolor *= from_NTSCM;\n"
   "\t\telse if (game_color_space == 1)\n",
   "\t\t\tcolor *= from_NTSCJ;\n"
   "\t\telse if (game_color_space == 2)\n"
   "\t\t\tcolor *= from_PAL;\n"
   "\t}\n"
   "\treturn dot(color, Rec709_Luminance);\n"
   "}\n"
   "\n"
   "/***** COLOR SAMPLING *****/\n"
   "\n"
   "// Non filtered gamma corrected sample (nearest neighbor)\n"
   "float4 QuickSample(float3 uvw, float gamma)\n"
   "{\n"
   "\tfloat4 color = texture(samp1, uvw);\n"
   "\tcolor.rgb = pow(color.rgb, float3(gamma));\n"
   "\treturn color;\n"
   "}\n"
   "float4 QuickSample(float2 uv, float w, float gamma)\n"
   "{\n"
   "\treturn QuickSample(float3(uv, w), gamma);\n"
   "}\n",
   "float4 QuickSampleByPixel(float2 xy, float w, float gamma)\n"
   "{\n"
   "\tfloat3 uvw = float3(xy * GetInvResolution(), w);\n"
   "\treturn QuickSample(uvw, gamma);\n"
   "}\n"
   "\n"
   "/***** Bilinear Interpolation *****/\n"
   "\n"
   "float4 BilinearSample(float3 uvw, float gamma)\n"
   "{\n"
   "\t// This emulates the (bi)linear filtering done directly from GPUs HW.\n"
   "\t// Note that GPUs might natively filter red green and blue differently, but we don't do "
   "it.\n"
   "\t// They might also use different filtering between upscaling and downscaling.\n",
   "\tfloat2 source_size = GetResolution();\n"
   "\tfloat2 pixel = (uvw.xy * source_size) - 0.5; // Try to find the matching pixel top left "
   "corner\n"
   "\n"
   "\t// Find the integer and floating point parts\n"
   "\tfloat2 int_pixel = floor(pixel);\n"
   "\tfloat2 frac_pixel = fract(pixel);\n"
   "\n"
   "\t// Take 4 samples around the original uvw\n"
   "\tfloat4 c11 = QuickSampleByPixel(int_pixel + float2(0.5, 0.5), uvw.z, gamma);\n"
   "\tfloat4 c21 = QuickSampleByPixel(int_pixel + float2(1.5, 0.5), uvw.z, gamma);\n",
   "\tfloat4 c12 = QuickSampleByPixel(int_pixel + float2(0.5, 1.5), uvw.z, gamma);\n"
   "\tfloat4 c22 = QuickSampleByPixel(int_pixel + float2(1.5, 1.5), uvw.z, gamma);\n"
   "\n"
   "\t// Blend the 4 samples by their weight\n"
   "\tfloat4 avg_c = lerp(lerp(c11, c21, frac_pixel.x), lerp(c12, c22, frac_pixel.x), "
   "frac_pixel.y);\n"
   "\n"
   "\t// Calculate the average of the gamma space luminance, as that can be used to\n"
   "\t// properly determine the perceptual brightness the color should have.\n",
   "\tfloat l11 = pow(Luminance(c11.rgb, true), 1.0 / gamma);\n"
   "\tfloat l21 = pow(Luminance(c21.rgb, true), 1.0 / gamma);\n"
   "\tfloat l12 = pow(Luminance(c12.rgb, true), 1.0 / gamma);\n"
   "\tfloat l22 = pow(Luminance(c22.rgb, true), 1.0 / gamma);\n"
   "\tfloat target_avg_c_lum = lerp(lerp(l11, l21, frac_pixel.x), lerp(l12, l22, frac_pixel.x), "
   "frac_pixel.y);\n"
   "\n"
   "\tfloat avg_c_lum = Luminance(avg_c.rgb, true);\n"
   "\tif (avg_c_lum != 0.0)\n"
   "\t{\n"
   "\t\tavg_c.rgb *= pow(target_avg_c_lum, gamma) / avg_c_lum;\n"
   "\t}\n"
   "\n",
   "\treturn avg_c;\n"
   "}\n"
   "\n"
   "void main()\n"
   "{\n"
   "\t// This tries to fall back on GPU HW sampling if it can (it won't be gamma corrected).\n"
   "\tbool needs_rescaling = GetResolution() != GetWindowResolution();\n"
   "\n"
   "\tbool needs_resampling = needs_rescaling && (OptionEnabled(hdr_output) || "
   "OptionEnabled(correct_gamma));\n"
   "\n"
   "\tfloat4 color;\n"
   "\n"
   "\tif (needs_resampling)\n"
   "\t{\n"
   "\t\t// Doing linear sampling in \"gamma space\" on linear texture formats isn't correct.\n",
   "\t\t// If the source and target resolutions don't match, the GPU will return a color\n"
   "\t\t// that is the average of 4 gamma space colors, but gamma space colors can't be blended "
   "together,\n"
   "\t\t// gamma needs to be de-applied first. This makes a big difference if colors change\n"
   "\t\t// drastically between two pixels.\n"
   "\n"
   "\t\tcolor = BilinearSample(v_tex0, game_gamma);\n"
   "\t}\n"
   "\telse\n"
   "\t{\n"
   "\t\t// Default GPU HW sampling. Bilinear is identical to Nearest Neighbor if the input and "
   "output resolutions match.\n",
   "\t\tif (needs_rescaling)\n"
   "\t\t\tcolor = texture(samp0, v_tex0);\n"
   "\t\telse\n"
   "\t\t\tcolor = texture(samp1, v_tex0);\n"
   "\n"
   "\t\t// Convert to linear before doing any other of follow up operations.\n"
   "\t\tcolor.rgb = pow(color.rgb, float3(game_gamma));\n"
   "\t}\n"
   "\n"
   "\tif (OptionEnabled(correct_color_space))\n"
   "\t{\n"
   "\t\tif (game_color_space == 0)\n"
   "\t\t\tcolor.rgb = color.rgb * from_NTSCM;\n"
   "\t\telse if (game_color_space == 1)\n"
   "\t\t\tcolor.rgb = color.rgb * from_NTSCJ;\n"
   "\t\telse if (game_color_space == 2)\n",
   "\t\t\tcolor.rgb = color.rgb * from_PAL;\n"
   "\t}\n"
   "\n"
   "\tif (OptionEnabled(hdr_output))\n"
   "\t{\n"
   "\t\tfloat hdr_paper_white = hdr_paper_white_nits / hdr_sdr_white_nits;\n"
   "\t\tcolor.rgb *= hdr_paper_white;\n"
   "\t}\n"
   "\n"
   "\tif (OptionEnabled(linear_space_output))\n"
   "\t{\n"
   "\t\t// Nothing to do here\n"
   "\t}\n"
   "\t// Correct the SDR gamma for sRGB (PC/Monitor) or ~2.2 (Common TV gamma)\n"
   "\telse if (OptionEnabled(correct_gamma))\n"
   "\t{\n"
   "\t\tif (OptionEnabled(sdr_display_gamma_sRGB))\n"
   "\t\t\tcolor.rgb = LinearTosRGBGamma(color.rgb);\n"
   "\t\telse\n",
   "\t\t\tcolor.rgb = pow(color.rgb, float3(1.0 / sdr_display_custom_gamma));\n"
   "\t}\n"
   "\t// Restore the original gamma without changes\n"
   "\telse\n"
   "\t{\n"
   "\t\tcolor.rgb = pow(color.rgb, float3(1.0 / game_gamma));\n"
   "\t}\n"
   "\n"
   "\t// A corrected 8-bit picture goes back to 8 bits: without dither the new values round to\n"
   "\t// the same levels over whole gradients, and they band. A 4x4 ordered dither of one step\n"
   "\t// spreads the rounding. Uncorrected output is a lossless round trip and is left alone.\n",
   "\tif (!OptionEnabled(linear_space_output) &&\n"
   "\t    (OptionEnabled(correct_color_space) || OptionEnabled(correct_gamma)))\n"
   "\t{\n"
   "\t\tfloat2 pixel = floor((v_tex0.xy - src_rect.xy) / src_rect.zw * target_resolution.xy);\n"
   "\t\tuint2 p = uint2(pixel) & 3u;\n"
   "\t\tuint b = ((p.x ^ p.y) & 1u) * 8u + (p.y & 1u) * 4u + (((p.x ^ p.y) >> 1) & 1u) * 2u +\n"
   "\t\t         ((p.y >> 1) & 1u);\n"
   "\t\tcolor.rgb += (float(b) + 0.5) / 16.0 / 255.0 - 0.5 / 255.0;\n"
   "\t}\n"
   "\n"
   "\tSetOutput(color);\n"
   "}\n"
};

static const char *const s_vertex_main[] = {
   "void main() {\n"
   "  v_tex0 = float3(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2), 0.0f);\n"
   "  gl_Position = float4(v_tex0.xy * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);\n"
   "  v_tex0 = float3(src_rect.xy + (src_rect.zw * v_tex0.xy), float(src_layer));\n"
};

/* The shaders' uniform block, whose bools are s32 */
struct post_uniforms
{
   float source_resolution[4];
   float target_resolution[4];
   float window_resolution[4];
   float stereo_views[4];
   float src_rect[4];
   s32 src_layer;
   u32 time;
   s32 graphics_api;
   s32 intermediary_buffer;
   s32 correct_color_space;
   s32 game_color_space;
   s32 correct_gamma;
   float game_gamma;
   s32 sdr_display_gamma_sRGB;
   float sdr_display_custom_gamma;
   s32 linear_space_output;
   s32 hdr_output;
   float hdr_paper_white_nits;
   float hdr_sdr_white_nits;
};
typedef char post_uniforms_size[sizeof(struct post_uniforms) == 136 ? 1 : -1];

static struct
{
   u32 framebuffer_format;
   struct gfx_shader *vertex_shader;
   struct gfx_shader *copy_shader;
   struct gfx_shader *correction_shader;
   bool correction_shader_tried;
   struct gfx_pipeline *copy_pipeline;
   struct gfx_pipeline *correction_pipeline;
   struct gfx_pipeline *screen_pipeline; /* leaves the alpha */
} s_post;

static void put_pieces(struct shader_text *text, const char *const *pieces, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      shader_text_puts(text, pieces[i]);
}

/* What both stages start with: the uniforms, and the coordinate that goes from one to the other */
static void begin_shader(struct shader_text *text, const char *direction)
{
   shader_text_init(text, SHADER_TEXT_FIRST_CAP);
   put_pieces(text, s_uniform_block, ARRAY_SIZE(s_uniform_block));
   shader_text_puts(text, "VARYING_LOCATION(0) ");
   shader_text_puts(text, direction);
   shader_text_puts(text, g_backend_info.bSupportsGeometryShaders ?
         " VertexData {\n  float3 v_tex0;\n};\n" : " float3 v_tex0;\n");
}

static struct gfx_shader *create_pixel_shader(
      const char *const *pieces, size_t count, const char *name)
{
   struct gfx_shader *shader;
   struct shader_text text;
   begin_shader(&text, "in");
   put_pieces(&text, s_pixel_header, ARRAY_SIZE(s_pixel_header));
   put_pieces(&text, pieces, count);
   shader = gfx_create_shader_from_source(GFX_STAGE_PIXEL, &text, name);
   shader_text_free(&text);
   return shader;
}

static struct gfx_shader *create_vertex_shader(void)
{
   struct gfx_shader *shader;
   struct shader_text text;
   begin_shader(&text, "out");
   put_pieces(&text, s_vertex_main, ARRAY_SIZE(s_vertex_main));
   /* Vulkan's Y axis points down */
   if (g_backend_info.api_type == API_TYPE_VULKAN)
      shader_text_puts(&text, "  gl_Position.y = -gl_Position.y;\n");
   shader_text_puts(&text, "}\n");
   shader = gfx_create_shader_from_source(GFX_STAGE_VERTEX, &text, "Present vertex shader");
   shader_text_free(&text);
   return shader;
}

static bool needs_correction(void)
{
   return g_ActiveConfig.color_correction.bCorrectColorSpace
         || g_ActiveConfig.color_correction.bCorrectGamma
         || s_post.framebuffer_format == GFX_TEXFMT_RGBA16F;
}

static void create_correction_shader(void)
{
   s_post.correction_shader_tried = true;
   /* where it fails, the output is copied uncorrected */
   s_post.correction_shader = create_pixel_shader(s_correction_pixel_shader,
         ARRAY_SIZE(s_correction_pixel_shader), "Present correction pixel shader");
}

static void delete_pipelines(void)
{
   gfx_pipeline_delete(s_post.copy_pipeline);
   gfx_pipeline_delete(s_post.correction_pipeline);
   gfx_pipeline_delete(s_post.screen_pipeline);
   s_post.copy_pipeline = NULL;
   s_post.correction_pipeline = NULL;
   s_post.screen_pipeline = NULL;
}

static bool create_pipelines(void)
{
   struct gfx_pipeline_config config;
   BlendingState blending = blending_state_no_blend();

   /* Some backends refuse pipelines with no targets, and nothing is drawn then anyway */
   if (s_post.framebuffer_format == GFX_TEXFMT_UNDEFINED)
      return true;

   memset(&config, 0, sizeof(config));
   config.vertex_shader = s_post.vertex_shader;
   config.rasterization = rasterization_state_no_cull(PRIMITIVE_TYPE_TRIANGLES).hex;
   config.depth = depth_state_no_test().hex;
   config.blending = blending.hex;
   config.framebuffer = framebuffer_state_color(s_post.framebuffer_format).hex;
   config.usage = GFX_PIPELINE_UTILITY;

   if (s_post.correction_shader)
   {
      config.pixel_shader = s_post.correction_shader;
      s_post.correction_pipeline = gfx_create_pipeline(&config, NULL, 0);
   }

   config.pixel_shader = s_post.copy_shader;
   s_post.copy_pipeline = gfx_create_pipeline(&config, NULL, 0);

   blending.alpha_update = false;
   config.blending = blending.hex;
   s_post.screen_pipeline = gfx_create_pipeline(&config, NULL, 0);
   return s_post.copy_pipeline != NULL;
}

void post_processing_recompile(void)
{
   delete_pipelines();
   create_pipelines();
}

bool post_processing_init(u32 format)
{
   post_processing_free();
   s_post.framebuffer_format = format;
   s_post.vertex_shader = create_vertex_shader();
   s_post.copy_shader = create_pixel_shader(
         s_copy_pixel_shader, ARRAY_SIZE(s_copy_pixel_shader), "Present copy pixel shader");
   /* Most sessions never use it */
   if (needs_correction())
      create_correction_shader();

   if (!s_post.vertex_shader || !s_post.copy_shader)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to compile the presentation shaders");
      return false;
   }
   return create_pipelines();
}

void post_processing_free(void)
{
   delete_pipelines();
   gfx_shader_delete(s_post.correction_shader);
   gfx_shader_delete(s_post.copy_shader);
   gfx_shader_delete(s_post.vertex_shader);
   memset(&s_post, 0, sizeof(s_post));
}

static void set_float4(float *out, float x, float y, float z, float w)
{
   out[0] = x;
   out[1] = y;
   out[2] = z;
   out[3] = w;
}

static void set_resolution(float *out, float width, float height)
{
   set_float4(out, width, height, 1.0f / width, 1.0f / height);
}

static void upload_uniforms(const struct gfx_rect *src, const struct gfx_texture *src_tex,
      int src_layer, const struct gfx_rect *dst, const struct gfx_rect *window)
{
   const float rcp_src_width = 1.0f / src_tex->config.width;
   const float rcp_src_height = 1.0f / src_tex->config.height;
   const bool hdr = s_post.framebuffer_format == GFX_TEXFMT_RGBA16F;
   struct post_uniforms u;

   memset(&u, 0, sizeof(u));
   set_float4(u.source_resolution, (float)src_tex->config.width, (float)src_tex->config.height,
         rcp_src_width, rcp_src_height);
   set_resolution(u.target_resolution, (float)gfx_rect_width(dst), (float)gfx_rect_height(dst));
   set_resolution(
         u.window_resolution, (float)gfx_rect_width(window), (float)gfx_rect_height(window));
   set_float4(u.src_rect, (float)src->left * rcp_src_width, (float)src->top * rcp_src_height,
         (float)gfx_rect_width(src) * rcp_src_width, (float)gfx_rect_height(src) * rcp_src_height);
   u.src_layer = src_layer;
   u.graphics_api = (s32)g_backend_info.api_type;
   u.correct_color_space = g_ActiveConfig.color_correction.bCorrectColorSpace;
   u.game_color_space = (s32)g_ActiveConfig.color_correction.game_color_space;
   u.correct_gamma = g_ActiveConfig.color_correction.bCorrectGamma;
   u.game_gamma = g_ActiveConfig.color_correction.fGameGamma;
   u.sdr_display_gamma_sRGB = g_ActiveConfig.color_correction.bSDRDisplayGammaSRGB;
   u.sdr_display_custom_gamma = g_ActiveConfig.color_correction.fSDRDisplayCustomGamma;
   /* scRGB (RGBA16F) takes linear values, which may leave the 0-1 range */
   u.linear_space_output = hdr;
   u.hdr_output = hdr;
   u.hdr_paper_white_nits = g_ActiveConfig.color_correction.fHDRPaperWhiteNits;
   /* 1.0 is about 80 nits in HDR */
   u.hdr_sdr_white_nits = 80.f;
   vertex_manager_upload_utility_uniforms(&u, sizeof(u));
}

/* The pipelines are for the format that is drawn into */
static void follow_framebuffer_format(void)
{
   if (g_gfx->framebuffer->color_format == s_post.framebuffer_format)
      return;
   s_post.framebuffer_format = g_gfx->framebuffer->color_format;
   post_processing_recompile();
}

static void draw_to(const struct gfx_rect *dst, const struct gfx_pipeline *pipeline)
{
   gfx_set_viewport_and_scissor(gfx_framebuffer_rect_native(dst, g_gfx->framebuffer->height));
   gfx_set_pipeline(pipeline);
   gfx_draw(0, 3);
}

void post_processing_blit(const struct gfx_rect *dst, const struct gfx_rect *src,
      const struct gfx_texture *src_tex, int src_layer, const struct gfx_rect *window)
{
   struct gfx_rect target;
   const struct gfx_pipeline *pipeline;

   follow_framebuffer_format();

   /* The bilinear sampler does the scaling; color correction or HDR takes the correction shader,
    * built the first time either is turned on */
   if (needs_correction())
   {
      if (!s_post.correction_shader_tried)
      {
         create_correction_shader();
         post_processing_recompile();
      }
      pipeline = s_post.correction_pipeline ? s_post.correction_pipeline : s_post.copy_pipeline;
   }
   else
      pipeline = s_post.copy_pipeline;
   if (!pipeline)
      return;

   gfx_set_sampler_state(0, sampler_state_linear());
   gfx_set_sampler_state(1, sampler_state_point());
   gfx_set_texture(0, src_tex);
   gfx_set_texture(1, src_tex);

   target = gfx_framebuffer_rect(g_gfx->framebuffer);
   upload_uniforms(src, src_tex, src_layer, &target, window);
   draw_to(dst, pipeline);
}

void post_processing_blit_screen(const struct gfx_rect *dst, const struct gfx_rect *src,
      const struct gfx_texture *src_tex)
{
   follow_framebuffer_format();
   if (!s_post.screen_pipeline)
      return;

   gfx_set_sampler_state(0, sampler_state_point());
   gfx_set_texture(0, src_tex);
   upload_uniforms(src, src_tex, 0, dst, dst);
   draw_to(dst, s_post.screen_pipeline);
}
