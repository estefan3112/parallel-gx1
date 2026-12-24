/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/SDIO/SdioDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/SDCardUtil.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/VersionInfo.h"

/* The host controller's registers that do something */
#define HCR_CLOCKCONTROL 0x2c
#define HCR_SOFTWARERESET 0x2f
#define NUM_HCRS 0x80

/* The device's commands: IOCtls, the fifth of which is an IOCtlV as well */
enum
{
   SDIO_WRITEHCR  = 0x01,
   SDIO_READHCR   = 0x02,
   SDIO_RESETCARD = 0x04,
   SDIO_SETCLK    = 0x06,
   SDIO_SENDCMD   = 0x07,
   SDIO_GETSTATUS = 0x0b,
   SDIO_GETOCR    = 0x0c
};

/* The card's commands */
enum
{
   SD_GO_IDLE_STATE        = 0x00,
   SD_ALL_SEND_CID         = 0x02,
   SD_SEND_RELATIVE_ADDR   = 0x03,
   SD_ACMD_SETBUSWIDTH     = 0x06,
   SD_SELECT_CARD          = 0x07,
   SD_SEND_IF_COND         = 0x08,
   SD_SEND_CSD             = 0x09,
   SD_SEND_CID             = 0x0a,
   SD_SET_BLOCKLEN         = 0x10,
   SD_READ_MULTIPLE_BLOCK  = 0x12,
   SD_WRITE_MULTIPLE_BLOCK = 0x19,
   SD_ACMD_SENDOPCOND      = 0x29,
   SD_APP_CMD_NEXT         = 0x37,
   /* IOS's own */
   SD_EVENT_REGISTER       = 0x40,
   SD_EVENT_UNREGISTER     = 0x41
};

#define SD_EVENT_INSERT 1u
#define SD_EVENT_REMOVE 2u
#define SD_EVENT_INVALID 0xc210000u /* to one that is unregistered */

#define SD_OK 0
#define SD_FAIL 1
#define SD_LOCKED -10
#define SD_EVENT_WAITS -9 /* not a reply: that comes with the event */

/* The card's status */
#define CARD_NOT_EXIST 0u
#define CARD_INSERTED 0x1u
#define CARD_LOCKED 0x4u
#define CARD_INITIALIZED 0x10000u
#define CARD_SDHC 0x100000u

/* The request that waits for an event in a savestate, with the bus width, which is 0 to 3: its
 * address, that of a cache line, and these. States without any have none waiting. */
#define SD_STATE_BUS_WIDTH 0x03u
#define SD_STATE_EVENT_INSERT 0x04u
#define SD_STATE_EVENT_REMOVE 0x08u
#define SD_STATE_EVENT_OTHER 0x0cu
#define SD_STATE_ADDRESS 0xffffffe0u

/* In savestates */
#define SD_PROTOCOL_V1 0u
#define SD_PROTOCOL_V2 1u

/* The largest card that is not an SDHC one */
#define SDSC_MAX_SIZE UINT64_C(0x80000000)

#define SD_BLOCK_SIZE 512

typedef struct sdio_device
{
   ios_device_t base;

   /* The address of the request that waits for an event, 0 for none: it stays in memory until it
    * is replied to */
   uint32_t event_request;
   uint32_t event_type; /* SD_EVENT_* */

   uint32_t status; /* CARD_* */
   uint32_t protocol;
   /* Whether this IOS sets up SDHC cards itself; software has to for others */
   bool sdhc_supported;
   uint32_t block_length;
   uint32_t bus_width;
   uint32_t registers[NUM_HCRS];

   RFILE *card; /* NULL when it is closed or there is no image */
   size_t config_callback;
   bool inserted;
} sdio_device_t;

/* Replies to the request that waits for the card to be inserted or removed when it is */
static void notify_event(sdio_device_t *sd)
{
   if (!sd->event_request
         || sd->event_type != (sd->inserted ? SD_EVENT_INSERT : SD_EVENT_REMOVE))
      return;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
         "Notifying PPC of SD card %s", sd->inserted ? "insertion" : "removal");
   ios_kernel_reply_at(sd->base.kernel, sd->event_request, (int32_t)sd->event_type, CT_FROM_CPU);
   sd->event_request = 0;
}

