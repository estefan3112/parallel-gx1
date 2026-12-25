/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <compat/strl.h>

#include "VideoBackends/D3D/DX11Context.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/D3D/DX11State.h"
#include "VideoBackends/D3DCommon/D3DFormat.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/VideoConfigC.h"

#ifndef DXGI_ERROR_DEVICE_REMOVED
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005L)
#endif

/* IIDs, without dxguid */
static const GUID s_iid_device1 =
   {0xa04bfb29, 0x08ef, 0x43d6, {0xa4, 0x9c, 0xa9, 0xbd, 0xbd, 0xcb, 0xe6, 0x86}};
static const GUID s_debug_object_name =
   {0x429b8c22, 0x9188, 0x4b0c, {0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00}};

struct dx11_context g_dx11;

bool dx11_context_set(ID3D11Device *device, ID3D11DeviceContext *context,
      D3D_FEATURE_LEVEL feature_level)
{
   void *device1 = NULL;
   dx11_context_clear();

   device->lpVtbl->AddRef(device);
   context->lpVtbl->AddRef(context);
   g_dx11.device        = device;
   g_dx11.context       = context;
   g_dx11.feature_level = feature_level;
   if (SUCCEEDED(device->lpVtbl->QueryInterface(device, &s_iid_device1, &device1)))
      g_dx11.device1 = (ID3D11Device1*)device1;

   dx11_state_reset();
   return g_dx11.device1 != NULL;
}

void dx11_context_clear(void)
{
   if (g_dx11.context)
   {
      g_dx11.context->lpVtbl->ClearState(g_dx11.context);
      g_dx11.context->lpVtbl->Flush(g_dx11.context);
   }
   DX11_RELEASE(g_dx11.context);
   DX11_RELEASE(g_dx11.device1);
   /* what is left of the device is the frontend's */
   DX11_RELEASE(g_dx11.device);
   dx11_state_shutdown();
}

/* AAModeBit of each sample count the EFB's colour can have */
static uint64_t aa_modes(void)
{
   const DXGI_FORMAT format = d3d_texture_format(GFX_TEXFMT_RGBA8, false);
   uint64_t modes           = 0;
   UINT samples;

   /* Direct3D 10.0 has no multisampled texture that is a depth buffer and read by a shader */
   if (g_dx11.feature_level == D3D_FEATURE_LEVEL_10_0)
      return 0;

   for (samples = 1; samples <= D3D11_MAX_MULTISAMPLE_SAMPLE_COUNT; samples++)
   {
      UINT quality_levels = 0;
      if (SUCCEEDED(g_dx11.device->lpVtbl->CheckMultisampleQualityLevels(g_dx11.device, format,
                  samples, &quality_levels)) && quality_levels > 0)
         modes |= backend_aa_mode_bit(samples);
   }
   return modes;
}

static bool supports_texture_format(DXGI_FORMAT format)
{
   UINT support = 0;
   if (FAILED(g_dx11.device->lpVtbl->CheckFormatSupport(g_dx11.device, format, &support)))
      return false;
   return (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0;
}

static bool supports_logic_op(void)
{
   D3D11_FEATURE_DATA_D3D11_OPTIONS options;
   if (!g_dx11.device1)
      return false;
   memset(&options, 0, sizeof(options));
   if (FAILED(g_dx11.device1->lpVtbl->CheckFeatureSupport(g_dx11.device1,
               D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))))
      return false;
   return options.OutputMergerLogicOp != FALSE;
}

