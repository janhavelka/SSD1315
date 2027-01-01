// Tests against the data sheet: the constants as literal numbers, and the driver with a model of the panel. Part of test_basic.cpp.
// "AP" is appendix IV of the SSD1315 data sheet Rev 1.1, "MODULE" the local module specification.

/// A panel on its own bus. One transfer can fail before or after the panel has taken it, or in the middle.
struct PanelBus {
  FakePanel panel;
  uint32_t nowMs = 1000, calls = 0, transferMs = 0;
  uint32_t failAt = 0;      // number of the transfer, 0: none
  bool failsAfterEffect = false;
  size_t cutAfter = 0;      // and then only so many bytes of it arrive, 0: all
  size_t lastSize = 0;
  uint32_t lastTimeoutMs = 0;
  std::string commands;     // "AE 20 00 ..." of all commands, a data write is "40*<bytes>"
};
SSD1315::TransportResult panelWrite(uint8_t address, const uint8_t* data, size_t size, uint32_t timeoutMs, void* user) {
  PanelBus& bus = *static_cast<PanelBus*>(user);
  bus.nowMs += bus.transferMs;
  bus.lastTimeoutMs = timeoutMs;
  const bool fails = ++bus.calls == bus.failAt;
  if (address != bus.panel.address || (fails && !bus.failsAfterEffect)) return SSD1315::TransportResult::NackAddress(-1);
  bus.panel.nowMs = bus.nowMs;
  bus.lastSize = size;
  if (fails && bus.cutAfter != 0) size = std::min(size, bus.cutAfter);
  bus.panel.write(data, size, size < bus.lastSize);
  char text[16];
  if (data[0] == 0x40) {
    std::snprintf(text, sizeof(text), "40*%u ", static_cast<unsigned>(size - 1));
    bus.commands += text;
  }
  for (size_t i = 1; data[0] != 0x40 && i < size; ++i) {
    std::snprintf(text, sizeof(text), "%02X ", data[i]);
    bus.commands += text;
  }
  return fails ? SSD1315::TransportResult::Timeout(-2) : SSD1315::TransportResult::Ok();
}
SSD1315::Config panelConfig(PanelBus& bus) {
  SSD1315::Config config;
  config.i2cWrite = panelWrite;
  config.i2cUser = config.timeUser = &bus;
  config.nowMs = [](void* user) { return static_cast<PanelBus*>(user)->nowMs; };
  config.cooperativeYield = [](void* user) { ++static_cast<PanelBus*>(user)->nowMs; };
  config.i2cAddress = bus.panel.address;
  config.displayOnDelayMs = 0;
  return config;
}
/// Every command since the last call.
std::string sent(PanelBus& bus) {
  std::string all = bus.commands.empty() ? "" : bus.commands.substr(0, bus.commands.size() - 1);
  bus.commands.clear();
  return all;
}
#define ASSERT_SENT(bus, text) TEST_ASSERT_EQUAL_STRING(text, sent(bus).c_str())
#define ASSERT_CODE(wanted, got) TEST_ASSERT_EQUAL_STRING(toString(SSD1315::Err::wanted), toString((got).code))
using SSD1315::toString;

void assertPicture(SSD1315::SSD1315& display, const PanelBus& bus) {
  TEST_ASSERT_EQUAL_STRING("", bus.panel.forbidden.c_str());
  const SSD1315::Config& config = display.getConfig();
  for (uint8_t page = 0; page < display.totalPages(); ++page) {
    TEST_ASSERT_EQUAL_HEX8_ARRAY(display.getBuffer() + page * config.width, bus.panel.ram[page], config.width);
  }
}
/// Everything that the driver says about the panel is true, as far as it does not say "unknown".
void assertKnown(const SSD1315::SSD1315& display, const PanelBus& bus) {
  TEST_ASSERT_EQUAL_STRING("", bus.panel.forbidden.c_str());
  const SSD1315::SettingsSnapshot s = display.getSettings();
  const SSD1315::Config& c = display.getConfig();
  const FakePanel& p = bus.panel;
  if (s.initialized && !s.controlStateDirty) {
    TEST_ASSERT_TRUE(p.inverse == s.invert && p.contrast == s.contrast && p.remap == s.flipX && p.scanDown == s.flipY && p.scrolls == s.scrollActive);
    TEST_ASSERT_TRUE(p.zoom == s.zoom && p.fade == s.fade && p.top == s.verticalScrollTop && p.rows == s.verticalScrollRows && p.allOn == s.allPixelsOn);
    TEST_ASSERT_TRUE(p.mode == 0 && p.startLine == c.startLine && p.mux == c.height - 1 && p.offset == c.displayOffset && p.comPins == s.comPins);
    TEST_ASSERT_TRUE(p.clock == (c.oscFrequency << 4 | (c.clockDivide - 1)) && p.precharge == (c.prechargePhase2 << 4 | c.prechargePhase1));
    TEST_ASSERT_TRUE(p.vcomh == s.vcomh && p.iref == s.iref && p.pump == s.chargePumpVoltage);
    if (s.panelPowerState != SSD1315::PanelPowerState::UNKNOWN && !s.flushing) TEST_ASSERT_TRUE(p.isOn == (s.panelPowerState != SSD1315::PanelPowerState::OFF));
  }
  if (s.gddramSynchronized && !s.scrollActive) assertPicture(const_cast<SSD1315::SSD1315&>(display), bus);
}
void flushAll(SSD1315::SSD1315& display, PanelBus& bus) {
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
  assertPicture(display, bus);
}

// ---------------------------------------------------------------- constants
struct ConstantRow { const char* name; unsigned value, literal; const char* place; };
#define CONSTANT(name, literal, place) {#name, static_cast<unsigned>(SSD1315::name), literal, place}
constexpr ConstantRow CONSTANTS[] = {
    CONSTANT(cmd::SET_LOWER_COL_START, 0x00, "AP p.5"),
    CONSTANT(cmd::SET_HIGHER_COL_START, 0x10, "AP p.5"),
    CONSTANT(cmd::SET_MEMORY_MODE, 0x20, "AP p.5"),
    CONSTANT(cmd::ADDR_MODE_HORIZONTAL, 0x00, "AP p.5, 20h A[1:0]"),
    CONSTANT(cmd::ADDR_MODE_VERTICAL, 0x01, "AP p.5, 20h A[1:0]"),
    CONSTANT(cmd::ADDR_MODE_PAGE, 0x02, "AP p.5, 20h A[1:0]"),
    CONSTANT(cmd::SET_COL_ADDR, 0x21, "AP p.5"),
    CONSTANT(cmd::SET_PAGE_ADDR, 0x22, "AP p.5"),
    CONSTANT(cmd::SET_START_LINE, 0x40, "AP p.5"),
    CONSTANT(cmd::SET_CONTRAST, 0x81, "AP p.6"),
    CONSTANT(cmd::CONTRAST_MIN, 0x01, "AP p.6, 81h"),
    CONSTANT(cmd::CONTRAST_RESET, 0x7F, "AP p.6, 81h"),
    CONSTANT(cmd::CONTRAST_MAX, 0xFF, "AP p.6, 81h"),
    CONSTANT(cmd::SEG_REMAP_OFF, 0xA0, "AP p.6"),
    CONSTANT(cmd::SEG_REMAP_ON, 0xA1, "AP p.6"),
    CONSTANT(cmd::DISPLAY_RAM, 0xA4, "AP p.6"),
    CONSTANT(cmd::DISPLAY_ALL_ON, 0xA5, "AP p.6"),
    CONSTANT(cmd::NORMAL_DISPLAY, 0xA6, "AP p.6"),
    CONSTANT(cmd::INVERT_DISPLAY, 0xA7, "AP p.6"),
    CONSTANT(cmd::SET_MULTIPLEX, 0xA8, "AP p.6"),
    CONSTANT(cmd::SET_IREF, 0xAD, "AP p.6"),
    CONSTANT(IrefSelection::IREF_EXTERNAL, 0x00, "AP p.6, ADh A[5:4]"),
    CONSTANT(IrefSelection::INTERNAL_19UA, 0x10, "AP p.6, ADh A[5:4]"),
    CONSTANT(IrefSelection::INTERNAL_30UA, 0x30, "AP p.6, ADh A[5:4]"),
    CONSTANT(cmd::DISPLAY_OFF, 0xAE, "AP p.6"),
    CONSTANT(cmd::DISPLAY_ON, 0xAF, "AP p.6"),
    CONSTANT(cmd::SET_PAGE_START, 0xB0, "AP p.6"),
    CONSTANT(cmd::COM_SCAN_INC, 0xC0, "AP p.7"),
    CONSTANT(cmd::COM_SCAN_DEC, 0xC8, "AP p.7"),
    CONSTANT(cmd::SET_DISPLAY_OFFSET, 0xD3, "AP p.7"),
    CONSTANT(cmd::SET_CLOCK_DIV, 0xD5, "AP p.7"),
    CONSTANT(cmd::SET_PRECHARGE, 0xD9, "AP p.7"),
    CONSTANT(cmd::SET_COM_PINS, 0xDA, "AP p.7"),
    CONSTANT(ComPinsConfig::SEQUENTIAL_NO_REMAP, 0x02, "AP p.7, DAh A[5:4]"),
    CONSTANT(ComPinsConfig::ALTERNATIVE_NO_REMAP, 0x12, "AP p.7, DAh A[5:4]"),
    CONSTANT(ComPinsConfig::SEQUENTIAL_REMAP, 0x22, "AP p.7, DAh A[5:4]"),
    CONSTANT(ComPinsConfig::ALTERNATIVE_REMAP, 0x32, "AP p.7, DAh A[5:4]"),
    CONSTANT(cmd::SET_VCOMH, 0xDB, "AP p.7"),
    CONSTANT(VcomhLevel::V_065_VCC, 0x00, "AP p.7, DBh A[5:4]"),
    CONSTANT(VcomhLevel::V_071_VCC, 0x10, "AP p.7, DBh A[5:4]"),
    CONSTANT(VcomhLevel::V_077_VCC, 0x20, "AP p.7, DBh A[5:4]"),
    CONSTANT(VcomhLevel::V_083_VCC, 0x30, "AP p.7, DBh A[5:4]"),
    CONSTANT(cmd::NOP, 0xE3, "AP p.7"),
    CONSTANT(cmd::SET_CHARGE_PUMP, 0x8D, "AP p.8"),
    CONSTANT(ChargePumpVoltage::OFF, 0x10, "AP p.8, 8Dh A[2] = 0"),
    CONSTANT(ChargePumpVoltage::V7_5, 0x14, "AP p.8, 8Dh"),
    CONSTANT(ChargePumpVoltage::V8_5, 0x94, "AP p.8, 8Dh"),
    CONSTANT(ChargePumpVoltage::V9_0, 0x95, "AP p.8, 8Dh"),
    CONSTANT(cmd::SCROLL_RIGHT, 0x26, "AP p.9"),
    CONSTANT(cmd::SCROLL_LEFT, 0x27, "AP p.9"),
    CONSTANT(cmd::SCROLL_DUMMY, 0x00, "AP p.9, 26h A[7:0]"),
    CONSTANT(cmd::SCROLL_COL_START, 0x00, "AP p.9, 26h E[6:0]"),
    CONSTANT(cmd::SCROLL_COL_END, 0x7F, "AP p.9, 26h F[6:0]"),
    CONSTANT(ScrollSpeed::FRAMES_6, 0x00, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_32, 0x01, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_64, 0x02, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_128, 0x03, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_3, 0x04, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_4, 0x05, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_5, 0x06, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_2, 0x07, "AP p.9, 26h C[2:0]"),
    CONSTANT(ScrollSpeed::FRAMES_256, 0x03, "old name of 03h"),
    CONSTANT(ScrollSpeed::FRAMES_25, 0x06, "old name of 06h"),
    CONSTANT(cmd::SCROLL_VERT_RIGHT, 0x29, "AP p.10"),
    CONSTANT(cmd::SCROLL_VERT_LEFT, 0x2A, "AP p.10"),
    CONSTANT(cmd::SCROLL_NO_COL, 0x00, "AP p.10, 29h A[0]"),
    CONSTANT(cmd::SCROLL_ONE_COL, 0x01, "AP p.10, 29h A[0]"),
    CONSTANT(cmd::SCROLL_DEACTIVATE, 0x2E, "AP p.11"),
    CONSTANT(cmd::SCROLL_ACTIVATE, 0x2F, "AP p.11"),
    CONSTANT(cmd::SET_VERT_SCROLL_AREA, 0xA3, "AP p.11"),
    CONSTANT(cmd::SCROLL_RIGHT_ONE_COL, 0x2C, "AP p.12"),
    CONSTANT(cmd::SCROLL_LEFT_ONE_COL, 0x2D, "AP p.12"),
    CONSTANT(cmd::CONTENT_SCROLL_DUMMY, 0x01, "AP p.12, 2Ch C[7:0]"),
    CONSTANT(cmd::SET_FADE_BLINK, 0x23, "AP p.13"),
    CONSTANT(FadeMode::OFF, 0x00, "AP p.13, 23h A[5:4]"),
    CONSTANT(FadeMode::FADE_OUT, 0x20, "AP p.13, 23h A[5:4]"),
    CONSTANT(FadeMode::BLINK, 0x30, "AP p.13, 23h A[5:4]"),
    CONSTANT(cmd::SET_ZOOM, 0xD6, "AP p.13"),
    CONSTANT(cmd::CTRL_COMMAND, 0x00, "section 6.1.5.2, Co = 0, D/C# = 0"),
    CONSTANT(cmd::CTRL_DATA, 0x40, "section 6.1.5.2, Co = 0, D/C# = 1"),
};
#undef CONSTANT

