/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the microcodes share: each is a struct that begins with a dsp_ucode_t, and the functions
 * in its dsp_ucode_ops_t. */

#ifndef CORE_HW_DSPHLE_UCODES_H
#define CORE_HW_DSPHLE_UCODES_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/HW/DSPHLE/DSPHLE.h"

RETRO_BEGIN_DECLS

struct memory_manager;
struct pointer_wrap;

/* Task-management mails, used for uCode switching. The DSP sends mail with 0xDCD1 in the high
 * word to the CPU to report its status. The CPU reacts in different ways for different mails.
 * Also, Zelda uCode titles use a slightly different handler compared to AX uCode titles. Libogc's
 * mail handler is based on the AX one. */
#define TASK_MAIL_MASK   0xFFFF0000u
#define TASK_MAIL_TO_CPU 0xDCD10000u
/* Triggers a callback. No response is sent. */
#define DSP_INIT (TASK_MAIL_TO_CPU | 0x0000)
/* Triggers a callback. No response is sent. */
#define DSP_RESUME (TASK_MAIL_TO_CPU | 0x0001)
/* If the current task is canceled by the CPU, the CPU processes this mail as if it were DSP_DONE
 * instead. Otherwise, it is handled differently for Zelda uCode games and AX games.
 * On Zelda uCode, the CPU will always respond with MAIL_NEW_UCODE.
 * On AX uCode, the CPU will respond with MAIL_NEW_UCODE if it has a new task, and otherwise
 * will use MAIL_CONTINUE. */
#define DSP_YIELD (TASK_MAIL_TO_CPU | 0x0002)
/* Triggers a callback. The response is handled differently for Zelda uCode games and AX games.
 * On Zelda uCode, the CPU will always respond with MAIL_NEW_UCODE.
 * On AX uCode, the CPU will respond with MAIL_NEW_UCODE if there is a new task, and otherwise
 * will use MAIL_RESET if the finished task was the only task. */
#define DSP_DONE (TASK_MAIL_TO_CPU | 0x0003)
/* Triggers a callback. No response is sent. */
#define DSP_SYNC (TASK_MAIL_TO_CPU | 0x0004)
/* Used by Zelda uCode only. Its titles will send MAIL_NEW_UCODE if they have a task to execute
 * (e.g. the card uCode), and otherwise MAIL_CONTINUE. */
#define DSP_FRAME_END (TASK_MAIL_TO_CPU | 0x0005)

/* The CPU will send a mail prefixed with 0xCDD1 in the high word in response. */
#define TASK_MAIL_TO_DSP 0xCDD10000u
/* On AX, this sends DSP_RESUME and then returns to normal execution. On Zelda, this immediately
 * HALTs. Other uCodes (e.g. Card, GBA) do not implement (and instead ignore) this mail.
 * This mail does not seem to be sent in practice. */
#define MAIL_RESUME (TASK_MAIL_TO_DSP | 0x0000)
/* Starts populating info for a new uCode (see dsp_ucode_prepare_boot and upload_in_progress).
 * The current uCode's state can optionally be saved, although the Card and GBA uCode do not
 * support this (as there is no reason to reload their old state). */
#define MAIL_NEW_UCODE (TASK_MAIL_TO_DSP | 0x0001)
/* Immediately switches to ROM uCode. Implemented by the Zelda uCode, but the Zelda uCode task
 * handler doesn't seem to send it. */
#define MAIL_RESET (TASK_MAIL_TO_DSP | 0x0002)
/* Jumps back to the main loop. Not implemented by all uCode (in particular Card and GBA which do
 * not have a main loop). */
#define MAIL_CONTINUE (TASK_MAIL_TO_DSP | 0x0003)

/* A kind of microcode. The bytes of one are zeros before construct, which may be NULL, as
 * may update. */
typedef struct dsp_ucode_ops
{
   size_t size;
   void (*construct)(dsp_ucode_t *ucode);
   void (*initialize)(dsp_ucode_t *ucode);
   void (*handle_mail)(dsp_ucode_t *ucode, u32 mail);
   void (*update)(dsp_ucode_t *ucode);
   void (*do_state)(dsp_ucode_t *ucode, struct pointer_wrap *p);
} dsp_ucode_ops_t;

/* A microcode to be booted, as the CPU's mails tell of it; saved whole in states */
typedef struct dsp_next_ucode
{
   u32 mram_dest_addr;
   u16 mram_size;
   u16 mram_dram_addr;
   u32 iram_mram_addr;
   u16 iram_size;
   u16 iram_dest;
   u16 iram_startpc;
   u32 dram_mram_addr;
   u16 dram_size;
   u16 dram_dest;
} dsp_next_ucode_t;

