// The shipped console with a model of the panel as a program on stdin and stdout, in real time.
// tools/test_ssd1315_plan.py runs the plan against it. Usage: program [file for the settings]
#include <cstdio>
#include <thread>

#include "../test_console/ModelBus.h"
#include "common/BoardConfig.h"
#include "common/Ssd1315Console.h"
#include "common/testkit/testkit_program.h"

/// The time of the console, the driver and the model. A slow PC can stop this program at any place, and the driver must not take that for a slow
/// bus. So time passes only here: 1 ms for a transfer, as on a board with the tick of 1 ms, else what the PC has slept, as the runner waits in
/// real time. A transfer also takes 1 ms of the PC or more, so a long job lasts until the runner cancels it.
struct Port : testkit::ProgramPort {
  const uint32_t* transfers = nullptr;
  uint32_t seen = 0, time = ProgramPort::now();
  uint32_t now() override { return time; }
  void sleep() override {
    const uint32_t begin = ProgramPort::now();
    if (!transfers || seen == *transfers) {
      ProgramPort::sleep();
      time += ProgramPort::now() - begin;
      return;
    }
    seen = *transfers;
    while (ProgramPort::now() == begin) std::this_thread::yield();
    ++time;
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
    const std::string line = settingsOf(chip) + " selected " + std::to_string(console.selected) + " used " + std::to_string(console.display.isAttached() ? console.display.getConfig().i2cAddress : 0) + " known " + std::to_string(!console.display.controlStateDirty());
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
