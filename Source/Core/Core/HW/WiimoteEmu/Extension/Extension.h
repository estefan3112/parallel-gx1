/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_EXTENSION_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_EXTENSION_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/PointerWrapC.h"
#include "Core/HW/WiimoteEmu/Encryption.h"
#include "Core/HW/WiimoteEmu/ExtensionPort.h"
#include "Core/HW/WiimoteEmu/I2CBus.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"

RETRO_BEGIN_DECLS

typedef struct wm_desired_extension_state wm_desired_extension_state_t;

typedef struct wm_extension_ops
{
   /* Used by the wiimote to detect extension changes.
    * The normal extensions short this pin so it's always connected,
    * but M+ does some tricks with it during activation. */
   bool (*read_device_detect_pin)(const wm_extension_t *extension);
   void (*reset)(wm_extension_t *extension);
   void (*do_state)(wm_extension_t *extension, pointer_wrap_t *p);
   void (*build_desired_state)(wm_extension_t *extension, wm_desired_extension_state_t *target);
   void (*update)(wm_extension_t *extension, const wm_desired_extension_state_t *target);
   /* Frees an extension its constructor made */
   void (*destroy)(wm_extension_t *extension);
} wm_extension_ops_t;

/* Something on the Wii Remote's extension port: an attachment of the Wii Remote's extension
 * group, and a slave of the bus it is attached to */
struct wm_extension
{
   /* First: the extension is the attachment's container */
   cemu_container_t container;
   wm_i2c_slave_t slave;
   const wm_extension_ops_t *ops;
   /* A literal the extension lends */
   const char *name;
};

/* Its container, as an attachment holds it, null for null */
static INLINE wm_extension_t *wm_extension_from_container(cemu_container_t *container)
{
   return (wm_extension_t *)container;
}

static INLINE wm_extension_t *wm_extension_from_slave(wm_i2c_slave_t *slave)
{
   return (wm_extension_t *)((char *)slave - offsetof(wm_extension_t, slave));
}

/* Starts the container and the slave: an extension's constructor calls it first */
void wm_extension_init(wm_extension_t *extension, const wm_extension_ops_t *ops,
                       const wm_i2c_slave_ops_t *slave_ops, const char *name);
/* Ends what wm_extension_init started */
void wm_extension_deinit(wm_extension_t *extension);

static INLINE bool wm_extension_read_device_detect_pin(const wm_extension_t *extension)
{
   return extension->ops->read_device_detect_pin(extension);
}

static INLINE void wm_extension_reset(wm_extension_t *extension)
{
   extension->ops->reset(extension);
}

static INLINE void wm_extension_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   extension->ops->do_state(extension, p);
}

static INLINE void wm_extension_build_desired_state(wm_extension_t *extension,
                                                    wm_desired_extension_state_t *target)
{
   extension->ops->build_desired_state(extension, target);
}

static INLINE void wm_extension_update(wm_extension_t *extension,
                                       const wm_desired_extension_state_t *target)
{
   extension->ops->update(extension, target);
}

/* No extension: nothing answers on the bus */
wm_extension_t *wm_extension_none_new(void);

/* ---- Encrypted extensions ---- */

#define WM_ENCRYPTED_EXTENSION_I2C_ADDR 0x52
#define WM_EXTENSION_CONTROLLER_DATA_BYTES 21
#define WM_EXTENSION_CALIBRATION_CHECKSUM_BYTES 2

typedef struct wm_encrypted_register
{
   /* 21 bytes of possible extension data */
   uint8_t controller_data[WM_EXTENSION_CONTROLLER_DATA_BYTES];
   uint8_t unknown2[11];
   /* address 0x20 */
   uint8_t calibration[0x10];
   uint8_t unknown3[0x10];
   /* address 0x40 */
   uint8_t encryption_key_data[0x10];
   uint8_t unknown4[0xA0];
   /* address 0xF0 */
   uint8_t encryption;
   uint8_t unknown5[0x9];
   /* address 0xFA */
   uint8_t identifier[6];
} wm_encrypted_register_t;

#define WM_ENCRYPTED_REGISTER_KEY_OFFSET 0x40

/* An extension whose register reads are encrypted once the game asks */
typedef struct wm_encrypted_extension
{
   wm_extension_t base;
   wm_encryption_key_t ext_key;
   wm_encrypted_register_t reg;
   bool is_key_dirty;
   /* Which key generation the extension uses */
   bool third_party;
} wm_encrypted_extension_t;

/* The slave ops every encrypted extension shares */
extern const wm_i2c_slave_ops_t wm_encrypted_extension_slave_ops;

void wm_encrypted_extension_init(wm_encrypted_extension_t *extension, const wm_extension_ops_t *ops,
                                 const char *name, bool third_party);
/* The base parts of the ops */
bool wm_encrypted_extension_read_device_detect_pin(const wm_extension_t *extension);
void wm_encrypted_extension_reset(wm_extension_t *extension);
void wm_encrypted_extension_do_state(wm_extension_t *extension, pointer_wrap_t *p);
/* Frees an extension with nothing beyond its groups to end */
void wm_encrypted_extension_destroy(wm_extension_t *extension);

/* A typed group the extension holds */
cemu_group_t *wm_extension_add_group(wm_extension_t *extension, cemu_group_t *group);
cemu_group_t *wm_extension_add_buttons(wm_extension_t *extension, const char *name);

/* Checksum is a sum of the previous bytes plus a magic value (0x55).
 * Extension calibration data has a 2nd checksum byte which is
 * the magic value (0x55) added to the previous checksum byte. */
void wm_update_calibration_checksum(uint8_t *data, size_t size, int cksum_bytes);

/* The desired data into the register's controller data, or zeros for none */
void wm_default_extension_update(wm_encrypted_register_t *reg, const void *desired, size_t size);

/* A state in [-1, 1] onto an integer: -1 to neg_1, 0 to zero, 1 to pos_1, rounded half away
 * from zero; the caller casts it to its type as MapFloat's would */
static INLINE int64_t wm_map_float(double input, int zero, int neg_1, int pos_1)
{
   if (input > 0)
      return (int64_t)llround((pos_1 - zero) * input + zero);
   return (int64_t)llround((zero - neg_1) * input + zero);
}

RETRO_END_DECLS

#endif
