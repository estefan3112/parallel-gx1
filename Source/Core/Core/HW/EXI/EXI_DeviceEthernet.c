/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/BBA/TAPServerConnection.h" /* first, for Winsock's sake */
#include "Core/HW/EXI/EXI_DeviceEthernet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/EXI/BBA/BBA.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/MemmapC.h"
#include "Core/NetworkCapture.h"

#define BBA_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__
#define BBA_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
/* Compiled out of a release build */
#define BBA_HAS_DEBUG (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)

/* Network Control Register A */
enum
{
   NCRA_RESET = 0x01,  /* RESET */
   NCRA_ST0 = 0x02,    /* Start transmit command/status */
   NCRA_ST1 = 0x04,    /* the same */
   NCRA_SR = 0x08      /* Start Receive */
};

/* Network Control Register B */
enum
{
   NCRB_PR = 0x01,     /* Promiscuous Mode */
   NCRB_CA = 0x02,     /* Capture Effect Mode */
   NCRB_PM = 0x04,     /* Pass Multicast */
   NCRB_PB = 0x08,     /* Pass Bad Frame */
   NCRB_AB = 0x10,     /* Accept Broadcast */
   NCRB_HBD = 0x20,    /* reserved */
   NCRB_RXINTC = 0xC0  /* Receive Interrupt Counter (mask) */
};

/* Interrupt Mask Register, Interrupt Register */
enum
{
   INT_FRAG = 0x01,      /* Fragment Counter */
   INT_R = 0x02,         /* Receive */
   INT_T = 0x04,         /* Transmit */
   INT_R_ERR = 0x08,     /* Receive Error */
   INT_T_ERR = 0x10,     /* Transmit Error */
   INT_FIFO_ERR = 0x20,  /* FIFO Error */
   INT_BUS_ERR = 0x40,   /* BUS Error */
   INT_RBF = 0x80        /* RX Buffer Full */
};

/* NWAY Configuration Register */
enum
{
   NWAYC_FD = 0x01,        /* Full Duplex Mode */
   NWAYC_PS100_10 = 0x02,  /* Port Select 100/10 */
   NWAYC_ANE = 0x04,       /* Autonegotiate enable */

   /* Autonegotiation status bits... */
   NWAYC_NTTEST = 0x40,  /* Reserved */
   NWAYC_LTE = 0x80      /* Link Test Enable */
};

enum
{
   NWAYS_LS10 = 0x01,
   NWAYS_LS100 = 0x02,
   NWAYS_LPNWAY = 0x04,
   NWAYS_ANCLPT = 0x08,
   NWAYS_100TXF = 0x10,
   NWAYS_100TXH = 0x20,
   NWAYS_10TXF = 0x40,
   NWAYS_10TXH = 0x80
};

enum
{
   MISC1_BURSTDMA = 0x01,
   MISC1_DISLDMA = 0x02,
   MISC1_TPF = 0x04,
   MISC1_TPH = 0x08,
   MISC1_TXF = 0x10,
   MISC1_TXH = 0x20,
   MISC1_TXFIFORST = 0x40,
   MISC1_RXFIFORST = 0x80
};

enum
{
   MISC2_HBRLEN0 = 0x01,
   MISC2_HBRLEN1 = 0x02,
   MISC2_RUNTSIZE = 0x04,
   MISC2_DREQBCTRL = 0x08,
   MISC2_RINTSEL = 0x10,
   MISC2_ITPSEL = 0x20,
   MISC2_A11A8EN = 0x40,
   MISC2_AUTORCVR = 0x80
};

enum
{
   BBA_NCRA = 0x00,
   BBA_NCRB = 0x01,

   BBA_LTPS = 0x04,
   BBA_LRPS = 0x05,

   BBA_IMR = 0x08,
   BBA_IR = 0x09,

   BBA_BP = 0x0a,
   BBA_TLBP = 0x0c,
   BBA_TWP = 0x0e,
   BBA_IOB = 0x10,
   BBA_TRP = 0x12,
   BBA_RWP = 0x16,
   BBA_RRP = 0x18,
   BBA_RHBP = 0x1a,

   BBA_RXINTT = 0x14,