void test_constants_are_those_of_the_data_sheet() {
  for (const ConstantRow& row : CONSTANTS) TEST_ASSERT_EQUAL_HEX8_MESSAGE(row.literal, row.value, row.name);
}

void test_every_setting_reaches_the_panel() {
  PanelBus bus;
  bus.panel.address = 0x3D;
  SSD1315::Config c = panelConfig(bus);
  c.height = 32;
  c.pageBufferPages = 4;
  c.flipX = c.flipY = c.invert = true;
  c.contrast = 0x12;
  c.comPins = SSD1315::ComPinsConfig::SEQUENTIAL_REMAP;
  c.chargePumpVoltage = SSD1315::ChargePumpVoltage::V8_5;
  c.iref = SSD1315::IrefSelection::INTERNAL_30UA;
  c.vcomh = SSD1315::VcomhLevel::V_071_VCC;
  c.clockDivide = 3;
  c.oscFrequency = 9;
  c.prechargePhase1 = 4;
  c.prechargePhase2 = 15;
  c.displayOffset = 7;
  c.clearOnBegin = false;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(c).ok());
  ASSERT_SENT(bus, "E3 E3 E3 E3 E3 E3 E3 AE 20 00 40 A1 A8 1F C8 D3 07 DA 22 D5 92 D9 F4 DB 10 81 12 AD 30 8D 94 2E A4 23 00 A7 D6 00 A3 00 20");
  c.height = 64;
  c.pageBufferPages = 8;
  c.startLine = 63;
  c.chargePumpVoltage = SSD1315::ChargePumpVoltage::V9_0;
  TEST_ASSERT_TRUE(display.begin(c).ok());
  ASSERT_SENT(bus, "E3 E3 E3 E3 E3 E3 E3 AE 20 00 7F A1 A8 3F C8 D3 07 DA 22 D5 92 D9 F4 DB 10 81 12 AD 30 8D 95 2E A4 23 00 A7 D6 00 A3 00 40");
  TEST_ASSERT_EQUAL_STRING("", bus.panel.forbidden.c_str());
}

void test_runtime_commands_as_literal_bytes_and_after_recover() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  (void)sent(bus);
  TEST_ASSERT_TRUE(display.setFadeMode(SSD1315::FadeMode::FADE_OUT, 15).ok());
  TEST_ASSERT_TRUE(display.setFadeMode(SSD1315::FadeMode::BLINK, 2).ok());
  TEST_ASSERT_TRUE(display.setZoom(true).ok());
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(8, 40).ok());
  TEST_ASSERT_TRUE(display.setInvert(true).ok());
  TEST_ASSERT_TRUE(display.setFlipX(true).ok());
  TEST_ASSERT_TRUE(display.setFlipY(true).ok());
  TEST_ASSERT_TRUE(display.setContrast(0xFF).ok());
  TEST_ASSERT_TRUE(display.setAllPixelsOn(true).ok());
  ASSERT_SENT(bus, "23 2F 23 32 D6 01 A3 08 28 A7 A1 C8 81 FF A5");
  TEST_ASSERT_TRUE(display.recover().ok());
  const FakePanel& p = bus.panel;
  TEST_ASSERT_TRUE(p.inverse && p.remap && p.scanDown && p.contrast == 0xFF && p.isOn);         // kept
  TEST_ASSERT_TRUE(!p.allOn && p.fade == 0 && p.zoom == 0 && p.top == 0 && p.rows == 64);       // not kept, the header says so
  TEST_ASSERT_TRUE(display.setVerticalScrollArea(0, 8).ok() && display.recover().ok());
  TEST_ASSERT_TRUE(display.startVerticalScroll(true, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 63).ok());  // the driver knows the 64 rows too
  (void)sent(bus);
  TEST_ASSERT_TRUE(display.startShutdown(operationOptions(1)).ok());
  TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 8).ok());
  ASSERT_SENT(bus, "AE 8D 10");
  TEST_ASSERT_EQUAL_STRING("", p.forbidden.c_str());
}

void test_glyph_and_patterns_as_literal_bytes() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  display.drawText(0, 0, "A\nb");
  const uint8_t a[] = {0x7E, 0x11, 0x11, 0x11, 0x7E, 0x00}, b[] = {0x7F, 0x48, 0x44, 0x44, 0x38, 0x00};
  TEST_ASSERT_EQUAL_INT16(12, SSD1315::SSD1315::getTextWidth("A\nbc"));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, display.getBuffer(), sizeof(a));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(b, display.getBuffer() + 128, sizeof(b));
  display.clear();
  display.drawText(0, 0, "  \rA\x01");
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, display.getBuffer(), sizeof(a));
  TEST_ASSERT_EACH_EQUAL_HEX8(0x7F, display.getBuffer() + 6, 5);  // a character without a picture is a full box
  display.fillCheckerboard(4);
  const uint8_t checker[] = {0xF0, 0xF0, 0xF0, 0xF0, 0x0F, 0x0F, 0x0F, 0x0F, 0xF0};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(checker, display.getBuffer() + 1016 - 128 * 2 - 120, sizeof(checker));
  display.fillVerticalStripes(1);
  const uint8_t vertical[] = {0x00, 0xFF, 0x00, 0xFF};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(vertical, display.getBuffer() + 1020, sizeof(vertical));
  display.fillHorizontalStripes(2);
  TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, display.getBuffer(), 1024);
  flushAll(display, bus);
}

void test_limits_of_the_settings_and_failed_runtime_commands() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  const auto refused = [&](void (*change)(SSD1315::Config&)) {
    SSD1315::Config bad = panelConfig(bus);
    change(bad);
    ASSERT_CODE(INVALID_CONFIG, display.begin(bad));
  };
  refused([](SSD1315::Config& c) { c.prechargePhase1 = 0; });
  refused([](SSD1315::Config& c) { c.prechargePhase2 = 0; });
  refused([](SSD1315::Config& c) { c.prechargePhase2 = 16; });
  refused([](SSD1315::Config& c) { c.clockDivide = 17; });
  refused([](SSD1315::Config& c) { c.oscFrequency = 16; });
  refused([](SSD1315::Config& c) { c.contrast = 0; });
  refused([](SSD1315::Config& c) { c.clockStepMs = 0; });
  refused([](SSD1315::Config& c) { c.clockStepMs = 101; });
  SSD1315::Config narrow = panelConfig(bus);
  narrow.width = 0;
  ASSERT_CODE(INVALID_DIMENSIONS, display.begin(narrow));
  ASSERT_SENT(bus, "");
  SSD1315::Config low = panelConfig(bus);
  low.height = 32;
  low.pageBufferPages = 4;
  TEST_ASSERT_TRUE(display.begin(low).ok());
  ASSERT_CODE(INVALID_CONFIG, display.setVerticalScrollArea(1, 32));
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  ASSERT_CODE(INVALID_CONFIG, display.startFlush(operationOptions(0)));
  display.setPixel(0, 0);
  TEST_ASSERT_TRUE(display.setSleep(true).ok());
  ASSERT_CODE(STATE_ERROR, display.setSleep(false));  // would show a picture that is not the one in the framebuffer
  TEST_ASSERT_TRUE(display.recover().ok());
  constexpr SSD1315::Status (*COMMANDS[])(SSD1315::SSD1315&) = {
      [](SSD1315::SSD1315& d) { return d.setZoom(true); },
      [](SSD1315::SSD1315& d) { return d.setFadeMode(SSD1315::FadeMode::BLINK, 1); },
      [](SSD1315::SSD1315& d) { return d.setVerticalScrollArea(0, 8); },
      [](SSD1315::SSD1315& d) { return d.setInvert(true); },
      [](SSD1315::SSD1315& d) { return d.setFlipX(true); },
      [](SSD1315::SSD1315& d) { return d.setFlipY(true); },
      [](SSD1315::SSD1315& d) { return d.setContrast(1); },
      [](SSD1315::SSD1315& d) { return d.setAllPixelsOn(true); },
      [](SSD1315::SSD1315& d) { return d.setSleep(true); },
      [](SSD1315::SSD1315& d) { return d.stopScroll(); }};
  for (const auto command : COMMANDS) {
    bus.failAt = bus.calls + 1;
    bus.failsAfterEffect = true;
    ASSERT_CODE(I2C_TIMEOUT, command(display));
    TEST_ASSERT_TRUE(display.controlStateDirty());
    TEST_ASSERT_TRUE(display.recover().ok());
  }
}

