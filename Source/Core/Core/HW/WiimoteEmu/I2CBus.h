/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_I2CBUS_H
#define CORE_HW_WIIMOTEEMU_I2CBUS_H

#include <stdint.h>
#include <string.h>

#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* Every slave's register block is 0x100 bytes. */
#define WM_I2C_REGISTER_SIZE 0x100
/* The Wii Remote's bus holds the speaker, the camera and the extension. */
#define WM_I2C_MAX_SLAVES 4

typedef struct wm_i2c_slave wm_i2c_slave_t;

/* A read or write of count bytes at addr: the bytes the slave answered with, 0 when the slave
 * address is not its own */
typedef struct wm_i2c_slave_ops
{
   int (*read)(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
               uint8_t *data_out);
   int (*write)(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                const uint8_t *data_in);
} wm_i2c_slave_ops_t;

struct wm_i2c_slave
{
   const wm_i2c_slave_ops_t *ops;
};

typedef struct wm_i2c_bus
{
   /* Unowned */
   wm_i2c_slave_t *slaves[WM_I2C_MAX_SLAVES];
   int slave_count;
} wm_i2c_bus_t;

void wm_i2c_bus_init(wm_i2c_bus_t *bus);
void wm_i2c_bus_add_slave(wm_i2c_bus_t *bus, wm_i2c_slave_t *slave);
void wm_i2c_bus_remove_slave(wm_i2c_bus_t *bus, wm_i2c_slave_t *slave);
void wm_i2c_bus_reset(wm_i2c_bus_t *bus);
/* The first slave to answer does; 0 for none */
int wm_i2c_bus_read(wm_i2c_bus_t *bus, uint8_t slave_addr, uint8_t addr, int count,
                    uint8_t *data_out);
int wm_i2c_bus_write(wm_i2c_bus_t *bus, uint8_t slave_addr, uint8_t addr, int count,
                     const uint8_t *data_in);

/* A register block's bytes at addr, up to its end */
static INLINE int wm_i2c_raw_read(const void *reg_data, uint8_t addr, int count, uint8_t *data_out)
{
   /* TODO: addr wraps around after 0xff */
   const uint8_t *src = (const uint8_t *)reg_data + addr;
   const int available = WM_I2C_REGISTER_SIZE - addr;
   if (count > available)
      count = available;
   memcpy(data_out, src, count);
   return count;
}

static INLINE int wm_i2c_raw_write(void *reg_data, uint8_t addr, int count, const uint8_t *data_in)
{
   /* TODO: addr wraps around after 0xff */
   uint8_t *dst = (uint8_t *)reg_data + addr;
   const int available = WM_I2C_REGISTER_SIZE - addr;
   if (count > available)
      count = available;
   memcpy(dst, data_in, count);
   return count;
}

RETRO_END_DECLS

#endif