   BBA_NAFR_PAR0 = 0x20,
   BBA_NAFR_PAR1 = 0x21,
   BBA_NAFR_PAR2 = 0x22,
   BBA_NAFR_PAR3 = 0x23,
   BBA_NAFR_PAR4 = 0x24,
   BBA_NAFR_PAR5 = 0x25,
   BBA_NAFR_MAR0 = 0x26,
   BBA_NAFR_MAR1 = 0x27,
   BBA_NAFR_MAR2 = 0x28,
   BBA_NAFR_MAR3 = 0x29,
   BBA_NAFR_MAR4 = 0x2a,
   BBA_NAFR_MAR5 = 0x2b,
   BBA_NAFR_MAR6 = 0x2c,
   BBA_NAFR_MAR7 = 0x2d,

   BBA_NWAYC = 0x30,
   BBA_NWAYS = 0x31,

   BBA_GCA = 0x32,

   BBA_MISC = 0x3d,

   BBA_TXFIFOCNT = 0x3e,
   BBA_WRTXFIFOD = 0x48,

   BBA_MISC2 = 0x50,

   BBA_SI_ACTRL = 0x5c,
   BBA_SI_STATUS = 0x5d,
   BBA_SI_ACTRL2 = 0x60
};

enum
{
   BBA_NUM_PAGES = 0x10,
   BBA_PAGE_SIZE = 0x100,
   BBA_MEM_SIZE = BBA_NUM_PAGES * BBA_PAGE_SIZE,
   BBA_TXFIFO_SIZE = 1518
};

enum
{
   EXI_DEVTYPE_ETHER = 0x04020200
};

enum
{
   DESC_CC0 = 0x01,
   DESC_CC1 = 0x02,
   DESC_CC2 = 0x04,
   DESC_CC3 = 0x08,
   DESC_CRSLOST = 0x10,
   DESC_UF = 0x20,
   DESC_OWC = 0x40,
   DESC_OWN = 0x80
};

enum
{
   DESC_BF = 0x01,
   DESC_CRC = 0x02,
   DESC_FAE = 0x04,
   DESC_FO = 0x08,
   DESC_RW = 0x10,
   DESC_MF = 0x20,
   DESC_RF = 0x40,
   DESC_RERR = 0x80
};

/* The registers of the EXI side */
enum
{
   ETH_ID          = 0x0,
   ETH_REVISION_ID     = 0x1,
   ETH_INTERRUPT_MASK  = 0x2,
   ETH_INTERRUPT       = 0x3,
   ETH_DEVICE_ID       = 0x4,
   ETH_ACSTART         = 0x5,
   ETH_HASH_READ       = 0x8,
   ETH_HASH_WRITE      = 0x9,
   ETH_HASH_STATUS     = 0xb,
   ETH_RESET       = 0xf
};

#define EXI_INTERRUPT_TRANSFER 0x80
/* A power of 2 */
#define NUM_FRAMES 16
#define EXI_DEVICE_ID_VALUE 0xd107u
#define EXI_ACSTART_VALUE 0x4eu

typedef struct exi_ethernet
{
   exi_device_t base;

   /* The network it is on, by base.type */
   union
   {
      struct bba_tap *tap;
      struct bba_xlink *xlink;
      struct bba_builtin *builtin;
      struct bba_ipc *ipc;
      tap_server_t tap_server;
   } net;

   /* The transfer a command set up, until the chip is deselected */
   u32 address;
   bool is_valid;
   bool is_write;
   bool is_mx; /* the network controller's side, or else the EXI's */

   u8 interrupt_mask;
   u8 interrupt;

   /* The frames that came, from the network's thread to the CPU thread, each in its slot; one is
    * kept free. The first index is the CPU thread's to move, the second the network's. */
   retro_atomic_int_t frames_read;
   retro_atomic_int_t frames_write;
   common_net_frame_t frames[NUM_FRAMES];
   /* The network's thread: what comes while they are full, and that it does */
   common_net_frame_t lost_frame;
   bool is_losing;

   /* STATE_TO_SAVE. Numbers of more than a byte are little-endian in it. */
   u8 mem[BBA_MEM_SIZE];
   u8 tx_fifo[BBA_TXFIFO_SIZE];
} exi_ethernet_t;

/* Any address a program gives is one in the memory, which it repeats after */
#define BBA_MEM_AT(eth, address) ((eth)->mem[(address) & (BBA_MEM_SIZE - 1)])

static u32 bba_get16(const exi_ethernet_t *eth, u32 reg)
{
   return eth->mem[reg] | ((u32)eth->mem[reg + 1] << 8);
}

static void bba_set16(exi_ethernet_t *eth, u32 reg, u32 value)
{
   eth->mem[reg]     = (u8)value;
   eth->mem[reg + 1] = (u8)(value >> 8);
}

/* The network's calls (BBA.h) */

