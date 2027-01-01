#include "Ssd1315Console.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "Ssd1315Bus.h"

using namespace testkit;
namespace ssd = ::SSD1315;  // the driver class has the name of its namespace
using ssd::Err;
using ssd::PanelPowerState;
using ssd::Status;

namespace {

constexpr uint32_t TRANSFER_MS = 50;   // limit of one transfer
constexpr uint32_t END_MS = 5000;      // of one call that waits, such as a start with a whole picture
constexpr uint32_t BRIGHT_MS = 10000;  // then a bright picture goes out, because an OLED ages
constexpr uint32_t OWN_MS = 600000;    // of an operation that only "own poll" moves on
constexpr uint8_t ADDRESSES[] = {0x3C, 0x3D};

Ssd1315Console* app = nullptr;
ssd::SSD1315& oled() { return app->display; }
uint32_t now() { return app->board.port.now(); }

// ---------------------------------------------------------------- names
// BUSY and CANCELLED without DRIVER_ are words of the console and mean its job.
const char* nameOf(Err e) { return e == Err::BUSY ? "DRIVER_BUSY" : e == Err::CANCELLED ? "DRIVER_CANCELLED" : ssd::toString(e); }
constexpr const char* DRIVER_STATES[] = {"UNINIT", "READY", "DEGRADED", "OFFLINE"};
const char* yesNo(bool yes) { return yes ? "yes" : "no"; }
const char* onOff(bool on) { return on ? "on" : "off"; }

Result answer(const Status& s) {
  if (s.ok() || s.inProgress()) return {};
  return {nameOf(s.code), static_cast<int32_t>(s.code), s.detail, s.msg};
}
Result answer(const I2cResult& r, const char* text) {
  if (r.ok()) return {};
  return {r.cause == I2cCause::Nack ? "I2C_NACK_ADDR" : r.cause == I2cCause::Timeout ? "I2C_TIMEOUT" : "I2C_BUS_ERROR", -1, r.raw, text};
}
Status wrong(const char* text) { return Status::Error(Err::INTERNAL_ERROR, text); }
Status needsWholeBuffer() { return oled().isPageBufferMode() ? Status::Error(Err::UNSUPPORTED, "Only with the whole picture in RAM, use init") : Status::Ok(); }

int16_t at(Call& c, size_t place) { return static_cast<int16_t>(c.integer(place)); }
uint8_t byteAt(Call& c, size_t place) { return static_cast<uint8_t>(c.integer(place)); }

// ---------------------------------------------------------------- waiting for the driver
/// The driver calls this again and again while it waits inside of a call.
void onWait(void*) { app->console.wait(1, END_MS); }

ssd::OperationOptions byOwner() {
  ssd::OperationOptions options;
  options.requestId = ++app->requestId;
  return options;
}
uint8_t lastPage() { return static_cast<uint8_t>(app->board.panel.height / 8 - 1); }
uint8_t lastColumn() { return static_cast<uint8_t>(app->board.panel.width - 1); }
/// The whole picture goes up by one row and not to the side.
ssd::ScrollSetup upwards() {
  ssd::ScrollSetup up;
  up.horizontal = false;
  up.endPage = lastPage();
  up.verticalOffset = 1;
  up.endColumn = lastColumn();
  return up;
}
/// Moves the operation to its end and takes its result.
Status run(const Status& started) {
  if (!started.ok()) return started;
  while (oled().pollOperation(now(), 1).inProgress()) onWait(nullptr);
  ssd::OperationResult result;
  const Status s = oled().takeOperationResult(result);
  return s.ok() ? result.status : s;
}
/// Sends what has changed and waits until the panel has it.
Status send() {
  const Status s = oled().requestFlush();
  return s.ok() ? oled().waitFlush(now()) : s;
}
/// Why no picture can go out now. Then the one in RAM does not change either.
Status refusal() {
  const ssd::SettingsSnapshot s = oled().getSettings();
  if (!s.initialized) return Status::Error(Err::NOT_INITIALIZED, "Use init first");
  if (s.controlStateDirty) return Status::Error(Err::CONTROL_STATE_UNKNOWN, "Use recover or init first");
  return s.scrollActive ? Status::Error(Err::STATE_ERROR, "Use scroll stop first") : Status::Ok();
}
/// Draws and sends. A page buffer holds only a part of the picture, so there each part is drawn, and nothing of the old picture stays.
template <class Draw>
Status paint(Draw&& draw) {
  ssd::SSD1315& d = oled();
  Status s = refusal();
  if (!d.isPageBufferMode()) {
    if (s.ok()) s = send();  // what is left
    if (!s.ok()) return s;
    draw(d);
    return send();
  }
  if (s.ok()) s = d.clearDirtyIfIdle();  // what a failed picture has left
  if (s.ok()) s = d.firstPage();
  if (!s.ok()) return s;
  app->painted = {};
  while (s.ok() && d.isPageIterating()) {
    draw(d);
    const size_t size = d.getBufferSize(), rest = size_t{d.totalPages()} * d.getConfig().width - d.currentPageIndex() * size;
    app->painted.add(d.getBuffer(), std::min(size, rest), d.getConfig());
    s = send();
    if (s.ok()) (void)d.nextPage();
  }
  return s;
}
template <class Draw>
Result drawn(Draw&& draw) { return answer(paint(draw)); }

Ssd1315Console::Picture picture() {
  if (oled().isPageBufferMode()) return app->painted;
  Ssd1315Console::Picture all;
  all.add(oled().getBuffer(), oled().getBufferSize(), oled().getConfig());
  return all;
}

// ---------------------------------------------------------------- start, and the end of a bright picture
ssd::Config setup(uint8_t address, uint8_t pages) {
  ssd::Config config = app->board.panel;
  ssd1315_bus::connect(config, app->bus);
  config.i2cAddress = address;
  config.i2cTimeoutMs = TRANSFER_MS;
  config.nowMs = [](void*) { return now(); };
  config.cooperativeYield = onWait;
  config.externalBuffer = app->frame;
  config.externalBufferSizeBytes = sizeof(app->frame);
  config.pageBufferPages = pages;
  return config;
}
uint8_t allPages() { return static_cast<uint8_t>(app->board.panel.height / 8); }

/// The one way in which the console ends a picture by itself: panel off, then its charge pump, in one transfer. It needs no driver, and nothing
/// in it can switch a panel on. The NOP bytes are for a command that came only in part before.
Result darken(uint8_t address) {
  constexpr uint8_t NOP = ssd::cmd::NOP;
  constexpr uint8_t BYTES[] = {ssd::cmd::CTRL_COMMAND, NOP, NOP, NOP, NOP, NOP, NOP, NOP, ssd::cmd::DISPLAY_OFF, ssd::cmd::SET_CHARGE_PUMP, static_cast<uint8_t>(ssd::ChargePumpVoltage::OFF)};
  const I2cResult r = app->bus.transfer(address, BYTES, sizeof(BYTES), nullptr, 0, TRANSFER_MS);
  if (r.ok()) app->panelAt(address) = {}, app->panelAt(address).isOff = true;
  return answer(r, "The panel may still be on");
}
/// Nobody asked for it, so it is told.
void darkenAndTell(uint8_t address, const char* why) {
  const Result r = darken(address);
  Rows& event = app->console.event("dark");
  event.hexValue("addr", address, 2);
  event.value("why", why);
  event.value("result", r.name);
}
/// The driver forgets the panel and waits for init. Until then probe and profile work.
void waitForInit(uint8_t address) {
  oled().end();
  (void)oled().attach(setup(address, allPages()));
}
/// Before the driver goes to this address: a panel at the other one must not stay on alone.
void leaveOther(uint8_t address) {
  const uint8_t other = address ^ 1;
  if (app->panelAt(other).isOn) darkenAndTell(other, "left");
}
bool isUsed(uint8_t address) { return oled().isAttached() && oled().getConfig().i2cAddress == address; }

/// A new start of the driver: settings of the config, empty picture, panel on.
Status restart(const ssd::Config config) {  // a copy, because the driver forgets its own one
  leaveOther(config.i2cAddress);
  oled().end();  // also ends an operation that still runs
  Status s = oled().begin(config);
  if (s.ok() && oled().isPageBufferMode()) {  // the driver leaves the panel off until the whole picture was sent
    s = paint([](ssd::SSD1315&) {});
    if (s.ok() && app->console.wait(0, END_MS)) s = run(oled().startWake(byOwner()));  // not after "cancel"
  }
  return s;
}

/// Shows a panel with these settings more than half of its pixels?
bool isBright(const ssd::SettingsSnapshot& s) {
  const Ssd1315Console::Picture p = picture();
  const uint32_t all = uint32_t{s.width} * s.height, lit = s.zoom ? 2 * p.upper : p.lit;
  return s.allPixelsOn || (s.invert ? all - lit : lit) * 2 > all;
}
/// What the panel of the driver shows now. A bright one counts as bright until the driver is sure that it is darker, because the darker picture or
/// command can have been lost.
void look(const ssd::SettingsSnapshot& s) {
  Ssd1315Console::Panel& panel = app->panelAt(s.i2cAddress);
  const bool isOff = s.panelPowerState == PanelPowerState::OFF;
  if (s.initialized && !isOff && isBright(s)) {
    if (!panel.isBright) panel.brightSince = now();
    panel.isBright = true;
  } else if (isOff || (s.initialized && !s.controlStateDirty && s.gddramSynchronized)) {
    panel.isBright = false;
  }
}
/// Ends each picture that was bright for BRIGHT_MS. False if it was the one of the driver, which then waits for init.
bool watch() {
  if (oled().isAttached()) look(oled().getSettings());
  bool isGood = true;
  for (const uint8_t address : ADDRESSES) {
    Ssd1315Console::Panel& panel = app->panelAt(address);
    if (!panel.isBright || now() - panel.brightSince < BRIGHT_MS) continue;
    darkenAndTell(address, "bright");
    panel.brightSince = now();  // the next try, if the panel did not hear it
    if (!isUsed(address)) continue;
    waitForInit(address);
    isGood = false;
  }
  return isGood;
}
Result tooLong() { return {nameOf(Err::CANCELLED), static_cast<int32_t>(Err::CANCELLED), 0, "The picture was bright for too long, use init"}; }
/// The answer to a setting can be lost after the panel has taken it. So it may be bright then.
Status shown(const Status& s, bool ssd::SettingsSnapshot::*setting, bool value) {
  ssd::SettingsSnapshot wanted = oled().getSettings();
  wanted.*setting = value;
  if (!s.ok() && wanted.controlStateDirty) look(wanted);
  return s;
}

// ---------------------------------------------------------------- state
/// After "off" the driver knows nothing, but the console does.
const char* powerOf(const ssd::SettingsSnapshot& s) { return ssd::toString(!s.initialized && s.attached && app->panelAt(s.i2cAddress).isOff ? PanelPowerState::OFF : s.panelPowerState); }

Result showState(Call& c) {
  const ssd::SettingsSnapshot s = oled().getSettings();
  c.value("state", DRIVER_STATES[static_cast<size_t>(s.state)]);
  c.value("power", powerOf(s), named("panel"));
  c.value("control", oled().controlStateDirty() || !s.initialized ? "unknown" : "known", named("settings of the panel"));
  c.value("synced", yesNo(s.gddramSynchronized), named("picture sent"));
  bool isBright = false;
  uint32_t since = 0;
  for (const uint8_t address : ADDRESSES) {
    const Ssd1315Console::Panel& panel = app->panelAt(address);
    if (panel.isBright) isBright = true, since = std::max(since, now() - panel.brightSince);
  }
  c.value("bright", yesNo(isBright));
  if (isBright) c.value("dark_in_ms", BRIGHT_MS - std::min(BRIGHT_MS, since), named("goes out in", 0, "ms"));
  return {};
}
/// What the driver has sent. The chip cannot be read over I2C.
Result settings(Call& c) {
  const ssd::SettingsSnapshot s = oled().getSettings();
  const Ssd1315Console::Picture all = picture();
  c.value("power", powerOf(s), named("panel"));
  c.value("control", s.controlStateDirty || !s.initialized ? "unknown" : "known", named("settings"));
  c.value("contrast", s.contrast);
  c.value("invert", onOff(s.invert));
  c.value("flip_x", onOff(s.flipX));
  c.value("flip_y", onOff(s.flipY));
  c.value("all_on", onOff(s.allPixelsOn));
  c.value("zoom", onOff(s.zoom));
  c.value("fade", s.fade >> 4 == 2 ? "out" : s.fade >> 4 == 3 ? "blink" : "off");
  c.value("fade_step", s.fade & 0x0F);
  c.value("scroll", onOff(s.scrollActive));
  c.value("area_top", s.verticalScrollTop);
  c.value("area_rows", s.verticalScrollRows);
  c.value("pages", s.pageBufferPages, named("pages in RAM"));
  c.value("lit", all.lit, named("pixels on in RAM"));
  c.hexValue("picture", all.crc, 8, named("check sum"));
  c.value("synced", yesNo(s.gddramSynchronized), named("picture sent"));
  return {};
}
/// From BoardConfig.h, and the limits of this console.
Result profile(Call& c) {
  const ssd::Config& p = oled().getConfig();
  c.value("width", p.width);
  c.value("height", p.height);
  c.value("offset", p.displayOffset);
  c.value("start_line", p.startLine);
  c.hexValue("com_pins", static_cast<uint8_t>(p.comPins), 2);
  c.hexValue("pump", static_cast<uint8_t>(p.chargePumpVoltage), 2, named("charge pump"));
  c.hexValue("iref", static_cast<uint8_t>(p.iref), 2, named("reference current"));
  c.hexValue("vcomh", static_cast<uint8_t>(p.vcomh), 2, named("VCOMH"));
  c.value("divide", p.clockDivide, named("clock divider"));
  c.value("oscillator", p.oscFrequency);
  c.value("phase1", p.prechargePhase1, named("pre-charge 1"));
  c.value("phase2", p.prechargePhase2, named("pre-charge 2"));
  c.value("on_delay_ms", p.displayOnDelayMs, named("wait after on", 0, "ms"));
  c.value("transfer_ms", p.i2cTimeoutMs, named("limit of a transfer", 0, "ms"));
  c.value("flush_ms", p.flushTimeoutMs, named("limit of a picture", 0, "ms"));
  c.value("offline_after", p.offlineThreshold, named("offline after failures"));
  return {};
}
Result health(Call& c) {
  const ssd::SSD1315& d = oled();
  c.value("state", DRIVER_STATES[static_cast<size_t>(d.driverState())]);
  c.value("online", yesNo(d.isOnline()));
  c.value("failures", d.consecutiveFailures(), named("failures in a row"));
  c.value("total_failed", d.totalFailures());
  c.value("total_ok", d.totalSuccess());
  c.value("last_ok_ms", d.lastOkMs(), named("last good call at", 0, "ms"));
  c.value("last_error_ms", d.lastErrorMs(), named("last failed call at", 0, "ms"));
  c.value("last_error", nameOf(d.lastError().code));
  c.value("last_detail", d.lastError().detail);
  c.value("control_error", nameOf(d.controlStateError().code), named("error after which the settings are unknown"));
  c.value("control_detail", d.controlStateError().detail);
  return {};
}

// ---------------------------------------------------------------- bus
Result scan(Call& c) {
  c.startJob(60000);
  Result first;
  uint32_t found = 0;
  for (uint8_t address = 0x08; address <= 0x77 && c.keepGoing(); ++address) {
    (void)watch();
    const I2cResult r = app->bus.probe(address, TRANSFER_MS);
    if (r.ok()) c.hexValue("addr", address, 2, plain()), ++found;
    else if (r.cause != I2cCause::Nack && first.ok()) first = answer(r, "The bus does not work");
  }
  if (first.ok()) c.atEnd("found", found);
  return first;
}
Result showAddress(Call& c) {
  c.hexValue("addr", app->selected, 2, named("selected"));
  if (oled().isAttached()) c.hexValue("used", oled().getConfig().i2cAddress, 2);
  else c.value("used", "none");
  return {};
}
Result selectAddress(Call& c) {
  app->selected = c.choice(0) ? 0x3D : 0x3C;
  return showAddress(c);
}
Result showPresence(Call& c, const Result& r, uint8_t address) {
  if (!r.ok()) return r;
  c.hexValue("addr", address, 2, named("answers at"));
  c.value("identity", "none");  // the chip has no number of its own
  return r;
}
Result probe(Call& c) { return showPresence(c, answer(oled().probe()), oled().getConfig().i2cAddress); }
Result probeAddress(Call& c) { return showPresence(c, answer(app->bus.probe(byteAt(c, 0), TRANSFER_MS), "Nobody answers"), byteAt(c, 0)); }
Result freeBus() {
  const I2cReset r = app->bus.reset();
  if (r.ok()) return {};
  return {"I2C_BUS_ERROR", -1, r.driver, r.lines == I2cLines::SdaLow ? "SDA stays low" : r.lines == I2cLines::SclLow ? "SCL stays low" : "The I2C driver did not start"};
}
Result busRecover(Call& c) {
  const Result r = freeBus();
  c.effect(r.ok() ? Effect::Changed : Effect::Unknown);
  return r;
}

// ---------------------------------------------------------------- chip
Result init(Call&) { return answer(restart(setup(app->selected, allPages()))); }
Result initPages(Call& c) { return answer(restart(setup(app->selected, byteAt(c, 0)))); }
/// Each panel that this console has switched on, or the one of the board if there is none.
Result off(Call&) {
  const uint8_t home = app->board.panel.i2cAddress, other = home ^ 1;
  const bool isOtherOn = app->panelAt(other).isOn;
  const Result first = isOtherOn ? darken(other) : Result{};
  const Result last = isOtherOn && !app->panelAt(home).isOn ? first : darken(home);
  waitForInit(isOtherOn && first.ok() ? other : home);
  return first.ok() ? last : first;
}
Result startChip(Call& c) {
  const Result r = freeBus();
  return r.ok() ? init(c) : r;
}
Result recover(Call&) { return answer(oled().recover()); }
Result shutdown(Call&) { return answer(run(oled().startShutdown(byOwner()))); }
Result invalidate(Call&) {
  oled().invalidatePanelState();
  return {};
}
Result raw(Call& c) {
  uint8_t bytes[32];
  const size_t size = c.hex(0, bytes, sizeof(bytes));
  return answer(size == 1   ? oled().sendCommand(bytes[0])
                : size == 2 ? oled().sendCommand2(bytes[0], bytes[1])
                : size == 3 ? oled().sendCommand3(bytes[0], bytes[1], bytes[2])
                            : oled().sendCommandList(bytes, size));
}

// ---------------------------------------------------------------- picture
constexpr size_t TEXT_WIDTH = 21;  // characters of a line

Result clear(Call&) { return drawn([](ssd::SSD1315& d) { d.clear(); }); }
Result fill(Call&) { return drawn([](ssd::SSD1315& d) { d.fill(); }); }
Result pattern(Call& c) {
  return drawn([&](ssd::SSD1315& d) {
    constexpr void (ssd::SSD1315::*FILL[])(uint8_t) = {&ssd::SSD1315::fillCheckerboard, &ssd::SSD1315::fillVerticalStripes, &ssd::SSD1315::fillHorizontalStripes};
    (d.*FILL[c.choice(0)])(byteAt(c, 1));
  });
}
/// Each mirror, shift or wrong order of the rows makes another picture of it.
void drawTestPicture(ssd::SSD1315& d) {
  const int16_t right = static_cast<int16_t>(d.getConfig().width - 1), low = static_cast<int16_t>(d.getConfig().height - 1);
  d.clear();
  d.drawRect(0, 0, static_cast<int16_t>(right + 1), static_cast<int16_t>(low + 1));
  d.drawText(4, 4, "TOP LEFT");
  d.fillCircle(static_cast<int16_t>(right - 10), static_cast<int16_t>(low - 10), 6);
  d.drawLine(0, low, 20, static_cast<int16_t>(low - 20));
}
Result testPicture(Call&) { return drawn(drawTestPicture); }
Result text(Call& c) {
  const std::string_view words = c.word(0);
  return drawn([=](ssd::SSD1315& d) {
    d.clear();
    for (size_t i = 0; i < words.size(); i += TEXT_WIDTH) (void)d.drawTextN(0, static_cast<int16_t>(i / TEXT_WIDTH * 8), words.data() + i, std::min(TEXT_WIDTH, words.size() - i));
  });
}
Result textAt(Call& c) {
  char words[61] = {};
  c.word(2).copy(words, sizeof(words) - 1);
  return drawn([&](ssd::SSD1315& d) { (void)d.drawText(at(c, 0), at(c, 1), words); });
}
Result textWidth(Call& c) {
  c.value("width_px", ssd::SSD1315::getTextWidthN(c.word(0).data(), c.word(0).size()), named("width", 0, "px"));
  return {};
}
Result character(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawChar(at(c, 0), at(c, 1), static_cast<char>(c.integer(2)), c.isOn(3)); }); }
Result line(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawLine(at(c, 0), at(c, 1), at(c, 2), at(c, 3), c.isOn(4)); }); }
Result horizontal(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawHLine(at(c, 0), at(c, 1), at(c, 2), c.isOn(3)); }); }
Result vertical(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawVLine(at(c, 0), at(c, 1), at(c, 2), c.isOn(3)); }); }
Result rectangle(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawRect(at(c, 0), at(c, 1), at(c, 2), at(c, 3), c.isOn(4)); }); }
Result box(Call& c) { return drawn([&](ssd::SSD1315& d) { d.fillRect(at(c, 0), at(c, 1), at(c, 2), at(c, 3), c.isOn(4)); }); }
Result circle(Call& c) { return drawn([&](ssd::SSD1315& d) { d.drawCircle(at(c, 0), at(c, 1), at(c, 2), c.isOn(3)); }); }
Result disc(Call& c) { return drawn([&](ssd::SSD1315& d) { d.fillCircle(at(c, 0), at(c, 1), at(c, 2), c.isOn(3)); }); }
Result setPixel(Call& c) { return drawn([&](ssd::SSD1315& d) { d.setPixel(at(c, 0), at(c, 1), c.isOn(2)); }); }
Result showPixel(Call& c) {
  c.value("pixel", onOff(oled().getPixel(at(c, 0), at(c, 1))));
  return {};
}
Result bitmap(Call& c) {
  uint8_t bytes[64];
  const size_t size = c.hex(4, bytes, sizeof(bytes)), needed = static_cast<size_t>((c.integer(2) + 7) / 8 * c.integer(3));
  if (size < needed) return answer(Status::Error(Err::BUFFER_TOO_SMALL, "Each row needs (w + 7) / 8 bytes", static_cast<int32_t>(needed)));
  return drawn([&](ssd::SSD1315& d) { (void)d.drawBitmap(at(c, 0), at(c, 1), bytes, at(c, 2), at(c, 3), size); });
}
Result showBuffer(Call& c) {
  constexpr uint8_t STEP = 32;
  const uint8_t page = byteAt(c, 0), width = oled().getConfig().width;
  if (page >= oled().getBufferSize() / width) return answer(Status::Error(Err::INVALID_CONFIG, "This page is not in RAM"));
  for (uint8_t x = 0; x < width; x = static_cast<uint8_t>(x + STEP)) {
    c.value("column", x, plain());
    c.bytes("data", oled().getBuffer() + size_t{page} * width + x, std::min<size_t>(STEP, width - x), plain());
    c.row();
  }
  return {};
}
/// Shows what this command has sent. The driver would show its last picture if there was nothing to send.
template <class Send>
Result counted(Call& c, Send&& sendIt) {
  const uint32_t bytes = app->dataBytes, transfers = app->transfers;
  const Status s = sendIt();
  c.value("bytes", app->dataBytes - bytes, named("sent", 0, "bytes"));
  c.value("transfers", app->transfers - transfers);
  return answer(s);
}
Result flush(Call& c) { return counted(c, send); }
Result flushAll(Call& c) {
  const Status s = needsWholeBuffer();
  if (!s.ok()) return answer(s);
  oled().markAllDirty();
  return counted(c, send);
}
Result flushPart(Call& c) {
  return counted(c, [&] {
    Status s = needsWholeBuffer();
    if (s.ok()) s = oled().requestFlushRect(at(c, 0), at(c, 1), at(c, 2), at(c, 3));
    return s.ok() ? oled().waitFlush(now()) : s;
  });
}

