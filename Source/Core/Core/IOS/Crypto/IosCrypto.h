/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_CRYPTO_IOS_CRYPTO_H
#define CORE_IOS_CRYPTO_IOS_CRYPTO_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/aes and /dev/sha, Starlet's AES and SHA-1 engines; NULL when out of memory */
ios_device_t *ios_aes_device_new(ios_kernel_t *kernel);
ios_device_t *ios_sha_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