/// The fast paths draw what single pixels draw, and every change reaches the panel.
void test_drawing_is_the_same_as_pixel_by_pixel() {
  PanelBus bus;
  SSD1315::Config config = panelConfig(bus);
  config.width = 72;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  uint8_t bitmap[5 * 40];
  bool expected[64][72] = {};
  uint32_t seed = 7;
  const auto random = [&seed](int from, int to) { return static_cast<int16_t>(from + static_cast<int>(((seed = seed * 1664525u + 1013904223u) >> 8) % static_cast<uint32_t>(to - from + 1))); };
  for (int round = 0; round < 3000; ++round) {
    const int16_t x = random(-20, 80), y = random(-20, 70), w = random(0, 40), h = random(0, 40);
    const bool on = random(0, 2) != 0;
    const int shape = random(0, 5);
    for (uint8_t& byte : bitmap) byte = static_cast<uint8_t>(random(0, 255));
    const auto put = [&](int px, int py) { if (px >= 0 && px < 72 && py >= 0 && py < 64) expected[py][px] = on; };
    for (int i = 0; i < w; ++i) {
      for (int j = 0; j < h; ++j) {
        const bool edge = i == 0 || j == 0 || i == w - 1 || j == h - 1;
        const bool dot = (bitmap[j * ((w + 7) / 8) + i / 8] >> (7 - i % 8) & 1) != 0;
        if (shape == 0 ? j == 0 : shape == 1 ? i == 0 : shape == 2 ? edge : shape == 3 ? true : shape == 4 ? dot : false) put(x + i, y + j);
      }
    }
    switch (shape) {
      case 0: if (h > 0) display.drawHLine(x, y, w, on); break;
      case 1: if (w > 0) display.drawVLine(x, y, h, on); break;
      case 2: display.drawRect(x, y, w, h, on); break;
      case 3: display.fillRect(x, y, w, h, on); break;
      case 4: TEST_ASSERT_TRUE(display.drawBitmap(x, y, bitmap, w, h, sizeof(bitmap), on).ok()); break;
      default: {  // a line that stays on the panel, the header allows other pixels at a clipped edge
        const int x0 = random(0, 71), y0 = random(0, 63), dx = random(0, 71) - x0, dy = random(0, 63) - y0;
        const int steps = std::max({std::abs(dx), std::abs(dy), 1});
        display.drawLine(static_cast<int16_t>(x0), static_cast<int16_t>(y0), static_cast<int16_t>(x0 + dx), static_cast<int16_t>(y0 + dy), on);
        for (int i = 0; i <= steps; ++i) {  // the nearest pixel in each step of the longer side, either one in the middle
          const double px = x0 + static_cast<double>(dx) * i / steps, py = y0 + static_cast<double>(dy) * i / steps;
          for (const double rounding : {0.499, 0.501}) {
            const int nx = static_cast<int>(px + rounding), ny = static_cast<int>(py + rounding);
            const bool middle = static_cast<int>(px + 0.499) != static_cast<int>(px + 0.501) || static_cast<int>(py + 0.499) != static_cast<int>(py + 0.501);
            expected[ny][nx] = middle ? display.getPixel(static_cast<int16_t>(nx), static_cast<int16_t>(ny)) : on;
          }
        }
      }
    }
    for (int py = 0; py < 64; ++py) {
      for (int px = 0; px < 72; ++px) {
        if (expected[py][px] != display.getPixel(static_cast<int16_t>(px), static_cast<int16_t>(py))) {
          char text[96];
          std::snprintf(text, sizeof(text), "round %d shape %d at %d,%d size %d,%d pixel %d,%d", round, shape, x, y, w, h, px, py);
          TEST_FAIL_MESSAGE(text);
        }
      }
    }
    flushAll(display, bus);
  }
  // After a direct change of the buffer
  for (int round = 0; round < 200; ++round) {
    const int16_t x = random(-20, 80), y = random(-20, 70), w = random(1, 40), h = random(1, 40);
    for (int px = std::max<int>(x, 0); px < std::min(x + w, 72); ++px) {
      for (int py = std::max<int>(y, 0); py < std::min(y + h, 64); ++py) display.getBuffer()[py / 8 * 72 + px] ^= static_cast<uint8_t>(1u << (py % 8));
    }
    if (round % 2 == 0) display.markDirtyRect(x, y, w, h);
    TEST_ASSERT_TRUE((round % 2 == 0 ? display.requestFlush() : display.requestFlushRect(x, y, w, h)).ok());
    TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
    assertPicture(display, bus);
  }
}

/// 1, 3 and 4 pages of RAM show the picture that a full buffer shows.
void test_page_buffer_shows_the_same_picture() {
  PanelBus whole;
  SSD1315::SSD1315 full;
  TEST_ASSERT_TRUE(full.begin(panelConfig(whole)).ok());
  const auto scene = [](SSD1315::SSD1315& d) {
    d.drawRect(0, 0, 128, 64);
    d.drawText(3, 5, "SSD1315");
    d.fillRect(20, 21, 50, 30);
    d.drawLine(127, 0, 0, 63);
  };
  scene(full);
  flushAll(full, whole);
  for (uint8_t pages : {1, 3, 4}) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.pageBufferPages = pages;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    TEST_ASSERT_TRUE(display.firstPage().ok());
    for (int window = 0; display.isPageIterating() && window < 20; ++window) {
      scene(display);
      TEST_ASSERT_TRUE(display.requestFlush().ok() && display.waitFlush(bus.nowMs).ok());
      (void)display.nextPage();
    }
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(whole.panel.ram, bus.panel.ram, 1024);
  }
}

void test_health_counters() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config config = panelConfig(bus);
  config.offlineThreshold = 0;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_EQUAL_UINT8(1, display.getConfig().offlineThreshold);
  for (int i = 0; i < 300; ++i) {
    bus.nowMs += 10;
    display.setPixel(0, 0);
    bus.failAt = bus.calls + 1;
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    ASSERT_CODE(I2C_NACK_ADDR, display.waitFlush(bus.nowMs));
    TEST_ASSERT_EQUAL(SSD1315::DriverState::OFFLINE, display.state());
    TEST_ASSERT_EQUAL_UINT8(std::min(i + 1, 255), display.consecutiveFailures());
    TEST_ASSERT_EQUAL_UINT32(bus.nowMs, display.lastErrorMs());
  }
  TEST_ASSERT_EQUAL_UINT32(300, display.totalFailures());
}

// ---------------------------------------------------------------- results of a flush and of an initialization
void test_flush_that_ends_without_a_transfer_is_no_transport_failure() {
  enum Kind { LEGACY_POLL, WAIT, PAGE_ITERATION, KINDS };
  for (int kind = 0; kind < KINDS; ++kind) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.displayOnDelayMs = kind == LEGACY_POLL ? 200 : 0;
    config.flushTimeoutMs = 50;
    if (kind == PAGE_ITERATION) config.pageBufferPages = 1;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    if (kind == LEGACY_POLL) TEST_ASSERT_TRUE(display.setSleep(true).ok() && display.setSleep(false).ok());
    const uint32_t good = display.totalSuccess();
    if (kind == PAGE_ITERATION) TEST_ASSERT_TRUE(display.firstPage().ok());
    display.setPixel(0, 0);
    const auto request = [&] { return kind == PAGE_ITERATION ? display.nextPage() : display.requestFlush().ok(); };
    bus.commands.clear();
    TEST_ASSERT_TRUE(request());
    if (kind == LEGACY_POLL) {  // the panel is not ready before the limit
      TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 1, 64).inProgress());
      ASSERT_CODE(TIMEOUT, display.pollFlush(bus.nowMs + 50, 1, 64));
    } else {
      ASSERT_CODE(TIMEOUT, display.waitFlush(bus.nowMs - 60, 50));
    }
    if (kind == PAGE_ITERATION) TEST_ASSERT_FALSE(display.nextPage());
    ASSERT_SENT(bus, "");
    ASSERT_CODE(TIMEOUT, display.lastError());
    TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
    TEST_ASSERT_EQUAL_UINT32(good, display.totalSuccess());
    TEST_ASSERT_EQUAL(SSD1315::DriverState::READY, display.state());
    TEST_ASSERT_TRUE(display.isDirty());
    // Control: after one transfer the same limit counts
    bus.nowMs += 300;
    display.tick(bus.nowMs);
    TEST_ASSERT_TRUE(request());
    TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 1, 64).inProgress());
    ASSERT_CODE(TIMEOUT, display.pollFlush(bus.nowMs + 50, 1, 64));
    if (kind == PAGE_ITERATION) TEST_ASSERT_FALSE(display.nextPage());
    TEST_ASSERT_EQUAL_UINT32(1, display.totalFailures());
    TEST_ASSERT_EQUAL(SSD1315::DriverState::DEGRADED, display.state());
  }
}

/// Everything that a call about a flush can change.
std::string flushState(const SSD1315::SSD1315& display) {
  const SSD1315::FlushStatus f = display.getFlushStatus();
  char text[160];
  std::snprintf(text, sizeof(text), "phase %u dirty %02X pages %u-%u column %u of %u-%u sent %lu/%u/%u error %s, %lu good %lu bad", static_cast<unsigned>(f.phase),
                f.dirtyPages, f.currentPage, f.endPage, f.currentColumn, f.minColumn, f.maxColumn, static_cast<unsigned long>(f.bytesCompleted), f.dataChunkCount,
                f.transactionCount, toString(f.lastError.code), static_cast<unsigned long>(display.totalSuccess()), static_cast<unsigned long>(display.totalFailures()));
  return text;
}
void test_refused_flush_request_changes_nothing() {
  for (const std::string reason : {"BUSY", "CONTROL_STATE_UNKNOWN", "STATE_ERROR"}) {
    PanelBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
    display.setPixel(3, 3);
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 8, 64).ok());
    if (reason == "STATE_ERROR") {
      TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
    } else if (reason == "BUSY") {
      display.setPixel(30, 30);
      TEST_ASSERT_TRUE(display.requestFlush().ok());
      TEST_ASSERT_TRUE(display.pollFlush(bus.nowMs, 2, 64).inProgress());
    } else {
      display.invalidatePanelState();
    }
    for (bool dirty : {false, true}) {
      if (dirty) display.setPixel(9, 60);
      const std::string before = flushState(display);
      const auto refused = [&](const SSD1315::Status& status) {
        TEST_ASSERT_EQUAL_STRING(reason.c_str(), toString(status.code));
        TEST_ASSERT_EQUAL_STRING(before.c_str(), flushState(display).c_str());
      };
      refused(display.requestFlushRect(20, 20, 5, 5));
      if (dirty || reason != "STATE_ERROR") refused(display.requestFlush());  // with nothing to send a scroll does not matter
    }
  }
}
void test_flush_off_the_panel_leaves_a_failed_window() {
  PanelBus bus;
  SSD1315::Config config = panelConfig(bus);
  config.pageBufferPages = 1;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  bus.failAt = bus.calls + 1;
  TEST_ASSERT_TRUE(display.nextPage());
  ASSERT_CODE(I2C_NACK_ADDR, display.waitFlush(bus.nowMs));
  TEST_ASSERT_TRUE(display.requestFlushRect(200, 0, 5, 5).ok());
  TEST_ASSERT_FALSE(display.nextPage());  // reports the failure, no second transfer
  ASSERT_CODE(I2C_NACK_ADDR, display.lastError());
  TEST_ASSERT_FALSE(display.isFlushing());
  // A new request sends the window again and counts the failure
  bus.failAt = bus.calls + 1;
  TEST_ASSERT_TRUE(display.nextPage());
  ASSERT_CODE(I2C_NACK_ADDR, display.waitFlush(bus.nowMs));
  ASSERT_CODE(STATE_ERROR, display.firstPage());
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  TEST_ASSERT_EQUAL_UINT32(2, display.totalFailures());
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());  // nothing of the failed flush is left
  // and so does a new attach
  bus.failAt = bus.calls + 1;
  TEST_ASSERT_TRUE(display.nextPage());
  ASSERT_CODE(I2C_NACK_ADDR, display.waitFlush(bus.nowMs));
  TEST_ASSERT_TRUE(display.attach(config).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
}

