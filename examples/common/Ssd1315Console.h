// Diagnostic console of the SSD1315, one source for Arduino, ESP-IDF and the PC test.
#pragma once

#include <ssd1315/SSD1315.h>

#include "testkit/testkit_console.h"
#include "testkit/testkit_i2c.h"

/// What the main program gives to the console.
struct Ssd1315Board {
  testkit::Port& port;
  testkit::I2cBus& bus;
  const char* commit;     // 40 digits or "unknown"
  const char* gitStatus;  // clean, dirty or unknown
  SSD1315::Config panel;  // size, address and electrical settings. The console adds bus, clock and buffer
};

/// One object per program, because the rows of the table reach it through a pointer.
class Ssd1315Console {
 public:
  explicit Ssd1315Console(const Ssd1315Board& mainBoard);

  /// Frees the bus and starts the panel with an empty picture. Port and bus must have begun.
  void start();
  /// One turn of the loop.
  void poll();
  /// For the PC test.
  static const testkit::Row* table(size_t& rows);

  // ---------------------------------------------------------------- for the rows
  /// Tells the console what every write did. Driver and rows use the bus only through it.
  class ReportedBus final : public testkit::I2cBus {
   public:
    explicit ReportedBus(Ssd1315Console& owner) : owner_(owner) {}
    testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) override;
    testkit::I2cResult probe(uint8_t address, uint32_t limitMs) override { return owner_.board.bus.probe(address, limitMs); }
    testkit::I2cReset reset(bool nineOnes = false) override { return owner_.board.bus.reset(nineOnes); }

   private:
    Ssd1315Console& owner_;
  };
  /// The pixels that the driver has sent or will send.
  struct Picture {
    uint32_t lit = 0, crc = 0;
    void add(const uint8_t* bytes, size_t size);
  };

  const Ssd1315Board board;
  const testkit::Identity identity;
  testkit::Console console;
  ReportedBus bus;
  SSD1315::SSD1315 display;
  uint8_t selected = board.panel.i2cAddress;  // for the next init
  uint8_t used = board.panel.i2cAddress;      // of the last one
  uint32_t requestId = 0;
  Picture painted;                            // of a page buffer, which only holds a part of it
  bool isBright = false;
  uint32_t brightSince = 0;
  uint8_t frame[1024] = {};
  uint8_t saved[1024] = {};                   // the picture during a selftest
};
