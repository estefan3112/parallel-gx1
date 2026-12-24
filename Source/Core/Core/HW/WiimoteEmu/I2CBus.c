/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/I2CBus.h"

void wm_i2c_bus_init(wm_i2c_bus_t *bus)
{
   memset(bus, 0, sizeof(*bus));
}

void wm_i2c_bus_add_slave(wm_i2c_bus_t *bus, wm_i2c_slave_t *slave)
{
   if (bus->slave_count < WM_I2C_MAX_SLAVES)
      bus->slaves[bus->slave_count++] = slave;
}

void wm_i2c_bus_remove_slave(wm_i2c_bus_t *bus, wm_i2c_slave_t *slave)
{
   int kept = 0;
   int i;
   for (i = 0; i < bus->slave_count; i++)
   {
      if (bus->slaves[i] != slave)
         bus->slaves[kept++] = bus->slaves[i];
   }
   bus->slave_count = kept;
}

void wm_i2c_bus_reset(wm_i2c_bus_t *bus)
{
   bus->slave_count = 0;
}

int wm_i2c_bus_read(wm_i2c_bus_t *bus, uint8_t slave_addr, uint8_t addr, int count,
                    uint8_t *data_out)
{
   int i;
   for (i = 0; i < bus->slave_count; i++)
   {
      wm_i2c_slave_t *const slave = bus->slaves[i];
      const int bytes_read = slave->ops->read(slave, slave_addr, addr, count, data_out);

      /* A slave responded, we are done. */
      if (bytes_read)
         return bytes_read;
   }
   return 0;
}

int wm_i2c_bus_write(wm_i2c_bus_t *bus, uint8_t slave_addr, uint8_t addr, int count,
                     const uint8_t *data_in)
{
   int i;
   for (i = 0; i < bus->slave_count; i++)
   {
      wm_i2c_slave_t *const slave = bus->slaves[i];
      const int bytes_written = slave->ops->write(slave, slave_addr, addr, count, data_in);

      /* A slave responded, we are done. */
      if (bytes_written)
         return bytes_written;
   }
   return 0;
}