/// clearDirty() while a flush runs: an edit that comes later is no data of this flush, whenever it comes.
void test_edit_after_a_discard_is_no_retry_data() {
  enum End { CANCELLED, FAILED, TIMED_OUT, INVALIDATED, ENDS };
  for (int end = 0; end < ENDS; ++end) {
    for (bool legacy : {false, true}) {
      for (bool discard : {false, true}) {
        if (legacy && end == CANCELLED) continue;
        PanelBus bus;
        SSD1315::Config config = panelConfig(bus);
        config.pageBufferPages = 4;
        SSD1315::SSD1315 display;
        TEST_ASSERT_TRUE(display.begin(config).ok());
        display.clearDirty();
        display.setPixel(0, 0);
        const auto poll = [&](uint32_t later) { return legacy ? display.pollFlush(bus.nowMs + later, 1, 64) : display.pollOperation(bus.nowMs + later, 1, 64); };
        TEST_ASSERT_TRUE((legacy ? display.requestFlush() : display.startFlush(operationOptions(1))).ok());
        TEST_ASSERT_TRUE(poll(0).inProgress());
        if (discard) display.clearDirty();
        display.setPixel(5, 25);  // page 3
        if (end == FAILED) bus.failAt = bus.calls + 1;
        if (end == CANCELLED) TEST_ASSERT_TRUE(display.cancelOperation().ok());
        if (end == INVALIDATED) display.invalidatePanelState();
        if (end == FAILED) ASSERT_CODE(I2C_NACK_ADDR, poll(0));
        if (end == TIMED_OUT) ASSERT_CODE(TIMEOUT, poll(5000));
        SSD1315::OperationResult result;
        if (!legacy) TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
        TEST_ASSERT_EQUAL_HEX8(discard ? 0x08 : 0x09, display.getSettings().dirtyPages);
        if (end == INVALIDATED) {  // firstPage() needs a new initialization first
          TEST_ASSERT_EQUAL(!discard, !display.clearDirtyIfIdle().ok());
          continue;
        }
        TEST_ASSERT_EQUAL(discard ? SSD1315::Err::OK : SSD1315::Err::STATE_ERROR, display.firstPage().code);
      }
    }
  }
}
void test_discard_counts_only_for_its_own_flush() {
  PanelBus bus;
  SSD1315::Config config = panelConfig(bus);
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  display.setPixel(0, 0);
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.clearDirty();
  display.invalidatePanelState();  // a full buffer with nothing left for a retry
  TEST_ASSERT_TRUE(display.clearDirtyIfIdle().ok());
  config.pageBufferPages = 4;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  display.clearDirty();
  display.setPixel(0, 0);
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());  // the old flush, its page stays dirty
  TEST_ASSERT_TRUE(display.requestFlush().ok());
  bus.failAt = bus.calls + 1;
  ASSERT_CODE(I2C_NACK_ADDR, display.waitFlush(bus.nowMs));
  ASSERT_CODE(STATE_ERROR, display.clearDirtyIfIdle());
}
void test_empty_flush_that_ends_early_shows_its_error() {
  for (bool cancel : {false, true}) {
    for (bool window : {false, true}) {  // a sent window waits for nextPage()
      PanelBus bus;
      SSD1315::Config config = panelConfig(bus);
      if (window) config.pageBufferPages = 4;
      SSD1315::SSD1315 display;
      TEST_ASSERT_TRUE(display.begin(config).ok());
      if (window) {
        TEST_ASSERT_TRUE(display.firstPage().ok());
        TEST_ASSERT_TRUE(display.startFlush(operationOptions(1)).ok());
        SSD1315::OperationResult sentWindow;
        while (display.pollOperation(bus.nowMs, 8).inProgress()) {}
        takeSuccessfulOperation(display, sentWindow);
      }
      const uint32_t good = display.totalSuccess();
      (void)sent(bus);
      SSD1315::OperationOptions options = operationOptions(2);
      options.useDeadline = true;
      options.deadlineMs = bus.nowMs;
      TEST_ASSERT_TRUE(display.startFlush(options).ok());
      if (cancel) TEST_ASSERT_TRUE(display.cancelOperation().ok()); else ASSERT_CODE(TIMEOUT, display.pollOperation(bus.nowMs, 1));
      const SSD1315::Err wanted = cancel ? SSD1315::Err::CANCELLED : SSD1315::Err::TIMEOUT;
      TEST_ASSERT_EQUAL(window ? SSD1315::Err::OK : wanted, display.getFlushStatus().lastError.code);
      TEST_ASSERT_EQUAL(cancel ? SSD1315::Err::OK : wanted, display.lastError().code);  // a wish of the caller is no error
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      TEST_ASSERT_EQUAL(wanted, result.status.code);
      ASSERT_CODE(RESULT_NOT_AVAILABLE, display.takeOperationResult(result));
      ASSERT_SENT(bus, "");
      TEST_ASSERT_EQUAL_UINT32(good, display.totalSuccess());
      TEST_ASSERT_EQUAL_UINT32(0, display.totalFailures());
      if (window) TEST_ASSERT_TRUE(display.nextPage() && display.pageBufferYOffset() == 32);
      display.setPixel(0, 32);
      TEST_ASSERT_TRUE(display.requestFlush().ok() && display.waitFlush(bus.nowMs).ok());
      TEST_ASSERT_TRUE(display.getFlushStatus().lastError.ok());
    }
  }
}
void test_hidden_ids_do_not_refuse_an_id_of_the_caller() {
  for (uint32_t id = 0x80000001U; id < 0x80000008U; ++id) {
    PanelBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
    TEST_ASSERT_TRUE(display.requestFlushRect(0, 0, 1, 1).ok());
    ASSERT_CODE(BUSY, display.startHorizontalScroll(true, 0, 7));  // refused
    TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
    TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
    TEST_ASSERT_TRUE(display.startVerticalScrollOperation(operationOptions(id), true, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 1).ok());
    while (display.pollOperation(bus.nowMs, 8).inProgress()) {}
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    ASSERT_CODE(INVALID_CONFIG, display.startSleep(operationOptions(id)));  // two of the caller must differ
  }
}
void test_rectangle_outside_of_the_ram_window() {
  PanelBus bus;
  SSD1315::Config config = panelConfig(bus);
  config.pageBufferPages = 2;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_TRUE(display.firstPage().ok());
  while (display.nextPage()) TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
  (void)sent(bus);
  TEST_ASSERT_TRUE(display.requestFlushRect(2, 16, 1, 40).ok());  // the window has the rows 0 to 15
  ASSERT_CODE(STATE_ERROR, display.requestFlushRect(2, 15, 1, 1));
  ASSERT_CODE(STATE_ERROR, display.requestFlushRect(2, 15, 1, 40));
  TEST_ASSERT_FALSE(display.isDirty());
  display.setPixel(0, 0);
  ASSERT_CODE(STATE_ERROR, display.requestFlushRect(2, 16, 1, 40));  // something else waits for the flush
  ASSERT_SENT(bus, "");
  // and in the second window the rows 16 to 31 count
  SSD1315::SSD1315 second;
  TEST_ASSERT_TRUE(second.begin(config).ok());
  TEST_ASSERT_TRUE(second.firstPage().ok());
  TEST_ASSERT_TRUE(second.nextPage() && second.waitFlush(bus.nowMs).ok() && second.nextPage());
  second.clearDirty();
  TEST_ASSERT_TRUE(second.startHorizontalScroll(true, 0, 7).ok());
  TEST_ASSERT_TRUE(second.requestFlushRect(0, 0, 9, 16).ok());
  ASSERT_CODE(STATE_ERROR, second.requestFlushRect(0, 0, 9, 17));
  ASSERT_CODE(STATE_ERROR, second.requestFlushRect(0, 31, 9, 9));
  TEST_ASSERT_FALSE(second.isDirty());
  TEST_ASSERT_TRUE(second.stopScroll().ok());
  TEST_ASSERT_TRUE(second.requestFlushRect(0, 31, 9, 9).ok());
  TEST_ASSERT_TRUE(second.isFlushing());
}
/// The rule of the README after false from nextPage(): first isPageIterating(), then lastError().
void test_why_next_page_returned_false() {
  enum Path { COMPLETE, TRANSFER_FAILED, REFUSED, COMPLETE_AFTER_A_RETRY, PATHS };
  for (int path = 0; path < PATHS; ++path) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.pageBufferPages = 4;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    TEST_ASSERT_TRUE(display.firstPage().ok());
    if (path == TRANSFER_FAILED || path == COMPLETE_AFTER_A_RETRY) bus.failAt = bus.calls + 1;
    bool more = true;
    if (path == REFUSED) {
      bus.failAt = bus.calls + 1;
      ASSERT_CODE(I2C_NACK_ADDR, display.setContrast(5));
    }
    for (int call = 0; more && call < 10; ++call) {
      display.clearLastError();
      more = display.nextPage();
      if (!more && path == COMPLETE_AFTER_A_RETRY && display.isPageIterating()) {
        more = display.nextPage();
      }
      (void)display.waitFlush(bus.nowMs);
    }
    TEST_ASSERT_FALSE(more);
    TEST_ASSERT_EQUAL(path == TRANSFER_FAILED, display.isPageIterating());
    TEST_ASSERT_EQUAL(path == TRANSFER_FAILED ? SSD1315::Err::I2C_NACK_ADDR : SSD1315::Err::OK, display.getFlushStatus().lastError.code);
    if (path != TRANSFER_FAILED) TEST_ASSERT_EQUAL(path == REFUSED ? SSD1315::Err::CONTROL_STATE_UNKNOWN : SSD1315::Err::OK, display.lastError().code);
    TEST_ASSERT_EQUAL(path == COMPLETE || path == COMPLETE_AFTER_A_RETRY, display.getSettings().gddramSynchronized);
  }
}

void test_current_page_is_always_a_page() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  for (uint8_t page : {0, 3, 7}) {
    display.setPixel(5, static_cast<int16_t>(page * 8));
    flushAll(display, bus);
    TEST_ASSERT_EQUAL_UINT8(page, display.getFlushStatus().currentPage);
    TEST_ASSERT_EQUAL_UINT16(6, display.getFlushStatus().currentColumn);
  }
  display.markAllDirty();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(1)).ok());
  while (display.pollOperation(bus.nowMs, 1, 64).inProgress()) TEST_ASSERT_TRUE(display.getOperationProgress().currentPage <= 7);
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  TEST_ASSERT_EQUAL_UINT8(7, result.currentPage);
}

void test_panel_is_modeled_off_after_the_first_command_of_an_initialization() {
  for (bool resync : {false, true}) {
    PanelBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
    TEST_ASSERT_TRUE((resync ? display.startResync(operationOptions(1)) : display.startInitialize(operationOptions(1))).ok());
    TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::ON, display.panelPowerState());
    for (int poll = 0; poll < 17; ++poll) {
      (void)display.pollOperation(bus.nowMs, 1, 64);
      TEST_ASSERT_FALSE(bus.panel.isOn);
      TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::OFF, display.panelPowerState());
      TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::OFF, display.getOperationProgress().power);
      TEST_ASSERT_TRUE(display.isSleeping() && display.getSettings().sleeping);
    }
  }
  // If the first command fails nobody knows
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  bus.failAt = bus.calls + 1;
  bus.failsAfterEffect = true;
  ASSERT_CODE(I2C_TIMEOUT, display.pollOperation(bus.nowMs, 1));
  TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::UNKNOWN, display.panelPowerState());
  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  // An initialization ends the guard of the wake before it
  SSD1315::Config config = panelConfig(bus);
  config.displayOnDelayMs = 20;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_TRUE(display.setSleep(true).ok() && display.setSleep(false).ok());
  TEST_ASSERT_TRUE(display.startInitialize(operationOptions(1)).ok());
  while (display.pollOperation(bus.nowMs, 8).inProgress()) {}
  takeSuccessfulOperation(display, result);
  const uint32_t before = bus.nowMs;
  TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
  TEST_ASSERT_EQUAL_UINT32(before, bus.nowMs);
}

