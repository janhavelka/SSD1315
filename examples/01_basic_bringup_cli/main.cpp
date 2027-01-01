// Diagnostic console of the SSD1315 on Arduino. Its commands are in examples/common/Ssd1315Console.cpp.
#include <Arduino.h>
#include <Wire.h>  // PlatformIO looks for libraries only in this folder

#include "../common/BoardConfig.h"
#include "../common/Ssd1315Console.h"
#include "../common/testkit/testkit_i2c_port.h"
#include "../common/testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
Ssd1315Console console({port, bus, SSD1315::GIT_COMMIT, SSD1315::GIT_STATUS, board::panel()});
}  // namespace

void setup() {
  port.begin();
  (void)bus.begin(board::I2C_SDA, board::I2C_SCL);  // the console tells an error
  console.start();
}

void loop() { console.poll(); }
