/// @file test_basic.cpp
/// @brief Native contract tests for SSD1315 lifecycle and health behavior.

#include <unity.h>
#include <cmath>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#include "SSD1315.h"
#include "../FakePanel.h"

namespace {

struct FakeBus {
  struct Transaction {
    uint8_t addr = 0;
    uint32_t timeoutMs = 0;
    size_t len = 0;
    size_t nops = 0;  // that came in front of the command
    bool truncated = false;
    uint8_t data[132] = {};
  };

  static constexpr size_t MAX_TRANSACTIONS = 2048;
  static constexpr size_t MAX_TRANSACTION_BYTES = 132;

  uint32_t nowMs = 100;
  uint32_t writeCalls = 0;
  uint32_t yieldCalls = 0;
  bool advanceNowOnYield = true;
  uint32_t advanceNowOnDisplayOnMs = 0;
  int failWriteRemaining = 0;
  uint32_t failOnWriteCall = 0;
  bool sawChargePumpDisabled = false;
  SSD1315::TransportResult failResult = SSD1315::TransportResult::NackAddress(-1);
  Transaction transactions[MAX_TRANSACTIONS] = {};
  size_t transactionCount = 0;
  bool transactionOverflow = false;

  void clearTransactions() {
    transactionCount = 0;
    transactionOverflow = false;
    for (size_t i = 0; i < MAX_TRANSACTIONS; ++i) {
      transactions[i] = Transaction{};
    }
  }
};

SSD1315::TransportResult fakeI2cWrite(uint8_t addr, const uint8_t* data, size_t len,
                                      uint32_t timeoutMs, void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->writeCalls++;
  if (data == nullptr || len == 0) {
    return SSD1315::TransportResult::BusError(-100);
  }
  // Seven NOP can come before a command, so that it is none of the arguments of a broken one.
  const uint8_t closed[] = {0x00, 0xE3, 0xE3, 0xE3, 0xE3, 0xE3, 0xE3, 0xE3};
  std::vector<uint8_t> bare;
  if (len > sizeof(closed) && memcmp(data, closed, sizeof(closed)) == 0 && data[8] != 0xE3) {
    bare.assign(data + 7, data + len);
    bare[0] = 0x00;
    data = bare.data();
    len = bare.size();
  }
  if (bus->transactionCount < FakeBus::MAX_TRANSACTIONS) {
    FakeBus::Transaction& tx = bus->transactions[bus->transactionCount++];
    tx.addr = addr;
    tx.timeoutMs = timeoutMs;
    tx.nops = bare.empty() ? 0 : 7;
    tx.len = len;
    const size_t copyLen = len > FakeBus::MAX_TRANSACTION_BYTES
                               ? FakeBus::MAX_TRANSACTION_BYTES
                               : len;
    memcpy(tx.data, data, copyLen);
    tx.truncated = len > FakeBus::MAX_TRANSACTION_BYTES;
  } else {
    bus->transactionOverflow = true;
  }
  if (len >= 3 && data[0] == SSD1315::cmd::CTRL_COMMAND &&
      data[1] == SSD1315::cmd::SET_CHARGE_PUMP && data[2] == 0x10) {
    bus->sawChargePumpDisabled = true;
  }
  if (len >= 2 && data[0] == SSD1315::cmd::CTRL_COMMAND &&
      data[1] == SSD1315::cmd::DISPLAY_ON) {
    bus->nowMs += bus->advanceNowOnDisplayOnMs;
  }
  if (bus->failOnWriteCall != 0 && bus->writeCalls == bus->failOnWriteCall) {
    bus->failOnWriteCall = 0;
    return bus->failResult;
  }
  if (bus->failWriteRemaining > 0) {
    bus->failWriteRemaining--;
    return bus->failResult;
  }
  return SSD1315::TransportResult::Ok();
}

uint32_t fakeNowMs(void* user) {
  return static_cast<FakeBus*>(user)->nowMs;
}

void fakeYield(void* user) {
  FakeBus* bus = static_cast<FakeBus*>(user);
  bus->yieldCalls++;
  if (bus->advanceNowOnYield) {
    bus->nowMs++;
  }
}

SSD1315::Config makeConfig(FakeBus& bus) {
  SSD1315::Config cfg;
  cfg.i2cWrite = fakeI2cWrite;
  cfg.i2cUser = &bus;
  cfg.nowMs = fakeNowMs;
  cfg.cooperativeYield = fakeYield;
  cfg.timeUser = &bus;
  cfg.i2cTimeoutMs = 10;
  cfg.offlineThreshold = 3;
  cfg.byteBudgetPerTick = 64;
  cfg.displayOnDelayMs = 0;
  return cfg;
}

void assertTransactionBytes(const FakeBus::Transaction& tx, const uint8_t* expected,
                            size_t expectedLen) {
  TEST_ASSERT_FALSE(tx.truncated);
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(expectedLen),
                           static_cast<uint32_t>(tx.len));
  for (size_t i = 0; i < expectedLen; ++i) {
    TEST_ASSERT_EQUAL_HEX8(expected[i], tx.data[i]);
  }
}

bool transactionHasCommand(const FakeBus::Transaction& tx, uint8_t command) {
  return tx.len >= 2 && tx.data[0] == SSD1315::cmd::CTRL_COMMAND &&
         tx.data[1] == command;
}

bool logContainsCommand(const FakeBus& bus, uint8_t command) {
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    if (transactionHasCommand(bus.transactions[i], command)) {
      return true;
    }
  }
  return false;
}

size_t requireCommandIndex(const FakeBus& bus, uint8_t command, size_t start = 0) {
  for (size_t i = start; i < bus.transactionCount; ++i) {
    if (transactionHasCommand(bus.transactions[i], command)) {
      return i;
    }
  }
  TEST_FAIL_MESSAGE("expected command was not found in transaction log");
  return 0;
}

uint32_t countCommand(const FakeBus& bus, uint8_t command) {
  uint32_t count = 0;
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    if (transactionHasCommand(bus.transactions[i], command)) {
      count++;
    }
  }
  return count;
}

bool logContainsCommandArg(const FakeBus& bus, uint8_t command, uint8_t arg) {
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    const FakeBus::Transaction& tx = bus.transactions[i];
    if (tx.len >= 3 && tx.data[0] == SSD1315::cmd::CTRL_COMMAND &&
        tx.data[1] == command && tx.data[2] == arg) {
      return true;
    }
  }
  return false;
}

uint32_t countDataPayloadBytes(const FakeBus& bus, uint8_t value,
                               bool requireValue = true) {
  uint32_t bytes = 0;
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    const FakeBus::Transaction& tx = bus.transactions[i];
    if (tx.len == 0 || tx.data[0] != SSD1315::cmd::CTRL_DATA) {
      continue;
    }
    for (size_t b = 1; b < tx.len; ++b) {
      if (requireValue) {
        TEST_ASSERT_EQUAL_HEX8(value, tx.data[b]);
      }
      bytes++;
    }
  }
  return bytes;
}

uint32_t countDataTransactions(const FakeBus& bus) {
  uint32_t count = 0;
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    const FakeBus::Transaction& tx = bus.transactions[i];
    if (tx.len > 0 && tx.data[0] == SSD1315::cmd::CTRL_DATA) {
      TEST_ASSERT_FALSE(tx.truncated);
      count++;
    }
  }
  return count;
}

void drainFlush(SSD1315::SSD1315& display, FakeBus& bus, uint8_t maxTicks = 80) {
  for (uint8_t i = 0; i < maxTicks && display.isFlushing(); ++i) {
    display.tick(bus.nowMs);
  }
  TEST_ASSERT_FALSE(display.isFlushing());
}

bool loadTextFile(const char* relativePath, std::string& out) {
  std::ifstream in(relativePath, std::ios::in | std::ios::binary);
  if (!in.good()) {
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

void assertControlStateDirty(SSD1315::SSD1315& display, SSD1315::Err expected) {
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.controlStateDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                          static_cast<uint8_t>(snap.controlStateError.code));
}

void assertControlStateClean(SSD1315::SSD1315& display) {
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.controlStateDirty);
  TEST_ASSERT_TRUE(snap.controlStateError.ok());
}

SSD1315::OperationOptions operationOptions(uint32_t requestId) {
  SSD1315::OperationOptions options;
  options.requestId = requestId;
  return options;
}

void pollOperationUntilTerminal(SSD1315::SSD1315& display, FakeBus& bus,
                                uint8_t maxTransactions = 1,
                                uint16_t byteBudget = 128,
                                uint32_t maxPolls = 4096,
                                uint32_t nopWrites = 0) {
  for (uint32_t poll = 0; poll < maxPolls; ++poll) {
    const uint32_t writesBefore = bus.writeCalls;
    const size_t transactionsBefore = bus.transactionCount;
    const SSD1315::Status st = display.pollOperation(
        bus.nowMs, maxTransactions, byteBudget);
    TEST_ASSERT_TRUE(bus.writeCalls - writesBefore <=
                     maxTransactions + (poll == 0 ? nopWrites : 0u));
    TEST_ASSERT_FALSE(bus.transactionOverflow);
    size_t payloadBytes = 0;
    for (size_t index = transactionsBefore; index < bus.transactionCount;
         ++index) {
      const FakeBus::Transaction& tx = bus.transactions[index];
      if (tx.len > 0 && tx.data[0] == SSD1315::cmd::CTRL_DATA) {
        payloadBytes += tx.len - 1u;
      }
    }
    TEST_ASSERT_TRUE(payloadBytes <= byteBudget);
    if (display.getOperationProgress().state != SSD1315::OperationState::ACTIVE) {
      TEST_ASSERT_FALSE(st.inProgress());
      return;
    }
    TEST_ASSERT_TRUE(st.inProgress());
    bus.nowMs++;
  }
  TEST_FAIL_MESSAGE("cooperative operation did not terminate within poll bound");
}

void takeSuccessfulOperation(SSD1315::SSD1315& display,
                             SSD1315::OperationResult& result) {
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::OperationState::SUCCEEDED),
      static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(result.status.ok());
}

void attachAndInitialize(SSD1315::SSD1315& display, FakeBus& bus,
                         const SSD1315::Config& config,
                         uint32_t requestId = 1) {
  const uint32_t writesBefore = bus.writeCalls;
  TEST_ASSERT_TRUE(display.attach(config).ok());
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(requestId)).ok());
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(requestId, result.requestId);
}

void renderCompletePageFrame(SSD1315::SSD1315& display, FakeBus& bus,
                             uint32_t firstRequestId) {
  TEST_ASSERT_TRUE(display.firstPage().ok());
  for (uint8_t window = 0; window < display.totalPages() &&
                           display.isPageIterating(); ++window) {
    display.setPixel(window, display.pageBufferYOffset(), true);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(firstRequestId + window)).ok());
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    (void)display.nextPage();
  }
  TEST_ASSERT_FALSE(display.isPageIterating());
  TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
}

void renderPageFrameAwaitingFinalAdvance(SSD1315::SSD1315& display,
                                         FakeBus& bus, bool cooperative) {
  TEST_ASSERT_TRUE(display.firstPage().ok());
  for (uint8_t page = 0; page < display.totalPages(); ++page) {
    display.setPixel(page, display.pageBufferYOffset(), true);
    if (cooperative) {
      TEST_ASSERT_TRUE(display.startFlush(operationOptions(10u + page)).ok());
      pollOperationUntilTerminal(display, bus);
      SSD1315::OperationResult result;
      takeSuccessfulOperation(display, result);
    } else {
      TEST_ASSERT_TRUE(display.nextPage());
      drainFlush(display, bus);
    }
    if (page + 1 < display.totalPages()) {
      TEST_ASSERT_TRUE(display.nextPage());
    }
  }
  TEST_ASSERT_TRUE(display.isPageIterating());
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
}

SSD1315::Status drawPrimitiveEquivalenceScene(SSD1315::SSD1315& display) {
  static const uint8_t bitmap[8] = {
      0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81};

  display.drawHLine(-7, 9, 42, true);
  display.drawVLine(126, -3, 54, true);
  display.drawRect(-2, 15, 17, 21, true);
  display.fillRect(52, 28, 19, 23, true);
  display.drawLine(-400, -917, 189, 526, true);
  display.drawCircle(96, 17, 13, true);
  display.fillCircle(24, 55, 8, true);
  const SSD1315::Status bitmapStatus =
      display.drawBitmap(73, 38, bitmap, 8, 8, sizeof(bitmap), true);
  if (!bitmapStatus.ok()) return bitmapStatus;
  display.drawChar(3, 47, 'A', true);
  (void)display.drawText(82, 56, "Pg", true);
  return SSD1315::Ok();
}

#include "test_panel.h"

}  // namespace

void setUp() {}
void tearDown() {}

void test_status_ok() {
  const auto st = SSD1315::Ok();
  TEST_ASSERT_EQUAL(SSD1315::Err::OK, st.code);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(st.is(SSD1315::Err::OK));
  TEST_ASSERT_TRUE(static_cast<bool>(st));
}

void test_status_helpers() {
  const SSD1315::Status st = SSD1315::Status::Error(SSD1315::Err::I2C_BUS, "bus");
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_TRUE(st.is(SSD1315::Err::I2C_BUS_ERROR));
  TEST_ASSERT_TRUE(st.is(SSD1315::Err::I2C_BUS));
  TEST_ASSERT_FALSE(st.inProgress());
  TEST_ASSERT_FALSE(static_cast<bool>(st));

  const SSD1315::Status withDetail =
      SSD1315::Status::Error(SSD1315::Err::I2C_TIMEOUT, "timeout", -7);
  TEST_ASSERT_EQUAL_INT32(-7, withDetail.detail);
}

void test_config_defaults() {
  SSD1315::Config cfg;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::ControllerProfile::SSD1315),
                          static_cast<uint8_t>(cfg.controllerProfile));
  TEST_ASSERT_EQUAL_UINT8(128, cfg.width);
  TEST_ASSERT_EQUAL_UINT8(64, cfg.height);
  TEST_ASSERT_EQUAL_UINT8(0x3C, cfg.i2cAddress);
  TEST_ASSERT_EQUAL_UINT16(65u, cfg.maxWriteBytes);
  TEST_ASSERT_EQUAL_UINT8(8, cfg.pageBufferPages);
  TEST_ASSERT_EQUAL_UINT16(128, cfg.byteBudgetPerTick);
  TEST_ASSERT_TRUE(cfg.clearOnBegin);
  TEST_ASSERT_TRUE(cfg.clearOnRecover);
  TEST_ASSERT_EQUAL_UINT8(3, cfg.offlineThreshold);
}

void test_panel_profiles_apply_module_specific_defaults() {
  SSD1315::Config cfg;

  TEST_ASSERT_TRUE(SSD1315::applyPanelProfile(
      cfg, SSD1315::PanelProfile::WISEVISION_X096_2864KSWPG01_H30_INTERNAL_DC_DC).ok());
  TEST_ASSERT_EQUAL_UINT8(128, cfg.width);
  TEST_ASSERT_EQUAL_UINT8(64, cfg.height);
  TEST_ASSERT_TRUE(cfg.flipX);
  TEST_ASSERT_TRUE(cfg.flipY);
  TEST_ASSERT_EQUAL_UINT8(0xB0, cfg.contrast);
  TEST_ASSERT_EQUAL_UINT8(1, cfg.clockDivide);
  TEST_ASSERT_EQUAL_UINT8(9, cfg.oscFrequency);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::VcomhLevel::V_083_VCC),
                          static_cast<uint8_t>(cfg.vcomh));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::ChargePumpVoltage::V7_5),
                          static_cast<uint8_t>(cfg.chargePumpVoltage));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::IrefSelection::IREF_EXTERNAL),
                          static_cast<uint8_t>(cfg.iref));

  TEST_ASSERT_TRUE(SSD1315::applyPanelProfile(
      cfg, SSD1315::PanelProfile::WISEVISION_X096_2864KSWPG01_H30_EXTERNAL_VCC).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::ChargePumpVoltage::OFF),
                          static_cast<uint8_t>(cfg.chargePumpVoltage));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::IrefSelection::IREF_EXTERNAL),
                          static_cast<uint8_t>(cfg.iref));

  const uint8_t beforeWidth = cfg.width;
  const uint8_t beforeHeight = cfg.height;
  const bool beforeFlipX = cfg.flipX;
  const bool beforeFlipY = cfg.flipY;
  const uint8_t beforeContrast = cfg.contrast;
  const SSD1315::ChargePumpVoltage beforePump = cfg.chargePumpVoltage;
  const SSD1315::IrefSelection beforeIref = cfg.iref;
  const SSD1315::Status invalid = SSD1315::applyPanelProfile(
      cfg, static_cast<SSD1315::PanelProfile>(0xFF));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(invalid.code));
  TEST_ASSERT_EQUAL_UINT8(beforeWidth, cfg.width);
  TEST_ASSERT_EQUAL_UINT8(beforeHeight, cfg.height);
  TEST_ASSERT_EQUAL(beforeFlipX, cfg.flipX);
  TEST_ASSERT_EQUAL(beforeFlipY, cfg.flipY);
  TEST_ASSERT_EQUAL_UINT8(beforeContrast, cfg.contrast);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforePump),
                          static_cast<uint8_t>(cfg.chargePumpVoltage));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeIref),
                          static_cast<uint8_t>(cfg.iref));
}

void test_canonical_api_symbols_exist() {
  SSD1315::SSD1315 display;
  (void)display;
  static_assert(!std::is_copy_constructible<SSD1315::SSD1315>::value,
                "SSD1315 must not be copy constructible");
  static_assert(!std::is_copy_assignable<SSD1315::SSD1315>::value,
                "SSD1315 must not be copy assignable");
  static_assert(!std::is_move_constructible<SSD1315::SSD1315>::value,
                "SSD1315 must not be move constructible");
  static_assert(!std::is_move_assignable<SSD1315::SSD1315>::value,
                "SSD1315 must not be move assignable");
}

void test_begin_requires_i2c_write_callback() {
  SSD1315::SSD1315 display;
  SSD1315::Config cfg;
  const SSD1315::Status st = display.begin(cfg);
  TEST_ASSERT_FALSE(st.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::UNINIT),
                          static_cast<uint8_t>(display.state()));
}

void test_begin_rejects_invalid_config_enums() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.comPins = static_cast<SSD1315::ComPinsConfig>(0xFF);

  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_begin_rejects_datasheet_invalid_multiplex_height() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.height = 8;
  cfg.pageBufferPages = 1;

  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_DIMENSIONS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_begin_rejects_non_ssd1315_i2c_address_and_contrast_zero() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.i2cAddress = 0x3E;

  SSD1315::SSD1315 display;
  SSD1315::Status st = display.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);

  cfg = makeConfig(bus);
  cfg.i2cAddress = 0x3D;
  cfg.contrast = 0;
  st = display.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
}

void test_begin_accepts_charge_pump_disabled_reset_value() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.chargePumpVoltage = SSD1315::ChargePumpVoltage::OFF;
  cfg.iref = SSD1315::IrefSelection::IREF_EXTERNAL;

  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(display.isInitialized());
  TEST_ASSERT_TRUE(bus.sawChargePumpDisabled);
  TEST_ASSERT_TRUE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_CHARGE_PUMP,
      static_cast<uint8_t>(SSD1315::ChargePumpVoltage::OFF)));
  TEST_ASSERT_FALSE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_CHARGE_PUMP,
      static_cast<uint8_t>(SSD1315::ChargePumpVoltage::V7_5)));
  TEST_ASSERT_TRUE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_IREF,
      static_cast<uint8_t>(SSD1315::IrefSelection::IREF_EXTERNAL)));
  const size_t pump = requireCommandIndex(bus, SSD1315::cmd::SET_CHARGE_PUMP);
  const size_t displayOn = requireCommandIndex(bus, SSD1315::cmd::DISPLAY_ON);
  TEST_ASSERT_TRUE(pump < displayOn);
}

void test_wisevision_panel_profiles_drive_expected_init_values() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  TEST_ASSERT_TRUE(SSD1315::applyPanelProfile(
      cfg, SSD1315::PanelProfile::WISEVISION_X096_2864KSWPG01_H30_INTERNAL_DC_DC).ok());

  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(logContainsCommandArg(bus, SSD1315::cmd::SET_CONTRAST, 0xB0));
  TEST_ASSERT_TRUE(logContainsCommandArg(bus, SSD1315::cmd::SET_CLOCK_DIV, 0x90));
  TEST_ASSERT_TRUE(logContainsCommandArg(bus, SSD1315::cmd::SET_PRECHARGE, 0x22));
  TEST_ASSERT_TRUE(logContainsCommandArg(bus, SSD1315::cmd::SET_VCOMH, 0x30));
  TEST_ASSERT_TRUE(logContainsCommandArg(bus, SSD1315::cmd::SET_COM_PINS, 0x12));
  TEST_ASSERT_TRUE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_IREF,
      static_cast<uint8_t>(SSD1315::IrefSelection::IREF_EXTERNAL)));
  TEST_ASSERT_TRUE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_CHARGE_PUMP,
      static_cast<uint8_t>(SSD1315::ChargePumpVoltage::V7_5)));
  TEST_ASSERT_TRUE(logContainsCommand(bus, SSD1315::cmd::SEG_REMAP_ON));
  TEST_ASSERT_TRUE(logContainsCommand(bus, SSD1315::cmd::COM_SCAN_DEC));

  bus = FakeBus{};
  cfg = makeConfig(bus);
  TEST_ASSERT_TRUE(SSD1315::applyPanelProfile(
      cfg, SSD1315::PanelProfile::WISEVISION_X096_2864KSWPG01_H30_EXTERNAL_VCC).ok());
  SSD1315::SSD1315 externalDisplay;
  TEST_ASSERT_TRUE(externalDisplay.begin(cfg).ok());
  TEST_ASSERT_TRUE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_CHARGE_PUMP,
      static_cast<uint8_t>(SSD1315::ChargePumpVoltage::OFF)));
  TEST_ASSERT_FALSE(logContainsCommandArg(
      bus, SSD1315::cmd::SET_CHARGE_PUMP,
      static_cast<uint8_t>(SSD1315::ChargePumpVoltage::V7_5)));
}

void test_begin_uses_ssd1315_golden_init_sequence() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.begin(makeConfig(bus));

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(bus.transactionOverflow);

  const uint8_t init[][4] = {
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_OFF, 0, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_MEMORY_MODE, SSD1315::cmd::ADDR_MODE_HORIZONTAL, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_START_LINE, 0, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SEG_REMAP_OFF, 0, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_MULTIPLEX, 63, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::COM_SCAN_INC, 0, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_DISPLAY_OFFSET, 0, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_COM_PINS, 0x12, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_CLOCK_DIV, 0x80, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_PRECHARGE, 0x22, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_VCOMH, 0x20, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_CONTRAST, 0x7F, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_IREF, 0x10, 0},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_CHARGE_PUMP, 0x14,
       SSD1315::cmd::SCROLL_DEACTIVATE},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_RAM,
       SSD1315::cmd::SET_FADE_BLINK, 0x00},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::NORMAL_DISPLAY,
       SSD1315::cmd::SET_ZOOM, 0x00},
      {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_VERT_SCROLL_AREA, 0x00, 0x40},
  };
  const size_t initLens[] = {2, 3, 2, 2, 3, 2, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4};
  for (size_t i = 0; i < sizeof(initLens) / sizeof(initLens[0]); ++i) {
    assertTransactionBytes(bus.transactions[i], init[i], initLens[i]);
  }
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    TEST_ASSERT_EQUAL_UINT32(i == 0 ? 7 : 0, static_cast<uint32_t>(bus.transactions[i].nops));
  }

  const size_t memoryMode = requireCommandIndex(bus, SSD1315::cmd::SET_MEMORY_MODE);
  const size_t iref = requireCommandIndex(bus, SSD1315::cmd::SET_IREF);
  const size_t pump = requireCommandIndex(bus, SSD1315::cmd::SET_CHARGE_PUMP);
  const size_t colAddrIndex = requireCommandIndex(bus, SSD1315::cmd::SET_COL_ADDR);
  const size_t pageAddrIndex = requireCommandIndex(bus, SSD1315::cmd::SET_PAGE_ADDR);
  const size_t displayOnIndex = requireCommandIndex(bus, SSD1315::cmd::DISPLAY_ON);

  TEST_ASSERT_EQUAL_UINT32(1u, countCommand(bus, SSD1315::cmd::DISPLAY_ON));
  TEST_ASSERT_TRUE(memoryMode < colAddrIndex);
  TEST_ASSERT_TRUE(colAddrIndex < pageAddrIndex);
  TEST_ASSERT_TRUE(pageAddrIndex < displayOnIndex);
  TEST_ASSERT_TRUE(iref < displayOnIndex);
  TEST_ASSERT_TRUE(pump < displayOnIndex);

  const uint8_t colAddr[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_COL_ADDR, 0, 127};
  const uint8_t pageAddr[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_PAGE_ADDR, 0, 0};
  assertTransactionBytes(bus.transactions[colAddrIndex], colAddr, sizeof(colAddr));
  assertTransactionBytes(bus.transactions[pageAddrIndex], pageAddr, sizeof(pageAddr));

  size_t firstDataIndex = bus.transactionCount;
  size_t lastDataIndex = 0;
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    const FakeBus::Transaction& tx = bus.transactions[i];
    if (tx.len > 0 && tx.data[0] == SSD1315::cmd::CTRL_DATA) {
      if (firstDataIndex == bus.transactionCount) firstDataIndex = i;
      lastDataIndex = i;
    }
  }
  TEST_ASSERT_TRUE(firstDataIndex != bus.transactionCount);
  TEST_ASSERT_TRUE(pageAddrIndex < firstDataIndex);
  TEST_ASSERT_TRUE(lastDataIndex < displayOnIndex);
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));

  const uint8_t displayOn[] = {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_ON};
  assertTransactionBytes(bus.transactions[displayOnIndex], displayOn, sizeof(displayOn));
}

void test_clear_on_begin_can_skip_blocking_gddram_clear() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.clearOnBegin = false;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;

  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_FALSE(logContainsCommand(bus, SSD1315::cmd::SET_COL_ADDR));
  TEST_ASSERT_EQUAL_UINT32(0u, countDataPayloadBytes(bus, 0x00, false));
  TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::SET_VERT_SCROLL_AREA,
                          bus.transactions[bus.transactionCount - 1].data[1]);
  TEST_ASSERT_EQUAL_UINT32(0u, countCommand(bus, SSD1315::cmd::DISPLAY_ON));
}

void test_legacy_flush_progresses_while_initialized_panel_is_off() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.clearOnBegin = false;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(display.panelPowerState()));
  bus.clearTransactions();

  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs, 1000).ok());

  TEST_ASSERT_EQUAL_UINT32(1024u,
      countDataPayloadBytes(bus, 0x00, false));
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(display.panelPowerState()));
}

void test_failed_begin_during_clear_never_sends_display_on() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  SSD1315::SSD1315 display;
  bus.failOnWriteCall = 20u;  // 17 init + 2 address-window writes, then first data
  bus.failResult = SSD1315::TransportResult::Timeout(-21);

  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isInitialized());
  TEST_ASSERT_FALSE(logContainsCommand(bus, SSD1315::cmd::DISPLAY_ON));

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.controlStateDirty);
  TEST_ASSERT_TRUE(snap.controlStateError.ok());
  TEST_ASSERT_TRUE(display.isDirty());
}

void test_raw_commands_require_begin() {
  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.sendCommand(SSD1315::cmd::NOP);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalSuccess());
}


void test_invalid_begin_after_success_preserves_binding_without_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.isInitialized());
  TEST_ASSERT_NOT_NULL(display.getBuffer());

  const uint32_t writesBefore = bus.writeCalls;

  SSD1315::Config bad = makeConfig(bus);
  bad.comPins = static_cast<SSD1315::ComPinsConfig>(0xFF);
  const SSD1315::Status st = display.begin(bad);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::READY),
                          static_cast<uint8_t>(display.state()));
  TEST_ASSERT_NOT_NULL(display.getBuffer());
  TEST_ASSERT_EQUAL_UINT32(1024u, static_cast<uint32_t>(display.getBufferSize()));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(0x3C, snap.i2cAddress);
  TEST_ASSERT_EQUAL_UINT8(3u, snap.offlineThreshold);
  TEST_ASSERT_GREATER_THAN_UINT32(0u, snap.totalSuccess);
  TEST_ASSERT_EQUAL_UINT32(0u, snap.totalFailures);
}


void test_runtime_i2c_after_begin_updates_health() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  const uint32_t successBefore = display.totalSuccess();

  bus.nowMs = 333u;
  const SSD1315::Status st = display.sendCommand(SSD1315::cmd::NOP);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(successBefore + 1u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(333u, display.lastOkMs());
}