// ---------------------------------------------------------------- time
constexpr uint32_t DAY_MS = 86400000;

/// Times of the first late poll after the start, and whether the limit of 500 ms has passed.
constexpr struct { uint32_t start, later; bool expired; } LIMIT_500[] = {
    {1000, 499, false}, {1000, 500, true}, {1000, 501, true}, {UINT32_MAX - 199, 499, false}, {UINT32_MAX - 199, 500, true}, {UINT32_MAX - 499, 500, true},
    {1000, DAY_MS / 10 * 248, true}, {1000, DAY_MS / 10 * 249, true}, {1000, 0x80000000U + 500, true}, {1000, DAY_MS * 35, true}, {1000, DAY_MS * 49, true},
    {1000, 4294907295U, true},                                                     // the longest gap
    {1000, 0U - 9, false}, {5, 0U - 9, false}, {100000, 0U - 60000, false}};       // the clock went back

void test_expired_limits_stay_expired_for_49_days() {
  for (const auto& x : LIMIT_500) {
    for (int kind = 0; kind < 3; ++kind) {  // deadline of an operation, flush timeout, waitFlush()
      PanelBus bus;
      SSD1315::Config config = panelConfig(bus);
      config.flushTimeoutMs = kind == 1 ? 500 : 0;
      SSD1315::SSD1315 display;
      TEST_ASSERT_TRUE(display.begin(config).ok());
      display.fill();
      SSD1315::OperationOptions options = operationOptions(1);
      options.useDeadline = kind == 0;
      options.deadlineMs = x.start + 500;
      bus.commands.clear();
      if (kind == 2) {
        bus.nowMs = x.start + x.later;
        TEST_ASSERT_TRUE(display.requestFlush().ok());
        const SSD1315::Status s = display.waitFlush(x.start, 500);
        if (x.expired) ASSERT_CODE(TIMEOUT, s);
        TEST_ASSERT_EQUAL(x.expired, bus.commands.empty());
        continue;
      }
      TEST_ASSERT_TRUE(display.startFlush(options).ok());
      TEST_ASSERT_TRUE(display.pollOperation(x.start, 1, 64).inProgress());
      ASSERT_SENT(bus, "21 00 7F");
      const SSD1315::Status s = display.pollOperation(x.start + x.later, 1, 64);
      TEST_ASSERT_EQUAL(x.expired ? SSD1315::Err::TIMEOUT : SSD1315::Err::IN_PROGRESS, s.code);
      ASSERT_SENT(bus, x.expired ? "" : "22 00 00");
    }
  }
}

void test_deadline_at_the_first_poll() {
  constexpr struct { uint32_t now, deadline, limit; } ROWS[] = {
      {1000, 1500, 500}, {UINT32_MAX - 199, 300, 500}, {UINT32_MAX, 0, 1}, {1000, 1000, 0}, {1000, 999, 0},
      {0, 0x7FFFFFFF, 0x7FFFFFFF}, {0, 0x80000000U, 0}, {1000, 1000 + 0x80000000U, 0}, {DAY_MS * 30, 1000, 0x7FFFFFFF}};
  for (const auto& x : ROWS) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.i2cTimeoutMs = UINT32_MAX;  // so the callback shows what is left
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = x.deadline;
    TEST_ASSERT_TRUE(display.startSleep(options).ok());
    bus.commands.clear();
    const SSD1315::Status s = display.pollOperation(x.now, 1);
    const uint32_t ahead = x.deadline - x.now;  // a deadline 30 days ago is the same number as one 19 days ahead
    const bool runs = x.limit != 0;
    TEST_ASSERT_EQUAL(runs, s.ok());
    ASSERT_SENT(bus, runs ? "AE" : "");
    if (runs) TEST_ASSERT_EQUAL_UINT32(ahead, bus.lastTimeoutMs);
  }
}

void test_waits_in_clock_steps() {
  // wait, step, shortest time from the first poll to the end
  constexpr struct { uint32_t wait, step, needed; } ROWS[] = {{1, 1, 2}, {100, 1, 101}, {100, 10, 110}, {95, 10, 110}, {100, 30, 150}, {5, 100, 200}};
  for (const auto& x : ROWS) {
    for (uint32_t start : {0U, 1000U, UINT32_MAX - 20U}) {
      for (bool legacy : {false, true}) {
        PanelBus bus;
        SSD1315::Config config = panelConfig(bus);
        config.clearOnBegin = false;
        config.displayOnDelayMs = x.wait;
        config.clockStepMs = x.step;
        SSD1315::SSD1315 display;
        TEST_ASSERT_TRUE(display.begin(config).ok());
        flushAll(display, bus);
        TEST_ASSERT_TRUE((legacy ? display.setSleep(false) : display.startWake(operationOptions(1))).ok());
        if (!legacy) TEST_ASSERT_TRUE(display.pollOperation(start - 500, 1).inProgress());  // sends AFh
        const auto poll = [&](uint32_t later) { (void)display.pollOperation(start + later, 0); };
        poll(0);
        poll(x.needed - 1);
        TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::STARTING, display.panelPowerState());
        poll(0U - 59999U);  // a clock that goes back does not end it
        TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::STARTING, display.panelPowerState());
        poll(x.needed);
        TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::ON, display.panelPowerState());
      }
    }
  }
  PanelBus bus;
  SSD1315::SSD1315 display;
  for (uint32_t step : {0U, 101U}) {
    SSD1315::Config config = panelConfig(bus);
    config.clockStepMs = step;
    ASSERT_CODE(INVALID_CONFIG, display.attach(config));
  }
}

void test_longest_times_end_with_every_clock_step() {
  constexpr uint32_t LONGEST = UINT32_MAX - 120000;
  for (uint32_t step : {1U, 10U, 100U}) {
    for (uint32_t start : {0U, 1000U, 4294967000U}) {
      const uint32_t before = LONGEST / step * step - (LONGEST % step == 0 ? step : 0);  // the last reading that is too early
      for (uint32_t wait : {LONGEST, UINT32_MAX}) {
        PanelBus bus;
        SSD1315::Config config = panelConfig(bus);
        config.clearOnBegin = false;
        config.displayOnDelayMs = wait;
        config.flushTimeoutMs = 0;
        config.clockStepMs = step;
        SSD1315::SSD1315 display;
        TEST_ASSERT_TRUE(display.begin(config).ok());
        flushAll(display, bus);
        TEST_ASSERT_TRUE(display.setSleep(false).ok());
        display.tick(start);
        display.tick(start + before);
        TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::STARTING, display.panelPowerState());
        display.tick(start + before + step);
        TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::ON, display.panelPowerState());

        config.displayOnDelayMs = 0;
        config.flushTimeoutMs = wait;
        TEST_ASSERT_TRUE(display.begin(config).ok());
        TEST_ASSERT_TRUE(display.requestFlush().ok());
        TEST_ASSERT_TRUE(display.pollFlush(start, 1, 64).inProgress());
        TEST_ASSERT_TRUE(display.pollFlush(start + before, 1, 64).inProgress());
        ASSERT_CODE(TIMEOUT, display.pollFlush(start + before + step, 1, 64));

        TEST_ASSERT_TRUE(display.requestFlush().ok());
        bus.nowMs = start + before + step;
        bus.commands.clear();
        ASSERT_CODE(TIMEOUT, display.waitFlush(start, wait));
        ASSERT_SENT(bus, "");
      }
    }
  }
}

/// A clock that goes back does not bring back time that was over, before and after the start and over the end of the range.
void test_time_left_never_grows() {
  for (uint32_t start : {1000U, UINT32_MAX - 300U}) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.i2cTimeoutMs = 10000;
    config.flushTimeoutMs = 0;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    display.fill();
    SSD1315::OperationOptions options = operationOptions(1);
    options.useDeadline = true;
    options.deadlineMs = start + 500;
    TEST_ASSERT_TRUE(display.startFlush(options).ok());
    constexpr struct { int32_t at; uint32_t left; } POLLS[] = {{0, 500}, {499, 1}, {400, 1}, {-200, 1}, {499, 1}, {500, 0}};
    for (const auto& x : POLLS) {
      bus.lastTimeoutMs = 0;
      const SSD1315::Status s = display.pollOperation(start + static_cast<uint32_t>(x.at), 1, 64);
      TEST_ASSERT_EQUAL(x.left == 0 ? SSD1315::Err::TIMEOUT : SSD1315::Err::IN_PROGRESS, s.code);
      TEST_ASSERT_EQUAL_UINT32(x.left, bus.lastTimeoutMs);
    }
    // and with waitFlush()
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    static uint32_t readings, first, longest;
    readings = 0, first = start, longest = 0;
    config.nowMs = [](void*) { constexpr uint32_t AT[] = {0, 499, 400}; return first + AT[std::min<uint32_t>(readings++, 2)]; };
    config.clearOnBegin = false;
    config.i2cWrite = [](uint8_t, const uint8_t*, size_t, uint32_t timeoutMs, void*) {
      if (readings > 2) longest = std::max(longest, timeoutMs);
      return SSD1315::TransportResult::Ok();
    };
    TEST_ASSERT_TRUE(display.begin(config).ok());
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    readings = 0, longest = 0;
    TEST_ASSERT_TRUE(display.waitFlush(start, 500).ok());
    TEST_ASSERT_EQUAL_UINT32(1, longest);
  }
}

/// A clock with a step of 100 ms and a yield of 10 us: no blocking call takes it for a stalled one. A clock that stands still ends.
void test_coarse_clock_is_not_a_stalled_one() {
  static uint32_t microseconds;
  for (bool stands : {false, true}) {
    microseconds = 0;
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.clockStepMs = 100;
    config.nowMs = [](void*) { return microseconds / 100000 * 100; };
    config.cooperativeYield = [](void*) { microseconds += 10; };
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    if (stands) config.cooperativeYield = [](void*) {};
    config.displayOnDelayMs = stands ? 0 : 150;
    bus.nowMs += 1000;  // the clock of the panel model
    TEST_ASSERT_TRUE(display.begin(config).ok());
    (void)sent(bus);
    const SSD1315::Status s = display.scrollContent(true, 0, 7);
    TEST_ASSERT_EQUAL(stands ? SSD1315::Err::TIMEOUT : SSD1315::Err::OK, s.code);
    ASSERT_SENT(bus, "2D 00 00 01 07 00 7F");
    TEST_ASSERT_EQUAL_UINT32(stands ? 1 : 0, display.totalFailures());
    if (stands) continue;
    TEST_ASSERT_TRUE(display.setSleep(true).ok() && display.requestFlush().ok());
    TEST_ASSERT_TRUE(display.waitFlush(microseconds / 100000 * 100).ok());
    TEST_ASSERT_TRUE(display.setSleep(false).ok());
    TEST_ASSERT_TRUE(display.waitFlush(microseconds / 100000 * 100).ok());  // the guard of the wake
    TEST_ASSERT_EQUAL(SSD1315::PanelPowerState::ON, display.panelPowerState());
  }
}