// ---------------------------------------------------------------- panel
Result setContrast(Call& c) { return answer(oled().setContrast(byteAt(c, 0))); }
Status invertTo(bool on) { return shown(oled().setInvert(on), &ssd::SettingsSnapshot::invert, on); }
Status allOnTo(bool on) { return shown(oled().setAllPixelsOn(on), &ssd::SettingsSnapshot::allPixelsOn, on); }
Result setInvert(Call& c) { return answer(invertTo(c.isOn(0))); }
/// The picture must go out again. A page buffer does not have it any more, so there somebody must draw it again.
Result sendAgain(Call& c, const Status& s) {
  if (!oled().isPageBufferMode()) return answer(s.ok() ? send() : s);
  if (s.ok()) c.atEnd("draw_again", "yes");
  return answer(s);
}
/// Only bytes that are sent after it are mirrored.
Result setFlipX(Call& c) { return sendAgain(c, oled().setFlipX(c.isOn(0))); }
Result setFlipY(Call& c) { return answer(oled().setFlipY(c.isOn(0))); }
Result setAllOn(Call& c) { return answer(allOnTo(c.isOn(0))); }
Result setZoom(Call& c) { return answer(shown(oled().setZoom(c.isOn(0)), &ssd::SettingsSnapshot::zoom, c.isOn(0))); }
Result fadeOff(Call&) { return answer(oled().setFadeMode(ssd::FadeMode::OFF)); }
Result fade(Call& c) { return answer(oled().setFadeMode(c.choice(0) ? ssd::FadeMode::BLINK : ssd::FadeMode::FADE_OUT, byteAt(c, 1))); }
Result setPower(Call& c) {
  if (!c.isOn(0)) return answer(run(oled().startSleep(byOwner())));
  const Status s = send();  // the driver only shows a picture that it has sent
  const bool isOff = oled().panelPowerState() != PanelPowerState::ON;
  return answer(s.ok() && isOff && app->console.wait(0, END_MS) ? run(oled().startWake(byOwner())) : s);  // not after "cancel"
}
Result scrollSideways(Call& c) { return answer(oled().startHorizontalScroll(c.choice(0) == 0, byteAt(c, 1), byteAt(c, 2), static_cast<ssd::ScrollSpeed>(c.integer(3)))); }
Result scrollBoth(Call& c) { return answer(oled().startVerticalScroll(c.choice(0) == 0, byteAt(c, 1), byteAt(c, 2), static_cast<ssd::ScrollSpeed>(c.integer(3)), byteAt(c, 4))); }
Result scroll(Call& c) {
  ssd::ScrollSetup s;
  s.horizontal = c.choice(0) != 2;
  s.left = c.choice(0) == 0;
  s.startPage = byteAt(c, 1);
  s.endPage = byteAt(c, 2);
  s.speed = static_cast<ssd::ScrollSpeed>(c.integer(3));
  s.verticalOffset = byteAt(c, 4);
  s.startColumn = byteAt(c, 5);
  s.endColumn = byteAt(c, 6);
  return answer(oled().startScroll(s));
}
/// The chip may have changed its memory, so the driver wants the whole picture again.
Result scrollStop(Call& c) { return sendAgain(c, oled().stopScroll()); }
Result setArea(Call& c) { return answer(oled().setVerticalScrollArea(byteAt(c, 0), byteAt(c, 1))); }
Result move(Call& c) {
  const Status s = oled().scrollContent(c.choice(0) == 0, byteAt(c, 1), byteAt(c, 2), byteAt(c, 3), byteAt(c, 4));
  return answer(s.ok() ? send() : s);
}