void test_get_settings_snapshot() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.initialized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::READY),
                          static_cast<uint8_t>(snap.state));
  const SSD1315::SettingsSnapshot byValue = display.getSettings();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(snap.state),
                          static_cast<uint8_t>(byValue.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(display.state()),
                          static_cast<uint8_t>(display.driverState()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::ControllerProfile::SSD1315),
                          static_cast<uint8_t>(snap.controllerProfile));
  TEST_ASSERT_EQUAL_UINT8(0x3C, snap.i2cAddress);
  TEST_ASSERT_EQUAL_UINT32(10u, snap.i2cTimeoutMs);
  TEST_ASSERT_EQUAL_UINT8(3u, snap.offlineThreshold);
  TEST_ASSERT_TRUE(snap.hasNowMsHook);
  TEST_ASSERT_EQUAL_UINT16(65u, snap.maxWriteBytes);
  TEST_ASSERT_EQUAL_UINT8(128u, snap.width);
  TEST_ASSERT_EQUAL_UINT8(64u, snap.height);
  TEST_ASSERT_EQUAL_UINT8(8u, snap.pageBufferPages);
  TEST_ASSERT_FALSE(snap.pageBufferMode);
  TEST_ASSERT_EQUAL_UINT8(0u, snap.currentPageIndex);
  TEST_ASSERT_FALSE(snap.pageIterationActive);
  TEST_ASSERT_EQUAL_UINT32(128u * 8u, static_cast<uint32_t>(snap.bufferSize));
  TEST_ASSERT_FALSE(snap.flushing);
  TEST_ASSERT_FALSE(snap.controlStateDirty);
  TEST_ASSERT_TRUE(snap.controlStateError.ok());
  TEST_ASSERT_TRUE(snap.clearOnBegin);
  TEST_ASSERT_TRUE(snap.clearOnRecover);
  TEST_ASSERT_TRUE(snap.lastError.is(SSD1315::Err::OK));
}

void test_external_buffer_begin_uses_caller_storage_without_ownership() {
  FakeBus bus;
  uint8_t framebuffer[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = framebuffer;
  cfg.externalBufferSizeBytes = sizeof(framebuffer);
  SSD1315::SSD1315 display;

  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.hasExternalBuffer);
  TEST_ASSERT_FALSE(snap.ownsBuffer);
  TEST_ASSERT_EQUAL_UINT32(sizeof(framebuffer), static_cast<uint32_t>(snap.bufferSize));

  display.fill();
  for (size_t i = 0; i < sizeof(framebuffer); ++i) {
    TEST_ASSERT_EQUAL_HEX8(0xFF, framebuffer[i]);
  }

  display.end();
  TEST_ASSERT_EQUAL_HEX8(0xFF, framebuffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0xFF, framebuffer[sizeof(framebuffer) - 1]);
}

void test_external_buffer_rejects_undersized_storage_before_i2c() {
  FakeBus bus;
  uint8_t framebuffer[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = framebuffer;
  cfg.externalBufferSizeBytes = sizeof(framebuffer) - 1;
  SSD1315::SSD1315 display;

  const SSD1315::Status st = display.begin(cfg);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_TOO_SMALL),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_STRING("external buffer too small", st.msg);
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
  TEST_ASSERT_FALSE(display.isInitialized());
}

void test_external_buffer_size_contract_uses_page_buffer_pages() {
  FakeBus bus;
  uint8_t onePage[128] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.externalBuffer = onePage;
  cfg.externalBufferSizeBytes = sizeof(onePage);
  SSD1315::SSD1315 display;

  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.isPageBufferMode());
  TEST_ASSERT_EQUAL_UINT32(sizeof(onePage), static_cast<uint32_t>(display.getBufferSize()));
}

void test_command_list_parameter_error_does_not_touch_bus_or_health() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t successBefore = display.totalSuccess();
  const uint32_t failuresBefore = display.totalFailures();

  const SSD1315::Status st = display.sendCommandList(nullptr, 1);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(successBefore, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(failuresBefore, display.totalFailures());
}

void test_command_list_length_is_bounded_without_i2c_on_overflow() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  uint8_t maxList[32] = {};
  for (size_t i = 0; i < sizeof(maxList); ++i) {
    maxList[i] = SSD1315::cmd::NOP;
  }

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.sendCommandList(maxList, sizeof(maxList)).ok());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(33u, static_cast<uint32_t>(bus.transactions[0].len));
  TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_COMMAND, bus.transactions[0].data[0]);

  uint8_t tooLong[33] = {};
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t successBefore = display.totalSuccess();
  const uint32_t failuresBefore = display.totalFailures();

  const SSD1315::Status st = display.sendCommandList(tooLong, sizeof(tooLong));

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(successBefore, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(failuresBefore, display.totalFailures());
}

void test_probe_requires_attached_transport_and_does_not_touch_stale_transport() {
  FakeBus bus;
  SSD1315::SSD1315 display;

  SSD1315::Status st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);

  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  bus.clearTransactions();
  st = display.probe();
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));

  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.end();
  bus.clearTransactions();
  const uint32_t writesBefore = bus.writeCalls;

  st = display.probe();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::NOT_INITIALIZED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
}

void test_probe_failure_does_not_update_health() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = display.totalSuccess();
  const uint32_t beforeFailures = display.totalFailures();
  const uint8_t beforeConsecutive = display.consecutiveFailures();
  const SSD1315::DriverState beforeState = display.state();

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::NackAddress(-9);
  const SSD1315::Status st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::DEVICE_NOT_FOUND),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(beforeConsecutive, display.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(beforeState),
                          static_cast<uint8_t>(display.state()));
}

void test_probe_timeout_preserves_transport_error() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  const uint32_t beforeSuccess = display.totalSuccess();
  const uint32_t beforeFailures = display.totalFailures();

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-19);
  const SSD1315::Status st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-19, st.detail);
  TEST_ASSERT_EQUAL_UINT32(beforeSuccess, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(beforeFailures, display.totalFailures());
}

void test_probe_sends_ack_only_nop_transaction() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.clearTransactions();

  const SSD1315::Status st = display.probe();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  const uint8_t expected[] = {SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::NOP};
  assertTransactionBytes(bus.transactions[0], expected, sizeof(expected));
}

void test_probe_preserves_non_address_transport_errors() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::NackData(-31);
  SSD1315::Status st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-31, st.detail);

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::BusError(-32);
  st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_BUS_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-32, st.detail);

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult(
      static_cast<SSD1315::TransportCode>(0xFF), -33);
  st = display.probe();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_BUS_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-33, st.detail);
}







void test_page_buffer_tick_preserves_done_for_next_page() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.pageBufferPages = 1;
  cfg.byteBudgetPerTick = 255;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.firstPage();
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.nextPage());
  for (uint8_t i = 0; i < 4 && display.isFlushing(); ++i) {
    display.tick(bus.nowMs);
  }
  TEST_ASSERT_FALSE(display.isFlushing());

  display.tick(bus.nowMs);

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.pageIterationActive);
  TEST_ASSERT_EQUAL_UINT8(0u, snap.currentPageIndex);

  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.pageIterationActive);
  TEST_ASSERT_EQUAL_UINT8(1u, snap.currentPageIndex);
}

void test_page_buffer_tick_preserves_error_for_next_page_retry() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.pageBufferPages = 1;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  TEST_ASSERT_TRUE(display.firstPage().ok());
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.nextPage());

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-33);
  display.tick(bus.nowMs);
  TEST_ASSERT_FALSE(display.isFlushing());

  display.tick(bus.nowMs);

  TEST_ASSERT_FALSE(display.nextPage());
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.pageIterationActive);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
                          static_cast<uint8_t>(display.firstPage().code));
  TEST_ASSERT_EQUAL_UINT8(0u, display.currentPageIndex());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(display.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());

  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT8(1u, display.currentPageIndex());
  SSD1315::SettingsSnapshot retrySnap;
  TEST_ASSERT_TRUE(display.getSettings(retrySnap).ok());
  TEST_ASSERT_EQUAL_HEX8(0x02u, retrySnap.dirtyPages);
}

void test_wait_flush_leaves_successful_page_result_for_next_page() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.nextPage());

  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs, 1000).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::DONE),
      static_cast<uint8_t>(display.getFlushStatus().phase));
  TEST_ASSERT_EQUAL_UINT8(0u, display.currentPageIndex());
  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT8(1u, display.currentPageIndex());
}

enum class EmptyFlush { NONE, COOPERATIVE, LEGACY, OFF_PANEL };

void requestEmptyFlush(SSD1315::SSD1315& display, FakeBus& bus,
                       EmptyFlush request, uint32_t requestId) {
  const uint32_t writes = bus.writeCalls;
  if (request == EmptyFlush::COOPERATIVE) {
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(requestId)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).ok());
    if (display.isPageIterating()) {
      const uint8_t window = display.currentPageIndex();
      TEST_ASSERT_TRUE(display.nextPage());
      TEST_ASSERT_EQUAL_UINT8(window, display.currentPageIndex());
    }
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(requestId, result.requestId);
    TEST_ASSERT_EQUAL_UINT16(0, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT32(0, result.bytesCompleted);
    TEST_ASSERT_EQUAL_UINT16(0, result.dataChunkCount);
  } else if (request == EmptyFlush::LEGACY) {
    TEST_ASSERT_TRUE(display.requestFlush().ok());
  } else if (request == EmptyFlush::OFF_PANEL) {
    TEST_ASSERT_TRUE(display.requestFlushRect(128, 0, 1, 1).ok());
  }
  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
}

void test_wait_flush_returns_immediately_for_unadvanceable_panel_state() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.invalidatePanelState();
  bus.clearTransactions();
  const uint32_t yieldsBefore = bus.yieldCalls;

  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs, 1000).ok());

  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(yieldsBefore, bus.yieldCalls);
}

void test_page_buffer_clear_affects_current_window_only() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.firstPage();
  display.fill();
  display.clear();

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0x01u, snap.dirtyPages);
  const uint8_t* buffer = display.getBuffer();
  TEST_ASSERT_NOT_NULL(buffer);
  for (uint16_t i = 0; i < display.getBufferSize(); ++i) {
    TEST_ASSERT_EQUAL_HEX8(0x00, buffer[i]);
  }
}

void test_page_buffer_fill_affects_current_window_only() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.firstPage();
  display.fill();

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0x01u, snap.dirtyPages);
  const uint8_t* buffer = display.getBuffer();
  TEST_ASSERT_NOT_NULL(buffer);
  for (uint16_t i = 0; i < display.getBufferSize(); ++i) {
    TEST_ASSERT_EQUAL_HEX8(0xFF, buffer[i]);
  }
}

void test_page_buffer_full_iteration_clear_flushes_all_pages() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);
  bus.clearTransactions();

  display.firstPage();
  for (uint8_t page = 0; page < 8; ++page) {
    display.clear();
    TEST_ASSERT_TRUE(display.nextPage());
    drainFlush(display, bus);
    if (page < 7) {
      TEST_ASSERT_TRUE(display.nextPage());
    } else {
      TEST_ASSERT_FALSE(display.nextPage());
    }
  }

  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}

void test_page_buffer_full_iteration_fill_flushes_all_pages() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);
  bus.clearTransactions();

  display.firstPage();
  for (uint8_t page = 0; page < 8; ++page) {
    display.fill();
    TEST_ASSERT_TRUE(display.nextPage());
    drainFlush(display, bus);
    if (page < 7) {
      TEST_ASSERT_TRUE(display.nextPage());
    } else {
      TEST_ASSERT_FALSE(display.nextPage());
    }
  }

  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0xFF));
}

void test_page_buffer_primitives_match_full_buffer_for_every_window() {
  FakeBus fullBus;
  uint8_t fullStorage[1024] = {};
  SSD1315::Config fullConfig = makeConfig(fullBus);
  fullConfig.externalBuffer = fullStorage;
  fullConfig.externalBufferSizeBytes = sizeof(fullStorage);
  SSD1315::SSD1315 fullDisplay;
  TEST_ASSERT_TRUE(fullDisplay.begin(fullConfig).ok());
  fullDisplay.clear();
  fullDisplay.clearDirty();
  TEST_ASSERT_TRUE(drawPrimitiveEquivalenceScene(fullDisplay).ok());

  FakeBus pageBus;
  uint8_t pageStorage[128] = {};
  SSD1315::Config pageConfig = makeConfig(pageBus);
  pageConfig.pageBufferPages = 1;
  pageConfig.externalBuffer = pageStorage;
  pageConfig.externalBufferSizeBytes = sizeof(pageStorage);
  SSD1315::SSD1315 pageDisplay;
  TEST_ASSERT_TRUE(pageDisplay.begin(pageConfig).ok());
  TEST_ASSERT_TRUE(pageDisplay.firstPage().ok());

  for (uint8_t page = 0; page < 8; ++page) {
    pageDisplay.clear();
    TEST_ASSERT_TRUE(drawPrimitiveEquivalenceScene(pageDisplay).ok());
    for (size_t column = 0; column < sizeof(pageStorage); ++column) {
      TEST_ASSERT_EQUAL_HEX8(fullStorage[static_cast<size_t>(page) * 128u + column],
                             pageStorage[column]);
    }

    TEST_ASSERT_TRUE(pageDisplay.nextPage());
    drainFlush(pageDisplay, pageBus);
    if (page < 7) {
      TEST_ASSERT_TRUE(pageDisplay.nextPage());
    } else {
      TEST_ASSERT_FALSE(pageDisplay.nextPage());
    }
  }
}

void test_page_buffer_docs_contract_is_not_contradicted_by_api_comments() {
  std::string readme;
  std::string header;
  TEST_ASSERT_TRUE(loadTextFile("README.md", readme));
  TEST_ASSERT_TRUE(loadTextFile("include/ssd1315/SSD1315.h", header));
  TEST_ASSERT_NOT_NULL(strstr(readme.c_str(), "clear()/fill() affect only the current buffer window"));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "In page buffer mode, this clears only the current buffer window"));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "In page buffer mode, this fills only the current buffer window"));

  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.clearOnBegin = false;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  const uint32_t writesBeforeIteration = bus.writeCalls;
  TEST_ASSERT_TRUE(display.firstPage().ok());
  TEST_ASSERT_FALSE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT32(writesBeforeIteration, bus.writeCalls);
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_HEX8(0xFFu, snap.dirtyPages);
  TEST_ASSERT_FALSE(snap.gddramSynchronized);
}

void test_invalid_scroll_and_fade_params_do_not_send_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t successBefore = display.totalSuccess();

  SSD1315::Status st = display.startHorizontalScroll(
      false, 0, 1, static_cast<SSD1315::ScrollSpeed>(0x80));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.startHorizontalScroll(false, 2, 1, SSD1315::ScrollSpeed::FRAMES_5);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.startHorizontalScroll(false, 0, 8, SSD1315::ScrollSpeed::FRAMES_5);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.startVerticalScroll(false, 0, 1, SSD1315::ScrollSpeed::FRAMES_5, 64);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.startVerticalScroll(false, 2, 1, SSD1315::ScrollSpeed::FRAMES_5, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.startVerticalScroll(false, 0, 8, SSD1315::ScrollSpeed::FRAMES_5, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.setVerticalScrollArea(0, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.setVerticalScrollArea(63, 2);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  st = display.setFadeMode(SSD1315::FadeMode::FADE_OUT, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));

  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(successBefore, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
  assertControlStateClean(display);
}

void test_display_control_commands_send_expected_bytes() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.clearTransactions();

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(display.setContrast(0).code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));

  TEST_ASSERT_TRUE(display.setContrast(1).ok());
  const uint8_t contrastMin[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_CONTRAST, 0x01};
  assertTransactionBytes(bus.transactions[0], contrastMin, sizeof(contrastMin));
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0x01, snap.contrast);

  TEST_ASSERT_TRUE(display.setContrast(255).ok());
  const uint8_t contrastMax[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_CONTRAST, 0xFF};
  assertTransactionBytes(bus.transactions[1], contrastMax, sizeof(contrastMax));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0xFF, snap.contrast);

  TEST_ASSERT_TRUE(display.setInvert(true).ok());
  const uint8_t invertOn[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::INVERT_DISPLAY};
  assertTransactionBytes(bus.transactions[2], invertOn, sizeof(invertOn));

  TEST_ASSERT_TRUE(display.setInvert(false).ok());
  const uint8_t invertOff[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::NORMAL_DISPLAY};
  assertTransactionBytes(bus.transactions[3], invertOff, sizeof(invertOff));

  TEST_ASSERT_TRUE(display.setFlipX(true).ok());
  const uint8_t flipX[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SEG_REMAP_ON};
  assertTransactionBytes(bus.transactions[4], flipX, sizeof(flipX));

  // A segment-remap change mirrors only later GDDRAM writes, so the driver
  // must schedule a full rewrite. COM scan direction (flipY) applies to the
  // output immediately and adds nothing.
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
  TEST_ASSERT_FALSE(display.isDirty());
  bus.clearTransactions();

  TEST_ASSERT_TRUE(display.setFlipY(true).ok());
  const uint8_t flipY[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::COM_SCAN_DEC};
  assertTransactionBytes(bus.transactions[0], flipY, sizeof(flipY));
  TEST_ASSERT_FALSE(display.isDirty());

  // Re-asserting the same remap value must not dirty a synchronized frame.
  TEST_ASSERT_TRUE(display.setFlipX(true).ok());
  TEST_ASSERT_FALSE(display.isDirty());

  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  const uint8_t displayOff[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_OFF};
  assertTransactionBytes(bus.transactions[2], displayOff, sizeof(displayOff));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.sleeping);

  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  const uint8_t displayOn[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_ON};
  assertTransactionBytes(bus.transactions[3], displayOn, sizeof(displayOn));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.sleeping);

  TEST_ASSERT_TRUE(display.setAllPixelsOn(true).ok());
  const uint8_t allOn[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_ALL_ON};
  assertTransactionBytes(bus.transactions[4], allOn, sizeof(allOn));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.allPixelsOn);

  TEST_ASSERT_TRUE(display.setAllPixelsOn(false).ok());
  const uint8_t displayRam[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::DISPLAY_RAM};
  assertTransactionBytes(bus.transactions[5], displayRam, sizeof(displayRam));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.allPixelsOn);

  TEST_ASSERT_EQUAL_UINT32(6u, static_cast<uint32_t>(bus.transactionCount));
}

void test_sleep_display_off_does_not_disable_charge_pump() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.clearTransactions();

  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[0], SSD1315::cmd::DISPLAY_OFF));
  TEST_ASSERT_FALSE(logContainsCommand(bus, SSD1315::cmd::SET_CHARGE_PUMP));
}

void test_clear_after_display_off_on_flushes_zero_bytes() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  display.clear();
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);

  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}

void test_sleep_or_display_off_failure_sets_control_dirty() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::Timeout(-80);
  TEST_ASSERT_FALSE(display.setSleep(true).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
}

void test_recover_then_clear_resyncs_control_and_gddram_state() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::NackData(-81);
  TEST_ASSERT_FALSE(display.setInvert(true).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_NACK_DATA);

  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);
  display.tick(bus.nowMs);
  display.clear();
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}

void test_display_control_failures_mark_dirty_and_recover_clears() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::Timeout(-60);
  TEST_ASSERT_FALSE(display.setContrast(0x33).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_EQUAL_UINT8(0x7F, snap.contrast);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::NackData(-61);
  TEST_ASSERT_FALSE(display.setInvert(true).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_NACK_DATA);
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.invert);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::BusError(-62);
  TEST_ASSERT_FALSE(display.setFlipX(true).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_BUS_ERROR);
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.flipX);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::Timeout(-63);
  TEST_ASSERT_FALSE(display.setFlipY(true).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.flipY);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);
  TEST_ASSERT_FALSE(display.isDirty());
}

void test_flush_status_error_is_independent_from_direct_command_error() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-45);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
      static_cast<uint8_t>(display.setContrast(0x55).code));

  const SSD1315::FlushStatus flush = display.getFlushStatus();
  TEST_ASSERT_TRUE(flush.lastError.ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(display.lastError().code));
}

// Decode horizontal addressing with one physical page per window (21h, 22h).
void decodeFrame(const FakeBus& bus, size_t first, size_t end,
                 uint8_t height, uint8_t (&ram)[8][128]) {
  TEST_ASSERT_FALSE(bus.transactionOverflow);
  memset(ram, 0xFF, sizeof(ram));
  size_t cursor = first;
  for (uint8_t p = 0; p < height / 8; ++p) {
    TEST_ASSERT_TRUE(cursor + 2 <= end);
    const uint8_t columns[] = {0x00, 0x21, 0x00, 0x7F};
    const uint8_t pages[] = {0x00, 0x22, p, p};
    const auto& col = bus.transactions[cursor++];
    const auto& page = bus.transactions[cursor++];
    assertTransactionBytes(col, columns, sizeof(columns));
    assertTransactionBytes(page, pages, sizeof(pages));
    size_t x = col.data[2];
    while (x <= col.data[3]) {
      TEST_ASSERT_TRUE(cursor < end);
      const auto& tx = bus.transactions[cursor++];
      TEST_ASSERT_EQUAL_HEX8(0x40, tx.data[0]);
      TEST_ASSERT_FALSE(tx.truncated);
      TEST_ASSERT_TRUE(tx.len > 1 && x + tx.len - 1 <= 128);
      memcpy(&ram[page.data[2]][x], tx.data + 1, tx.len - 1);
      x += tx.len - 1;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(end, cursor);
}

void test_start_line_covers_shown_ram_rows_or_rejects_before_rebinding() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  for (uint8_t height = 16; height <= 64; height += 8) {
    for (bool windowed : {false, true}) {
      SSD1315::Config cfg = makeConfig(bus);
      cfg.height = height;
      cfg.pageBufferPages = windowed ? 1 : height / 8;
      cfg.displayOffset = windowed ? 63 : 0;
      for (uint8_t line = 0; line < 64; ++line) {
        cfg.startLine = line;
        if (height < 64 && line != 0) {
          cfg.i2cAddress = 0x3D;
          uint8_t* const bound = display.getBuffer();
          bound[0] = 0xA5;
          const uint32_t writes = bus.writeCalls;
          TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.validateConfig(cfg).code);
          TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.attach(cfg).code);
          TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.begin(cfg).code);
          TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
          TEST_ASSERT_EQUAL_PTR(bound, display.getBuffer());
          TEST_ASSERT_EQUAL_HEX8(0xA5, bound[0]);
          TEST_ASSERT_EQUAL_HEX8(0x3C, display.getSettings().i2cAddress);
          TEST_ASSERT_TRUE(display.getSettings().initialized);
          continue;
        }

        bus.clearTransactions();
        TEST_ASSERT_TRUE(display.validateConfig(cfg).ok());
        TEST_ASSERT_TRUE(display.begin(cfg).ok());
        TEST_ASSERT_TRUE(logContainsCommand(bus, 0x40 | line));
        TEST_ASSERT_TRUE(logContainsCommandArg(bus, 0xD3, cfg.displayOffset));
        if (windowed) {
          TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
          TEST_ASSERT_FALSE(logContainsCommand(bus, 0xAF));
          renderCompletePageFrame(display, bus, 10);
        }
        TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
        uint8_t ram[8][128];
        decodeFrame(bus, requireCommandIndex(bus, 0x21),
                    windowed ? bus.transactionCount : requireCommandIndex(bus, 0xAF),
                    height, ram);
        // Table 1-4 wraps the start line at RAM row 64, independent of COM offset.
        for (uint8_t i = 0; i < height; ++i) {
          const uint8_t row = (line + i) % 64;
          for (uint8_t x = 0; x < 128; ++x) {
            const bool pixel = (ram[row / 8][x] & (1u << (row % 8))) != 0;
            TEST_ASSERT_EQUAL(windowed && row % 8 == 0 && x == row / 8, pixel);
          }
        }
      }
    }
  }
}

void test_scroll_area_uses_the_activated_vertical_offset() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  const auto speed = SSD1315::ScrollSpeed::FRAMES_5;
  TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
      operationOptions(1), false, 0, 7, speed, 8).ok());
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  bus.clearTransactions();
  TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.setVerticalScrollArea(0, 8).code);
  TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.setVerticalScrollArea(0, 7).code);
  // Admission at 63 proves neither rejected area replaced the cached 64 rows.
  TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
      operationOptions(2), true, 0, 7, speed, 63).ok());
  TEST_ASSERT_TRUE(display.cancelOperation().ok());
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT16(0, result.transactionCount);
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.setVerticalScrollArea(0, 8).code);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 9).ok());
  const uint8_t area[] = {0x00, 0xA3, 0x00, 0x09};
  assertTransactionBytes(bus.transactions[0], area, sizeof(area));
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 7).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 1).ok());
}

void assertScrollRewrite(const FakeBus& bus, const uint8_t* frame,
                         const uint8_t* setup, size_t setupLen) {
  const uint8_t deactivate[] = {0x00, 0x2E};
  const uint8_t activate[] = {0x00, 0x2F};
  TEST_ASSERT_TRUE(bus.transactionCount >= 3);
  assertTransactionBytes(bus.transactions[0], deactivate, sizeof(deactivate));
  uint8_t ram[8][128];
  decodeFrame(bus, 1, bus.transactionCount - 2, 64, ram);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(frame, ram, 1024);
  assertTransactionBytes(bus.transactions[bus.transactionCount - 2], setup, setupLen);
  assertTransactionBytes(bus.transactions[bus.transactionCount - 1], activate, sizeof(activate));
}

void test_scroll_commands_send_expected_byte_sequences() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startHorizontalScroll(
      true, 2, 5, SSD1315::ScrollSpeed::FRAMES_5).ok());
  const uint8_t hDeactivate[] = {0x00, 0x2E};
  const uint8_t hSetup[] = {0x00, 0x27, 0x00, 0x02, 0x06, 0x05, 0x00, 0x7F};
  const uint8_t hActivate[] = {0x00, 0x2F};
  TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(bus.transactionCount));
  assertTransactionBytes(bus.transactions[0], hDeactivate, sizeof(hDeactivate));
  assertTransactionBytes(bus.transactions[1], hSetup, sizeof(hSetup));
  assertTransactionBytes(bus.transactions[2], hActivate, sizeof(hActivate));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startVerticalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_64, 1).ok());
  const uint8_t vSetup[] = {0x00, 0x29, 0x01, 0x00, 0x02, 0x07, 0x01, 0x00, 0x7F};
  TEST_ASSERT_EQUAL_UINT32(35u, bus.transactionCount);
  assertScrollRewrite(bus, display.getBuffer(), vSetup, sizeof(vSetup));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startHorizontalScroll(
      false, 0, 0, SSD1315::ScrollSpeed::FRAMES_6).ok());
  const uint8_t hRightSetup[] = {0x00, 0x26, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F};
  assertScrollRewrite(bus, display.getBuffer(), hRightSetup, sizeof(hRightSetup));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startVerticalScroll(
      true, 7, 7, SSD1315::ScrollSpeed::FRAMES_2, 63).ok());
  const uint8_t vLeftSetup[] = {0x00, 0x2A, 0x01, 0x07, 0x07, 0x07, 0x3F, 0x00, 0x7F};
  assertScrollRewrite(bus, display.getBuffer(), vLeftSetup, sizeof(vLeftSetup));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  assertTransactionBytes(bus.transactions[0], hDeactivate, sizeof(hDeactivate));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 64).ok());
  const uint8_t area[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_VERT_SCROLL_AREA, 0x00, 0x40};
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  assertTransactionBytes(bus.transactions[0], area, sizeof(area));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(63, 1).ok());
  const uint8_t areaBottom[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_VERT_SCROLL_AREA, 0x3F, 0x01};
  assertTransactionBytes(bus.transactions[0], areaBottom, sizeof(areaBottom));
}

