/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdDevice.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <crypto/kdf.h>
#include <retro_atomic.h>

#include "Common/CommonPaths.h"
#include "Common/FrameClock.h"
#include "Common/HttpRequest.h"
#include "Common/Logging/LogC.h"
#include "Common/NandPaths.h"
#include "Common/Random.h"
#include "Common/SettingsHandler.h"
#include "Common/Swap.h"
#include "Common/ValueText.h"
#include "Common/WorkQueue.h"
#include "Core/IOS/Network/IosSockets.h"
#include "Core/IOS/Network/KD/KdConfig.h"
#include "Core/IOS/Network/KD/KdDownloads.h"
#include "Core/IOS/Network/KD/KdErrors.h"
#include "Core/IOS/Network/KD/KdMail.h"
#include "Core/IOS/Network/KD/KdTimeDevice.h"
#include "Core/IOS/Network/KD/KdUserId.h"
#include "Core/IOS/Network/KD/KdVff.h"
#include "Core/Wc24Patches.h"
#include "Core/WiiNand.h"

enum
{
   KD_SUSPEND_SCHEDULER = 0x01,
   KD_EXEC_TRY_SUSPEND_SCHEDULER = 0x02,
   KD_EXEC_RESUME_SCHEDULER = 0x03,
   KD_GET_TIME_TRIGGERS = 0x04,
   KD_SET_SCHEDULE_SPAN = 0x05,
   KD_STARTUP_SOCKET = 0x06,
   KD_CLEANUP_SOCKET = 0x07,
   KD_LOCK_SOCKET = 0x08,
   KD_UNLOCK_SOCKET = 0x09,
   KD_CHECK_MAIL_NOW = 0x0a,
   KD_SEND_MAIL_NOW = 0x0b,
   KD_RECEIVE_MAIL_NOW = 0x0c,
   KD_SAVE_MAIL_NOW = 0x0d,
   KD_DOWNLOAD_NOW_EX = 0x0e,
   KD_REQUEST_GENERATED_USER_ID = 0x0f,
   KD_REQUEST_REGISTER_USER_ID = 0x10,
   KD_GET_SCHEDULER_STAT = 0x1e,
   KD_SET_FILTER_MODE = 0x1f,
   KD_SET_DEBUG_MODE = 0x20,
   KD_SET_NEXT_WAKEUP = 0x21,
   KD_SET_SCRIPT_MODE = 0x22,
   KD_REQUEST_SHUTDOWN = 0x28
};

/* What titles read of the scheduler, by its number of a word */
#define STAT_WORDS 256
#define STAT_PERMISSIONS 1
#define STAT_LAST_ERROR 2
#define STAT_FUNCTION 4
#define STAT_NUM_ERRORS 5
#define STAT_NUM_MAIL_CHECKS 11
#define STAT_NUM_MAIL_SENDS 14
#define STAT_ERRORS 32 /* the last 32 */

/* What STAT_FUNCTION is */
#define FUNCTION_NONE 0u
#define FUNCTION_CHECK 2u
#define FUNCTION_SEND 5u

typedef enum error_kind
{
   ERROR_ACCOUNT,
   ERROR_DOWNLOAD,
   ERROR_CLIENT,
   ERROR_SERVER,
   ERROR_CHECK_MAIL,
   ERROR_SEND_MAIL,
   ERROR_CGI
} error_kind_t;

/* At 60 frames a second; games at 50 have a scheduler that is a fifth slower */
#define FRAMES_PER_MINUTE (60 * 60)

/* The minutes between downloads when none is due */
#define IDLE_DOWNLOAD_SPAN 11

#define MAX_MAIL_SIZE 208952u

/* The start of a download that is signed */
#define DOWNLOAD_HEADER_SIZE 320
#define DOWNLOAD_HEADER_IV 48

/* The longest value of a server's reply, with its terminator */
#define VALUE_SIZE 256

typedef enum job_kind
{
   JOB_REGISTER,
   JOB_CHECK_MAIL,
   JOB_SEND_MAIL,
   JOB_DOWNLOAD
} job_kind_t;

typedef struct job
{
   job_kind_t kind;
   bool is_scheduled; /* and else for the request */
   ios_ioctl_request_t request;
} job_t;

#define MAX_JOBS 32

/* What a server is asked. The network worker has it from its start until is_done, and all else is
 * the emulation thread's. */
typedef struct exchange
{
   common_http_request_t http;
   char url[512];
   char form[256];
   size_t form_size;
   /* The login and then the mails, in place of the form when there are any */
   common_http_multiform_t parts[1 + KD_MAX_SENT_MAILS];
   char part_names[KD_MAX_SENT_MAILS][16];
   uint8_t *part_data[KD_MAX_SENT_MAILS];
   size_t num_parts;
   bool is_post;
   bool succeeded;
   retro_atomic_int_t is_done;
} exchange_t;

