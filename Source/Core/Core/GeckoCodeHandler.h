/* Copyright 2010-2017 Nuke, brkirch, Y.S, Kenobi, gamemasterplc
 * SPDX-License-Identifier: MIT */

/* The Gecko code handler, built into the core: the PowerPC code the game runs
 * each frame to apply the active Gecko codes. */

#ifndef GECKO_CODE_HANDLER_H
#define GECKO_CODE_HANDLER_H

#define GECKO_CODE_HANDLER_SIZE 2880

/* Installation address for codehandler.bin in the Game's RAM */
#define GECKO_INSTALLER_BASE_ADDRESS 0x80001800u
#define GECKO_INSTALLER_END_ADDRESS 0x80003000u
#define GECKO_ENTRY_POINT (GECKO_INSTALLER_BASE_ADDRESS + 0xA8)
/* If the GCT is max-length then this is the second word of the End code (0xF0000000 0x00000000)
 * If the table is shorter than the max-length then this address is unused / contains trash. */
#define GECKO_HLE_TRAMPOLINE_ADDRESS (GECKO_INSTALLER_END_ADDRESS - 4)

/* This forms part of a communication protocol with hle_gecko_code_handler.
 * Basically, codehandleronly.s doesn't use ICBI like it's supposed to when patching the
 * game's code. This results in the JIT happily ignoring all code patches for blocks that
 * are already compiled. The hack for getting around that is that the first 5 frames after
 * the handler is installed (0xD01F1BAD -> +5 -> 0xD01F1BB2) cause full ICache resets.
 *
 * hle_gecko_code_handler will increment this value 5 times then cease flushing the ICache to
 * preserve the emulation performance. */
#define GECKO_MAGIC_GAMEID 0xD01F1BADu

#ifdef __cplusplus
extern "C" {
#endif

extern const unsigned char gecko_code_handler[GECKO_CODE_HANDLER_SIZE];

#ifdef __cplusplus
}
#endif

#endif