/// The start, the test picture and then one change, so that a person gets one question for each command.
Result testChange(Call& c) {
  enum { FLIP_X, FLIP_Y, INVERT, DIM, ZOOM, BLINK, WAKE, LEFT, UP, BOTH, MOVE, PARTS };
  ssd::SSD1315& d = oled();
  c.startJob(END_MS);
  if (!c.keepGoing()) return {};
  Status s = restart(setup(d.isAttached() ? d.getConfig().i2cAddress : app->selected, c.choice(0) == PARTS ? 1 : allPages()));
  if (s.ok()) s = paint(drawTestPicture);
  if (!s.ok() || !c.keepGoing()) return answer(s);
  switch (c.choice(0)) {
    case FLIP_X:
      s = d.setFlipX(!d.getConfig().flipX);
      if (s.ok()) s = send();
      break;
    case FLIP_Y: s = d.setFlipY(!d.getConfig().flipY); break;
    case INVERT: s = invertTo(!d.getConfig().invert); break;
    case DIM: s = d.setContrast(1); break;
    case ZOOM: s = d.setZoom(true); break;
    case BLINK: s = d.setFadeMode(ssd::FadeMode::BLINK); break;
    case WAKE:  // the panel must keep the picture
      s = run(d.startSleep(byOwner()));
      if (s.ok() && c.pause(1000)) s = run(d.startWake(byOwner()));
      break;
    case LEFT: s = d.startHorizontalScroll(true, 0, lastPage()); break;
    case UP: s = d.startScroll(upwards()); break;
    case BOTH: s = d.startVerticalScroll(true, 0, lastPage(), ssd::ScrollSpeed::FRAMES_5, 1); break;
    case MOVE:  // the chip moves the picture, only the columns that become empty are sent
      for (int i = 0; s.ok() && i < 32 && c.keepGoing(); ++i) {
        s = d.scrollContent(true, 0, lastPage(), 0, lastColumn());
        d.clearDirty();
      }
      if (s.ok()) s = d.requestFlushRect(static_cast<int16_t>(lastColumn() - 31), 0, 32, d.getConfig().height);
      if (s.ok()) s = d.waitFlush(now());
      break;
    case PARTS: break;  // drawn with one page of RAM
  }
  return answer(s);
}

