/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* PCAP is a standard file format for network capture files. This also extends to any capture
 * of packetized intercommunication data. A common_pcap_t holds the file it writes, in place:
 * common_pcap_open creates the capture file and writes its header, then packets are appended
 * to it. A zeroed common_pcap_t is closed. */

#ifndef COMMON_PCAPFILE_H
#define COMMON_PCAPFILE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/RFile.h"

RETRO_BEGIN_DECLS

enum
{
   COMMON_PCAP_LINK_ETHERNET = 1, /* IEEE 802.3 Ethernet */
   COMMON_PCAP_LINK_USER = 147    /* Reserved for internal use */
};

typedef struct common_pcap
{
   RFILE *fp;
} common_pcap_t;

/* Closes what pcap had open first; false where the file could not be made */
bool common_pcap_open(common_pcap_t *pcap, const char *path, uint32_t link_type);
void common_pcap_close(common_pcap_t *pcap);

/* One packet of head_size octets then tail_size more; tail may be NULL when tail_size is 0.
 * Not thread-safe: concurrent calls interleave their writes. */
void common_pcap_add_packet(common_pcap_t *pcap, const void *head, size_t head_size,
      const void *tail, size_t tail_size);

RETRO_END_DECLS

#endif