static bool bba_net_activate(exi_ethernet_t *eth)
{
   switch (eth->base.type)
   {
      case EXI_DEVICE_ETHERNET_TAP_SERVER:
         return tap_server_activate(&eth->net.tap_server);
      case EXI_DEVICE_ETHERNET_XLINK:
         return bba_xlink_activate(eth->net.xlink);
      case EXI_DEVICE_ETHERNET_BUILT_IN:
         return bba_builtin_activate(eth->net.builtin);
      case EXI_DEVICE_ETHERNET_IPC:
         return bba_ipc_activate(eth->net.ipc);
      default:
         return bba_tap_activate(eth->net.tap);
   }
}

static bool bba_net_send(exi_ethernet_t *eth, const u8 *frame, u32 size)
{
   switch (eth->base.type)
   {
      case EXI_DEVICE_ETHERNET_TAP_SERVER:
         if (!tap_server_send(&eth->net.tap_server, frame, size))
            return false;
         exi_ethernet_send_complete(eth);
         return true;
      case EXI_DEVICE_ETHERNET_XLINK:
         return bba_xlink_send(eth->net.xlink, frame, size);
      case EXI_DEVICE_ETHERNET_BUILT_IN:
         return bba_builtin_send(eth->net.builtin, frame, size);
      case EXI_DEVICE_ETHERNET_IPC:
         return bba_ipc_send(eth->net.ipc, frame, size);
      default:
         return bba_tap_send(eth->net.tap, frame, size);
   }
}

static void bba_tap_server_receive(void *user, const u8 *data, size_t size)
{
   exi_ethernet_t *const eth       = (exi_ethernet_t*)user;
   common_net_frame_t *const frame = exi_ethernet_frame(eth);
   memcpy(frame->bytes, data, size);
   frame->size = (u16)size;
   exi_ethernet_push_frame(eth);
}

static void bba_mx_reset(exi_ethernet_t *eth)
{
   memset(eth->mem, 0, sizeof(eth->mem));
   eth->mem[BBA_NCRB]  = NCRB_PR;
   eth->mem[BBA_NWAYC] = NWAYC_LTE | NWAYC_ANE;
   eth->mem[BBA_MISC]  = MISC1_TPF | MISC1_TPH | MISC1_TXF | MISC1_TXH;
}

/* The settings' MAC address, or a new one, which goes there, where that is none. The text of it in
 * lower case at text. */
static common_mac_address_t bba_setting_mac(common_mac_address_text_t *text)
{
   common_mac_address_t mac;
   char *const setting = config_get_string(&MAIN_BBA_MAC);

   if (!common_string_to_mac_address(setting, strlen(setting), &mac))
   {
      mac   = common_mac_address_generate(COMMON_MAC_CONSUMER_BBA);
      *text = common_mac_address_to_string(&mac);
      config_set_string(config_base_or_current(&MAIN_BBA_MAC.at), &MAIN_BBA_MAC, text->str);
      common_config_save();
   }
   else
      *text = common_mac_address_to_string(&mac);
   common_string_to_lower(text->str, strlen(text->str));
   free(setting);
   return mac;
}

static struct bba_xlink *bba_new_xlink(exi_ethernet_t *eth, const char *mac_text)
{
   char *const address = config_get_string(&MAIN_BBA_XLINK_IP);
   char *const mac     = config_get_string(&MAIN_BBA_MAC);
   struct bba_xlink *xlink;
   char identifier[64];

   /* TODO start BBA with network link down, bring it up after "connected" response from XLink */

   /* XLink requires the vendor OUI to be Nintendo's and to be one of the two used for the GameCube.
    * That does not stop the BBA from initializing. */
   if (strncmp(mac_text, "00:09:bf", 8) != 0 && strncmp(mac_text, "00:17:ab", 8) != 0)
   {
      common_msg_alert(BBA_ALERT,
            "BBA MAC address %s invalid for XLink Kai. A valid Nintendo GameCube MAC address "
            "must be used. Generate a new MAC address starting with 00:09:bf or 00:17:ab.",
            mac_text);
   }

   /* It should be unique per connected emulator from the XLink Kai client's perspective */
   snprintf(identifier, sizeof(identifier), "dolphin%s", mac);
   xlink = bba_xlink_new(eth, address, identifier, config_get_bool(&MAIN_BBA_XLINK_CHAT_OSD));
   free(mac);
   free(address);
   return xlink;
}

