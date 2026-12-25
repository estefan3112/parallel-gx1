/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Direct3D 11 backend's device: the frontend's, with its immediate context, held from the
 * context's reset to its destruction. One at a time. */
#ifndef VIDEOBACKENDS_D3D_DX11CONTEXT_H
#define VIDEOBACKENDS_D3D_DX11CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#include <d3d11_1.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/HRWrap.h"

RETRO_BEGIN_DECLS

struct dx11_context
{
   ID3D11Device        *device;
   ID3D11Device1       *device1;  /* NULL before Direct3D 11.1 */
   ID3D11DeviceContext *context;
   D3D_FEATURE_LEVEL    feature_level;
};
extern struct dx11_context g_dx11;

#define DX11_RELEASE(object) \
   do \
   { \
      if (object) \
         (object)->lpVtbl->Release(object); \
      (object) = NULL; \
   } while (0)

/* A subresource's number */
#define DX11_SUBRESOURCE(level, layer, levels) ((UINT)((level) + (layer) * (levels)))

/* Takes the frontend's device and context, a reference each, and starts with nothing bound.
 * False without Direct3D 11.1, which logic operations need. */
bool dx11_context_set(ID3D11Device *device, ID3D11DeviceContext *context,
      D3D_FEATURE_LEVEL feature_level);
/* Leaves the context with nothing set and gives both back; nothing where there is none */
void dx11_context_clear(void);

/* What g_backend_info says of this backend: before there is a device what every one can do,
 * after it the device's own */
void dx11_fill_backend_info(void);

/* common_hr_text, with the device's removal reason after a device removed error */
common_hresult_text_t dx11_hr_text(HRESULT hr);
/* True if hr failed, after an alert of what with hr's text: a yes to go on, else a crash */
bool dx11_failed(HRESULT hr, const char *what, int line);
#define DX11_FAILED(hr, what) dx11_failed((hr), (what), __LINE__)

/* A name the debug layer shows a device child by (ID3D11DeviceChild) */
void dx11_set_name(void *child, const char *name, size_t name_len);
/* The same where the validation layer is asked for only */
void dx11_set_debug_name(void *child, const char *name);

RETRO_END_DECLS

#endif
