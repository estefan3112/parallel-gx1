/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/DI/DiDevice.h"

#include <stdlib.h>

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/SessionSettings.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/ES/EsDevice.h"
#include "DiscIO/VolumeC.h"

/* The DI's registers */
#define DI_SR 0x0d806000u
#define DI_CVR 0x0d806004u
#define DI_CMDBUF0 0x0d806008u
#define DI_CMDBUF1 0x0d80600cu
#define DI_CMDBUF2 0x0d806010u
#define DI_MAR 0x0d806014u
#define DI_LENGTH 0x0d806018u
#define DI_CR 0x0d80601cu
#define DI_IMMBUF 0x0d806020u

#define HW_GPIO_OUT 0x0d8000e0u
#define HW_RESETS 0x0d800194u
#define HW_RESETS_DI (1u << 10) /* clear while it is held in reset */

/* The commands, which are IOCtls but where noted */
enum
{
   DVD_LOW_INQUIRY                      = 0x12,
   DVD_LOW_READ_DISK_ID                 = 0x70,
   DVD_LOW_READ                         = 0x71,
   DVD_LOW_WAIT_FOR_COVER_CLOSE         = 0x79,
   DVD_LOW_GET_COVER_REGISTER           = 0x7a, /* DVDLowPrepareCoverRegister */
   DVD_LOW_NOTIFY_RESET                 = 0x7e,
   DVD_LOW_SET_SPINUP_FLAG              = 0x7f,
   DVD_LOW_READ_DVD_PHYSICAL            = 0x80,
   DVD_LOW_READ_DVD_COPYRIGHT           = 0x81,
   DVD_LOW_READ_DVD_DISC_KEY            = 0x82,
   DVD_LOW_GET_LENGTH                   = 0x83,
   DVD_LOW_GET_IMM_BUF                  = 0x84, /* name unconfirmed */
   DVD_LOW_MASK_COVER_INTERRUPT         = 0x85,
   DVD_LOW_CLEAR_COVER_INTERRUPT        = 0x86,
   DVD_LOW_UNMASK_STATUS_INTERRUPTS     = 0x87, /* dummied out, the number a guess */
   DVD_LOW_GET_COVER_STATUS             = 0x88,
   DVD_LOW_UNMASK_COVER_INTERRUPT       = 0x89,
   DVD_LOW_RESET                        = 0x8a,
   DVD_LOW_OPEN_PARTITION               = 0x8b, /* an IOCtlV */
   DVD_LOW_CLOSE_PARTITION              = 0x8c,
   DVD_LOW_UNENCRYPTED_READ             = 0x8d,
   DVD_LOW_ENABLE_DVD_VIDEO             = 0x8e,
   /* IOCtlVs, the first three dummied out */
   DVD_LOW_GET_NO_DISC_PARTITION_PARAMS = 0x90,
   DVD_LOW_NO_DISC_OPEN_PARTITION       = 0x91,
   DVD_LOW_GET_NO_DISC_BUFFER_SIZES     = 0x92,
   DVD_LOW_OPEN_PARTITION_WITH_TICKET   = 0x93,
   DVD_LOW_OPEN_PARTITION_WITH_VIEW     = 0x94,
   DVD_LOW_GET_STATUS_REGISTER          = 0x95, /* DVDLowPrepareStatusRegister */
   DVD_LOW_GET_CONTROL_REGISTER         = 0x96, /* DVDLowPrepareControlRegister */
   DVD_LOW_REPORT_KEY                   = 0xa4,
   /* 0xa8 is not for the outside */
   DVD_LOW_SEEK                         = 0xab,
   DVD_LOW_READ_DVD                     = 0xd0,
   DVD_LOW_READ_DVD_CONFIG              = 0xd1,
   DVD_LOW_STOP_LASER                   = 0xd2,
   DVD_LOW_OFFSET                       = 0xd9,
   DVD_LOW_READ_DISK_BCA                = 0xda,
   DVD_LOW_REQUEST_DISC_STATUS          = 0xdb,
   DVD_LOW_REQUEST_RETRY_NUMBER         = 0xdc,
   DVD_LOW_SET_MAXIMUM_ROTATION         = 0xdd,
   DVD_LOW_SER_MEAS_CONTROL             = 0xdf,
   DVD_LOW_REQUEST_ERROR                = 0xe0,
   DVD_LOW_AUDIO_STREAM                 = 0xe1,
   DVD_LOW_REQUEST_AUDIO_STATUS         = 0xe2,
   DVD_LOW_STOP_MOTOR                   = 0xe3,
   DVD_LOW_AUDIO_BUFFER_CONFIG          = 0xe4
};