void test_scroll_replacement_rewrites_frame_before_setup_in_both_directions() {
  const uint8_t horizontal[] = {0x00, 0x27, 0, 0, 6, 7, 0, 0x7F};
  const uint8_t vertical[] = {0x00, 0x29, 1, 0, 6, 7, 8, 0, 0x7F};
  const auto speed = SSD1315::ScrollSpeed::FRAMES_5;
  for (uint8_t budget : {0, 1, 8}) {  // Zero selects the blocking facade here.
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.clearOnBegin = false;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    for (size_t i = 0; i < 1024; ++i) {
      display.getBuffer()[i] = static_cast<uint8_t>(i + 17 * (i / 128));
    }
    uint8_t expectedFrame[1024];
    memcpy(expectedFrame, display.getBuffer(), sizeof(expectedFrame));
    TEST_ASSERT_TRUE(display.isDirty());
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
    TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
    for (bool toVertical : {true, false}) {
      bus.clearTransactions();
      const uint32_t successes = display.totalSuccess();
      if (budget == 0) {
        TEST_ASSERT_TRUE((toVertical ? display.startVerticalScroll(false, 0, 7, speed, 8)
                                    : display.startHorizontalScroll(true, 0, 7)).ok());
      } else {
        TEST_ASSERT_TRUE((toVertical ? display.startVerticalScrollOperation(
            operationOptions(1), false, 0, 7, speed, 8)
            : display.startHorizontalScrollOperation(operationOptions(2), true, 0, 7)).ok());
        TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
        pollOperationUntilTerminal(display, bus, budget, 13);
        SSD1315::OperationResult result;
        takeSuccessfulOperation(display, result);
        TEST_ASSERT_EQUAL_UINT16(bus.transactionCount, result.transactionCount);
        TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
        TEST_ASSERT_EQUAL_UINT16(countDataTransactions(bus), result.dataChunkCount);
      }
      assertScrollRewrite(bus, expectedFrame, toVertical ? vertical : horizontal,
                          toVertical ? sizeof(vertical) : sizeof(horizontal));
      TEST_ASSERT_EQUAL_HEX8_ARRAY(expectedFrame, display.getBuffer(), sizeof(expectedFrame));
      TEST_ASSERT_TRUE(display.getSettings().scrollActive);
      TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
      TEST_ASSERT_EQUAL_UINT32(successes + 1, display.totalSuccess());
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      TEST_ASSERT_EQUAL_UINT32(successes + 1, display.totalSuccess());
    }
  }
}

struct ScrollFault {
  SSD1315::TransportResult transport;
  SSD1315::Err error;
  bool ambiguous;
};

static constexpr ScrollFault SCROLL_FAULTS[] = {
    {SSD1315::TransportResult::NackAddress(-42), SSD1315::Err::I2C_NACK_ADDR, false},
    {SSD1315::TransportResult::Timeout(-42), SSD1315::Err::I2C_TIMEOUT, true},
    {SSD1315::TransportResult::NackData(-42), SSD1315::Err::I2C_NACK_DATA, true},
    {SSD1315::TransportResult::BusError(-42), SSD1315::Err::I2C_BUS_ERROR, true},
};

void test_scroll_replacement_fault_at_every_transfer_preserves_progress_and_retry() {
  const uint8_t setup[] = {0x00, 0x29, 1, 0, 6, 7, 8, 0, 0x7F};
  const auto speed = SSD1315::ScrollSpeed::FRAMES_5;
  // 2Eh, eight pages of (21h, 22h, 64 bytes, 64 bytes), setup, 2Fh.
  for (const auto& fault : SCROLL_FAULTS) {
    for (uint8_t fail = 1; fail <= 35; ++fail) {
      FakeBus bus;
      SSD1315::SSD1315 display;
      TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
      TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
      bus.clearTransactions();
      const uint32_t successes = display.totalSuccess();
      const auto error = fault.error;
      bus.failResult = fault.transport;
      bus.failOnWriteCall = bus.writeCalls + fail;
      TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
          operationOptions(1), false, 0, 7, speed, 8).ok());
      pollOperationUntilTerminal(display, bus, 8, 128);
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      TEST_ASSERT_EQUAL(SSD1315::OperationState::FAILED, result.state);
      TEST_ASSERT_EQUAL(error, result.status.code);
      TEST_ASSERT_EQUAL_INT32(-42, result.status.detail);
      TEST_ASSERT_EQUAL(fault.ambiguous ? SSD1315::EffectState::INDETERMINATE :
          fail == 1 ? SSD1315::EffectState::NONE : SSD1315::EffectState::PARTIAL,
          result.effect);
      TEST_ASSERT_EQUAL_UINT32(fail, bus.transactionCount);
      TEST_ASSERT_EQUAL_UINT16(fail, result.transactionCount);
      uint16_t chunks = 0;
      for (uint8_t i = 1; i < fail - 1 && i <= 32; ++i) {
        if ((i - 1) % 4 >= 2) ++chunks;
      }
      TEST_ASSERT_EQUAL_UINT16(chunks, result.dataChunkCount);
      TEST_ASSERT_EQUAL_UINT32(64u * chunks, result.bytesCompleted);
      TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
      TEST_ASSERT_FALSE(display.isFlushing());
      TEST_ASSERT_EQUAL(fail == 1 || (fail == 35 && fault.ambiguous),
                        display.getSettings().scrollActive);
      if (fail == 1) {
        const uint8_t stop[] = {0x00, 0x2E};
        assertTransactionBytes(bus.transactions[0], stop, sizeof(stop));
        TEST_ASSERT_EQUAL(!fault.ambiguous, display.getSettings().gddramSynchronized);
        TEST_ASSERT_EQUAL_HEX8(0, display.getSettings().dirtyPages);
      }
      if (fail >= 2 && fail <= 33) {
        assertControlStateClean(display);
        TEST_ASSERT_FALSE(logContainsCommand(bus, 0x29));
        TEST_ASSERT_FALSE(logContainsCommand(bus, 0x2F));
        TEST_ASSERT_EQUAL_HEX8(0xFF, display.getSettings().dirtyPages);
        TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
        TEST_ASSERT_EQUAL(error, display.pollFlush(bus.nowMs, 0, 0).code);
        TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
        TEST_ASSERT_EQUAL_UINT32(successes, display.totalSuccess());
        bus.clearTransactions();
        TEST_ASSERT_TRUE(display.startVerticalScroll(false, 0, 7, speed, 8).ok());
        assertScrollRewrite(bus, display.getBuffer(), setup, sizeof(setup));
        TEST_ASSERT_TRUE(display.requestFlush().ok());
        TEST_ASSERT_EQUAL_UINT32(successes + 1, display.totalSuccess());
      } else {
        assertControlStateDirty(display, error);
        TEST_ASSERT_EQUAL_INT32(-42, display.getSettings().controlStateError.detail);
        TEST_ASSERT_EQUAL(SSD1315::Err::CONTROL_STATE_UNKNOWN, display.requestFlush().code);
        TEST_ASSERT_EQUAL_UINT32(successes, display.totalSuccess());
        TEST_ASSERT_EQUAL(SSD1315::Err::CONTROL_STATE_UNKNOWN,
                          display.startVerticalScroll(false, 0, 7, speed, 8).code);
        TEST_ASSERT_EQUAL_UINT32(fail, bus.transactionCount);
        TEST_ASSERT_TRUE(display.recover().ok());
        TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
        TEST_ASSERT_FALSE(display.getSettings().scrollActive);
        assertControlStateClean(display);
        bus.clearTransactions();
        TEST_ASSERT_TRUE(display.startVerticalScroll(false, 0, 7, speed, 8).ok());
        TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
      }
      TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
    }
  }
}

void test_scroll_stop_and_initialize_faults_preserve_only_known_ram_state() {
  const uint8_t stop[] = {0x00, 0x2E};
  const uint8_t pumpAndStop[] = {0x00, 0x8D, 0x14, 0x2E};
  for (const auto& fault : SCROLL_FAULTS) {
    for (bool initialize : {false, true}) {
      FakeBus bus;
      SSD1315::SSD1315 display;
      TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
      TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
      TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
      bus.clearTransactions();
      bus.failResult = fault.transport;
      if (initialize) {
        bus.failOnWriteCall = bus.writeCalls + 14;  // Zero-based step 13.
        TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
        pollOperationUntilTerminal(display, bus);
        SSD1315::OperationResult result;
        TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
        TEST_ASSERT_EQUAL(SSD1315::OperationState::FAILED, result.state);
        TEST_ASSERT_EQUAL(fault.error, result.status.code);
        TEST_ASSERT_EQUAL_INT32(-42, result.status.detail);
        TEST_ASSERT_EQUAL(fault.ambiguous ? SSD1315::EffectState::INDETERMINATE
                                          : SSD1315::EffectState::PARTIAL, result.effect);
        TEST_ASSERT_EQUAL_UINT16(14, result.transactionCount);
        TEST_ASSERT_EQUAL_UINT32(14, bus.transactionCount);
        assertTransactionBytes(bus.transactions[13], pumpAndStop, sizeof(pumpAndStop));
      } else {
        bus.failOnWriteCall = bus.writeCalls + 1;
        const auto st = display.stopScroll();
        TEST_ASSERT_EQUAL(fault.error, st.code);
        TEST_ASSERT_EQUAL_INT32(-42, st.detail);
        TEST_ASSERT_EQUAL_UINT32(1, bus.transactionCount);
        assertTransactionBytes(bus.transactions[0], stop, sizeof(stop));
      }
      const auto settings = display.getSettings();
      TEST_ASSERT_TRUE(settings.scrollActive);
      TEST_ASSERT_EQUAL(!fault.ambiguous, settings.gddramSynchronized);
      TEST_ASSERT_EQUAL_HEX8(0, settings.dirtyPages);
      assertControlStateDirty(display, fault.error);
      TEST_ASSERT_EQUAL_INT32(-42, settings.controlStateError.detail);
      TEST_ASSERT_EQUAL(fault.error, settings.lastError.code);
      TEST_ASSERT_EQUAL_INT32(-42, settings.lastError.detail);
      TEST_ASSERT_EQUAL_UINT32(1, settings.totalFailures);
      TEST_ASSERT_TRUE(display.recover().ok());
      TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
      TEST_ASSERT_FALSE(display.getSettings().scrollActive);
      assertControlStateClean(display);
    }
  }
}

void test_scroll_rewrite_flush_timeout_deadline_and_cancel() {
  for (uint8_t scenario = 0; scenario < 3; ++scenario) {
    const bool deadline = scenario == 1;
    const bool cancel = scenario == 2;
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.flushTimeoutMs = 30;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
    const uint32_t successes = display.totalSuccess();
    bus.clearTransactions();
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = deadline;
    options.deadlineMs = bus.nowMs + 6;
    const uint32_t firstFlushMs = bus.nowMs + 1;  // First poll only sends 2Eh.
    TEST_ASSERT_TRUE(display.startHorizontalScrollOperation(options, true, 0, 7).ok());
    for (uint8_t i = 0; i < 5; ++i) {
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs++, deadline ? 8 : 1, 64).inProgress());
      TEST_ASSERT_EQUAL_UINT32(i + 1, bus.transactionCount);
      if (deadline) TEST_ASSERT_EQUAL_UINT32(6 - i, bus.transactions[i].timeoutMs);
    }
    TEST_ASSERT_EQUAL_HEX8(0xFE, display.getSettings().dirtyPages);
    if (cancel) {
      TEST_ASSERT_TRUE(display.cancelOperation().ok());
    } else {
      const uint32_t expiry = deadline ? options.deadlineMs : firstFlushMs + cfg.flushTimeoutMs;
      TEST_ASSERT_EQUAL(SSD1315::Err::TIMEOUT, display.pollOperation(expiry, 8, 64).code);
    }
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL(cancel ? SSD1315::OperationState::CANCELLED :
        deadline ? SSD1315::OperationState::TIMED_OUT : SSD1315::OperationState::FAILED,
        result.state);
    TEST_ASSERT_EQUAL(cancel ? SSD1315::Err::CANCELLED : SSD1315::Err::TIMEOUT,
                      result.status.code);
    TEST_ASSERT_EQUAL(SSD1315::EffectState::PARTIAL, result.effect);
    TEST_ASSERT_EQUAL_UINT16(5, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT32(128, result.bytesCompleted);
    TEST_ASSERT_EQUAL_UINT32(5, bus.transactionCount);
    TEST_ASSERT_FALSE(logContainsCommand(bus, 0x27));
    TEST_ASSERT_FALSE(logContainsCommand(bus, 0x2F));
    TEST_ASSERT_FALSE(display.isFlushing());
    TEST_ASSERT_FALSE(display.getSettings().scrollActive);
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL_HEX8(0xFF, display.getSettings().dirtyPages);
    TEST_ASSERT_EQUAL(cancel || deadline, display.controlStateDirty());
    TEST_ASSERT_EQUAL_UINT32(cancel ? 0 : 1, display.totalFailures());
    if (!deadline && !cancel) {
      bus.nowMs = firstFlushMs + cfg.flushTimeoutMs;
      bus.clearTransactions();
      TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
      const uint8_t setup[] = {0x00, 0x27, 0, 0, 6, 7, 0, 0x7F};
      assertScrollRewrite(bus, display.getBuffer(), setup, sizeof(setup));
    }
    TEST_ASSERT_EQUAL(cancel || deadline ? SSD1315::Err::CONTROL_STATE_UNKNOWN :
                                          SSD1315::Err::OK, display.requestFlush().code);
    TEST_ASSERT_EQUAL_UINT32(cancel ? 0 : 1, display.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(successes + (cancel || deadline ? 0 : 1), display.totalSuccess());
  }
}

void test_scroll_rewrite_requires_coverage_but_allows_new_drawing() {
  for (bool discard : {true, false}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
    const uint32_t successes = display.totalSuccess();
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startHorizontalScrollOperation(operationOptions(1), true, 0, 7).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 4, 64).inProgress());
    TEST_ASSERT_EQUAL_UINT32(64, display.getOperationProgress().bytesCompleted);
    if (discard) display.clearDirty();
    else display.setPixel(0, 0, true);  // This byte has already been sent.
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    assertControlStateClean(display);
    if (discard) {
      TEST_ASSERT_EQUAL(SSD1315::OperationState::FAILED, result.state);
      TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, result.status.code);
      TEST_ASSERT_EQUAL_UINT32(128, result.bytesCompleted);
      TEST_ASSERT_FALSE(display.getSettings().scrollActive);
      TEST_ASSERT_FALSE(logContainsCommand(bus, 0x27));
      TEST_ASSERT_FALSE(logContainsCommand(bus, 0x2F));
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      TEST_ASSERT_EQUAL_UINT32(successes, display.totalSuccess());
      bus.clearTransactions();
      TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
      TEST_ASSERT_EQUAL_UINT32(1024, countDataPayloadBytes(bus, 0));
    } else {
      TEST_ASSERT_TRUE(result.status.ok());
      TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
      TEST_ASSERT_TRUE(display.getSettings().scrollActive);
      TEST_ASSERT_EQUAL_HEX8(0x01, display.getSettings().dirtyPages);
      TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.requestFlush().code);
      TEST_ASSERT_EQUAL_UINT32(successes + 1, display.totalSuccess());
    }
    TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
  }
}

void test_scroll_restart_after_stop_or_initialize_requires_one_full_rewrite() {
  for (bool initialize : {false, true}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
    if (initialize) {
      TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
      pollOperationUntilTerminal(display, bus);
      SSD1315::OperationResult result;
      takeSuccessfulOperation(display, result);
    } else {
      TEST_ASSERT_TRUE(display.stopScroll().ok());
    }
    TEST_ASSERT_FALSE(display.getSettings().scrollActive);
    display.clearDirty();
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
    const uint8_t setup[] = {0x00, 0x27, 0, 0, 6, 7, 0, 0x7F};
    assertScrollRewrite(bus, display.getBuffer(), setup, sizeof(setup));
    TEST_ASSERT_TRUE(display.stopScroll().ok());
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    drainFlush(display, bus);
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
    TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
  }
}

void assertScrollAfterInitialize(SSD1315::SSD1315& display, FakeBus& bus,
                                 bool rewriteRequired) {
  const uint8_t setup[] = {0x00, 0x27, 0, 0, 6, 7, 0, 0x7F};
  TEST_ASSERT_FALSE(display.getSettings().scrollActive);
  assertControlStateClean(display);
  bus.clearTransactions();
  if (rewriteRequired && display.isPageBufferMode()) {
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.startHorizontalScroll(true, 0, 7).code);
    TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
    renderPageFrameAwaitingFinalAdvance(display, bus, true);
    uint8_t ram[8][128];
    decodeFrame(bus, 0, bus.transactionCount, 64, ram);
    bus.clearTransactions();
    TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.startHorizontalScroll(true, 0, 7).code);
    TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
    TEST_ASSERT_FALSE(display.nextPage());
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
  }
  TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  if (rewriteRequired && !display.isPageBufferMode()) {
    assertScrollRewrite(bus, display.getBuffer(), setup, sizeof(setup));
  } else {
    const uint8_t stop[] = {0x00, 0x2E};
    const uint8_t start[] = {0x00, 0x2F};
    TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
    assertTransactionBytes(bus.transactions[0], stop, sizeof(stop));
    assertTransactionBytes(bus.transactions[1], setup, sizeof(setup));
    assertTransactionBytes(bus.transactions[2], start, sizeof(start));
  }
}

void failVerticalScrollActivation(SSD1315::SSD1315& display, FakeBus& bus,
                                  const ScrollFault& fault) {
  const uint8_t stop[] = {0x00, 0x2E};
  const uint8_t setup[] = {0x00, 0x29, 1, 0, 6, 7, 8, 0, 0x7F};
  const uint8_t activate[] = {0x00, 0x2F};
  TEST_ASSERT_FALSE(display.getSettings().scrollActive);
  bus.clearTransactions();
  bus.failOnWriteCall = bus.writeCalls + 3;
  bus.failResult = fault.transport;
  TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
      operationOptions(1), false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 8).ok());
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL(SSD1315::OperationState::FAILED, result.state);
  TEST_ASSERT_EQUAL(fault.error, result.status.code);
  TEST_ASSERT_EQUAL_INT32(-42, result.status.detail);
  TEST_ASSERT_EQUAL(fault.ambiguous ? SSD1315::EffectState::INDETERMINATE
                                    : SSD1315::EffectState::PARTIAL, result.effect);
  TEST_ASSERT_EQUAL_UINT16(3, result.transactionCount);
  TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
  assertTransactionBytes(bus.transactions[0], stop, sizeof(stop));
  assertTransactionBytes(bus.transactions[1], setup, sizeof(setup));
  assertTransactionBytes(bus.transactions[2], activate, sizeof(activate));
  assertControlStateDirty(display, fault.error);
  TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
  bus.clearTransactions();
}

void test_vertical_activation_fault_guards_area_only_if_scroll_may_be_running() {
  for (const auto& fault : SCROLL_FAULTS) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
    failVerticalScrollActivation(display, bus, fault);
    if (fault.ambiguous) {
      for (uint8_t rows : {8, 7}) {
        TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG,
                          display.setVerticalScrollArea(0, rows).code);
        // Offset 63 still fits the original 64 rows and reaches the control gate.
        TEST_ASSERT_EQUAL(SSD1315::Err::CONTROL_STATE_UNKNOWN, display.startVerticalScroll(
            false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 63).code);
      }
      TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
      TEST_ASSERT_EQUAL(fault.error, display.lastError().code);
      TEST_ASSERT_EQUAL_INT32(-42, display.lastError().detail);
      TEST_ASSERT_EQUAL_INT32(-42, display.getSettings().controlStateError.detail);
    }
    TEST_ASSERT_EQUAL(fault.ambiguous, display.getSettings().scrollActive);
    const uint8_t rows = fault.ambiguous ? 9 : 7;
    TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, rows).ok());
    const uint8_t area[] = {0x00, 0xA3, 0, rows};
    TEST_ASSERT_EQUAL_UINT32(1, bus.transactionCount);
    assertTransactionBytes(bus.transactions[0], area, sizeof(area));
    TEST_ASSERT_EQUAL(fault.ambiguous, display.getSettings().scrollActive);
    TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
  }
}

void test_vertical_activation_fault_rewrite_after_initialize_only() {
  for (const auto& fault : SCROLL_FAULTS) {
    for (bool windowed : {false, true}) {
      FakeBus bus;
      SSD1315::SSD1315 display;
      auto cfg = makeConfig(bus);
      if (windowed) cfg.pageBufferPages = 1;
      TEST_ASSERT_TRUE(display.begin(cfg).ok());
      failVerticalScrollActivation(display, bus, fault);
      TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
      pollOperationUntilTerminal(display, bus);
      SSD1315::OperationResult result;
      takeSuccessfulOperation(display, result);
      TEST_ASSERT_EQUAL_UINT32(17, bus.transactionCount);
      TEST_ASSERT_EQUAL_UINT32(0, countDataTransactions(bus));
      assertScrollAfterInitialize(display, bus, fault.ambiguous);
    }
  }
}

void test_scroll_rewrite_survives_begin_and_detach_until_frame_coverage() {
  for (bool windowed : {false, true}) {
    for (bool clear : {false, true}) {
      for (bool stop : {false, true}) {
        for (bool detach : {false, true}) {
          FakeBus bus;
          SSD1315::SSD1315 display;
          auto cfg = makeConfig(bus);
          cfg.clearOnBegin = clear;
          if (windowed) cfg.pageBufferPages = 1;
          TEST_ASSERT_TRUE(display.begin(cfg).ok());
          // A fresh object can start with three commands even on unwritten RAM.
          assertScrollAfterInitialize(display, bus, false);
          if (stop) TEST_ASSERT_TRUE(display.stopScroll().ok());
          bus.clearTransactions();
          auto invalid = cfg;
          invalid.i2cWrite = nullptr;
          TEST_ASSERT_EQUAL(SSD1315::Err::INVALID_CONFIG, display.begin(invalid).code);
          TEST_ASSERT_EQUAL(!stop, display.getSettings().scrollActive);
          if (detach) display.detach();
          TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
          TEST_ASSERT_TRUE(display.begin(cfg).ok());
          const bool resynced = clear && !windowed;
          TEST_ASSERT_EQUAL_UINT32(resynced ? 1024 : 0, countDataPayloadBytes(bus, 0));
          assertScrollAfterInitialize(display, bus, !resynced);
        }
      }
    }
  }
}

void test_page_scroll_replacement_requires_stop_and_every_window() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 3;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
  bus.clearTransactions();
  const auto speed = SSD1315::ScrollSpeed::FRAMES_5;
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.startVerticalScrollOperation(
      operationOptions(1), false, 0, 7, speed, 1).code);
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                    display.startVerticalScroll(false, 0, 7, speed, 1).code);
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.startHorizontalScroll(true, 0, 7).code);
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.startHorizontalScroll(true, 0, 7).code);
  TEST_ASSERT_EQUAL_UINT32(1, bus.transactionCount);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  bus.clearTransactions();
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.startHorizontalScroll(true, 0, 7).code);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
  renderCompletePageFrame(display, bus, 10);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startVerticalScroll(false, 0, 7, speed, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(3, bus.transactionCount);
}

void test_scroll_replacement_rejects_starting_and_preserves_sleep() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 10;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::STARTING, display.getSettings().panelPowerState);
  bus.clearTransactions();
  TEST_ASSERT_EQUAL(SSD1315::Err::PANEL_NOT_READY, display.startHorizontalScroll(true, 0, 7).code);
  TEST_ASSERT_EQUAL(SSD1315::Err::PANEL_NOT_READY, display.startVerticalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 1).code);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
  TEST_ASSERT_EQUAL_UINT32(1024, countDataPayloadBytes(bus, 0));
  TEST_ASSERT_FALSE(logContainsCommand(bus, 0xAF));
  TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::OFF, display.getSettings().panelPowerState);
  TEST_ASSERT_TRUE(display.getSettings().sleeping);
}

void test_selftest_waits_for_wake_guard_before_scroll_restart() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  auto cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 100;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::STARTING, display.panelPowerState());
  const uint32_t wakeMs = bus.nowMs;
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.waitFlush(wakeMs).ok());
  TEST_ASSERT_TRUE(bus.nowMs - wakeMs >= 100);
  TEST_ASSERT_EQUAL_UINT32(0, bus.transactionCount);
  TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::ON, display.panelPowerState());
  const auto speed = SSD1315::ScrollSpeed::FRAMES_5;
  TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7, speed).ok());
  bus.nowMs += 20;
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startVerticalScroll(true, 0, 7, speed, 1).ok());
  const uint8_t setup[] = {0x00, 0x2A, 1, 0, 6, 7, 1, 0, 0x7F};
  assertScrollRewrite(bus, display.getBuffer(), setup, sizeof(setup));
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
}

void test_vertical_scroll_offset_valid_for_default_area() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.clearTransactions();

  const SSD1315::Status st =
      display.startVerticalScroll(false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 63);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(bus.transactionCount));
}

void test_vertical_scroll_offset_rejected_for_small_scroll_area() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 16).ok());
  bus.clearTransactions();

  const SSD1315::Status st =
      display.startVerticalScroll(false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
}

void test_vertical_scroll_invalid_params_preserve_existing_scroll_state() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 8).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_6).ok());

  bus.clearTransactions();
  const SSD1315::Status st =
      display.startVerticalScroll(true, 0, 7, SSD1315::ScrollSpeed::FRAMES_6, 8);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.scrollActive);
  display.setPixel(0, 0, true);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
                          static_cast<uint8_t>(display.requestFlush().code));
}

void test_set_vertical_scroll_area_validation() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  bus.clearTransactions();

  SSD1315::Status st = display.setVerticalScrollArea(0, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  st = display.setVerticalScrollArea(63, 2);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
}

void test_non_128_width_scroll_rejected_and_flush_uses_configured_width() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.width = 64;
  cfg.displayOnDelayMs = 0;
  cfg.clearOnBegin = false;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  bus.clearTransactions();
  SSD1315::Status st = display.startHorizontalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_6);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::UNSUPPORTED),
                          static_cast<uint8_t>(st.code));
  st = display.startVerticalScroll(false, 0, 7, SSD1315::ScrollSpeed::FRAMES_6, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::UNSUPPORTED),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));

  display.fill();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 64);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  const size_t colAddr = requireCommandIndex(bus, SSD1315::cmd::SET_COL_ADDR);
  const uint8_t colWindow[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_COL_ADDR, 0x00, 0x3F};
  assertTransactionBytes(bus.transactions[colAddr], colWindow, sizeof(colWindow));
  TEST_ASSERT_EQUAL_UINT32(512u, countDataPayloadBytes(bus, 0xFF));
}

void test_scroll_failures_mark_control_state_dirty() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  SSD1315::Status st;

  bus.failOnWriteCall = bus.writeCalls + 3u;  // deactivate and setup succeed, activate fails
  bus.failResult = SSD1315::TransportResult::Timeout(-64);
  TEST_ASSERT_FALSE(display.startHorizontalScroll(
      false, 0, 1, SSD1315::ScrollSpeed::FRAMES_5).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::BusError(-67);
  TEST_ASSERT_FALSE(display.startVerticalScroll(
      true, 0, 1, SSD1315::ScrollSpeed::FRAMES_6, 1).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_BUS_ERROR);
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.clearTransactions();
  bus.failOnWriteCall = bus.writeCalls + 2u;  // deactivate succeeds, setup fails
  bus.failResult = SSD1315::TransportResult::Timeout(-68);
  TEST_ASSERT_FALSE(display.startVerticalScroll(
      true, 0, 1, SSD1315::ScrollSpeed::FRAMES_6, 1).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  TEST_ASSERT_FALSE(logContainsCommand(bus, SSD1315::cmd::SCROLL_ACTIVATE));
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 3u;  // deactivate and setup succeed, activate fails
  bus.failResult = SSD1315::TransportResult::NackData(-69);
  st = display.startVerticalScroll(true, 0, 1, SSD1315::ScrollSpeed::FRAMES_6, 1);
  TEST_ASSERT_EQUAL_INT32(-69, st.detail);
  TEST_ASSERT_FALSE(st.ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_NACK_DATA);
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::NackData(-65);
  TEST_ASSERT_FALSE(display.stopScroll().ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_NACK_DATA);
  TEST_ASSERT_TRUE(display.recover().ok());
  assertControlStateClean(display);

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::BusError(-66);
  TEST_ASSERT_FALSE(display.setVerticalScrollArea(0, 64).ok());
  assertControlStateDirty(display, SSD1315::Err::I2C_BUS_ERROR);
}

void test_scroll_active_blocks_flush_until_stopped_and_marks_dirty() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);
  display.clearDirty();

  TEST_ASSERT_TRUE(display.startHorizontalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_6).ok());
  display.setPixel(0, 0, true);
  bus.clearTransactions();

  SSD1315::Status st = display.requestFlush();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));

  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_TRUE(display.isDirty());
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
}

void test_scroll_deactivation_invalidates_baseline_and_awake_reassertion_succeeds() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 20;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5).ok());
  TEST_ASSERT_TRUE(display.stopScroll().ok());

  SSD1315::SettingsSnapshot settings;
  TEST_ASSERT_TRUE(display.getSettings(settings).ok());
  TEST_ASSERT_FALSE(settings.gddramSynchronized);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_FALSE(display.isSleeping());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(display.panelPowerState()));

  const uint32_t writesBefore = bus.writeCalls;
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  TEST_ASSERT_EQUAL_UINT32(writesBefore + 1u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(display.panelPowerState()));
  display.tick(bus.nowMs + 100u);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(display.panelPowerState()));
}

