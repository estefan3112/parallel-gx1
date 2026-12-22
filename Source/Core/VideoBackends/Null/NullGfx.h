/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The null video backend, which renders nothing (NullGfx.c) */

#ifndef VIDEOBACKENDS_NULL_NULLGFX_H
#define VIDEOBACKENDS_NULL_NULLGFX_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Makes the backend interface the null backend's (g_gfx_ops) */
void null_gfx_install(void);

RETRO_END_DECLS

#endif