typedef struct kd_device
{
   ios_device_t base;
   const ios_device_t *time_device;
   kd_config_t config;
   kd_downloads_t downloads;
   kd_mails_t mails;
   bool handles_mail;

   /* The scheduler */
   uint32_t stat[STAT_WORDS]; /* in big endian */
   uint32_t num_errors;
   uint32_t download_span; /* in minutes, and so are the next three */
   uint32_t mail_span;
   uint32_t download_minutes;
   uint32_t mail_minutes;
   uint64_t next_minute; /* the frame */

   /* What is to do, one after the other */
   job_t jobs[MAX_JOBS];
   uint32_t first_job;
   uint32_t num_jobs;
   bool is_waiting; /* the first of them, for its exchange */
   exchange_t exchange;
   work_queue_t worker;
   bool has_worker;

   /* The first job's */
   uint64_t challenge;
   uint32_t entry;
   int32_t subtask;
   uint32_t subtasks; /* those that follow, a bit each */
   uint32_t mail_entries[KD_MAX_SENT_MAILS];
   uint32_t num_mails;
} kd_device_t;

static void set_stat(kd_device_t *kd, uint32_t word, uint32_t value)
{
   kd->stat[word] = common_swap32(value);
}

static void log_error(kd_device_t *kd, error_kind_t kind, int32_t code)
{
   int32_t value = 0;

   switch (kind)
   {
      case ERROR_ACCOUNT:
         value = code - 101200;
         break;
      case ERROR_DOWNLOAD:
         value = code - 107200;
         break;
      case ERROR_CLIENT:
         value = code - 107300;
         break;
      case ERROR_SERVER:
         value = -117000 - code;
         break;
      case ERROR_CHECK_MAIL:
         value = code - 102200;
         break;
      case ERROR_SEND_MAIL:
         value = code - 105000;
         break;
      case ERROR_CGI:
         value = (int32_t)(0u - 110000u - (uint32_t)code);
         break;
   }
   set_stat(kd, STAT_ERRORS + kd->num_errors % 32, (uint32_t)value);
   set_stat(kd, STAT_LAST_ERROR, (uint32_t)value);
   set_stat(kd, STAT_NUM_ERRORS, ++kd->num_errors);
}

/* Exchanges with a server */

#ifndef SKIP_WICONNECT24_WORKER_THREAD
static void run_exchange(void *user, void *item)
{
   exchange_t *const exchange        = &((kd_device_t*)user)->exchange;
   common_http_request_t *const http = &exchange->http;

   (void)item;
   if (exchange->num_parts)
      exchange->succeeded = common_http_request_post_multiform(http, exchange->url,
            exchange->parts, exchange->num_parts);
   else if (exchange->is_post)
      exchange->succeeded = common_http_request_post(http, exchange->url, exchange->form,
            exchange->form_size);
   else
      exchange->succeeded = common_http_request_get(http, exchange->url);
   retro_atomic_store_release_int(&exchange->is_done, 1);
}
#endif

/* The first job goes on when it is done. The worker is there from the first one on. */
static void begin_exchange(kd_device_t *kd)
{
   exchange_t *const exchange = &kd->exchange;
   void *item                 = NULL;

   kd->is_waiting = true;
   retro_atomic_store_release_int(&exchange->is_done, 0);
#ifndef SKIP_WICONNECT24_WORKER_THREAD
   if (!kd->has_worker)
      kd->has_worker = work_queue_start(&kd->worker, "WiiConnect24 Worker", run_exchange, kd);
   if (kd->has_worker)
      item = work_queue_item(&kd->worker);
#endif
   if (item)
   {
      work_queue_push(&kd->worker, item);
      return;
   }
   exchange->succeeded               = false;
   exchange->http.last_response_code = 0;
   retro_atomic_store_release_int(&exchange->is_done, 1);
}

static void begin_post(kd_device_t *kd, int url)
{
   const char *const text = kd->config.file.urls[url];
   kd_copy_text(text, KD_URL_SIZE, kd->exchange.url, sizeof(kd->exchange.url));
   kd->exchange.is_post = true;
   begin_exchange(kd);
}

static bool is_space(char c)
{
   return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* The value of a line "key=value" of the server's reply, without the space around it. False, and
 * empty, when there is none or it is longer than VALUE_SIZE. */
static bool get_value(const kd_device_t *kd, const char *key, char *out)
{
   const char *line       = (const char*)kd->exchange.http.body;
   size_t left            = line ? kd->exchange.http.body_size : 0;
   const size_t key_size  = strlen(key);

   out[0] = '\0';
   while (left > 0)
   {
      const char *const end = (const char*)memchr(line, '\n', left);
      const size_t size     = end ? (size_t)(end - line) : left;

      if (size > key_size + 1 && !memcmp(line, key, key_size) && line[key_size] == '=')
      {
         size_t first        = key_size + 1;
         size_t last         = size;
         const char *another = (const char*)memchr(line + first, '=', size - first);

         /* One that ends the line is not of the value, and lines with others are none of these */
         if (another)
            last = (size_t)(another - line);
         if (!another || last == size - 1)
         {
            while (first < last && is_space(line[first]))
               first++;
            while (last > first && is_space(line[last - 1]))
               last--;
            if (last - first >= VALUE_SIZE)
               return false;
            memcpy(out, line + first, last - first);
            out[last - first] = '\0';
            return true;
         }
      }
      if (!end)
         break;
      left -= size + 1;
      line  = end + 1;
   }
   return false;
}

static bool has_success_code(const kd_device_t *kd)
{
   char code[VALUE_SIZE];
   get_value(kd, "cd", code);
   if (!strcmp(code, "100"))
      return true;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "NET_KD_REQ: The server at %s returned non-success code: %s", kd->exchange.url, code);
   return false;
}