void test_control_state_dirty_after_scroll_mid_sequence_failure_and_recover_clears() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.controlStateDirty);

  bus.failOnWriteCall = bus.writeCalls + 2u;  // deactivate succeeds, setup list fails
  bus.failResult = SSD1315::TransportResult::Timeout(-44);
  const SSD1315::Status st =
      display.startHorizontalScroll(false, 0, 1, SSD1315::ScrollSpeed::FRAMES_5);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.controlStateDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(snap.controlStateError.code));
  display.clearLastError();
  TEST_ASSERT_TRUE(display.lastError().ok());
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.controlStateDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(snap.controlStateError.code));

  TEST_ASSERT_TRUE(display.recover().ok());
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.controlStateDirty);
  TEST_ASSERT_TRUE(snap.controlStateError.ok());
  TEST_ASSERT_FALSE(display.isDirty());
}

void test_control_state_dirty_survives_invalid_begin_until_successful_resync() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::NackData(-45);
  TEST_ASSERT_FALSE(display.setContrast(0x22).ok());

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.controlStateDirty);

  SSD1315::Config bad = makeConfig(bus);
  bad.comPins = static_cast<SSD1315::ComPinsConfig>(0xFF);
  const SSD1315::Status invalid = display.begin(bad);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(invalid.code));
  TEST_ASSERT_TRUE(display.isInitialized());

  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.controlStateDirty);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_DATA),
                          static_cast<uint8_t>(snap.controlStateError.code));

  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.controlStateDirty);
}


void test_default_recover_clears_gddram_before_display_on() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clearDirty();
  bus.clearTransactions();

  const SSD1315::Status st = display.recover();

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(display.isDirty());
  const size_t colAddr = requireCommandIndex(bus, SSD1315::cmd::SET_COL_ADDR);
  const size_t pageAddr = requireCommandIndex(bus, SSD1315::cmd::SET_PAGE_ADDR);
  const size_t displayOn = requireCommandIndex(bus, SSD1315::cmd::DISPLAY_ON);
  TEST_ASSERT_TRUE(colAddr < pageAddr);
  TEST_ASSERT_TRUE(pageAddr < displayOn);
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}



void test_end_is_idempotent_and_clears_transient_state() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_TRUE(display.isFlushing());
  TEST_ASSERT_TRUE(display.isDirty());

  display.end();

  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.initialized);
  TEST_ASSERT_FALSE(snap.flushing);
  TEST_ASSERT_FALSE(snap.pageIterationActive);
  TEST_ASSERT_EQUAL_UINT8(0u, snap.dirtyPages);
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(snap.bufferSize));
  TEST_ASSERT_TRUE(snap.sleeping);

  const uint32_t writesAfterFirstEnd = bus.writeCalls;
  display.end();
  TEST_ASSERT_EQUAL_UINT32(writesAfterFirstEnd, bus.writeCalls);
}


void test_zoom_enable_requires_alternative_com_pins_without_i2c() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.comPins = SSD1315::ComPinsConfig::SEQUENTIAL_NO_REMAP;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t successBefore = display.totalSuccess();
  const SSD1315::Status st = display.setZoom(true);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(successBefore, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
}


void test_wait_flush_without_clock_hook_uses_caller_time() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.nowMs = nullptr;
  cfg.cooperativeYield = nullptr;
  cfg.timeUser = nullptr;
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  const SSD1315::Status st = display.waitFlush(100, 1000);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(2u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
}

void test_wait_flush_honors_zero_start_without_late_i2c() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();
  bus.nowMs = 1;

  const SSD1315::Status st = display.waitFlush(0, 1);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_TRUE(display.isDirty());
}

void test_wait_flush_clips_transport_timeout_to_remaining_wait_budget() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.i2cTimeoutMs = 25;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();
  bus.nowMs = 0;

  const SSD1315::Status st = display.waitFlush(0, 1);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(1u, bus.transactions[0].timeoutMs);
  TEST_ASSERT_TRUE(display.isDirty());
}

void test_wait_flush_timeout_preserves_page_iteration_error_ownership() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.displayOnDelayMs = 0;
  cfg.flushTimeoutMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.nextPage());
  bus.clearTransactions();
  bus.nowMs = 1;
  const uint32_t failuresBefore = display.totalFailures();

  const SSD1315::Status st = display.waitFlush(0, 1);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::ERROR),
      static_cast<uint8_t>(display.getFlushStatus().phase));
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(failuresBefore, display.totalFailures());
  TEST_ASSERT_FALSE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT32(failuresBefore, display.totalFailures());  // nothing was sent
  TEST_ASSERT_TRUE(display.isPageIterating());
  TEST_ASSERT_TRUE(display.isDirty());
}

void test_flush_error_preserves_dirty_flags_and_updates_health_once() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_TRUE(display.isFlushing());

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-22);
  display.tick(bus.nowMs);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(display.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, display.consecutiveFailures());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::DEGRADED),
                          static_cast<uint8_t>(display.state()));

  display.tick(bus.nowMs);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(display.lastError().code));
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, display.consecutiveFailures());
}

void test_clear_dirty_if_idle_preserves_active_and_failed_retry_state() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  SSD1315::Status st = display.clearDirtyIfIdle();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isDirty());

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-58);
  st = display.pollFlush(bus.nowMs, 1, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isDirty());

  st = display.clearDirtyIfIdle();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(display.isDirty());

  display.clearDirty();
  TEST_ASSERT_FALSE(display.isDirty());
  st = display.clearDirtyIfIdle();
  TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.msg);
}

void checkDiscardedFlush(uint8_t pages, bool cooperative, bool discardDuring,
                         EmptyFlush empty, bool restart) {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = pages;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clearDirty();
  display.setPixel(4, 0, true);
  const uint32_t successes = display.totalSuccess();
  const uint32_t writes = bus.writeCalls;
  if (cooperative) {
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(10)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 2, 128).inProgress());
  } else {
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 2, 128).inProgress());
  }
  TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.clearDirtyIfIdle().code);
  TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.firstPage().code);
  if (discardDuring) display.clearDirty();
  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-58);
  if (cooperative) {
    TEST_ASSERT_EQUAL(SSD1315::Err::I2C_TIMEOUT,
                      display.pollOperation(bus.nowMs, 1, 128).code);
    TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.clearDirtyIfIdle().code);
    TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.firstPage().code);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL(SSD1315::Err::I2C_TIMEOUT, result.status.code);
  } else {
    TEST_ASSERT_EQUAL(SSD1315::Err::I2C_TIMEOUT,
                      display.pollFlush(bus.nowMs, 1, 128).code);
  }
  if (!discardDuring || pages == 8) {
    // Discard during a full-buffer transfer invalidates the baseline. Its
    // subsequent failure marks the entire frame dirty for a real retry.
    TEST_ASSERT_EQUAL_HEX8(discardDuring ? 0xFF : 0x01,
                           display.getFlushStatus().dirtyPages);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.clearDirtyIfIdle().code);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.firstPage().code);
    display.clearDirty();
  }
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  requestEmptyFlush(display, bus, empty, 11);
  TEST_ASSERT_EQUAL(empty == EmptyFlush::NONE ? SSD1315::FlushPhase::ERROR
                                             : SSD1315::FlushPhase::IDLE,
                    display.getFlushStatus().phase);
  TEST_ASSERT_EQUAL(SSD1315::Err::I2C_TIMEOUT, display.getFlushStatus().lastError.code);
  TEST_ASSERT_EQUAL(SSD1315::Err::I2C_TIMEOUT, display.lastError().code);
  display.setPixel(85, 31, true);
  TEST_ASSERT_EQUAL_HEX8(0x08, display.getFlushStatus().dirtyPages);
  const SSD1315::Status st = restart ? display.firstPage() : display.clearDirtyIfIdle();
  TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.msg);
  TEST_ASSERT_EQUAL(restart, display.isDirty());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  TEST_ASSERT_EQUAL_UINT32(writes + 3, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(successes, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
}

void checkFreshEditsAfterDiscard(bool discardDuring) {
  for (uint8_t pages : {4, 8}) {
    for (bool cooperative : {false, true}) {
      for (EmptyFlush empty : {EmptyFlush::NONE, EmptyFlush::LEGACY,
                               EmptyFlush::COOPERATIVE, EmptyFlush::OFF_PANEL}) {
        for (bool restart : {false, true}) {
          checkDiscardedFlush(pages, cooperative, discardDuring, empty, restart);
        }
      }
    }
  }
}

void test_discarded_flush_does_not_protect_fresh_edits() {
  checkFreshEditsAfterDiscard(false);
}

void test_discard_during_flush_does_not_protect_fresh_edits() {
  checkFreshEditsAfterDiscard(true);
}

void test_cancelled_flush_protects_only_retained_data() {
  for (bool cooperative : {false, true}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = 4;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.firstPage().ok());
    if (cooperative) {
      TEST_ASSERT_TRUE(display.startFlush(operationOptions(10)).ok());
      TEST_ASSERT_TRUE(display.cancelOperation().ok());
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      TEST_ASSERT_EQUAL(SSD1315::Err::CANCELLED, result.status.code);
    } else {
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      display.invalidatePanelState();
    }
    display.clearLastError();
    TEST_ASSERT_TRUE(display.lastError().ok());
    TEST_ASSERT_EQUAL(SSD1315::Err::CANCELLED, display.getFlushStatus().lastError.code);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.clearDirtyIfIdle().code);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR, display.firstPage().code);
    display.clearDirty();
    TEST_ASSERT_FALSE(display.isPageIterating());
    display.setPixel(85, 31, true);
    TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
    TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  }
}

void test_flush_retry_replays_failed_dirty_byte() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.byteBudgetPerTick = 16;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.tick(bus.nowMs);  // column address window
  display.tick(bus.nowMs);  // page address window

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-55);
  display.tick(bus.nowMs);  // data byte fails
  TEST_ASSERT_TRUE(display.isDirty());
  display.tick(bus.nowMs);  // consume ERROR state into health

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.tick(bus.nowMs);  // column address window
  display.tick(bus.nowMs);  // page address window
  display.tick(bus.nowMs);  // retry data byte

  TEST_ASSERT_TRUE(bus.transactionCount >= 3u);
  TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA, bus.transactions[2].data[0]);
  TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(bus.transactions[2].len));
  TEST_ASSERT_EQUAL_HEX8(0x01, bus.transactions[2].data[1]);
  TEST_ASSERT_FALSE(display.isDirty());
}

void test_flush_error_reaches_offline_immediately_when_threshold_is_one() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.offlineThreshold = 1;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.tick(bus.nowMs);  // column address window
  display.tick(bus.nowMs);  // page address window

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-56);
  display.tick(bus.nowMs);

  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::OFFLINE),
                          static_cast<uint8_t>(display.state()));
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, display.consecutiveFailures());

  display.tick(bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
}

void test_clear_after_fill_flush_sends_zero_payload() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.byteBudgetPerTick = 128;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  bus.clearTransactions();
  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(16u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0xFF));

  bus.clearTransactions();
  display.clear();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(16u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}

void test_active_flush_mutation_keeps_dirty_and_retry_sends_current_framebuffer() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.byteBudgetPerTick = 64;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  bus.clearTransactions();
  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.tick(bus.nowMs);  // column address page 0
  display.tick(bus.nowMs);  // page address page 0
  display.tick(bus.nowMs);  // send columns 0..63 as 0xFF
  TEST_ASSERT_EQUAL_UINT32(64u, countDataPayloadBytes(bus, 0xFF));

  display.clear();
  drainFlush(display, bus);
  TEST_ASSERT_TRUE(display.isDirty());

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(2u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(128u, countDataPayloadBytes(bus, 0x00));
}

void test_failed_partial_flush_retry_uses_current_framebuffer() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.byteBudgetPerTick = 64;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.tick(bus.nowMs);  // column address page 0
  display.tick(bus.nowMs);  // page address page 0

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-72);
  display.tick(bus.nowMs);  // first data chunk fails
  TEST_ASSERT_TRUE(display.isDirty());

  display.clear();
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  drainFlush(display, bus);

  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(16u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(1024u, countDataPayloadBytes(bus, 0x00));
}

void test_full_frame_flush_transaction_count_and_chunking() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.byteBudgetPerTick = 128;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  bus.clearTransactions();
  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  for (uint8_t i = 0; i < 40 && display.isFlushing(); ++i) {
    display.tick(bus.nowMs);
  }

  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(32u, static_cast<uint32_t>(bus.transactionCount));

  uint32_t dataTransactions = 0;
  uint8_t expectedPage = 0;
  for (size_t i = 0; i < bus.transactionCount; ++i) {
    if (bus.transactions[i].len > 0 &&
        bus.transactions[i].data[0] == SSD1315::cmd::CTRL_DATA) {
      dataTransactions++;
      TEST_ASSERT_EQUAL_UINT32(65u, static_cast<uint32_t>(bus.transactions[i].len));
      for (size_t b = 1; b < bus.transactions[i].len; ++b) {
        TEST_ASSERT_EQUAL_HEX8(0xFF, bus.transactions[i].data[b]);
      }
    }
  }
  TEST_ASSERT_EQUAL_UINT32(16u, dataTransactions);

  for (size_t i = 0; i < bus.transactionCount; i += 4) {
    const uint8_t colAddr[] = {
        SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_COL_ADDR, 0, 127};
    const uint8_t pageAddr[] = {
        SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_PAGE_ADDR, expectedPage, expectedPage};
    assertTransactionBytes(bus.transactions[i], colAddr, sizeof(colAddr));
    assertTransactionBytes(bus.transactions[i + 1], pageAddr, sizeof(pageAddr));
    TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA, bus.transactions[i + 2].data[0]);
    TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA, bus.transactions[i + 3].data[0]);
    expectedPage++;
  }
  TEST_ASSERT_EQUAL_UINT8(8u, expectedPage);
}

void test_poll_flush_address_window_uses_one_instruction_per_poll() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(3, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  const uint32_t successBefore = display.totalSuccess();
  SSD1315::FlushStatus snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SET_COL_ADDR),
                          static_cast<uint8_t>(snap.phase));

  bus.clearTransactions();
  SSD1315::Status st = display.pollFlush(bus.nowMs, 1, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  const uint8_t colAddr[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_COL_ADDR, 3, 3};
  assertTransactionBytes(bus.transactions[0], colAddr, sizeof(colAddr));

  snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SET_PAGE_ADDR),
                          static_cast<uint8_t>(snap.phase));

  st = display.pollFlush(bus.nowMs, 1, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(bus.transactionCount));
  const uint8_t pageAddr[] = {
      SSD1315::cmd::CTRL_COMMAND, SSD1315::cmd::SET_PAGE_ADDR, 0, 0};
  assertTransactionBytes(bus.transactions[1], pageAddr, sizeof(pageAddr));

  snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SEND_DATA),
                          static_cast<uint8_t>(snap.phase));

  st = display.pollFlush(bus.nowMs, 1, 16);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA, bus.transactions[2].data[0]);
  TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(bus.transactions[2].len));
  TEST_ASSERT_EQUAL_HEX8(0x01, bus.transactions[2].data[1]);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(successBefore + 1u, display.totalSuccess());

  snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::DONE),
                          static_cast<uint8_t>(snap.phase));
}

void test_poll_flush_byte_budget_limits_data_with_instruction_headroom() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.drawHLine(0, 0, 32, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();

  SSD1315::Status st = display.pollFlush(bus.nowMs, 3, 8);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(1u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(8u, countDataPayloadBytes(bus, 0x00, false));
  SSD1315::FlushStatus snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SEND_DATA),
                          static_cast<uint8_t>(snap.phase));
  TEST_ASSERT_EQUAL_UINT32(8u, static_cast<uint32_t>(snap.currentColumn));

  st = display.pollFlush(bus.nowMs, 5, 8);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(2u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(16u, countDataPayloadBytes(bus, 0x00, false));
  snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT32(16u, static_cast<uint32_t>(snap.currentColumn));
}

void test_poll_flush_instruction_budget_limits_data_transactions() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.fill();
  display.clearDirty();
  display.markDirty(0, 0, 127);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();

  SSD1315::Status st = display.pollFlush(bus.nowMs, 3, 128);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(1u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(64u, countDataPayloadBytes(bus, 0xFF));
  SSD1315::FlushStatus snap = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SEND_DATA),
                          static_cast<uint8_t>(snap.phase));
  TEST_ASSERT_EQUAL_UINT32(64u, static_cast<uint32_t>(snap.currentColumn));

  st = display.pollFlush(bus.nowMs, 1, 128);
  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT32(2u, countDataTransactions(bus));
  TEST_ASSERT_EQUAL_UINT32(128u, countDataPayloadBytes(bus, 0xFF));
  TEST_ASSERT_FALSE(display.isDirty());
}


void test_poll_flush_zero_instruction_queries_do_not_touch_i2c_or_advance() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(9, 8, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());

  SSD1315::FlushStatus before = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SET_COL_ADDR),
                          static_cast<uint8_t>(before.phase));
  TEST_ASSERT_TRUE(display.isDirty());

  static const uint16_t queryBudgets[] = {0, 16};
  for (uint8_t i = 0; i < 10; ++i) {
    bus.clearTransactions();
    SSD1315::Status st = display.pollFlush(bus.nowMs, 0,
                                           queryBudgets[i % 2u]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));
    TEST_ASSERT_FALSE(bus.transactionOverflow);

    SSD1315::FlushStatus after = display.getFlushStatus();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(before.phase),
                            static_cast<uint8_t>(after.phase));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(before.currentPage),
                             static_cast<uint32_t>(after.currentPage));
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(before.currentColumn),
                             static_cast<uint32_t>(after.currentColumn));
    TEST_ASSERT_TRUE(display.isDirty());
  }

  bus.clearTransactions();
  SSD1315::Status st = display.pollFlush(bus.nowMs, 1, 0);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(bus.transactionCount));

  bus.clearTransactions();
  st = display.pollFlush(bus.nowMs, 1, 16);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::IN_PROGRESS),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(bus.transactionCount));
  SSD1315::FlushStatus progressed = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SET_PAGE_ADDR),
                          static_cast<uint8_t>(progressed.phase));
}

void test_flush_progress_resets_column_when_advancing_dirty_pages() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clear();
  display.clearDirty();
  display.setPixel(100, 0, true);
  display.setPixel(3, 8, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());

  TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 3, 128).inProgress());

  const SSD1315::FlushStatus status = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::SET_COL_ADDR),
                          static_cast<uint8_t>(status.phase));
  TEST_ASSERT_EQUAL_UINT8(1u, status.currentPage);
  TEST_ASSERT_EQUAL_UINT16(3u, status.currentColumn);
  TEST_ASSERT_EQUAL_UINT8(3u, status.minColumn);
}

void test_poll_flush_budget_stress_matrix_preserves_dirty_and_completes() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.clear();
  display.clearDirty();
  display.drawHLine(-7, 0, 48, true);
  display.drawVLine(127, -4, 72, true);
  display.drawRect(2, 9, 23, 29, true);
  display.fillRect(61, 17, 19, 23, true);
  display.drawLine(-20, 63, 147, -8, true);
  display.drawCircle(96, 32, 14, true);
  display.fillCircle(15, 53, 9, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  const uint32_t successBefore = display.totalSuccess();

  static const uint8_t instructionBudgets[] = {0, 1, 2, 3, 4, 7, 255};
  static const uint16_t byteBudgets[] = {1, 2, 3, 7, 8, 15, 16, 31,
                                         32, 63, 64, 65, 127, 128, 255};

  bool completed = false;
  for (uint16_t i = 0; i < 900 && !completed; ++i) {
    const uint8_t maxInstructions =
        instructionBudgets[i % (sizeof(instructionBudgets) / sizeof(instructionBudgets[0]))];
    const uint16_t byteBudget =
        byteBudgets[(i / 3) % (sizeof(byteBudgets) / sizeof(byteBudgets[0]))];

    bus.clearTransactions();
    SSD1315::Status st = display.pollFlush(bus.nowMs + i, maxInstructions, byteBudget);
    TEST_ASSERT_TRUE(st.ok() || st.inProgress());
    TEST_ASSERT_FALSE(bus.transactionOverflow);
    TEST_ASSERT_TRUE(bus.transactionCount <= maxInstructions);
    TEST_ASSERT_TRUE(countDataPayloadBytes(bus, 0x00, false) <= byteBudget);
    for (size_t txIndex = 0; txIndex < bus.transactionCount; ++txIndex) {
      const FakeBus::Transaction& tx = bus.transactions[txIndex];
      if (tx.len > 0 && tx.data[0] == SSD1315::cmd::CTRL_DATA) {
        TEST_ASSERT_TRUE(tx.len <= 65u);
      }
    }
    if (st.ok() && !display.isFlushing()) {
      completed = true;
    }
  }

  TEST_ASSERT_TRUE(completed);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(successBefore + 1u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());
}

void test_poll_flush_page_address_failure_preserves_dirty_and_retries() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  display.setPixel(4, 16, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();
  bus.failOnWriteCall = bus.writeCalls + 2u;
  bus.failResult = SSD1315::TransportResult::Timeout(-23);

  SSD1315::Status st = display.pollFlush(bus.nowMs, 3, 64);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_EQUAL_INT32(-23, st.detail);
  TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  SSD1315::FlushStatus failed = display.getFlushStatus();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::ERROR),
                          static_cast<uint8_t>(failed.phase));

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  for (uint8_t i = 0; i < 10 && display.isFlushing(); ++i) {
    st = display.pollFlush(bus.nowMs + i, 1, 1);
    TEST_ASSERT_TRUE(st.ok() || st.inProgress());
  }

  TEST_ASSERT_FALSE(display.isFlushing());
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT32(1u, countDataPayloadBytes(bus, 0x01));
}

void test_checked_draw_bitmap_exact_size_draws_and_marks_dirty() {
  FakeBus bus;
  uint8_t storage[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = storage;
  cfg.externalBufferSizeBytes = sizeof(storage);
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clearDirty();

  const uint8_t bitmap[8] = {
      0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
  const SSD1315::Status st = display.drawBitmap(0, 0, bitmap, 8, 8,
                                                sizeof(bitmap), true);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_HEX8(0xFF, storage[0]);
}

void test_checked_draw_bitmap_rejects_undersized_source_without_dirty() {
  FakeBus bus;
  uint8_t storage[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = storage;
  cfg.externalBufferSizeBytes = sizeof(storage);
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clearDirty();

  const uint8_t bitmap[7] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  const SSD1315::Status st = display.drawBitmap(0, 0, bitmap, 8, 8,
                                                sizeof(bitmap), true);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_TOO_SMALL),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_HEX8(0x00, storage[0]);
}

void test_checked_draw_bitmap_clipped_offscreen_reads_validated_bounds_only() {
  FakeBus bus;
  uint8_t storage[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = storage;
  cfg.externalBufferSizeBytes = sizeof(storage);
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clearDirty();

  const uint8_t bitmap[8] = {
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
  const SSD1315::Status st = display.drawBitmap(-7, 0, bitmap, 8, 8,
                                                sizeof(bitmap), true);

  TEST_ASSERT_TRUE(st.ok());
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_HEX8(0xFF, storage[0]);
}

void test_draw_line_clipping_rounds_half_away_from_zero() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clear();
  display.clearDirty();

  display.drawLine(-1, 0, 1, 1, true);

  TEST_ASSERT_FALSE(display.getPixel(0, 0));
  TEST_ASSERT_TRUE(display.getPixel(0, 1));
  TEST_ASSERT_TRUE(display.getPixel(1, 1));
}

void test_draw_line_corner_clipping_uses_original_line() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clear();
  display.clearDirty();

  display.drawLine(-400, -917, 189, 526, true);

  TEST_ASSERT_TRUE(display.getPixel(0, 63));
  TEST_ASSERT_TRUE(display.isDirty());
}

void test_draw_char_extreme_coordinates_do_not_narrow_onto_panel() {
  FakeBus bus;
  uint8_t storage[1026] = {};
  storage[0] = 0xA5;
  storage[1025] = 0x5A;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = storage + 1;
  cfg.externalBufferSizeBytes = 1024;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clear();
  display.clearDirty();

  display.drawChar(INT16_MAX, INT16_MAX, 'A', true);
  display.drawChar(INT16_MIN, INT16_MIN, 'A', true);

  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_HEX8(0xA5, storage[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, storage[1025]);
  for (size_t index = 1; index < 1025; ++index) {
    TEST_ASSERT_EQUAL_HEX8(0x00, storage[index]);
  }
}

void prepareCircleBackground(SSD1315::SSD1315& display, bool on) {
  if (on) {
    display.clear();
  } else {
    display.fill();
  }
  display.clearDirty();
}

void test_circle_radius_five_octant_and_clipped_intersections() {
  FakeBus bus;
  for (uint8_t pages : {8, 1}) {
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = pages;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(cfg).ok());
    for (bool on : {true, false}) {
      prepareCircleBackground(display, on);
      display.drawCircle(8, 0, 5, on);
      for (int y = 0; y <= 6; ++y) {
        for (int x = y; x <= 6; ++x) {
          const bool expected = (x == 5 && (y == 0 || y == 1 || y == 2)) ||
                                (x == 4 && y == 3);
          TEST_ASSERT_EQUAL(expected, display.getPixel(8 + x, y) == on);
        }
      }

      prepareCircleBackground(display, on);
      display.drawCircle(-4, -3, 5, on);
      TEST_ASSERT_EQUAL(on, display.getPixel(0, 0));
      prepareCircleBackground(display, on);
      display.fillCircle(-4, -3, 5, on);
      TEST_ASSERT_EQUAL(on, display.getPixel(0, 0));
      prepareCircleBackground(display, on);
      display.fillCircle(-22, -21, 31, on);
      TEST_ASSERT_EQUAL(on, display.getPixel(0, 0));
    }
  }
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
}

// Tile the entire circle, including a one-pixel margin, across 128x64 panels.
// Collect the windows before checking neighbors across panel and page edges.
void renderCircleMask(SSD1315::SSD1315& display, FakeBus& bus, int r, bool on,
                      bool filled, bool (&mask)[131][131]) {
  TEST_ASSERT_TRUE(display.firstPage().ok());
  const int rows = display.getBufferSize() / 128 * 8;
  for (int row = 0; row < 64; row += rows) {
    TEST_ASSERT_EQUAL(row, display.pageBufferYOffset());
    for (int top = 0; top < 131; top += 64) {
      for (int left = 0; left < 131; left += 128) {
        if (on) display.clear();
        else display.fill();
        if (filled) display.fillCircle(65 - left, 65 - top, r, on);
        else display.drawCircle(65 - left, 65 - top, r, on);
        for (int y = row; y < row + rows && y < 64 && top + y < 131; ++y) {
          for (int x = 0; x < 128 && left + x < 131; ++x) {
            mask[top + y][left + x] = display.getPixel(x, y) == on;
          }
        }
      }
    }
    if (display.isPageBufferMode()) {
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      drainFlush(display, bus);
      TEST_ASSERT_EQUAL(row + rows < 64, display.nextPage());
    }
  }
}

void test_circle_outline_distance_and_filled_border() {
  FakeBus bus;
  for (uint8_t pages : {8, 3}) {
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = pages;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    for (bool on : {true, false}) {
      for (int r = 0; r <= 64; ++r) {
        bus.clearTransactions();
        bool outline[131][131] = {};
        bool filled[131][131] = {};
        renderCircleMask(display, bus, r, on, false, outline);
        renderCircleMask(display, bus, r, on, true, filled);
        for (int y = 1; y <= 129; ++y) {
          for (int x = 1; x <= 129; ++x) {
            const int dx = x - 65;
            const int dy = y - 65;
            const double distance = std::sqrt(dx * dx + dy * dy);
            if (distance <= r) TEST_ASSERT_TRUE(filled[y][x]);
            if (outline[y][x]) TEST_ASSERT_TRUE(std::abs(distance - r) < 0.51);
            const bool border = filled[y][x] &&
                (!filled[y - 1][x] || !filled[y + 1][x] ||
                 !filled[y][x - 1] || !filled[y][x + 1]);
            TEST_ASSERT_EQUAL(border, outline[y][x]);
          }
        }
      }
    }
  }
}

void assertFilledCircleSymmetry(const SSD1315::SSD1315& display, int16_t cx,
                                int16_t cy, int16_t r, bool on) {
  TEST_ASSERT_EQUAL(on, display.getPixel(cx, cy));
  TEST_ASSERT_EQUAL(on, display.getPixel(cx - r, cy));
  TEST_ASSERT_EQUAL(on, display.getPixel(cx + r, cy));
  TEST_ASSERT_EQUAL(on, display.getPixel(cx, cy - r));
  TEST_ASSERT_EQUAL(on, display.getPixel(cx, cy + r));
  for (int16_t dy = -r; dy <= r; ++dy) {
    for (int16_t dx = -r; dx <= r; ++dx) {
      const bool pixel = display.getPixel(cx + dx, cy + dy);
      TEST_ASSERT_EQUAL(pixel, display.getPixel(cx - dx, cy + dy));
      TEST_ASSERT_EQUAL(pixel, display.getPixel(cx + dx, cy - dy));
    }
  }
}

void checkFullBufferFilledCircles(bool on) {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  for (int16_t r = 1; r <= 4; ++r) {
    prepareCircleBackground(display, on);
    display.fillCircle(10, 10, r, on);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
    if (r == 1) {
      // Page 1, columns 9–11. Only the center column spans rows 9–11.
      TEST_ASSERT_EQUAL_HEX8(on ? 0x04 : 0xFB, display.getBuffer()[137]);
      TEST_ASSERT_EQUAL_HEX8(on ? 0x0E : 0xF1, display.getBuffer()[138]);
      TEST_ASSERT_EQUAL_HEX8(on ? 0x04 : 0xFB, display.getBuffer()[139]);
    }
    assertFilledCircleSymmetry(display, 10, 10, r, on);
    TEST_ASSERT_EQUAL_HEX8(r <= 2 ? 0x02 : 0x03, display.getFlushStatus().dirtyPages);
  }
}

void test_fill_circle_draws_small_radii_symmetrically() {
  checkFullBufferFilledCircles(true);
}

void test_fill_circle_erases_small_radii_symmetrically() {
  checkFullBufferFilledCircles(false);
}

void test_fill_circle_is_symmetric_in_first_page_window() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  for (bool on : {true, false}) {
    for (int16_t r = 1; r <= 3; ++r) {
      prepareCircleBackground(display, on);
      display.fillCircle(10, 3, r, on);
      TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
      assertFilledCircleSymmetry(display, 10, 3, r, on);
      TEST_ASSERT_EQUAL_HEX8(0x01, display.getFlushStatus().dirtyPages);
    }
  }
}

void test_fill_circle_clips_to_one_visible_left_pixel() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  for (bool on : {true, false}) {
    prepareCircleBackground(display, on);
    display.fillCircle(128, 10, 1, on);
    TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
    const uint8_t background = on ? 0x00 : 0xFF;
    const uint8_t leftPixel = on ? 0x04 : 0xFB;
    for (size_t i = 0; i < display.getBufferSize(); ++i) {
      TEST_ASSERT_EQUAL_HEX8(i == 255 ? leftPixel : background, display.getBuffer()[i]);
    }
    TEST_ASSERT_EQUAL_HEX8(0x02, display.getFlushStatus().dirtyPages);
  }
}

