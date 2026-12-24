/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/NCD/NcdDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/IOS/Network/MacAddress.h"
#include "Core/IOS/Uids.h"

enum
{
   NCD_LOCKWIRELESSDRIVER = 1,
   NCD_UNLOCKWIRELESSDRIVER,
   NCD_GETCONFIG,
   NCD_SETCONFIG,
   NCD_READCONFIG,
   NCD_WRITECONFIG,
   NCD_GETLINKSTATUS,
   NCD_GETWIRELESSMACADDRESS
};

/* The settings, which are a file and what the title reads and writes: 8 bytes, of which the fifth
 * is the kind of connection, and three connections of 2332 bytes, of which the first are flags */
#define CONFIG_PATH "/shared2/sys/net/02/config.dat"
#define CONFIG_SIZE (8 + 3 * 2332)
#define CONFIG_CONNECTION_KIND 4
#define CONFIG_FLAGS 8

#define CONNECTION_WIRED 2

#define FLAG_WIRED 0x01 /* and else wireless */
#define FLAG_DNS_DHCP 0x02
#define FLAG_IP_DHCP 0x04
#define FLAG_TEST_OK 0x20
#define FLAG_SELECTED 0x80

#define LINK_WIRED 3u

typedef struct ncd_device
{
   ios_device_t base;
   uint32_t lock_fd; /* the descriptor that locked the wireless driver, 0 for none */
   uint8_t config[CONFIG_SIZE];
} ncd_device_t;

static void write_config(const ncd_device_t *ncd)
{
   if (!nand_fs_write_file(ncd->base.kernel->nand, IOS_PID_NCD, IOS_PID_NCD, CONFIG_PATH,
            ncd->config, sizeof(ncd->config)))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
            "Failed to write config");
}

/* The default ones where there are none */
static void read_config(ncd_device_t *ncd)
{
   nand_fs_t *const nand = ncd->base.kernel->nand;

   if (nand_fs_read_file(nand, CONFIG_PATH, ncd->config, sizeof(ncd->config)))
      return;
   nand_fs_delete(nand, IOS_PID_NCD, IOS_PID_NCD, CONFIG_PATH);
   memset(ncd->config, 0, sizeof(ncd->config));
   ncd->config[CONFIG_CONNECTION_KIND] = CONNECTION_WIRED;
   ncd->config[CONFIG_FLAGS] =
         FLAG_WIRED | FLAG_DNS_DHCP | FLAG_IP_DHCP | FLAG_TEST_OK | FLAG_SELECTED;
   write_config(ncd);
}

static ios_reply_t ncd_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   ncd_device_t *const ncd        = (ncd_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   uint32_t result                = 0;
   uint32_t result_vector         = 0;

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_NET, __FILE__, __LINE__,
         "NET_NCD_MANAGE IOCtlV: %#x", (unsigned)request->request);

   switch (request->request)
   {
      case NCD_LOCKWIRELESSDRIVER:
         if (!ios_ioctlv_has(request, 0, 1) || request->io_vectors[0].size < 8)
            return ios_reply(IPC_EINVAL);
         if (ncd->lock_fd != 0)
         {
            result = (uint32_t)IPC_EINVAL;
         }
         else
         {
            /* NCD writes the internal address of the request's descriptor. The descriptor does as
             * well, for it is positive too. */
            ncd->lock_fd = request->base.fd;
            mem_write_u32(memory, request->base.fd, request->io_vectors[0].address + 4);
         }
         break;

      case NCD_UNLOCKWIRELESSDRIVER:
         if (!ios_ioctlv_has(request, 1, 1) || request->in_vectors[0].size < 4
               || request->io_vectors[0].size < 4)
            return ios_reply(IPC_EINVAL);
         if (ncd->lock_fd == mem_read_u32(memory, request->in_vectors[0].address))
            ncd->lock_fd = 0;
         else
            result = (uint32_t)-3;
         break;

      case NCD_READCONFIG:
         read_config(ncd);
         mem_copy_to_emu(memory, ios_io_vector(request, 0)->address, ncd->config,
               sizeof(ncd->config));
         break;

      case NCD_GETCONFIG:
         mem_copy_to_emu(memory, ios_io_vector(request, 0)->address, ncd->config,
               sizeof(ncd->config));
         result_vector = 1;
         break;

      case NCD_SETCONFIG:
      case NCD_WRITECONFIG:
         mem_copy_from_emu(memory, ncd->config, ios_in_vector(request, 0)->address,
               sizeof(ncd->config));
         if (request->request == NCD_WRITECONFIG)
            write_config(ncd);
         break;

      case NCD_GETLINKSTATUS:
         /* Always connected */
         mem_write_u32(memory, LINK_WIRED, ios_io_vector(request, 0)->address + 4);
         break;

      case NCD_GETWIRELESSMACADDRESS:
      {
         const common_mac_address_t mac = ios_mac_address();
         mem_copy_to_emu(memory, ios_io_vector(request, 1)->address, mac.bytes,
               sizeof(mac.bytes));
         break;
      }

      default:
         break;
   }

   mem_write_u32(memory, result, ios_io_vector(request, result_vector)->address);
   if (result_vector == 1)
      mem_write_u32(memory, result, ios_io_vector(request, result_vector)->address + 4);
   return ios_reply(IPC_SUCCESS);
}

static void ncd_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   ios_device_do_state(device, p);
   POINTER_WRAP_DO(p, ((ncd_device_t*)device)->lock_fd);
}

ios_device_t *ios_ncd_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, ncd_do_state, NULL, NULL, NULL, NULL, NULL, NULL, ncd_ioctlv, NULL, false
   };
   ncd_device_t *const ncd = (ncd_device_t*)malloc(sizeof(*ncd));

   if (!ncd)
      return NULL;
   ios_device_init(&ncd->base, &ops, kernel, "/dev/net/ncd/manage", IOS_DEVICE_STATIC);
   ncd->lock_fd = 0;
   read_config(ncd);
   return &ncd->base;
}