exi_device_t *exi_ethernet_new(core_system_t *system, exi_device_type_t type)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)calloc(1, sizeof(*eth));
   common_mac_address_text_t mac_text;
   common_mac_address_t mac;

   if (!eth)
      abort();
   eth->base.system       = system;
   eth->base.device_class = EXI_CLASS_ETHERNET;
   eth->base.type         = type;
   mac                    = bba_setting_mac(&mac_text);

   switch (type)
   {
      case EXI_DEVICE_ETHERNET_TAP_SERVER:
      {
         char *const destination = config_get_string(&MAIN_BBA_TAPSERVER_DESTINATION);
         tap_server_init(&eth->net.tap_server, destination, BBA_RECV_SIZE,
               bba_tap_server_receive, eth);
         free(destination);
         break;
      }
      case EXI_DEVICE_ETHERNET_XLINK:
         eth->net.xlink = bba_new_xlink(eth, mac_text.str);
         break;
      case EXI_DEVICE_ETHERNET_BUILT_IN:
      {
         char *const dns_address   = config_get_string(&MAIN_BBA_BUILTIN_DNS);
         char *const local_address = config_get_string(&MAIN_BBA_BUILTIN_IP);
         eth->net.builtin = bba_builtin_new(eth, dns_address, local_address);
         free(local_address);
         free(dns_address);
         break;
      }
      case EXI_DEVICE_ETHERNET_IPC:
         /* the instances have the same settings */
         mac          = common_mac_address_generate(COMMON_MAC_CONSUMER_BBA);
         eth->net.ipc = bba_ipc_new(eth);
         break;
      default:
         eth->net.tap = bba_tap_new(eth);
         break;
   }

   bba_mx_reset(eth);
   memcpy(&eth->mem[BBA_NAFR_PAR0], mac.bytes, sizeof(mac.bytes));

   /* HACK: .. fully established 100BASE-T link */
   eth->mem[BBA_NWAYS] = NWAYS_LS100 | NWAYS_LPNWAY | NWAYS_100TXF | NWAYS_ANCLPT;
   return &eth->base;
}

void exi_ethernet_free(exi_device_t *device)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   switch (device->type)
   {
      case EXI_DEVICE_ETHERNET_TAP_SERVER:
         tap_server_deinit(&eth->net.tap_server);
         break;
      case EXI_DEVICE_ETHERNET_XLINK:
         bba_xlink_free(eth->net.xlink);
         break;
      case EXI_DEVICE_ETHERNET_BUILT_IN:
         bba_builtin_free(eth->net.builtin);
         break;
      case EXI_DEVICE_ETHERNET_IPC:
         bba_ipc_free(eth->net.ipc);
         break;
      default:
         bba_tap_free(eth->net.tap);
         break;
   }
   free(eth);
}

void exi_ethernet_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   POINTER_WRAP_DO(p, eth->tx_fifo);
   POINTER_WRAP_DO(p, eth->mem);
}

void exi_ethernet_set_cs(exi_device_t *device, u32 cs)
{
   if (cs)
      ((exi_ethernet_t*)device)->is_valid = false;
}

/* The interrupt, one of INT_*, where the program wants it */
static bool bba_raise(exi_ethernet_t *eth, u8 interrupt)
{
   if (!(eth->mem[BBA_IMR] & interrupt))
      return false;
   eth->mem[BBA_IR] |= interrupt;
   eth->interrupt    |= EXI_INTERRUPT_TRANSFER;
   return true;
}

/* Whether the program has read enough of what came for more to be given to it: fewer than eight
 * pages are left */
static bool bba_has_room(const exi_ethernet_t *eth)
{
   const u32 write_page = eth->mem[BBA_RWP];
   const u32 read_page  = eth->mem[BBA_RRP];
   return (int)(write_page + (read_page > write_page ? BBA_NUM_PAGES : 0) - read_page) < 8;
}

/* The bit of the multicast table for an address */
static u32 bba_hash_index(const u8 *address)
{
   u32 crc = 0xffffffff;
   u32 i, bit;

   for (i = 0; i < COMMON_MAC_ADDRESS_SIZE; i++)
   {
      u32 byte = address[i];
      for (bit = 0; bit < 8; bit++)
      {
         const u32 carry = ((crc >> 31) ^ byte) & 1;
         crc  <<= 1;
         byte >>= 1;
         if (carry)
            crc = (crc ^ 0x4c11db6) | carry;
      }
   }
   return crc >> 26;
}

