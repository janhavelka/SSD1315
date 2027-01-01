#!/usr/bin/env python3
"""The ESP-IDF example runs the shared console without Arduino, and its settings open the right port."""
from __future__ import annotations

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
EXAMPLE = "examples/espidf_basic"
NO_ARDUINO = (f"{EXAMPLE}/main/main.cpp", "examples/common/Ssd1315Console.cpp", "examples/common/Ssd1315Console.h",
              "examples/common/Ssd1315Bus.h", "examples/common/BoardConfig.h")
FORBIDDEN = r"Arduino|Wire\.h|TwoWire|\bString\b|\bSerial\b|\b(?:millis|delay)\("
TOKENS = {
    f"{EXAMPLE}/main/main.cpp": ('extern "C" void app_main()',),
    f"{EXAMPLE}/main/CMakeLists.txt": (
        'set(common "../../common")', '"${common}/Ssd1315Console.cpp"', '"${common}/testkit/testkit_console.cpp"',
        'include("${common}/testkit/testkit_git.cmake")', "testkit_git(${COMPONENT_LIB} SSD1315)"),
    # The name of the component must not depend on the folder of the checkout.
    f"{EXAMPLE}/components/SSD1315/CMakeLists.txt": ("src/SSD1315.cpp", "include"),
    f"{EXAMPLE}/sdkconfig.defaults": ("CONFIG_ESP_CONSOLE_USB_CDC_RX_BUF_SIZE=256", "CONFIG_ESP_MAIN_TASK_STACK_SIZE=6144", "CONFIG_FREERTOS_HZ=1000"),
    f"{EXAMPLE}/sdkconfig.defaults.esp32s2": ("CONFIG_ESP_CONSOLE_USB_CDC=y",),
    f"{EXAMPLE}/sdkconfig.defaults.esp32s3": ("CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y",),
    "idf_component.yml": ("esp32s2", "esp32s3"),
}


def fail(msg: str) -> None:
    print(f"IDF example contract FAILED: {msg}")
    raise SystemExit(1)


def read(name: str) -> str:
    path = ROOT / name
    if not path.is_file():
        fail(f"missing {name}")
    return path.read_text(encoding="utf-8")


def main() -> int:
    for name, tokens in TOKENS.items():
        for token in tokens:
            if token not in read(name):
                fail(f"{name} missing token '{token}'")
    for name in NO_ARDUINO:
        if found := re.search(FORBIDDEN, re.sub(r"//.*", "", read(name))):
            fail(f"{name} contains Arduino token '{found.group()}'")
    if "EXTRA_COMPONENT_DIRS" in read(f"{EXAMPLE}/CMakeLists.txt"):
        fail("the example must not depend on the folder name of the checkout")
    if re.search(r"(?m)^\s*idf:\s*['\"]?>=5\.5\.5['\"]?\s*$", read("idf_component.yml")) is None:
        fail("idf_component.yml must declare the oldest tested IDF >=5.5.5")

    print("IDF example contract PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