// ---------------------------------------------------------------- scrolling
void test_scroll_with_every_setting() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  (void)sent(bus);
  SSD1315::ScrollSetup s;
  s.startPage = 2;
  s.endPage = 5;
  s.speed = SSD1315::ScrollSpeed::FRAMES_2;
  s.startColumn = 8;
  s.endColumn = 120;
  TEST_ASSERT_TRUE(display.startScroll(s).ok());
  ASSERT_SENT(bus, "2E 26 00 02 07 05 08 78 2F");
  const auto again = [&](const char* setup) {  // a rewrite of the whole frame comes before the setup
    TEST_ASSERT_TRUE(display.startScroll(s).ok());
    const std::string all = sent(bus);
    TEST_ASSERT_EQUAL_STRING(setup, all.substr(all.rfind("40*64") + 6).c_str());
  };
  s.left = true;
  again("27 00 02 07 05 08 78 2F");
  s.verticalOffset = 3;
  again("2A 01 02 07 05 03 08 78 2F");
  s.left = false;
  again("29 01 02 07 05 03 08 78 2F");
  s.horizontal = false;  // only vertical
  again("29 00 02 07 05 03 08 78 2F");
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  TEST_ASSERT_EQUAL_STRING("", bus.panel.forbidden.c_str());
  // The cooperative form
  TEST_ASSERT_TRUE(display.startScrollOperation(operationOptions(7), s).ok());
  TEST_ASSERT_EQUAL(SSD1315::OperationKind::VERTICAL_SCROLL, display.getOperationProgress().kind);
  while (display.pollOperation(bus.nowMs, 1, 64).inProgress()) bus.nowMs++;
  SSD1315::OperationResult result;
  takeSuccessfulOperation(display, result);
  (void)sent(bus);

  // Limits
  const auto refused = [&](void (*change)(SSD1315::ScrollSetup&)) {
    SSD1315::ScrollSetup bad;
    change(bad);
    ASSERT_CODE(INVALID_CONFIG, display.startScroll(bad));
    ASSERT_CODE(INVALID_CONFIG, display.startScrollOperation(operationOptions(8), bad));
  };
  refused([](SSD1315::ScrollSetup& b) { b.horizontal = false; });
  refused([](SSD1315::ScrollSetup& b) { b.startPage = 1; });
  refused([](SSD1315::ScrollSetup& b) { b.endPage = 8; });
  refused([](SSD1315::ScrollSetup& b) { b.startColumn = 10, b.endColumn = 9; });
  refused([](SSD1315::ScrollSetup& b) { b.endColumn = 128; });
  refused([](SSD1315::ScrollSetup& b) { b.verticalOffset = 64; });
  refused([](SSD1315::ScrollSetup& b) { b.speed = static_cast<SSD1315::ScrollSpeed>(8); });
  ASSERT_SENT(bus, "");
  TEST_ASSERT_TRUE(display.getSettings().scrollActive);
  SSD1315::Config config = panelConfig(bus);
  config.maxWriteBytes = 8;  // enough for the horizontal setup only
  TEST_ASSERT_TRUE(display.begin(config).ok());
  TEST_ASSERT_TRUE(display.startScroll(SSD1315::ScrollSetup{}).ok());
  ASSERT_CODE(BUFFER_OVERFLOW, display.startScrollOperation(operationOptions(9), s));
}

void test_scroll_on_a_panel_with_fewer_columns() {
  PanelBus bus;
  SSD1315::Config config = panelConfig(bus);
  config.width = 72;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  (void)sent(bus);
  SSD1315::ScrollSetup s;
  ASSERT_CODE(UNSUPPORTED, display.startScroll(s));
  s.endColumn = 72;
  ASSERT_CODE(UNSUPPORTED, display.startScroll(s));
  s.startColumn = s.endColumn = 71;
  TEST_ASSERT_TRUE(display.startScroll(s).ok());
  ASSERT_SENT(bus, "2E 26 00 00 06 00 47 47 2F");
}

void test_content_scroll_moves_panel_and_framebuffer() {
  for (bool flipX : {false, true}) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.flipX = flipX;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    display.drawText(8, 16, "Solomon Systech");
    display.drawText(8, 40, "Have a nice day");
    display.drawVLine(120, 30, 9);
    flushAll(display, bus);
    uint8_t before[1024];
    std::memcpy(before, display.getBuffer(), sizeof(before));
    (void)sent(bus);
    const uint32_t start = bus.nowMs;
    TEST_ASSERT_TRUE(display.scrollContent(true, 2, 5, 8, 120).ok());  // AP table 1-7
    ASSERT_SENT(bus, "2D 00 02 01 05 08 78");
    TEST_ASSERT_TRUE(bus.nowMs - start >= 23 && bus.nowMs - start <= 26);
    for (int page = 0; page < 8; ++page) {
      for (int x = 0; x < 128; ++x) {
        const bool moves = page >= 2 && page <= 5 && x >= 8 && x <= 120;
        TEST_ASSERT_EQUAL_HEX8(!moves ? before[page * 128 + x] : x == 120 ? 0 : before[page * 128 + x + 1], display.getBuffer()[page * 128 + x]);
      }
    }
    TEST_ASSERT_EQUAL_HEX8(0x3C, display.getSettings().dirtyPages);
    display.drawVLine(120, 16, 32);
    flushAll(display, bus);
    if (!flipX) {
      ASSERT_SENT(bus, "21 78 78 22 02 02 40*1 21 78 78 22 03 03 40*1 21 78 78 22 04 04 40*1 21 78 78 22 05 05 40*1");
    } else {  // the whole pages
      ASSERT_SENT(bus, "21 00 7F 22 02 02 40*64 40*64 21 00 7F 22 03 03 40*64 40*64 21 00 7F 22 04 04 40*64 40*64 21 00 7F 22 05 05 40*64 40*64");
      TEST_ASSERT_TRUE(display.scrollContent(false, 6, 7, 0, 9).ok());  // the other direction
      flushAll(display, bus);
      ASSERT_SENT(bus, "2C 00 06 01 07 00 09 21 00 7F 22 06 06 40*64 40*64 21 00 7F 22 07 07 40*64 40*64");
    }
    // Older changes move too, and back again the last column of the window is lost
    (void)sent(bus);
    display.drawHLine(3, 20, 60);
    TEST_ASSERT_TRUE(display.scrollContent(false, 2, 2).ok());
    ASSERT_SENT(bus, "2C 00 02 01 02 00 7F");
    TEST_ASSERT_FALSE(display.getPixel(3, 20));
    TEST_ASSERT_TRUE(display.getPixel(4, 20) && display.getPixel(63, 20) && !display.getPixel(0, 16));
    flushAll(display, bus);
    TEST_ASSERT_TRUE(display.getSettings().gddramSynchronized);
    TEST_ASSERT_EQUAL_UINT32(flipX ? 3 : 2, bus.panel.contentScrolls);
  }
}

void test_content_scroll_waits_for_two_frames() {
  // divide, oscillator, phase 1, phase 2, height, shortest wait with 620 kHz (310 kHz below the code 8) and one clock step
  constexpr struct { uint8_t divide, oscillator, phase1, phase2, height; uint32_t needed; } ROWS[] = {
      {1, 8, 2, 2, 64, 24}, {1, 15, 2, 2, 64, 24}, {1, 7, 2, 2, 64, 46}, {1, 0, 2, 2, 64, 46}, {1, 8, 15, 15, 64, 34}, {16, 8, 2, 2, 64, 355}, {1, 8, 1, 2, 16, 7}, {16, 0, 15, 15, 64, 1052}};
  for (const auto& x : ROWS) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.clockDivide = x.divide;
    config.oscFrequency = x.oscillator;
    config.prechargePhase1 = x.phase1;
    config.prechargePhase2 = x.phase2;
    config.height = x.height;
    config.pageBufferPages = x.height / 8;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    bus.commands.clear();
    TEST_ASSERT_TRUE(display.startContentScrollOperation(operationOptions(1), true, 0, 1).ok());
    TEST_ASSERT_TRUE(display.pollOperation(5000, 0).inProgress());
    ASSERT_SENT(bus, "");
    TEST_ASSERT_TRUE(display.pollOperation(5000, 8).inProgress());
    ASSERT_SENT(bus, "2D 00 00 01 01 00 7F");
    TEST_ASSERT_EQUAL(SSD1315::OperationPhase::CONTENT_SCROLL_DELAY, display.getOperationProgress().phase);
    TEST_ASSERT_EQUAL(SSD1315::EffectState::PARTIAL, display.getOperationProgress().effect);
    TEST_ASSERT_TRUE(display.pollOperation(6000, 8).inProgress());  // the first time after the transfer
    TEST_ASSERT_TRUE(display.pollOperation(6000 + x.needed - 1, 8).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(6000 + x.needed, 8).ok());
    SSD1315::OperationResult result;
    takeSuccessfulOperation(display, result);
    TEST_ASSERT_EQUAL(SSD1315::EffectState::CONFIRMED, result.effect);
    TEST_ASSERT_EQUAL_UINT16(1, result.transactionCount);
    ASSERT_SENT(bus, "");
  }
}

void test_wait_after_a_content_scroll_survives_cancel_and_begin() {
  for (int kind = 0; kind < 5; ++kind) {
    PanelBus bus;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
    display.drawText(0, 0, "abc");
    flushAll(display, bus);
    TEST_ASSERT_TRUE(display.startContentScrollOperation(operationOptions(1), true, 0, 7).ok());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1).inProgress());
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    SSD1315::OperationResult result;
    TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
    TEST_ASSERT_EQUAL(SSD1315::OperationState::CANCELLED, result.state);
    TEST_ASSERT_FALSE(display.controlStateDirty());  // the panel has moved, and so has the framebuffer
    TEST_ASSERT_TRUE(display.setContrast(1).ok());    // needs no wait
    bool ok = false;
    switch (kind) {
      case 0: ok = display.requestFlush().ok() && display.waitFlush(bus.nowMs).ok(); break;
      case 1: ok = display.recover().ok(); break;
      case 2: ok = display.begin(panelConfig(bus)).ok(); break;
      case 3:
        display.detach();
        ok = display.begin(panelConfig(bus)).ok();
        break;
      default: ok = display.scrollContent(true, 0, 7).ok() && display.requestFlush().ok() && display.waitFlush(bus.nowMs).ok();
    }
    TEST_ASSERT_TRUE(ok);
    assertPicture(display, bus);  // and nothing that is forbidden
  }
}

