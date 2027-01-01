"""Tests the plans of run_ssd1315_hil.py on this PC, against the shipped console with a model of the panel. Needs g++ (or CXX).
Usage: python tools/test_ssd1315_plan.py [part of a name ...], or --program FILE to build only the program."""
import os
import sys
from pathlib import Path

from testkit.plan_test import SETTINGS, Run, main

ROOT = Path(__file__).resolve().parents[1]
CONSOLE, BOARD, BUS, PROGRAM = "examples/common/Ssd1315Console.cpp", "examples/common/BoardConfig.h", "test/test_console/ModelBus.h", "test/hil/program.cpp"
COMMIT = "0123456789abcdef0123456789abcdef01234567"         # of program.cpp
KEPT = (SETTINGS,)
START = "  console.start();\n"
PROBE = "address == chip_.address ? testkit::I2cCause::Ok"   # of the model, who answers a probe


def lie(name, args="Call&"):
    """The command says that it has worked, and has done nothing."""
    return dict(file=CONSOLE, old=f"Result {name}({args}) {{", new=f"Result {name}(Call& call) {{\n  call.effect(Effect::Changed);\n  if (true) return {{}};\n  [[maybe_unused]] Call& c = call;")


def bus(code):
    """What the bus does by itself before a transfer."""
    return dict(file=PROGRAM, old=START, new=f"  bus.beforeTransfer = [&](uint32_t transfer) {{ static int n = 0; (void)transfer; {code} }};\n{START}")


def line(code):
    """What the serial line of the ESP32 does."""
    return dict(file=PROGRAM, old="  Port port;", new=f"  struct : Port {{ {code} }} port;")