typedef enum di_result
{
   DI_PENDING        = 0, /* not a reply: it runs, and replies when it is done */
   DI_SUCCESS        = 1,
   DI_DRIVE_ERROR    = 2,
   DI_COVER_CLOSED   = 4,
   DI_READ_TIMED_OUT = 16,
   DI_SECURITY_ERROR = 32,
   DI_VERIFY_ERROR   = 64,
   DI_BAD_ARGUMENT   = 128
} di_result_t;

/* As savestates have it */
typedef struct di_command
{
   uint32_t request; /* its address */
   uint8_t copy_immbuf;
   uint8_t padding[3];
} di_command_t;

typedef struct di_device
{
   ios_device_t base;
   core_system_t *system;
   mmio_mapping_t *mmio;
   dvd_interface_t *dvd;

   /* One command runs at a time, and the others wait */
   bool has_command;
   di_command_t command;
   u32_deque_t waiting;

   uint64_t partition;
   bool has_initialized;
   uint32_t last_length;
} di_device_t;

static ct_event_type_t *s_event_finish_command;

/* The running IOS's, for the DVD interface */
static di_device_t *s_di;

static void write_register(di_device_t *di, uint32_t address, uint32_t value)
{
   mmio_write32(di->mmio, di->system, address, value);
}

static uint32_t read_register(di_device_t *di, uint32_t address)
{
   return mmio_read32(di->mmio, di->system, address);
}

static void reset_registers(di_device_t *di)
{
   /* Hardware writes back what it read to clear these two */
   dvdi_clear_interrupt(di->dvd, DVD_INTERRUPT_TRANSFER_COMPLETE);
   dvdi_clear_interrupt(di->dvd, DVD_INTERRUPT_ERROR);
   dvdi_set_interrupt_enabled(di->dvd, DVD_INTERRUPT_TRANSFER_COMPLETE, true);
   dvdi_set_interrupt_enabled(di->dvd, DVD_INTERRUPT_ERROR, true);
   dvdi_set_interrupt_enabled(di->dvd, DVD_INTERRUPT_COVER, false);
   di->partition = DISC_PARTITION_NONE;
}

/* As Nintendo's initDvdDriverStage2 at the first open or command, which can be seen in the
 * registers and so is not done sooner. On hardware the partition is closed before that, which
 * cannot be, and the registers are left alone while the drive is held in reset, which is not
 * emulated. */
static void initialize_once(di_device_t *di)
{
   if (di->has_initialized)
      return;
   reset_registers(di);
   di->has_initialized = true;
}

/* How a command goes on once its own registers are written */

static di_result_t reply_with(di_device_t *di, const ios_ioctl_request_t *request, uint32_t value)
{
   if (request->buffer_out_size < 4)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Output buffer is too small to contain result; returning security error");
      return DI_SECURITY_ERROR;
   }
   mem_write_u32(di->base.kernel->memory, value, request->buffer_out);
   return DI_SUCCESS;
}

static di_result_t start_dma(di_device_t *di, const ios_ioctl_request_t *request, uint32_t length)
{
   if (request->buffer_out_size < length)
   {
      /* On hardware the command is sent without the length and the address, and times out after 15
       * seconds */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Output buffer is too small for the result of the command (%u bytes given, needed at "
            "least %u); returning read timed out (immediately, instead of waiting)",
            (unsigned)request->buffer_out_size, (unsigned)length);
      return DI_READ_TIMED_OUT;
   }
   if ((length & 0x1f) || (request->buffer_out & 0x1f))
   {
      /* On hardware that mostly hangs */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Output buffer or length is incorrectly aligned (buffer %#010x, buffer length %x, "
            "command length %x)", (unsigned)request->buffer_out,
            (unsigned)request->buffer_out_size, (unsigned)length);
      return DI_BAD_ARGUMENT;
   }

   write_register(di, DI_MAR, request->buffer_out);
   di->last_length = length;
   write_register(di, DI_LENGTH, length);
   dvdi_execute_command(di->dvd, DVD_REPLY_IOS);
   return DI_PENDING;
}

