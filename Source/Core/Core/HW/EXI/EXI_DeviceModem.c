/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/BBA/TAPServerConnection.h" /* first, for Winsock's sake */
#include "Core/HW/EXI/EXI_DeviceModem.h"

#include <stdlib.h>
#include <string.h>

#include <retro_spsc.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/MemmapC.h"

#define MODEM_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__

#define MODEM_ID 0x02020000u

/* The largest frame the line has */
#define MODEM_RECV_SIZE 0x800u
/* A ring this size holds dozens of frames; the program drains it long before then */
#define MODEM_RECEIVE_RING_SIZE (256 * 1024)
/* The AT buffers' sizes are read back through 8-bit registers */
#define MODEM_AT_BUFFER_SIZE 0x100u
/* Holds the unsent part of the outgoing HDLC stream; a frame is far smaller */
#define MODEM_SEND_BUFFER_SIZE 0x10000u

/* The names here are based on reverse-engineering of PSO and not on any documentation of the GC
 * modem or its chipset. If official documentation is found, any names in there probably will not
 * match these names. */

/* In MODEM_INTERRUPT_MASK and MODEM_PENDING_INTERRUPTS */
#define MODEM_INT_AT_REPLY 0x02
#define MODEM_INT_SEND_BELOW_THRESHOLD 0x10
#define MODEM_INT_RECEIVE_ABOVE_THRESHOLD 0x20
#define MODEM_INT_RECEIVE_NOT_EMPTY 0x40

/* The registers. The threshold of what is sent, at 0x0e, is not looked at. */
#define MODEM_DEVICE_TYPE 0x00
#define MODEM_INTERRUPT_MASK 0x01
#define MODEM_PENDING_INTERRUPTS 0x02
#define MODEM_AT_COMMAND_SIZE 0x04
#define MODEM_AT_REPLY_SIZE 0x05
#define MODEM_BYTES_AVAILABLE_HIGH 0x0b
#define MODEM_BYTES_AVAILABLE_LOW 0x0c
#define MODEM_RX_THRESHOLD_HIGH 0x10
#define MODEM_RX_THRESHOLD_LOW 0x11
#define MODEM_NUM_REGISTERS 0x20u

/* A transfer's descriptor, the first word after the chip is selected: what it is, for a register
 * which one, and otherwise how many bytes are left of it */
#define TRANSFER_NONE 0xffffffffu
#define TRANSFER_RESET 0x00008000u
#define TRANSFER_IS_WRITE(transfer) (((transfer) >> 30) & 1)
#define TRANSFER_IS_MODEM(transfer) (((transfer) >> 29) & 1)
#define TRANSFER_REGISTER(transfer) (((transfer) >> 24) & 0x1f)
#define TRANSFER_BUFFER(transfer) (((transfer) >> 24) & 0x0f)
#define TRANSFER_SIZE(transfer) (((transfer) >> 8) & 0xffff)
/* The buffers */
#define BUFFER_AT 0x3
#define BUFFER_PACKETS 0x8

typedef struct exi_modem
{
   exi_device_t base;
   tap_server_t server;
   /* What came, from the server's thread to the CPU thread, which alone has the rest */
   retro_spsc_t received;
   u32 transfer;
   u32 at_command_size;
   u32 at_reply_size;
   u32 send_size;
   u8 regs[MODEM_NUM_REGISTERS];
   char at_command[MODEM_AT_BUFFER_SIZE];
   char at_reply[MODEM_AT_BUFFER_SIZE];
   u8 send_buffer[MODEM_SEND_BUFFER_SIZE];
} exi_modem_t;

/* The server's thread */
static void modem_receive(void *user, const u8 *data, size_t size)
{
   exi_modem_t *const modem = (exi_modem_t*)user;
   if (retro_spsc_write(&modem->received, data, size) != size)
      common_log(MODEM_LOG(COMMON_LOG_LERROR),
            "Modem receive ring full; dropped part of a frame");
   exi_schedule_update_interrupts(core_system_exi(modem->base.system), CT_FROM_NON_CPU, 0);
}

exi_device_t *exi_modem_new(core_system_t *system)
{
   exi_modem_t *const modem = (exi_modem_t*)calloc(1, sizeof(*modem));
   char *const destination  = config_get_string(&MAIN_MODEM_TAPSERVER_DESTINATION);
   if (!modem || !retro_spsc_init(&modem->received, MODEM_RECEIVE_RING_SIZE))
      abort();
   modem->base.system                  = system;
   modem->base.device_class            = EXI_CLASS_MODEM;
   modem->transfer                     = TRANSFER_NONE;
   modem->regs[MODEM_DEVICE_TYPE]      = 0x02;
   modem->regs[MODEM_INTERRUPT_MASK]   = 0x02;
   tap_server_init(&modem->server, destination, MODEM_RECV_SIZE, modem_receive, modem);
   free(destination);
   return &modem->base;
}