static void log_failed_exchange(const kd_device_t *kd)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "NET_KD_REQ: Failed to request data at %s. HTTP Status Code: %d", kd->exchange.url,
         (int)kd->exchange.http.last_response_code);
}

/* Jobs. One begins and either is over at once or waits for an exchange, after which its other
 * function goes on with that. */

static void push_job(kd_device_t *kd, job_kind_t kind, const ios_ioctl_request_t *request)
{
   job_t *job;

   if (kd->num_jobs == MAX_JOBS)
   {
      if (request)
         ios_kernel_reply(kd->base.kernel, &request->base, IPC_EQUEUEFULL);
      return;
   }
   job               = &kd->jobs[(kd->first_job + kd->num_jobs++) % MAX_JOBS];
   job->kind         = kind;
   job->is_scheduled = !request;
   if (request)
      job->request = *request;
}

/* The first one is over. Its request has the result in its buffer. */
static void end_job(kd_device_t *kd, int32_t result)
{
   const job_t *const job = &kd->jobs[kd->first_job];

   if (!job->is_scheduled)
   {
      mem_write_u32(kd->base.kernel->memory, (uint32_t)result, job->request.buffer_out);
      ios_kernel_reply(kd->base.kernel, &job->request.base, IPC_SUCCESS);
   }
   kd->first_job = (kd->first_job + 1) % MAX_JOBS;
   kd->num_jobs--;
}

/* The account */

static bool read_settings(const kd_device_t *kd, settings_reader_t *reader)
{
   char path[COMMON_NAND_PATH_SIZE];
   settings_buffer_t buffer;

   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, WII_SETTING, path, sizeof(path));
   if (!nand_fs_read_file(kd->base.kernel->nand, path, buffer, sizeof(buffer)))
      return false;
   settings_reader_init(reader, buffer);
   return true;
}

static void generate_user_id(kd_device_t *kd, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = kd->base.kernel->memory;
   int32_t result                 = KD_ERR_FATAL;

   switch (kd_config_stage(&kd->config))
   {
      case KD_STAGE_INITIAL:
      {
         settings_reader_t reader;
         char area[SETTINGS_VALUE_SIZE]  = "";
         char model[SETTINGS_VALUE_SIZE] = "";

         if (read_settings(kd, &reader))
         {
            settings_reader_get(&reader, "AREA", area, sizeof(area));
            settings_reader_get(&reader, "MODEL", model, sizeof(model));
         }
         if (area[0] && model[0])
         {
            uint64_t id;
            if (kd_make_user_id(iosc_device_id(&kd->base.kernel->iosc),
                     kd_config_id_generation(&kd->config), area, model, &id))
               result = KD_OK;
            kd_config_set_id(&kd->config, id);
            kd_config_set_stage(&kd->config, KD_STAGE_GENERATED);
            kd_config_save(&kd->config);
         }
         else
         {
            log_error(kd, ERROR_ACCOUNT, KD_ERR_INVALID_VALUE);
         }
         mem_write_u32(memory, (uint32_t)result, request->buffer_out);
         break;
      }
      case KD_STAGE_GENERATED:
         mem_write_u32(memory, (uint32_t)KD_ERR_ID_GENERATED, request->buffer_out);
         break;
      case KD_STAGE_REGISTERED:
         mem_write_u32(memory, (uint32_t)KD_ERR_ID_REGISTERED, request->buffer_out);
         break;
      default:
         break;
   }
   mem_write_u64(memory, kd_config_id(&kd->config), request->buffer_out + 4);
   mem_write_u32(memory, (uint32_t)kd_config_stage(&kd->config), request->buffer_out + 0xc);
}

static void fail_register(kd_device_t *kd, kd_error_t error)
{
   log_error(kd, ERROR_ACCOUNT, error);
   end_job(kd, error);
}