/* What the drive replies ends up in DI_IMMBUF */
static di_result_t start_immediate(di_device_t *di)
{
   dvdi_execute_command(di->dvd, DVD_REPLY_IOS);
   return DI_PENDING;
}

/* The same, copied to the output */
static di_result_t start_immediate_to_buffer(di_device_t *di, const ios_ioctl_request_t *request)
{
   if (request->buffer_out_size < 4)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Output buffer size is too small for an immediate transfer (%u bytes, should be at "
            "least 4).  Performing transfer anyways.", (unsigned)request->buffer_out_size);
   di->command.copy_immbuf = 1;
   return start_immediate(di);
}

/* The commands with more to them */

static di_result_t read_partition(di_device_t *di, const ios_ioctl_request_t *request,
      uint32_t length, uint32_t position)
{
   if (di->partition == DISC_PARTITION_NONE)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Attempted to perform a decrypting read when no partition is open!");
      return DI_SECURITY_ERROR;
   }
   if (request->buffer_out_size < length)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Output buffer is too small for the result of the read (%u bytes given, needed at "
            "least %u); returning security error", (unsigned)request->buffer_out_size,
            (unsigned)length);
      return DI_SECURITY_ERROR;
   }
   di->last_length = position; /* a mistake of IOS's own */
   dvdi_perform_decrypting_read(di->dvd, position, length, request->buffer_out, di->partition,
         DVD_REPLY_IOS);
   return DI_PENDING;
}

static di_result_t read_unencrypted(di_device_t *di, const ios_ioctl_request_t *request,
      uint32_t length, uint32_t position)
{
   /* In quarters of an offset. The system area is all there is in older versions; newer ones have
    * the others to see what the drive does past the end of the disc, the Error #001 check. */
   static const struct
   {
      uint32_t start;
      uint32_t end;
      bool is_error_001_check;
   } ranges[] = {
      {0, 0x14000, false}, {0x460a0000, 0x460a0008, true}, {0x7ed40000, 0x7ed40008, true}
   };
   const uint32_t end = position + (length >> 2);
   unsigned i;

   for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
   {
      if (position < ranges[i].start || position > ranges[i].end || end < ranges[i].start
            || end > ranges[i].end)
         continue;
      write_register(di, DI_CMDBUF0, 0xa8000000u);
      write_register(di, DI_CMDBUF1, position);
      write_register(di, DI_CMDBUF2, length);
      if (!ranges[i].is_error_001_check || !config_get_bool(&SESSION_SHOULD_FAKE_ERROR_001))
         return start_dma(di, request, length);
      write_register(di, DI_MAR, request->buffer_out);
      di->last_length = length;
      write_register(di, DI_LENGTH, length);
      dvdi_force_out_of_bounds_read(di->dvd, DVD_REPLY_IOS);
      return DI_PENDING;
   }
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
         "DVDLowUnencryptedRead: trying to read from an illegal region!");
   return DI_SECURITY_ERROR;
}

static di_result_t reset_drive(di_device_t *di, bool spinup)
{
   /* The GPIO keeps it from spinning up. Syscall 0x4e. */
   const uint32_t gpio = read_register(di, HW_GPIO_OUT);
   write_register(di, HW_GPIO_OUT, spinup ? gpio & ~WII_GPIO_DI_SPIN : gpio | WII_GPIO_DI_SPIN);

   /* Syscalls 0x46, whether it is held in reset, which it hardly is here; 0x44, to do that; and
    * 0x45, to let go, for which IOS waits 12 us */
   if (read_register(di, HW_RESETS) & HW_RESETS_DI)
      write_register(di, HW_RESETS, read_register(di, HW_RESETS) & ~HW_RESETS_DI);
   write_register(di, HW_RESETS, read_register(di, HW_RESETS) | HW_RESETS_DI);
   reset_registers(di);
   return DI_SUCCESS;
}