void exi_modem_free(exi_device_t *device)
{
   exi_modem_t *const modem = (exi_modem_t*)device;
   tap_server_deinit(&modem->server);
   retro_spsc_free(&modem->received);
   free(modem);
}

/* Brings the registers of what came, and its interrupt, in line with the ring */
static void modem_sync_received(exi_modem_t *modem)
{
   const size_t size   = retro_spsc_read_avail(&modem->received);
   const u32 available = size < 0x200 ? (u32)size : 0x200;
   const u32 threshold = ((u32)modem->regs[MODEM_RX_THRESHOLD_HIGH] << 8)
      | modem->regs[MODEM_RX_THRESHOLD_LOW];

   modem->regs[MODEM_BYTES_AVAILABLE_HIGH] = (u8)(available >> 8);
   modem->regs[MODEM_BYTES_AVAILABLE_LOW]  = (u8)available;
   if (size >= threshold)
      modem->regs[MODEM_PENDING_INTERRUPTS] |= MODEM_INT_RECEIVE_ABOVE_THRESHOLD;
   else
      modem->regs[MODEM_PENDING_INTERRUPTS] &= (u8)~MODEM_INT_RECEIVE_ABOVE_THRESHOLD;
   /* TODO: There is a second interrupt here, which the GameCube modem library expects to be used
    * when large frames are received. However, the correct semantics for this interrupt aren't
    * obvious. Reverse-engineering some games that use the modem adapter makes it look like this
    * interrupt should trigger when there's any data at all in the receive buffer, but implementing
    * the interrupt this way causes them to crash. Further research is needed.
    * That would be MODEM_INT_RECEIVE_NOT_EMPTY, while the ring is not empty. */
}

bool exi_modem_is_interrupt_set(exi_device_t *device)
{
   exi_modem_t *const modem = (exi_modem_t*)device;
   modem_sync_received(modem);
   return (modem->regs[MODEM_INTERRUPT_MASK] & modem->regs[MODEM_PENDING_INTERRUPTS]) != 0;
}

static void modem_set_interrupt(exi_modem_t *modem, u8 interrupt, bool is_set)
{
   if (is_set)
      modem->regs[MODEM_PENDING_INTERRUPTS] |= interrupt;
   else
      modem->regs[MODEM_PENDING_INTERRUPTS] &= (u8)~interrupt;
   exi_schedule_update_interrupts(core_system_exi(modem->base.system), CT_FROM_CPU, 0);
}

void exi_modem_set_cs(exi_device_t *device, u32 cs)
{
   (void)cs;
   ((exi_modem_t*)device)->transfer = TRANSFER_NONE;
}

static void modem_reply(exi_modem_t *modem, const char *reply)
{
   u32 size       = (u32)strlen(reply);
   const u32 room = MODEM_AT_BUFFER_SIZE - modem->at_reply_size;
   if (size > room)
   {
      common_log(MODEM_LOG(COMMON_LOG_LERROR),
            "Modem AT reply buffer full; dropped part of a reply");
      size = room;
   }
   memcpy(modem->at_reply + modem->at_reply_size, reply, size);
   modem->at_reply_size             += size;
   modem->regs[MODEM_AT_REPLY_SIZE]  = (u8)modem->at_reply_size;
   modem_set_interrupt(modem, MODEM_INT_AT_REPLY, modem->at_reply_size != 0);
}

static void modem_run_at_command(exi_modem_t *modem, const char *command)
{
   common_log(MODEM_LOG(COMMON_LOG_LINFO), "Received AT command: %s", command);

   if (strncmp(command, "ATZ", 3) == 0 || strcmp(command, "ATH0") == 0)
   {
      /* Reset (ATZ) or hang up (ATH0) */
      tap_server_deactivate(&modem->server);
      modem_reply(modem, "OK\r");
   }
   else if (strncmp(command, "ATD", 3) == 0)
   {
      /* Dial */
      if (tap_server_activate(&modem->server))
         modem_reply(modem, "OK\rCONNECT 115200\r"); /* Maximum baud rate */
      else
         modem_reply(modem, "OK\rNO ANSWER\r");
   }
   else
   {
      /* PSO sends several other AT commands during modem setup, but in our implementation we don't
       * actually have to do anything in response to them, so we just pretend we did. */
      modem_reply(modem, "OK\r");
   }
}