static bool bba_wants_frame(const exi_ethernet_t *eth, const u8 *frame)
{
   static const u8 broadcast[COMMON_MAC_ADDRESS_SIZE] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
   const u8 control = eth->mem[BBA_NCRB];
   u32 index;

   if (control & NCRB_PR)
      return true;
   if (!(frame[0] & 1))
      return memcmp(frame, &eth->mem[BBA_NAFR_PAR0], COMMON_MAC_ADDRESS_SIZE) == 0;
   if (memcmp(frame, broadcast, sizeof(broadcast)) == 0)
      return (control & NCRB_AB) != 0;
   if (control & NCRB_PM)
      return true;
   index = bba_hash_index(frame);
   return (eth->mem[BBA_NAFR_MAR0 + index / 8] & (1u << (index % 8))) != 0;
}

/* The page after page in the ring of them */
static u32 bba_next_page(const exi_ethernet_t *eth, u32 page)
{
   return page == bba_get16(eth, BBA_RHBP) ? bba_get16(eth, BBA_BP) : (page + 1) & 0xffff;
}

/* A frame into the memory. This is on the critical path for receiving data: be very careful about
 * calling into the logger and other slow things. */
static void bba_receive(exi_ethernet_t *eth, const u8 *frame, u32 size)
{
   u32 status = 0;
   u32 page   = bba_get16(eth, BBA_RWP);
   u8 *const descriptor = &BBA_MEM_AT(eth, page * BBA_PAGE_SIZE);
   u32 at     = 4; /* after the descriptor */
   u32 left   = size;
   u32 word;

   if (size < COMMON_MAC_ADDRESS_SIZE || !bba_wants_frame(eth, frame))
      return;
   network_capture_frame(frame, size);

   while (left)
   {
      const u32 room = BBA_PAGE_SIZE - at;
      const u32 run  = left < room ? left : room;
      memcpy(&BBA_MEM_AT(eth, page * BBA_PAGE_SIZE) + at, frame + (size - left), run);
      left -= run;
      at   += run;
      if (at == BBA_PAGE_SIZE)
      {
         /* The register is left alone while copying: sometimes the OS can try to process a frame
          * that is not complete */
         at   = 0;
         page = bba_next_page(eth, page);
         if (page == bba_get16(eth, BBA_RRP))
         {
            /* halt copy
             * if (cur_packet_size >= PAGE_SIZE)
             *   desc.status |= FO | BF
             * if (RBFIM)
             *   raise RBFI
             * if (AUTORCVR)
             *   discard bad packet
             * else
             *   inc MPC instead of receiving packets */
            status |= DESC_FO | DESC_BF;
            eth->mem[BBA_IR] |= eth->mem[BBA_IMR] & INT_RBF;
            break;
         }
      }
   }

   /* Align up to next page */
   if ((size + 4) % BBA_PAGE_SIZE)
      page = bba_next_page(eth, page);

   if (frame[0] & 1)
      status |= DESC_MF;

   if ((status & DESC_BF) && !(eth->mem[BBA_MISC2] & MISC2_AUTORCVR))
      common_log(BBA_LOG(COMMON_LOG_LERROR), "RBF while AUTORCVR == 0!");

   /* The descriptor: where the next frame is, how long this one is with it, and the status */
   word          = (status << 24) | (((size + 4) & 0xfff) << 12) | (page & 0xfff);
   descriptor[0] = (u8)word;
   descriptor[1] = (u8)(word >> 8);
   descriptor[2] = (u8)(word >> 16);
   descriptor[3] = (u8)(word >> 24);

   bba_set16(eth, BBA_RWP, page);
   eth->mem[BBA_LRPS] = (u8)status;

   if (!bba_raise(eth, INT_R)) /* the program is still processing the last one */
      common_log(BBA_LOG(COMMON_LOG_LWARNING), "NOT raising recv interrupt");
}

/* Gives the program the frames there is room for, all that came while it does not receive being
 * lost; true where it got any */
static bool bba_take_frames(exi_ethernet_t *eth)
{
   const int first = retro_atomic_load_relaxed_int(&eth->frames_read);
   const int end   = retro_atomic_load_acquire_int(&eth->frames_write);
   int next        = first;
   bool is_any     = false;

   while (next != end)
   {
      if (eth->mem[BBA_NCRA] & NCRA_SR)
      {
         if (!bba_has_room(eth))
            break;
         bba_receive(eth, eth->frames[next].bytes, eth->frames[next].size);
         is_any = true;
      }
      next = (next + 1) & (NUM_FRAMES - 1);
      retro_atomic_store_release_int(&eth->frames_read, next);
   }

   if (next != first && ((end + 1) & (NUM_FRAMES - 1)) == first
         && eth->base.type == EXI_DEVICE_ETHERNET_BUILT_IN)
      frame_clock_wake_all(); /* it waits for the room */
   return is_any;
}

