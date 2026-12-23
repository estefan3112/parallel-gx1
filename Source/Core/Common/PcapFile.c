/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/PcapFile.h"

#include "Common/Timer.h"
#include "Common/FrameClock.h"

#define PCAP_MAGIC 0xa1b2c3d4u
#define PCAP_VERSION_MAJOR 2
#define PCAP_VERSION_MINOR 4
#define PCAP_CAPTURE_LENGTH 65535

/* Both headers are written as the host has them: the PCAP format is endian independent. Every
 * field is naturally aligned, so neither struct has padding. */
typedef struct pcap_header
{
   uint32_t magic_number;
   uint16_t version_major;
   uint16_t version_minor;
   int32_t tz_offset;       /* Offset in seconds from the GMT timezone. */
   uint32_t ts_accuracy;    /* In practice, 0. */
   uint32_t capture_length; /* Size at which we truncate packets. */
   uint32_t data_link_type;
} pcap_header_t;

typedef struct pcap_record_header
{
   uint32_t ts_sec;
   uint32_t ts_usec;
   uint32_t size_in_file; /* Size after eventual truncation. */
   uint32_t real_size;    /* Size before eventual truncation. */
} pcap_record_header_t;

typedef char pcap_header_size_check[sizeof(pcap_header_t) == 24 ? 1 : -1];
typedef char pcap_record_header_size_check[sizeof(pcap_record_header_t) == 16 ? 1 : -1];

bool common_pcap_open(common_pcap_t *pcap, const char *path, uint32_t link_type)
{
   pcap_header_t hdr;
   common_pcap_close(pcap);
   pcap->fp = rfile_open(path, "wb");
   if (!pcap->fp)
      return false;
   hdr.magic_number = PCAP_MAGIC;
   hdr.version_major = PCAP_VERSION_MAJOR;
   hdr.version_minor = PCAP_VERSION_MINOR;
   hdr.tz_offset = 0;
   hdr.ts_accuracy = 0;
   hdr.capture_length = PCAP_CAPTURE_LENGTH;
   hdr.data_link_type = link_type;
   rfile_write(pcap->fp, &hdr, sizeof(hdr));
   return true;
}

void common_pcap_close(common_pcap_t *pcap)
{
   rfile_close(pcap->fp);
   pcap->fp = NULL;
}

void common_pcap_add_packet(common_pcap_t *pcap, const void *head, size_t head_size,
      const void *tail, size_t tail_size)
{
   /* the boot's date, on the frontend's time (FrameClock.h) */
   const uint64_t now_us = (uint64_t)common_date_utc() * 1000000 + frame_clock_time_us();
   pcap_record_header_t rec_hdr;
   rec_hdr.ts_sec = (uint32_t)(now_us / 1000000);
   rec_hdr.ts_usec = (uint32_t)(now_us % 1000000);
   rec_hdr.size_in_file = (uint32_t)(head_size + tail_size);
   rec_hdr.real_size = rec_hdr.size_in_file;
   rfile_write(pcap->fp, &rec_hdr, sizeof(rec_hdr));
   rfile_write(pcap->fp, head, head_size);
   rfile_write(pcap->fp, tail, tail_size);
}
