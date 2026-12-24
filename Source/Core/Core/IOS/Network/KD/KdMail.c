/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdMail.h"

#include <stdio.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/IOS/Network/KD/KdVff.h"
#include "Core/IOS/Uids.h"

#define MAILS_PATH "/" WII_WC24CONF_DIR "/mbox/wc24send.ctl"
#define MAILBOX_PATH "/" WII_WC24CONF_DIR "/mbox/wc24send.mbx"

#define MAILS_MAGIC 0x57635466u /* WcTf */

#define ENTRY_SIZE 128u

typedef char kd_mails_size_check[sizeof(kd_mails_file_t)
      == (KD_MAX_MAILS + 1) * ENTRY_SIZE ? 1 : -1];

void kd_mails_init(kd_mails_t *mails, nand_fs_t *nand)
{
   memset(mails, 0, sizeof(*mails));
   mails->nand = nand;
   if (kd_mails_load(mails))
      return;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "There is an error in the Send List for WC24 mail. Mail will be unavailable for this IOS "
         "session.");
   mails->is_disabled = true;
   nand_fs_delete(nand, IOS_PID_KD, IOS_PID_KD, MAILS_PATH);
}

/* As it is in the file */
static uint32_t offset_of(uint32_t entry)
{
   return common_swap32((entry + 1) * ENTRY_SIZE);
}

bool kd_mails_load(kd_mails_t *mails)
{
   kd_mail_header_t *const header = &mails->file.header;
   nand_fs_metadata_t metadata;
   uint32_t next_offset;

   if (!nand_fs_read_file(mails->nand, MAILS_PATH, &mails->file, sizeof(mails->file))
         || nand_fs_get_metadata(mails->nand, 0, 0, MAILS_PATH, &metadata)
               != NAND_FS_SUCCESS
         || metadata.size != sizeof(mails->file))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "Failed to read the Send list, or it is not of the right size");
      return false;
   }

   /* The next entry is to be one there is */
   next_offset = common_swap32(header->next_offset);
   if (next_offset % ENTRY_SIZE != 0 || next_offset > KD_MAX_MAILS * ENTRY_SIZE)
   {
      uint32_t entry = 0;
      while (entry < KD_MAX_MAILS && mails->file.entries[entry].id != 0)
         entry++;
      /* The first is overwritten when none is free */
      header->next_offset = offset_of(entry < KD_MAX_MAILS ? entry : 0);
   }
   if (common_swap32(header->magic) != MAILS_MAGIC || common_swap32(header->version) != 4)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "There is an error in the Send List for WC24 mail");
   return true;
}

void kd_mails_save(const kd_mails_t *mails)
{
   if (!nand_fs_write_file(mails->nand, IOS_PID_KD, IOS_PID_KD, MAILS_PATH, &mails->file,
            sizeof(mails->file)))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "Failed to open or write WC24 Send list file");
}

uint32_t kd_mails_id(const kd_mails_t *mails, uint32_t entry)
{
   return common_swap32(mails->file.entries[entry].id);
}

uint32_t kd_mails_size(const kd_mails_t *mails, uint32_t entry)
{
   return common_swap32(mails->file.entries[entry].size);
}

uint32_t kd_mails_to_send(const kd_mails_t *mails, uint32_t entries[KD_MAX_SENT_MAILS])
{
   const uint32_t num_mails = common_swap32(mails->file.header.num_mails);
   uint32_t count           = 0;
   uint32_t i;

   /* The ones in use need not follow each other */
   for (i = 0; i < KD_MAX_MAILS && count < num_mails && count < KD_MAX_SENT_MAILS; i++)
   {
      if (mails->file.entries[i].id != 0)
         entries[count++] = i;
   }
   return count;
}

static void mail_name(const kd_mails_t *mails, uint32_t entry, char *out)
{
   sprintf(out, "mb/s%07d.msg", (int)kd_mails_id(mails, entry));
}

kd_error_t kd_mails_read(const kd_mails_t *mails, uint32_t entry, void *out)
{
   char name[32];
   mail_name(mails, entry, name);
   return kd_vff_read(mails->nand, MAILBOX_PATH, name, out, kd_mails_size(mails, entry));
}

kd_error_t kd_mails_delete(kd_mails_t *mails, uint32_t entry)
{
   kd_mail_header_t *const header = &mails->file.header;
   kd_error_t result;
   char name[32];

   mail_name(mails, entry, name);
   result = kd_vff_delete(mails->nand, MAILBOX_PATH, name);
   if (result != KD_OK)
      return result;
   header->num_mails   = common_swap32(common_swap32(header->num_mails) - 1);
   header->next_id     = mails->file.entries[entry].id;
   header->next_offset = offset_of(entry);
   header->total_size  =
         common_swap32(common_swap32(header->total_size) - kd_mails_size(mails, entry));
   memset(&mails->file.entries[entry], 0, sizeof(mails->file.entries[entry]));
   return KD_OK;
}