static di_result_t start_command(di_device_t *di, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = di->base.kernel->memory;
   const uint32_t args                  = request->buffer_in;
   uint32_t words[4];
   uint8_t byte1;
   uint8_t byte2;

   if (request->buffer_in_size != 0x20)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "IOCtl: Received bad input buffer size %#04x, should be 0x20",
            (unsigned)request->buffer_in_size);
      return DI_SECURITY_ERROR;
   }
   words[0] = mem_read_u32(memory, args + 4);
   words[1] = mem_read_u32(memory, args + 8);
   words[2] = mem_read_u32(memory, args + 12);
   words[3] = mem_read_u32(memory, args + 16);
   /* Small arguments are the last bytes of words */
   byte1    = (uint8_t)words[0];
   byte2    = (uint8_t)words[1];
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
         "DVDLow command %#04x (%#x, %#x, %#x, %#x)", (unsigned)request->request,
         (unsigned)words[0], (unsigned)words[1], (unsigned)words[2], (unsigned)words[3]);

   /* DI_CMDBUF1 and 2 are left as they are for commands that do not set them */
   switch (request->request)
   {
      case DVD_LOW_INQUIRY:
         write_register(di, DI_CMDBUF0, 0x12000000u);
         write_register(di, DI_CMDBUF1, 0);
         return start_dma(di, request, 0x20);
      case DVD_LOW_READ_DISK_ID:
         /* On a Wii disc IOS reads the encryption info as well (0x44 bytes from 8), of which byte
          * 0x60 of the disc turns hashes off and 0x61 the encryption. That read would also keep
          * the audio stream from being set up. */
         write_register(di, DI_CMDBUF0, 0xa8000040u);
         write_register(di, DI_CMDBUF1, 0);
         write_register(di, DI_CMDBUF2, 0x20);
         return start_dma(di, request, 0x20);
      case DVD_LOW_READ:
         return read_partition(di, request, words[0], words[1]);
      case DVD_LOW_UNENCRYPTED_READ:
         return read_unencrypted(di, request, words[0], words[1]);

      case DVD_LOW_WAIT_FOR_COVER_CLOSE:
         /* This would not reply for a long time: as if the cover was closed at once */
         return DI_COVER_CLOSED;
      case DVD_LOW_GET_COVER_STATUS:
         return reply_with(di, request, dvdi_is_disc_inside(di->dvd) ? 2 : 1);
      case DVD_LOW_GET_COVER_REGISTER:
         return reply_with(di, request, read_register(di, DI_CVR));
      case DVD_LOW_GET_STATUS_REGISTER:
         return reply_with(di, request, read_register(di, DI_SR));
      case DVD_LOW_GET_CONTROL_REGISTER:
         return reply_with(di, request, read_register(di, DI_CR));
      case DVD_LOW_GET_IMM_BUF:
         return reply_with(di, request, read_register(di, DI_IMMBUF));
      case DVD_LOW_GET_LENGTH:
         return reply_with(di, request, di->last_length);

      case DVD_LOW_MASK_COVER_INTERRUPT:
         dvdi_set_interrupt_enabled(di->dvd, DVD_INTERRUPT_COVER, false);
         return DI_SUCCESS;
      case DVD_LOW_UNMASK_COVER_INTERRUPT:
         dvdi_set_interrupt_enabled(di->dvd, DVD_INTERRUPT_COVER, true);
         return DI_SUCCESS;
      case DVD_LOW_CLEAR_COVER_INTERRUPT:
         dvdi_clear_interrupt(di->dvd, DVD_INTERRUPT_COVER);
         return DI_SUCCESS;
      case DVD_LOW_UNMASK_STATUS_INTERRUPTS:
         return DI_SUCCESS;

      case DVD_LOW_NOTIFY_RESET:
         reset_registers(di);
         return DI_SUCCESS;
      case DVD_LOW_RESET:
         return reset_drive(di, words[0] != 0);
      case DVD_LOW_CLOSE_PARTITION:
         di->partition = DISC_PARTITION_NONE;
         return DI_SUCCESS;

      case DVD_LOW_READ_DVD_PHYSICAL:
      case DVD_LOW_READ_DVD_COPYRIGHT:
      case DVD_LOW_READ_DVD_DISC_KEY:
         write_register(di, DI_CMDBUF0, 0xad000000u
               | ((request->request - DVD_LOW_READ_DVD_PHYSICAL) << 16) | ((uint32_t)byte1 << 8));
         write_register(di, DI_CMDBUF1, 0);
         write_register(di, DI_CMDBUF2, 0);
         if (request->request == DVD_LOW_READ_DVD_COPYRIGHT)
            return start_immediate_to_buffer(di, request);
         return start_dma(di, request, 0x800);
      case DVD_LOW_READ_DVD:
         write_register(di, DI_CMDBUF0,
               0xd0000000u | ((uint32_t)(byte1 & 1) << 7) | ((uint32_t)(byte2 & 1) << 6));
         write_register(di, DI_CMDBUF1, words[3] & 0xffffff);
         write_register(di, DI_CMDBUF2, words[2] & 0xffffff);
         return start_dma(di, request, 0x800 * words[2]);
      case DVD_LOW_READ_DVD_CONFIG:
         write_register(di, DI_CMDBUF0, 0xd1000000u | ((uint32_t)(byte1 & 1) << 16) | byte2);
         write_register(di, DI_CMDBUF1, words[2] & 0xffffff);
         write_register(di, DI_CMDBUF2, 0);
         return start_immediate_to_buffer(di, request);
      case DVD_LOW_READ_DISK_BCA:
         write_register(di, DI_CMDBUF0, 0xda000000u);
         return start_dma(di, request, 0x40);
      case DVD_LOW_REPORT_KEY:
         write_register(di, DI_CMDBUF0, 0xa4000000u | ((uint32_t)byte1 << 16));
         write_register(di, DI_CMDBUF1, words[1] & 0xffffff);
         write_register(di, DI_CMDBUF2, 0);
         return start_dma(di, request, 0x20);

      case DVD_LOW_SEEK:
         /* The position is not translated for the partition */
         write_register(di, DI_CMDBUF0, 0xab000000u);
         write_register(di, DI_CMDBUF1, words[0]);
         return start_immediate(di);
      case DVD_LOW_OFFSET:
         write_register(di, DI_CMDBUF0, 0xd9000000u | ((uint32_t)(byte1 & 1) << 16));
         write_register(di, DI_CMDBUF1, words[1]);
         return start_immediate_to_buffer(di, request);
      case DVD_LOW_STOP_LASER:
      case DVD_LOW_REQUEST_DISC_STATUS:
      case DVD_LOW_REQUEST_RETRY_NUMBER:
      case DVD_LOW_REQUEST_ERROR:
         write_register(di, DI_CMDBUF0, request->request << 24);
         return start_immediate_to_buffer(di, request);
      case DVD_LOW_SET_MAXIMUM_ROTATION:
         write_register(di, DI_CMDBUF0, 0xdd000000u | ((uint32_t)(byte1 & 3) << 16));
         return start_immediate(di);
      case DVD_LOW_SER_MEAS_CONTROL:
         write_register(di, DI_CMDBUF0,
               0xdf000000u | ((uint32_t)(byte1 & 1) << 17) | ((uint32_t)(byte2 & 1) << 16));
         return start_dma(di, request, 0x20);
      case DVD_LOW_STOP_MOTOR:
         /* Whether it ejects the disc, and whether it stays stopped */
         write_register(di, DI_CMDBUF0,
               0xe3000000u | ((uint32_t)(byte1 & 1) << 17) | ((uint32_t)(byte2 & 1) << 20));
         write_register(di, DI_CMDBUF1, 0);
         return start_immediate_to_buffer(di, request);

      case DVD_LOW_AUDIO_STREAM:
         write_register(di, DI_CMDBUF0, 0xe1000000u | ((uint32_t)(byte1 & 3) << 16));
         write_register(di, DI_CMDBUF1, words[2]);
         write_register(di, DI_CMDBUF2, words[1]);
         return start_immediate(di);
      case DVD_LOW_REQUEST_AUDIO_STATUS:
         write_register(di, DI_CMDBUF0, 0xe2000000u | ((uint32_t)(byte1 & 3) << 16));
         write_register(di, DI_CMDBUF1, 0);
         /* The status is not copied, for which DVDLowGetImmBuf is needed */
         return start_immediate(di);
      case DVD_LOW_AUDIO_BUFFER_CONFIG:
         write_register(di, DI_CMDBUF0,
               0xe4000000u | ((uint32_t)(byte1 & 1) << 16) | (byte2 & 0xf));
         write_register(di, DI_CMDBUF1, 0);
         /* This one is copied, but the drive has no reply, so it is one from before */
         return start_immediate_to_buffer(di, request);

      case DVD_LOW_SET_SPINUP_FLAG:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
               "DVDLowSetSpinupFlag - not a valid command, rejecting");
         return DI_BAD_ARGUMENT;
      default:
         /* DVDLowEnableDvdVideo, and those that are IOCtlVs: some of them would work this way on
          * hardware, but games are not likely to use that */
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
               "Rejecting ioctl %#04x", (unsigned)request->request);
         return DI_SECURITY_ERROR;
   }
}

