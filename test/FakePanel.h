// An SSD1315 on the I2C bus: takes each write apart as the data sheet says, holds the registers and the GDDRAM, and notes the first thing
// that the data sheet forbids. "AP" is its appendix IV with the command tables.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

struct FakePanel {
  uint8_t address = 0x3C;
  uint32_t nowMs = 0;       // set before each transfer
  std::string forbidden;    // the first thing that the data sheet forbids, or what this model does not know
  uint32_t dataBytes = 0;   // written to the GDDRAM
  uint32_t contentScrolls = 0;

  uint8_t ram[8][128];      // has any content after power on
  bool isOn, allOn, inverse, scrolls;
  uint8_t mode, startLine, remap, scanDown, mux, offset, comPins, clock, precharge, vcomh, contrast, iref, pump, fade, zoom;
  uint8_t top, rows;        // vertical scroll area
  uint8_t setup[8];         // the last scroll setup with its command, 26h 27h 29h 2Ah

  FakePanel() {
    std::memset(ram, 0xA5, sizeof(ram));
    reset();
  }
  /// RES# or a loss of power: the reset values of AP tables 1-1 and following. The GDDRAM is not cleared.
  void reset() {
    isOn = allOn = inverse = scrolls = false;
    mode = 0x02, startLine = 0, remap = 0, scanDown = 0, mux = 63, offset = 0, comPins = 0x12, clock = 0x80, precharge = 0x22, vcomh = 0x20;
    contrast = 0x7F, iref = 0x00, pump = 0x10, fade = 0x00, zoom = 0x00, top = 0, rows = 64;
    std::memset(setup, 0, sizeof(setup));
    first[0] = first[1] = at[0] = at[1] = 0, last[0] = 127, last[1] = 7;
    rests = wasCut = false, opened = 0;
  }
  /// Two frames of this panel at its slowest oscillator, section 6.3 and table 9-1: FOSC / (D * K * MUX), at least 620 kHz with the code 8.
  /// The data sheet has no number for the codes below. The half is the assumption of the driver and proves nothing about a real panel.
  double twoFramesMs() const { return 2.0 * ((clock & 15) + 1) * (2 * ((precharge & 15) + (precharge >> 4)) + 99) * (mux + 1) / (clock >> 4 < 8 ? 310.0 : 620.0); }
  bool lit(int x, int y) const { return ((ram[y / 8][x] >> (y % 8)) & 1) != 0; }

  /// One write on the bus without the address. The caller has compared the address. With `isCut` a bus error has kept the rest away. A
  /// command that lacks bytes then waits for them over the Stop, because the data sheet does not say that a Stop ends it.
  void write(const uint8_t* data, size_t size, bool isCut = false) {
    if (size < 2) return isCut ? void() : forbid("a write without a byte after the control byte", 0);
    if (data[0] == 0x40) {
      for (size_t i = 1; i < size; ++i) store(data[i]);
    } else if (data[0] == 0x00) {
      for (size_t i = 1; i < size; ++i) {
        open[opened++] = data[i];
        if (opened <= argumentsOf(open[0])) continue;
        command(open);
        opened = 0, wasCut = false;
      }
      wasCut = opened > 0 && (wasCut || isCut);
      if (opened > 0 && !wasCut) forbid("a command without all its bytes", open[0]);
    } else {
      forbid("control byte", data[0]);
    }
  }

 private:
  uint8_t first[2], last[2], at[2];  // window and pointer: column, page
  uint32_t restsSince = 0;
  bool rests;
  uint8_t open[8];                   // the bytes of a command up to now
  size_t opened;
  bool wasCut;                       // and it got arguments that nobody meant: nothing is forbidden, and the panel takes them

  void forbid(const char* what, unsigned byte) {
    if (wasCut) return;
    char text[80];
    std::snprintf(text, sizeof(text), "%s (0x%02X)", what, byte);
    if (forbidden.empty()) forbidden = text;
  }
  bool mustRest() const { return rests && nowMs - restsSince < twoFramesMs(); }

