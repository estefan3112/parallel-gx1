/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_IOSC_H
#define CORE_IOS_IOSC_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/ReturnCodes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* IOS's key store and what is done with the keys in it, much simpler than the real one as there
 * are only actual keys. The PID each of these takes is of the process that asks, which has to own
 * the objects. */

/* The objects there always are, by the same handles as on a Wii, as some of ES's commands take any
 * handle from the PPC. More on them: https://wiibrew.org/wiki/IOS/Syscalls */
#define IOSC_HANDLE_CONSOLE_KEY 0    /* the console's private ECC-233 key, to sign with */
#define IOSC_HANDLE_CONSOLE_ID 1
#define IOSC_HANDLE_FS_KEY 2         /* the NAND's AES-128 key */
#define IOSC_HANDLE_FS_MAC 3         /* the NAND's HMAC key */
#define IOSC_HANDLE_COMMON_KEY 4
#define IOSC_HANDLE_PRNG_KEY 5
#define IOSC_HANDLE_SD_KEY 6
#define IOSC_HANDLE_BOOT2_VERSION 7
#define IOSC_HANDLE_UNKNOWN_8 8
#define IOSC_HANDLE_UNKNOWN_9 9
#define IOSC_HANDLE_FS_VERSION 10
#define IOSC_HANDLE_NEW_COMMON_KEY 11 /* the Korean one */
#define IOSC_HANDLE_ROOT_KEY 0xfffffffu

/* Of an object. Savestates have these. */
#define IOSC_TYPE_SECRET_KEY 0
#define IOSC_TYPE_PUBLIC_KEY 1
#define IOSC_TYPE_DATA 3

#define IOSC_SUBTYPE_AES128 0
#define IOSC_SUBTYPE_MAC 1
#define IOSC_SUBTYPE_RSA2048 2
#define IOSC_SUBTYPE_ECC233 4
#define IOSC_SUBTYPE_DATA 5
#define IOSC_SUBTYPE_VERSION 6

#define IOSC_AES128_KEY_SIZE 16
#define IOSC_ECC_SIGNATURE_SIZE 60
/* An RSA-2048 key */
#define IOSC_MAX_KEY_SIZE 256
/* As many as the Wii's has, those above included */
#define IOSC_MAX_OBJECTS 32

typedef struct iosc_object
{
   bool in_use;
   uint8_t type;
   uint8_t subtype;
   uint8_t data[IOSC_MAX_KEY_SIZE];
   uint32_t data_size;
   uint32_t misc_data; /* an ID or a version, or an RSA key's exponent as it is in memory */
   uint32_t owner_mask;
} iosc_object_t;

typedef struct iosc
{
   bool is_devkit;
   iosc_object_t objects[IOSC_MAX_OBJECTS];
   uint8_t console_signature[IOSC_ECC_SIGNATURE_SIZE];
   uint32_t ms_id;
   uint32_t ca_id;
   uint32_t console_key_id;
} iosc_t;

/* A console's of either kind, with the keys in keys.bin, a BootMii dump, when there is one */
void iosc_init(iosc_t *iosc, bool is_devkit);
void iosc_do_state(iosc_t *iosc, struct pointer_wrap *p);

/* The keys titles are encrypted with, by a ticket's common_key_index: their handles, and the keys
 * themselves, lent, which needs no key store */
#define IOSC_NUM_COMMON_KEYS 2
extern const uint32_t iosc_common_key_handles[IOSC_NUM_COMMON_KEYS];
const uint8_t *iosc_common_key(bool is_devkit, unsigned index);

ios_return_code_t iosc_create_object(iosc_t *iosc, uint32_t *handle, uint8_t type,
      uint8_t subtype, uint32_t pid);
ios_return_code_t iosc_delete_object(iosc_t *iosc, uint32_t handle, uint32_t pid);
/* The PIDs in owner get to use it as well, but for the first three */
ios_return_code_t iosc_set_owner(iosc_t *iosc, uint32_t handle, uint32_t owner, uint32_t pid);

/* An AES key into an object, or one that is encrypted with another object's */
ios_return_code_t iosc_import_secret_key(iosc_t *iosc, uint32_t handle, const uint8_t *key,
      uint32_t pid);
ios_return_code_t iosc_import_encrypted_key(iosc_t *iosc, uint32_t handle,
      uint32_t decrypt_handle, uint8_t *iv, const uint8_t *encrypted_key, uint32_t pid);
/* A public key into an object made for that kind; an RSA key has an exponent of 4 bytes */
ios_return_code_t iosc_import_public_key(iosc_t *iosc, uint32_t handle, const uint8_t *key,
      const uint8_t *exponent, uint32_t pid);
/* The key of a whole certificate, when the signer did sign it */
ios_return_code_t iosc_import_certificate(iosc_t *iosc, const uint8_t *cert, uint32_t signer,
      uint32_t handle, uint32_t pid);

/* AES-CBC, in place too. A size that is not of whole blocks leaves out and iv as they were. */
ios_return_code_t iosc_encrypt(const iosc_t *iosc, uint32_t handle, uint8_t *iv,
      const uint8_t *in, size_t size, uint8_t *out, uint32_t pid);
ios_return_code_t iosc_decrypt(const iosc_t *iosc, uint32_t handle, uint8_t *iv,
      const uint8_t *in, size_t size, uint8_t *out, uint32_t pid);
/* Decrypts a key in place that was encrypted for this console alone, with the secret it shares with
 * the owner of an ECC key */
void iosc_decrypt_shared(const iosc_t *iosc, const uint8_t *public_key, uint8_t *iv,
      uint8_t *key);

/* Whether the signer's key made this signature of a SHA-1 hash */
ios_return_code_t iosc_verify(const iosc_t *iosc, const uint8_t *sha1, uint32_t signer,
      const uint8_t *signature, size_t signature_size, uint32_t pid);

/* The console's */
uint32_t iosc_device_id(const iosc_t *iosc);
bool iosc_has_default_id(const iosc_t *iosc);
/* Its certificate, an es_cert_ecc_t */
void iosc_device_certificate(const iosc_t *iosc, uint8_t *cert);
/* Signs data for a title: the signature, and the title's certificate that the console signed. They
 * are written before data is read. */
void iosc_sign(const iosc_t *iosc, uint8_t *signature, uint8_t *cert, uint64_t title_id,
      const uint8_t *data, size_t size);

RETRO_END_DECLS

#endif
