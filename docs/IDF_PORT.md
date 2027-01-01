# SSD1315 ESP-IDF Port

The component manifest requires ESP-IDF 5.5.5 or newer. CI builds the example for
ESP32-S2 and ESP32-S3 on ESP-IDF v5.5.5 and v6.1.

## The driver

`src/SSD1315.cpp` includes no header of Arduino or ESP-IDF. The application gives it
callbacks:

- `Config::i2cWrite` makes one transfer and returns one terminal `TransportResult`. It
  does not retry or recover. `examples/common/Ssd1315Bus.h` shows such a callback.
- `Config::i2cTimeoutMs` is the limit of one callback, possibly reduced by an operation
  deadline. It includes the time that the callback waits for a lock.
- `Config::nowMs` is the clock of calls that wait and of the health times. `begin()` and
  `recover()` need it when they wait after the panel is switched on. Cooperative
  operations use the time that the owner gives to `pollOperation()`.
- `Config::cooperativeYield` runs while such a call waits. Without it the call does not
  let other tasks run.

`i2c_master_transmit()` reports `ESP_ERR_TIMEOUT` as a timeout. All other failures are a
bus error, because ESP-IDF does not say which byte had no acknowledge.

Production firmware binds the driver inside of its own bus owner, with its own handles
and locks, and schedules `attach()` and the cooperative start, poll and result calls.
The driver never creates a bus, takes a lock, repeats a transfer, frees the bus or
touches a GPIO. `recover()` only sends the settings and the picture again.

## The example

`examples/espidf_basic` runs the diagnostic console that Arduino runs too. Its commands
are in `examples/common/Ssd1315Console.cpp`, `main.cpp` only connects port, bus and
console. `examples/README.md` says how to use it.

- The bus is the shared part `examples/common/testkit/testkit_i2c_port.h` on
  `driver/i2c_master.h`: SDA GPIO 8, SCL GPIO 9, 380 kHz. At 400 kHz the ESP32 holds SCL
  low for less than the 1300 ns of Fast mode. It has no lock, one task owns the bus.
- The console gives each transfer a limit of 50 ms. That is the limit for the framework,
  not the longest time of a transfer: the driver of the ESP32 waits for each full FIFO of
  32 bytes, for the end and for its own bus clear. One transfer of a page (129 bytes) can
  take up to 403 ms on a bad bus. This is calculated by `i2cLongestMs()` in
  `testkit_i2c.h` for a tick of 1 ms, and not measured.
- The console port comes from the `sdkconfig.defaults` files: USB Serial/JTAG on the
  ESP32-S3, USB CDC on the ESP32-S2 with a receive buffer of 256 bytes. They also set
  the tick to 1 ms, because the console lets other tasks run after each transfer.
- `examples/espidf_basic/components/SSD1315/CMakeLists.txt` gives the component the name
  `SSD1315`, whatever the folder of the checkout is called.
- `version` shows the commit and the state of the checkout, asked in every build, or
  `unknown` if Git fails.
- `Arduino.h`, `Wire.h`, `String`, `Serial` and Arduino facades are not allowed in the
  shared sources and in the ESP-IDF example. `tools/check_idf_example_contract.py`
  checks that.

Build it in an activated ESP-IDF environment:

```sh
idf.py -C examples/espidf_basic set-target esp32s3
idf.py -C examples/espidf_basic build
```

Repeat that for `esp32s2` and both versions of ESP-IDF, each with its own build folder.
An Arduino build does not prove this example. Report builds that were not run.
Compilation says nothing about hardware, see the [documentation map](DOCUMENTATION.md)
for the runbook and the ledger.
