/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

#define ENCRYPTION_ENABLED 0xaa

static const char *extension_name(const cemu_container_t *container)
{
   return ((const wm_extension_t *)container)->name;
}

static void extension_destroy(cemu_container_t *container)
{
   wm_extension_t *const extension = wm_extension_from_container(container);
   extension->ops->destroy(extension);
}

/* As attachments: no controller state of their own */
static const cemu_container_ops_t extension_container_ops = {extension_name, extension_destroy,
                                                             NULL, NULL};

void wm_extension_init(wm_extension_t *extension, const wm_extension_ops_t *ops,
                       const wm_i2c_slave_ops_t *slave_ops, const char *name)
{
   cemu_container_init(&extension->container, &extension_container_ops);
   extension->slave.ops = slave_ops;
   extension->ops = ops;
   extension->name = name;
}

void wm_extension_deinit(wm_extension_t *extension)
{
   cemu_container_deinit(&extension->container);
}

cemu_group_t *wm_extension_add_group(wm_extension_t *extension, cemu_group_t *group)
{
   cemu_container_add_group(&extension->container, cemu_group_adopt(group));
   return group;
}

cemu_group_t *wm_extension_add_buttons(wm_extension_t *extension, const char *name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_buttons_init(group, name, name);
   return wm_extension_add_group(extension, group);
}

void wm_update_calibration_checksum(uint8_t *data, size_t size, int cksum_bytes)
{
   const uint8_t CALIBRATION_MAGIC_NUMBER = 0x55;
   const size_t cksum_start = size - cksum_bytes;
   uint8_t checksum = CALIBRATION_MAGIC_NUMBER;
   size_t i;

   for (i = 0; i < cksum_start; i++)
      checksum += data[i];

   for (; i < size; i++)
   {
      data[i] = checksum;
      checksum += CALIBRATION_MAGIC_NUMBER;
   }
}

void wm_default_extension_update(wm_encrypted_register_t *reg, const void *desired, size_t size)
{
   if (desired)
      memcpy(&reg->controller_data, desired, size);
   else
      memset(&reg->controller_data, 0, size);
}

/* ---- None ---- */

static bool none_read_device_detect_pin(const wm_extension_t *extension)
{
   (void)extension;
   return false;
}

static void none_build_desired_state(wm_extension_t *extension,
                                     wm_desired_extension_state_t *target)
{
   (void)extension;
   target->type = WM_EXTENSION_NONE;
}

static void none_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   /* Nothing needed. */
   (void)extension;
   (void)target;
}

static void none_reset(wm_extension_t *extension)
{
   /* Nothing needed. */
   (void)extension;
}

static void none_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   /* Nothing needed. */
   (void)extension;
   (void)p;
}

static void none_destroy(wm_extension_t *extension)
{
   wm_extension_deinit(extension);
   free(extension);
}

static int none_bus_read(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                         uint8_t *data_out)
{
   (void)slave;
   (void)slave_addr;
   (void)addr;
   (void)count;
   (void)data_out;
   return 0;
}

static int none_bus_write(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                          const uint8_t *data_in)
{
   (void)slave;
   (void)slave_addr;
   (void)addr;
   (void)count;
   (void)data_in;
   return 0;
}

static const wm_extension_ops_t none_ops = {none_read_device_detect_pin, none_reset,  none_do_state,
                                            none_build_desired_state,    none_update, none_destroy};
static const wm_i2c_slave_ops_t none_slave_ops = {none_bus_read, none_bus_write};

wm_extension_t *wm_extension_none_new(void)
{
   wm_extension_t *const extension = (wm_extension_t *)calloc(1, sizeof(*extension));
   if (!extension)
      abort();
   wm_extension_init(extension, &none_ops, &none_slave_ops, "None");
   return extension;
}

/* ---- Encrypted extensions ---- */

static int encrypted_bus_read(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                              uint8_t *data_out)
{
   wm_encrypted_extension_t *const ext = (wm_encrypted_extension_t *)wm_extension_from_slave(slave);
   int result;

   if (WM_ENCRYPTED_EXTENSION_I2C_ADDR != slave_addr)
      return 0;

   /* At 0x00, real hardware would update controller data here */

   result = wm_i2c_raw_read(&ext->reg, addr, count, data_out);

   /* Encrypt data read from extension register. */
   if (ENCRYPTION_ENABLED == ext->reg.encryption)
   {
      if (ext->is_key_dirty)
      {
         wm_generate_extension_key(&ext->ext_key, ext->reg.encryption_key_data, ext->third_party);
         ext->is_key_dirty = false;
      }

      wm_encryption_key_encrypt(&ext->ext_key, data_out, addr, (uint32_t)count);
   }

   return result;
}

static int encrypted_bus_write(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                               const uint8_t *data_in)
{
   wm_encrypted_extension_t *const ext = (wm_encrypted_extension_t *)wm_extension_from_slave(slave);
   const uint8_t key_data_begin = WM_ENCRYPTED_REGISTER_KEY_OFFSET;
   const uint8_t key_data_end = key_data_begin + 0x10;
   int result;

   if (WM_ENCRYPTED_EXTENSION_I2C_ADDR != slave_addr)
      return 0;

   result = wm_i2c_raw_write(&ext->reg, addr, count, data_in);

   if (addr + count > key_data_begin && addr < key_data_end)
   {
      /* FYI: Real extensions seem to require the key data written in specifically sized chunks.
       * We just run the key generation on all writes to the key area. */
      ext->is_key_dirty = true;
   }

   return result;
}

const wm_i2c_slave_ops_t wm_encrypted_extension_slave_ops = {encrypted_bus_read,
                                                             encrypted_bus_write};

void wm_encrypted_extension_init(wm_encrypted_extension_t *extension, const wm_extension_ops_t *ops,
                                 const char *name, bool third_party)
{
   wm_extension_init(&extension->base, ops, &wm_encrypted_extension_slave_ops, name);
   memset(&extension->ext_key, 0, sizeof(extension->ext_key));
   memset(&extension->reg, 0, sizeof(extension->reg));
   extension->is_key_dirty = true;
   extension->third_party = third_party;
}

bool wm_encrypted_extension_read_device_detect_pin(const wm_extension_t *extension)
{
   (void)extension;
   return true;
}

void wm_encrypted_extension_reset(wm_extension_t *extension)
{
   wm_encrypted_extension_t *const ext = (wm_encrypted_extension_t *)extension;

   /* Clear register state. */
   memset(&ext->reg, 0, sizeof(ext->reg));

   /* Clear encryption key state. */
   memset(&ext->ext_key, 0, sizeof(ext->ext_key));
   ext->is_key_dirty = true;
}

void wm_encrypted_extension_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   wm_encrypted_extension_t *const ext = (wm_encrypted_extension_t *)extension;

   pointer_wrap_do(p, &ext->reg, sizeof(ext->reg));

   /* No need to sync the key when we can just regenerate it. */
   if (pointer_wrap_is_read(p))
      ext->is_key_dirty = true;
}

void wm_encrypted_extension_destroy(wm_extension_t *extension)
{
   wm_extension_deinit(extension);
   free(extension);
}
