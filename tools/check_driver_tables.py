#!/usr/bin/env python3
"""Compare the driver tables with the code.

1. Every constant and every command value of CommandTable.h and Config.h has a
   literal row in the native test.
2. The header table of writing calls names exactly the calls that write or that
   decide what a later poll writes.
3. Every chip function of the data sheet has its README row, and each row names
   existing calls or says why there is none.
4. Every declared public call has a definition.
5. The console of the examples uses every public call, or one that does the same.

The check then breaks its own input in memory. Each fault must be found.
"""
from __future__ import annotations

import collections
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = "include/ssd1315/SSD1315.h"
SOURCE = "src/SSD1315.cpp"
COMMANDS = "include/ssd1315/CommandTable.h"
CONFIG = "include/ssd1315/Config.h"
TEST = "test/test_driver/test_panel.h"
# Enumerations whose values go to the chip.
CHIP_ENUMS = ("ScrollSpeed", "FadeMode", "ComPinsConfig", "ChargePumpVoltage", "VcomhLevel",
              "IrefSelection")
CONSTANT_RE = re.compile(r"^static constexpr uint8_t (\w+)\s*=", re.MULTILINE)
ROW_RE = re.compile(r'^\s*CONSTANT\((\w+::\w+), 0x[0-9A-F]{2}, "[^"]+"\)', re.MULTILINE)
BODY_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?SSD1315::(\w+)\([^;{]*?\)(?: const)?(?: noexcept)? \{\n(.*?)^\}",
    re.MULTILINE | re.DOTALL,
)
INLINE_RE = re.compile(r"\b(\w+)\([^;{}]*\)(?: const)?\s*\{([^{}]*)\}")
CALL_RE = re.compile(r"\b(\w+)\s*\(")
NAME_RE = re.compile(r"(\w+)\(\)")
DECLARATION_RE = re.compile(r"\b(\w+)\([^;{}()]*\)(?: const)?(?: noexcept)?\s*;")
DEFINITION_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?(?:SSD1315::)?(\w+)\([^;{}()]*\)(?: const)?(?: noexcept)? \{",
    re.MULTILINE,
)
# The one write callback, and the two places that decide what a later poll writes.
CONSOLE = "examples/common/Ssd1315Console.cpp"
# Second names of a call, and the call that the console uses.
SAME_CALLS = {
    "Ok": "clearLastError",  # only used inside of it
    "pageBufferYOffset": "currentPageIndex",
    "state": "driverState",
}
WRITE_ROOTS = ("_config.i2cWrite(", "_startOperation(", "_requestFlushInternal(")

# Appendix IV of the SSD1315 data sheet Rev 1.1, read independently of the README:
# command and the call that must stand in the row. None: there is no call for it.
CHIP_FUNCTIONS = {
    "00h-0Fh, 10h-17h, B0h-B7h": None,
    "20h": None,
    "21h, 22h": "startFlush",
    "23h": "setFadeMode",
    "26h, 27h": "startScrollOperation",
    "29h, 2Ah": "startScrollOperation",
    "2Ch, 2Dh": "startContentScrollOperation",
    "2Eh, 2Fh": "stopScroll",
    "40h-7Fh": "begin",
    "81h": "setContrast",
    "8Dh": "startShutdown",
    "A0h, A1h": "setFlipX",
    "A3h": "setVerticalScrollArea",
    "A4h, A5h": "setAllPixelsOn",
    "A6h, A7h": "setInvert",
    "A8h": "begin",
    "ADh": "begin",
    "AEh, AFh": "startWake",
    "C0h, C8h": "setFlipY",
    "D3h": "begin",
    "D5h": "begin",
    "D6h": "setZoom",
    "D9h": "begin",
    "DAh": "begin",
    "DBh": "begin",
    "E3h": "probe",
    "Data": "startFlush",
    "Address": "attach",
    "RES#": None,
    "Read": None,
    "SPI, 6800, 8080": None,
}

texts: dict[str, str] = {}


class CheckFailed(Exception):
    pass


def read(path: str) -> str:
    if path not in texts:
        texts[path] = (ROOT / path).read_text(encoding="utf-8")
    return texts[path]


def without_comments(text: str) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.DOTALL)


def fail(message: str) -> None:
    raise CheckFailed(message)


def compare(what: str, expected: set[str], found: set[str]) -> None:
    if expected != found:
        fail(f"{what}: missing {sorted(expected - found)}, unknown {sorted(found - expected)}")


def check_constants() -> int:
    constants = {f"cmd::{name}" for name in CONSTANT_RE.findall(read(COMMANDS))}
    code = without_comments(read(COMMANDS) + read(CONFIG))
    for name in CHIP_ENUMS:
        body = re.search(rf"enum class {name} : uint8_t \{{([^}}]*)\}}", code)
        if body is None:
            fail(f"enumeration {name} not found")
        constants |= {f"{name}::{value}" for value in re.findall(r"(\w+)\s*(?:=[^,}]*)?(?:,|$)",
                                                                 body.group(1).strip())}
    rows = ROW_RE.findall(read(TEST))
    if len(constants) < 50 or len(rows) != len(set(rows)):
        fail("constants not found or a constant has two rows")
    compare("constants in the test table", constants, set(rows))
    return len(rows)


def public_calls() -> tuple[set[str], str]:
    text = read(HEADER)
    start = text.index("\nclass SSD1315 {")
    code = without_comments(text[start:text.index("\n private:", start)])
    declared = set(re.findall(r"\b(\w+)\([^;{]*\)(?: const)?(?: noexcept)?\s*(?:;|\{)", code))
    return declared - {"SSD1315"}, code