/// Without a clock nobody can say when the wait is over, so a blocking call that writes the GDDRAM is refused and changes nothing.
void test_no_blocking_write_without_a_clock_after_a_content_scroll() {
  for (uint32_t at : {60000U, 60001U, 5U, UINT32_MAX - 5U}) {
    for (bool detached : {false, true}) {
      PanelBus bus;
      SSD1315::Config config = panelConfig(bus);
      config.nowMs = nullptr;
      SSD1315::SSD1315 display;
      TEST_ASSERT_TRUE(display.begin(config).ok());
      TEST_ASSERT_TRUE(display.recover().ok());  // no wait, no clock: as before
      bus.nowMs = at;
      TEST_ASSERT_TRUE(display.startContentScrollOperation(operationOptions(1), true, 0, 7).ok());
      TEST_ASSERT_TRUE(display.pollOperation(at, 1).inProgress());
      TEST_ASSERT_TRUE(display.pollOperation(at, 1).inProgress());
      TEST_ASSERT_TRUE(display.cancelOperation().ok());
      SSD1315::OperationResult result;
      TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
      (void)sent(bus);
      if (detached) {
        display.detach();
        ASSERT_CODE(INVALID_CONFIG, display.begin(config));
        ASSERT_CODE(NOT_INITIALIZED, display.recover());  // the refusal has bound nothing
        TEST_ASSERT_TRUE(display.attach(config).ok());
        ASSERT_CODE(INVALID_CONFIG, display.recover());
      } else {
        ASSERT_CODE(INVALID_CONFIG, display.recover());
        ASSERT_CODE(INVALID_CONFIG, display.begin(config));
      }
      ASSERT_SENT(bus, "");
      if (!detached) {  // a scroll without a rewrite needs no wait, one with a rewrite does
        TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
        (void)sent(bus);
        ASSERT_CODE(INVALID_CONFIG, display.startHorizontalScroll(true, 0, 7));
        ASSERT_CODE(INVALID_CONFIG, display.startVerticalScroll(true, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 1));
        ASSERT_CODE(INVALID_CONFIG, display.startScroll(SSD1315::ScrollSetup{}));
        ASSERT_SENT(bus, "");
      }
      // The same work with the time of the caller
      TEST_ASSERT_TRUE(display.startResync(operationOptions(2)).ok());
      while (display.pollOperation(bus.nowMs, 8).inProgress()) ++bus.nowMs;
      takeSuccessfulOperation(display, result);
      assertPicture(display, bus);
      TEST_ASSERT_TRUE(display.recover().ok());
    }
  }
}

/// The wait has begun with a clock of 100 ms, which could show 1000 at 1099. A new binding with a finer clock begins it again.
void test_wait_after_a_content_scroll_with_another_clock() {
  for (uint32_t coarse : {100U, 10U, 1U}) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.clockStepMs = coarse;
    SSD1315::SSD1315 display;
    TEST_ASSERT_TRUE(display.begin(config).ok());
    bus.nowMs = 1000 + coarse - 1;  // the coarse clock shows 1000
    TEST_ASSERT_TRUE(display.startContentScrollOperation(operationOptions(1), true, 0, 7).ok());
    TEST_ASSERT_TRUE(display.pollOperation(1000, 1).inProgress());
    TEST_ASSERT_TRUE(display.pollOperation(1000, 1).inProgress());
    TEST_ASSERT_TRUE(display.cancelOperation().ok());
    bus.nowMs += 1;
    config.clockStepMs = coarse == 1 ? 100 : 1;
    config.clearOnBegin = false;
    TEST_ASSERT_TRUE((display.detach(), display.begin(config)).ok());
    TEST_ASSERT_TRUE(display.requestFlush().ok());
    TEST_ASSERT_TRUE(display.waitFlush(bus.nowMs).ok());
    assertPicture(display, bus);
  }
}

void test_content_scroll_needs_the_rewrite_after_a_stop() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  TEST_ASSERT_TRUE(display.begin(panelConfig(bus)).ok());
  display.drawText(0, 0, "abc");
  flushAll(display, bus);
  TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  (void)sent(bus);
  const auto refused = [&] {
    ASSERT_CODE(STATE_ERROR, display.scrollContent(true, 0, 7));
    ASSERT_CODE(STATE_ERROR, display.startContentScrollOperation(operationOptions(1), true, 0, 7));
    TEST_ASSERT_EQUAL_size_t(std::string::npos, sent(bus).find("2D"));
  };
  refused();
  TEST_ASSERT_TRUE(display.startFlush(operationOptions(2)).ok());
  for (int poll = 0; poll < 20; ++poll) TEST_ASSERT_TRUE(display.pollOperation(bus.nowMs, 1, 64).inProgress());
  TEST_ASSERT_TRUE(display.cancelOperation().ok());  // only a part of the frame
  SSD1315::OperationResult result;
  TEST_ASSERT_TRUE(display.takeOperationResult(result).ok());
  refused();
  display.clearDirty();
  refused();
  display.markAllDirty();
  flushAll(display, bus);
  TEST_ASSERT_TRUE(display.scrollContent(true, 0, 7).ok());
  flushAll(display, bus);
}

void test_content_scroll_refusals_and_failures() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  ASSERT_CODE(NOT_INITIALIZED, display.scrollContent(true, 0, 0));
  SSD1315::Config config = panelConfig(bus);
  config.clearOnBegin = false;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  ASSERT_CODE(PANEL_NOT_READY, display.scrollContent(true, 0, 0));  // no frames while the panel is off
  flushAll(display, bus);
  TEST_ASSERT_TRUE(display.setSleep(false).ok());
  display.tick(bus.nowMs);
  display.fillCheckerboard(3);
  flushAll(display, bus);
  uint8_t before[1024];
  std::memcpy(before, display.getBuffer(), sizeof(before));
  (void)sent(bus);
  ASSERT_CODE(INVALID_CONFIG, display.scrollContent(true, 1, 0));
  ASSERT_CODE(INVALID_CONFIG, display.scrollContent(true, 0, 8));
  ASSERT_CODE(INVALID_CONFIG, display.scrollContent(true, 0, 0, 5, 5));  // must be larger, AP p.12 note 2
  ASSERT_CODE(INVALID_CONFIG, display.scrollContent(true, 0, 0, 0, 128));
  ASSERT_SENT(bus, "");
  TEST_ASSERT_FALSE(display.isDirty());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(before, display.getBuffer(), sizeof(before));
  TEST_ASSERT_TRUE(display.startHorizontalScroll(true, 0, 7).ok());
  ASSERT_CODE(STATE_ERROR, display.scrollContent(true, 0, 0));
  TEST_ASSERT_TRUE(display.stopScroll().ok());
  flushAll(display, bus);
  // The transfer fails before or after the panel has taken it: nothing moves here, and a resync brings both together
  for (bool after : {false, true}) {
    bus.failAt = bus.calls + 1;
    bus.failsAfterEffect = after;
    const SSD1315::Status failed = display.scrollContent(true, 0, 7);
    TEST_ASSERT_EQUAL(after ? SSD1315::Err::I2C_TIMEOUT : SSD1315::Err::I2C_NACK_ADDR, failed.code);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(before, display.getBuffer(), sizeof(before));
    TEST_ASSERT_TRUE(display.controlStateDirty());
    TEST_ASSERT_EQUAL(!after, display.getSettings().gddramSynchronized);
    ASSERT_CODE(CONTROL_STATE_UNKNOWN, display.scrollContent(true, 0, 7));
    TEST_ASSERT_TRUE(display.recover().ok());
    assertPicture(display, bus);
  }
  config = panelConfig(bus);
  config.maxWriteBytes = 7;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  ASSERT_CODE(BUFFER_OVERFLOW, display.scrollContent(true, 0, 0));
  config = panelConfig(bus);
  config.pageBufferPages = 4;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  ASSERT_CODE(UNSUPPORTED, display.scrollContent(true, 0, 0));
  config = panelConfig(bus);
  config.nowMs = nullptr;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  ASSERT_CODE(INVALID_CONFIG, display.scrollContent(true, 0, 0));
  TEST_ASSERT_EQUAL_STRING("", bus.panel.forbidden.c_str());
}

// ---------------------------------------------------------------- two panels, and everything at random
void test_two_panels_do_not_touch_each_other() {
  PanelBus one, two;
  two.panel.address = 0x3D;
  SSD1315::SSD1315 a, b;
  TEST_ASSERT_TRUE(a.begin(panelConfig(one)).ok());
  TEST_ASSERT_TRUE(b.begin(panelConfig(two)).ok());
  a.fillCheckerboard(1);
  b.fillVerticalStripes(3);
  TEST_ASSERT_TRUE(a.startFlush(operationOptions(1)).ok());
  TEST_ASSERT_TRUE(b.startFlush(operationOptions(1)).ok());
  two.failAt = two.calls + 7;
  two.failsAfterEffect = true;
  for (int poll = 0; poll < 100; ++poll) {  // in alternation
    (void)a.pollOperation(one.nowMs, 1, 64);
    (void)b.pollOperation(two.nowMs, 1, 64);
  }
  SSD1315::OperationResult ra, rb;
  takeSuccessfulOperation(a, ra);
  TEST_ASSERT_TRUE(b.takeOperationResult(rb).ok());
  ASSERT_CODE(I2C_TIMEOUT, rb.status);
  TEST_ASSERT_EQUAL_UINT16(7, rb.transactionCount);
  TEST_ASSERT_EQUAL_UINT32(0, a.totalFailures());
  TEST_ASSERT_EQUAL_UINT32(1, b.totalFailures());
  TEST_ASSERT_TRUE(a.lastError().ok() && a.state() == SSD1315::DriverState::READY);
  TEST_ASSERT_EQUAL(SSD1315::DriverState::DEGRADED, b.state());
  TEST_ASSERT_TRUE(!a.isDirty() && b.isDirty());
  assertPicture(a, one);
  flushAll(b, two);
  TEST_ASSERT_TRUE(b.setInvert(true).ok() && b.setContrast(9).ok() && b.setSleep(true).ok());
  TEST_ASSERT_TRUE(!one.panel.inverse && one.panel.contrast == 0x7F && one.panel.isOn);
  TEST_ASSERT_TRUE(!a.getSettings().invert && a.getSettings().contrast == 0x7F && !a.isSleeping());
  TEST_ASSERT_TRUE(b.getSettings().totalSuccess > a.getSettings().totalSuccess);
}

// ---------------------------------------------------------------- a command that came only in part
/// A bus error or a restart of the host can cut each transfer after each byte, and the panel may then wait for the rest over the Stop.
/// The next command must not get lost in there: after its OK the panel is what the driver says, and off is off.
void test_no_command_gets_lost_in_a_cut_one() {
  using Call = SSD1315::Status (*)(SSD1315::SSD1315&, PanelBus&);
  constexpr Call CUT[] = {
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setContrast(9); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setInvert(true); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setZoom(true); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setFadeMode(SSD1315::FadeMode::BLINK, 2); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setVerticalScrollArea(8, 16); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.startHorizontalScroll(true, 0, 7); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.startVerticalScroll(false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5, 1); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.scrollContent(true, 0, 7); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.sendCommand2(0x81, 0xFF); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setSleep(true); },
      [](SSD1315::SSD1315& d, PanelBus& bus) { return d.fillRect(3, 3, 9, 20, true), d.requestFlush(), d.waitFlush(bus.nowMs); },
      [](SSD1315::SSD1315& d, PanelBus& bus) { return d.startShutdown(operationOptions(9)), d.pollOperation(bus.nowMs, 8); },
      [](SSD1315::SSD1315& d, PanelBus& bus) { return d.begin(panelConfig(bus)); }};
  constexpr Call NEXT[] = {
      [](SSD1315::SSD1315& d, PanelBus&) { return d.recover(); },
      [](SSD1315::SSD1315& d, PanelBus& bus) { return d.begin(d.isAttached() ? d.getConfig() : panelConfig(bus)); },
      [](SSD1315::SSD1315& d, PanelBus& bus) { return d.fillRect(3, 3, 9, 20, true), d.requestFlush(), d.waitFlush(bus.nowMs); },
      [](SSD1315::SSD1315& d, PanelBus&) { return d.setContrast(77); },
      [](SSD1315::SSD1315& d, PanelBus& bus) {
        const SSD1315::Status st = d.setSleep(true);
        TEST_ASSERT_TRUE(!st.ok() || !bus.panel.isOn);
        return st;
      },
      [](SSD1315::SSD1315& d, PanelBus& bus) {
        const SSD1315::Status started = d.startShutdown(operationOptions(10)), st = started.ok() ? d.pollOperation(bus.nowMs, 8) : started;
        TEST_ASSERT_TRUE(!st.ok() || (!bus.panel.isOn && bus.panel.pump == 0x10));
        return st;
      }};
  uint32_t runs = 0, oks = 0;
  for (const uint16_t capacity : {129, 12, 4}) {  // the seven NOP fit before all commands, before the short ones, or nowhere
    for (const Call cut : CUT) {
      for (const Call next : NEXT) {
        bool isOver = false;
        for (uint32_t transfer = 1; !isOver && transfer < 60; ++transfer) {
          size_t size = 0;
          for (size_t bytes = 1; bytes == 1 || bytes <= size; bytes += size > 10 ? 64 : 1) {
            PanelBus bus;
            SSD1315::SSD1315 before, after;
            SSD1315::Config config = panelConfig(bus);
            config.maxWriteBytes = capacity;
            TEST_ASSERT_TRUE(before.begin(config).ok());
            bus.failAt = bus.calls + transfer, bus.failsAfterEffect = true, bus.cutAfter = bytes;
            const bool hasFailed = !cut(before, bus).ok();
            isOver = bus.calls < bus.failAt;
            if (isOver || !hasFailed) break;
            size = bus.lastSize;
            SSD1315::OperationResult result;
            (void)before.takeOperationResult(result);
            assertKnown(before, bus);
            // The host forgets everything. Of a content scroll that ends only now, and of its wait, a new driver cannot know.
            const bool isRestart = runs++ % 2 != 0 && cut != CUT[7];
            SSD1315::SSD1315& display = isRestart ? after : before;
            if (next(display, bus).ok()) ++oks;
            assertKnown(display, bus);
          }
        }
      }
    }
  }
  TEST_ASSERT_TRUE(runs > 4000 && oks > 2000);
}

