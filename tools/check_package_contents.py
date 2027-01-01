#!/usr/bin/env python3
"""Validate generated PlatformIO package contents for SSD1315 releases."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys
import tarfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
RELEASE_EVIDENCE_PATH = "docs/SSD1315_HARDWARE_VALIDATION.md"
RELEASE_EVIDENCE_HEADING = "### COM21, ESP32-S3 N16R8, 2026-07-31"

REQUIRED_SUFFIXES = {
    "library.json",
    "README.md",
    "CHANGELOG.md",
    "CONTRIBUTING.md",
    "SECURITY.md",
    "LICENSE",
    "Doxyfile",
    "include/SSD1315.h",
    "include/ssd1315/CommandTable.h",
    "include/ssd1315/Config.h",
    "include/ssd1315/SSD1315.h",
    "include/ssd1315/Status.h",
    "include/ssd1315/Version.h",
    "scripts/pio.cmd",
    "src/SSD1315.cpp",
    "docs/DOCUMENTATION.md",
    "docs/RELEASING.md",
    "docs/IDF_PORT.md",
    "docs/SSD1315_CONTROLLER_REFERENCE.md",
    "docs/SSD1315_HARDWARE_VALIDATION.md",
    "docs/SSD1315_HIL_RUNBOOK.md",
    "docs/hil/bench.example.json",
    "docs/extracted-md/00_document_inventory.md",
    "docs/extracted-md/01_chip_overview.md",
    "docs/extracted-md/02_pinout_and_signals.md",
    "docs/extracted-md/03_electrical_and_timing.md",
    "docs/extracted-md/04_protocol_commands_and_transactions.md",
    "docs/extracted-md/05_register_map.md",
    "docs/extracted-md/06_modes_interrupts_status_and_faults.md",
    "docs/extracted-md/07_initialization_reset_and_operational_notes.md",
    "docs/extracted-md/08_variant_differences_and_open_questions.md",
    "CMakeLists.txt",
    "idf_component.yml",
    "examples/README.md",
    "examples/01_basic_bringup_cli/main.cpp",
    "examples/common/BoardConfig.h",
    "examples/common/Ssd1315Bus.h",
    "examples/common/Ssd1315Console.cpp",
    "examples/common/Ssd1315Console.h",
    "examples/common/testkit/testkit_console.cpp",
    "examples/common/testkit/testkit_console.h",
    "examples/common/testkit/testkit_git.cmake",
    "examples/common/testkit/testkit_i2c.h",
    "examples/common/testkit/testkit_i2c_port.h",
    "examples/common/testkit/testkit_port.h",
    "examples/espidf_basic/CMakeLists.txt",
    "examples/espidf_basic/components/SSD1315/CMakeLists.txt",
    "examples/espidf_basic/main/CMakeLists.txt",
    "examples/espidf_basic/main/main.cpp",
    "examples/espidf_basic/sdkconfig.defaults",
    "examples/espidf_basic/sdkconfig.defaults.esp32s2",
    "examples/espidf_basic/sdkconfig.defaults.esp32s3",
    "tools/run_ssd1315_hil.py",
    "tools/testkit/__init__.py",
}

FORBIDDEN_PARTS = {
    ".git",
    ".pio",
    "__pycache__",
    "docs/doxygen",
    "docs/pdf-extracted-md",
    "docs/reports",
    "hil_logs",
}

FORBIDDEN_SUFFIXES = {
    "docs/SSD1315_datasheet.pdf",
    "docs/Wisevision_X096-2864KSWPG01-H30_module_spec.pdf",
}


def fail(message: str) -> None:
    print(f"Package contents FAILED: {message}")
    raise SystemExit(1)


def load_expected_archive() -> pathlib.Path:
    version = load_source_version()
    archive = ROOT / f"SSD1315-{version}.tar.gz"
    if not archive.exists():
        fail(
            f"expected archive not found: {archive.name}; run 'pio pkg pack' "
            "(or '.\\scripts\\pio.cmd pkg pack' on Windows)"
        )
    return archive


def load_source_version() -> str:
    library_json = ROOT / "library.json"
    with library_json.open("r", encoding="utf-8") as handle:
        data = json.load(handle)
    version = str(data.get("version", "")).strip()
    if not version:
        fail("library.json does not contain a version")
    return version


def normalize(name: str) -> str:
    return name.replace("\\", "/").lstrip("./")


def require_pattern(text: str, pattern: str, label: str) -> None:
    if re.search(pattern, text, re.MULTILINE) is None:
        fail(f"{label} does not match expected version metadata")


def validate_version_texts(version: str, files: dict[str, str], label_prefix: str) -> None:
    try:
        major, minor, patch = (int(part) for part in version.split("."))
        expected_code_int = major * 10000 + minor * 100 + patch
    except (IndexError, ValueError):
        fail(f"library.json version is not MAJOR.MINOR.PATCH: {version}")

    library_data = json.loads(files["library.json"])
    if str(library_data.get("version", "")).strip() != version:
        fail(f"{label_prefix}library.json version does not match {version}")

    require_pattern(files["idf_component.yml"],
                    rf'^version:\s*["\']?{re.escape(version)}["\']?\s*$',
                    f"{label_prefix}idf_component.yml")
    require_pattern(files["Doxyfile"], rf'^PROJECT_NUMBER\s*=\s*"{re.escape(version)}"\s*$',
                    f"{label_prefix}Doxyfile")
    require_pattern(files["include/ssd1315/Version.h"],
                    rf'#define\s+SSD1315_VERSION_STRING\s+"{re.escape(version)}"',
                    f"{label_prefix}Version.h version string")
    require_pattern(files["include/ssd1315/Version.h"],
                    rf'static\s+constexpr\s+uint32_t\s+VERSION_CODE\s*=\s*{expected_code_int}\s*;',
                    f"{label_prefix}Version.h version code")


def validate_release_evidence(files: dict[str, str], label_prefix: str) -> None:
    """Require the accepted dated COM21 record in the hardware ledger."""
    suffix = RELEASE_EVIDENCE_PATH
    current = files[suffix]
    if "SOAK_PENDING_REPLACE" in current or "IN_PROGRESS_DO_NOT_RELEASE" in current:
        fail(f"{label_prefix}{suffix} still contains a release blocker")
    sections = re.findall(
        rf"^{re.escape(RELEASE_EVIDENCE_HEADING)}[ \t]*\r?\n(.*?)(?=^ {{0,3}}#{{1,3}}(?:[ \t]|$)|\Z)",
        current, re.MULTILINE | re.DOTALL,
    )
    if len(sections) != 1:
        fail(f"{label_prefix}{suffix} must contain one dated COM21 evidence section")
    # Scope the original release requirements to the accepted dated record;
    # another run elsewhere in the ledger cannot supply missing evidence.
    for token in ("55.03.311", "97,000 operations", "3,612.265"):
        if token not in sections[0]:
            fail(f"{label_prefix}dated COM21 record missing evidence token '{token}'")


def read_source_files() -> dict[str, str]:
    paths = {
        "library.json": ROOT / "library.json",
        "idf_component.yml": ROOT / "idf_component.yml",
        "Doxyfile": ROOT / "Doxyfile",
        "include/ssd1315/Version.h": ROOT / "include" / "ssd1315" / "Version.h",
        RELEASE_EVIDENCE_PATH: ROOT / RELEASE_EVIDENCE_PATH,
    }
    return {name: path.read_text(encoding="utf-8", errors="replace")
            for name, path in paths.items()}


def find_member_name(members: set[str], suffix: str) -> str:
    matches = sorted(name for name in members if name.endswith(suffix))
    if not matches:
        fail(f"missing required file: {suffix}")
    if len(matches) > 1:
        fail(f"multiple archive members match {suffix}: {', '.join(matches[:4])}")
    return matches[0]


def read_archive_texts(tar: tarfile.TarFile, members: set[str]) -> dict[str, str]:
    files = {}
    for suffix in ("library.json", "idf_component.yml", "Doxyfile",
                   "include/ssd1315/Version.h",
                   RELEASE_EVIDENCE_PATH):
        member_name = find_member_name(members, suffix)
        extracted = tar.extractfile(member_name)
        if extracted is None:
            fail(f"archive member is not a regular file: {member_name}")
        files[suffix] = extracted.read().decode("utf-8", errors="replace")
    return files


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", help="Explicit package archive to validate")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    version = load_source_version()
    source_files = read_source_files()
    validate_version_texts(version, source_files, "source ")
    validate_release_evidence(source_files, "source ")
    archive = pathlib.Path(args.archive).resolve() if args.archive else load_expected_archive()
    if not archive.exists():
        fail(f"archive not found: {archive}")
    with tarfile.open(archive, "r:gz") as tar:
        members = {normalize(member.name) for member in tar.getmembers()}

        missing = []
        for suffix in sorted(REQUIRED_SUFFIXES):
            if not any(name.endswith(suffix) for name in members):
                missing.append(suffix)
        if missing:
            fail("missing required files: " + ", ".join(missing))

        forbidden_hits = []
        for name in members:
            parts = set(name.split("/"))
            if (parts & FORBIDDEN_PARTS or
                    any(part in name for part in FORBIDDEN_PARTS) or
                    any(name.endswith(suffix) for suffix in FORBIDDEN_SUFFIXES)):
                forbidden_hits.append(name)
        if forbidden_hits:
            fail("forbidden build/internal paths in archive: " + ", ".join(sorted(forbidden_hits)[:8]))

        if archive.name != f"SSD1315-{version}.tar.gz":
            fail(f"archive name {archive.name} does not match library.json version {version}")
        archive_files = read_archive_texts(tar, members)
        validate_version_texts(version, archive_files, "archive ")
        validate_release_evidence(archive_files, "archive ")

    print(f"Package contents PASSED ({archive.name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