/* The queue */

static void start_next_command(di_device_t *di)
{
   ios_kernel_t *const kernel = di->base.kernel;
   ios_ioctl_request_t request;
   di_result_t result;

   if (u32_deque_empty(&di->waiting))
      return;
   di->command.request     = *u32_deque_front(&di->waiting);
   di->command.copy_immbuf = 0;
   di->has_command         = true;
   u32_deque_pop_front(&di->waiting);

   request = ios_ioctl_request_at(kernel->memory, di->command.request);
   result  = start_command(di, &request);
   if (result != DI_PENDING)
      ct_schedule_event(kernel->timing, IPC_OVERHEAD_TICKS, s_event_finish_command,
            (uint64_t)result, CT_FROM_CPU);
}

static void finish_command(di_device_t *di, di_result_t result)
{
   ios_kernel_t *kernel;
   ios_ioctl_request_t request;

   if (!di || !di->has_command)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            di ? "/dev/di: There is no command to finish!"
               : "/dev/di: The drive finished a command when there is no device!");
      return;
   }
   kernel  = di->base.kernel;
   request = ios_ioctl_request_at(kernel->memory, di->command.request);
   if (di->command.copy_immbuf)
      mem_write_u32(kernel->memory, read_register(di, DI_IMMBUF), request.buffer_out);
   ios_kernel_reply(kernel, &request.base, (int32_t)result);
   di->has_command = false;
   start_next_command(di);
}

