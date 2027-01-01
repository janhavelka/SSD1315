#!/usr/bin/env python3
"""Rules of the examples that no compiler sees.

The table of the console proves its commands at compile time, the test test_console runs them.
"""
from __future__ import annotations

import configparser
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARDUINO_MAIN = "examples/01_basic_bringup_cli/main.cpp"
IDF_MAIN = "examples/espidf_basic/main/main.cpp"
# The shared parts in testkit/ are the only code that touches Wire, i2c_master.h or a serial port.
OWN_TRANSPORT = r"\bWire\.(?!h>)|TwoWire|endTransmission|i2c_master|driver/i2c|Serial\.(?:read|available)|getchar|fgets"


def fail(msg: str) -> None:
    print(f"CLI contract FAILED: {msg}")
    raise SystemExit(1)


def read(name: str) -> str:
    path = ROOT / name
    if not path.is_file():
        fail(f"missing {name}")
    return path.read_text(encoding="utf-8")


def main() -> int:
    for path in (ROOT / "examples").rglob("*"):
        if "testkit" in path.parts or "build" in path.parts or path.suffix not in (".cpp", ".h"):
            continue
        name = path.relative_to(ROOT).as_posix()
        code = re.sub(r"//.*", "", read(name))
        if found := re.search(OWN_TRANSPORT, code):
            fail(f"{name} must use the shared bus and port, not {found.group()!r}")
        if re.search(r"while\s*\(\s*!\s*Serial", code):
            fail(f"{name} must not wait for Serial: on the ESP32-S2 it stays false without RTS")

    for name in (ARDUINO_MAIN, IDF_MAIN):
        text = read(name)
        for token in ("Ssd1315Console console({port, bus, SSD1315::GIT_COMMIT, SSD1315::GIT_STATUS, board::panel()});",
                      "console.start();", "console.poll();"):
            if token not in text:
                fail(f"{name} must run the shared console: {token!r}")
        if len(text.splitlines()) > 40:
            fail(f"{name} must stay thin, commands belong into Ssd1315Console.cpp")

    # DTR only with TinyUSB, which sends nothing without it. For all others DTR and RTS select reset and boot mode.
    config = configparser.ConfigParser(inline_comment_prefixes=(";",))
    config.read_string(read("platformio.ini"))
    if (config["env"]["monitor_rts"], config["env"]["monitor_dtr"], config["env"]["monitor_eol"]) != ("0", "0", "LF"):
        fail("[env] must have monitor_rts = 0, monitor_dtr = 0 and monitor_eol = LF")
    for section in config.sections():
        if not section.startswith("env:"):
            continue
        env = config[section]
        if env.get("monitor_rts", "0") != "0" or env.get("monitor_eol", "LF") != "LF":
            fail(f"[{section}] must not change monitor_rts or monitor_eol")
        if (env.get("monitor_dtr", "0") == "1") != ("ARDUINO_USB_MODE=0" in env.get("build_flags", "")):
            fail(f"[{section}] needs monitor_dtr = 1 with ARDUINO_USB_MODE=0, and only then")

    if "releases/download/55.03.311/platform-espressif32.zip" not in config["dependency_pins"]["platform"]:
        fail("the Arduino platform must be pinned to 55.03.311")
    s3 = config["env:esp32s3dev"]
    if s3["board"] != "esp32-s3-devkitc1-n16r8":
        fail("[env:esp32s3dev] must use the board esp32-s3-devkitc1-n16r8")
    if stale := [key for key in s3 if key.startswith(("board_build.", "board_upload."))] or "-mfix-esp32-psram-cache-issue" in s3["build_flags"]:
        fail(f"[env:esp32s3dev] must not override the data of its board: {stale}")

    if "diagnostic tool, not a template for a shared bus" not in " ".join(read("README.md").split()):
        fail("README must say what the console is not")

    print("CLI contract PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