bool exi_ethernet_is_interrupt_set(exi_device_t *device)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   bba_take_frames(eth);
   return (eth->interrupt & eth->interrupt_mask) != 0;
}

bool exi_ethernet_is_full(const struct exi_ethernet *eth)
{
   const int write = retro_atomic_load_relaxed_int(&eth->frames_write);
   return ((write + 1) & (NUM_FRAMES - 1)) == retro_atomic_load_acquire_int(&eth->frames_read);
}

common_net_frame_t *exi_ethernet_frame(struct exi_ethernet *eth)
{
   eth->is_losing = exi_ethernet_is_full(eth);
   return eth->is_losing ? &eth->lost_frame
                         : &eth->frames[retro_atomic_load_relaxed_int(&eth->frames_write)];
}

void exi_ethernet_push_frame(struct exi_ethernet *eth)
{
   if (eth->is_losing)
   {
      common_log(BBA_LOG(COMMON_LOG_LWARNING), "BBA queue overrun, data might be lost");
      return;
   }
   retro_atomic_store_release_int(&eth->frames_write,
         (retro_atomic_load_relaxed_int(&eth->frames_write) + 1) & (NUM_FRAMES - 1));
   exi_schedule_update_interrupts(core_system_exi(eth->base.system), CT_FROM_NON_CPU, 0);
}

static void bba_fifo_write(exi_ethernet_t *eth, const u8 *data, u32 size)
{
   /* In direct mode, the hardware handles creating the state required by the GMAC instead of
    * finagling with packet descriptors and such */
   const u32 count = bba_get16(eth, BBA_TXFIFOCNT);

   if (count < BBA_TXFIFO_SIZE)
   {
      const u32 room = BBA_TXFIFO_SIZE - count;
      memcpy(eth->tx_fifo + count, data, size < room ? size : room);
   }

   /* TODO: not sure this mask is correct. However, BBA_TXFIFOCNT should never get even close to
    * this amount, so it shouldn't matter */
   bba_set16(eth, BBA_TXFIFOCNT, (count + size) & 0xfff);
}

static void bba_fifo_send(exi_ethernet_t *eth)
{
   u32 size = bba_get16(eth, BBA_TXFIFOCNT);
   if (size > BBA_TXFIFO_SIZE)
      size = BBA_TXFIFO_SIZE;
   if (bba_net_send(eth, eth->tx_fifo, size))
      network_capture_frame(eth->tx_fifo, size);
}

void exi_ethernet_send_complete(struct exi_ethernet *eth)
{
   eth->mem[BBA_NCRA] &= (u8)~(NCRA_ST0 | NCRA_ST1);
   bba_set16(eth, BBA_TXFIFOCNT, 0);
   if (bba_raise(eth, INT_T))
      exi_schedule_update_interrupts(core_system_exi(eth->base.system), CT_FROM_CPU, 0);
   eth->mem[BBA_LTPS] = 0;
}

static u32 bba_write_ncra(exi_ethernet_t *eth, u32 data)
{
   const u32 old = eth->mem[BBA_NCRA];

   if (data & NCRA_RESET)
   {
      common_log(BBA_LOG(COMMON_LOG_LINFO), "Software reset");
      bba_net_activate(eth);
   }
   if (((old ^ data) & NCRA_SR) && eth->base.type == EXI_DEVICE_ETHERNET_BUILT_IN)
      bba_builtin_set_receiving(eth->net.builtin, (data & NCRA_SR) != 0);

   /* Only start transfer if there isn't one currently running. Technically transfer DMA status is
    * kept in TXDMA - not implemented. */
   if (!(old & (NCRA_ST0 | NCRA_ST1)))
   {
      if (data & NCRA_ST0)
         common_log(BBA_LOG(COMMON_LOG_LERROR), "tx packet buffer not implemented.");
      else if (data & NCRA_ST1)
      {
         bba_fifo_send(eth);
         /* Kind of a hack: send completes instantly, so we don't actually write the "send in
          * status" bit to the register */
         data &= ~(u32)NCRA_ST1;
      }
   }
   return data;
}