static void finish_command_event(core_system_t *system, uint64_t result, int64_t cycles_late)
{
   (void)system;
   (void)cycles_late;
   finish_command(s_di, (di_result_t)result);
}

void ios_di_register_events(core_timing_t *timing)
{
   s_event_finish_command = ct_register_event(timing, "FinishDICommand", finish_command_event);
}

void ios_di_finish_command(dvd_interrupt_t interrupt)
{
   finish_command(s_di,
         interrupt == DVD_INTERRUPT_TRANSFER_COMPLETE ? DI_SUCCESS : DI_DRIVE_ERROR);
}

uint64_t ios_di_current_partition(void)
{
   return s_di ? s_di->partition : DISC_PARTITION_NONE;
}

void ios_di_set_partition(uint64_t partition)
{
   if (!s_di)
      return;
   initialize_once(s_di);
   s_di->partition = partition;
}

/* The device */

static void check_command_byte(const memory_manager_t *memory, uint32_t request, uint32_t address)
{
   /* The command is in the input as well, where nothing looks at it */
   const uint8_t command = mem_read_u8(memory, address);
   if (request != command)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "Received conflicting commands: request %#04x, buffer %#04x.  Using the request's.",
            (unsigned)request, (unsigned)command);
}

static ios_reply_t di_device_open(ios_device_t *device, const ios_open_request_t *request)
{
   (void)request;
   initialize_once((di_device_t*)device);
   return ios_device_open(device);
}

static ios_reply_t di_device_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   di_device_t *const di = (di_device_t*)device;

   initialize_once(di);
   check_command_byte(device->kernel->memory, request->request, request->buffer_in);

   /* The DVD interface runs most of these, which takes its time and is one at a time, so each is
    * replied to when it is done */
   u32_deque_push_back_growing(&di->waiting, &request->base.address);
   if (!di->has_command)
      start_next_command(di);
   return ios_reply_none();
}

