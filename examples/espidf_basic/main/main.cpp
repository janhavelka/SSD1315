// Diagnostic console of the SSD1315 on ESP-IDF. Its commands are in examples/common/Ssd1315Console.cpp.
#include "BoardConfig.h"
#include "Ssd1315Console.h"
#include "testkit/testkit_i2c_port.h"
#include "testkit/testkit_port.h"

namespace {
testkit::BoardPort port;
testkit::BoardI2c bus;
Ssd1315Console console({port, bus, SSD1315::GIT_COMMIT, SSD1315::GIT_STATUS, board::panel()});
}  // namespace

extern "C" void app_main() {
  port.begin();
  (void)bus.begin(board::I2C_SDA, board::I2C_SCL);  // the console tells an error
  console.start();
  while (true) console.poll();
}