static void begin_register(kd_device_t *kd, const job_t *job)
{
   exchange_t *const exchange = &kd->exchange;
   iosc_t *const iosc         = &kd->base.kernel->iosc;
   const kd_stage_t stage     = kd_config_stage(&kd->config);
   settings_reader_t reader;
   char serial_number[SETTINGS_VALUE_SIZE];
   int size;

   /* Always 0 for some reason, never modified anywhere else */
   mem_write_u32(kd->base.kernel->memory, 0, job->request.buffer_out + 4);

   if (iosc_has_default_id(iosc))
   {
      /* So many have this ID that the server is likely to have it, which would be an error
       * whenever something is to be registered */
      kd_config_set_stage(&kd->config, KD_STAGE_REGISTERED);
      kd_config_save(&kd->config);
      end_job(kd, KD_OK);
      return;
   }
   if (stage != KD_STAGE_GENERATED)
   {
      fail_register(kd,
            stage == KD_STAGE_REGISTERED ? KD_ERR_ID_REGISTERED : KD_ERR_ID_NOT_GENERATED);
      return;
   }
   if (!read_settings(kd, &reader))
   {
      fail_register(kd, KD_ERR_FILE_OPEN);
      return;
   }
   settings_reader_get(&reader, "SERNO", serial_number, sizeof(serial_number));
   size = snprintf(exchange->form, sizeof(exchange->form), "mlid=w%016" PRIu64 "&hdid=%u&rgncd=%s",
         kd_config_id(&kd->config), (unsigned)iosc_device_id(iosc), serial_number);
   if (size < 0 || (size_t)size >= sizeof(exchange->form))
   {
      fail_register(kd, KD_ERR_SERVER);
      return;
   }
   exchange->form_size = (size_t)size;
   begin_post(kd, KD_URL_ACCOUNT);
}

static void finish_register(kd_device_t *kd)
{
   char text[VALUE_SIZE];
   char check_id[VALUE_SIZE];
   int64_t code = 0;

   if (!kd->exchange.succeeded)
   {
      log_failed_exchange(kd);
      fail_register(kd, KD_ERR_SERVER);
      return;
   }
   get_value(kd, "cd", text);
   if (!common_value_parse_signed(text, 0, INT32_MIN, INT32_MAX, &code))
   {
      code = 0;
      log_error(kd, ERROR_ACCOUNT, KD_ERR_SERVER);
   }
   if (code != 100)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "NET_KD_REQ: IOCTL_NWC24_REQUEST_REGISTER_USER_ID: Mail server returned non-success "
            "code: %s", text);
      log_error(kd, ERROR_CGI, (int32_t)code);
      end_job(kd, KD_ERR_SERVER);
      return;
   }
   get_value(kd, "passwd", text);
   get_value(kd, "mlchkid", check_id);
   if (strlen(check_id) != 32)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "NET_KD_REQ: IOCTL_NWC24_REQUEST_REGISTER_USER_ID: Mail server returned invalid "
            "mlchkid: %s", check_id);
      fail_register(kd, KD_ERR_SERVER);
      return;
   }
   kd_config_set_stage(&kd->config, KD_STAGE_REGISTERED);
   kd_config_set_login(&kd->config, text, check_id);
   kd_config_save(&kd->config);
   end_job(kd, KD_OK);
}

/* Whether there is mail */

static void begin_check(kd_device_t *kd, const job_t *job)
{
   exchange_t *const exchange = &kd->exchange;
   char check_id[KD_CHECK_ID_SIZE + 1];

   if (!job->is_scheduled && !kd->handles_mail)
   {
      log_error(kd, ERROR_CHECK_MAIL, KD_ERR_BROKEN);
      end_job(kd, KD_ERR_BROKEN);
      return;
   }
   set_stat(kd, STAT_FUNCTION, FUNCTION_CHECK);
   common_random_generate(&kd->challenge, sizeof(kd->challenge));
   kd_copy_text(kd->config.file.check_id, KD_CHECK_ID_SIZE, check_id, sizeof(check_id));
   exchange->form_size = (size_t)snprintf(exchange->form, sizeof(exchange->form),
         "mlchkid=%s&chlng=%" PRIu64, check_id, kd->challenge);
   begin_post(kd, KD_URL_CHECK);
}

/* On a real Wii, KD verifies that the server knows the answer to the challenge */
static bool is_answer_right(const kd_device_t *kd, const char *mail_flag, const char *interval)
{
   static const uint8_t key[20] = {
      0xce, 0x4c, 0xf2, 0x9a, 0x3d, 0x6b, 0xe1, 0xc2, 0x61, 0x91,
      0x72, 0xb5, 0xcb, 0x29, 0x8c, 0x89, 0x72, 0xd4, 0x50, 0xad
   };
   char message[48 + 2 * VALUE_SIZE];
   char answer[VALUE_SIZE];
   char text[2 * 20 + 1];
   uint8_t hash[20];
   int size;
   int i;

   size = snprintf(message, sizeof(message), "%" PRIu64 "\nw%016" PRIu64 "\n%s\n%s",
         kd->challenge, kd_config_id(&kd->config), mail_flag, interval);
   hmac_sha1(key, sizeof(key), (const uint8_t*)message, (size_t)size, hash);
   for (i = 0; i < 20; i++)
      sprintf(text + i * 2, "%02x", hash[i]);
   /* KD compares the case as well */
   get_value(kd, "res", answer);
   return !strcmp(text, answer);
}

/* A number of minutes in a header of the server's; false when it has none */
static bool get_span(const kd_device_t *kd, const char *name, uint32_t *span)
{
   const char *const text = common_http_request_header_value(&kd->exchange.http, name);
   uint64_t value;

   if (!text || !common_value_parse_unsigned(text, 0, UINT32_MAX, &value))
      return false;
   *span = value ? (uint32_t)value : 1;
   return true;
}