static void bba_mx_write(exi_ethernet_t *eth, u32 data, u32 size)
{
   const u32 address = eth->address;
   u32 i;

   switch (address)
   {
      case BBA_NCRA:
         data = bba_write_ncra(eth, data);
         break;

      case BBA_WRTXFIFOD:
      {
         u8 bytes[4];
         for (i = 0; i < size; i++)
            bytes[i] = (u8)(data >> ((size - 1 - i) * 8));
         bba_fifo_write(eth, bytes, size);
         /* Do not increment address */
         return;
      }

      case BBA_IR:
         data &= (data & 0xff) ^ 0xff;
         break;

      case BBA_TXFIFOCNT:
      case BBA_TXFIFOCNT + 1:
         /* Ignore all writes to BBA_TXFIFOCNT */
         eth->address += size;
         return;

      default:
         break;
   }

   for (i = size; i--;)
      BBA_MEM_AT(eth, eth->address++) = (u8)(data >> (i * 8));

   /* The program is done with some of what came: there can be room for more */
   if (address <= BBA_RRP + 1 && address + size > BBA_RRP && bba_take_frames(eth))
      exi_schedule_update_interrupts(core_system_exi(eth->base.system), CT_FROM_CPU, 0);
}

#if COMMON_LOG_HAS_DEBUG
static const char *bba_register_name(const exi_ethernet_t *eth)
{
#define BBA_NAME(x) case x: return #x;
   if (!eth->is_mx)
   {
      switch (eth->address)
      {
         BBA_NAME(ETH_ID)
         BBA_NAME(ETH_REVISION_ID)
         BBA_NAME(ETH_INTERRUPT_MASK)
         BBA_NAME(ETH_INTERRUPT)
         BBA_NAME(ETH_DEVICE_ID)
         BBA_NAME(ETH_ACSTART)
         BBA_NAME(ETH_HASH_READ)
         BBA_NAME(ETH_HASH_WRITE)
         BBA_NAME(ETH_HASH_STATUS)
         BBA_NAME(ETH_RESET)
         default:
            return "unknown";
      }
   }
   switch (eth->address)
   {
      BBA_NAME(BBA_NCRA)
      BBA_NAME(BBA_NCRB)
      BBA_NAME(BBA_LTPS)
      BBA_NAME(BBA_LRPS)
      BBA_NAME(BBA_IMR)
      BBA_NAME(BBA_IR)
      BBA_NAME(BBA_BP)
      BBA_NAME(BBA_TLBP)
      BBA_NAME(BBA_TWP)
      BBA_NAME(BBA_IOB)
      BBA_NAME(BBA_TRP)
      BBA_NAME(BBA_RWP)
      BBA_NAME(BBA_RRP)
      BBA_NAME(BBA_RHBP)
      BBA_NAME(BBA_RXINTT)
      BBA_NAME(BBA_NAFR_PAR0)
      BBA_NAME(BBA_NAFR_PAR1)
      BBA_NAME(BBA_NAFR_PAR2)
      BBA_NAME(BBA_NAFR_PAR3)
      BBA_NAME(BBA_NAFR_PAR4)
      BBA_NAME(BBA_NAFR_PAR5)
      BBA_NAME(BBA_NAFR_MAR0)
      BBA_NAME(BBA_NAFR_MAR1)
      BBA_NAME(BBA_NAFR_MAR2)
      BBA_NAME(BBA_NAFR_MAR3)
      BBA_NAME(BBA_NAFR_MAR4)
      BBA_NAME(BBA_NAFR_MAR5)
      BBA_NAME(BBA_NAFR_MAR6)
      BBA_NAME(BBA_NAFR_MAR7)
      BBA_NAME(BBA_NWAYC)
      BBA_NAME(BBA_NWAYS)
      BBA_NAME(BBA_GCA)
      BBA_NAME(BBA_MISC)
      BBA_NAME(BBA_TXFIFOCNT)
      BBA_NAME(BBA_WRTXFIFOD)
      BBA_NAME(BBA_MISC2)
      BBA_NAME(BBA_SI_ACTRL)
      BBA_NAME(BBA_SI_STATUS)
      BBA_NAME(BBA_SI_ACTRL2)
      default:
         return eth->address >= 0x100 && eth->address <= 0xfff ? "packet buffer" : "unknown";
   }
#undef BBA_NAME
}
#endif

static void bba_command(exi_ethernet_t *eth, u32 data)
{
   eth->is_valid = true;
   eth->is_mx    = (data >> 31) != 0;
   eth->is_write = ((data >> (eth->is_mx ? 30 : 14)) & 1) != 0;
   eth->address  = eth->is_mx ? (data >> 8) & 0xffff : (data >> 8) & 0x3f;

#if COMMON_LOG_HAS_DEBUG
   common_log(BBA_LOG(COMMON_LOG_LDEBUG), "%s %s %s %x", eth->is_mx ? "mx " : "exi",
         eth->is_write ? "write" : "read ", bba_register_name(eth), eth->address);
#endif
   if (eth->is_mx && eth->address == BBA_IOB)
      common_log(BBA_LOG(COMMON_LOG_LERROR),
            "Usage of BBA_IOB indicates that the rx packet descriptor has been corrupted.");
}