static void config_changed(void *user)
{
   sdio_device_t *const sd = (sdio_device_t*)user;
   const bool inserted     = config_get_bool(&MAIN_WII_SD_CARD);
   if (sd->inserted != inserted)
   {
      sd->inserted = inserted;
      notify_event(sd);
   }
}

static void open_card(sdio_device_t *sd)
{
   const char *const path = common_file_user_path(F_WIISDCARDIMAGE_IDX);

   rfile_close(sd->card);
   sd->card = rfile_open(path, "r+b");
   if (sd->card)
      return;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
         "Failed to open SD Card image, trying to create a new 128 MB image...");
   if (common_sd_card_create(128, path))
      sd->card = rfile_open(path, "r+b");
   if (!sd->card)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "Could not open SD Card image or create a new one, are you running from a read-only "
            "directory?");
}

static void init_sdhc(sdio_device_t *sd)
{
   sd->protocol = SD_PROTOCOL_V2;
   sd->status  |= CARD_INITIALIZED;
}

/* The operating condition register */
static uint32_t card_ocr(const sdio_device_t *sd)
{
   uint32_t ocr = 0x00ff8000;
   if (sd->status & CARD_INITIALIZED)
      ocr |= 0x80000000u;
   if (sd->status & CARD_SDHC)
      ocr |= 0x40000000u;
   return ocr;
}

/* The card specific data, as IOS gives it: shifted right by a byte, it seems, and without the CRC,
 * which nothing looks at. What is in it but for the size:
 *
 *                      v1                            v2
 * TAAC                 8.0 * 10 ms                   1.0 * 1 ms
 * NSAC                 0                             0
 * TRAN_SPEED           2.5 * 10 Mbit/s               5.0 * 10 Mbit/s
 * CCC                  010110110101                  010111110101
 * READ_BL_PARTIAL      1                             0
 * VDD_x_CURR_MIN/MAX   100 mA                        -
 * ERASE_BLK_EN         1 (512 bytes)                 1
 * SECTOR_SIZE          128 write blocks              128
 * R2W_FACTOR           1 (writes at half the speed)  2 (at a quarter)
 * WRITE_BL_LEN         READ_BL_LEN                   9 (512 bytes)
 * COPY                 1                             0
 *
 * and no block misalignment, driver stage register, write protection or file format. */
static void card_csd_v1(const sdio_device_t *sd, uint32_t *csd)
{
   uint64_t size        = rfile_size(sd->card);
   /* 512 bytes a sector. A 2 GB card should only ever need 10. */
   uint32_t read_bl_len = 9;
   uint32_t c_size_mult = 0;
   bool is_odd          = false;
   uint32_t c_size;

   /* size = (c_size + 1) * (1 << (2 + c_size_mult + read_bl_len)) */
   while (size > 4096)
   {
      is_odd |= (size & 1) != 0;
      size  >>= 1;
      if (++c_size_mult > 7 + 2 + read_bl_len && ++read_bl_len > 15)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
               "SD Card is too big!");
         size        = 4096;
         c_size_mult = 7 + 2 + read_bl_len;
      }
   }
   c_size_mult -= 2 + read_bl_len;
   c_size       = (uint32_t)(size - 1);
   if (is_odd)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "SD Card size is invalid");

   csd[0] = 0x000007f0u;
   csd[1] = 0x035b5080u | (read_bl_len << 8) | (c_size >> 10);
   csd[2] = 0x003ffc7fu | (c_size << 22) | (c_size_mult << 7);
   csd[3] = 0x80040040u | (read_bl_len << 18);
}

static void card_csd_v2(const sdio_device_t *sd, uint32_t *csd)
{
   const uint64_t size   = rfile_size(sd->card);
   const uint32_t c_size = (uint32_t)(size / (512 * 1024) - 1);

   if (size % (512 * 1024))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "SDHC Card size cannot be divided by 1024 * 512");
   csd[0] = 0x00400e00u;
   csd[1] = 0x5a5f5900u;
   csd[2] = 0x0000007fu | (c_size << 8);
   csd[3] = 0x800a4000u;
}