static void finish_check(kd_device_t *kd)
{
   const job_t *const job   = &kd->jobs[kd->first_job];
   kd_error_t result        = KD_ERR_SERVER;
   uint32_t has_mail        = 0;
   uint32_t interval        = 0;

   if (!kd->exchange.succeeded)
   {
      log_failed_exchange(kd);
   }
   else if (has_success_code(kd))
   {
      char mail_flag[VALUE_SIZE];
      char interval_text[VALUE_SIZE];

      get_value(kd, "mail.flag", mail_flag);
      get_value(kd, "interval", interval_text);
      if (is_answer_right(kd, mail_flag, interval_text))
      {
         result   = KD_OK;
         has_mail = strncmp(mail_flag, kd->mails.file.header.mail_flag, 22) != 0;
         if (get_span(kd, "X-Wii-Mail-Check-Span", &interval))
            kd->mail_span = interval;
         get_span(kd, "X-Wii-Download-Span", &kd->download_span);
         set_stat(kd, STAT_NUM_MAIL_CHECKS, common_swap32(kd->stat[STAT_NUM_MAIL_CHECKS]) + 1);
      }
      else
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
               "NET_KD_REQ: IOCTL_NWC24_CHECK_MAIL_NOW: Server HMAC is invalid.");
      }
   }
   set_stat(kd, STAT_FUNCTION, FUNCTION_NONE);
   if (job->is_scheduled)
   {
      if (result != KD_OK)
         log_error(kd, ERROR_CHECK_MAIL, result);
   }
   else
   {
      mem_write_u32(kd->base.kernel->memory, has_mail, job->request.buffer_out + 4);
      mem_write_u32(kd->base.kernel->memory, interval, job->request.buffer_out + 8);
   }
   end_job(kd, result);
}

/* Mails to send */

static void delete_mail(kd_device_t *kd, uint32_t entry)
{
   const kd_error_t result = kd_mails_delete(&kd->mails, entry);
   if (result != KD_OK)
      log_error(kd, ERROR_SEND_MAIL, result);
}

/* Its part of what is posted. Mails that cannot be sent are deleted. */
static void add_mail(kd_device_t *kd, uint32_t entry)
{
   exchange_t *const exchange          = &kd->exchange;
   const uint32_t index                = kd->num_mails;
   const uint32_t size                 = kd_mails_size(&kd->mails, entry);
   common_http_multiform_t *const part = &exchange->parts[1 + index];
   kd_error_t error                    = KD_MSG_TOO_BIG;

   if (size <= MAX_MAIL_SIZE)
   {
      uint8_t *const data = (uint8_t*)malloc(size ? size : 1);
      if (data && kd_mails_read(&kd->mails, entry, data) == KD_OK)
      {
         sprintf(exchange->part_names[index], "m%u", (unsigned)kd_mails_id(&kd->mails, entry));
         exchange->part_data[index] = data;
         part->name                 = exchange->part_names[index];
         part->data                 = data;
         part->data_size            = size;
         kd->mail_entries[index]    = entry;
         kd->num_mails++;
         return;
      }
      free(data);
      error = KD_MSG_DAMAGED;
   }
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "NET_KD_REQ: Mail %u of %u bytes cannot be sent (%d)",
         (unsigned)kd_mails_id(&kd->mails, entry), (unsigned)size, (int)error);
   log_error(kd, ERROR_SEND_MAIL, error);
   delete_mail(kd, entry);
}

static void begin_send(kd_device_t *kd, const job_t *job)
{
   exchange_t *const exchange = &kd->exchange;
   uint32_t entries[KD_MAX_SENT_MAILS];
   char password[KD_PASSWORD_SIZE + 1];
   uint32_t count;
   uint32_t i;

   if (!job->is_scheduled && kd->mails.is_disabled)
   {
      log_error(kd, ERROR_SEND_MAIL, KD_ERR_BROKEN);
      end_job(kd, KD_ERR_BROKEN);
      return;
   }
   set_stat(kd, STAT_FUNCTION, FUNCTION_SEND);
   kd_mails_load(&kd->mails);
   kd_copy_text(kd->config.file.password, KD_PASSWORD_SIZE, password, sizeof(password));
   exchange->parts[0].name      = "mlid";
   exchange->parts[0].data      = exchange->form;
   exchange->parts[0].data_size = (size_t)snprintf(exchange->form, sizeof(exchange->form),
         "mlid=w%016" PRIu64 "\r\npasswd=%s", kd_config_id(&kd->config), password);

   kd->num_mails = 0;
   count         = kd_mails_to_send(&kd->mails, entries);
   for (i = 0; i < count; i++)
      add_mail(kd, entries[i]);
   exchange->num_parts = 1 + kd->num_mails;
   begin_post(kd, KD_URL_SEND);
}

/* False when the server did not tell */
static bool check_sent_mail(kd_device_t *kd, uint32_t entry)
{
   char key[16];
   char text[VALUE_SIZE];
   int64_t code;

   sprintf(key, "cd%u", (unsigned)kd_mails_id(&kd->mails, entry));
   get_value(kd, key, text);
   if (!common_value_parse_signed(text, 0, INT32_MIN, INT32_MAX, &code))
   {
      log_error(kd, ERROR_CGI, KD_ERR_SERVER);
      return false;
   }
   if (code != 100)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
            "Mail server failed to save mail %s with code %s", key + 2, text);
      log_error(kd, ERROR_CGI, (int32_t)code);
   }
   return true;
}

