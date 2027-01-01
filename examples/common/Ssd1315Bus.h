// The I2C callback of the driver on the shared bus of testkit/, for Arduino and ESP-IDF.
#pragma once

#include <ssd1315/Config.h>

#include "testkit/testkit_i2c.h"

namespace ssd1315_bus {

inline SSD1315::TransportResult answer(const testkit::I2cResult& r) {
  using SSD1315::TransportResult;
  if (r.ok()) return TransportResult::Ok();
  if (r.cause == testkit::I2cCause::Timeout) return TransportResult::Timeout(r.raw);  // also a lock that was not free
  if (r.cause == testkit::I2cCause::Nack) return TransportResult::NackAddress(r.raw);  // only from probe()
  return TransportResult::BusError(r.raw);  // also a missing acknowledge: the framework does not say which byte had none
}
inline SSD1315::TransportResult write(uint8_t address, const uint8_t* data, size_t size, uint32_t limitMs, void* user) {
  return answer(static_cast<testkit::I2cBus*>(user)->write(address, data, size, limitMs));
}

/// The bus must live as long as the driver uses it.
inline void connect(SSD1315::Config& config, testkit::I2cBus& bus) {
  config.i2cWrite = write;
  config.i2cUser = &bus;
  config.maxWriteBytes = 129;  // one page and its control byte
}

}  // namespace ssd1315_bus