/* A response of four words, the last first */
static void write_long_response(memory_manager_t *memory, uint32_t address, const uint32_t *words)
{
   int i;
   for (i = 0; i < 4; i++)
      mem_write_u32(memory, words[i], address + 12 - (uint32_t)i * 4);
}

static bool seek_card(sdio_device_t *sd, uint32_t position)
{
   /* In bytes, or in blocks for an SDHC card */
   const uint64_t offset =
         (sd->status & CARD_SDHC) ? (uint64_t)position * SD_BLOCK_SIZE : position;
   if (rfile_seek(sd->card, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START))
      return true;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__, "Seek failed");
   return false;
}

/* Blocks go from the image straight to emulated memory and back, all or none of them */
static int32_t read_card(sdio_device_t *sd, uint32_t position, uint32_t address, uint32_t size)
{
   uint8_t *const data = mem_get_pointer_for_range(sd->base.kernel->memory, address, size);
   if (seek_card(sd, position) && data && rfile_read(sd->card, data, size))
      return SD_OK;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__, "Read Failed");
   return SD_FAIL;
}

static int32_t write_card(sdio_device_t *sd, uint32_t position, uint32_t address, uint32_t size)
{
   const uint8_t *const data = mem_get_pointer_for_range(sd->base.kernel->memory, address, size);
   if (!config_get_bool(&MAIN_ALLOW_SD_WRITES))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "Write attempted while locked.");
      return SD_LOCKED;
   }
   if (seek_card(sd, position) && data && rfile_write(sd->card, data, size))
      return SD_OK;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__, "Write Failed");
   return SD_FAIL;
}

/* A command to the card, from the request at that address. in has 9 words: the command, its type,
 * its response's, its argument, how many blocks of what size, where they are in memory, whether by
 * DMA and nothing. The response goes to out. */
static int32_t send_command(sdio_device_t *sd, uint32_t request, uint32_t in, uint32_t out)
{
   static const uint32_t cid[4]   = {0x00d0444f, 0x4c504849, 0x4e430403, 0xac68006b};
   ios_kernel_t *const kernel     = sd->base.kernel;
   memory_manager_t *const memory = kernel->memory;
   const uint32_t command         = mem_read_u32(memory, in);
   const uint32_t arg             = mem_read_u32(memory, in + 12);
   const uint32_t blocks          = mem_read_u32(memory, in + 16);
   const uint32_t block_size      = mem_read_u32(memory, in + 20);
   const uint32_t address         = mem_read_u32(memory, in + 24);
   int32_t ret                    = SD_OK;
   uint32_t csd[4];

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
         "SD command %#x: %#010x, %u blocks of %u at %#010x", (unsigned)command, (unsigned)arg,
         (unsigned)blocks, (unsigned)block_size, (unsigned)address);
   switch (command)
   {
      case SD_GO_IDLE_STATE:
         mem_write_u32(memory, 0x00, out);
         break;
      case SD_SEND_RELATIVE_ADDR:
         /* Any would do */
         mem_write_u32(memory, 0x9f62, out);
         break;
      case SD_SELECT_CARD:
         /* Deselected when there is no relative address */
         mem_write_u32(memory, (arg >> 16) ? 0x700 : 0x900, out);
         break;
      case SD_SEND_IF_COND:
         /* The voltage and the check pattern back, by which software knows version 2 */
         init_sdhc(sd);
         mem_write_u32(memory, arg, out);
         break;
      case SD_SEND_CSD:
         if (sd->protocol == SD_PROTOCOL_V1)
            card_csd_v1(sd, csd);
         else
            card_csd_v2(sd, csd);
         write_long_response(memory, out, csd);
         break;
      case SD_ALL_SEND_CID:
      case SD_SEND_CID:
         write_long_response(memory, out, cid);
         break;
      case SD_SET_BLOCKLEN:
         sd->block_length = arg;
         mem_write_u32(memory, 0x900, out);
         break;
      case SD_APP_CMD_NEXT:
         /* The next is an ACMD */
         mem_write_u32(memory, 0x920, out);
         break;
      case SD_ACMD_SETBUSWIDTH:
         /* 0 for 1 bit, 2 for 4 */
         sd->bus_width = arg & 3;
         mem_write_u32(memory, 0x920, out);
         break;
      case SD_ACMD_SENDOPCOND:
         mem_write_u32(memory, card_ocr(sd), out);
         break;
      case SD_READ_MULTIPLE_BLOCK:
         ret = read_card(sd, arg, address, blocks * block_size);
         mem_write_u32(memory, 0x900, out);
         break;
      case SD_WRITE_MULTIPLE_BLOCK:
         ret = write_card(sd, arg, address, blocks * block_size);
         mem_write_u32(memory, 0x900, out);
         break;
      case SD_EVENT_REGISTER:
         sd->event_type    = arg;
         sd->event_request = request;
         return SD_EVENT_WAITS;
      case SD_EVENT_UNREGISTER:
         if (!sd->event_request)
            return IPC_EINVAL;
         ios_kernel_reply_at(kernel, sd->event_request, SD_EVENT_INVALID, CT_FROM_CPU);
         sd->event_request = 0;
         break;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
               "Unknown SD command %#010x", (unsigned)command);
         break;
   }
   return ret;
}