void test_fill_circle_zero_and_negative_radius() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  for (bool on : {true, false}) {
    for (int16_t r : {0, -1}) {
      prepareCircleBackground(display, on);
      display.fillCircle(10, 10, r, on);
      TEST_ASSERT_EQUAL_UINT32(0u, bus.writeCalls);
      const uint8_t background = on ? 0x00 : 0xFF;
      const uint8_t center = on ? 0x04 : 0xFB;
      for (size_t i = 0; i < display.getBufferSize(); ++i) {
        const uint8_t expected = r == 0 && i == 138 ? center : background;
        TEST_ASSERT_EQUAL_HEX8(expected, display.getBuffer()[i]);
      }
      TEST_ASSERT_EQUAL_HEX8(r == 0 ? 0x02 : 0x00, display.getFlushStatus().dirtyPages);
    }
  }
}

void test_extreme_circle_coordinates_do_not_wrap_into_panel() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clear();
  display.clearDirty();

  display.drawCircle(-32767, 32, 32767, true);
  TEST_ASSERT_TRUE(display.getPixel(0, 32));
  for (int16_t x = 1; x < 128; ++x) {
    for (int16_t y = 0; y < 64; ++y) {
      TEST_ASSERT_FALSE(display.getPixel(x, y));
    }
  }

  display.clear();
  display.clearDirty();
  display.fillCircle(-32767, 32, 32767, true);
  for (int16_t y = 0; y < 64; ++y) {
    TEST_ASSERT_TRUE(display.getPixel(0, y));
  }
  for (int16_t x = 1; x < 128; ++x) {
    for (int16_t y = 0; y < 64; ++y) {
      TEST_ASSERT_FALSE(display.getPixel(x, y));
    }
  }
}

void test_clipped_rectangle_and_carriage_return_width_match_contracts() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  display.clear();
  display.clearDirty();

  display.drawRect(-2, 2, 4, 3, true);

  TEST_ASSERT_TRUE(display.getPixel(0, 2));
  TEST_ASSERT_TRUE(display.getPixel(1, 2));
  TEST_ASSERT_FALSE(display.getPixel(0, 3));
  TEST_ASSERT_TRUE(display.getPixel(1, 3));
  TEST_ASSERT_TRUE(display.getPixel(0, 4));
  TEST_ASSERT_TRUE(display.getPixel(1, 4));
  TEST_ASSERT_EQUAL_INT16(12, SSD1315::SSD1315::getTextWidth("AB\rC"));
}

void test_out_of_bounds_draws_preserve_external_buffer_guards() {
  FakeBus bus;
  uint8_t storage[1026] = {};
  storage[0] = 0xA5;
  storage[1025] = 0x5A;

  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = &storage[1];
  cfg.externalBufferSizeBytes = 1024;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  display.setPixel(-1, 0, true);
  display.setPixel(128, 63, true);
  display.drawHLine(-20, -1, 10, true);
  display.drawVLine(130, 0, 20, true);
  display.fillRect(200, 200, 20, 20, true);
  display.drawLine(-200, -200, -100, -100, true);

  TEST_ASSERT_EQUAL_HEX8(0xA5, storage[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, storage[1025]);
}

void test_hostile_drawing_and_flush_rect_stress_preserves_external_buffer_guards() {
  FakeBus bus;
  uint8_t storage[1040] = {};
  for (uint8_t i = 0; i < 8; ++i) {
    storage[i] = static_cast<uint8_t>(0xA0u + i);
    storage[1032 + i] = static_cast<uint8_t>(0x50u + i);
  }

  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.externalBuffer = &storage[8];
  cfg.externalBufferSizeBytes = 1024;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.tick(bus.nowMs);

  uint32_t seed = 0x1315ACEu;
  for (uint16_t i = 0; i < 240; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const int16_t x = static_cast<int16_t>(static_cast<int32_t>((seed >> 16) % 250u) - 60);
    seed = seed * 1664525u + 1013904223u;
    const int16_t y = static_cast<int16_t>(static_cast<int32_t>((seed >> 16) % 180u) - 58);
    seed = seed * 1664525u + 1013904223u;
    const int16_t w = static_cast<int16_t>(static_cast<int32_t>((seed >> 16) % 190u) - 31);
    seed = seed * 1664525u + 1013904223u;
    const int16_t h = static_cast<int16_t>(static_cast<int32_t>((seed >> 16) % 140u) - 27);
    const bool on = (seed & 0x8000u) != 0;

    switch (i % 9u) {
      case 0:
        display.setPixel(x, y, on);
        break;
      case 1:
        display.drawHLine(x, y, w, on);
        break;
      case 2:
        display.drawVLine(x, y, h, on);
        break;
      case 3:
        display.drawRect(x, y, w, h, on);
        break;
      case 4:
        display.fillRect(x, y, w, h, on);
        break;
      case 5:
        display.drawLine(x, y, static_cast<int16_t>(x + w), static_cast<int16_t>(y + h),
                         on);
        break;
      case 6:
        display.drawCircle(x, y, static_cast<int16_t>(w % 38), on);
        break;
      case 7:
        display.fillCircle(x, y, static_cast<int16_t>(h % 32), on);
        break;
      default:
        {
          SSD1315::Status st = display.requestFlushRect(x, y, w, h);
          TEST_ASSERT_TRUE(st.ok() || st.is(SSD1315::Err::BUSY));
          for (uint8_t flushPoll = 0; flushPoll < 20 && display.isFlushing(); ++flushPoll) {
            st = display.pollFlush(bus.nowMs + i + flushPoll, 8, 128);
            TEST_ASSERT_TRUE(st.ok() || st.inProgress());
          }
          TEST_ASSERT_FALSE(display.isFlushing());
        }
        bus.clearTransactions();
        display.clearDirty();
        break;
    }

    if ((i % 17u) == 0u) {
      display.markDirty(static_cast<uint8_t>(i % 16u),
                        static_cast<uint8_t>((i * 11u) & 0xFFu),
                        static_cast<uint8_t>((i * 7u) & 0xFFu));
    }

    for (uint8_t g = 0; g < 8; ++g) {
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(0xA0u + g), storage[g]);
      TEST_ASSERT_EQUAL_HEX8(static_cast<uint8_t>(0x50u + g), storage[1032 + g]);
    }
    TEST_ASSERT_FALSE(display.getPixel(-1, y));
    TEST_ASSERT_FALSE(display.getPixel(128, y));
  }
}

void test_long_text_does_not_wrap_back_into_visible_buffer() {
  FakeBus bus;
  uint8_t storage[128 * 8] = {};
  SSD1315::Config cfg = makeConfig(bus);
  cfg.externalBuffer = storage;
  cfg.externalBufferSizeBytes = sizeof(storage);
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  display.clearDirty();

  static char longText[12050];
  memset(longText, 'A', sizeof(longText) - 1);
  longText[sizeof(longText) - 1] = '\0';

  const int16_t endX = display.drawText(129, 0, longText);

  TEST_ASSERT_EQUAL_INT16(129 + 512 * 6, endX);
  TEST_ASSERT_FALSE(display.isDirty());
  for (size_t i = 0; i < sizeof(storage); ++i) {
    TEST_ASSERT_EQUAL_HEX8(0x00, storage[i]);
  }
  TEST_ASSERT_EQUAL_INT16(512 * 6, SSD1315::SSD1315::getTextWidth(longText));
}





void test_display_on_delay_zero_is_immediate() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  display.fill();
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.clearTransactions();
  display.tick(0);
  TEST_ASSERT_TRUE(bus.transactionCount > 0u);
}


void test_v4_types_are_fixed_trivial_and_noexcept() {
  static_assert(std::is_same<decltype(&fakeI2cWrite),
                             SSD1315::I2cWriteFn>::value,
                "transport callback must return terminal TransportResult");
  static_assert(std::is_trivially_copyable<SSD1315::TransportResult>::value,
                "transport result must be trivially copyable");
  static_assert(std::is_trivially_copyable<SSD1315::OperationOptions>::value,
                "operation options must be trivially copyable");
  static_assert(std::is_trivially_copyable<SSD1315::OperationProgress>::value,
                "operation progress must be trivially copyable");
  static_assert(sizeof(SSD1315::TransportResult) <= 8,
                "transport result must not carry transient message storage");
  static_assert(sizeof(SSD1315::OperationOptions) <= 12,
                "operation options must remain fixed and compact");
  static_assert(sizeof(SSD1315::OperationProgress) <= 64,
                "operation progress must remain fixed and compact");
  static_assert(std::is_nothrow_destructible<SSD1315::SSD1315>::value,
                "driver destruction must be noexcept");
  static_assert(!std::is_copy_constructible<SSD1315::SSD1315>::value,
                "driver must remain non-copyable");
  static_assert(!std::is_move_constructible<SSD1315::SSD1315>::value,
                "driver must remain non-movable");

  TEST_ASSERT_EQUAL_UINT32(1024,
      static_cast<uint32_t>(SSD1315::requiredFramebufferBytes(128, 8)));
  TEST_ASSERT_EQUAL_UINT16(0, SSD1315::maxDataBytesForWriteCapacity(0));
  TEST_ASSERT_EQUAL_UINT16(128, SSD1315::maxDataBytesForWriteCapacity(129));
}

void test_attach_is_zero_i2c_atomic_and_retains_binding_after_init_failure() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);

  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
  uint8_t* const ownedBuffer = display.getBuffer();
  TEST_ASSERT_NOT_NULL(ownedBuffer);

  SSD1315::Config invalid = cfg;
  invalid.maxWriteBytes = 3;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.attach(invalid).code));
  TEST_ASSERT_EQUAL_PTR(ownedBuffer, display.getBuffer());
  TEST_ASSERT_TRUE(display.isAttached());
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);

  SSD1315::Config aliased = cfg;
  aliased.externalBuffer = ownedBuffer;
  aliased.externalBufferSizeBytes =
      SSD1315::requiredFramebufferBytes(cfg.width, cfg.pageBufferPages);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.attach(aliased).code));
  TEST_ASSERT_EQUAL_PTR(ownedBuffer, display.getBuffer());
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);

  ownedBuffer[0] = 0xA5;
  ownedBuffer[1] = 0x5A;
  SSD1315::Config interiorAlias = cfg;
  interiorAlias.externalBuffer = ownedBuffer + 1;
  interiorAlias.externalBufferSizeBytes =
      SSD1315::requiredFramebufferBytes(cfg.width, cfg.pageBufferPages);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.validateConfig(interiorAlias).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.attach(interiorAlias).code));
  TEST_ASSERT_EQUAL_PTR(ownedBuffer, display.getBuffer());
  TEST_ASSERT_EQUAL_HEX8(0xA5, ownedBuffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, ownedBuffer[1]);
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);

  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  bus.failResult = SSD1315::TransportResult::Timeout(-71);
  bus.failOnWriteCall = bus.writeCalls + 1;
  const SSD1315::Status poll = display.pollOperation(bus.nowMs, 1, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(poll.code));
  SSD1315::OperationResult failed;
  TEST_ASSERT_TRUE(display.takeOperationResult(failed).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                          static_cast<uint8_t>(failed.state));
  TEST_ASSERT_EQUAL_INT32(-71, failed.status.detail);
  TEST_ASSERT_TRUE(display.isAttached());
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_PTR(ownedBuffer, display.getBuffer());

  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  SSD1315::OperationResult recovered;
  takeSuccessfulOperation(display, recovered);
}

void test_attach_rejects_invalid_write_capacities_before_i2c() {
  const uint16_t invalidCapacities[] = {0, 1, 2, 3, 130, UINT16_MAX};
  for (size_t index = 0;
       index < sizeof(invalidCapacities) / sizeof(invalidCapacities[0]);
       ++index) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.maxWriteBytes = invalidCapacities[index];
    const SSD1315::Status st = display.attach(cfg);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
                            static_cast<uint8_t>(st.code));
    TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
    TEST_ASSERT_FALSE(display.isAttached());
  }

  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.maxWriteBytes = 4;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
}

void test_small_write_capacity_rejects_unsplittable_commands_before_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.clearOnBegin = false;
  cfg.maxWriteBytes = 4;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  const uint32_t writesBefore = bus.writeCalls;
  const uint8_t opaqueList[] = {0xA0, 0x01, 0x02, 0x03};
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
      static_cast<uint8_t>(display.sendCommandList(
          opaqueList, sizeof(opaqueList)).code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  assertControlStateClean(display);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
      static_cast<uint8_t>(display.startHorizontalScroll(
          false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
      static_cast<uint8_t>(display.startVerticalScroll(
          false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
      static_cast<uint8_t>(display.startHorizontalScrollOperation(
          operationOptions(1), false, 0, 7,
          SSD1315::ScrollSpeed::FRAMES_5).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUFFER_OVERFLOW),
      static_cast<uint8_t>(display.startVerticalScrollOperation(
          operationOptions(1), false, 0, 7,
          SSD1315::ScrollSpeed::FRAMES_5, 1).code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  assertControlStateClean(display);
}

void test_initialize_and_resync_faults_cover_each_physical_stage() {
  for (uint8_t failStep = 1; failStep <= 17; ++failStep) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    bus.failOnWriteCall = failStep;
    bus.failResult = SSD1315::TransportResult::NackAddress(-80 - failStep);
    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
    pollOperationUntilTerminal(display, bus, 1, 1);

    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT16(failStep, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(failStep == 1 ? SSD1315::EffectState::NONE
                                           : SSD1315::EffectState::PARTIAL),
        static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
                            static_cast<uint8_t>(result.status.code));
    TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
    assertControlStateDirty(display, SSD1315::Err::I2C_NACK_ADDR);
  }

  const uint8_t resyncFailureTransactions[] = {18, 19, 20, 50};
  for (size_t index = 0;
       index < sizeof(resyncFailureTransactions) /
                   sizeof(resyncFailureTransactions[0]);
       ++index) {
    const uint8_t failTransaction = resyncFailureTransactions[index];
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    bus.failOnWriteCall = failTransaction;
    bus.failResult = SSD1315::TransportResult::Timeout(-120 - failTransaction);
    TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);

    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT16(failTransaction, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::EffectState::INDETERMINATE),
        static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                            static_cast<uint8_t>(result.status.code));
    TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
    if (failTransaction < 50) {
      TEST_ASSERT_TRUE(display.isDirty());
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                              static_cast<uint8_t>(result.power));
      assertControlStateClean(display);
    } else {
      TEST_ASSERT_FALSE(display.isDirty());
      TEST_ASSERT_EQUAL_UINT8(
          static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
          static_cast<uint8_t>(result.power));
      assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
    }
  }
}

void test_shutdown_and_scroll_faults_cover_each_operation_phase() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    bus.clearTransactions();
    bus.failOnWriteCall = bus.writeCalls + 2;
    bus.failResult = SSD1315::TransportResult::Timeout(-170);
    TEST_ASSERT_TRUE(display.startShutdown(operationOptions(2)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    const SSD1315::OperationProgress active = display.getOperationProgress();
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::OperationPhase::CHARGE_PUMP_OFF),
        static_cast<uint8_t>(active.phase));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                            static_cast<uint8_t>(active.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
        static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 1).code));
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT16(2, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::EffectState::INDETERMINATE),
        static_cast<uint8_t>(result.effect));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);

    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(3)).ok());
    pollOperationUntilTerminal(display, bus, 1, 1);
    takeSuccessfulOperation(display, result);
    bus.clearTransactions();
    bus.failOnWriteCall = bus.writeCalls + 2;
    bus.failResult = SSD1315::TransportResult::NackAddress(-171);
    TEST_ASSERT_TRUE(display.startShutdown(operationOptions(4)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
        static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 1).code));
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT16(2, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                            static_cast<uint8_t>(result.power));
    assertControlStateDirty(display, SSD1315::Err::I2C_NACK_ADDR);
  }

  for (uint8_t failStep = 1; failStep <= 3; ++failStep) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    bus.clearTransactions();
    bus.failOnWriteCall = bus.writeCalls + failStep;
    bus.failResult = SSD1315::TransportResult::Timeout(-180 - failStep);
    TEST_ASSERT_TRUE(display.startHorizontalScrollOperation(
        operationOptions(2), false, 0, 7,
        SSD1315::ScrollSpeed::FRAMES_5).ok());
    pollOperationUntilTerminal(display, bus, 1, 1);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT16(failStep, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::EffectState::INDETERMINATE),
        static_cast<uint8_t>(result.effect));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  }
}

void test_cooperative_scroll_cancellation_covers_each_boundary() {
  for (uint8_t confirmedSteps = 0; confirmedSteps <= 2; ++confirmedSteps) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
        operationOptions(2), true, 0, 7,
        SSD1315::ScrollSpeed::FRAMES_6, 1).ok());
    for (uint8_t step = 0; step < confirmedSteps; ++step) {
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    }
    const uint32_t writesBeforeCancel = bus.writeCalls;
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    TEST_ASSERT_EQUAL_UINT32(writesBeforeCancel, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::OperationState::CANCELLED),
        static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT16(confirmedSteps, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(confirmedSteps == 0 ? SSD1315::EffectState::NONE
                                                 : SSD1315::EffectState::PARTIAL),
        static_cast<uint8_t>(result.effect));
    if (confirmedSteps == 0) {
      assertControlStateClean(display);
    } else {
      assertControlStateDirty(display, SSD1315::Err::CANCELLED);
    }
  }
}

void test_all_cooperative_operations_respect_one_transaction_and_byte_budget() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.flushTimeoutMs = 0;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());

  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
      static_cast<uint8_t>(display.getOperationProgress().effect));
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT16(17, result.transactionCount);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));

  TEST_ASSERT_TRUE(display.startResync(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));

  display.setPixel(3, 3, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
      static_cast<uint8_t>(display.getOperationProgress().effect));
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.startSleep(operationOptions(4)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));

  TEST_ASSERT_TRUE(display.startWake(operationOptions(5)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));

  const uint32_t beforeHorizontalAdmission = bus.writeCalls;
  TEST_ASSERT_TRUE(display.startHorizontalScrollOperation(
      operationOptions(6), true, 0, 7,
      SSD1315::ScrollSpeed::FRAMES_5).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeHorizontalAdmission, bus.writeCalls);
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::OperationPhase::SCROLL_CONFIGURE),
      static_cast<uint8_t>(display.getOperationProgress().phase));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
      static_cast<uint8_t>(display.getOperationProgress().effect));
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::OperationKind::HORIZONTAL_SCROLL),
      static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT16(3, result.transactionCount);

  bus.clearTransactions();  // Both one-byte full-frame transfers need separate logs.
  TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
      operationOptions(7), false, 0, 7,
      SSD1315::ScrollSpeed::FRAMES_64, 1).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::OperationKind::VERTICAL_SCROLL),
      static_cast<uint8_t>(result.kind));
  TEST_ASSERT_EQUAL_UINT16(3 + 8 * (2 + 128), result.transactionCount);
  TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);

  TEST_ASSERT_TRUE(display.startShutdown(operationOptions(8)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
      static_cast<uint8_t>(display.getOperationProgress().effect));
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));
}

void test_resync_with_129_byte_capacity_sends_eight_full_chunks_before_display_on() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.maxWriteBytes = 129;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);

  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
  TEST_ASSERT_EQUAL_UINT16(8, result.dataChunkCount);
  TEST_ASSERT_EQUAL_UINT16(42, result.transactionCount);
  TEST_ASSERT_EQUAL_UINT32(8, countDataTransactions(bus));

  const size_t displayOnIndex = requireCommandIndex(bus, SSD1315::cmd::DISPLAY_ON);
  uint32_t payloadBeforeDisplayOn = 0;
  for (size_t index = 0; index < displayOnIndex; ++index) {
    const FakeBus::Transaction& tx = bus.transactions[index];
    if (tx.len > 0 && tx.data[0] == SSD1315::cmd::CTRL_DATA) {
      TEST_ASSERT_EQUAL_UINT32(129, static_cast<uint32_t>(tx.len));
      payloadBeforeDisplayOn += static_cast<uint32_t>(tx.len - 1);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(1024, payloadBeforeDisplayOn);
  TEST_ASSERT_EQUAL_UINT32(1, countCommand(bus, SSD1315::cmd::DISPLAY_ON));
}

void test_ambiguous_flush_timeout_retains_dirty_and_retry_readdresses() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT16(50, result.transactionCount);

  bus.clearTransactions();
  display.setPixel(7, 2, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
  bus.failResult = SSD1315::TransportResult::Timeout(-404);
  bus.failOnWriteCall = bus.writeCalls + 1;
  const SSD1315::Status failure = display.pollOperation(bus.nowMs, 1, 128);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(failure.code));
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::INDETERMINATE),
                          static_cast<uint8_t>(result.effect));
  TEST_ASSERT_TRUE(display.isDirty());

  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(bus.transactionCount >= 3);
  TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[0],
                                         SSD1315::cmd::SET_COL_ADDR));
  TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[1],
                                         SSD1315::cmd::SET_PAGE_ADDR));
  TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA,
                         bus.transactions[2].data[0]);
  TEST_ASSERT_FALSE(display.isDirty());
}

void test_cancellation_is_zero_i2c_during_init_and_each_flush_phase() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
    const uint32_t before = bus.writeCalls;
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    TEST_ASSERT_EQUAL_UINT32(before, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::CANCELLED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::NONE),
                            static_cast<uint8_t>(result.effect));
  }

  const SSD1315::OperationPhase phases[] = {
      SSD1315::OperationPhase::SET_COL_ADDR,
      SSD1315::OperationPhase::SET_PAGE_ADDR,
      SSD1315::OperationPhase::SEND_DATA};
  for (size_t target = 0; target < sizeof(phases) / sizeof(phases[0]); ++target) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
    for (uint32_t polls = 0;
         display.getOperationProgress().phase != phases[target] && polls < 64;
         ++polls) {
      const uint32_t beforePoll = bus.writeCalls;
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
      TEST_ASSERT_TRUE(bus.writeCalls - beforePoll <= 1);
    }
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(phases[target]),
        static_cast<uint8_t>(display.getOperationProgress().phase));
    const uint32_t beforeCancel = bus.writeCalls;
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    TEST_ASSERT_EQUAL_UINT32(beforeCancel, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::CANCELLED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_TRUE(display.isDirty());
  }
}

void test_deadlines_are_exact_and_wrap_safe_without_late_i2c() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = 100;
    TEST_ASSERT_TRUE(display.startInitialize(options).ok());
    TEST_ASSERT_TRUE(display.pollOperation(99, 1, 1).inProgress());
    const uint32_t beforeDeadline = bus.writeCalls;
    const SSD1315::Status timedOut = display.pollOperation(100, 1, 1);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                            static_cast<uint8_t>(timedOut.code));
    TEST_ASSERT_EQUAL_UINT32(beforeDeadline, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::TIMED_OUT),
                            static_cast<uint8_t>(result.state));
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    SSD1315::OperationOptions options = operationOptions(2);
    options.useDeadline = true;
    options.deadlineMs = 1;
    TEST_ASSERT_TRUE(display.startInitialize(options).ok());
    TEST_ASSERT_TRUE(display.pollOperation(UINT32_MAX - 1u, 1, 1).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(UINT32_MAX, 1, 1).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(0, 1, 1).inProgress());
    const uint32_t beforeDeadline = bus.writeCalls;
    const SSD1315::Status timedOut = display.pollOperation(1, 1, 1);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                            static_cast<uint8_t>(timedOut.code));
    TEST_ASSERT_EQUAL_UINT32(beforeDeadline, bus.writeCalls);
  }
}

void test_request_ids_are_busy_until_result_is_consumed_and_take_is_once() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(10)).ok());

  SSD1315::OperationResult result;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::RESULT_NOT_AVAILABLE),
      static_cast<uint8_t>(display.takeOperationResult(result).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.startInitialize(operationOptions(11)).code));
  pollOperationUntilTerminal(display, bus, 1, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.startResync(operationOptions(11)).code));
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(10, result.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::RESULT_NOT_AVAILABLE),
      static_cast<uint8_t>(display.takeOperationResult(result).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.startResync(operationOptions(10)).code));
  TEST_ASSERT_TRUE(display.startResync(operationOptions(11)).ok());
  TEST_ASSERT_TRUE(display.cancelOperation().ok());
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
}

void test_raw_success_invalidates_control_and_resync_restores_flush_admission() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  const uint32_t beforeRaw = bus.writeCalls;
  TEST_ASSERT_TRUE(display.sendCommand(SSD1315::cmd::NOP).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeRaw + 1, bus.writeCalls);
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  display.setPixel(0, 0, true);
  const uint32_t beforeRejectedFlush = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::CONTROL_STATE_UNKNOWN),
      static_cast<uint8_t>(display.startFlush(operationOptions(2)).code));
  TEST_ASSERT_EQUAL_UINT32(beforeRejectedFlush, bus.writeCalls);

  TEST_ASSERT_TRUE(display.startResync(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  assertControlStateClean(display);
  display.setPixel(1, 1, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(4)).ok());
  TEST_ASSERT_TRUE(display.cancelOperation().ok());
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
}

void test_raw_failure_certainty_and_direct_wake_control_gate() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  SSD1315::SettingsSnapshot before;
  TEST_ASSERT_TRUE(display.getSettings(before).ok());
  TEST_ASSERT_FALSE(before.controlStateDirty);
  TEST_ASSERT_TRUE(before.gddramSynchronized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(before.panelPowerState));

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::NackAddress(-81);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
      static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
  SSD1315::SettingsSnapshot afterAddressNack;
  TEST_ASSERT_TRUE(display.getSettings(afterAddressNack).ok());
  TEST_ASSERT_FALSE(afterAddressNack.controlStateDirty);
  TEST_ASSERT_TRUE(afterAddressNack.gddramSynchronized);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(afterAddressNack.panelPowerState));

  bus.failWriteRemaining = 1;
  bus.failResult = SSD1315::TransportResult::Timeout(-82);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
      static_cast<uint8_t>(display.sendCommand2(SSD1315::cmd::NOP, 0).code));
  SSD1315::SettingsSnapshot afterAmbiguousFailure;
  TEST_ASSERT_TRUE(display.getSettings(afterAmbiguousFailure).ok());
  TEST_ASSERT_TRUE(afterAmbiguousFailure.controlStateDirty);
  TEST_ASSERT_FALSE(afterAmbiguousFailure.gddramSynchronized);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
      static_cast<uint8_t>(afterAmbiguousFailure.panelPowerState));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
      static_cast<uint8_t>(afterAmbiguousFailure.controlStateError.code));

  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  const uint32_t writesBeforeRejectedWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::Err::CONTROL_STATE_UNKNOWN),
      static_cast<uint8_t>(display.setSleep(false).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforeRejectedWake, bus.writeCalls);
}