/* Each that has its end */
static void modem_run_at_commands(exi_modem_t *modem)
{
   char *const text = modem->at_command;
   u32 start        = 0;
   u32 i;
   for (i = 0; i < modem->at_command_size; i++)
   {
      if (text[i] != '\r' && text[i] != '\n')
         continue;
      text[i] = '\0';
      modem_run_at_command(modem, text + start);
      start = i + 1;
   }
   modem->at_command_size -= start;
   memmove(text, text + start, modem->at_command_size);
}

/* Appends to a buffer what it has room for, and logs what not */
static void modem_append(u8 *buffer, u32 *size, u32 capacity, const u8 *data, u32 count,
      const char *name)
{
   const u32 room = capacity - *size;
   if (count > room)
   {
      common_log(MODEM_LOG(COMMON_LOG_LERROR), "Modem %s buffer full; dropped %u bytes", name,
            count - room);
      count = room;
   }
   memcpy(buffer + *size, data, count);
   *size += count;
}

static void modem_send(exi_modem_t *modem, const u8 *data, u32 size)
{
   u32 sent;
   /* A more accurate implementation would only set this interrupt if the send FIFO has enough
    * space; however, we can clear the send FIFO "instantly" from the emulated program's
    * perspective, so we always tell it the send FIFO is empty. */
   modem_set_interrupt(modem, MODEM_INT_SEND_BELOW_THRESHOLD, true);

   if (!modem->send_size)
   {
      /* Right from where it is, and what is not a whole frame yet is kept */
      sent = (u32)tap_server_send_hdlc(&modem->server, data, size);
      modem_append(modem->send_buffer, &modem->send_size, MODEM_SEND_BUFFER_SIZE, data + sent,
            size - sent, "send");
      return;
   }

   modem_append(modem->send_buffer, &modem->send_size, MODEM_SEND_BUFFER_SIZE, data, size, "send");
   sent = (u32)tap_server_send_hdlc(&modem->server, modem->send_buffer, modem->send_size);
   if (sent)
   {
      modem->send_size -= sent;
      memmove(modem->send_buffer, modem->send_buffer + sent, modem->send_size);
   }
}

/* size bytes of the transfer are done */
static void modem_advance(exi_modem_t *modem, u32 size)
{
   const u32 left  = TRANSFER_SIZE(modem->transfer) - size;
   modem->transfer = left ? (modem->transfer & 0xff000000) | (left << 8) : TRANSFER_NONE;
}

static void modem_read_buffer(exi_modem_t *modem, u8 *data, u32 size)
{
   if (size > TRANSFER_SIZE(modem->transfer))
   {
      common_log(MODEM_LOG(COMMON_LOG_LERROR),
            "More bytes requested (%u) than originally requested for transfer %x", size,
            modem->transfer);
      size = TRANSFER_SIZE(modem->transfer);
   }

   if (TRANSFER_BUFFER(modem->transfer) == BUFFER_AT)
   {
      const u32 count = size < modem->at_reply_size ? size : modem->at_reply_size;
      memcpy(data, modem->at_reply, count);
      modem->at_reply_size -= count;
      memmove(modem->at_reply, modem->at_reply + count, modem->at_reply_size);
      modem->regs[MODEM_AT_REPLY_SIZE] = (u8)modem->at_reply_size;
      modem_set_interrupt(modem, MODEM_INT_AT_REPLY, modem->at_reply_size != 0);
   }
   else if (TRANSFER_BUFFER(modem->transfer) == BUFFER_PACKETS)
   {
      retro_spsc_read(&modem->received, data, size);
      modem_sync_received(modem);
   }
   else
      common_log(MODEM_LOG(COMMON_LOG_LERROR), "Invalid modem read transfer type %x",
            modem->transfer);

   modem_advance(modem, size);
}

static void modem_write_buffer(exi_modem_t *modem, const u8 *data, u32 size)
{
   if (size > TRANSFER_SIZE(modem->transfer))
   {
      common_log(MODEM_LOG(COMMON_LOG_LERROR),
            "More bytes received (%u) than expected for transfer %x", size, modem->transfer);
      return;
   }

   if (TRANSFER_BUFFER(modem->transfer) == BUFFER_AT)
   {
      modem_append((u8*)modem->at_command, &modem->at_command_size, MODEM_AT_BUFFER_SIZE, data,
            size, "AT command");
      modem_run_at_commands(modem);
      modem->regs[MODEM_AT_COMMAND_SIZE] = (u8)modem->at_command_size;
   }
   else if (TRANSFER_BUFFER(modem->transfer) == BUFFER_PACKETS)
      modem_send(modem, data, size);
   else
      common_log(MODEM_LOG(COMMON_LOG_LERROR), "Invalid modem write transfer type %x",
            modem->transfer);

   modem_advance(modem, size);
}

