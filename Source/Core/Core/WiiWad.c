/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/WiiWad.h"

#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/SysConf.h"
#include "Core/WiiNand.h"

static bool wad_import_content(es_core_t *es, es_title_transfer_t *transfer,
      const disc_volume_t *wad, uint64_t title_id, const es_content_t *content)
{
   uint64_t offset;
   uint64_t size;

   if (es_import_content_begin(transfer, title_id, content->id) < 0)
      return false;
   /* Read from the WAD straight to where ES decrypts it */
   if (disc_wad_content_location(wad, content->index, &offset, &size) && size)
   {
      uint8_t *const data = es_import_content_data(transfer, (size_t)size);
      if (!data || !disc_wad_read(wad, offset, size, data))
         return false;
   }
   return es_import_content_end(es, transfer) >= 0;
}

/* The transfer is left for the caller to end */
static bool wad_import_title(es_core_t *es, es_title_transfer_t *transfer,
      const disc_volume_t *wad, const es_blob_t *ticket)
{
   const es_blob_t *const tmd = disc_wad_tmd(wad);
   const uint16_t num_contents = es_tmd_num_contents(tmd);
   size_t certs_size;
   const uint8_t *const certs = disc_wad_certs(wad, &certs_size);
   es_content_t content;
   int32_t ret;
   uint16_t i;

   /* A lot of people use fakesigned WADs, so signatures are not checked */
   ret = es_import_ticket(es, ticket->bytes, ticket->size, certs, certs_size, false, false);
   if (ret >= 0)
      ret = es_import_title(es, transfer, tmd->bytes, tmd->size, certs, certs_size, false);
   if (ret < 0)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "WAD installation failed: Could not initialise title import (error %d).", (int)ret);
      return false;
   }

   for (i = 0; i < num_contents; i++)
   {
      if (es_tmd_content(tmd, i, &content)
            && !wad_import_content(es, transfer, wad, es_tmd_title_id(tmd), &content))
      {
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "WAD installation failed: Could not import content %08x.", (unsigned)content.id);
         return false;
      }
   }

   if (es_import_done(es, transfer) < 0)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "WAD installation failed: Could not finalise title import.");
      return false;
   }
   return true;
}

static bool wad_import(es_core_t *es, const disc_volume_t *wad)
{
   es_title_transfer_t transfer = {0};
   es_blob_t ticket             = {0};
   bool imported                = false;

   disc_wad_ticket(wad, &ticket);
   if (es_ticket_is_valid(&ticket))
   {
      imported = wad_import_title(es, &transfer, wad, &ticket);
      /* One that failed is removed from the NAND */
      if (!imported)
      {
         transfer.content.valid = false;
         es_import_cancel(es, &transfer);
      }
   }
   else
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "WAD installation failed: The selected file is not a valid WAD.");
   es_transfer_free(&transfer);
   es_blob_free(&ticket);
   if (!imported)
      return false;

   /* The Wii Shop Channel normally makes these logs when it downloads a game, and some games do not
    * load their DLC without them */
   if (!wii_nand_create_shop_logs(es->nand))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "WAD installation failed: Could not create Wii Shop log files.");
      return false;
   }
   return true;
}

/* The version of the title that is on the NAND into version; false when there is none */
static bool wad_installed_version(const es_core_t *es, uint64_t title_id, uint16_t *version)
{
   es_blob_t tmd = {0};
   bool installed;

   es_find_tmd(es, title_id, &tmd, NULL);
   installed = es_tmd_is_valid(&tmd);
   if (installed)
      *version = es_tmd_title_version(&tmd);
   es_blob_free(&tmd);
   return installed;
}

/* tid_entry has the ID of the temporary title there is, 0 for none, in the host's byte order */
static bool wad_install_with(es_core_t *es, const disc_volume_t *wad, bool temporary,
      sysconf_entry_t *tid_entry)
{
   const es_blob_t *const tmd           = disc_wad_tmd(wad);
   const uint64_t previous_temporary_id = common_swap64(sysconf_entry_number(tid_entry, 8, 0));
   const uint64_t title_id              = es_tmd_title_id(tmd);
   const uint16_t version               = es_tmd_title_version(tmd);
   uint16_t installed_version           = 0;
   bool has_another_version;

   if (es_stored_content_count(es, tmd, true) == es_tmd_num_contents(tmd))
   {
      /* One that was temporary can be there to stay from now on */
      if (previous_temporary_id == title_id && !temporary)
         sysconf_entry_set_number(tid_entry, 0);
      return true;
   }

   /* Another version is not replaced without asking */
   has_another_version = wad_installed_version(es, title_id, &installed_version)
         && installed_version != version;
   if (has_another_version
         && !common_msg_alert(true, COMMON_MSG_QUESTION, COMMON_LOG_MASTER_LOG, __FILE__,
               __LINE__,
               "A different version of this title is already installed on the NAND.\n\n"
               "Installed version: %u\nWAD version: %u\n\n"
               "Installing this WAD will replace it irreversibly. Continue?",
               (unsigned)installed_version, (unsigned)version))
      return false;

   if (previous_temporary_id)
      es_delete_title_contents(es, previous_temporary_id);

   if (!wad_import(es, wad))
      return false;

   sysconf_entry_set_number(tid_entry,
         (temporary && !has_another_version) ? common_swap64(title_id) : 0);
   return true;
}

bool wii_wad_install(es_core_t *es, const disc_volume_t *wad, bool temporary)
{
   sysconf_t conf;
   sysconf_entry_t *tid_entry;
   bool installed;

   if (!es_tmd_is_valid(disc_wad_tmd(wad)))
      return false;

   wii_nand_load_sysconf(es->nand, &conf);
   tid_entry = sysconf_find_or_add(&conf, "IPL.TID", SYSCONF_ENTRY_LONG_LONG);
   installed = tid_entry && wad_install_with(es, wad, temporary, tid_entry);
   wii_nand_save_sysconf(es->nand, &conf);
   sysconf_free(&conf);
   return installed;
}