void test_invalidate_panel_state_cancels_active_operation_without_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  const uint32_t writesBeforeInvalidate = bus.writeCalls;

  display.invalidatePanelState();
  TEST_ASSERT_EQUAL_UINT32(writesBeforeInvalidate, bus.writeCalls);
  const SSD1315::OperationProgress progress = display.getOperationProgress();
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::CANCELLED),
                          static_cast<uint8_t>(progress.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                          static_cast<uint8_t>(progress.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
                          static_cast<uint8_t>(progress.power));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::CANCELLED),
                          static_cast<uint8_t>(progress.status.code));
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());

  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT32(1, result.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::RESULT_NOT_AVAILABLE),
      static_cast<uint8_t>(display.takeOperationResult(result).code));

  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  assertControlStateClean(display);
}

void test_direct_wake_invalidation_cancels_legacy_delay() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(10);
    display.invalidatePanelState();
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
    assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(20);
    TEST_ASSERT_TRUE(display.sendCommand(SSD1315::cmd::NOP).ok());
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(30);
    bus.failWriteRemaining = 1;
    bus.failResult = SSD1315::TransportResult::Timeout(-91);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
        static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(40);
    bus.failWriteRemaining = 1;
    bus.failResult = SSD1315::TransportResult::Timeout(-92);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
        static_cast<uint8_t>(display.setSleep(false).code));
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(50);
    TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(50, 1, 1).inProgress());
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
    assertControlStateDirty(display, SSD1315::Err::CANCELLED);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 100;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    display.tick(60);
    TEST_ASSERT_TRUE(display.startSleep(operationOptions(1)).ok());
    bus.failWriteRemaining = 1;
    bus.failResult = SSD1315::TransportResult::Timeout(-93);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
        static_cast<uint8_t>(display.pollOperation(60, 1, 1).code));
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    const uint32_t writesBeforeTick = bus.writeCalls;
    display.tick(200);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeTick, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
        static_cast<uint8_t>(display.panelPowerState()));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  }
}

void test_draw_text_n_and_touch_are_fixed_length_memory_only_and_never_wake() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.startSleep(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);

  display.clearDirty();
  char text[15];
  memset(text, 'A', sizeof(text));
  const uint32_t beforeMemoryWork = bus.writeCalls;
  TEST_ASSERT_EQUAL_INT16(90, SSD1315::SSD1315::getTextWidthN(text, sizeof(text)));
  TEST_ASSERT_EQUAL_INT16(90, display.drawTextN(0, 0, text, sizeof(text), true));
  display.touch();
  display.setPixel(127, 63, true);
  TEST_ASSERT_EQUAL_UINT32(beforeMemoryWork, bus.writeCalls);
  TEST_ASSERT_TRUE(display.isDirty());
  SSD1315::SettingsSnapshot settings;
  TEST_ASSERT_TRUE(display.getSettings(settings).ok());
  TEST_ASSERT_TRUE(settings.sleeping);
}

void test_detach_and_destructor_cancel_local_state_with_zero_i2c() {
  FakeBus bus;
  uint32_t writesBeforeDestruction = 0;
  {
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    const uint32_t beforeDetach = bus.writeCalls;
    display.detach();
    TEST_ASSERT_EQUAL_UINT32(beforeDetach, bus.writeCalls);
    TEST_ASSERT_FALSE(display.isAttached());
    display.detach();
    TEST_ASSERT_EQUAL_UINT32(beforeDetach, bus.writeCalls);

    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
    writesBeforeDestruction = bus.writeCalls;
  }
  TEST_ASSERT_EQUAL_UINT32(writesBeforeDestruction, bus.writeCalls);
}

void test_repeated_initialize_shutdown_and_rebind_are_explicit() {
  FakeBus busA;
  FakeBus busB;
  uint8_t bufferA[1024] = {};
  uint8_t bufferB[1024] = {};
  SSD1315::Config cfgA = makeConfig(busA);
  cfgA.externalBuffer = bufferA;
  cfgA.externalBufferSizeBytes = sizeof(bufferA);
  SSD1315::Config cfgB = makeConfig(busB);
  cfgB.externalBuffer = bufferB;
  cfgB.externalBufferSizeBytes = sizeof(bufferB);
  cfgB.chargePumpVoltage = SSD1315::ChargePumpVoltage::OFF;
  SSD1315::SSD1315 display;
  SSD1315::OperationResult result;

  TEST_ASSERT_TRUE(display.attach(cfgA).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, busA, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.startShutdown(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, busA, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_FALSE(display.isInitialized());

  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, busA, 1, 1);
  takeSuccessfulOperation(display, result);
  const uint32_t busAWrites = busA.writeCalls;
  TEST_ASSERT_TRUE(display.attach(cfgB).ok());
  TEST_ASSERT_EQUAL_UINT32(busAWrites, busA.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0, busB.writeCalls);
  TEST_ASSERT_EQUAL_PTR(bufferB, display.getBuffer());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, busB, 1, 1);
  takeSuccessfulOperation(display, result);
  busB.clearTransactions();
  TEST_ASSERT_TRUE(display.startShutdown(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, busB, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_FALSE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::UNINIT),
                          static_cast<uint8_t>(display.state()));
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(busB.transactionCount));
  TEST_ASSERT_TRUE(transactionHasCommand(busB.transactions[0],
                                         SSD1315::cmd::DISPLAY_OFF));
}

void test_offline_health_is_diagnostic_and_resync_still_attempts_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.offlineThreshold = 1;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  bus.failResult = SSD1315::TransportResult::NackAddress(-9);
  bus.failOnWriteCall = bus.writeCalls + 1;
  TEST_ASSERT_TRUE(display.startSleep(operationOptions(2)).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
      static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 1).code));
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  SSD1315::SettingsSnapshot settings;
  TEST_ASSERT_TRUE(display.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::OFFLINE),
                          static_cast<uint8_t>(settings.state));

  const uint32_t beforeResync = bus.writeCalls;
  TEST_ASSERT_TRUE(display.startResync(operationOptions(3)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeResync + 1, bus.writeCalls);
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.getSettings(settings).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::READY),
                          static_cast<uint8_t>(settings.state));
}

void test_owner_safe_power_admission_and_wake_cancellation_dirty_state() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 20;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  const uint32_t beforeOffFlush = bus.writeCalls;
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  TEST_ASSERT_TRUE(display.cancelOperation().ok());
  TEST_ASSERT_EQUAL_UINT32(beforeOffFlush, bus.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());

  const uint32_t beforeUnsafeWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
      static_cast<uint8_t>(display.startWake(operationOptions(3)).code));
  TEST_ASSERT_EQUAL_UINT32(beforeUnsafeWake, bus.writeCalls);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.startWake(operationOptions(4)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  const uint32_t beforeCancel = bus.writeCalls;
  TEST_ASSERT_TRUE(display.cancelOperation().ok());
  TEST_ASSERT_EQUAL_UINT32(beforeCancel, bus.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  assertControlStateDirty(display, SSD1315::Err::CANCELLED);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
                          static_cast<uint8_t>(result.power));

  TEST_ASSERT_TRUE(display.startResync(operationOptions(5)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  const uint32_t beforeDuplicateWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
      static_cast<uint8_t>(display.startWake(operationOptions(6)).code));
  TEST_ASSERT_EQUAL_UINT32(beforeDuplicateWake, bus.writeCalls);

  TEST_ASSERT_TRUE(display.startSleep(operationOptions(7)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  display.setPixel(10, 10, true);
  const uint32_t beforeDirtyWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
      static_cast<uint8_t>(display.startWake(operationOptions(8)).code));
  TEST_ASSERT_EQUAL_UINT32(beforeDirtyWake, bus.writeCalls);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(8)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  SSD1315::OperationOptions deadline = operationOptions(9);
  deadline.useDeadline = true;
  deadline.deadlineMs = bus.nowMs + 1;
  const uint32_t wakeStartMs = bus.nowMs;
  TEST_ASSERT_TRUE(display.startWake(deadline).ok());
  TEST_ASSERT_TRUE(display.pollOperation(wakeStartMs, 1, 1).inProgress());
  const uint32_t beforeDeadline = bus.writeCalls;
  TEST_ASSERT_TRUE(display.pollOperation(wakeStartMs + 1, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(beforeDeadline, bus.writeCalls);
  TEST_ASSERT_FALSE(display.controlStateDirty());
  TEST_ASSERT_TRUE(display.pollOperation(wakeStartMs + 22, 0, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeDeadline, bus.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::SUCCEEDED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::CONFIRMED),
                          static_cast<uint8_t>(result.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));
  TEST_ASSERT_FALSE(display.controlStateDirty());
}

void test_page_buffer_attach_is_safe_and_owner_flushes_while_off_before_wake() {
  {
    FakeBus noClockBus;
    SSD1315::Config noClockCfg = makeConfig(noClockBus);
    noClockCfg.pageBufferPages = 1;
    noClockCfg.displayOnDelayMs = 100;
    noClockCfg.nowMs = nullptr;
    noClockCfg.cooperativeYield = nullptr;
    SSD1315::SSD1315 noClockDisplay;
    TEST_ASSERT_TRUE(noClockDisplay.attach(noClockCfg).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::UNSUPPORTED),
                            static_cast<uint8_t>(noClockDisplay.recover().code));
    TEST_ASSERT_EQUAL_UINT32(0u, noClockBus.writeCalls);
  }

  FakeBus bus;
  uint8_t guardedBuffer[130] = {};
  guardedBuffer[0] = 0xA5;
  guardedBuffer[129] = 0x5A;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  cfg.externalBuffer = guardedBuffer + 1;
  cfg.externalBufferSizeBytes = 128;
  SSD1315::SSD1315 display;

  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.isPageBufferMode());
  TEST_ASSERT_EQUAL_UINT32(128, static_cast<uint32_t>(display.getBufferSize()));
  TEST_ASSERT_TRUE(display.firstPage().ok());
  display.fill();
  TEST_ASSERT_EQUAL_HEX8(0xA5, guardedBuffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, guardedBuffer[129]);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::UNSUPPORTED),
      static_cast<uint8_t>(display.startResync(operationOptions(1)).code));
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);

  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));

  // Initialization invalidates any earlier window sequence. Rendering starts
  // from page zero after consuming that operation's result.
  TEST_ASSERT_FALSE(display.isPageIterating());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  bus.clearTransactions();
  for (uint8_t page = 0; page < 8; ++page) {
    display.fill();
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(3u + page)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(128, result.bytesCompleted);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                            static_cast<uint8_t>(result.power));
    if (page < 7) {
      TEST_ASSERT_TRUE(display.nextPage());
    } else {
      TEST_ASSERT_FALSE(display.nextPage());
    }
  }
  TEST_ASSERT_EQUAL_UINT32(1024, countDataPayloadBytes(bus, 0xFF));
  TEST_ASSERT_EQUAL_UINT32(0, countCommand(bus, SSD1315::cmd::DISPLAY_ON));

  TEST_ASSERT_TRUE(display.startWake(operationOptions(11)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));
  TEST_ASSERT_EQUAL_HEX8(0xA5, guardedBuffer[0]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, guardedBuffer[129]);
}

void test_deadline_clips_each_transport_attempt_timeout_including_wrap() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.i2cTimeoutMs = 25;
    TEST_ASSERT_TRUE(display.attach(cfg).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = 107;
    TEST_ASSERT_TRUE(display.startInitialize(options).ok());
    TEST_ASSERT_TRUE(display.pollOperation(100, 8, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(bus.transactionCount));
    TEST_ASSERT_EQUAL_UINT32(7, bus.transactions[0].timeoutMs);
    TEST_ASSERT_TRUE(display.pollOperation(106, 1, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(1, bus.transactions[1].timeoutMs);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.i2cTimeoutMs = 25;
    TEST_ASSERT_TRUE(display.attach(cfg).ok());
    SSD1315::OperationOptions options = operationOptions(2);
    options.useDeadline = true;
    options.deadlineMs = 2;
    TEST_ASSERT_TRUE(display.startInitialize(options).ok());
    TEST_ASSERT_TRUE(display.pollOperation(UINT32_MAX, 1, 1).inProgress());
    TEST_ASSERT_EQUAL_UINT32(3, bus.transactions[0].timeoutMs);
  }
}

void test_cooperative_wake_delay_is_zero_i2c_and_wrap_safe() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 10;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  bus.nowMs = UINT32_MAX - 4u;
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 8, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(bus.transactionCount));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::OperationPhase::DISPLAY_ON_DELAY),
      static_cast<uint8_t>(display.getOperationProgress().phase));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
      static_cast<uint8_t>(display.getOperationProgress().effect));

  const uint32_t writesDuringDelay = bus.writeCalls;
  TEST_ASSERT_TRUE(display.pollOperation(UINT32_MAX, 8, 1).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(4, 8, 1).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(9, 8, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(writesDuringDelay, bus.writeCalls);
  TEST_ASSERT_TRUE(display.pollOperation(10, 8, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(writesDuringDelay, bus.writeCalls);

  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT16(1, result.transactionCount);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));
}

void test_cooperative_display_on_guard_starts_after_transport_callback() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 10;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  bus.nowMs = 100;
  bus.advanceNowOnDisplayOnMs = 50;
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(100, 1, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(150, bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(bus.transactionCount));

  const uint32_t writesAfterDisplayOn = bus.writeCalls;
  TEST_ASSERT_TRUE(display.pollOperation(150, 0, 1).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(160, 0, 1).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(161, 0, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(writesAfterDisplayOn, bus.writeCalls);
  takeSuccessfulOperation(display, result);
}

void test_invalid_poll_budget_does_not_advance_legacy_power_guard() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 20;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t invalidPollMs = bus.nowMs + 100;

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.pollOperation(invalidPollMs, 9, 1).code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::STARTING),
      static_cast<uint8_t>(display.panelPowerState()));

  TEST_ASSERT_TRUE(display.pollOperation(invalidPollMs + 20, 0, 1).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::STARTING),
      static_cast<uint8_t>(display.panelPowerState()));
  TEST_ASSERT_TRUE(display.pollOperation(invalidPollMs + 41, 0, 1).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
      static_cast<uint8_t>(display.panelPowerState()));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_invalid_poll_flush_budget_does_not_advance_legacy_power_guard() {
  FakeBus bus;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 20;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  const uint32_t writesBefore = bus.writeCalls;
  const uint32_t invalidPollMs = bus.nowMs + 100;

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.pollFlush(invalidPollMs, 1, 0).code));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::STARTING),
      static_cast<uint8_t>(display.panelPowerState()));

  TEST_ASSERT_TRUE(display.pollFlush(invalidPollMs, 0, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::STARTING),
      static_cast<uint8_t>(display.panelPowerState()));
  TEST_ASSERT_TRUE(display.pollFlush(invalidPollMs + 21, 0, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
      static_cast<uint8_t>(display.panelPowerState()));
  TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
}

void test_resync_init_failure_preserves_prior_completed_flush_status() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  attachAndInitialize(display, bus, makeConfig(bus));
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::DONE),
      static_cast<uint8_t>(display.getFlushStatus().phase));

  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::Timeout(-501);
  TEST_ASSERT_TRUE(display.startResync(operationOptions(3)).ok());
  const SSD1315::Status failure = display.pollOperation(bus.nowMs, 1, 128);

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(failure.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::DONE),
      static_cast<uint8_t>(display.getFlushStatus().phase));
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
}

void test_resync_display_on_failure_preserves_completed_flush_status() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());

  SSD1315::Status terminal = SSD1315::Error(
      SSD1315::Err::IN_PROGRESS, "resync test pending");
  for (uint16_t poll = 0; poll < 100; ++poll) {
    if (display.getOperationProgress().phase ==
        SSD1315::OperationPhase::DISPLAY_ON) {
      bus.failOnWriteCall = bus.writeCalls + 1u;
      bus.failResult = SSD1315::TransportResult::Timeout(-502);
    }
    terminal = display.pollOperation(bus.nowMs, 1, 128);
    if (!terminal.inProgress()) break;
    bus.nowMs++;
  }

  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_TIMEOUT),
                          static_cast<uint8_t>(terminal.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::FlushPhase::DONE),
      static_cast<uint8_t>(display.getFlushStatus().phase));
  const uint32_t failuresBeforeSettlingFlush = display.totalFailures();
  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 0, 0).ok());
  TEST_ASSERT_EQUAL_UINT32(failuresBeforeSettlingFlush, display.totalFailures());
}

void test_active_or_unconsumed_operation_blocks_direct_i2c_and_legacy_flush_paths() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  display.setPixel(4, 4, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  const uint32_t writesBeforeRejectedCalls = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.setContrast(0x55).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.requestFlush().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.requestFlushRect(0, 0, 1, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.pollFlush(bus.nowMs, 1, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.waitFlush(bus.nowMs, 1).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforeRejectedCalls, bus.writeCalls);

  pollOperationUntilTerminal(display, bus, 1, 1);
  const uint32_t writesBeforePendingResultCalls = bus.writeCalls;
  display.setPixel(5, 4, true);
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.clearDirtyIfIdle().code));
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.setContrast(0x55).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.requestFlush().code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.requestFlushRect(0, 0, 1, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.pollFlush(bus.nowMs, 1, 1).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.waitFlush(bus.nowMs, 1).code));
  display.tick(bus.nowMs);
  TEST_ASSERT_EQUAL_UINT32(writesBeforePendingResultCalls, bus.writeCalls);

  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_TRUE(display.setContrast(0x55).ok());
  TEST_ASSERT_EQUAL_UINT32(writesBeforePendingResultCalls + 1, bus.writeCalls);
}

void test_rebind_preserves_active_and_terminal_operation_provenance() {
  FakeBus busA;
  FakeBus busB;
  uint8_t bufferA[1024] = {};
  uint8_t bufferB[1024];
  memset(bufferB, 0xA5, sizeof(bufferB));
  SSD1315::Config cfgA = makeConfig(busA);
  cfgA.externalBuffer = bufferA;
  cfgA.externalBufferSizeBytes = sizeof(bufferA);
  SSD1315::Config cfgB = makeConfig(busB);
  cfgB.externalBuffer = bufferB;
  cfgB.externalBufferSizeBytes = sizeof(bufferB);
  SSD1315::SSD1315 display;
  attachAndInitialize(display, busA, cfgA);

  TEST_ASSERT_TRUE(display.startSleep(operationOptions(2)).ok());
  const uint32_t writesBeforeActiveRebind = busA.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.attach(cfgB).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforeActiveRebind, busA.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(0, busB.writeCalls);
  TEST_ASSERT_EQUAL_HEX8(0xA5, bufferB[0]);
  TEST_ASSERT_EQUAL_PTR(bufferA, display.getBuffer());

  pollOperationUntilTerminal(display, busA, 1, 1);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.attach(cfgB).code));
  TEST_ASSERT_EQUAL_HEX8(0xA5, bufferB[0]);
  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT32(2, result.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationKind::SLEEP),
                          static_cast<uint8_t>(result.kind));

  TEST_ASSERT_TRUE(display.attach(cfgB).ok());
  TEST_ASSERT_EQUAL_PTR(bufferB, display.getBuffer());
  TEST_ASSERT_EQUAL_HEX8(0x00, bufferB[0]);
  TEST_ASSERT_EQUAL_UINT32(0, busB.writeCalls);

  attachAndInitialize(display, busB, cfgB, 1);
  TEST_ASSERT_TRUE(display.startShutdown(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, busB, 1, 1);
  const uint32_t writesBeforePendingShutdown = busB.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
      static_cast<uint8_t>(display.startHorizontalScrollOperation(
          operationOptions(3), false, 0, 7,
          SSD1315::ScrollSpeed::FRAMES_5).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforePendingShutdown, busB.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::NOT_INITIALIZED),
      static_cast<uint8_t>(display.sendCommand(SSD1315::cmd::NOP).code));
}

void test_no_i2c_terminal_outcomes_do_not_change_transport_health() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  attachAndInitialize(display, bus, makeConfig(bus));
  SSD1315::SettingsSnapshot before;
  TEST_ASSERT_TRUE(display.getSettings(before).ok());

  display.clearDirty();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  const uint32_t writesBeforeEmpty = bus.writeCalls;
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(writesBeforeEmpty, bus.writeCalls);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT16(0, result.transactionCount);

  SSD1315::OperationOptions deadline = operationOptions(3);
  deadline.useDeadline = true;
  deadline.deadlineMs = bus.nowMs;
  TEST_ASSERT_TRUE(display.startInitialize(deadline).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
      static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 1).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforeEmpty, bus.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::TIMED_OUT),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_EQUAL_UINT16(0, result.transactionCount);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::NONE),
                          static_cast<uint8_t>(result.effect));

  SSD1315::SettingsSnapshot after;
  TEST_ASSERT_TRUE(display.getSettings(after).ok());
  TEST_ASSERT_EQUAL_UINT32(before.totalSuccess, after.totalSuccess);
  TEST_ASSERT_EQUAL_UINT32(before.totalFailures, after.totalFailures);
  TEST_ASSERT_EQUAL_UINT8(before.consecutiveFailures, after.consecutiveFailures);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::DriverState::READY),
                          static_cast<uint8_t>(after.state));
}

void test_cooperative_operations_publish_health_once_at_terminal_result() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  attachAndInitialize(display, bus, makeConfig(bus));

  display.setPixel(0, 0, true);
  const uint32_t successBeforeFlush = display.totalSuccess();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(successBeforeFlush + 1u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());

  display.setPixel(1, 0, true);
  const uint32_t successBeforeFailure = display.totalSuccess();
  bus.failOnWriteCall = bus.writeCalls + 1u;
  bus.failResult = SSD1315::TransportResult::NackAddress(-71);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
      static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 128).code));
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT32(successBeforeFailure, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(1u, display.consecutiveFailures());

  TEST_ASSERT_TRUE(display.startResync(operationOptions(4)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(successBeforeFailure + 1u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalFailures());
  TEST_ASSERT_EQUAL_UINT8(0u, display.consecutiveFailures());
}

void test_cooperative_poll_boundaries_and_zero_i2c_delay_completion() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 10;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  const SSD1315::OperationProgress initial = display.getOperationProgress();
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 0, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(initial.phase),
      static_cast<uint8_t>(display.getOperationProgress().phase));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(display.pollOperation(bus.nowMs, 9, 1).code));
  TEST_ASSERT_EQUAL_UINT32(0, bus.writeCalls);
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 8, 1).inProgress());
  TEST_ASSERT_EQUAL_UINT32(8, bus.writeCalls);
  pollOperationUntilTerminal(display, bus, 8, 1);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT16(17, result.transactionCount);

  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 0).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 0).inProgress());
  const size_t beforeData = bus.transactionCount;
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 0).inProgress());
  TEST_ASSERT_EQUAL_UINT32(65,
      static_cast<uint32_t>(bus.transactions[beforeData].len));
  pollOperationUntilTerminal(display, bus, 8, 64);
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
  const uint32_t writesDuringDelay = bus.writeCalls;
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs + 10, 0, 1).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs + 21, 0, 1).ok());
  TEST_ASSERT_EQUAL_UINT32(writesDuringDelay, bus.writeCalls);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(result.power));
}

void test_shutdown_wake_and_vertical_scroll_terminal_boundaries() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    bus.failOnWriteCall = bus.writeCalls + 1;
    bus.failResult = SSD1315::TransportResult::NackAddress(-501);
    TEST_ASSERT_TRUE(display.startShutdown(operationOptions(2)).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::I2C_NACK_ADDR),
        static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 1).code));
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT32(2, result.requestId);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationKind::SHUTDOWN),
                            static_cast<uint8_t>(result.kind));
    TEST_ASSERT_EQUAL_UINT16(1, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::NONE),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_INT32(-501, result.status.detail);
  }

  for (uint8_t terminalMode = 0; terminalMode < 2; ++terminalMode) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    SSD1315::OperationOptions options = operationOptions(2);
    if (terminalMode == 1) {
      options.useDeadline = true;
      options.deadlineMs = bus.nowMs + 1;
    }
    TEST_ASSERT_TRUE(display.startShutdown(options).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    const uint32_t writesAfterOff = bus.writeCalls;
    if (terminalMode == 0) {
      TEST_ASSERT_TRUE(display.cancelOperation().ok());
    } else {
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
          static_cast<uint8_t>(display.pollOperation(bus.nowMs + 1, 1, 1).code));
    }
    TEST_ASSERT_EQUAL_UINT32(writesAfterOff, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT16(1, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                            static_cast<uint8_t>(result.power));
    assertControlStateDirty(display, terminalMode == 0
        ? SSD1315::Err::CANCELLED : SSD1315::Err::TIMEOUT);
  }

  for (uint8_t failStep = 1; failStep <= 3; ++failStep) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    bus.failOnWriteCall = bus.writeCalls + failStep;
    bus.failResult = SSD1315::TransportResult::Timeout(-510 - failStep);
    TEST_ASSERT_TRUE(display.startVerticalScrollOperation(
        operationOptions(2), true, 0, 7,
        SSD1315::ScrollSpeed::FRAMES_6, 1).ok());
    pollOperationUntilTerminal(display, bus, 1, 1);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT32(2, result.requestId);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::OperationKind::VERTICAL_SCROLL),
        static_cast<uint8_t>(result.kind));
    TEST_ASSERT_EQUAL_UINT16(failStep, result.transactionCount);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SSD1315::EffectState::INDETERMINATE),
        static_cast<uint8_t>(result.effect));
    assertControlStateDirty(display, SSD1315::Err::I2C_TIMEOUT);
  }

  for (uint8_t ambiguous = 0; ambiguous < 2; ++ambiguous) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    attachAndInitialize(display, bus, makeConfig(bus));
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    bus.failOnWriteCall = bus.writeCalls + 1;
    bus.failResult = ambiguous
        ? SSD1315::TransportResult::Timeout(-522)
        : SSD1315::TransportResult::NackAddress(-521);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
    (void)display.pollOperation(bus.nowMs, 1, 1);
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationKind::WAKE),
                            static_cast<uint8_t>(result.kind));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ambiguous
        ? SSD1315::EffectState::INDETERMINATE : SSD1315::EffectState::NONE),
        static_cast<uint8_t>(result.effect));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
                            static_cast<uint8_t>(result.power));
    assertControlStateDirty(display, ambiguous
        ? SSD1315::Err::I2C_TIMEOUT : SSD1315::Err::I2C_NACK_ADDR);
  }
}

void test_pure_flush_cancellation_preserves_retry_and_first_page_is_busy() {
  const SSD1315::OperationPhase phases[] = {
      SSD1315::OperationPhase::SET_COL_ADDR,
      SSD1315::OperationPhase::SET_PAGE_ADDR,
      SSD1315::OperationPhase::SEND_DATA};
  for (size_t target = 0; target < sizeof(phases) / sizeof(phases[0]); ++target) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    display.setPixel(5, 5, true);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
    while (display.getOperationProgress().phase != phases[target]) {
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 1).inProgress());
    }
    uint8_t* const buffer = display.getBuffer();
    const uint8_t firstByte = buffer[0];
    const uint32_t writesBeforeFirstPage = bus.writeCalls;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::BUSY),
        static_cast<uint8_t>(display.firstPage().code));
    TEST_ASSERT_EQUAL_HEX8(firstByte, buffer[0]);
    TEST_ASSERT_EQUAL_UINT32(writesBeforeFirstPage, bus.writeCalls);
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::CANCELLED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_TRUE(display.isDirty());
    assertControlStateClean(display);

    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_TRUE(bus.transactionCount >= 3);
    TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[0],
                                           SSD1315::cmd::SET_COL_ADDR));
    TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[1],
                                           SSD1315::cmd::SET_PAGE_ADDR));
    TEST_ASSERT_EQUAL_HEX8(SSD1315::cmd::CTRL_DATA,
                           bus.transactions[2].data[0]);
  }

  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.pageIterationActive);
  TEST_ASSERT_EQUAL_HEX8(0xFFu, snap.dirtyPages);
}