// ---------------------------------------------------------------- operations of the owner style
void showOperation(Call& c, const ssd::OperationProgress& p) {
  c.value("operation", ssd::toString(p.kind));
  c.value("operation_state", ssd::toString(p.state));
  c.value("step", ssd::toString(p.phase));
  c.value("sent_state", ssd::toString(p.effect), named("effect on the panel"));
  c.value("power", ssd::toString(p.power), named("panel"));
  c.value("page", p.currentPage);
  c.value("column", p.currentColumn);
  c.value("transfers", p.transactionCount);
  c.value("bytes", p.bytesCompleted);
  c.value("chunks", p.dataChunkCount);
}
/// Only "own poll" moves this operation on. "cancel" ends it, and so does a picture that is bright for too long.
Result byHand(Call& c, const Status& started) {
  if (!started.ok()) return answer(started);
  c.startJob(OWN_MS);
  while (oled().getOperationProgress().state == ssd::OperationState::ACTIVE && c.pause(20)) {
    if (!watch()) return tooLong();
  }
  (void)oled().cancelOperation();  // after "cancel"
  ssd::OperationResult result;
  const Status s = oled().takeOperationResult(result);
  showOperation(c, result);
  return answer(s.ok() ? result.status : s);
}
Result ownState(Call& c) {
  c.value("attached", yesNo(oled().isAttached()));
  c.value("initialized", yesNo(oled().isInitialized()));
  showOperation(c, oled().getOperationProgress());
  return {};
}
Result ownAttach(Call&) {
  leaveOther(app->selected);
  return answer(oled().attach(setup(app->selected, allPages())));
}
Result ownDetach(Call&) {
  oled().detach();
  return {};
}
Result ownInit(Call& c) { return byHand(c, oled().startInitialize(byOwner())); }
Result ownFlush(Call& c) { return byHand(c, oled().startFlush(byOwner())); }
Result ownSleep(Call& c) { return byHand(c, oled().startSleep(byOwner())); }
Result ownWake(Call& c) { return byHand(c, oled().startWake(byOwner())); }
Result ownResync(Call& c) { return byHand(c, oled().startResync(byOwner())); }
Result ownShutdown(Call& c) { return byHand(c, oled().startShutdown(byOwner())); }
Result ownScroll(Call& c) {
  return byHand(c, c.choice(0) == 0   ? oled().startHorizontalScrollOperation(byOwner(), true, 0, lastPage())
                   : c.choice(0) == 1 ? oled().startScrollOperation(byOwner(), upwards())
                                      : oled().startVerticalScrollOperation(byOwner(), true, 0, lastPage(), ssd::ScrollSpeed::FRAMES_5, 1));
}
Result ownMove(Call& c) {
  return byHand(c, oled().startContentScrollOperation(byOwner(), c.choice(0) == 0, 0, lastPage(), 0, lastColumn()));
}
Result ownPoll(Call& c) {
  const Status s = oled().pollOperation(now(), byteAt(c, 0));
  showOperation(c, oled().getOperationProgress());
  return answer(s);
}

