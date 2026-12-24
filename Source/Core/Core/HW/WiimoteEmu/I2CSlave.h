// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/HW/WiimoteEmu/I2CBus.h"

namespace WiimoteEmu
{
// A slave of the C bus written in C++: its ops call the virtual reads and writes
class I2CSlave : public wm_i2c_slave_t
{
protected:
  I2CSlave() { ops = &s_ops; }
  virtual ~I2CSlave() = default;

  virtual int BusRead(u8 slave_addr, u8 addr, int count, u8* data_out) = 0;
  virtual int BusWrite(u8 slave_addr, u8 addr, int count, const u8* data_in) = 0;

  static constexpr int REGISTER_SIZE = WM_I2C_REGISTER_SIZE;

  static int RawRead(void* reg_data, u8 addr, int count, u8* data_out)
  {
    return wm_i2c_raw_read(reg_data, addr, count, data_out);
  }

  static int RawWrite(void* reg_data, u8 addr, int count, const u8* data_in)
  {
    return wm_i2c_raw_write(reg_data, addr, count, data_in);
  }

private:
  static const wm_i2c_slave_ops_t s_ops;
};

inline const wm_i2c_slave_ops_t I2CSlave::s_ops = {
    [](wm_i2c_slave_t* slave, u8 slave_addr, u8 addr, int count, u8* data_out) {
      return static_cast<I2CSlave*>(slave)->BusRead(slave_addr, addr, count, data_out);
    },
    [](wm_i2c_slave_t* slave, u8 slave_addr, u8 addr, int count, const u8* data_in) {
      return static_cast<I2CSlave*>(slave)->BusWrite(slave_addr, addr, count, data_in);
    },
};
}  // namespace WiimoteEmu