void test_invalid_config_matrix_and_vertical_start_line_are_atomic() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config good = makeConfig(bus);
  TEST_ASSERT_TRUE(display.attach(good).ok());
  uint8_t* const originalBuffer = display.getBuffer();
  const uint32_t writesBefore = bus.writeCalls;
  const auto reject = [&](const SSD1315::Config& bad, SSD1315::Err expected) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(display.attach(bad).code));
    TEST_ASSERT_EQUAL_PTR(originalBuffer, display.getBuffer());
    TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
  };

  SSD1315::Config bad = good;
  bad.controllerProfile = static_cast<SSD1315::ControllerProfile>(0xFF);
  reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.chargePumpVoltage = static_cast<SSD1315::ChargePumpVoltage>(0xFF);
  reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.iref = static_cast<SSD1315::IrefSelection>(0xFF);
  reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.vcomh = static_cast<SSD1315::VcomhLevel>(0xFF);
  reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.clockDivide = 0; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.clockDivide = 17; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.oscFrequency = 16; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.prechargePhase1 = 0; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.prechargePhase2 = 16; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.displayOffset = 64; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.startLine = 64; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.height = 16; bad.pageBufferPages = 2; bad.startLine = 16;
  reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.i2cTimeoutMs = 0; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.byteBudgetPerTick = 0; reject(bad, SSD1315::Err::INVALID_CONFIG);
  bad = good; bad.pageBufferPages = 0; reject(bad, SSD1315::Err::INVALID_PAGE_COUNT);
  bad = good; bad.externalBufferSizeBytes = 1024;
  reject(bad, SSD1315::Err::INVALID_CONFIG);

  FakeBus scrollBus;
  SSD1315::SSD1315 scrollDisplay;
  SSD1315::Config scrollCfg = makeConfig(scrollBus);
  scrollCfg.startLine = 8;
  TEST_ASSERT_TRUE(scrollDisplay.begin(scrollCfg).ok());
  scrollBus.clearTransactions();
  const uint32_t scrollWritesBefore = scrollBus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::INVALID_CONFIG),
      static_cast<uint8_t>(scrollDisplay.setVerticalScrollArea(0, 8).code));
  TEST_ASSERT_EQUAL_UINT32(scrollWritesBefore, scrollBus.writeCalls);
  TEST_ASSERT_TRUE(scrollDisplay.startVerticalScroll(
      false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 63).ok());
  TEST_ASSERT_EQUAL_UINT32(3, static_cast<uint32_t>(scrollBus.transactionCount));
}

void test_raw_overloads_tick_policy_helpers_and_minimum_capacity() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.inactivitySleepMs = 1;
  cfg.pageCycleMs = 1;
  TEST_ASSERT_TRUE(display.attach(cfg).ok());
  TEST_ASSERT_TRUE(display.startResync(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  const uint32_t beforeTick = bus.writeCalls;
  display.setAutoSleep(1);
  display.setPageCycleInterval(1);
  display.setUserPageCount(3);
  display.setActiveUserPage(2);
  display.tick(bus.nowMs + 100000);
  TEST_ASSERT_EQUAL_UINT32(beforeTick, bus.writeCalls);
  TEST_ASSERT_FALSE(display.isSleeping());
  TEST_ASSERT_EQUAL_UINT8(2, display.getActiveUserPage());

  const uint8_t list[] = {SSD1315::cmd::NORMAL_DISPLAY};
  TEST_ASSERT_TRUE(display.sendCommand(SSD1315::cmd::NORMAL_DISPLAY).ok());
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  TEST_ASSERT_TRUE(display.startResync(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128); takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.sendCommand2(SSD1315::cmd::SET_CONTRAST, 0x7F).ok());
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  TEST_ASSERT_TRUE(display.startResync(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128); takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.sendCommand3(SSD1315::cmd::SET_VERT_SCROLL_AREA, 0, 64).ok());
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  TEST_ASSERT_TRUE(display.startResync(operationOptions(4)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128); takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.sendCommandList(list, sizeof(list)).ok());
  assertControlStateDirty(display, SSD1315::Err::CONTROL_STATE_UNKNOWN);
  TEST_ASSERT_TRUE(display.startResync(operationOptions(5)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128); takeSuccessfulOperation(display, result);
  const uint32_t beforeEmpty = bus.writeCalls;
  TEST_ASSERT_TRUE(display.sendCommandList(nullptr, 0).ok());
  TEST_ASSERT_EQUAL_UINT32(beforeEmpty, bus.writeCalls);
  assertControlStateClean(display);

  TEST_ASSERT_EQUAL_UINT32(0,
      static_cast<uint32_t>(SSD1315::requiredFramebufferBytes(0, 8)));
  TEST_ASSERT_EQUAL_UINT32(128,
      static_cast<uint32_t>(SSD1315::requiredFramebufferBytes(128, 1)));
  TEST_ASSERT_EQUAL_UINT16(0, SSD1315::maxDataBytesForWriteCapacity(1));
  TEST_ASSERT_EQUAL_UINT16(3, SSD1315::maxDataBytesForWriteCapacity(4));
  TEST_ASSERT_EQUAL_UINT16(UINT16_MAX - 1u,
                          SSD1315::maxDataBytesForWriteCapacity(UINT16_MAX));

  FakeBus smallBus;
  SSD1315::SSD1315 small;
  SSD1315::Config smallCfg = makeConfig(smallBus);
  smallCfg.maxWriteBytes = 4;
  TEST_ASSERT_TRUE(small.attach(smallCfg).ok());
  TEST_ASSERT_TRUE(small.startResync(operationOptions(1)).ok());
  // The seven NOP of a start do not fit before its first command: three transfers more.
  pollOperationUntilTerminal(small, smallBus, 8, 128, 4096, 3);
  takeSuccessfulOperation(small, result);
  TEST_ASSERT_EQUAL_UINT32(378 + 3, smallBus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
  TEST_ASSERT_EQUAL_UINT16(344, result.dataChunkCount);
  TEST_ASSERT_EQUAL_UINT16(378, result.transactionCount);
  TEST_ASSERT_FALSE(smallBus.transactionOverflow);
}

void test_blocking_clock_stall_marks_command_state_uncertain() {
  FakeBus bus;
  bus.advanceNowOnYield = false;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 5;
  cfg.flushTimeoutMs = 5;
  SSD1315::SSD1315 display;
  const SSD1315::Status st = display.begin(cfg);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
                          static_cast<uint8_t>(st.code));
  TEST_ASSERT_TRUE(bus.yieldCalls > 0);
  TEST_ASSERT_EQUAL_UINT32(50u, bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(1u, countCommand(bus, SSD1315::cmd::DISPLAY_ON));
  TEST_ASSERT_TRUE(display.isAttached());
  TEST_ASSERT_TRUE(display.isInitialized());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::UNKNOWN),
                          static_cast<uint8_t>(display.panelPowerState()));
  assertControlStateDirty(display, SSD1315::Err::TIMEOUT);
  SSD1315::OperationResult result;
  result.requestId = 0xDEADBEEFu;
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(SSD1315::Err::RESULT_NOT_AVAILABLE),
      static_cast<uint8_t>(display.takeOperationResult(result).code));
  TEST_ASSERT_EQUAL_UINT32(0xDEADBEEFu, result.requestId);
}

void test_blocking_progress_is_not_a_stalled_clock() {
  FakeBus bus;
  bus.advanceNowOnYield = false;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.displayOnDelayMs = 0;
  cfg.flushTimeoutMs = 0;
  cfg.i2cTimeoutMs = 1;
  cfg.byteBudgetPerTick = 1;
  cfg.maxWriteBytes = 4;

  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(cfg).ok());
  TEST_ASSERT_EQUAL_UINT32(1058u + 3u, bus.writeCalls);
  TEST_ASSERT_TRUE(bus.yieldCalls > 32u);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_FALSE(display.controlStateDirty());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(display.panelPowerState()));
  TEST_ASSERT_EQUAL_UINT32(1u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());

  TEST_ASSERT_TRUE(display.recover().ok());
  TEST_ASSERT_EQUAL_UINT32(2u * (1058u + 3u), bus.writeCalls);
  TEST_ASSERT_EQUAL_UINT32(2u, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(0u, display.totalFailures());

  FakeBus noClockBus;
  noClockBus.advanceNowOnYield = false;
  SSD1315::Config noClockCfg = makeConfig(noClockBus);
  noClockCfg.nowMs = nullptr;
  noClockCfg.displayOnDelayMs = 0;
  noClockCfg.flushTimeoutMs = 0;
  noClockCfg.i2cTimeoutMs = 1;
  noClockCfg.byteBudgetPerTick = 1;
  noClockCfg.maxWriteBytes = 4;
  SSD1315::SSD1315 noClockDisplay;
  TEST_ASSERT_TRUE(noClockDisplay.begin(noClockCfg).ok());
  TEST_ASSERT_EQUAL_UINT32(1058u + 3u, noClockBus.writeCalls);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                          static_cast<uint8_t>(noClockDisplay.panelPowerState()));
}

void test_wake_requires_complete_gddram_baseline_not_only_clean_dirty_bits() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.attach(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
  display.setPixel(0, 0, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  SSD1315::SettingsSnapshot snap;
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_FALSE(snap.gddramSynchronized);
  const uint32_t beforeRejectedWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
      static_cast<uint8_t>(display.startWake(operationOptions(3)).code));
  TEST_ASSERT_EQUAL_UINT32(beforeRejectedWake, bus.writeCalls);

  display.markAllDirty();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.getSettings(snap).ok());
  TEST_ASSERT_TRUE(snap.gddramSynchronized);
  TEST_ASSERT_TRUE(display.startWake(operationOptions(4)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.startSleep(operationOptions(5)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
  display.setPixel(1, 1, true);
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(6)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.startWake(operationOptions(7)).ok());
  pollOperationUntilTerminal(display, bus, 1, 1);
  takeSuccessfulOperation(display, result);
}

void test_display_on_rechecks_gddram_after_admission_and_resync_flush() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  TEST_ASSERT_TRUE(display.begin(cfg).ok());

  TEST_ASSERT_TRUE(display.startSleep(operationOptions(1)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  const uint32_t successBeforeWake = display.totalSuccess();
  const uint32_t failuresBeforeWake = display.totalFailures();
  TEST_ASSERT_TRUE(display.startWake(operationOptions(2)).ok());
  display.setPixel(0, 0, true);
  const uint32_t writesBeforeRejectedWake = bus.writeCalls;
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
      static_cast<uint8_t>(display.pollOperation(bus.nowMs, 1, 128).code));
  TEST_ASSERT_EQUAL_UINT32(writesBeforeRejectedWake, bus.writeCalls);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::FAILED),
                          static_cast<uint8_t>(result.state));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::NONE),
                          static_cast<uint8_t>(result.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));
  TEST_ASSERT_EQUAL_UINT32(successBeforeWake, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(failuresBeforeWake, display.totalFailures());

  const uint32_t displayOnBeforeResync =
      countCommand(bus, SSD1315::cmd::DISPLAY_ON);
  const uint32_t successBeforeResync = display.totalSuccess();
  const uint32_t failuresBeforeResync = display.totalFailures();
  TEST_ASSERT_TRUE(display.startResync(operationOptions(3)).ok());
  for (uint32_t poll = 0; poll < 128; ++poll) {
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs++, 1, 128).inProgress());
    const SSD1315::OperationProgress progress = display.getOperationProgress();
    if (progress.phase == SSD1315::OperationPhase::SET_COL_ADDR &&
        progress.currentPage == 1) {
      break;
    }
    if (poll == 127) {
      TEST_FAIL_MESSAGE("resync did not reach the second page");
    }
  }
  display.setPixel(0, 0, false);  // Mutate page 0 after its transfer completed.
  pollOperationUntilTerminal(display, bus, 1, 128);
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::STATE_ERROR),
                          static_cast<uint8_t>(result.status.code));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                          static_cast<uint8_t>(result.effect));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::OFF),
                          static_cast<uint8_t>(result.power));
  TEST_ASSERT_EQUAL_UINT32(displayOnBeforeResync,
      countCommand(bus, SSD1315::cmd::DISPLAY_ON));
  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_FALSE(display.controlStateDirty());
  TEST_ASSERT_EQUAL_UINT32(successBeforeResync, display.totalSuccess());
  TEST_ASSERT_EQUAL_UINT32(failuresBeforeResync, display.totalFailures());

  TEST_ASSERT_TRUE(display.startResync(operationOptions(4)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(displayOnBeforeResync + 1u,
      countCommand(bus, SSD1315::cmd::DISPLAY_ON));
}

void checkEmptyPageFlushes(uint8_t pages, bool cooperative, EmptyFlush empty,
                           uint8_t repeats) {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = pages;
  attachAndInitialize(display, bus, cfg);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.firstPage().ok());
  uint32_t requestId = 2;
  SSD1315::OperationResult result;
  for (uint8_t page = 0; page < 8; page += pages) {
    TEST_ASSERT_EQUAL(page * 8, display.pageBufferYOffset());
    const uint32_t successes = display.totalSuccess();
    display.setPixel(page, page * 8, true);
    if (cooperative) {
      TEST_ASSERT_TRUE(display.startFlush(operationOptions(requestId)).ok());
      pollOperationUntilTerminal(display, bus);
      takeSuccessfulOperation(display, result);
      TEST_ASSERT_EQUAL_UINT32(requestId, result.requestId);
      ++requestId;
    } else {
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      drainFlush(display, bus);
    }
    TEST_ASSERT_FALSE(display.isDirty());
    const uint32_t writes = bus.writeCalls;
    for (uint8_t i = 0; i < repeats; ++i) {
      requestEmptyFlush(display, bus, empty, requestId++);
    }
    const bool more = page + pages < 8;
    TEST_ASSERT_EQUAL(more, display.nextPage());
    TEST_ASSERT_FALSE(display.isFlushing());
    TEST_ASSERT_EQUAL(more, display.isPageIterating());
    TEST_ASSERT_EQUAL_UINT32(writes, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(successes + 1, display.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
  }
  // Two address writes and two 64-byte data writes per physical page.
  TEST_ASSERT_EQUAL_UINT32(32, bus.transactionCount);
  uint8_t ram[8][128];
  decodeFrame(bus, 0, bus.transactionCount, 64, ram);
  TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
  TEST_ASSERT_TRUE(display.startWake(operationOptions(requestId)).ok());
  pollOperationUntilTerminal(display, bus);
  takeSuccessfulOperation(display, result);
}

void test_empty_flushes_preserve_completed_page_windows() {
  for (uint8_t pages : {1, 3, 7}) {
    for (bool cooperative : {true, false}) {
      for (EmptyFlush empty : {EmptyFlush::COOPERATIVE, EmptyFlush::LEGACY,
                               EmptyFlush::OFF_PANEL}) {
        for (uint8_t repeats : {1, 5}) {
          checkEmptyPageFlushes(pages, cooperative, empty, repeats);
        }
      }
    }
  }
}

void test_empty_flushes_consume_done_outside_iteration() {
  for (EmptyFlush empty : {EmptyFlush::COOPERATIVE, EmptyFlush::LEGACY,
                           EmptyFlush::OFF_PANEL}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
    display.setPixel(4, 0, true);
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    drainFlush(display, bus);
    TEST_ASSERT_EQUAL(SSD1315::FlushPhase::DONE, display.getFlushStatus().phase);
    const uint32_t successes = display.totalSuccess();
    requestEmptyFlush(display, bus, empty, 10);
    TEST_ASSERT_EQUAL(SSD1315::FlushPhase::IDLE, display.getFlushStatus().phase);
    TEST_ASSERT_EQUAL_UINT32(successes, display.totalSuccess());
  }
}

void test_flush_after_window_mutation_is_not_empty() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.firstPage().ok());
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 3, 128).inProgress());
  display.setPixel(0, 0, true);
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_TRUE(display.isDirty());
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT32(128, result.bytesCompleted);
  TEST_ASSERT_EQUAL_UINT32(4, bus.transactionCount);
  TEST_ASSERT_EQUAL_HEX8(0x01, bus.transactions[2].data[1]);
  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT8(1, display.currentPageIndex());
  TEST_ASSERT_FALSE(display.isFlushing());
}

void test_page_iteration_retries_mutation_before_advancing_window() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.firstPage().ok());
  display.fill();

  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
  display.setPixel(0, 0, false);
  pollOperationUntilTerminal(display, bus, 1, 128);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);

  TEST_ASSERT_TRUE(display.isDirty());
  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT8(0u, display.currentPageIndex());
  TEST_ASSERT_TRUE(display.isPageIterating());

  TEST_ASSERT_TRUE(display.startFlush(operationOptions(3)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_TRUE(display.nextPage());
  TEST_ASSERT_EQUAL_UINT8(1u, display.currentPageIndex());
}

void test_partial_page_render_flushes_full_windows_before_wake() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  attachAndInitialize(display, bus, cfg);
  bus.clearTransactions();
  TEST_ASSERT_TRUE(display.firstPage().ok());

  SSD1315::OperationResult result;
  for (uint8_t page = 0; page < 8; ++page) {
    display.setPixel(page, display.pageBufferYOffset(), true);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(page + 2u)).ok());
    pollOperationUntilTerminal(display, bus, 1, 128);

    const uint8_t windowBeforeConsume = display.currentPageIndex();
    TEST_ASSERT_TRUE(display.nextPage());
    TEST_ASSERT_EQUAL_UINT8(windowBeforeConsume, display.currentPageIndex());
    takeSuccessfulOperation(display, result);

    if (page < 7) {
      TEST_ASSERT_TRUE(display.nextPage());
      TEST_ASSERT_EQUAL_UINT8(page + 1u, display.currentPageIndex());
    } else {
      TEST_ASSERT_FALSE(display.nextPage());
    }
  }

  TEST_ASSERT_EQUAL_UINT32(1024u,
      countDataPayloadBytes(bus, 0x00, false));
  TEST_ASSERT_TRUE(display.startWake(operationOptions(10)).ok());
  pollOperationUntilTerminal(display, bus, 1, 128);
  takeSuccessfulOperation(display, result);
}

void test_resync_deadline_during_flush_and_display_on_guard_has_no_late_i2c() {
  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.flushTimeoutMs = 0;
    TEST_ASSERT_TRUE(display.attach(cfg).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = 200;
    TEST_ASSERT_TRUE(display.startResync(options).ok());
    for (uint32_t now = 100; now < 119; ++now) {
      TEST_ASSERT_TRUE(display.pollOperation(now, 1, 128).inProgress());
    }
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationPhase::SEND_DATA),
        static_cast<uint8_t>(display.getOperationProgress().phase));
    const uint32_t beforeDeadline = bus.writeCalls;
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::Err::TIMEOUT),
        static_cast<uint8_t>(display.pollOperation(200, 1, 128).code));
    TEST_ASSERT_EQUAL_UINT32(beforeDeadline, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT32(1, result.requestId);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::TIMED_OUT),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::PARTIAL),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_TRUE(display.isDirty());
    assertControlStateDirty(display, SSD1315::Err::TIMEOUT);
  }

  {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.displayOnDelayMs = 10;
    cfg.flushTimeoutMs = 0;
    TEST_ASSERT_TRUE(display.attach(cfg).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = 200;
    TEST_ASSERT_TRUE(display.startResync(options).ok());
    while (display.getOperationProgress().phase !=
           SSD1315::OperationPhase::DISPLAY_ON_DELAY) {
      TEST_ASSERT_TRUE(display.pollOperation(100, 1, 128).inProgress());
    }
    const uint32_t afterDisplayOn = bus.writeCalls;
    TEST_ASSERT_TRUE(display.pollOperation(200, 0, 128).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(211, 0, 128).ok());
    TEST_ASSERT_EQUAL_UINT32(afterDisplayOn, bus.writeCalls);
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::OperationState::SUCCEEDED),
                            static_cast<uint8_t>(result.state));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::EffectState::CONFIRMED),
                            static_cast<uint8_t>(result.effect));
    TEST_ASSERT_FALSE(display.isDirty());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(SSD1315::PanelPowerState::ON),
                            static_cast<uint8_t>(result.power));
    TEST_ASSERT_FALSE(display.controlStateDirty());
    SSD1315::SettingsSnapshot settings;
    TEST_ASSERT_TRUE(display.getSettings(settings).ok());
    TEST_ASSERT_TRUE(settings.gddramSynchronized);
  }
}

void test_begin_does_not_probe_and_end_is_zero_i2c() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
  TEST_ASSERT_TRUE(bus.transactionCount > 0);
  TEST_ASSERT_TRUE(transactionHasCommand(bus.transactions[0],
                                         SSD1315::cmd::DISPLAY_OFF));
  TEST_ASSERT_EQUAL_UINT32(0, countCommand(bus, SSD1315::cmd::NOP));
  const uint32_t beforeEnd = bus.writeCalls;
  display.end();
  TEST_ASSERT_EQUAL_UINT32(beforeEnd, bus.writeCalls);
  TEST_ASSERT_FALSE(display.isAttached());
}

void test_flip_change_is_rejected_through_final_page_window() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.firstPage().ok());
  for (uint8_t page = 0; page < 8; ++page) {
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t successBefore = display.totalSuccess();
    TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.setFlipX(true).code);
    TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(successBefore, display.totalSuccess());
    TEST_ASSERT_FALSE(display.getSettings().flipX);
    display.setPixel(page, page * 8, true);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(page + 2)).ok());
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);

    // Even the last transferred window still belongs to this iteration.
    const uint32_t afterFlush = bus.writeCalls;
    TEST_ASSERT_EQUAL(SSD1315::Err::BUSY, display.setFlipX(true).code);
    TEST_ASSERT_EQUAL_UINT32(afterFlush, bus.writeCalls);
    TEST_ASSERT_TRUE(display.setFlipX(false).ok());
    TEST_ASSERT_FALSE(display.isDirty());
    TEST_ASSERT_EQUAL(page < 7, display.nextPage());
  }
  TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
  TEST_ASSERT_TRUE(display.setFlipX(true).ok());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                    display.startWake(operationOptions(20)).code);
  renderCompletePageFrame(display, bus, 30);
  TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
}

void test_flip_rewrite_retry_after_cooperative_failure_cancel_and_deadline() {
  // Every interruption occurs after page 0 has completed and been made clean.
  for (uint8_t interruption = 0; interruption < 4; ++interruption) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.flushTimeoutMs = 0;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setFlipX(true).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = interruption == 3;
    options.deadlineMs = bus.nowMs + 100;
    TEST_ASSERT_TRUE(display.startFlush(options).ok());
    for (uint8_t poll = 0; poll < 4; ++poll) {
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs++, 1, 128).inProgress());
    }
    TEST_ASSERT_EQUAL_HEX8(0xFE, display.getSettings().dirtyPages);
    const uint32_t writesBefore = bus.writeCalls;
    const uint32_t failuresBefore = display.totalFailures();
    if (interruption < 2) {
      bus.failWriteRemaining = 1;
      bus.failResult = interruption == 0
          ? SSD1315::TransportResult::NackAddress(-42)
          : SSD1315::TransportResult::Timeout(-43);
      TEST_ASSERT_FALSE(display.pollOperation(bus.nowMs, 1, 128).ok());
      TEST_ASSERT_EQUAL_UINT32(writesBefore + 1, bus.writeCalls);
    } else if (interruption == 2) {
      TEST_ASSERT_TRUE(display.cancelOperation().ok());
      TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    } else {
      TEST_ASSERT_EQUAL(SSD1315::Err::TIMEOUT,
          display.pollOperation(options.deadlineMs, 1, 128).code);
      TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    }
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL(interruption == 2 ? SSD1315::OperationState::CANCELLED :
        interruption == 3 ? SSD1315::OperationState::TIMED_OUT :
                            SSD1315::OperationState::FAILED, result.state);
    TEST_ASSERT_EQUAL(interruption == 1 ? SSD1315::EffectState::INDETERMINATE :
                                         SSD1315::EffectState::PARTIAL, result.effect);
    TEST_ASSERT_EQUAL_UINT32(failuresBefore + (interruption == 2 ? 0 : 1),
                             display.totalFailures());
    TEST_ASSERT_EQUAL_HEX8(0xFF, display.getSettings().dirtyPages);
    TEST_ASSERT_FALSE(display.controlStateDirty());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL(SSD1315::Err::RESULT_NOT_AVAILABLE,
                      display.takeOperationResult(result).code);

    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
    TEST_ASSERT_EQUAL_UINT32(1024, countDataPayloadBytes(bus, 0, false));
    TEST_ASSERT_EQUAL_UINT8(0, bus.transactions[1].data[2]);
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
  }
}

void test_flip_rewrite_retry_after_legacy_transport_and_wait_timeouts() {
  for (uint8_t interruption = 0; interruption < 3; ++interruption) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.clearOnBegin = false;
    cfg.flushTimeoutMs = interruption == 1 ? 5 : 0;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    TEST_ASSERT_TRUE(display.setFlipX(true).ok());
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    for (uint8_t poll = 0; poll < 4; ++poll) display.tick(bus.nowMs);
    TEST_ASSERT_EQUAL_HEX8(0xFE, display.getSettings().dirtyPages);
    const uint32_t failuresBefore = display.totalFailures();
    if (interruption == 0) {
      bus.failWriteRemaining = 1;
      TEST_ASSERT_EQUAL(SSD1315::Err::I2C_NACK_ADDR,
                        display.pollFlush(bus.nowMs, 1, 128).code);
    } else if (interruption == 1) {
      TEST_ASSERT_EQUAL(SSD1315::Err::TIMEOUT,
                        display.pollFlush(bus.nowMs + 5, 1, 128).code);
    } else {
      TEST_ASSERT_EQUAL(SSD1315::Err::TIMEOUT,
                        display.waitFlush(bus.nowMs - 1, 1).code);
    }
    TEST_ASSERT_FALSE(display.isFlushing());
    TEST_ASSERT_EQUAL_HEX8(0xFF, display.getSettings().dirtyPages);
    TEST_ASSERT_EQUAL_UINT32(failuresBefore + 1, display.totalFailures());
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    drainFlush(display, bus);
    TEST_ASSERT_EQUAL_UINT32(1024, countDataPayloadBytes(bus, 0, false));
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    TEST_ASSERT_EQUAL_UINT32(failuresBefore + 1, display.totalFailures());
  }
}

void test_flip_full_rewrite_mutations_need_only_the_retained_dirty_retry() {
  for (uint8_t beforeMutation : {3u, 4u}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(makeConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.setSleep(true).ok());
    TEST_ASSERT_TRUE(display.setFlipX(true).ok());
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(1)).ok());
    for (uint8_t poll = 0; poll < beforeMutation; ++poll) {
      TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs++, 1, 128).inProgress());
    }
    // Change an already transmitted byte, either during or after its page.
    display.setPixel(0, 0, true);
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(1024, result.bytesCompleted);
    TEST_ASSERT_TRUE(display.isDirty());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                      display.startWake(operationOptions(2)).code);
    bus.clearTransactions();
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(beforeMutation == 3 ? 128 : 1, result.bytesCompleted);
    TEST_ASSERT_EQUAL_HEX8(0x01, bus.transactions[2].data[1]);
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(3)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
  }
}

void test_invalidate_cancels_every_legacy_flush_phase_without_health_failure() {
  for (uint8_t polls = 0; polls <= 4; ++polls) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.flushTimeoutMs = 0;
    TEST_ASSERT_TRUE(display.begin(cfg).ok());
    display.fill();
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    for (uint8_t poll = 0; poll < polls; ++poll) display.tick(bus.nowMs);
    const SSD1315::SettingsSnapshot before = display.getSettings();
    const uint32_t writesBefore = bus.writeCalls;
    display.invalidatePanelState();
    TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    TEST_ASSERT_FALSE(display.isFlushing());
    TEST_ASSERT_EQUAL(SSD1315::FlushPhase::ERROR, display.getFlushStatus().phase);
    TEST_ASSERT_EQUAL(SSD1315::Err::CANCELLED, display.lastError().code);
    TEST_ASSERT_EQUAL_HEX8(before.dirtyPages, display.getSettings().dirtyPages);
    TEST_ASSERT_EQUAL_HEX8(0xFF, display.getBuffer()[0]);
    TEST_ASSERT_EQUAL(SSD1315::Err::CANCELLED,
                      display.pollFlush(bus.nowMs, 1, 128).code);
    display.invalidatePanelState();
    for (uint8_t poll = 0; poll < 20; ++poll) display.tick(bus.nowMs += 1000);
    TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    TEST_ASSERT_EQUAL_UINT32(before.totalSuccess, display.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(before.totalFailures, display.totalFailures());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_TRUE(display.recover().ok());
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
  }
}