// ---------------------------------------------------------------- tests
/// Whole pictures with a small box that moves, so no pixel stays on.
Result stress(Call& c) {
  const uint32_t count = static_cast<uint32_t>(c.integer(0));
  c.startSamples(count * 500 + END_MS);
  if (!c.keepGoing()) return {};
  Status s = paint([](ssd::SSD1315& d) { d.clear(); });
  if (!s.ok()) return answer(s);
  Samples samples("picture_ms", 0, "ms");
  for (uint32_t i = 0; i < count && c.keepGoing(); ++i) {
    if (!watch()) {  // "allon on" shines through all pictures
      c.row(samples);
      return tooLong();
    }
    const uint32_t begin = now();
    s = paint([i](ssd::SSD1315& d) {
      d.clear();
      d.fillRect(static_cast<int16_t>(i * 7 % 112), static_cast<int16_t>(i * 5 % 48), 16, 16);
    });
    c.sample(samples, answer(s), now() - begin);
    if (samples.count() == 100) c.row(samples);
  }
  c.row(samples);
  c.cleanup(answer(paint([](ssd::SSD1315& d) { d.clear(); })));
  return {};
}

Status testStorage() {
  ssd::SSD1315& d = oled();
  d.setAutoSleep(7);
  d.setPageCycleInterval(8);
  d.setUserPageCount(3);
  d.setActiveUserPage(2);
  d.touch();
  const ssd::Config& config = d.getConfig();
  if (config.inactivitySleepMs != 7 || config.pageCycleMs != 8 || d.getUserPageCount() != 3 || d.getActiveUserPage() != 2) return wrong("A stored value is lost");
  d.clearLastError();
  d.clearError();
  return d.lastError().ok() ? d.validateConfig(config) : wrong("The last error is still there");
}
Status testProbe() {
  const uint32_t before = oled().totalSuccess() + oled().totalFailures();
  const Status s = oled().probe();
  return s.ok() && oled().totalSuccess() + oled().totalFailures() != before ? wrong("probe() has changed the counters") : s;
}
Status testDrawing() {
  ssd::SSD1315& d = oled();
  constexpr uint8_t DOT[] = {0x80};
  d.clear();
  d.drawHLine(0, 0, 3);
  d.drawVLine(8, 0, 3);
  d.drawLine(12, 0, 14, 2);
  d.drawRect(16, 0, 4, 4);
  d.fillRect(24, 0, 4, 4);
  d.drawCircle(35, 4, 3);
  d.fillCircle(43, 4, 3);
  d.drawBitmap(50, 0, DOT, 1, 1);
  const Status s = d.drawBitmap(52, 0, DOT, 1, 1, sizeof(DOT));
  d.drawChar(56, 0, 'A');
  constexpr struct {
    int16_t x, y;
    bool on;
  } PIXELS[] = {{2, 0, true}, {8, 2, true}, {13, 1, true}, {16, 3, true}, {17, 1, false}, {25, 1, true}, {38, 4, true}, {35, 4, false}, {43, 4, true}, {50, 0, true}, {52, 0, true}, {56, 1, true}, {56, 0, false}};
  for (const auto& p : PIXELS) {
    if (d.getPixel(p.x, p.y) != p.on) return wrong("A shape has a wrong pixel");
  }
  if (d.drawText(0, 8, "ab") != d.drawTextN(0, 16, "abc", 2) || ssd::SSD1315::getTextWidth("ab") != ssd::SSD1315::getTextWidthN("abc", 2)) return wrong("Two texts have another width");
  for (const auto fillWith : {&ssd::SSD1315::fillCheckerboard, &ssd::SSD1315::fillVerticalStripes, &ssd::SSD1315::fillHorizontalStripes}) {
    (d.*fillWith)(1);
    if (picture().lit * 2 != uint32_t{d.getConfig().width} * d.getConfig().height) return wrong("A pattern does not have half of the pixels");
  }
  d.clear();
  return s;
}
Status testFlush() {
  ssd::SSD1315& d = oled();
  Status s = send();
  if (s.ok() && d.isDirty()) return wrong("After a flush something is left");
  d.markDirty(0, 0, 7);
  d.markDirtyRect(8, 8, 8, 8);
  if (!d.isDirty()) return wrong("Nothing is marked");
  if (s.ok()) s = d.clearDirtyIfIdle();
  if (s.ok()) s = d.requestFlushRect(0, 0, 16, 8);
  while (s.ok() && d.isFlushing()) {
    s = d.pollFlush(now(), 1, 64);
    if (s.inProgress()) s = {};
  }
  if (s.ok() && d.getFlushStatus().bytesCompleted != 16) return wrong("Another number of bytes was sent");
  d.markAllDirty();
  return s.ok() ? send() : s;
}
Status testPower() {
  Status s = oled().setSleep(true);
  if (s.ok() && !oled().isSleeping()) return wrong("The panel is not off");
  if (s.ok()) s = oled().setSleep(false);
  if (s.ok()) s = oled().waitFlush(now());
  return s.ok() && oled().panelPowerState() != PanelPowerState::ON ? wrong("The panel is not on") : s;
}
Status testSettings() {
  ssd::SSD1315& d = oled();
  Status s = d.setBrightness(1);
  if (s.ok()) s = d.setContrast(200);
  if (s.ok()) s = d.setInvert(!d.getConfig().invert);
  if (s.ok()) s = d.setFlipX(!d.getConfig().flipX);
  if (s.ok()) s = d.setFlipY(!d.getConfig().flipY);
  if (s.ok()) s = d.setZoom((static_cast<uint8_t>(d.getConfig().comPins) & 0x10) != 0);  // on only works with alternative COM pins
  if (s.ok()) s = d.setFadeMode(ssd::FadeMode::BLINK, 1);
  if (s.ok()) s = allOnTo(true);
  if (s.ok()) s = d.setVerticalScrollArea(0, 8);
  return s.ok() ? d.recover() : s;
}
Status testScroll() {
  ssd::SSD1315& d = oled();
  Status s = d.startScroll(upwards());
  if (s.ok() && lastColumn() == 127) s = d.startHorizontalScroll(true, 0, lastPage());
  if (s.ok() && lastColumn() == 127) s = d.startVerticalScroll(false, 0, lastPage(), ssd::ScrollSpeed::FRAMES_2, 1);
  if (s.ok()) s = d.stopScroll();
  if (s.ok()) s = send();
  if (s.ok()) s = d.scrollContent(true, 0, lastPage(), 0, lastColumn());
  return s.ok() ? send() : s;
}
/// One page of RAM: eight parts make the picture.
Status testPageBuffer() {
  ssd::Config config = oled().getConfig();
  config.pageBufferPages = 1;
  const Status s = restart(config);
  return s.ok() ? paint(drawTestPicture) : s;
}
constexpr struct {
  const char* name;
  Status (*run)();
} CHECKS[] = {{"storage", testStorage}, {"probe", testProbe}, {"drawing", testDrawing}, {"flush", testFlush}, {"power", testPower}, {"settings", testSettings}, {"scroll", testScroll}, {"page_buffer", testPageBuffer}};

