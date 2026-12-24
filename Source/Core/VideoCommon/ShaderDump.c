/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "VideoCommon/ShaderDump.h"

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"

void shader_dump_path(char *path, size_t size, const char *stage)
{
   static retro_atomic_int_t count;
   snprintf(path, size, "%sbad_%s_%s_%d.txt", common_file_user_path(D_DUMP_IDX), stage,
         video_backend_config_name(), retro_atomic_fetch_add_int(&count, 1));
}

void shader_dump_failed(const char *stage, const char *text, size_t len, const char *err)
{
   char path[PATH_MAX_LENGTH];
   RFILE *file;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "rslc could not compile a %s shader: %s", stage, err);
   shader_dump_path(path, sizeof(path), stage);
   common_file_create_full_path(path);
   file = rfile_open(path, "wb");
   rfile_write(file, text, len);
   rfile_write(file, "\n/* rslc: ", 10);
   rfile_write(file, err, strlen(err));
   rfile_write(file, " */\n", 4);
   rfile_close(file);
}