static void write_register(sdio_device_t *sd, uint32_t index, uint32_t value)
{
   if (index >= NUM_HCRS)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "IOCTL_WRITEHCR out of range");
      return;
   }
   /* A clock that is turned on is stable, and a reset is done at once */
   if (index == HCR_CLOCKCONTROL && (value & 1))
      value |= 2;
   else if (index == HCR_SOFTWARERESET)
      value = 0;
   sd->registers[index] = value;
}

/* What the card is, whether or not it is inserted, is kept in sd->status */
static uint32_t card_status(sdio_device_t *sd)
{
   if (rfile_size(sd->card) <= SDSC_MAX_SIZE)
      /* As IOS sets up the card itself */
      sd->status |= CARD_INITIALIZED;
   else
   {
      if (sd->sdhc_supported)
         init_sdhc(sd);
      sd->status |= CARD_SDHC;
   }
   if (!config_get_bool(&MAIN_WII_SD_CARD))
      return CARD_NOT_EXIST;
   return sd->status | CARD_INSERTED | (config_get_bool(&MAIN_ALLOW_SD_WRITES) ? 0 : CARD_LOCKED);
}

static ios_reply_t sdio_device_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   sdio_device_t *const sd        = (sdio_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   const uint32_t in              = request->buffer_in;
   const uint32_t out             = request->buffer_out;
   uint32_t index;

   mem_memset(memory, out, 0, request->buffer_out_size);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_SD, __FILE__, __LINE__, "IOCtl %#x",
         (unsigned)request->request);
   switch (request->request)
   {
      case SDIO_WRITEHCR:
         index = mem_read_u32(memory, in);
         write_register(sd, index, mem_read_u32(memory, in + 16));
         break;
      case SDIO_READHCR:
         index = mem_read_u32(memory, in);
         if (index < NUM_HCRS)
            mem_write_u32(memory, sd->registers[index], out);
         else
            common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
                  "IOCTL_READHCR out of range");
         break;
      case SDIO_RESETCARD:
         /* The card's relative address, and 16 zeroes for success */
         mem_write_u32(memory, sd->status, out);
         break;
      case SDIO_SETCLK:
         /* Half of the clock's divisor, a power of 2 or 0, which libogc always has as 1 */
         break;
      case SDIO_SENDCMD:
         if (send_command(sd, request->base.address, in, out) == SD_EVENT_WAITS)
         {
            /* It can have happened already */
            notify_event(sd);
            return ios_reply_none();
         }
         break;
      case SDIO_GETSTATUS:
         mem_write_u32(memory, card_status(sd), out);
         break;
      case SDIO_GETOCR:
         mem_write_u32(memory, card_ocr(sd), out);
         break;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
               "Unknown SD IOCtl command (%#010x)", (unsigned)request->request);
         break;
   }
   return ios_reply(IPC_SUCCESS);
}