bool sameSettings(const ssd::SettingsSnapshot& a, const ssd::SettingsSnapshot& b) {
  return a.panelPowerState == b.panelPowerState && a.controlStateDirty == b.controlStateDirty && a.contrast == b.contrast && a.invert == b.invert && a.flipX == b.flipX &&
         a.flipY == b.flipY && a.allPixelsOn == b.allPixelsOn && a.zoom == b.zoom && a.fade == b.fade && a.verticalScrollTop == b.verticalScrollTop &&
         a.verticalScrollRows == b.verticalScrollRows && a.pageBufferPages == b.pageBufferPages && a.scrollActive == b.scrollActive;
}
/// Sends the old settings and the old picture.
Status restore(const ssd::Config& config, const ssd::SettingsSnapshot& before) {
  ssd::SSD1315& d = oled();
  Status s = restart(config);
  if (s.ok()) {
    memcpy(d.getBuffer(), app->saved, d.getBufferSize());
    d.markAllDirty();
    s = send();
  }
  if (s.ok()) s = d.setZoom(before.zoom);
  if (s.ok()) s = d.setFadeMode(static_cast<ssd::FadeMode>(before.fade & 0x30), before.fade & 0x0F);
  if (s.ok()) s = d.setVerticalScrollArea(before.verticalScrollTop, before.verticalScrollRows);
  if (s.ok()) s = d.setAllPixelsOn(before.allPixelsOn);
  if (s.ok() && before.sleeping) s = run(d.startSleep(byOwner()));
  return s.ok() && !sameSettings(before, d.getSettings()) ? wrong("The settings are not as before") : s;
}
Result selftest(Call& c) {
  const ssd::SettingsSnapshot before = oled().getSettings();
  if (!before.initialized || before.controlStateDirty || before.panelPowerState == PanelPowerState::UNKNOWN) return answer(Status::Error(Err::CONTROL_STATE_UNKNOWN, "Use init first"));
  if (before.scrollActive) return answer(Status::Error(Err::STATE_ERROR, "Use scroll stop first"));
  if (before.pageBufferMode) return answer(needsWholeBuffer());  // nobody could put its picture back
  c.startJob(20000);
  if (!c.keepGoing()) return {};
  const ssd::Config config = oled().getConfig();
  memcpy(app->saved, oled().getBuffer(), oled().getBufferSize());
  Status s = restart(setup(config.i2cAddress, allPages()));
  for (const auto& check : CHECKS) {
    if (!s.ok() || !c.keepGoing()) break;
    s = check.run();
    if (s.ok()) c.value("passed", check.name, plain());
    else c.atEnd("at", check.name);
  }
  Status back;
  for (int attempt = 0; attempt < 3; ++attempt) {
    back = restore(config, before);
    if (s.ok()) s = back;  // told, also if the next try works
    if (back.ok()) break;
  }
  c.cleanup(answer(back));
  c.restored(false);  // this chip cannot be read
  if (back.ok()) c.line("The old settings and the old picture were sent again. The chip cannot be read, so look at the panel.");
  return answer(s);
}