/// Where the NOP bytes need transfers of their own: a failed one is the result, and the command stays here.
void test_nop_bytes_in_their_own_transfers() {
  PanelBus bus;
  SSD1315::SSD1315 display;
  SSD1315::Config config = panelConfig(bus);
  config.maxWriteBytes = 4;
  TEST_ASSERT_TRUE(display.begin(config).ok());
  for (uint32_t nop : {1, 2, 3}) {
    TEST_ASSERT_TRUE(display.recover().ok());
    (void)sent(bus);
    bus.failAt = bus.calls + 1, bus.failsAfterEffect = true, bus.cutAfter = 2;
    ASSERT_CODE(I2C_TIMEOUT, display.setContrast(9));
    bus.failAt = bus.calls + nop, bus.failsAfterEffect = false;
    ASSERT_CODE(I2C_NACK_ADDR, display.setContrast(8));
    ASSERT_SENT(bus, nop == 1 ? "81" : nop == 2 ? "81 E3 E3 E3" : "81 E3 E3 E3 E3 E3 E3");
  }
  const uint32_t calls = bus.calls;
  TEST_ASSERT_TRUE(display.setContrast(7).ok());
  ASSERT_SENT(bus, "E3 E3 E3 E3 E3 E3 E3 81 07");
  TEST_ASSERT_EQUAL_UINT32(calls + 4, bus.calls);
  // Nothing in the normal way, and nothing after an address NACK: there the panel got no byte
  TEST_ASSERT_TRUE(display.setContrast(6).ok());
  bus.failAt = bus.calls + 1;
  ASSERT_CODE(I2C_NACK_ADDR, display.setContrast(5));
  TEST_ASSERT_TRUE(display.setContrast(4).ok());
  ASSERT_SENT(bus, "81 06 81 04");
}

/// Random calls, each transfer can fail. The panel never sees what the data sheet forbids, every call ends, and when the driver says
/// "synchronized", the panel holds the picture and the settings of the driver.
void test_random_calls_and_faults_keep_the_model_true() {
  uint32_t seed = 1;
  const auto random = [&seed](uint32_t count) { return (seed = seed * 1664525u + 1013904223u) >> 8 & 0xFFFFFFu ? (seed >> 8) % count : 0u; };
  for (uint8_t width : {128, 72}) {
    PanelBus bus;
    SSD1315::Config config = panelConfig(bus);
    config.width = width;
    config.displayOnDelayMs = 20;
    SSD1315::SSD1315 d;
    TEST_ASSERT_TRUE(d.begin(config).ok());
    uint32_t synchronized = 0, moved = 0, request = 0;
    for (int call = 0; call < 20000; ++call) {
      bus.transferMs = random(3);
      bus.failAt = random(12) == 0 ? bus.calls + 1 + random(40) : 0;
      bus.failsAfterEffect = random(2);
      bus.cutAfter = random(9);
      const uint8_t page = static_cast<uint8_t>(random(8)), end = static_cast<uint8_t>(page + random(8u - page));
      const uint8_t column = static_cast<uint8_t>(random(width)), last = static_cast<uint8_t>(column + random(width - column));
      SSD1315::OperationOptions options = operationOptions(++request);
      options.useDeadline = random(8) == 0;
      options.deadlineMs = bus.nowMs + random(60);
      switch (random(28)) {
        case 0: case 1: d.fillRect(static_cast<int16_t>(column), static_cast<int16_t>(page * 8), 9, 11, random(2)); break;
        case 2: d.drawCircle(static_cast<int16_t>(column), static_cast<int16_t>(random(64)), static_cast<int16_t>(random(40))); break;
        case 3: d.drawText(static_cast<int16_t>(column), static_cast<int16_t>(random(64)), "SSD1315"); break;
        case 4: case 5: case 6: (void)d.requestFlush(); break;
        case 7: (void)d.requestFlushRect(column, static_cast<int16_t>(page * 8), 20, 20); break;
        case 8: (void)d.waitFlush(bus.nowMs, random(3) * 20); break;
        case 9: (void)d.startFlush(options); break;
        case 10: (void)d.startResync(options); break;
        case 11: (void)d.startContentScrollOperation(options, random(2), page, end, column, last); break;
        case 12: (void)d.scrollContent(random(2), page, end, column, last); break;
        case 13: {
          SSD1315::ScrollSetup s;
          s.horizontal = random(2), s.left = random(2), s.startPage = page, s.endPage = end, s.startColumn = column, s.endColumn = last;
          s.verticalOffset = static_cast<uint8_t>(random(3));
          (void)(random(2) ? d.startScroll(s) : d.startScrollOperation(options, s));
          break;
        }
        case 14: (void)d.stopScroll(); break;
        case 15: (void)d.setSleep(random(2)); break;
        case 16: (void)d.startSleep(options); break;
        case 17: (void)d.startWake(options); break;
        case 18: (void)(random(3) == 0 ? d.setAllPixelsOn(random(2)) : random(2) ? d.setInvert(random(2)) : d.setContrast(static_cast<uint8_t>(1 + random(255)))); break;
        case 19: (void)(random(2) ? d.setFlipX(random(2)) : d.setFlipY(random(2))); break;
        case 20: if (random(4) == 0) (void)d.recover(); break;
        case 21: if (random(4) == 0) (void)d.cancelOperation(); break;
        case 22: if (random(8) == 0) d.clearDirty(); break;
        case 23: if (random(8) == 0) d.invalidatePanelState(); break;
        case 24: if (random(8) == 0) (void)d.begin(config); break;
        case 25: (void)d.setZoom(random(2)); break;
        case 26: (void)d.setFadeMode(random(2) ? SSD1315::FadeMode::BLINK : SSD1315::FadeMode::OFF, static_cast<uint8_t>(random(16))); break;
        default: (void)d.setVerticalScrollArea(static_cast<uint8_t>(random(8)), static_cast<uint8_t>(1 + random(56)));
      }
      for (uint32_t polls = random(60); polls > 0; --polls) {
        bus.nowMs += random(2);
        (void)(random(2) ? d.pollOperation(bus.nowMs, static_cast<uint8_t>(random(9)), 64) : (d.tick(bus.nowMs), SSD1315::Status::Ok()));
      }
      SSD1315::OperationResult result;
      (void)d.takeOperationResult(result);
      TEST_ASSERT_TRUE(d.getFlushStatus().currentPage < 8);
      assertKnown(d, bus);
      if (d.getSettings().gddramSynchronized && !d.getSettings().scrollActive) ++synchronized;
      moved = bus.panel.contentScrolls;
      if (random(10) == 0) {  // a way back from everything
        bus.failAt = 0;
        while (d.cancelOperation().ok()) {}
        (void)d.takeOperationResult(result);
        (void)d.waitFlush(bus.nowMs);
        TEST_ASSERT_TRUE(d.recover().ok());
        assertPicture(d, bus);
      }
    }
    TEST_ASSERT_TRUE(synchronized > 2000 && moved > 100);
  }
}

void runPanelTests() {
  RUN_TEST(test_no_command_gets_lost_in_a_cut_one);
  RUN_TEST(test_nop_bytes_in_their_own_transfers);
  RUN_TEST(test_constants_are_those_of_the_data_sheet);
  RUN_TEST(test_every_setting_reaches_the_panel);
  RUN_TEST(test_runtime_commands_as_literal_bytes_and_after_recover);
  RUN_TEST(test_glyph_and_patterns_as_literal_bytes);
  RUN_TEST(test_limits_of_the_settings_and_failed_runtime_commands);
  RUN_TEST(test_drawing_is_the_same_as_pixel_by_pixel);
  RUN_TEST(test_page_buffer_shows_the_same_picture);
  RUN_TEST(test_health_counters);
  RUN_TEST(test_flush_that_ends_without_a_transfer_is_no_transport_failure);
  RUN_TEST(test_refused_flush_request_changes_nothing);
  RUN_TEST(test_flush_off_the_panel_leaves_a_failed_window);
  RUN_TEST(test_edit_after_a_discard_is_no_retry_data);
  RUN_TEST(test_discard_counts_only_for_its_own_flush);
  RUN_TEST(test_empty_flush_that_ends_early_shows_its_error);
  RUN_TEST(test_hidden_ids_do_not_refuse_an_id_of_the_caller);
  RUN_TEST(test_rectangle_outside_of_the_ram_window);
  RUN_TEST(test_why_next_page_returned_false);
  RUN_TEST(test_current_page_is_always_a_page);
  RUN_TEST(test_panel_is_modeled_off_after_the_first_command_of_an_initialization);
  RUN_TEST(test_expired_limits_stay_expired_for_49_days);
  RUN_TEST(test_deadline_at_the_first_poll);
  RUN_TEST(test_waits_in_clock_steps);
  RUN_TEST(test_longest_times_end_with_every_clock_step);
  RUN_TEST(test_time_left_never_grows);
  RUN_TEST(test_coarse_clock_is_not_a_stalled_one);
  RUN_TEST(test_scroll_with_every_setting);
  RUN_TEST(test_scroll_on_a_panel_with_fewer_columns);
  RUN_TEST(test_content_scroll_moves_panel_and_framebuffer);
  RUN_TEST(test_content_scroll_waits_for_two_frames);
  RUN_TEST(test_wait_after_a_content_scroll_survives_cancel_and_begin);
  RUN_TEST(test_no_blocking_write_without_a_clock_after_a_content_scroll);
  RUN_TEST(test_wait_after_a_content_scroll_with_another_clock);
  RUN_TEST(test_content_scroll_needs_the_rewrite_after_a_stop);
  RUN_TEST(test_content_scroll_refusals_and_failures);
  RUN_TEST(test_two_panels_do_not_touch_each_other);
  RUN_TEST(test_random_calls_and_faults_keep_the_model_true);
}