void dx11_fill_backend_info(void)
{
   g_backend_info.api_type                          = API_TYPE_D3D;
   g_backend_info.MaxTextureSize                    = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
   g_backend_info.bUsesLowerLeftOrigin              = false;
   g_backend_info.bSupportsExclusiveFullscreen      = true;
   g_backend_info.bSupportsDualSourceBlend          = true;
   g_backend_info.bSupportsPrimitiveRestart         = true;
   g_backend_info.bSupportsGeometryShaders          = true;
   g_backend_info.bSupportsComputeShaders           = false;
   g_backend_info.bSupports3DVision                 = true;
   g_backend_info.bSupportsPaletteConversion        = true;
   g_backend_info.bSupportsClipControl              = true;
   g_backend_info.bSupportsDepthClamp               = true;
   g_backend_info.bSupportsReversedDepthRange       = false;
   g_backend_info.bSupportsMultithreading           = false;
   g_backend_info.bSupportsGPUTextureDecoding       = true;
   g_backend_info.bSupportsCopyToVram               = true;
   g_backend_info.bSupportsLargePoints              = false;
   g_backend_info.bSupportsDepthReadback            = true;
   g_backend_info.bSupportsPartialDepthCopies       = false;
   g_backend_info.bSupportsBitfield                 = false;
   g_backend_info.bSupportsDynamicSamplerIndexing   = false;
   g_backend_info.bSupportsFramebufferFetch         = false;
   g_backend_info.bSupportsBackgroundCompiling      = true;
   g_backend_info.bSupportsST3CTextures             = true;
   g_backend_info.bSupportsBPTCTextures             = true;
   g_backend_info.bSupportsEarlyZ                   = true;
   g_backend_info.bSupportsBBox                     = true;
   g_backend_info.bSupportsFragmentStoresAndAtomics = true;
   g_backend_info.bSupportsGSInstancing             = true;
   g_backend_info.bSupportsSSAA                     = true;
   g_backend_info.bSupportsShaderBinaries           = true;
   g_backend_info.bSupportsPipelineCacheData        = false;
   g_backend_info.bSupportsCoarseDerivatives        = true;
   g_backend_info.bSupportsTextureQueryLevels       = true;
   g_backend_info.bSupportsLodBiasInSampler         = true;
   g_backend_info.bSupportsLogicOp                  = !common_is_uwp() && supports_logic_op();
   g_backend_info.bSupportsSettingObjectNames       = true;
   g_backend_info.bSupportsPartialMultisampleResolve = true;
   g_backend_info.bSupportsDynamicVertexLoader      = false;
   g_backend_info.bSupportsHDROutput                = true;
   g_backend_info.bUsesDXIL                         = false;
   /* the frontend picks the adapter */
   g_backend_info.num_adapters                      = 0;

   if (!g_dx11.device)
   {
      /* the counts every Direct3D 11 device has */
      g_backend_info.AAModes = backend_aa_mode_bit(1) | backend_aa_mode_bit(2)
         | backend_aa_mode_bit(4) | backend_aa_mode_bit(8);
      return;
   }

   g_backend_info.AAModes = aa_modes();
   g_backend_info.bSupportsST3CTextures = supports_texture_format(DXGI_FORMAT_BC1_UNORM)
      && supports_texture_format(DXGI_FORMAT_BC2_UNORM)
      && supports_texture_format(DXGI_FORMAT_BC3_UNORM);
   g_backend_info.bSupportsBPTCTextures = supports_texture_format(DXGI_FORMAT_BC7_UNORM);

   /* what feature level 11.0 brings */
   {
      const bool shader_model_5 = g_dx11.feature_level >= D3D_FEATURE_LEVEL_11_0;
      g_backend_info.bSupportsEarlyZ                   = shader_model_5;
      g_backend_info.bSupportsBBox                     = shader_model_5;
      g_backend_info.bSupportsFragmentStoresAndAtomics = shader_model_5;
      g_backend_info.bSupportsGSInstancing             = shader_model_5;
      g_backend_info.bSupportsSSAA                     = shader_model_5;
      g_backend_info.bSupportsGPUTextureDecoding       = shader_model_5;
   }
}

common_hresult_text_t dx11_hr_text(HRESULT hr)
{
   common_hresult_text_t out = common_hr_text(hr);
   if (hr == DXGI_ERROR_DEVICE_REMOVED && g_dx11.device)
   {
      static const char label[] = "\nDevice removal reason: ";
      const size_t len          = strlen(out.text);
      const common_hresult_text_t reason =
         common_hr_text(g_dx11.device->lpVtbl->GetDeviceRemovedReason(g_dx11.device));
      /* as much of it as there is room for */
      if (len + sizeof(label) < sizeof(out.text))
      {
         memcpy(out.text + len, label, sizeof(label) - 1);
         strlcpy(out.text + len + sizeof(label) - 1, reason.text,
               sizeof(out.text) - len - (sizeof(label) - 1));
      }
   }
   return out;
}

bool dx11_failed(HRESULT hr, const char *what, int line)
{
   common_hresult_text_t text;
   if (SUCCEEDED(hr))
      return false;
   text = dx11_hr_text(hr);
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, line,
            "An error occurred.\n\n%s: %s\n\nIgnore and continue?", what, text.text))
      Crash();
   return true;
}

void dx11_set_name(void *child, const char *name, size_t name_len)
{
   ID3D11DeviceChild *object = (ID3D11DeviceChild*)child;
   if (object && name_len)
      object->lpVtbl->SetPrivateData(object, &s_debug_object_name, (UINT)name_len, name);
}

void dx11_set_debug_name(void *child, const char *name)
{
   if (g_ActiveConfig.bEnableValidationLayer)
      dx11_set_name(child, name, strlen(name));
}
