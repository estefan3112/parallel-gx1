/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The DXGI formats of the texture formats (D3DFormat.h). */

#include "VideoBackends/D3DCommon/D3DFormat.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/GfxBackend.h"

static void d3d_format_unhandled(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Unhandled %s format", what);
}

DXGI_FORMAT d3d_texture_format(uint32_t format, bool typeless)
{
   switch (format)
   {
      case GFX_TEXFMT_DXT1:
         return DXGI_FORMAT_BC1_UNORM;
      case GFX_TEXFMT_DXT3:
         return DXGI_FORMAT_BC2_UNORM;
      case GFX_TEXFMT_DXT5:
         return DXGI_FORMAT_BC3_UNORM;
      case GFX_TEXFMT_BPTC:
         return DXGI_FORMAT_BC7_UNORM;
      case GFX_TEXFMT_RGBA8:
         return typeless ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM;
      case GFX_TEXFMT_BGRA8:
         return typeless ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_B8G8R8A8_UNORM;
      case GFX_TEXFMT_RGB10_A2:
         return typeless ? DXGI_FORMAT_R10G10B10A2_TYPELESS : DXGI_FORMAT_R10G10B10A2_UNORM;
      case GFX_TEXFMT_RGBA16F:
         return typeless ? DXGI_FORMAT_R16G16B16A16_TYPELESS : DXGI_FORMAT_R16G16B16A16_FLOAT;
      case GFX_TEXFMT_RG16F:
         return typeless ? DXGI_FORMAT_R16G16_TYPELESS : DXGI_FORMAT_R16G16_FLOAT;
      case GFX_TEXFMT_R16:
         return typeless ? DXGI_FORMAT_R16_TYPELESS : DXGI_FORMAT_R16_UNORM;
      case GFX_TEXFMT_R32F:
         return typeless ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R32_FLOAT;
      case GFX_TEXFMT_D16:
         return DXGI_FORMAT_R16_TYPELESS;
      case GFX_TEXFMT_D24_S8:
         return DXGI_FORMAT_R24G8_TYPELESS;
      case GFX_TEXFMT_D32F:
         return DXGI_FORMAT_R32_TYPELESS;
      case GFX_TEXFMT_D32F_S8:
         return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
      default:
         break;
   }
   d3d_format_unhandled("texture");
   return DXGI_FORMAT_R8G8B8A8_UNORM;
}

DXGI_FORMAT d3d_srv_format(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_DXT1:
         return DXGI_FORMAT_BC1_UNORM;
      case GFX_TEXFMT_DXT3:
         return DXGI_FORMAT_BC2_UNORM;
      case GFX_TEXFMT_DXT5:
         return DXGI_FORMAT_BC3_UNORM;
      case GFX_TEXFMT_BPTC:
         return DXGI_FORMAT_BC7_UNORM;
      case GFX_TEXFMT_RGBA8:
         return DXGI_FORMAT_R8G8B8A8_UNORM;
      case GFX_TEXFMT_BGRA8:
         return DXGI_FORMAT_B8G8R8A8_UNORM;
      case GFX_TEXFMT_RGB10_A2:
         return DXGI_FORMAT_R10G10B10A2_UNORM;
      case GFX_TEXFMT_RGBA16F:
         return DXGI_FORMAT_R16G16B16A16_FLOAT;
      case GFX_TEXFMT_RG16F:
         return DXGI_FORMAT_R16G16_FLOAT;
      case GFX_TEXFMT_R16:
      case GFX_TEXFMT_D16:
         return DXGI_FORMAT_R16_UNORM;
      case GFX_TEXFMT_R32F:
      case GFX_TEXFMT_D32F:
         return DXGI_FORMAT_R32_FLOAT;
      case GFX_TEXFMT_D24_S8:
         return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
      case GFX_TEXFMT_D32F_S8:
         return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
      default:
         break;
   }
   d3d_format_unhandled("SRV");
   return DXGI_FORMAT_UNKNOWN;
}

DXGI_FORMAT d3d_rtv_format(uint32_t format, bool integer)
{
   switch (format)
   {
      case GFX_TEXFMT_RGBA8:
         return integer ? DXGI_FORMAT_R8G8B8A8_UINT : DXGI_FORMAT_R8G8B8A8_UNORM;
      case GFX_TEXFMT_BGRA8:
         return DXGI_FORMAT_B8G8R8A8_UNORM;
      case GFX_TEXFMT_RGB10_A2:
         return DXGI_FORMAT_R10G10B10A2_UNORM;
      case GFX_TEXFMT_RGBA16F:
         return DXGI_FORMAT_R16G16B16A16_FLOAT;
      case GFX_TEXFMT_RG16F:
         return DXGI_FORMAT_R16G16_FLOAT;
      case GFX_TEXFMT_R16:
         return integer ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R16_UNORM;
      case GFX_TEXFMT_R32F:
         return DXGI_FORMAT_R32_FLOAT;
      default:
         break;
   }
   d3d_format_unhandled("RTV");
   return DXGI_FORMAT_UNKNOWN;
}

DXGI_FORMAT d3d_dsv_format(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_D16:
         return DXGI_FORMAT_D16_UNORM;
      case GFX_TEXFMT_D24_S8:
         return DXGI_FORMAT_D24_UNORM_S8_UINT;
      case GFX_TEXFMT_D32F:
         return DXGI_FORMAT_D32_FLOAT;
      case GFX_TEXFMT_D32F_S8:
         return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
      default:
         break;
   }
   d3d_format_unhandled("DSV");
   return DXGI_FORMAT_UNKNOWN;
}

uint32_t d3d_format_from_dxgi(DXGI_FORMAT format)
{
   switch (format)
   {
      case DXGI_FORMAT_R8G8B8A8_UINT:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_TYPELESS:
         return GFX_TEXFMT_RGBA8;
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_TYPELESS:
         return GFX_TEXFMT_BGRA8;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R10G10B10A2_TYPELESS:
         return GFX_TEXFMT_RGB10_A2;
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
      case DXGI_FORMAT_R16G16B16A16_TYPELESS:
         return GFX_TEXFMT_RGBA16F;
      case DXGI_FORMAT_R16G16_FLOAT:
      case DXGI_FORMAT_R16G16_TYPELESS:
         return GFX_TEXFMT_RG16F;
      case DXGI_FORMAT_R16_UINT:
      case DXGI_FORMAT_R16_UNORM:
      case DXGI_FORMAT_R16_TYPELESS:
         return GFX_TEXFMT_R16;
      case DXGI_FORMAT_R32_FLOAT:
      case DXGI_FORMAT_R32_TYPELESS:
         return GFX_TEXFMT_R32F;
      case DXGI_FORMAT_D16_UNORM:
         return GFX_TEXFMT_D16;
      case DXGI_FORMAT_D24_UNORM_S8_UINT:
         return GFX_TEXFMT_D24_S8;
      case DXGI_FORMAT_D32_FLOAT:
         return GFX_TEXFMT_D32F;
      case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
         return GFX_TEXFMT_D32F_S8;
      case DXGI_FORMAT_BC1_UNORM:
         return GFX_TEXFMT_DXT1;
      case DXGI_FORMAT_BC2_UNORM:
         return GFX_TEXFMT_DXT3;
      case DXGI_FORMAT_BC3_UNORM:
         return GFX_TEXFMT_DXT5;
      case DXGI_FORMAT_BC7_UNORM:
         return GFX_TEXFMT_BPTC;
      default:
         break;
   }
   return GFX_TEXFMT_UNDEFINED;
}