// ---------------------------------------------------------------- table
#define AT "<x:-128..255> <y:-64..127>"
#define PAGES "<from:0..7> <to:0..7>"

constexpr Row TABLE[] = {
    HELP, VERSION.alias("ver"), STATUS(showState), RESULT, CANCEL, COLOR,

    Row("off", "", Class::Setting, "chip", "Panel and charge pump off, works in every state, then init", off).off(),
    Row("init", "", Class::Setting, "chip", "Start the driver at the address of addr, empty picture", init).alias("begin"),
    Row("init", "<pages:1..8>", Class::Setting, "chip", "The same with so many pages in RAM, each command then draws a new picture", initPages).example("init 1"),
    Row("cfg", "", Class::Cached, "chip", "Settings and picture that the driver has sent", settings).alias("settings,config"),
    Row("profile", "", Class::Cached, "chip", "Size, electrical settings and limits, see BoardConfig.h", profile),
    Row("health", "", Class::Cached, "chip", "Counters and last errors of the driver", health).alias("drv,counters"),
    Row("recover", "", Class::Setting, "chip", "Send the settings and the picture again, zoom, fade, scroll and allon end", recover),
    Row("shutdown", "", Class::Setting, "chip", "Panel and charge pump off by the driver, then init", shutdown),
    Row("invalidate", "", Class::Setting, "chip", "Tell the driver that the panel lost its settings, then recover", invalidate),
    Row("cmd", "<data:hex 1..32>", Class::Load, "chip", "Raw command bytes, then recover", raw)
        .change("the panel gets the bytes without a check. What it shows then stays until off, the 10 s of a bright picture do not count for it")
        .example("cmd e3 confirm"),

    Row("clear", "", Class::Setting, "picture", "Empty picture", clear),
    Row("fill", "", Class::Setting, "picture", "All pixels on, off after 10 s", fill),
    Row("pattern", "<checker|columns|rows> <size:1..64>", Class::Setting, "picture", "Every second field, column or row", pattern).example("pattern checker 8"),
    Row("testpic", "", Class::Setting, "picture", "Frame, TOP LEFT, disc below on the right, line below on the left", testPicture),
    Row("testpic", "<flipx|flipy|invert|dim|zoom|blink|wake|left|up|both|move|parts>", Class::Setting, "picture", "As after init, with one change", testChange).example("testpic flipx"),
    Row("text", "<text:text 60>", Class::Setting, "picture", "Only this text, 21 characters in a line", text).example("text Hello 123"),
    Row("textat", AT " <text:text 60>", Class::Setting, "picture", "Text into the picture", textAt).example("textat 10 20 Hello"),
    Row("textw", "<text:text 60>", Class::Cached, "picture", "Width of a text", textWidth).example("textw Hello"),
    Row("char", AT " <code:0..255> <on|off>", Class::Setting, "picture", "One character", character).example("char 0 0 65 on"),
    Row("pixel", AT, Class::Cached, "picture", "Is this pixel on in RAM?", showPixel).example("pixel 3 4"),
    Row("pixel", AT " <on|off>", Class::Setting, "picture", "One pixel", setPixel).example("pixel 3 4 on"),
    Row("line", "<x:-128..255> <y:-64..127> <x2:-128..255> <y2:-64..127> <on|off>", Class::Setting, "picture", "Line", line).example("line 0 0 127 63 on"),
    Row("hline", AT " <w:0..255> <on|off>", Class::Setting, "picture", "Horizontal line", horizontal).example("hline 0 10 50 on"),
    Row("vline", AT " <h:0..127> <on|off>", Class::Setting, "picture", "Vertical line", vertical).example("vline 10 0 50 on"),
    Row("rect", AT " <w:0..255> <h:0..127> <on|off>", Class::Setting, "picture", "Frame", rectangle).example("rect 5 5 30 20 on"),
    Row("fillrect", AT " <w:0..255> <h:0..127> <on|off>", Class::Setting, "picture", "Box", box).example("fillrect 5 5 30 20 on"),
    Row("circle", AT " <r:0..127> <on|off>", Class::Setting, "picture", "Circle", circle).example("circle 64 32 20 on"),
    Row("fillcircle", AT " <r:0..127> <on|off>", Class::Setting, "picture", "Disc", disc).example("fillcircle 64 32 20 on"),
    Row("bitmap", AT " <w:1..64> <h:1..64> <data:hex 1..64>", Class::Setting, "picture", "Rows of pixels", bitmap).example("bitmap 60 28 8 8 3c42a58199663c18"),
    Row("buffer", "<page:0..7>", Class::Cached, "picture", "Bytes of a page in RAM", showBuffer).example("buffer 0"),
    Row("flush", "", Class::Setting, "picture", "Send what is not sent yet", flush),
    Row("flush all", "", Class::Setting, "picture", "Send the whole picture", flushAll),
    Row("flushrect", AT " <w:0..255> <h:0..127>", Class::Setting, "picture", "Send this part", flushPart).example("flushrect 0 0 64 8"),

    Row("display", "<on|off>", Class::Setting, "panel", "Panel on or off, it keeps the picture", setPower).example("display on"),
    Row("contrast", "<1..255>", Class::Setting, "panel", "Brightness", setContrast).example("contrast 127"),
    Row("invert", "<on|off>", Class::Setting, "panel", "Swap on and off, a dark picture is then off after 10 s", setInvert).example("invert off"),
    Row("allon", "<on|off>", Class::Setting, "panel", "All pixels on without a change of the picture, off after 10 s", setAllOn).example("allon off"),
    Row("flipx", "<on|off>", Class::Setting, "panel", "Mirror left and right, sends the picture. With a page buffer draw it", setFlipX).example("flipx off"),
    Row("flipy", "<on|off>", Class::Setting, "panel", "Turn up and down", setFlipY).example("flipy off"),
    Row("zoom", "<on|off>", Class::Setting, "panel", "Upper half at double height", setZoom).example("zoom off"),
    Row("fade", "off", Class::Setting, "panel", "No fading", fadeOff),
    Row("fade", "<out|blink> <step:0..15>", Class::Setting, "panel", "Fade out or blink, each step takes 8 frames more", fade).example("fade blink 2"),

    Row("scrollh", "<left|right> " PAGES " <speed:0..7>", Class::Setting, "motion", "Pages move, speed 0..7: 6 32 64 128 3 4 5 2 frames", scrollSideways).example("scrollh left 0 7 7"),
    Row("scrollv", "<left|right> " PAGES " <speed:0..7> <rows:0..63>", Class::Setting, "motion", "Also up by rows", scrollBoth).example("scrollv left 0 7 7 1"),
    Row("scroll", "<left|right|up> " PAGES " <speed:0..7> <rows:0..63> <x:0..127> <x2:0..127>", Class::Setting, "motion", "Any scroll", scroll).example("scroll up 0 7 7 1 0 127"),
    Row("scroll stop", "", Class::Setting, "motion", "Stop, and send the picture again. With a page buffer draw it again", scrollStop),
    Row("scrollarea", "<top:0..63> <rows:1..64>", Class::Setting, "motion", "Fixed rows, and rows that go up", setArea).example("scrollarea 0 64"),
    Row("move", "<left|right> " PAGES " <x:0..127> <x2:0..127>", Class::Setting, "motion", "The picture moves by one column, once", move).example("move left 0 7 0 127"),

    Row("scan", "", Class::Read, "bus", "Look for devices", scan),
    Row("probe", "", Class::Read, "bus", "Does the chip answer? It has no identity", probe),
    Row("probe", "<addr:0x08..0x77>", Class::Read, "bus", "Does a device answer at this address?", probeAddress).example("probe 0x3c"),
    Row("addr", "", Class::Cached, "bus", "Selected address and the one in use", showAddress),
    Row("addr", "<0x3c|0x3d>", Class::Cached, "bus", "Select the address for init and own attach", selectAddress).example("addr 0x3c"),
    Row("busrecover", "", Class::Bus, "bus", "Free a stuck bus", busRecover).change("clocks go out that end the transfer of any device"),

    Row("own", "", Class::Cached, "owner", "State of the operations that own poll moves on", ownState),
    Row("own attach", "", Class::Setting, "owner", "Bind the driver to the address of addr, no transfer", ownAttach),
    Row("own init", "", Class::Setting, "owner", "Send all settings, the panel stays off", ownInit),
    Row("own flush", "", Class::Setting, "owner", "Send what is not sent yet", ownFlush),
    Row("own wake", "", Class::Setting, "owner", "Panel on", ownWake),
    Row("own sleep", "", Class::Setting, "owner", "Panel off", ownSleep),
    Row("own resync", "", Class::Setting, "owner", "Send settings and picture, then panel on", ownResync),
    Row("own shutdown", "", Class::Setting, "owner", "Panel and charge pump off", ownShutdown),
    Row("own scroll", "<left|up|both>", Class::Setting, "owner", "Start a scroll of the whole picture", ownScroll).example("own scroll left"),
    Row("own move", "<left|right>", Class::Setting, "owner", "The picture moves by one column, once", ownMove).example("own move left"),
    Row("own poll", "<transfers:0..8>", Class::Setting, "owner", "Move it on", ownPoll)
        .example("own poll 1")
        .step("own init,own flush,own wake,own sleep,own resync,own shutdown,own scroll,own move"),
    Row("own detach", "", Class::Setting, "owner", "Forget the panel, no transfer", ownDetach),

    Row("stress", "<count:1..100000>", Class::Setting, "tests", "Whole pictures, one row for 100, then an empty one", stress).alias("soak").example("stress 100"),
    Row("selftest", "", Class::Setting, "tests", "All kinds of calls, the counters of health start again", selftest),
};
static_assert(firstBadRow(TABLE) == -1);

