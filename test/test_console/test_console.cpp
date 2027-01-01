// The shipped console with a model of the panel. Start it with --write to store the session and the command list again.
#include <unity.h>

#include "../testkit/testkit_rig.h"
#include "ModelBus.h"
#include "common/BoardConfig.h"
#include "common/Ssd1315Bus.h"
#include "common/Ssd1315Console.h"

using namespace testkit;

namespace {

const std::string ROOT = folderOf(__FILE__) + "../../";
constexpr const char* COMMIT = "0123456789abcdef0123456789abcdef01234567";
bool isWriting = false;

/// A new panel with its console. The time of the model only passes in sleep(). Only the last one that was made can be used.
struct Bench {
  FakePanel chip;
  uint32_t ms = 1000;
  Rig rig{[this] { return ms; }, [this] { ++ms; }, [this] { console.poll(); }};
  ModelBus bus{chip, [this] { return ms; }};
  Ssd1315Console console;
  std::string startText;

  explicit Bench(bool isDead = false, I2cLines lines = I2cLines::Free, const SSD1315::Config& panel = board::panel()) : console({rig, bus, COMMIT, "clean", panel}) {
    bus.isDead = isDead;
    bus.lines = lines;
    console.start();
    startText = rig.say("");
  }
  ~Bench() { TEST_ASSERT_EQUAL_STRING("", chip.forbidden.c_str()); }
  std::string settings() const { return settingsOf(chip); }
  void type(const Lines& lines) {
    for (const std::string& line : lines) rig.say(line);
  }
};

const Table& table() {
  static const Table rows = [] {
    size_t size = 0;
    const Row* const first = Ssd1315Console::table(size);
    return Table(first, first + size);
  }();
  return rows;
}
void good(const std::string& wrong) { TEST_ASSERT_EQUAL_STRING("", wrong.c_str()); }
void check(bool isGood, const std::string& what, const std::string& text = "") {
  if (!isGood) TEST_FAIL_MESSAGE((what + "\n" + text).c_str());
}
bool isOk(const std::string& text) { return has(text, ": OK (0)"); }
/// The end of this line with OK. Its name has one or two words.
bool isGoodEnd(const std::string& text, const std::string& line) { return has(text, "[I] " + std::string(rowOf(table(), line)->name) + ": OK (0)"); }

// ---------------------------------------------------------------- documents
void test_the_documents_are_true() {
  Bench first;
  good(session(first.rig, first.startText, table(), ROOT + "test/test_console/session.txt", isWriting));
  Bench second;
  good(commandList(second.rig, ROOT + "README.md", isWriting));
  good(documented(second.rig, ROOT));
}

// ---------------------------------------------------------------- the picture
/// Panel and pump are off, and nothing else is another one.
std::string darkOf(FakePanel p) {
  p.isOn = false, p.pump = 0x10;
  return settingsOf(p);
}
/// From here on a panel that goes on is a fault.
void staysDark(Bench& b, const std::string& after) {
  b.bus.afterTransfer = [&b, after] { check(!b.chip.isOn, "the panel goes on after " + after); };
}
/// "off" only takes away: panel and pump off with its first transfer, and never on again. Then init gives the start.
void test_off_works_in_every_state() {
  const std::string start = Bench().settings();
  const Lines STATES[] = {
      {"fill"}, {"allon on"}, {"invert on"}, {"display off"}, {"shutdown"}, {"invalidate"}, {"cmd a5 confirm"}, {"own attach"}, {"own detach"},
      {"testpic", "scrollh left 0 7 0"}, {"testpic", "scroll up 0 7 0 1 0 127"}, {"testpic", "move left 0 7 0 127"}, {"init 1", "testpic"}, {"init 2", "invert on"},
      {"contrast 255", "flipx on", "flipy on", "zoom on", "fade blink 3", "scrollarea 8 16", "testpic"}};
  for (const Lines& lines : STATES) {
    Bench b;
    b.type(lines);
    const std::string dark = darkOf(b.chip);
    staysDark(b, "off");
    const std::string text = b.rig.say("off");
    check(isGoodEnd(text, "off") && has(text, "effect=changed, verified=no") && b.settings() == dark, "off after " + lines.back() + "\n" + b.settings() + "\n" + dark, text);
    check(has(b.rig.say("status"), "state: UNINIT\n  panel: off\n") && has(b.rig.say("probe"), "answers at: 0x3c") && has(b.rig.say("fill"), "NOT_INITIALIZED"), "it must wait for init after " + lines.back());
    b.rig.wait(30000);
    check(b.settings() == dark, "something runs by itself after off after " + lines.back());
    b.bus.afterTransfer = nullptr;
    b.rig.say("addr 0x3c\ninit");
    check(b.settings() == start, "init after off brings back " + lines.back() + "\n" + b.settings());
  }
  for (const char* const line : {"selftest", "stress 50", "own resync", "own flush", "own sleep", "own scroll up"}) {
    Bench b;
    b.type({"allon on", "testpic"});
    const std::string text = b.rig.say(line, {"off"});
    check(isGoodEnd(text, "off") && b.settings() == darkOf(b.chip), std::string("off during ") + line + "\n" + b.settings(), text);
    b.rig.say("init");
    check(b.settings() == start, std::string("init after off during ") + line);
  }
}
/// A bus error has cut a command before "off", and the panel waits for its bytes over the Stop.
void test_off_works_after_a_cut_command() {
  constexpr uint8_t CUT[] = {0x00, 0x29, 0x00};  // the longest one lacks seven bytes, then six
  for (const size_t size : {2, 3}) {
    Bench b;
    b.rig.say("testpic");
    b.chip.write(CUT, size, true);
    check(isGoodEnd(b.rig.say("off"), "off") && !b.chip.isOn && b.chip.pump == 0x10, "off is lost behind a command with " + std::to_string(size - 1) + " bytes", b.settings());
  }
}
/// One lost transfer before "off", and "off" itself is tried again by the person.
void test_off_works_after_a_lost_transfer() {
  for (const bool chipHears : {false, true}) {
    for (const char* const line : {"fill", "allon on", "scrollh left 0 7 0", "move left 0 7 0 127", "init", "init 1", "recover"}) {
      for (uint32_t lost = 0; lost < 45; lost += 3) {
        Bench b;
        b.rig.say("testpic");
        b.bus.chipHears = chipHears;
        b.bus.failFrom = b.bus.transfers + lost;
        b.bus.failures = 1;
        b.rig.say(line);
        b.bus.failFrom = b.bus.transfers;  // and the one of "off" too
        check(has(b.rig.say("off"), "[E] off: I2C_TIMEOUT"), std::string("a lost off is not told after ") + line);
        staysDark(b, line);
        const std::string text = b.rig.say("off");
        check(isGoodEnd(text, "off") && b.settings() == darkOf(b.chip), std::string("off after a lost transfer in ") + line, text);
      }
    }
  }
}
void test_a_bright_picture_goes_out_by_itself() {
  const struct {
    Lines lines;
    bool isBright;
  } CASES[] = {{{"fill"}, true}, {{"allon on"}, true}, {{"invert on"}, true}, {{"testpic", "invert on"}, true}, {{"fillrect 0 0 128 33 on"}, true}, {{"init 1", "fill"}, true},
               {{"fill", "scrollh left 0 7 0"}, true}, {{"display off", "allon on", "display on"}, true}, {{"cmd a5 confirm", "recover", "fill"}, true},
               {{"fill", "own attach"}, true}, {{"fill", "own detach"}, true}, {{"fill", "cmd e3 confirm"}, true}, {{"fillrect 0 0 128 17 on", "zoom on"}, true}, {{"init 3", "fillrect 0 0 128 17 on", "zoom on"}, true},
               {{"fillrect 0 32 128 32 on", "zoom on"}, false}, {{"fillrect 0 0 128 17 on", "zoom on", "invert on"}, false},
               {{"testpic"}, false}, {{"fillrect 0 0 128 32 on"}, false}, {{"fill", "invert on"}, false}, {{"fill", "display off"}, false}, {{"pattern checker 8"}, false}, {{"fill", "shutdown"}, false},
               {{"cmd a5 confirm"}, false}, {{"fill", "fillrect 0 0 128 16 off", "zoom on"}, false}};
  for (const auto& c : CASES) {
    Bench b;
    b.type(c.lines);
    const std::string before = b.settings();
    b.rig.wait(9700);
    check(b.settings() == before, "it is over too early: " + c.lines.back());
    const std::string dark = darkOf(b.chip);
    staysDark(b, c.lines.back());
    b.rig.wait(30000);
    check(b.settings() == (c.isBright ? dark : before), c.lines.back(), b.settings());
    check(has(b.rig.say("status"), "bright: no"), c.lines.back());
  }
}
/// The answer to a change can be lost, before or after the panel took it. What may be bright goes out, and a darker picture counts when it is there.
void test_a_picture_that_may_be_bright_goes_out() {
  const struct {
    Lines before;
    const char* line;
    bool isBright;  // also if the panel has not heard it, because nobody knows
  } CASES[] = {{{"testpic"}, "allon on", true}, {{"testpic"}, "invert on", true}, {{"fillrect 0 0 128 17 on"}, "zoom on", true}, {{}, "fill", true}, {{"fill"}, "clear", true}, {{"fill"}, "invert on", true},
               {{"fill"}, "recover", true}, {{"init 2", "fill"}, "clear", true}, {{"fill", "zoom on"}, "fillrect 0 0 128 32 off", true}, {{"testpic"}, "contrast 200", false}, {{}, "zoom on", false}};
  for (const auto& c : CASES) {
    for (const bool chipHears : {false, true}) {
      for (const uint32_t lost : {0, 5}) {
        Bench b;
        b.type(c.before);
        b.bus.chipHears = chipHears;
        b.bus.failFrom = b.bus.transfers + lost;
        b.bus.failures = 1;
        if (isOk(b.rig.say(c.line))) break;  // fewer transfers
        const bool wasOn = b.chip.isOn;
        b.rig.wait(11000);
        check(b.chip.isOn == (wasOn && !c.isBright), std::string("after a lost transfer in ") + c.line + " of " + (c.before.empty() ? "the start" : c.before.back()), b.rig.say("status"));
      }
    }
  }
}
/// Commands do not start the time again, and the picture goes out also if the panel does not hear the first try.
void test_a_bright_picture_goes_out_without_rest() {
  Bench b;
  b.rig.say("fill");
  for (int i = 0; i < 9; ++i) {
    b.rig.wait(1000);
    b.type({"pixel 3 3 off", "contrast 200"});
  }
  check(has(b.rig.say("status"), "goes out in: "), "status does not say it");
  b.bus.isDead = true;
  b.rig.wait(3000);
  check(b.chip.ram[2][2] == 0xFF, "the panel is dead");
  b.bus.isDead = false;
  b.rig.wait(11000);
  check(!b.chip.isOn && b.chip.pump == 0x10, "it still shines", b.settings());
  check(count(b.rig.say("status"), "bright: no") == 1, "status");

  // A lost "off" does not make it longer
  Bench again;
  again.rig.say("fill");
  again.rig.wait(8000);
  again.bus.failFrom = again.bus.transfers;
  again.bus.failures = 1;
  again.rig.say("off");
  again.rig.wait(2500);
  check(!again.chip.isOn, "it shines longer after a lost off");

  // No job holds it, and the devices are found all the same
  const std::pair<const char*, const char*> JOBS[] = {{"own resync", "DRIVER_CANCELLED"}, {"stress 100000", "DRIVER_CANCELLED"}, {"scan", "OK"}};
  for (const auto& [job, code] : JOBS) {
    Bench c;
    c.type({"testpic", "allon on"});
    uint32_t darkAt = 0;
    c.bus.afterTransfer = [&] { darkAt = darkAt || c.chip.isOn ? darkAt : c.ms; };
    c.bus.beforeProbe = [&] { c.ms += 200; };
    const uint32_t since = c.ms;
    const std::string text = c.rig.ask(job);
    check(has(text, std::string(" code=") + code + " ") && has(text, " cmd=dark ") && !c.chip.isOn && darkAt - since < 11000, std::string("a bright picture in ") + job, text);
  }
}
/// "cancel" and "off" are the last word: a job that would switch the panel on as its last step does not do it after them.
void test_no_job_wakes_the_panel_after_a_stop() {
  for (const char* const line : {"init 1", "display on", "testpic wake"}) {
    const auto prepare = [&](Bench& b) {
      if (line == std::string("display on")) b.rig.say("display off"), b.console.display.fillCheckerboard(8);
      b.bus.afterTransfer = [&b] { b.ms += 6; };
    };
    Bench whole;
    prepare(whole);
    const uint32_t from = whole.bus.transfers;
    check(isOk(whole.rig.say(line)) && whole.chip.isOn, line);
    const uint32_t last = whole.bus.transfers - from;  // this one is "display on"
    for (const char* const stop : {"cancel\n", "off\n"}) {
      for (uint32_t at = line == std::string("testpic wake") ? last - 1 : 1; at < last; ++at) {
        Bench b;
        prepare(b);
        b.bus.afterTransfer = [&] {
          b.ms += 6;
          if (b.bus.transfers - from == at) b.rig.type(stop);
        };
        const std::string text = b.rig.say(line);
        check(has(text, "CANCELLED") && !b.chip.isOn, std::string(line) + " wakes the panel after transfer " + std::to_string(at) + " and " + stop, text);
      }
    }
  }
}
/// The one picture that only a sleep and a wake can show: AEh, one second, AFh, and the picture stays.
void test_wake_is_a_real_sleep() {
  Bench b;
  uint32_t sleptAt = 0, sleptMs = 0;
  bool wasOn = true;
  b.bus.afterTransfer = [&] {
    if (wasOn && !b.chip.isOn) sleptAt = b.ms;
    if (!wasOn && b.chip.isOn) sleptMs = b.ms - sleptAt;
    wasOn = b.chip.isOn;
  };
  const std::string text = b.rig.say("testpic wake");
  check(isOk(text) && b.chip.isOn && sleptMs >= 1000 && sleptMs < 1200, "the last sleep took ms: " + std::to_string(sleptMs), text);
}
/// A page buffer draws the picture in parts. The panel must get the same.
void test_every_shape_is_the_same_with_a_page_buffer() {
  for (const Row& row : table()) {
    if (std::string(row.group) != "picture" || row.cls != Class::Setting) continue;
    const std::string line = lineOf(row);
    if (starts(line, "flush")) continue;
    std::string whole;
    for (const char* const pages : {"8", "1", "3", "4"}) {
      Bench b;
      b.type({std::string("init ") + pages, line});
      const std::string cfg = b.rig.say("cfg"), now = b.settings() + cfg.substr(cfg.find("pixels on"));
      if (whole.empty()) whole = now;
      check(now == whole, line + " with pages " + pages, now);
    }
  }
}
/// The person of the picture plan sees what the question means, whatever was on before.
void test_each_change_of_the_test_picture() {
  const struct {
    const char* word;
    void (*change)(FakePanel&);
    bool (*isGood)(const Bench&);
  } WORDS[] = {{"flipx", [](FakePanel& p) { p.remap = 1; }, [](const Bench& b) { return b.console.display.getSettings().gddramSynchronized; }},
               {"flipy", [](FakePanel& p) { p.scanDown = 1; }, nullptr},
               {"invert", [](FakePanel& p) { p.inverse = true; }, nullptr},
               {"dim", [](FakePanel& p) { p.contrast = 1; }, nullptr},
               {"zoom", [](FakePanel& p) { p.zoom = 1; }, nullptr},
               {"blink", [](FakePanel& p) { p.fade = 0x30; }, nullptr},
               {"wake", [](FakePanel&) {}, [](const Bench& b) { return b.ms > 2000; }},
               {"left", [](FakePanel& p) { p.scrolls = true; }, [](const Bench& b) { return b.chip.setup[0] == 0x27; }},
               {"up", [](FakePanel& p) { p.scrolls = true; }, [](const Bench& b) { return b.chip.setup[0] == 0x29 && b.chip.setup[1] == 0 && b.chip.setup[5] == 1; }},
               {"both", [](FakePanel& p) { p.scrolls = true; }, [](const Bench& b) { return b.chip.setup[0] == 0x2A && b.chip.setup[1] == 1 && b.chip.setup[5] == 1; }},
               {"move", [](FakePanel& p) {
                  for (auto& page : p.ram) {
                    memmove(page, page + 32, 96);
                    memset(page + 96, 0, 32);
                  }
                }, [](const Bench& b) { return b.chip.contentScrolls == 32 && b.chip.dataBytes % 1024 == 32 * 8; }  /* only the edge is sent */},
               {"parts", [](FakePanel&) {}, [](const Bench& b) { return b.console.display.getBufferSize() == 128; }}};
  Bench plain;
  plain.rig.say("testpic");
  const FakePanel picture = plain.chip;
  for (const auto& w : WORDS) {
    Bench b;
    b.type({"init 2", "contrast 200", "flipx on", "zoom on", "fade out 3"});
    const std::string line = std::string("testpic ") + w.word, text = b.rig.say(line);
    FakePanel want = picture;
    w.change(want);
    check(isGoodEnd(text, "testpic") && b.settings() == settingsOf(want) && (!w.isGood || w.isGood(b)), line + "\n" + b.settings() + "\n" + settingsOf(want), text);
  }
}
void test_ok_comes_after_the_panel_has_the_picture() {
  Bench b;
  check(isOk(b.rig.say("pixel 3 4 on")) && b.chip.lit(3, 4), "pixel");
  b.bus.failFrom = b.bus.transfers + 2;
  b.bus.failures = 1;
  const std::string lost = b.rig.say("pixel 9 9 on");
  check(has(lost, "[E] pixel: I2C_TIMEOUT") && has(lost, "effect=changed") && !b.chip.lit(9, 9), "a lost flush is not told", lost);
  check(has(b.rig.say("cfg"), "picture sent: no"), "cfg");
  check(isOk(b.rig.say("flush")) && b.chip.lit(9, 9), "flush does not send it again");
}
/// A refused drawing must not come with the next one, and a page buffer still knows what it has sent.
void test_a_refused_drawing_changes_nothing() {
  const std::pair<const char*, const char*> CASES[] = {{"scrollh left 0 7 0", "scroll stop"}, {"invalidate", "recover"}, {"shutdown", "recover"}};
  for (const char* const start : {"init", "init 2"}) {
    for (const auto& [before, after] : CASES) {
      for (const char* const line : {"fill", "text Hello", "bitmap 0 0 8 1 ff"}) {
        Bench b;
        b.type({start, "testpic", before});
        const std::string cfg = b.rig.say("cfg"), text = b.rig.say(line);
        check(has(text, "[E] ") && has(text, "effect=none") && b.rig.say("cfg") == cfg, std::string(line) + " after " + start + " and " + before, text);
        if (start == std::string("init")) check(isGoodEnd(b.rig.say(after), after) && !b.chip.lit(64, 32), std::string(line) + " comes with " + after);
      }
    }
  }
}
/// Too few bytes: nothing is drawn or sent, also not what was there before.
void test_a_short_bitmap_changes_nothing() {
  for (const char* const start : {"init", "init 1"}) {
    for (const char* const line : {"bitmap 0 0 8 8 3c42", "bitmap 0 0 9 1 ff", "bitmap 0 0 64 9 00", "bitmap 0 0 1 64 ff"}) {
      Bench b;
      b.type({start, "testpic"});
      const std::string cfg = b.rig.say("cfg"), before = b.settings();
      const uint32_t transfers = b.bus.transfers;
      const std::string text = b.rig.say(line);
      check(has(text, "[E] bitmap: BUFFER_TOO_SMALL") && has(text, "effect=none"), line, text);
      check(b.bus.transfers == transfers && b.rig.say("cfg") == cfg && b.settings() == before, std::string(line) + " after " + start, text);
    }
    Bench b;
    b.rig.say(start);
    check(isOk(b.rig.say("bitmap 0 0 9 2 ff80ff80")) && b.chip.ram[0][8] == 3, "enough bytes");
  }
}
/// With a page buffer nobody has the picture any more, and the answer says so.
void test_who_must_draw_again() {
  for (const char* const line : {"scroll stop", "flipx on"}) {
    Bench whole;
    whole.type({"testpic", "scrollh left 0 7 0"});
    if (line != std::string("scroll stop")) whole.rig.say("scroll stop");
    check(!has(whole.rig.say(line), "draw_again") && has(whole.rig.say("cfg"), "picture sent: yes"), line);
    Bench parts;
    parts.type({"init 2", "testpic", "scrollh left 0 7 0"});
    if (line != std::string("scroll stop")) parts.type({"scroll stop", "testpic"});
    const std::string text = parts.rig.say(line);
    check(isGoodEnd(text, line) && has(text, "draw_again=yes") && has(parts.rig.say("cfg"), "picture sent: no"), line, text);
    check(isOk(parts.rig.say("testpic")) && has(parts.rig.say("cfg"), "picture sent: yes"), std::string("testpic after ") + line);
    whole.rig.say("testpic");
    check(parts.settings() == whole.settings(), std::string("the picture after ") + line, parts.settings() + "\n" + whole.settings());
    parts.bus.isDead = true;
    check(!has(parts.rig.say(line), "draw_again"), std::string("nothing has changed after a failed ") + line);
  }
}
/// The numbers are those of this command, not of the picture before.
void test_flush_shows_what_it_has_sent() {
  Bench b;
  b.rig.say("testpic");
  const std::pair<const char*, const char*> CASES[] = {{"flushrect 0 0 64 8", "sent: 64 bytes\n  transfers: 3"}, {"flushrect 0 64 8 8", "sent: 0 bytes\n  transfers: 0"}, {"flushrect 200 0 8 8", "sent: 0 bytes\n  transfers: 0"},
                                                       {"flush all", "sent: 1024 bytes\n  transfers: 24"}, {"flush", "sent: 0 bytes\n  transfers: 0"}, {"flushrect 0 0 0 0", "sent: 0 bytes\n  transfers: 0"}};
  for (const auto& [line, sent] : CASES) {
    const uint32_t bytes = b.chip.dataBytes, transfers = b.bus.transfers;
    const std::string text = b.rig.say(line);
    check(has(text, sent) && has(text, "sent: " + std::to_string(b.chip.dataBytes - bytes) + " bytes") && has(text, "transfers: " + std::to_string(b.bus.transfers - transfers)), line, text);
  }
  b.bus.failFrom = b.bus.transfers + 5;  // column, page and data of two pages
  b.bus.failures = 1;
  check(has(b.rig.say("flush all"), "sent: 128 bytes\n  transfers: 6"), "lost bytes do not count");
}

// ---------------------------------------------------------------- settings
/// What cfg shows is what the chip has, or "unknown".
void sameAsChip(Bench& b, const std::string& after) {
  const FakePanel& p = b.chip;
  const auto onOff = [](bool on) { return on ? std::string("on") : std::string("off"); };
  const std::string text = b.rig.say("cfg");
  if (has(text, "settings: unknown")) return;
  const int fade = p.fade >> 4;
  for (const std::string& line : Lines{"contrast: " + std::to_string(p.contrast), "invert: " + onOff(p.inverse), "flip_x: " + onOff(p.remap != 0), "flip_y: " + onOff(p.scanDown != 0),
                                       "all_on: " + onOff(p.allOn), "zoom: " + onOff(p.zoom != 0), "fade: " + std::string(fade == 2 ? "out" : fade == 3 ? "blink" : "off"),
                                       "fade_step: " + std::to_string(p.fade & 15), "scroll: " + onOff(p.scrolls), "area_top: " + std::to_string(p.top), "area_rows: " + std::to_string(p.rows)}) {
    check(has(text, "  " + line + "\n"), "after " + after + " cfg does not say " + line, text);
  }
}
void test_profile_shows_each_value_of_the_board() {
  SSD1315::Config c = board::panel();
  c.width = 72, c.height = 40, c.displayOffset = 12, c.displayOnDelayMs = 110, c.flushTimeoutMs = 900, c.offlineThreshold = 4;
  c.comPins = SSD1315::ComPinsConfig::ALTERNATIVE_REMAP, c.chargePumpVoltage = SSD1315::ChargePumpVoltage::V8_5, c.iref = SSD1315::IrefSelection::INTERNAL_30UA;
  c.vcomh = SSD1315::VcomhLevel::V_071_VCC, c.clockDivide = 2, c.oscFrequency = 9, c.prechargePhase1 = 3, c.prechargePhase2 = 15;
  Bench b(false, I2cLines::Free, c);
  const std::string text = b.rig.say("profile");
  for (const char* const line : {"width: 72", "height: 40", "offset: 12", "start_line: 0", "com_pins: 0x32", "charge pump: 0x94", "reference current: 0x30", "VCOMH: 0x10", "clock divider: 2", "oscillator: 9",
                                 "pre-charge 1: 3", "pre-charge 2: 15", "wait after on: 110 ms", "limit of a transfer: 50 ms", "limit of a picture: 900 ms", "offline after failures: 4"}) {
    check(has(text, std::string("  ") + line + "\n"), line, text);
  }
  check(b.chip.mux == 39 && b.chip.offset == 12 && b.chip.comPins == 0x32 && b.chip.pump == 0x94 && b.chip.iref == 0x30 && b.chip.vcomh == 0x10 && b.chip.clock == 0x91 && b.chip.precharge == 0xF3, "the panel");
}
const Lines SETTINGS = {"contrast 9", "invert on", "flipx on", "flipy on", "allon on", "zoom on", "fade out 4", "fade blink 2", "scrollarea 8 16", "scrollh left 0 7 0", "scrollv right 0 7 0 1", "display off"};
/// Each word means the setting of the chip that its name says.
void test_words_of_the_settings() {
  const struct {
    const char* line;
    bool (*isSet)(const FakePanel&);
  } WORDS[] = {{"contrast 9", [](const FakePanel& p) { return p.contrast == 9; }}, {"invert on", [](const FakePanel& p) { return p.inverse; }}, {"flipx on", [](const FakePanel& p) { return p.remap == 1; }},
               {"flipy on", [](const FakePanel& p) { return p.scanDown == 1; }}, {"allon on", [](const FakePanel& p) { return p.allOn; }}, {"zoom on", [](const FakePanel& p) { return p.zoom == 1; }},
               {"fade out 4", [](const FakePanel& p) { return p.fade == 0x24; }}, {"fade blink 2", [](const FakePanel& p) { return p.fade == 0x32; }}, {"fade off", [](const FakePanel& p) { return p.fade == 0; }},
               {"scrollarea 8 16", [](const FakePanel& p) { return p.top == 8 && p.rows == 16; }}, {"display off", [](const FakePanel& p) { return !p.isOn; }}, {"display on", [](const FakePanel& p) { return p.isOn; }},
               {"scrollh left 1 6 2", [](const FakePanel& p) { return p.scrolls && p.setup[0] == 0x27 && p.setup[2] == 1 && p.setup[3] == 2 && p.setup[4] == 6; }},
               {"scrollv right 1 6 2 3", [](const FakePanel& p) { return p.scrolls && p.setup[0] == 0x29 && p.setup[1] == 1 && p.setup[5] == 3; }},
               {"scroll up 1 6 2 3 4 99", [](const FakePanel& p) { return p.scrolls && p.setup[0] >= 0x29 && p.setup[1] == 0 && p.setup[2] == 1 && p.setup[4] == 6 && p.setup[5] == 3 && p.setup[6] == 4 && p.setup[7] == 99; }}};
  Bench b;
  for (const auto& word : WORDS) check(isOk(b.rig.say(word.line)) && word.isSet(b.chip), word.line);
  b.rig.say("scroll stop");
  for (const char* const line : {"display on", "display off", "display off", "display on"}) check(isOk(b.rig.say(line)), std::string("again: ") + line);
}
void test_cfg_shows_what_the_chip_has() {
  for (const std::string& line : SETTINGS) {
    Bench b;
    check(isOk(b.rig.say(line)), line);
    sameAsChip(b, line);
    const std::string cfg = b.rig.say("cfg");
    check(!has(cfg, "unknown") && has(cfg, "picture sent: yes"), line, cfg);
    b.rig.say("recover");
    sameAsChip(b, line + ", recover");
    b.rig.say("init");
    sameAsChip(b, line + ", init");
  }
}
void test_a_lost_setting_is_unknown_until_recover() {
  for (const bool chipHears : {false, true}) {
    for (const std::string& line : SETTINGS) {
      Bench b;
      b.bus.chipHears = chipHears;
      b.bus.failFrom = b.bus.transfers;
      b.bus.failures = 1;
      const std::string text = b.rig.say(line);
      check(has(text, "I2C_TIMEOUT") && has(text, "effect=unknown"), line, text);
      check(has(b.rig.say("cfg"), "settings: unknown") && has(b.rig.say("health"), "unknown: I2C_TIMEOUT"), line);
      check(isGoodEnd(b.rig.say("recover"), "recover"), line);
      check(has(b.rig.say("cfg"), "settings: known"), line);
      sameAsChip(b, line);
    }
  }
}

// ---------------------------------------------------------------- selftest
const Lines OWN_STATE = {"contrast 200", "flipx on", "flipy on", "testpic", "zoom on", "fade blink 3", "scrollarea 8 16", "invert on"};
struct TestBench : Bench {
  explicit TestBench(const Lines& lines = OWN_STATE) {
    type(lines);
    before = settings();
  }
  std::string before;
};
void test_selftest_puts_everything_back() {
  for (const Lines& lines : {OWN_STATE, Lines{"allon on"}, Lines{"testpic", "display off"}, Lines{"init 8", "text Hello"}}) {
    TestBench b(lines);
    const std::string text = b.rig.say("selftest");
    check(isGoodEnd(text, "selftest") && has(text, "restored=no") && b.settings() == b.before, "after selftest\n" + b.settings() + "\nbefore\n" + b.before, text);
  }
}
void test_a_stop_at_any_time_puts_everything_back() {
  for (int stopAt = 1;; ++stopAt) {
    TestBench b;
    int looks = 0;
    b.rig.onQuiet = [&] {
      if (++looks == stopAt) b.rig.type("cancel\n");
    };
    const std::string text = b.rig.say("selftest");
    if (!has(text, "stopped=selftest")) return check(stopAt > 100, "selftest was not stopped", text);
    check(b.settings() == b.before, "stop at look " + std::to_string(stopAt) + "\n" + b.settings() + "\n" + b.before, text);
  }
}
void test_a_stop_before_the_first_transfer_changes_nothing() {
  for (const char* const line : {"selftest", "stress 9", "testpic flipx"}) {
    TestBench b;
    const uint32_t before = b.bus.transfers;
    const std::string text = b.rig.say(std::string(line) + "\ncancel");
    check(has(text, "CANCELLED") && has(text, "effect=none") && b.bus.transfers == before, line, text);
  }
}
void test_stress_goes_on_after_a_lost_transfer() {
  for (uint32_t lost = 24; lost < 48; ++lost) {  // one of the first picture after the empty one
    Bench b;
    b.rig.say("display off");
    const std::string before = b.settings();
    b.bus.failFrom = b.bus.transfers + lost;
    b.bus.failures = 1;
    const std::string text = b.rig.say("stress 3");
    check(has(text, "ok=2, failed=1") && b.settings() == before, "transfer " + std::to_string(lost), text);
  }
}
void test_a_lost_transfer_in_selftest_is_told_and_all_is_put_back() {
  TestBench whole;
  const uint32_t from = whole.bus.transfers;
  whole.rig.say("selftest");
  const uint32_t all = whole.bus.transfers - from;
  uint32_t told = 0;
  for (const bool chipHears : {false, true}) {
    for (uint32_t lost = 0; lost < all; ++lost) {
      TestBench b;
      b.bus.chipHears = chipHears;
      b.bus.failFrom = b.bus.transfers + lost;
      b.bus.failures = 1;
      const std::string text = b.rig.say("selftest");
      told += has(text, "[E] selftest: ");
      check(b.settings() == b.before, "transfer " + std::to_string(lost) + "\n" + b.settings() + "\n" + b.before, text);
    }
  }
  check(told == 2 * all, "only " + std::to_string(told) + " of " + std::to_string(2 * all) + " lost transfers are told");
}
void test_selftest_says_when_it_cannot_put_the_settings_back() {
  TestBench b;
  b.bus.failFrom = b.bus.transfers + 100;
  b.bus.failures = UINT32_MAX / 2;
  const std::string text = b.rig.say("selftest");
  check(has(text, "[E] selftest: I2C_TIMEOUT") && has(text, "cleanup=I2C_TIMEOUT") && !has(text, "were sent again"), "selftest on a bus that breaks", text);
  b.bus.failures = 0;
  check(isGoodEnd(b.rig.say("off"), "off"), "off");
}
void test_selftest_wants_a_known_panel() {
  for (const Lines& lines : {Lines{"invalidate"}, Lines{"shutdown"}, Lines{"own detach"}, Lines{"scrollh left 0 7 0"}}) {
    Bench b;
    b.type(lines);
    const uint32_t before = b.bus.transfers;
    const std::string text = b.rig.say("selftest");
    check(has(text, "[E] selftest: ") && b.bus.transfers == before, "selftest after " + lines.back(), text);
  }
  Bench b;
  b.bus.failFrom = b.bus.transfers;
  b.bus.failures = 1;
  b.type({"contrast 9"});
  check(has(b.rig.say("selftest"), "[E] selftest: CONTROL_STATE_UNKNOWN"), "selftest after a lost setting");
}

/// Nobody could put the picture of a page buffer back.
void test_selftest_needs_the_whole_picture() {
  Bench b;
  b.type({"init 1", "testpic"});
  const std::string before = b.settings(), cfg = b.rig.say("cfg");
  const uint32_t transfers = b.bus.transfers;
  const std::string text = b.rig.say("selftest");
  check(has(text, "[E] selftest: UNSUPPORTED") && has(text, "use init") && has(text, "effect=none"), "selftest with a page buffer", text);
  check(b.bus.transfers == transfers && b.settings() == before && b.rig.say("cfg") == cfg, "it has changed something");
}
/// Zoom shows the rows 0 to 19 of 40, so a part of a page.
void test_zoom_shows_the_upper_half_of_the_rows() {
  SSD1315::Config c = board::panel();
  c.width = 72, c.height = 40;
  for (const auto& [line, isBright] : {std::pair<const char*, bool>{"fillrect 0 8 72 12 on", true}, {"fillrect 0 12 72 28 on", false}}) {
    Bench b(false, I2cLines::Free, c);
    b.type({line, "zoom on"});
    check(has(b.rig.say("status"), isBright ? "bright: yes" : "bright: no"), line);
  }
}
/// Smaller panels have other COM pins, and some calls do not work there.
void test_the_console_works_with_other_sizes() {
  using Pins = SSD1315::ComPinsConfig;
  const struct {
    uint8_t width, height;
    Pins pins;
  } SIZES[] = {{128, 32, Pins::SEQUENTIAL_NO_REMAP}, {128, 16, Pins::SEQUENTIAL_NO_REMAP}, {96, 16, Pins::SEQUENTIAL_NO_REMAP}, {72, 40, Pins::ALTERNATIVE_NO_REMAP}, {64, 48, Pins::ALTERNATIVE_NO_REMAP}};
  for (const auto& size : SIZES) {
    SSD1315::Config c = board::panel();
    c.width = size.width, c.height = size.height, c.comPins = size.pins;
    const std::string name = std::to_string(size.width) + "x" + std::to_string(size.height);
    Bench b(false, I2cLines::Free, c);
    b.type({"contrast 200", "flipx on", "testpic"});
    const auto visible = [&] {  // the chip has more RAM than such a panel shows
      FakePanel p = b.chip;
      for (int page = 0; page < 8; ++page) {
        for (int x = 0; x < 128; ++x) p.ram[page][x] = page < c.height / 8 && x < c.width ? p.ram[page][x] : 0;
      }
      return settingsOf(p);
    };
    const std::string before = visible(), text = b.rig.say("selftest");
    check(isGoodEnd(text, "selftest") && visible() == before, "selftest on a panel with " + name, text);
    for (const char* const line : {"stress 9", "testpic parts", "testpic move", "testpic wake", "testpic up", "init 1", "fill"}) check(isOk(b.rig.say(line)), line + std::string(" on ") + name);
    check(has(b.rig.say("status"), "bright: yes"), "fill is bright on " + name);
  }
}

// ---------------------------------------------------------------- bus
void test_the_console_works_without_a_panel() {
  Bench b(true);
  check(has(b.startText, "[E] init: I2C_BUS_ERROR (14)") && has(b.startText, "> "), "start", b.startText);
  for (const Row& row : table()) {
    const uint32_t before = b.bus.transfers;
    const std::string line = lineOf(row), text = b.rig.say(line, {"cancel"});
    check(count(text, "\n[I] ") + count(text, "\n[E] ") > 0 || starts(text, "["), line, text);
    if (b.bus.transfers != before) check(has(text, "[E] " + std::string(row.name)), line + " does not tell the dead bus", text);
  }
  check(has(b.rig.say("scan"), "[E] scan: I2C_TIMEOUT"), "scan");
  check(has(b.rig.say("probe 0x3c"), "[E] probe: I2C_TIMEOUT"), "probe");
  b.bus.isDead = false;
  check(isGoodEnd(b.rig.say("addr 0x3c") + b.rig.say("init"), "init"), "init with the panel");
}
void test_a_stuck_bus_is_told_at_the_start() {
  Bench sda(true, I2cLines::SdaLow), scl(true, I2cLines::SclLow);
  check(has(sda.startText, "SDA stays low"), "SDA", sda.startText);
  check(has(scl.startText, "SCL stays low") && scl.bus.transfers == 0, "SCL", scl.startText);
}
/// No panel stays on alone: before the driver goes to another address, and with "off" and after 10 s at the address where the panel is.
void test_a_panel_at_the_other_address_does_not_stay_on() {
  const Lines RESYNC(20, "own poll 8");
  for (const char* const line : {"init", "init 2", "own attach"}) {  // nobody has the address 0x3D
    Bench b;
    b.type({"fill", "addr 0x3d"});
    check(b.chip.isOn, "addr sends nothing");
    b.bus.afterTransfer = [&] { check(!b.chip.isOn && b.chip.pump == 0x10, std::string("the panel must go off before anything else in ") + line); };
    const std::string text = b.rig.say(line);
    check(!b.chip.isOn && has(text, "[I] dark\n  addr: 0x3c\n  why: left\n  result: OK\n"), std::string("the panel at the old address after ") + line, text);
    check(isGoodEnd(b.rig.say("off"), "off") && has(b.rig.say("probe"), "answers at: 0x3c"), "off without a panel at the new address");
  }
  for (const Lines& way : {Lines{"init"}, Lines{"own attach", "own resync"}, Lines{"own detach", "testpic invert"}}) {  // two panels
    for (const bool isOff : {false, true}) {
      Bench b;
      FakePanel second;
      second.address = 0x3D;
      b.bus.second = &second;
      b.type({"fill", "addr 0x3d"});
      for (const std::string& line : way) b.rig.say(line, line == "own resync" ? RESYNC : Lines{});
      check(!b.chip.isOn && second.isOn, "only one of two panels is on after " + way.back());
      b.rig.say("allon on");
      const std::string before = b.settings();
      if (isOff) check(isGoodEnd(b.rig.say("off"), "off"), "off");
      else b.rig.wait(11000);
      check(!second.isOn && second.pump == 0x10 && b.settings() == before, (isOff ? "off after " : "10 s after ") + way.back(), settingsOf(second));
      check(has(b.rig.say("probe"), "answers at: 0x3d") && isGoodEnd(b.rig.say("init"), "init") && second.isOn && !b.chip.isOn, "init goes on at 0x3D");
    }
  }
  // The old panel does not hear it: the new one works, and the old one gets its 10 s
  Bench b;
  FakePanel second;
  second.address = 0x3D;
  b.bus.second = &second;
  b.type({"fill", "addr 0x3d"});
  b.bus.failFrom = b.bus.transfers;
  b.bus.failures = 1;
  const std::string text = b.rig.say("init");
  check(isGoodEnd(text, "init") && has(text, "result: I2C_TIMEOUT") && b.chip.isOn && second.isOn && has(b.rig.say("status"), "bright: yes"), "the old panel did not hear it", text);
  b.rig.wait(11000);
  check(!b.chip.isOn && second.isOn && has(b.rig.say("status"), "state: READY") && has(b.rig.say("status"), "bright: no"), "the 10 s of the old panel");
}
/// Two panels are on, and "off" goes to both, also when one of them does not hear it.
void test_off_goes_to_both_panels() {
  Bench b;
  FakePanel second;
  second.address = 0x3D;
  b.bus.second = &second;
  b.bus.failFrom = b.bus.transfers;
  b.bus.failures = 1;
  b.type({"addr 0x3d", "init"});
  check(b.chip.isOn && second.isOn, "two panels are on");
  b.bus.failFrom = b.bus.transfers;
  const std::string text = b.rig.say("off");
  check(has(text, "[E] off: I2C_TIMEOUT") && !b.chip.isOn && second.isOn, "the first of two did not hear off", text);
  check(isGoodEnd(b.rig.say("off"), "off") && !second.isOn, "off again");
}
/// Only 0x3D is there. Nobody asks 0x3C, where this console has never switched on anything.
void test_off_leaves_the_empty_address_alone() {
  Bench b(true);
  b.bus.isDead = false;
  b.chip.address = 0x3D;
  check(isGoodEnd(b.rig.say("addr 0x3d\ninit"), "init"), "init at 0x3D");
  const std::string text = b.rig.say("off");
  check(isGoodEnd(text, "off") && !b.chip.isOn, "off goes only to 0x3D", text);
}
void test_addr_works_with_the_next_init() {
  Bench b;
  b.type({"fill", "addr 0x3d"});
  check(isGoodEnd(b.rig.say("off"), "off") && !b.chip.isOn && has(b.rig.say("addr"), "selected: 0x3d\n  used: 0x3c"), "off goes to the panel in use");
  const std::string none = b.rig.say("init");
  check(has(none, "[E] init: "), "nobody has the address 0x3D", none);
  b.chip.address = 0x3D;
  check(isGoodEnd(b.rig.say("init"), "init") && has(b.rig.say("addr"), "used: 0x3d"), "init at 0x3D");
  b.rig.say("addr 0x3c");
  const std::string here = b.rig.say("testpic flipx");
  check(isGoodEnd(here, "testpic") && b.chip.isOn && has(b.rig.say("addr"), "used: 0x3d"), "a test picture stays at the address in use", here);
}

// ---------------------------------------------------------------- operations by hand
void test_operations_by_hand() {
  const struct {
    Lines before;
    const char* line;
  } CASES[] = {{{}, "own init"}, {{"own attach"}, "own init"}, {{}, "own sleep"}, {{"own sleep"}, "own resync"}, {{}, "own resync"}, {{}, "own shutdown"}, {{}, "own scroll left"}, {{}, "own scroll up"}, {{}, "own scroll both"}, {{"testpic"}, "own move left"}};
  for (const auto& c : CASES) {
    Bench b;
    for (const std::string& line : c.before) b.rig.say(line, starts(line, "own s") ? Lines{"own poll 8", "own poll 8"} : Lines{});
    const Lines polls(200, "own poll 8");
    const std::string text = b.rig.say(c.line, polls);
    check(isGoodEnd(text, c.line) && has(text, "operation_state: succeeded"), c.line, text);
    sameAsChip(b, c.line);
  }
  for (const auto& c : CASES) {  // one transfer, then stop
    Bench b;
    b.type(c.before);
    const bool isOne = std::string(c.line) == "own sleep";  // one transfer and it is over
    const std::string text = b.rig.say(c.line, {isOne ? "own poll 0" : "own poll 1", "status", "cancel"});
    check(has(text, "job: own ") && has(text, "CANCELLED"), c.line, text);
    sameAsChip(b, c.line);
    check(isGoodEnd(b.rig.say("off"), "off"), c.line);
  }
}

// ---------------------------------------------------------------- time
void test_the_console_always_listens() {
  Bench b;
  b.bus.afterTransfer = [&] { b.ms += 4; };  // a page at 400 kHz and more
  for (const char* const line : {"init", "init 1", "testpic", "init", "recover", "selftest", "stress 200", "move left 0 7 0 127", "scan"}) {
    b.rig.longestGapMs = 0;
    b.rig.say(line);
    check(b.rig.longestGapMs <= 100, std::string(line) + " does not listen for ms: " + std::to_string(b.rig.longestGapMs));
  }
}
void test_a_person_and_a_program_get_the_same() {
  for (const Row& row : table()) {
    const std::string line = lineOf(row);
    if (row.cls == Class::Cached || starts(line, "own ")) continue;
    Bench person;
    const std::string shown = person.rig.say(line), settings = person.settings();
    Bench program;
    const std::string record = program.rig.ask(line);
    check(isOk(shown) == has(record, " code=OK "), line, shown + record);
    check(settings == program.settings(), line, settings + "\n" + program.settings());
  }
}
/// What the bus says becomes the cause that the driver knows.
void test_the_bus_adapter_tells_every_cause() {
  using Code = SSD1315::TransportCode;
  const struct {
    I2cCause cause;
    Code code;
  } CASES[] = {{I2cCause::Ok, Code::OK}, {I2cCause::Nack, Code::NACK_ADDRESS}, {I2cCause::Timeout, Code::TIMEOUT}, {I2cCause::Error, Code::BUS_ERROR}};
  for (const auto& c : CASES) {
    I2cResult r;
    r.cause = c.cause;
    r.raw = -5;
    const SSD1315::TransportResult got = ssd1315_bus::answer(r);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(c.code), static_cast<int>(got.code));
    TEST_ASSERT_EQUAL_INT32(r.ok() ? 0 : -5, got.detail);
  }
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int argc, char** argv) {
  isWriting = argc > 1 && std::string(argv[1]) == "--write";
  UNITY_BEGIN();
  RUN_TEST(test_the_documents_are_true);
  RUN_TEST(test_off_works_in_every_state);
  RUN_TEST(test_off_works_after_a_cut_command);
  RUN_TEST(test_off_works_after_a_lost_transfer);
  RUN_TEST(test_a_bright_picture_goes_out_by_itself);
  RUN_TEST(test_a_picture_that_may_be_bright_goes_out);
  RUN_TEST(test_a_bright_picture_goes_out_without_rest);
  RUN_TEST(test_no_job_wakes_the_panel_after_a_stop);
  RUN_TEST(test_wake_is_a_real_sleep);
  RUN_TEST(test_every_shape_is_the_same_with_a_page_buffer);
  RUN_TEST(test_each_change_of_the_test_picture);
  RUN_TEST(test_ok_comes_after_the_panel_has_the_picture);
  RUN_TEST(test_a_refused_drawing_changes_nothing);
  RUN_TEST(test_a_short_bitmap_changes_nothing);
  RUN_TEST(test_who_must_draw_again);
  RUN_TEST(test_flush_shows_what_it_has_sent);
  RUN_TEST(test_profile_shows_each_value_of_the_board);
  RUN_TEST(test_words_of_the_settings);
  RUN_TEST(test_cfg_shows_what_the_chip_has);
  RUN_TEST(test_a_lost_setting_is_unknown_until_recover);
  RUN_TEST(test_selftest_puts_everything_back);
  RUN_TEST(test_a_stop_at_any_time_puts_everything_back);
  RUN_TEST(test_a_stop_before_the_first_transfer_changes_nothing);
  RUN_TEST(test_stress_goes_on_after_a_lost_transfer);
  RUN_TEST(test_a_lost_transfer_in_selftest_is_told_and_all_is_put_back);
  RUN_TEST(test_selftest_says_when_it_cannot_put_the_settings_back);
  RUN_TEST(test_selftest_wants_a_known_panel);
  RUN_TEST(test_selftest_needs_the_whole_picture);
  RUN_TEST(test_zoom_shows_the_upper_half_of_the_rows);
  RUN_TEST(test_the_console_works_with_other_sizes);
  RUN_TEST(test_the_console_works_without_a_panel);
  RUN_TEST(test_a_stuck_bus_is_told_at_the_start);
  RUN_TEST(test_a_panel_at_the_other_address_does_not_stay_on);
  RUN_TEST(test_off_goes_to_both_panels);
  RUN_TEST(test_off_leaves_the_empty_address_alone);
  RUN_TEST(test_addr_works_with_the_next_init);
  RUN_TEST(test_operations_by_hand);
  RUN_TEST(test_the_console_always_listens);
  RUN_TEST(test_a_person_and_a_program_get_the_same);
  RUN_TEST(test_the_bus_adapter_tells_every_cause);
  return UNITY_END();
}