static void free_parts(exchange_t *exchange)
{
   size_t i;
   for (i = 1; i < exchange->num_parts; i++)
      free(exchange->part_data[i - 1]);
   exchange->num_parts = 0;
}

static void finish_send(kd_device_t *kd)
{
   kd_error_t result = KD_ERR_SERVER;

   free_parts(&kd->exchange);
   if (!kd->exchange.succeeded)
   {
      log_failed_exchange(kd);
   }
   else if (has_success_code(kd))
   {
      /* From the last on, for new mails to go as close to the start of the list as they can. They
       * leave it whether or not the server kept them. */
      bool is_told = true;
      uint32_t i;
      for (i = kd->num_mails; i > 0 && is_told; i--)
      {
         is_told = check_sent_mail(kd, kd->mail_entries[i - 1]);
         delete_mail(kd, kd->mail_entries[i - 1]);
      }
      result = KD_OK;
      set_stat(kd, STAT_NUM_MAIL_SENDS, common_swap32(kd->stat[STAT_NUM_MAIL_SENDS]) + 1);
   }
   set_stat(kd, STAT_FUNCTION, FUNCTION_NONE);
   kd_mails_save(&kd->mails);
   if (result != KD_OK && kd->jobs[kd->first_job].is_scheduled)
      log_error(kd, ERROR_SEND_MAIL, result);
   end_job(kd, result);
}

/* Downloads */

static void next_subtask(kd_device_t *kd)
{
   kd->subtask = 0;
   while (!(kd->subtasks & (1u << kd->subtask)))
      kd->subtask++;
   kd->subtasks &= ~(1u << kd->subtask);
}

/* The URL of the one that is next, with the domain replaced where that is set; false when it is
 * none */
static bool make_url(const kd_device_t *kd, char *out, size_t size)
{
   char url[KD_DOWNLOAD_URL_SIZE];
   const char *domain;
   const char *patch;
   size_t length;

   kd_downloads_url(&kd->downloads, kd->entry, kd->subtask, url);
   domain = strchr(url, '/');
   domain = domain ? strchr(domain + 1, '/') : NULL;
   if (!domain || !domain[1])
      return false;
   domain++;
   length = strcspn(domain, "/");
   patch  = wc24_patch_domain(domain, length, true);
   if (patch)
      snprintf(out, size, "%.*s%s%s", (int)(domain - url), url, patch, domain + length);
   else
      snprintf(out, size, "%s", url);
   return true;
}

static void end_download(kd_device_t *kd, kd_error_t result);

static void begin_next_download(kd_device_t *kd)
{
   char name[KD_DOWNLOAD_NAME_SIZE];

   kd_downloads_name(&kd->downloads, kd->entry, kd->subtask, name);
   if (!name[0])
   {
      /* TODO: What has no name goes to the mailbox */
      end_download(kd, KD_OK);
      return;
   }
   if (!make_url(kd, kd->exchange.url, sizeof(kd->exchange.url)))
   {
      log_error(kd, ERROR_DOWNLOAD, KD_ERR_SERVER);
      end_download(kd, KD_ERR_SERVER);
      return;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "NET_KD_REQ: IOCTL_NWC24_DOWNLOAD_NOW_EX - URL: %s, name: %s", kd->exchange.url, name);
   kd->exchange.is_post = false;
   begin_exchange(kd);
}

/* The next one follows, unless this one failed */
static void end_download(kd_device_t *kd, kd_error_t result)
{
   kd_downloads_set_done(&kd->downloads, kd->entry, kd->subtask, ios_kd_time_utc(kd->time_device),
         result == KD_OK);
   kd_downloads_save(&kd->downloads);
   if (result == KD_OK && kd->subtasks)
   {
      next_subtask(kd);
      begin_next_download(kd);
      return;
   }
   if (result != KD_OK && kd->jobs[kd->first_job].is_scheduled)
      log_error(kd, ERROR_DOWNLOAD, result);
   end_job(kd, result);
}

/* The first check of what a title asks for that fails, or KD_OK */
static kd_error_t check_download_request(kd_device_t *kd, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = kd->base.kernel->memory;
   uint32_t flags;

   if (kd->downloads.is_disabled || !kd_downloads_load(&kd->downloads))
      return KD_ERR_BROKEN;
   flags = mem_read_u32(memory, request->buffer_in);
   /* KD converts it between 32 and 16 bits several times */
   kd->entry    = mem_read_u16(memory, request->buffer_in + 6);
   kd->subtask  = KD_NO_SUBTASK;
   kd->subtasks = 0;
   if (kd->entry >= KD_MAX_DOWNLOADS)
      return KD_ERR_INVALID_VALUE;
   if (!kd_downloads_exists(&kd->downloads, kd->entry))
      return KD_ERR_NOT_FOUND;
   if (flags & 0x04)
      kd->subtasks = mem_read_u32(memory, request->buffer_in + 8);
   return KD_OK;
}