const char* cleanOf(std::string_view gitStatus) { return gitStatus == "clean" ? "yes" : gitStatus == "dirty" ? "no" : "unknown"; }

}  // namespace

// ---------------------------------------------------------------- the program around it
void Ssd1315Console::Picture::add(const uint8_t* bytes, size_t count, const ssd::Config& panel) {
  crc = crc32(crc, {reinterpret_cast<const char*>(bytes), count});
  for (size_t i = 0; i < count; ++i, ++size) {
    const size_t row = size / panel.width * 8, half = panel.height / 2u;
    for (unsigned rest = bytes[i]; rest; rest &= rest - 1) ++lit;
    for (unsigned rest = row + 8 <= half ? bytes[i] : row < half ? bytes[i] & 0x0F : 0; rest; rest &= rest - 1) ++upper;
  }
}

I2cResult Ssd1315Console::ReportedBus::transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) {
  const I2cResult r = owner_.board.bus.transfer(address, tx, txSize, rx, rxSize, limitMs);
  owner_.console.effect(r.noEffect() ? Effect::None : r.ok() ? Effect::Changed : Effect::Unknown);
  ++owner_.transfers;
  if (r.ok() && tx[0] == ssd::cmd::CTRL_DATA) owner_.dataBytes += static_cast<uint32_t>(txSize - 1);
  if (!r.noEffect() && tx[0] == ssd::cmd::CTRL_COMMAND && memchr(tx + 1, ssd::cmd::DISPLAY_ON, txSize - 1)) {
    Panel& panel = owner_.panelAt(address);
    panel.isOn = true;
    panel.isOff = false;
  }
  return r;
}

Ssd1315Console::Ssd1315Console(const Ssd1315Board& mainBoard)
    : board(mainBoard),
      identity{"SSD1315", ssd::VERSION, mainBoard.commit, cleanOf(mainBoard.gitStatus), "SSD1315", "settings,picture"},
      console(mainBoard.port, identity, TABLE),
      bus(*this) {
  app = this;
}
void Ssd1315Console::start() { console.start(startChip); }
void Ssd1315Console::poll() {
  oled().tick(now());
  (void)watch();
  console.poll();
}
const Row* Ssd1315Console::table(size_t& rows) {
  rows = std::size(TABLE);
  return TABLE;
}