static ios_reply_t sdio_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   if (request->request != SDIO_SENDCMD)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_SD, __FILE__, __LINE__,
            "Unknown SD IOCtlV command %#010x", (unsigned)request->request);
      return ios_reply(IPC_SUCCESS);
   }
   mem_memset(device->kernel->memory, request->io_vectors[0].address, 0,
         request->io_vectors[0].size);
   return ios_reply(send_command((sdio_device_t*)device, request->base.address,
         request->in_vectors[0].address, request->io_vectors[0].address));
}

static ios_reply_t sdio_device_open(ios_device_t *device, const ios_open_request_t *request)
{
   sdio_device_t *const sd = (sdio_device_t*)device;
   (void)request;
   open_card(sd);
   memset(sd->registers, 0, sizeof(sd->registers));
   return ios_device_open(device);
}

static ios_reply_t sdio_device_close(ios_device_t *device, uint32_t fd)
{
   sdio_device_t *const sd = (sdio_device_t*)device;
   (void)fd;
   rfile_close(sd->card);
   sd->card         = NULL;
   sd->block_length = 0;
   sd->bus_width    = 0;
   return ios_device_close(device);
}

static uint32_t event_to_state(const sdio_device_t *sd)
{
   if (!sd->event_request || (sd->event_request & ~SD_STATE_ADDRESS))
      return 0;
   return sd->event_request
         | (sd->event_type == SD_EVENT_INSERT   ? SD_STATE_EVENT_INSERT
            : sd->event_type == SD_EVENT_REMOVE ? SD_STATE_EVENT_REMOVE
                                                : SD_STATE_EVENT_OTHER);
}

static void event_from_state(sdio_device_t *sd, uint32_t state)
{
   const uint32_t kind = state & SD_STATE_EVENT_OTHER;
   sd->event_request   = kind ? state & SD_STATE_ADDRESS : 0;
   sd->event_type      = kind == SD_STATE_EVENT_INSERT ? SD_EVENT_INSERT
         : kind == SD_STATE_EVENT_REMOVE               ? SD_EVENT_REMOVE
                                                       : SD_EVENT_INVALID;
}

static void sdio_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   sdio_device_t *const sd = (sdio_device_t*)device;
   uint32_t width_and_event = sd->bus_width | event_to_state(sd);

   ios_device_do_state(device, p);
   if (pointer_wrap_is_read(p))
      open_card(sd);
   POINTER_WRAP_DO(p, sd->status);
   POINTER_WRAP_DO(p, sd->block_length);
   POINTER_WRAP_DO(p, width_and_event);
   if (pointer_wrap_is_read(p))
   {
      sd->bus_width = width_and_event & SD_STATE_BUS_WIDTH;
      event_from_state(sd, width_and_event);
   }
   POINTER_WRAP_DO(p, sd->registers);
   POINTER_WRAP_DO(p, sd->protocol);
   pointer_wrap_do_bool(p, &sd->sdhc_supported);
}

static void sdio_device_destroy(ios_device_t *device)
{
   sdio_device_t *const sd = (sdio_device_t*)device;
   cpu_config_remove_callback(sd->config_callback);
   rfile_close(sd->card);
   free(sd);
}

ios_device_t *ios_sdio_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      sdio_device_destroy, sdio_device_do_state, sdio_device_open, sdio_device_close, NULL, NULL,
      NULL, sdio_device_ioctl, sdio_device_ioctlv, NULL, false
   };
   sdio_device_t *const sd = (sdio_device_t*)calloc(1, sizeof(*sd));

   if (!sd)
      return NULL;
   ios_device_init(&sd->base, &ops, kernel, "/dev/sdio/slot0", IOS_DEVICE_STATIC);
   sd->event_type      = SD_EVENT_INVALID;
   sd->sdhc_supported  = (ios_version_features(ios_kernel_version(kernel)) & IOS_FEATURE_SDV2) != 0;
   sd->config_callback = cpu_config_add_callback(config_changed, sd);
   sd->inserted        = config_get_bool(&MAIN_WII_SD_CARD);
   return &sd->base;
}