/* Whether the transfer is one, and of the direction asked for; it ends where it is the other */
static bool modem_check_transfer(exi_modem_t *modem, const char *what, bool is_write, u32 size)
{
   if (modem->transfer != TRANSFER_NONE && (TRANSFER_IS_WRITE(modem->transfer) != 0) == is_write)
      return true;
   common_log(MODEM_LOG(COMMON_LOG_LERROR), "Received EXI %s (%u bytes) in transfer %x", what,
         size, modem->transfer);
   modem->transfer = TRANSFER_NONE;
   return false;
}

void exi_modem_imm_write(exi_device_t *device, u32 data, u32 size)
{
   exi_modem_t *const modem = (exi_modem_t*)device;

   if (modem->transfer == TRANSFER_NONE)
   {
      modem->transfer = data;
      if (data == TRANSFER_RESET)
      {
         tap_server_deactivate(&modem->server);
         modem->transfer = TRANSFER_NONE;
      }
   }
   else if (!modem_check_transfer(modem, "IMM write", true, size))
      return;
   else if (TRANSFER_IS_MODEM(modem->transfer))
   {
      u8 bytes[4];
      bytes[0] = (u8)(data >> 24);
      bytes[1] = (u8)(data >> 16);
      bytes[2] = (u8)(data >> 8);
      bytes[3] = (u8)data;
      modem_write_buffer(modem, bytes, size);
   }
   else
   {
      u32 reg                 = TRANSFER_REGISTER(modem->transfer);
      bool changes_interrupts = false;
      for (; size && reg < MODEM_NUM_REGISTERS; size--, reg++)
      {
         if (reg == MODEM_INTERRUPT_MASK || reg == MODEM_PENDING_INTERRUPTS)
            changes_interrupts = true;
         modem->regs[reg] = (u8)(data >> 24);
         data <<= 8;
      }
      if (changes_interrupts)
         exi_schedule_update_interrupts(core_system_exi(device->system), CT_FROM_CPU, 0);
      modem->transfer = TRANSFER_NONE;
   }
}

u32 exi_modem_imm_read(exi_device_t *device, u32 size)
{
   exi_modem_t *const modem = (exi_modem_t*)device;
   u8 bytes[4]              = { 0, 0, 0, 0 };

   if (!modem_check_transfer(modem, "IMM read", false, size))
      return 0;
   if (TRANSFER_IS_MODEM(modem->transfer))
      modem_read_buffer(modem, bytes, size);
   else
   {
      const u32 reg = TRANSFER_REGISTER(modem->transfer);
      u32 i;
      if (reg == MODEM_DEVICE_TYPE)
         return MODEM_ID;
      modem_sync_received(modem);
      for (i = 0; i < size && reg + i < MODEM_NUM_REGISTERS; i++)
         bytes[i] = modem->regs[reg + i];
      modem->transfer = TRANSFER_NONE;
   }
   return common_read_be32(bytes);
}

/* The memory a DMA of a buffer is to or from, or NULL */
static u8 *modem_dma_memory(exi_modem_t *modem, const char *what, bool is_write, u32 address,
      u32 size)
{
   u8 *data;
   if (!modem_check_transfer(modem, what, is_write, size))
      return NULL;
   if (!TRANSFER_IS_MODEM(modem->transfer))
   {
      common_log(MODEM_LOG(COMMON_LOG_LERROR), "Received EXI %s (%u bytes) to registers %x", what,
            size, modem->transfer);
      modem->transfer = TRANSFER_NONE;
      return NULL;
   }
   data = mem_get_pointer_for_range(core_system_memory(modem->base.system), address, size);
   if (!data)
      common_log(MODEM_LOG(COMMON_LOG_LERROR), "Modem %s at %#010x, not in emulated memory", what,
            address);
   return data;
}

void exi_modem_dma_write(exi_device_t *device, u32 address, u32 size)
{
   exi_modem_t *const modem = (exi_modem_t*)device;
   const u8 *const data     = modem_dma_memory(modem, "DMA write", true, address, size);
   if (data)
      modem_write_buffer(modem, data, size);
}

void exi_modem_dma_read(exi_device_t *device, u32 address, u32 size)
{
   exi_modem_t *const modem = (exi_modem_t*)device;
   u8 *const data           = modem_dma_memory(modem, "DMA read", false, address, size);
   if (data)
      modem_read_buffer(modem, data, size);
}