def writing_calls(public: set[str], header_code: str) -> set[str]:
    bodies: dict[str, str] = {}
    for name, body in BODY_RE.findall(without_comments(read(SOURCE))) + INLINE_RE.findall(header_code):
        bodies[name] = bodies.get(name, "") + body
    writers = {name for name, body in bodies.items() if any(root in body for root in WRITE_ROOTS)}
    if "_i2cWriteOnce" not in writers:
        fail("the write callback was not found in the driver source")
    while True:
        more = {name for name, body in bodies.items()
                if name not in writers and writers & set(CALL_RE.findall(body))}
        if not more:
            return writers & public
        writers |= more


def check_writers(public: set[str], header_code: str) -> int:
    rows = re.findall(r"^ \* \| (.+?) \| .+? \| .+? \|$", read(HEADER), re.MULTILINE)
    listed = [name for row in rows for name in NAME_RE.findall(row)]
    if len(listed) != len(set(listed)):
        fail("a writing call has two rows in the header table")
    compare("writing calls in the header table", writing_calls(public, header_code), set(listed))
    return len(listed)


def check_chip_functions(public: set[str]) -> int:
    helpers = set(CALL_RE.findall(without_comments(read(CONFIG))))
    section = read("README.md").split("\n## Chip Functions\n", 1)
    if len(section) != 2:
        fail("README has no chip function table")
    rows = re.findall(r"^\| (?!Command \||---)(.+?) \| (.+?) \| (.+?) \|$",
                      section[1].split("\n## ", 1)[0], re.MULTILINE)
    compare("chip functions in the README", set(CHIP_FUNCTIONS), {row[0] for row in rows})
    if len(rows) != len(CHIP_FUNCTIONS):
        fail("a chip function has two rows")
    for command, _, calls in rows:
        names = set(NAME_RE.findall(calls))
        wanted = CHIP_FUNCTIONS[command]
        if wanted is not None and wanted not in names:
            fail(f"{command}: {wanted}() is missing")
        if names - public - helpers:
            fail(f"{command}: unknown calls {sorted(names - public - helpers)}")
        if (wanted is None) != calls.startswith("No call: "):
            fail(f"{command}: neither a call nor a reason")
    return len(rows)


def check_definitions(header_code: str) -> int:
    declared = collections.Counter(DECLARATION_RE.findall(re.sub(r"\{[^{}]*\}", "{}", header_code)))
    declared -= collections.Counter({"SSD1315": 99})
    defined = collections.Counter(DEFINITION_RE.findall(without_comments(read(SOURCE))))
    if not declared or declared - defined:
        fail(f"declared without a definition: {sorted(declared - defined)}")
    return sum(declared.values())


def check_console(public: set[str]) -> int:
    used = re.findall(r"\boled\(\)\.(\w+)\(|\bd\.(\w+)\(|ssd::SSD1315::(\w+)\b", without_comments(read(CONSOLE)))
    names = {name for found in used for name in found if name} & public
    compare("public calls in the console", public, names | {
        name for name, same in SAME_CALLS.items() if same in names})
    return len(public)


def check_all() -> str:
    public, header_code = public_calls()
    return (f"{check_constants()} constants, {check_writers(public, header_code)} writing calls, "
            f"{check_chip_functions(public)} chip functions, "
            f"{check_definitions(header_code)} definitions, {check_console(public)} calls in the console")


def must_find(path: str, old: str, new: str, message: str) -> None:
    original = read(path)
    broken = re.sub(old, lambda _: new, original, count=1, flags=re.MULTILINE)
    if broken == original:
        fail(f"negative control changed nothing: {old}")
    texts[path] = broken
    try:
        check_all()
    except CheckFailed as error:
        if message not in str(error):
            fail(f"negative control for '{message}' found something else: {error}")
    else:
        fail(f"negative control not found: {message}")
    finally:
        texts[path] = original


def main() -> int:
    zoom = r"^\| D6h .*\n"
    try:
        summary = check_all()
        must_find(TEST, r"^ *CONSTANT\(cmd::SET_ZOOM,.*\n", "", "missing ['cmd::SET_ZOOM']")
        must_find(TEST, r"^ *CONSTANT\(FadeMode::BLINK,.*\n", "", "missing ['FadeMode::BLINK']")
        must_find(HEADER, r"^ \* \| probe\(\) .*\n", "", "missing ['probe']")
        must_find(HEADER, r"^ \* \| probe\(\) ", " * | probe(), clear() ", "unknown ['clear']")
        must_find("README.md", zoom, "", "missing ['D6h']")
        must_find("README.md", zoom, "| D6h | Zoom | `setFlipX()` |\n", "setZoom() is missing")
        must_find("README.md", zoom, "| D6h | Zoom | `setZoom()`, `noSuchCall()` |\n", "['noSuchCall']")
        must_find("README.md", r"^\| 00h-0Fh, 10h-17h, ", "| 00h-1Fh, ", "unknown ['00h-1Fh, B0h-B7h']")
        must_find("README.md", r"^\| RES# .*\n", "| RES# | Reset | the board |\n", "nor a reason")
        must_find(SOURCE, r"^void SSD1315::setUserPageCount\(", "void SSD1315::other(",
                  "definition: ['setUserPageCount']")
        must_find(CONSOLE, r"oled\(\)\.invalidatePanelState\(", "other(", "missing ['invalidatePanelState']")
    except CheckFailed as error:
        print(f"Driver table check FAILED: {error}")
        return 1
    print(f"Driver table check PASSED: {summary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
