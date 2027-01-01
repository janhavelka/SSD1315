// The bus of the PC tests with a model of the panel, or two.
#pragma once

#include <functional>

#include "../FakePanel.h"
#include "common/testkit/testkit_console.h"
#include "common/testkit/testkit_i2c.h"

/// All that a command can change in the panel, in one line. The RAM as a check sum.
inline std::string settingsOf(const FakePanel& p) {
  const unsigned numbers[] = {p.isOn, p.allOn, p.inverse, p.scrolls, p.mode, p.startLine, p.remap, p.scanDown, p.mux, p.offset, p.comPins, p.clock,
                              p.precharge, p.vcomh, p.contrast, p.iref, p.pump, p.fade, p.zoom, p.top, p.rows};
  std::string line;
  for (const unsigned number : numbers) line += std::to_string(number) + " ";
  return line + std::to_string(testkit::crc32(0, {reinterpret_cast<const char*>(p.ram), sizeof(p.ram)}));
}

class ModelBus final : public testkit::I2cBus {
 public:
  ModelBus(FakePanel& chip, std::function<uint32_t()> now) : chip_(chip), now_(now) {}

  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t*, size_t, uint32_t) override {
    if (beforeTransfer) beforeTransfer(transfers);
    const bool fails = transfers++ - failFrom < failures;
    if (fails && !chipHears) return result(testkit::I2cCause::Timeout);
    FakePanel* const panel = address == chip_.address ? &chip_ : second && address == second->address ? second : nullptr;
    if (isDead || !panel) return result(testkit::I2cCause::Error);
    panel->nowMs = now_();
    panel->write(tx, txSize);
    if (afterTransfer) afterTransfer();
    return result(fails ? testkit::I2cCause::Timeout : testkit::I2cCause::Ok);
  }
  testkit::I2cResult probe(uint8_t address, uint32_t) override {
    if (beforeProbe) beforeProbe();
    return result(isDead ? testkit::I2cCause::Timeout : address == chip_.address || (second && address == second->address) ? testkit::I2cCause::Ok : testkit::I2cCause::Nack);
  }
  testkit::I2cReset reset(bool) override { return {lines, 0}; }

  FakePanel* second = nullptr;
  uint32_t transfers = 0;
  uint32_t failFrom = 0, failures = 0;  // these transfers end with a timeout
  bool chipHears = false;               // but the panel has taken them
  bool isDead = false;
  testkit::I2cLines lines = testkit::I2cLines::Free;
  std::function<void(uint32_t)> beforeTransfer;
  std::function<void()> afterTransfer, beforeProbe;

 private:
  static testkit::I2cResult result(testkit::I2cCause cause) {
    testkit::I2cResult r;
    r.cause = cause;
    r.sent = true;
    r.maybeNack = cause == testkit::I2cCause::Error;
    r.raw = cause == testkit::I2cCause::Ok ? 0 : cause == testkit::I2cCause::Timeout ? 263 : -1;
    return r;
  }
  FakePanel& chip_;
  std::function<uint32_t()> now_;
};