struct dsp_ucode
{
   const dsp_ucode_ops_t *ops;
   dsp_hle_t *hle;
   dsp_mail_handler_t *mail_handler;
   struct memory_manager *memory;

   /* which one it is, for loading states and for variations within certain ucodes */
   u32 crc;

   /* set by a ucode to have the next mails go to dsp_ucode_prepare_boot, which clears it when it
    * has them all */
   bool upload_in_progress;
   bool needs_resume_mail;
   int next_ucode_steps;
   dsp_next_ucode_t next_ucode;
};

/* Takes a mail about the next microcode, and boots that with the last one. The ucode may be gone
 * after this. */
void dsp_ucode_prepare_boot(dsp_ucode_t *ucode, u32 mail);
/* Whether the ucode was swapped back in since this was last asked: some (notably zelda) are to
 * send a resume mail then. */
bool dsp_ucode_needs_resume_mail(dsp_ucode_t *ucode);
void dsp_ucode_do_state_shared(dsp_ucode_t *ucode, struct pointer_wrap *p);
/* An update that raises the interrupt as long as there are mails to read */
void dsp_ucode_update_interrupt(dsp_ucode_t *ucode);
/* The microcode of @crc, which came from @size bytes at @code, dumped if that is asked for */
void dsp_ucode_dump(const u8 *code, u32 size, u32 crc);

/* Computes two 32 bit integers to be returned to the game, based on the
 * provided crypto parameters at the provided MRAM address. The integers are
 * written back to RAM at the dest address provided in the crypto parameters. */
void dsp_ucode_process_gba_crypto(struct memory_manager *memory, u32 address);

extern const dsp_ucode_ops_t dsp_ucode_gba;
extern const dsp_ucode_ops_t dsp_ucode_ax;
extern const dsp_ucode_ops_t dsp_ucode_axwii;
extern const dsp_ucode_ops_t dsp_ucode_zelda;
extern const dsp_ucode_ops_t dsp_ucode_asnd;
extern const dsp_ucode_ops_t dsp_ucode_aesnd;

/* ---- The versions of libasnd's microcode (ASnd.c) */

/* November 14, 2008 version (padded to 0x05a0 bytes) - initial release
 * https://github.com/devkitPro/libogc/compare/c76d8b851fafc11b0a5debc0b40842929d5a5825~...353a44f038e75e5982eb550173ec8127ab35e3e3 */
#define ASND_2008 0x8d69a19b
/* February 5, 2009 version (padded to 0x05c0 bytes) - added MAIL_TERMINATE
 * https://github.com/devkitPro/libogc/compare/1925217ffb4c97cbee5cf21fa3c0231029b340e2~...3b1f018dbe372859a43bff8560e2525f6efa4433 */
#define ASND_2009 0xcc2fd441
/* June 11, 2011 version (padded to 0x0620 bytes) - added new sample formats, which shifted flags
 * Note that the source include in the repo does not match the compiled binary exactly; the
 * compiled version differs by using asl instead of lsl, $acc1 instead of $acc0, and $ac0.l
 * instead of $ac0.m in various locations, as well as having the "jmp out_samp" line uncommented
 * in stereo_16bits_le. None of these result in a behavior difference, from the source, though.
 * Note that gcdsptool was also updated, which results in some differences in the source that
 * don't actually correspond to different instructions (e.g. s40 was renamed to s16)
 * https://github.com/devkitPro/libogc/commit/b1b8ecab3af3745c8df0b401abd512bdf5fcc011 */
#define ASND_2011 0xa81582e2
/* June 12, 2020 version (0x0606 bytes) - libogc switched to compiling the ucode at build time
 * instead of including a pre-compiled version in the repo, so this now corresponds to the code
 * provided in the repo. There appear to be no behavior differences from the 2011 version.
 * https://github.com/devkitPro/libogc/compare/bfb705fe1607a3031d18b65d603975b68a1cffd4~...d20f9bdcfb43260c6c759f4fb98d724931443f93 */
#define ASND_2020 0xdbbeeb61
/* Variant of the above used in libogc-rice and libogc2 starting on December 11, 2020 and padded
 * to 0x0620 bytes. These forks have gcdsptool generate a header file instead of a bin file
 * (followed by bin2o), so padding is still applied (for libogc-rice, the header is manually
 * generated, while libogc2 generates it as part of the build process).
 * https://github.com/extremscorner/libogc2/commit/80e01cbd8ead0370d98e092b426f851f21175e60
 * https://github.com/extremscorner/libogc2/commit/0b64f879808953d80ba06501a1c079b0fbf017d2
 * https://github.com/extremscorner/libogc-rice/commit/ce22c3269699fdbd474f2f28ca2ffca211954659 */
