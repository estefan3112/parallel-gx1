/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/CommonFuncs.h"

#include <Foundation/Foundation.h>

common_macos_version_t common_get_macos_version(void)
{
   const NSOperatingSystemVersion os = [[NSProcessInfo processInfo] operatingSystemVersion];
   common_macos_version_t version;
   version.major = os.majorVersion;
   version.minor = os.minorVersion;
   version.patch = os.patchVersion;
   return version;
}