void exi_ethernet_imm_write(exi_device_t *device, u32 data, u32 size)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   data >>= (4 - size) * 8;

   if (!eth->is_valid)
   {
      bba_command(eth, data);
      return;
   }

   if (BBA_HAS_DEBUG)
      common_log(BBA_LOG(COMMON_LOG_LDEBUG), "%s write %x", eth->is_mx ? "mx " : "exi", data);

   if (eth->is_mx)
   {
      bba_mx_write(eth, data, size);
      return;
   }

   if (eth->address == ETH_INTERRUPT)
   {
      eth->interrupt &= (u8)~data;
      /* raise back if there is still data */
      if (bba_get16(eth, BBA_RRP) != bba_get16(eth, BBA_RWP))
         bba_raise(eth, INT_R);
   }
   else if (eth->address == ETH_INTERRUPT_MASK)
      eth->interrupt_mask = (u8)data;
   exi_update_interrupts(core_system_exi(device->system));
}

u32 exi_ethernet_imm_read(exi_device_t *device, u32 size)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   u32 value                 = 0;

   if (eth->is_mx)
   {
      u32 i;
      for (i = 0; i < size; i++)
         value = (value << 8) | BBA_MEM_AT(eth, eth->address++);
   }
   else
   {
      switch (eth->address)
      {
         case ETH_ID:
            value = EXI_DEVTYPE_ETHER;
            break;
         case ETH_DEVICE_ID:
            value = EXI_DEVICE_ID_VALUE;
            break;
         case ETH_ACSTART:
            value = EXI_ACSTART_VALUE;
            break;
         case ETH_INTERRUPT:
            value = eth->interrupt;
            break;
         case ETH_REVISION_ID: /* 0; it could be 0xf0 */
         default:
            break;
      }
      eth->address += size;
   }

   if (BBA_HAS_DEBUG)
      common_log(BBA_LOG(COMMON_LOG_LDEBUG), "imm r%u: %x", size, value);
   return value << ((4 - size) * 8);
}

void exi_ethernet_dma_write(exi_device_t *device, u32 address, u32 size)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;

   if (BBA_HAS_DEBUG)
      common_log(BBA_LOG(COMMON_LOG_LDEBUG), "DMA write: %08x %x", address, size);

   if (eth->is_mx && eth->is_write && eth->address == BBA_WRTXFIFOD)
   {
      const u8 *const data =
         mem_get_pointer_for_range(core_system_memory(device->system), address, size);
      /* a buffer that is not in emulated memory is not sent */
      if (data)
         bba_fifo_write(eth, data, size);
      else
         common_log(BBA_LOG(COMMON_LOG_LERROR),
               "Ethernet DMA write from %#010x, not in emulated memory", address);
   }
   else
      common_log(BBA_LOG(COMMON_LOG_LERROR), "DMA write in %s %s mode - not implemented",
            eth->is_mx ? "mx" : "exi", eth->is_write ? "write" : "read");
}

void exi_ethernet_dma_read(exi_device_t *device, u32 address, u32 size)
{
   exi_ethernet_t *const eth = (exi_ethernet_t*)device;
   u8 *data = mem_get_pointer_for_range(core_system_memory(device->system), address, size);

   if (BBA_HAS_DEBUG)
      common_log(BBA_LOG(COMMON_LOG_LDEBUG), "DMA read: %08x %x", address, size);

   if (!data)
   {
      common_log(BBA_LOG(COMMON_LOG_LERROR),
            "Ethernet DMA read into %#010x, not in emulated memory", address);
      eth->address += size;
      return;
   }
   while (size)
   {
      const u32 at = eth->address & (BBA_MEM_SIZE - 1);
      u32 run      = BBA_MEM_SIZE - at;
      if (run > size)
         run = size;
      memcpy(data, &eth->mem[at], run);
      data         += run;
      size         -= run;
      eth->address += run;
   }
}

common_mac_address_t exi_ethernet_mac_address(const struct exi_ethernet *eth)
{
   common_mac_address_t mac;
   memcpy(mac.bytes, &eth->mem[BBA_NAFR_PAR0], sizeof(mac.bytes));
   return mac;
}