  void store(uint8_t byte) {
    if (scrolls) forbid("RAM access while it scrolls", byte);              // AP 1.3.4
    if (mustRest()) forbid("RAM access within two frames", byte);          // AP 1.3.6
    if (mode != 0x00) forbid("this model only knows horizontal addressing", mode);
    ram[at[1] & 7][at[0] & 127] = byte;
    ++dataBytes;
    if (++at[0] > last[0]) {
      at[0] = first[0];
      if (++at[1] > last[1]) at[1] = first[1];
    }
  }
  static size_t argumentsOf(uint8_t c) {
    switch (c) {
      case 0x20: case 0x23: case 0x81: case 0x8D: case 0xA8: case 0xAD: case 0xD3: case 0xD5: case 0xD6: case 0xD9: case 0xDA: case 0xDB: return 1;
      case 0x21: case 0x22: case 0xA3: return 2;
      case 0x26: case 0x27: case 0x2C: case 0x2D: return 6;
      case 0x29: case 0x2A: return 7;
      default: return 0;
    }
  }
  void window(int which, const uint8_t* c, uint8_t most) {
    if (c[1] > c[2] || c[2] > most) forbid("window", c[0]);
    first[which] = at[which] = c[1];
    last[which] = c[2];
  }
  /// page, endPage, column, endColumn of the four kinds of scroll
  void range(const uint8_t* c, uint8_t page, uint8_t endPage, uint8_t column, uint8_t endColumn) {
    if (scrolls) forbid("scroll setup while it scrolls", c[0]);            // AP 1.3.1, 1.3.4
    if (page > endPage || endPage > 7 || column > endColumn || endColumn > 127) forbid("scroll range", c[0]);
  }
  void contentScroll(const uint8_t* c) {
    range(c, c[2], c[4], c[5], c[6]);
    if (c[1] != 0x00 || c[3] != 0x01 || c[5] == c[6]) forbid("content scroll setup", c[0]);
    if (mustRest()) forbid("two content scrolls within two frames", c[0]);
    rests = true, restsSince = nowMs;
    ++contentScrolls;
    for (int page = c[2] & 7; page <= (c[4] & 7); ++page) {
      for (int step = 0; step < (c[6] & 127) - c[5]; ++step) {
        const int x = c[0] == 0x2D ? c[5] + step : (c[6] & 127) - step;
        ram[page][x] = ram[page][c[0] == 0x2D ? x + 1 : x - 1];
      }
      ram[page][(c[0] == 0x2D ? c[6] : c[5]) & 127] = 0xC3;                // nobody says what stands in the new column
    }
  }
  void set(uint8_t& place, uint8_t value, bool isAllowed, const char* what) {
    if (!isAllowed) forbid(what, value);
    place = value;
  }
  void command(const uint8_t* c) {
    const uint8_t a = argumentsOf(c[0]) > 0 ? c[1] : 0;
    switch (c[0]) {
      case 0x20: set(mode, a, a <= 2, "addressing mode"); break;
      case 0x21: window(0, c, 127); break;
      case 0x22: window(1, c, 7); break;
      case 0x23: set(fade, a, (a & 0x30) != 0x10 && a <= 0x3F, "fade mode"); break;
      case 0x26: case 0x27:
        range(c, c[2], c[4], c[5], c[6]);
        if (a != 0 || c[3] > 7) forbid("scroll setup", c[0]);
        std::memcpy(setup, c, 7);
        if (wasCut) setup[0] = 0;
        break;
      case 0x29: case 0x2A:
        range(c, c[2], c[4], c[6], c[7]);
        if (a > 1 || c[3] > 7 || c[5] > 63 || c[5] >= rows) forbid("scroll setup", c[0]);
        std::memcpy(setup, c, 8);
        if (wasCut) setup[0] = 0;
        break;
      case 0x2C: case 0x2D: contentScroll(c); break;
      case 0x2E:
        if (scrolls) std::memset(ram, 0x5A, sizeof(ram));                  // AP 1.3.3: needs to be rewritten
        scrolls = false;
        break;
      case 0x2F: setup[0] == 0 ? forbid("scroll without setup", 0x2F) : void(scrolls = true); break;
      case 0x81: set(contrast, a, a != 0, "contrast"); break;
      case 0x8D: set(pump, a, a == 0x10 || a == 0x14 || a == 0x94 || a == 0x95, "charge pump"); break;
      case 0xA0: case 0xA1: remap = c[0] & 1; break;
      case 0xA3: set(rows, c[2], a + c[2] <= mux + 1 && startLine < c[2], "scroll area"), top = a; break;
      case 0xA4: case 0xA5: allOn = (c[0] & 1) != 0; break;
      case 0xA6: case 0xA7: inverse = (c[0] & 1) != 0; break;
      case 0xA8: set(mux, a, a >= 15 && a <= 63, "multiplex ratio"); break;
      case 0xAD: set(iref, a, (a & 0xCF) == 0, "IREF"); break;
      case 0xAE: case 0xAF: isOn = (c[0] & 1) != 0; break;
      case 0xC0: case 0xC8: scanDown = c[0] >> 3 & 1; break;
      case 0xD3: set(offset, a, a <= 63, "display offset"); break;
      case 0xD5: clock = a; break;
      case 0xD6: set(zoom, a, a <= 1, "zoom"); break;
      case 0xD9: set(precharge, a, (a & 15) != 0 && a >> 4 != 0, "pre-charge"); break;
      case 0xDA: set(comPins, a, (a & 0xCF) == 0x02, "COM pins"); break;
      case 0xDB: set(vcomh, a, (a & 0xCF) == 0, "VCOMH"); break;
      case 0xE3: break;
      default:
        if (c[0] >= 0x40 && c[0] <= 0x7F) startLine = c[0] & 63;
        else forbid("command", c[0]);
    }
  }
};