static void begin_download(kd_device_t *kd, const job_t *job)
{
   if (job->is_scheduled)
   {
      kd->subtasks = 0;
      if (!kd_downloads_find_due(&kd->downloads, ios_kd_time_utc(kd->time_device), &kd->entry,
               &kd->subtask))
      {
         kd->download_span = IDLE_DOWNLOAD_SPAN;
         log_error(kd, ERROR_DOWNLOAD, KD_ERR_NOT_FOUND);
         end_job(kd, KD_ERR_NOT_FOUND);
         return;
      }
   }
   else
   {
      const kd_error_t error = check_download_request(kd, &job->request);
      if (error != KD_OK)
      {
         log_error(kd, ERROR_DOWNLOAD, error);
         end_job(kd, error);
         return;
      }
      if (mem_read_u32(kd->base.kernel->memory, job->request.buffer_in) & 0x04)
      {
         /* The channel mends its entry after this */
         if (!kd->subtasks)
         {
            end_job(kd, KD_ERR_BROKEN);
            return;
         }
         next_subtask(kd);
      }
   }
   begin_next_download(kd);
}

/* AES-128-OFB: the keystream is the IV encrypted over and over */
static void decrypt(const uint8_t *key, uint8_t *iv, uint8_t *data, size_t size)
{
   struct aes_ctx context;
   size_t i;

   aes_init(&context, key, 16);
   for (i = 0; i < size; i++)
   {
      if (!(i & 15))
         aes_encrypt_block(&context, iv, iv);
      data[i] ^= iv[i & 15];
   }
}

/* The server's reply goes from where it is to the channel's VFF */
static kd_error_t save_download(const kd_device_t *kd)
{
   const common_http_request_t *const http = &kd->exchange.http;
   uint8_t *data                           = http->body;
   size_t size                             = http->body_size;
   char path[KD_DOWNLOAD_PATH_SIZE];
   char name[KD_DOWNLOAD_NAME_SIZE];

   if (kd_downloads_is_signed(&kd->downloads, kd->entry))
   {
      uint8_t key[16];

      if (size < DOWNLOAD_HEADER_SIZE)
         return KD_ERR_BROKEN;
      data += DOWNLOAD_HEADER_SIZE;
      size -= DOWNLOAD_HEADER_SIZE;
      if (kd_downloads_is_encrypted(&kd->downloads, kd->entry))
      {
         if (!kd_downloads_key(&kd->downloads, kd->entry, key))
            return KD_ERR_FILE_OPEN;
         decrypt(key, http->body + DOWNLOAD_HEADER_IV, data, size);
      }
   }
   else if (!size)
   {
      return KD_ERR_BROKEN;
   }
   kd_downloads_vff_path(&kd->downloads, kd->entry, path);
   kd_downloads_name(&kd->downloads, kd->entry, kd->subtask, name);
   return kd_vff_write(kd->base.kernel->nand, path, name, data, size);
}

static void finish_download(kd_device_t *kd)
{
   kd_error_t result;

   if (!kd->exchange.succeeded)
   {
      const int32_t code = kd->exchange.http.last_response_code;
      log_failed_exchange(kd);
      /* On a real Wii, KD throws 107305 if it cannot connect to the host. Other issues than an
       * invalid host may arise, but this is a catch-all for what fails without a reply. */
      if (code)
         log_error(kd, ERROR_SERVER, code);
      else
         log_error(kd, ERROR_CLIENT, KD_ERR_NULL);
      result = KD_ERR_SERVER;
   }
   else
   {
      result = save_download(kd);
      if (result != KD_OK)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
               "The file from %s could not be saved (%d)", kd->exchange.url, (int)result);
         log_error(kd, ERROR_DOWNLOAD, result);
      }
   }
   end_download(kd, result);
}

/* The device */

static void run_scheduler(kd_device_t *kd)
{
   const uint64_t now = frame_clock_now();

   if (now < kd->next_minute)
      return;
   kd->next_minute = now + FRAMES_PER_MINUTE;
   kd->mail_minutes++;
   kd->download_minutes++;
   if (kd->mail_minutes >= kd->mail_span && kd->handles_mail)
   {
      kd->mail_minutes = 0;
      if (kd_config_stage(&kd->config) == KD_STAGE_REGISTERED)
      {
         push_job(kd, JOB_CHECK_MAIL, NULL);
         push_job(kd, JOB_SEND_MAIL, NULL);
      }
   }
   if (kd->download_minutes >= kd->download_span)
   {
      kd->download_minutes = 0;
      push_job(kd, JOB_DOWNLOAD, NULL);
   }
}

