/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_ERRORS_H
#define CORE_IOS_NETWORK_KD_KD_ERRORS_H

/* What WiiConnect24 replies */
typedef enum kd_error
{
   KD_OK                    = 0,
   KD_ERR_FATAL             = -1,
   KD_ERR_INVALID_VALUE     = -3,
   KD_ERR_NULL              = -5,
   KD_ERR_NOT_FOUND         = -13,
   KD_ERR_BROKEN            = -14,
   KD_ERR_FILE_OPEN         = -16,
   KD_ERR_FILE_CLOSE        = -17,
   KD_ERR_FILE_READ         = -18,
   KD_ERR_FILE_WRITE        = -19,
   KD_ERR_NETWORK           = -31,
   KD_ERR_SERVER            = -32,
   KD_ERR_ID_NOT_GENERATED  = -34,
   KD_ERR_ID_GENERATED      = -35,
   KD_ERR_ID_REGISTERED     = -36,
   KD_ERR_DISABLED          = -39,
   KD_ERR_ID_NOT_REGISTERED = -44,
   KD_MSG_DAMAGED           = -71,
   KD_MSG_TOO_BIG           = -72
} kd_error_t;

#endif
