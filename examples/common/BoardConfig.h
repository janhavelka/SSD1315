// Pins and panel of the examples, for Arduino and ESP-IDF. Change them for your board.
#pragma once

#include <ssd1315/Config.h>

// 0x3C with SA0 at GND, 0x3D with SA0 at VDD. Also as build define.
#ifndef SSD1315_I2C_ADDRESS
#define SSD1315_I2C_ADDRESS 0x3C
#endif

namespace board {

constexpr int I2C_SDA = 8;
constexpr int I2C_SCL = 9;
static_assert(SSD1315_I2C_ADDRESS == 0x3C || SSD1315_I2C_ADDRESS == 0x3D, "An SSD1315 has the address 0x3C or 0x3D");

/// Size and electrical settings of the panel. For a module that the library knows call applyPanelProfile() here.
inline SSD1315::Config panel() {
  SSD1315::Config config;  // 128x64 with the charge pump of the chip
  config.i2cAddress = SSD1315_I2C_ADDRESS;
  return config;
}

}  // namespace board