static di_result_t open_partition(di_device_t *di, const ios_ioctlv_request_t *request)
{
   ios_kernel_t *const kernel = di->base.kernel;
   dvd_thread_t *const drive  = core_system_dvd_thread(di->system);
   const es_blob_t *tmd;

   if (request->num_in != 3 || request->num_io != 2)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "DVDLowOpenPartition: bad vector count %u in/%u out", (unsigned)request->num_in,
            (unsigned)request->num_io);
      return DI_BAD_ARGUMENT;
   }
   if (request->in_vectors[1].address || request->in_vectors[2].address)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "DVDLowOpenPartition: ignoring the ticket and the certificates given");
   if (!dvdt_has_disc(drive))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "DVDLowOpenPartition: there is no disc");
      return DI_DRIVE_ERROR;
   }

   di->partition =
         (uint64_t)mem_read_u32(kernel->memory, request->in_vectors[0].address + 4) << 2;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
         "DVDLowOpenPartition: partition at %#x * 4", (unsigned)(di->partition >> 2));

   tmd = dvdt_tmd(drive, di->partition);
   mem_copy_to_emu(kernel->memory, request->io_vectors[0].address, tmd->bytes, tmd->size);
   mem_write_u32(kernel->memory,
         (uint32_t)ios_es_verify_disc(kernel, tmd, dvdt_ticket(drive, di->partition)),
         request->io_vectors[1].address);
   return DI_SUCCESS;
}

/* These do not wait for IOCtls that run, as they do not go to the drive */
static ios_reply_t di_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   di_device_t *const di = (di_device_t*)device;

   initialize_once(di);
   if (request->in_vectors[0].size != 0x20)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
            "IOCtlV: Received bad input buffer size %#04x, should be 0x20",
            (unsigned)request->in_vectors[0].size);
      return ios_reply(DI_BAD_ARGUMENT);
   }
   check_command_byte(device->kernel->memory, request->request, request->in_vectors[0].address);

   switch (request->request)
   {
      case DVD_LOW_OPEN_PARTITION:
         return ios_reply(open_partition(di, request));
      case DVD_LOW_OPEN_PARTITION_WITH_TICKET:
      case DVD_LOW_OPEN_PARTITION_WITH_VIEW:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_DI, __FILE__, __LINE__,
               "DVDLowOpenPartitionWithTmdAndTicket(View) - not implemented");
         break;
      default:
         /* DVDLowGetNoDiscOpenPartitionParams, DVDLowNoDiscOpenPartition and
          * DVDLowGetNoDiscBufferSizes as well */
         ios_ioctlv_dump_unknown(request, device->kernel->memory, device->name, COMMON_LOG_IOS_DI,
               COMMON_LOG_LERROR);
         break;
   }
   return ios_reply(DI_BAD_ARGUMENT);
}

static void di_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   di_device_t *const di = (di_device_t*)device;

   ios_device_do_state(device, p);
   DO_RETRO_DEQUE(p, u32_deque, &di->waiting);
   pointer_wrap_do_bool(p, &di->has_command);
   if (di->has_command)
      POINTER_WRAP_DO(p, di->command);
   POINTER_WRAP_DO(p, di->partition);
   pointer_wrap_do_bool(p, &di->has_initialized);
   POINTER_WRAP_DO(p, di->last_length);
}

static void di_device_destroy(ios_device_t *device)
{
   di_device_t *const di = (di_device_t*)device;
   if (s_di == di)
      s_di = NULL;
   u32_deque_free(&di->waiting);
   free(di);
}

ios_device_t *ios_di_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      di_device_destroy, di_device_do_state, di_device_open, NULL, NULL, NULL, NULL,
      di_device_ioctl, di_device_ioctlv, NULL, false
   };
   di_device_t *const di = (di_device_t*)calloc(1, sizeof(*di));

   if (!di)
      return NULL;
   ios_device_init(&di->base, &ops, kernel, "/dev/di", IOS_DEVICE_STATIC);
   di->system    = kernel->system;
   di->mmio      = mem_mmio(kernel->memory);
   di->dvd       = core_system_dvd_interface(kernel->system);
   di->partition = DISC_PARTITION_NONE;
   u32_deque_init(&di->waiting, 16);
   s_di          = di;
   return &di->base;
}
