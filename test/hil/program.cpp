// The shipped console with a model of the panel as a program on stdin and stdout, in real time.
// tools/test_ssd1315_plan.py runs the plan against it. Usage: program [file for the settings]
#include <cstdio>
#include <thread>

#include "../test_console/ModelBus.h"
#include "common/BoardConfig.h"
#include "common/Ssd1315Console.h"
#include "common/testkit/testkit_program.h"

/// A transfer takes 1 ms, as on a board with the tick of 1 ms. Other waits sleep, which takes up to 16 ms on Windows.
struct Port : testkit::ProgramPort {
  const uint32_t* transfers = nullptr;
  uint32_t seen = 0;
  void sleep() override {
    if (!transfers || seen == *transfers) return ProgramPort::sleep();
    seen = *transfers;
    for (const uint32_t start = now(); now() == start;) std::this_thread::yield();
  }
};

int main(int argc, char** argv) {
  Port port;
  FakePanel chip;
  chip.address = board::panel().i2cAddress;
  ModelBus bus(chip, [&] { return port.now(); });
  port.transfers = &bus.transfers;
  Ssd1315Console console({port, bus, "0123456789abcdef0123456789abcdef01234567", "clean", board::panel()});

  // One line with all that a run can change, at the start and after each change: the panel, then what console and driver know
  std::FILE* const file = argc > 1 ? std::fopen(argv[1], "w") : nullptr;
  std::string last;
  const auto note = [&] {
    if (!chip.forbidden.empty()) std::fprintf(stderr, "the data sheet forbids: %s\n", chip.forbidden.c_str());
    chip.forbidden.clear();
    const std::string line = settingsOf(chip) + " selected " + std::to_string(console.selected) + " used " + std::to_string(console.used) + " known " + std::to_string(!console.display.controlStateDirty());
    if (!file || line == last) return;
    std::fprintf(file, "%s\n", line.c_str());
    std::fflush(file);
    last = line;
  };
  console.start();
  note();
  port.run([&] {
    console.poll();
    note();
  });
}
