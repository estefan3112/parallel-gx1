/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_UIDS_H
#define CORE_IOS_UIDS_H

/* IOS's processes, whose user and group are their number. The PPC's users are the titles, from
 * IOS_FIRST_PPC_UID on, with the system menu's (WII_SYSTEM_MENU_UID) the first. */
#define IOS_PID_KERNEL 0
#define IOS_PID_ES 1
#define IOS_PID_FS 2
#define IOS_PID_DI 3
#define IOS_PID_OH0 4
#define IOS_PID_OH1 5
#define IOS_PID_EHCI 6
#define IOS_PID_SDI 7
#define IOS_PID_USBETH 8
#define IOS_PID_NET 9
#define IOS_PID_WD 10
#define IOS_PID_WL 11
#define IOS_PID_KD 12
#define IOS_PID_NCD 13
#define IOS_PID_STM 14
#define IOS_PID_PPCBOOT 15
#define IOS_PID_SSL 16
#define IOS_PID_USB 17
#define IOS_PID_P2P 18
#define IOS_PID_UNKNOWN 19

#define IOS_FIRST_PPC_UID 0x1000u

#endif