void test_page_invalidation_ends_iteration_and_accounts_terminal_window_once() {
  // Current window: idle, active, completed, or failed before invalidation.
  for (uint8_t phase = 0; phase < 4; ++phase) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = 1;
    cfg.flushTimeoutMs = 0;
    attachAndInitialize(display, bus, cfg);
    TEST_ASSERT_TRUE(display.firstPage().ok());
    for (uint8_t page = 0; page < 4; ++page) {
      TEST_ASSERT_TRUE(display.nextPage());
      drainFlush(display, bus);
      TEST_ASSERT_TRUE(display.nextPage());
    }
    TEST_ASSERT_EQUAL_UINT8(4, display.currentPageIndex());
    display.setPixel(4, 32, true);
    if (phase != 0) TEST_ASSERT_TRUE(display.nextPage());
    if (phase == 1) display.tick(bus.nowMs);
    if (phase == 2) drainFlush(display, bus);
    if (phase == 3) {
      bus.failWriteRemaining = 1;
      display.tick(bus.nowMs);
    }
    const SSD1315::SettingsSnapshot before = display.getSettings();
    const uint32_t writesBefore = bus.writeCalls;
    display.invalidatePanelState();
    TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
    TEST_ASSERT_FALSE(display.isFlushing());
    TEST_ASSERT_FALSE(display.isPageIterating());
    TEST_ASSERT_FALSE(display.nextPage());
    TEST_ASSERT_EQUAL_UINT8(4, display.currentPageIndex());
    TEST_ASSERT_EQUAL_HEX8(0x01, display.getBuffer()[4]);
    TEST_ASSERT_EQUAL_HEX8(before.dirtyPages, display.getSettings().dirtyPages);
    TEST_ASSERT_EQUAL_UINT32(before.totalSuccess + (phase == 2 ? 1 : 0),
                             display.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(before.totalFailures + (phase == 3 ? 1 : 0),
                             display.totalFailures());
    const uint32_t successAfter = display.totalSuccess();
    const uint32_t failuresAfter = display.totalFailures();
    display.tick(bus.nowMs);
    display.invalidatePanelState();
    TEST_ASSERT_EQUAL_UINT32(successAfter, display.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(failuresAfter, display.totalFailures());

    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(20)).ok());
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    // Explicitly settle any retained window; it cannot certify the old prefix.
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(21)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_FALSE(display.nextPage());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                      display.startWake(operationOptions(22)).code);
    renderCompletePageFrame(display, bus, 30);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
  }
}

void test_discarded_page_dirty_state_cannot_certify_a_partial_frame() {
  for (bool checked : {false, true}) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = 1;
    attachAndInitialize(display, bus, cfg);
    TEST_ASSERT_TRUE(display.firstPage().ok());
    if (checked) TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
    else display.clearDirty();
    TEST_ASSERT_FALSE(display.isPageIterating());
    display.setPixel(0, 0, true);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL_UINT32(1, result.bytesCompleted);
    TEST_ASSERT_FALSE(display.nextPage());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                      display.startWake(operationOptions(3)).code);
    renderCompletePageFrame(display, bus, 10);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(20)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
  }
}

void test_initialization_and_scroll_cannot_reuse_a_page_iteration_prefix() {
  FakeBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config cfg = makeConfig(bus);
  cfg.pageBufferPages = 1;
  attachAndInitialize(display, bus, cfg);
  TEST_ASSERT_TRUE(display.firstPage().ok());
  TEST_ASSERT_TRUE(display.nextPage());
  drainFlush(display, bus);
  TEST_ASSERT_TRUE(display.nextPage());
  const uint32_t writesBeforeScroll = bus.writeCalls;
  TEST_ASSERT_EQUAL(SSD1315::Err::BUSY,
      display.startHorizontalScroll(false, 0, 7).code);
  TEST_ASSERT_EQUAL(SSD1315::Err::BUSY,
      display.startVerticalScrollOperation(operationOptions(2), false, 0, 7,
                                          SSD1315::ScrollSpeed::FRAMES_5, 1).code);
  TEST_ASSERT_EQUAL_UINT32(writesBeforeScroll, bus.writeCalls);
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(2)).ok());
  pollOperationUntilTerminal(display, bus);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_FALSE(display.isPageIterating());
  TEST_ASSERT_FALSE(display.nextPage());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  renderCompletePageFrame(display, bus, 10);

  TEST_ASSERT_TRUE(display.startHorizontalScroll(false, 0, 7).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  TEST_ASSERT_FALSE(display.isPageIterating());
  TEST_ASSERT_FALSE(display.nextPage());
  TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
  renderCompletePageFrame(display, bus, 30);
  TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
  pollOperationUntilTerminal(display, bus);
  takeSuccessfulOperation(display, result);
}

void test_page_initialize_attempts_end_iteration_and_preserve_prior_outcome() {
  // Success; first/later NACK; cancellation before/after I2C; deadline before/after I2C.
  for (uint8_t scenario = 0; scenario < 7; ++scenario) {
    for (bool cooperative : {false, true}) {
      FakeBus bus;
      SSD1315::SSD1315 display;
      SSD1315::Config cfg = makeConfig(bus);
      cfg.pageBufferPages = 1;
      attachAndInitialize(display, bus, cfg);
      renderPageFrameAwaitingFinalAdvance(display, bus, cooperative);
      const uint32_t successBefore = display.totalSuccess();
      const uint32_t failureBefore = display.totalFailures();
      const uint32_t writesBefore = bus.writeCalls;
      SSD1315::OperationOptions options = operationOptions(20);
      options.useDeadline = scenario >= 5;
      options.deadlineMs = bus.nowMs + 10;
      TEST_ASSERT_TRUE(display.startInitialize(options).ok());
      TEST_ASSERT_EQUAL_UINT32(writesBefore, bus.writeCalls);
      TEST_ASSERT_EQUAL_UINT32(successBefore + (cooperative ? 0 : 1),
                               display.totalSuccess());
      if (scenario == 2 || scenario == 4 || scenario == 6) {
        TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 128).inProgress());
        TEST_ASSERT_FALSE(display.isPageIterating());
      }
      if (scenario == 1 || scenario == 2) {
        bus.failWriteRemaining = 1;
        TEST_ASSERT_EQUAL(SSD1315::Err::I2C_NACK_ADDR,
                          display.pollOperation(bus.nowMs, 1, 128).code);
      } else if (scenario == 3 || scenario == 4) {
        TEST_ASSERT_TRUE(display.cancelOperation().ok());
      } else if (scenario >= 5) {
        TEST_ASSERT_EQUAL(SSD1315::Err::TIMEOUT,
                          display.pollOperation(options.deadlineMs, 1, 128).code);
      } else {
        pollOperationUntilTerminal(display, bus);
      }
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      TEST_ASSERT_EQUAL_UINT32(20, result.requestId);
      TEST_ASSERT_EQUAL(SSD1315::OperationKind::INITIALIZE, result.kind);
      const bool untouched = scenario == 3 || scenario == 5;
      TEST_ASSERT_EQUAL_UINT32(untouched ? 0 : scenario == 0 ? 17 : scenario == 2 ? 2 : 1,
                               result.transactionCount);
      const uint32_t expectedSuccess = successBefore + (cooperative ? 0 : 1) +
                                       (scenario == 0 ? 1 : 0);
      const uint32_t expectedFailure = failureBefore +
                                       (scenario == 1 || scenario == 2 || scenario == 6 ? 1 : 0);
      TEST_ASSERT_EQUAL_UINT32(expectedSuccess, display.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(expectedFailure, display.totalFailures());
      TEST_ASSERT_EQUAL(SSD1315::Err::RESULT_NOT_AVAILABLE,
                        display.takeOperationResult(result).code);
      TEST_ASSERT_EQUAL(untouched, display.isPageIterating());
      TEST_ASSERT_FALSE(display.nextPage());
      TEST_ASSERT_EQUAL(untouched, display.getSettings().gddramSynchronized);
      // Advancing/consuming the old window cannot double-count its result.
      display.tick(bus.nowMs);
      TEST_ASSERT_EQUAL_UINT32(expectedSuccess, display.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(expectedFailure, display.totalFailures());
      if (!untouched) {
        TEST_ASSERT_TRUE(display.startInitialize(operationOptions(21)).ok());
        pollOperationUntilTerminal(display, bus);
        takeSuccessfulOperation(display, result);
        TEST_ASSERT_EQUAL(SSD1315::Err::STATE_ERROR,
                          display.startWake(operationOptions(22)).code);
        renderCompletePageFrame(display, bus, 30);
      }
      TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
      pollOperationUntilTerminal(display, bus);
      takeSuccessfulOperation(display, result);
    }
  }
}

void test_raw_command_outcomes_cannot_recertify_a_prior_page_iteration() {
  const SSD1315::TransportResult outcomes[] = {
      SSD1315::TransportResult::Ok(), SSD1315::TransportResult::NackAddress(1),
      SSD1315::TransportResult::NackData(2), SSD1315::TransportResult::Timeout(3),
      SSD1315::TransportResult::BusError(4)};
  for (uint8_t scenario = 0; scenario < 5; ++scenario) {
    for (bool cooperative : {false, true}) {
      FakeBus bus;
      SSD1315::SSD1315 display;
      SSD1315::Config cfg = makeConfig(bus);
      cfg.pageBufferPages = 1;
      attachAndInitialize(display, bus, cfg);
      renderPageFrameAwaitingFinalAdvance(display, bus, cooperative);
      const uint32_t successBefore = display.totalSuccess();
      const uint32_t failureBefore = display.totalFailures();
      const uint32_t writesBefore = bus.writeCalls;
      bus.failResult = outcomes[scenario];
      bus.failWriteRemaining = 1;
      const SSD1315::Status st = display.sendCommand(SSD1315::cmd::SEG_REMAP_ON);
      TEST_ASSERT_EQUAL(scenario == 0, st.ok());
      TEST_ASSERT_EQUAL_UINT32(writesBefore + 1, bus.writeCalls);
      TEST_ASSERT_EQUAL_UINT32(successBefore + (cooperative ? 0 : 1) +
                               (scenario == 0 ? 1 : 0), display.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(failureBefore + (scenario == 0 ? 0 : 1),
                               display.totalFailures());
      TEST_ASSERT_EQUAL_UINT8(scenario == 0 ? 0 : 1, display.consecutiveFailures());
      TEST_ASSERT_EQUAL(scenario == 1, display.isPageIterating());
      TEST_ASSERT_FALSE(display.nextPage());
      TEST_ASSERT_EQUAL(scenario == 1, display.getSettings().gddramSynchronized);
      display.tick(bus.nowMs);
      TEST_ASSERT_EQUAL_UINT8(scenario == 0 ? 0 : 1, display.consecutiveFailures());
      SSD1315::OperationResult result;
      if (scenario != 1) {
        TEST_ASSERT_TRUE(display.controlStateDirty());
        TEST_ASSERT_TRUE(display.startInitialize(operationOptions(20)).ok());
        pollOperationUntilTerminal(display, bus);
        takeSuccessfulOperation(display, result);
        TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
        renderCompletePageFrame(display, bus, 30);
      }
      TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
      pollOperationUntilTerminal(display, bus);
      takeSuccessfulOperation(display, result);
    }
  }
}

void test_prior_page_outcome_is_preserved_across_dirty_discard_and_operations() {
  // Force/checked discard and cooperative sleep/flush all change ownership.
  for (uint8_t scenario = 0; scenario < 4; ++scenario) {
    FakeBus bus;
    SSD1315::SSD1315 display;
    SSD1315::Config cfg = makeConfig(bus);
    cfg.pageBufferPages = 1;
    attachAndInitialize(display, bus, cfg);
    renderPageFrameAwaitingFinalAdvance(display, bus, false);
    const uint32_t successBefore = display.totalSuccess();
    const uint32_t failureBefore = display.totalFailures();
    display.setPixel(40, display.pageBufferYOffset(), true);
    if (scenario == 0) display.clearDirty();
    if (scenario == 1) TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
    if (scenario == 2) TEST_ASSERT_TRUE(display.startSleep(operationOptions(20)).ok());
    if (scenario == 3) TEST_ASSERT_TRUE(display.startFlush(operationOptions(20)).ok());
    TEST_ASSERT_EQUAL_UINT32(successBefore + 1, display.totalSuccess());
    bus.failWriteRemaining = 1;
    if (scenario < 2) {
      TEST_ASSERT_FALSE(display.isPageIterating());
      TEST_ASSERT_EQUAL(SSD1315::Err::I2C_NACK_ADDR, display.setContrast(55).code);
    } else {
      TEST_ASSERT_EQUAL(SSD1315::Err::I2C_NACK_ADDR,
                        display.pollOperation(bus.nowMs, 1, 128).code);
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      TEST_ASSERT_EQUAL(SSD1315::Err::I2C_NACK_ADDR, result.status.code);
    }
    (void)display.nextPage();
    display.tick(bus.nowMs);
    TEST_ASSERT_EQUAL_UINT32(successBefore + 1, display.totalSuccess());
    TEST_ASSERT_EQUAL_UINT32(failureBefore + 1, display.totalFailures());
    TEST_ASSERT_EQUAL_UINT8(1, display.consecutiveFailures());
    TEST_ASSERT_FALSE(display.getSettings().gddramSynchronized);
    // The next successful initialization still restores control state and
    // permits an explicit complete rewrite, including a retained failed page.
    TEST_ASSERT_TRUE(display.startInitialize(operationOptions(21)).ok());
    pollOperationUntilTerminal(display, bus);
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_TRUE(display.startFlush(operationOptions(22)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
    renderCompletePageFrame(display, bus, 30);
    TEST_ASSERT_TRUE(display.startWake(operationOptions(40)).ok());
    pollOperationUntilTerminal(display, bus);
    takeSuccessfulOperation(display, result);
  }
}

void test_version_header_uses_canonical_namespace() {
  std::string header;
  TEST_ASSERT_TRUE(loadTextFile("include/ssd1315/Version.h", header));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "namespace SSD1315 {"));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "namespace ssd1315 = SSD1315;"));
  TEST_ASSERT_NULL(strstr(header.c_str(), "namespace ssd1315 {"));
  TEST_ASSERT_NULL(strstr(header.c_str(), "#ifndef SSD1315_VERSION_STRING"));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "#undef SSD1315_VERSION_STRING"));
  TEST_ASSERT_NOT_NULL(strstr(header.c_str(), "#undef SSD1315_VERSION_FULL"));
}

int main(int, char**) {
  UNITY_BEGIN();
  runPanelTests();
  RUN_TEST(test_status_ok);
  RUN_TEST(test_status_helpers);
  RUN_TEST(test_config_defaults);
  RUN_TEST(test_panel_profiles_apply_module_specific_defaults);
  RUN_TEST(test_canonical_api_symbols_exist);
  RUN_TEST(test_begin_requires_i2c_write_callback);
  RUN_TEST(test_begin_rejects_invalid_config_enums);
  RUN_TEST(test_begin_rejects_datasheet_invalid_multiplex_height);
  RUN_TEST(test_begin_rejects_non_ssd1315_i2c_address_and_contrast_zero);
  RUN_TEST(test_begin_accepts_charge_pump_disabled_reset_value);
  RUN_TEST(test_begin_uses_ssd1315_golden_init_sequence);
  RUN_TEST(test_wisevision_panel_profiles_drive_expected_init_values);
  RUN_TEST(test_clear_on_begin_can_skip_blocking_gddram_clear);
  RUN_TEST(test_legacy_flush_progresses_while_initialized_panel_is_off);
  RUN_TEST(test_failed_begin_during_clear_never_sends_display_on);
  RUN_TEST(test_raw_commands_require_begin);
  RUN_TEST(test_invalid_begin_after_success_preserves_binding_without_i2c);
  RUN_TEST(test_runtime_i2c_after_begin_updates_health);
  RUN_TEST(test_get_settings_snapshot);
  RUN_TEST(test_external_buffer_begin_uses_caller_storage_without_ownership);
  RUN_TEST(test_external_buffer_rejects_undersized_storage_before_i2c);
  RUN_TEST(test_external_buffer_size_contract_uses_page_buffer_pages);
  RUN_TEST(test_command_list_parameter_error_does_not_touch_bus_or_health);
  RUN_TEST(test_command_list_length_is_bounded_without_i2c_on_overflow);
  RUN_TEST(test_probe_requires_attached_transport_and_does_not_touch_stale_transport);
  RUN_TEST(test_probe_failure_does_not_update_health);
  RUN_TEST(test_probe_timeout_preserves_transport_error);
  RUN_TEST(test_probe_sends_ack_only_nop_transaction);
  RUN_TEST(test_probe_preserves_non_address_transport_errors);
  RUN_TEST(test_page_buffer_tick_preserves_done_for_next_page);
  RUN_TEST(test_page_buffer_tick_preserves_error_for_next_page_retry);
  RUN_TEST(test_wait_flush_leaves_successful_page_result_for_next_page);
  RUN_TEST(test_wait_flush_returns_immediately_for_unadvanceable_panel_state);
  RUN_TEST(test_page_buffer_clear_affects_current_window_only);
  RUN_TEST(test_page_buffer_fill_affects_current_window_only);
  RUN_TEST(test_page_buffer_full_iteration_clear_flushes_all_pages);
  RUN_TEST(test_page_buffer_full_iteration_fill_flushes_all_pages);
  RUN_TEST(test_page_buffer_primitives_match_full_buffer_for_every_window);
  RUN_TEST(test_page_buffer_docs_contract_is_not_contradicted_by_api_comments);
  RUN_TEST(test_invalid_scroll_and_fade_params_do_not_send_i2c);
  RUN_TEST(test_display_control_commands_send_expected_bytes);
  RUN_TEST(test_sleep_display_off_does_not_disable_charge_pump);
  RUN_TEST(test_clear_after_display_off_on_flushes_zero_bytes);
  RUN_TEST(test_sleep_or_display_off_failure_sets_control_dirty);
  RUN_TEST(test_recover_then_clear_resyncs_control_and_gddram_state);
  RUN_TEST(test_display_control_failures_mark_dirty_and_recover_clears);
  RUN_TEST(test_flush_status_error_is_independent_from_direct_command_error);
  RUN_TEST(test_start_line_covers_shown_ram_rows_or_rejects_before_rebinding);
  RUN_TEST(test_scroll_area_uses_the_activated_vertical_offset);
  RUN_TEST(test_scroll_commands_send_expected_byte_sequences);
  RUN_TEST(test_scroll_replacement_rewrites_frame_before_setup_in_both_directions);
  RUN_TEST(test_scroll_replacement_fault_at_every_transfer_preserves_progress_and_retry);
  RUN_TEST(test_scroll_stop_and_initialize_faults_preserve_only_known_ram_state);
  RUN_TEST(test_scroll_rewrite_flush_timeout_deadline_and_cancel);
  RUN_TEST(test_scroll_rewrite_requires_coverage_but_allows_new_drawing);
  RUN_TEST(test_scroll_restart_after_stop_or_initialize_requires_one_full_rewrite);
  RUN_TEST(test_vertical_activation_fault_guards_area_only_if_scroll_may_be_running);
  RUN_TEST(test_vertical_activation_fault_rewrite_after_initialize_only);
  RUN_TEST(test_scroll_rewrite_survives_begin_and_detach_until_frame_coverage);
  RUN_TEST(test_page_scroll_replacement_requires_stop_and_every_window);
  RUN_TEST(test_scroll_replacement_rejects_starting_and_preserves_sleep);
  RUN_TEST(test_selftest_waits_for_wake_guard_before_scroll_restart);
  RUN_TEST(test_vertical_scroll_offset_valid_for_default_area);
  RUN_TEST(test_vertical_scroll_offset_rejected_for_small_scroll_area);
  RUN_TEST(test_vertical_scroll_invalid_params_preserve_existing_scroll_state);
  RUN_TEST(test_set_vertical_scroll_area_validation);
  RUN_TEST(test_non_128_width_scroll_rejected_and_flush_uses_configured_width);
  RUN_TEST(test_scroll_failures_mark_control_state_dirty);
  RUN_TEST(test_scroll_active_blocks_flush_until_stopped_and_marks_dirty);
  RUN_TEST(test_scroll_deactivation_invalidates_baseline_and_awake_reassertion_succeeds);
  RUN_TEST(test_control_state_dirty_after_scroll_mid_sequence_failure_and_recover_clears);
  RUN_TEST(test_control_state_dirty_survives_invalid_begin_until_successful_resync);
  RUN_TEST(test_default_recover_clears_gddram_before_display_on);
  RUN_TEST(test_end_is_idempotent_and_clears_transient_state);
  RUN_TEST(test_zoom_enable_requires_alternative_com_pins_without_i2c);
  RUN_TEST(test_wait_flush_without_clock_hook_uses_caller_time);
  RUN_TEST(test_wait_flush_honors_zero_start_without_late_i2c);
  RUN_TEST(test_wait_flush_clips_transport_timeout_to_remaining_wait_budget);
  RUN_TEST(test_wait_flush_timeout_preserves_page_iteration_error_ownership);
  RUN_TEST(test_flush_error_preserves_dirty_flags_and_updates_health_once);
  RUN_TEST(test_clear_dirty_if_idle_preserves_active_and_failed_retry_state);
  RUN_TEST(test_discarded_flush_does_not_protect_fresh_edits);
  RUN_TEST(test_discard_during_flush_does_not_protect_fresh_edits);
  RUN_TEST(test_cancelled_flush_protects_only_retained_data);
  RUN_TEST(test_flush_retry_replays_failed_dirty_byte);
  RUN_TEST(test_flush_error_reaches_offline_immediately_when_threshold_is_one);
  RUN_TEST(test_clear_after_fill_flush_sends_zero_payload);
  RUN_TEST(test_active_flush_mutation_keeps_dirty_and_retry_sends_current_framebuffer);
  RUN_TEST(test_failed_partial_flush_retry_uses_current_framebuffer);
  RUN_TEST(test_full_frame_flush_transaction_count_and_chunking);
  RUN_TEST(test_poll_flush_address_window_uses_one_instruction_per_poll);
  RUN_TEST(test_poll_flush_byte_budget_limits_data_with_instruction_headroom);
  RUN_TEST(test_poll_flush_instruction_budget_limits_data_transactions);
  RUN_TEST(test_poll_flush_zero_instruction_queries_do_not_touch_i2c_or_advance);
  RUN_TEST(test_flush_progress_resets_column_when_advancing_dirty_pages);
  RUN_TEST(test_poll_flush_budget_stress_matrix_preserves_dirty_and_completes);
  RUN_TEST(test_poll_flush_page_address_failure_preserves_dirty_and_retries);
  RUN_TEST(test_checked_draw_bitmap_exact_size_draws_and_marks_dirty);
  RUN_TEST(test_checked_draw_bitmap_rejects_undersized_source_without_dirty);
  RUN_TEST(test_checked_draw_bitmap_clipped_offscreen_reads_validated_bounds_only);
  RUN_TEST(test_draw_line_clipping_rounds_half_away_from_zero);
  RUN_TEST(test_draw_line_corner_clipping_uses_original_line);
  RUN_TEST(test_draw_char_extreme_coordinates_do_not_narrow_onto_panel);
  RUN_TEST(test_circle_radius_five_octant_and_clipped_intersections);
  RUN_TEST(test_circle_outline_distance_and_filled_border);
  RUN_TEST(test_fill_circle_draws_small_radii_symmetrically);
  RUN_TEST(test_fill_circle_erases_small_radii_symmetrically);
  RUN_TEST(test_fill_circle_is_symmetric_in_first_page_window);
  RUN_TEST(test_fill_circle_clips_to_one_visible_left_pixel);
  RUN_TEST(test_fill_circle_zero_and_negative_radius);
  RUN_TEST(test_extreme_circle_coordinates_do_not_wrap_into_panel);
  RUN_TEST(test_clipped_rectangle_and_carriage_return_width_match_contracts);
  RUN_TEST(test_out_of_bounds_draws_preserve_external_buffer_guards);
  RUN_TEST(test_hostile_drawing_and_flush_rect_stress_preserves_external_buffer_guards);
  RUN_TEST(test_long_text_does_not_wrap_back_into_visible_buffer);
  RUN_TEST(test_display_on_delay_zero_is_immediate);
  RUN_TEST(test_v4_types_are_fixed_trivial_and_noexcept);
  RUN_TEST(test_attach_is_zero_i2c_atomic_and_retains_binding_after_init_failure);
  RUN_TEST(test_attach_rejects_invalid_write_capacities_before_i2c);
  RUN_TEST(test_small_write_capacity_rejects_unsplittable_commands_before_i2c);
  RUN_TEST(test_initialize_and_resync_faults_cover_each_physical_stage);
  RUN_TEST(test_shutdown_and_scroll_faults_cover_each_operation_phase);
  RUN_TEST(test_cooperative_scroll_cancellation_covers_each_boundary);
  RUN_TEST(test_all_cooperative_operations_respect_one_transaction_and_byte_budget);
  RUN_TEST(test_resync_with_129_byte_capacity_sends_eight_full_chunks_before_display_on);
  RUN_TEST(test_ambiguous_flush_timeout_retains_dirty_and_retry_readdresses);
  RUN_TEST(test_cancellation_is_zero_i2c_during_init_and_each_flush_phase);
  RUN_TEST(test_deadlines_are_exact_and_wrap_safe_without_late_i2c);
  RUN_TEST(test_request_ids_are_busy_until_result_is_consumed_and_take_is_once);
  RUN_TEST(test_raw_success_invalidates_control_and_resync_restores_flush_admission);
  RUN_TEST(test_raw_failure_certainty_and_direct_wake_control_gate);
  RUN_TEST(test_invalidate_panel_state_cancels_active_operation_without_i2c);
  RUN_TEST(test_direct_wake_invalidation_cancels_legacy_delay);
  RUN_TEST(test_draw_text_n_and_touch_are_fixed_length_memory_only_and_never_wake);
  RUN_TEST(test_detach_and_destructor_cancel_local_state_with_zero_i2c);
  RUN_TEST(test_repeated_initialize_shutdown_and_rebind_are_explicit);
  RUN_TEST(test_offline_health_is_diagnostic_and_resync_still_attempts_i2c);
  RUN_TEST(test_owner_safe_power_admission_and_wake_cancellation_dirty_state);
  RUN_TEST(test_page_buffer_attach_is_safe_and_owner_flushes_while_off_before_wake);
  RUN_TEST(test_deadline_clips_each_transport_attempt_timeout_including_wrap);
  RUN_TEST(test_cooperative_wake_delay_is_zero_i2c_and_wrap_safe);
  RUN_TEST(test_cooperative_display_on_guard_starts_after_transport_callback);
  RUN_TEST(test_invalid_poll_budget_does_not_advance_legacy_power_guard);
  RUN_TEST(test_invalid_poll_flush_budget_does_not_advance_legacy_power_guard);
  RUN_TEST(test_resync_init_failure_preserves_prior_completed_flush_status);
  RUN_TEST(test_resync_display_on_failure_preserves_completed_flush_status);
  RUN_TEST(test_active_or_unconsumed_operation_blocks_direct_i2c_and_legacy_flush_paths);
  RUN_TEST(test_rebind_preserves_active_and_terminal_operation_provenance);
  RUN_TEST(test_no_i2c_terminal_outcomes_do_not_change_transport_health);
  RUN_TEST(test_cooperative_operations_publish_health_once_at_terminal_result);
  RUN_TEST(test_cooperative_poll_boundaries_and_zero_i2c_delay_completion);
  RUN_TEST(test_shutdown_wake_and_vertical_scroll_terminal_boundaries);
  RUN_TEST(test_pure_flush_cancellation_preserves_retry_and_first_page_is_busy);
  RUN_TEST(test_invalid_config_matrix_and_vertical_start_line_are_atomic);
  RUN_TEST(test_raw_overloads_tick_policy_helpers_and_minimum_capacity);
  RUN_TEST(test_blocking_progress_is_not_a_stalled_clock);
  RUN_TEST(test_blocking_clock_stall_marks_command_state_uncertain);
  RUN_TEST(test_wake_requires_complete_gddram_baseline_not_only_clean_dirty_bits);
  RUN_TEST(test_display_on_rechecks_gddram_after_admission_and_resync_flush);
  RUN_TEST(test_empty_flushes_preserve_completed_page_windows);
  RUN_TEST(test_empty_flushes_consume_done_outside_iteration);
  RUN_TEST(test_flush_after_window_mutation_is_not_empty);
  RUN_TEST(test_page_iteration_retries_mutation_before_advancing_window);
  RUN_TEST(test_partial_page_render_flushes_full_windows_before_wake);
  RUN_TEST(test_resync_deadline_during_flush_and_display_on_guard_has_no_late_i2c);
  RUN_TEST(test_begin_does_not_probe_and_end_is_zero_i2c);
  RUN_TEST(test_flip_change_is_rejected_through_final_page_window);
  RUN_TEST(test_flip_rewrite_retry_after_cooperative_failure_cancel_and_deadline);
  RUN_TEST(test_flip_rewrite_retry_after_legacy_transport_and_wait_timeouts);
  RUN_TEST(test_flip_full_rewrite_mutations_need_only_the_retained_dirty_retry);
  RUN_TEST(test_invalidate_cancels_every_legacy_flush_phase_without_health_failure);
  RUN_TEST(test_page_invalidation_ends_iteration_and_accounts_terminal_window_once);
  RUN_TEST(test_discarded_page_dirty_state_cannot_certify_a_partial_frame);
  RUN_TEST(test_initialization_and_scroll_cannot_reuse_a_page_iteration_prefix);
  RUN_TEST(test_page_initialize_attempts_end_iteration_and_preserve_prior_outcome);
  RUN_TEST(test_raw_command_outcomes_cannot_recertify_a_prior_page_iteration);
  RUN_TEST(test_prior_page_outcome_is_preserved_across_dirty_discard_and_operations);
  RUN_TEST(test_version_header_uses_canonical_namespace);
  return UNITY_END();
}