SOAK = "chip.contrast == 200 && chip.remap && chip.scanDown && chip.rows == 40 && chip.isOn"     # only in the soak, and there not in its first transfers
RUNS = [
    # ---------------------------------------------------------------- good boards
    Run("good panel", arguments=KEPT),
    Run("panel at 0x3D", BOARD, "#define SSD1315_I2C_ADDRESS 0x3C", "#define SSD1315_I2C_ADDRESS 0x3D", bench=dict(probe=dict(addr="0x3d")), arguments=KEPT),
    Run("another device on the bus", BUS, PROBE, "address == chip_.address || address == 0x3D ? testkit::I2cCause::Ok",
        bench=dict(other_devices=[{"addr": "0x3D", "name": "second panel", "general_call_ok": True}]), arguments=KEPT),
    Run("a board with other settings", BOARD, "  return config;", "  config.contrast = 30, config.flipX = config.flipY = true, config.prechargePhase2 = 15;\n  return config;", arguments=KEPT),
    # the first newline of the runner must not end this line
    Run("a half typed cmd a5 confirm waits", **line('int read() override { static const char* typed = "cmd a5 confirm"; return *typed ? *typed++ : ProgramPort::read(); }'), arguments=KEPT),
    Run("an old picture and old settings", PROGRAM, START, f"{START}  console.display.fill(), (void)console.display.recover(), (void)console.display.setContrast(9), (void)console.display.setInvert(true);\n"),
    Run("after a typed invalidate and addr", PROGRAM, START, f"{START}  console.display.invalidatePanelState(), console.selected = 0x3D;\n"),
    Run("nothing is allowed", options=()),
    # nobody looks. On Windows the empty input of this test is taken for a keyboard, and each question waits 300 s
    *([] if os.name == "nt" else [Run("the plan picture without a person", options=("--full", "--plan", "picture"), found_by="person_open")]),
    # ---------------------------------------------------------------- the console says something that is not true
    Run("contrast sends nothing", **lie("setContrast", "Call& c"), found_by="readback"),
    Run("recover sends nothing", **lie("recover"), found_by="readback"),
    Run("scroll stop sends nothing", **lie("scrollStop"), found_by="scroll"),
    Run("display off sends nothing", **lie("setPower", "Call& c"), found_by="power"),
    Run("cfg shows the old inversion", CONSOLE, 'c.value("invert", onOff(s.invert));', 'c.value("invert", onOff(app->board.panel.invert));', "invert"),
    Run("status does not see a bright picture", CONSOLE, 'c.value("bright", yesNo(app->isBright));', 'c.value("bright", "no");', "allon"),
    Run("OK before the panel has the picture", CONSOLE, "return s.ok() ? oled().waitFlush(now()) : s;\n}\n/// Draws", "return s;\n}\n/// Draws", "shapes"),
    Run("a bright picture stays", CONSOLE, "return app->isBright && now() - app->brightSince >= BRIGHT_MS;", "return false;", "bright"),
    Run("off keeps the contrast", CONSOLE, "Status dark() { return restart(setup(app->used, allPages())); }",
        "Status dark() {\n  ssd::Config c = setup(app->used, allPages());\n  c.contrast = oled().getConfig().contrast;\n  return restart(c);\n}", "restore"),
    Run("buffer shows a wrong column", CONSOLE, 'c.value("column", x, plain());', 'c.value("column", x / 2, plain());', "start"),
    Run("line draws another line", CONSOLE, "d.drawLine(at(c, 0), at(c, 1), at(c, 2), at(c, 3), c.isOn(4));", "d.drawLine(at(c, 0), at(c, 1), at(c, 3), at(c, 2) - 1, c.isOn(4));", "shapes"),
    Run("flushrect sends nothing", CONSOLE, "s = oled().requestFlushRect(at(c, 0), at(c, 1), at(c, 2), at(c, 3));", "s = oled().requestFlushRect(0, 0, 0, 0);", "flush"),
    Run("a refused drawing comes later", CONSOLE, "    if (!s.ok()) return s;\n    draw(d);\n", "    draw(d);\n    if (!s.ok()) return s;\n", "scroll"),
    Run("the picture of a page buffer is not whole", CONSOLE, "app->painted.add(d.getBuffer(), std::min(size, rest));", "if (!app->painted.lit) app->painted.add(d.getBuffer(), std::min(size, rest));", "parts"),
    Run("cmd without a confirm", CONSOLE, """Row("cmd", "<data:hex 1..32>", Class::Load,""", """Row("cmd", "<data:hex 1..32>", Class::Bus,""", "help"),
    Run("addr works at once", CONSOLE, "app->selected = c.choice(0) ? 0x3D : 0x3C;", "app->selected = c.choice(0) ? 0x3D : 0x3C;\n  (void)oled().attach(setup(app->selected, allPages()));", "start"),
    Run("own poll sends one transfer", CONSOLE, "oled().pollOperation(now(), byteAt(c, 0))", "oled().pollOperation(now(), byteAt(c, 0) ? 1 : 0)", "scroll"),
    Run("selftest does not put the contrast back", CONSOLE, "  Status s = restart(config);\n  if (s.ok() && !before.pageBufferMode) {", "  ssd::Config other = config;\n  other.contrast = 1;\n  Status s = restart(other);\n  if (s.ok() && !before.pageBufferMode) {", "selftest"),
    Run("stress sends one picture less", CONSOLE, "for (uint32_t i = 0; i < count && c.keepGoing(); ++i) {\n    const uint32_t begin", "for (uint32_t i = 1; i < count && c.keepGoing(); ++i) {\n    const uint32_t begin", "pictures"),
    Run("stress does not stop", CONSOLE, "i < count && c.keepGoing(); ++i) {\n    const uint32_t begin", "i < count && (c.keepGoing(), true); ++i) {\n    const uint32_t begin", "no_done"),
    # ---------------------------------------------------------------- bus, ESP32 or line do something wrong
    Run("a device that the bench file does not name", BUS, PROBE, "address == chip_.address || address == 0x50 ? testkit::I2cCause::Ok", "bus"),
    Run("the panel answers at the other address", BOARD, "#define SSD1315_I2C_ADDRESS 0x3C", "#define SSD1315_I2C_ADDRESS 0x3D", "chip"),
    Run("no panel", PROGRAM, START, f"  bus.isDead = true;\n{START}", "chip"),
    Run("a panel of another size", BOARD, "  return config;", "  config.height = 32;\n  return config;", "start"),
    Run("one lost transfer in the soak", **bus(f"if ({SOAK} && ++n == 300) bus.failFrom = transfer, bus.failures = 1;"), found_by="pictures", is_short=True, arguments=KEPT),
    Run("a transfer takes 6 s", **bus("if (chip.contrast == 200 && ++n == 9) std::this_thread::sleep_for(std::chrono::seconds(6));"), found_by="no_done"),
    Run("the ESP32 starts again", PROGRAM, "  port.run([&] {\n    console.poll();", """  while (bus.transfers < 900) console.poll();
  Ssd1315Console second({port, bus, console.board.commit, "clean", board::panel()});
  second.start();
  port.run([&] {
    second.poll();""", "restart"),
    # the second byte of a record. Without the end of its line the runner waits for the record and says no_done
    Run("a byte is lost", **line("""size_t sent = 0;
    bool isLost = false;
    size_t write(const char* data, size_t size) override {
      sent += size;
      if (isLost || sent < 90000 || *data != '@') return ProgramPort::write(data, size);
      isLost = true;
      return ProgramPort::write(data, 1) + ProgramPort::write(data + 2, size - 2) + 1;
    }"""), found_by="stream"),
    Run("the firmware is from another commit", PROGRAM, '"0123456789abcdef', '"1123456789abcdef', "identity"),
    # ---------------------------------------------------------------- what happens after the answer to a command
    Run("Ctrl+C while the panel is bright", stop=("ctrl_c", "fill"), arguments=KEPT),
    Run("Ctrl+C after raw bytes", stop=("ctrl_c", "cmd a5a7ae2e confirm"), arguments=KEPT),
    Run("port lost while it scrolls", stop=("port_lost", "scrollh left 0 7 7"), arguments=KEPT),
    Run("port lost after shutdown", stop=("port_lost", "shutdown"), arguments=KEPT),
    Run("port lost with the driver at the other address", stop=("port_lost", "own attach"), arguments=KEPT),
    Run("port lost with one page of RAM", stop=("port_lost", "init 1"), arguments=KEPT),
    Run("runner killed with other settings", stop=("restore-from", "fade blink 15"), arguments=KEPT),
    Run("runner killed without a driver", stop=("restore-from", "own detach"), arguments=KEPT),
    Run("runner killed while an operation waits", stop=("release", "own poll 0"), arguments=KEPT),
]

if __name__ == "__main__":
    sys.exit(main(ROOT, "tools/run_ssd1315_hil.py", "docs/hil/bench.example.json", RUNS, COMMIT, options=("--full", "--soak-cycles", "2"),
                  sources=["src/SSD1315.cpp", "examples/common/testkit/testkit_console.cpp", CONSOLE, PROGRAM],
                  flags=["-std=c++17", "-O1", "-Iinclude", "-Iexamples", "-Iexamples/common/testkit"],
                  never_sent=["command color <on|off>"], args=sys.argv[1:]))