static void kd_update(ios_device_t *device)
{
   typedef void (*begin_job_t)(kd_device_t *kd, const job_t *job);
   typedef void (*finish_job_t)(kd_device_t *kd);
   static const begin_job_t begin_job[] = {
      begin_register, begin_check, begin_send, begin_download
   };
   static const finish_job_t finish_job[] = {
      finish_register, finish_check, finish_send, finish_download
   };
   kd_device_t *const kd = (kd_device_t*)device;

   run_scheduler(kd);
   if (kd->is_waiting)
   {
      if (!retro_atomic_load_acquire_int(&kd->exchange.is_done))
         return;
      kd->is_waiting = false;
      finish_job[kd->jobs[kd->first_job].kind](kd);
   }
   while (kd->num_jobs && !kd->is_waiting)
      begin_job[kd->jobs[kd->first_job].kind](kd, &kd->jobs[kd->first_job]);
}

static bool is_buffer(uint32_t address, uint32_t size, uint32_t least)
{
   return address != 0 && address % 4 == 0 && size >= least;
}

static ios_reply_t kd_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   kd_device_t *const kd          = (kd_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   const uint32_t out             = request->buffer_out;

   ios_ioctl_log(request, device->name, COMMON_LOG_IOS_WC24, COMMON_LOG_LINFO);

   switch (request->request)
   {
      case KD_REQUEST_REGISTER_USER_ID:
         push_job(kd, JOB_REGISTER, request);
         return ios_reply_none();
      case KD_CHECK_MAIL_NOW:
         push_job(kd, JOB_CHECK_MAIL, request);
         return ios_reply_none();
      case KD_SEND_MAIL_NOW:
         push_job(kd, JOB_SEND_MAIL, request);
         return ios_reply_none();
      case KD_DOWNLOAD_NOW_EX:
         push_job(kd, JOB_DOWNLOAD, request);
         return ios_reply_none();

      case KD_SUSPEND_SCHEDULER:
      case KD_EXEC_RESUME_SCHEDULER:
         mem_write_u32(memory, 0, out);
         break;

      case KD_STARTUP_SOCKET:
         mem_write_u32(memory, 0, out);
         mem_write_u32(memory, 0, out + 4);
         break;

      case KD_CLEANUP_SOCKET:
         ios_sockets_close_all(device->kernel->sockets);
         break;

      case KD_REQUEST_GENERATED_USER_ID:
         generate_user_id(kd, request);
         break;

      case KD_GET_SCHEDULER_STAT:
         if (!is_buffer(out, request->buffer_out_size, 16))
            return ios_reply(IPC_EINVAL);
         mem_copy_to_emu(memory, out, kd->stat,
               request->buffer_out_size < 256 ? request->buffer_out_size : 256);
         break;

      case KD_GET_TIME_TRIGGERS:
         if (!is_buffer(out, request->buffer_out_size, 12))
            return ios_reply(IPC_EINVAL);
         mem_write_u32(memory, KD_OK, out);
         mem_write_u32(memory, kd->mail_span, out + 4);
         mem_write_u32(memory, kd->download_span, out + 8);
         break;

      case KD_REQUEST_SHUTDOWN:
         if (!is_buffer(request->buffer_in, request->buffer_in_size, 8)
               || !is_buffer(out, request->buffer_out_size, 4))
            return ios_reply(IPC_EINVAL);
         /* TODO: The event is in the input: tell of it, and turn the LEDs of a USB keyboard off if
          *       it is 3
          * TODO: IOCTLV_NCD_SETCONFIG and what is about DHCP: SOGetInterfaceOpt(0xfffe, ...) with
          *       0x4003 (IP settings), 0xc001 (DHCP lease time remaining?) and 0x1003 (error)
          * /dev/net/ip/top's 0x1b (SOCleanup) closes all sockets */
         ios_sockets_close_all(device->kernel->sockets);
         break;

      default:
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static void kd_destroy(ios_device_t *device)
{
   kd_device_t *const kd = (kd_device_t*)device;

   /* Which waits for the exchange */
   work_queue_free(&kd->worker);
   free_parts(&kd->exchange);
   common_http_request_free(&kd->exchange.http);
   free(kd);
}

ios_device_t *ios_kd_device_new(ios_kernel_t *kernel, const ios_device_t *time_device)
{
   static const ios_device_ops_t ops = {
      kd_destroy, NULL, NULL, NULL, NULL, NULL, NULL, kd_ioctl, NULL, kd_update, true
   };
   kd_device_t *const kd = (kd_device_t*)calloc(1, sizeof(*kd));

   if (!kd)
      return NULL;
   ios_device_init(&kd->base, &ops, kernel, "/dev/net/kd/request", IOS_DEVICE_STATIC);
   kd->time_device = time_device;
   kd_config_load(&kd->config, kernel->nand);
   kd_downloads_init(&kd->downloads, kernel->nand);
   kd_mails_init(&kd->mails, kernel->nand);
   kd->handles_mail  = !iosc_has_default_id(&kernel->iosc) && !kd->mails.is_disabled;
   kd->download_span = 2;
   kd->mail_span     = 1;
   kd->next_minute   = frame_clock_now() + FRAMES_PER_MINUTE;
   set_stat(kd, STAT_PERMISSIONS, 0xffffffff);
   common_http_request_init(&kd->exchange.http, 60 * 1000);
   retro_atomic_int_init(&kd->exchange.is_done, 0);
   work_queue_init(&kd->worker, 1);
   return &kd->base;
}