#define ASND_2020_PAD 0xbad876ef
/* Variant used in Desert Bus v1.04 - this is based off of the code in libogc (as it existed in
 * 2011, even though that code only became used in 2020), but the left and right channels are
 * swapped (with the left channel coming before the right channel, which is the the conventional
 * behavior). Padded to 0x0620 bytes. */
#define ASND_DESERT_BUS_2011 0xfa9c576f
/* Variant used in Desert Bus v1.05 - this is the same as the previous version, except 4 junk
 * instructions were added to the start, which do not change behavior in any way. Padded to 0x0620
 * bytes. */
#define ASND_DESERT_BUS_2012 0x614dd145
/* March 22, 2024 version (0x0606 bytes) - libogc fixed left and right channels being reversed,
 * which apparently has been the case from the start but was not obvious in earlier testing
 * because of the oggplayer sample using a mono sound file.
 * https://github.com/devkitPro/libogc/commit/a0b4b5680944ee7c2ae1b7af63a721623c1a6b69 */
#define ASND_2024 0x5dbf8bf1
/* March 22, 2024 version (padded to 0x0620 bytes) - same as above, but padded as it's used by
 * libogc2 and libogc-rice.
 * https://github.com/extremscorner/libogc2/commit/f3fd10635d4b3fbc6ee03cec335eeb2a2237fd56
 * https://github.com/extremscorner/libogc-rice/commit/5ebbf8b96d7433bc2af9e882f730e67a5eb20f00 */
#define ASND_2024_PAD 0x373a950e

/* ---- The versions of libaesnd's microcode (AESnd.c) */

/* June 5, 2010 version (padded to 0x03e0 bytes) - initial release
 * First included with libogc 1.8.4 on October 3, 2010: https://devkitpro.org/viewtopic.php?t=2249
 * https://github.com/devkitPro/libogc/blob/b5fdbdb069c45584aa4dfd950a136a8db9b1144c/libaesnd/dspcode/dspmixer.s */
#define AESND_2010 0x008366af
/* April 11, 2012 version (padded to 0x03e0 bytes) - swapped input channels
 * First included with libogc 1.8.11 on April 22, 2012: https://devkitpro.org/viewtopic.php?t=3094
 * https://github.com/devkitPro/libogc/commit/8f188e12b6a3d8b5a0d49a109fe6a3e4e1702aab */
#define AESND_2012 0x078066ab
/* Modified version used by EDuke32 Wii (padded to 0x03e0 bytes) - added unsigned 8-bit formats;
 * broke the mono formats. The patch is based on the 2010 version, but it also includes the 2012
 * input channel swap change. https://dukeworld.duke4.net/eduke32/wii/library_source_code/ */
#define AESND_EDUKE32 0x5ad4d933
/* June 14, 2020 version (0x03e6 bytes) - added unsigned formats
 * First included with libogc 2.1.0 on June 15, 2020: https://devkitpro.org/viewtopic.php?t=9079
 * https://github.com/devkitPro/libogc/commit/eac8fe2c29aa790d552dd6166a1fb195dfdcb825 */
#define AESND_2020 0x84c680a9
/* Padded version of the above (0x0400 bytes), added to libogc-rice on June 16, 2012 (that's the
 * commit author date; the commit date is November 24, 2016) and libogc2 on 25 May 2020. Used by
 * Not64 and OpenTTD (starting with the December 1, 2012 release).
 * https://github.com/extremscorner/libogc-rice/commit/cfddd4f3bec77812d6d333954e39d401d2276cd8
 * https://github.com/extremscorner/libogc2/commit/89ae39544e22f720a9c986af3524f7e6f20e7293 */
#define AESND_2020_PAD 0xa02a6131
/* July 19, 2022 version (padded to 0x0400 bytes) - fixed MAIL_TERMINATE. This padded version
 * is only in libogc2 and libogc-rice (which generate a padded header file).
 * https://github.com/extremscorner/libogc2/commit/38edc9db93232faa612f680c91be1eb4d95dd1c6 */
#define AESND_2022_PAD 0x2e5e4100
/* March 13, 2023 version (0x03e8 bytes) - fixed MAIL_TERMINATE. This is the same fix as the
 * above version, and was released in regular libogc 2.4.0 on April 17, 2023.
 * https://github.com/devkitPro/libogc/commit/a7e4bcd3ad4477d8dfc3aa196cfeb10cf195cd6a */
#define AESND_2023 0x002e5e41

/* ---- A mixed sample saturated to 16 bits */

static INLINE s32 dsp_saturate_s16(s64 sample)
{
   return sample < -0x8000 ? -0x8000 : sample > 0x7FFF ? 0x7FFF : (s32)sample;
}

RETRO_END_DECLS

#endif
