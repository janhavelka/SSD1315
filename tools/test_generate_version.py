#!/usr/bin/env python3
"""Tests what scripts/generate_version.py writes into an Arduino build about Git. The hardware test compares the whole commit number."""

from __future__ import annotations

import runpy
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Environment(dict):
    """What PlatformIO gives to a post: script."""

    def Append(self, CPPDEFINES: list[tuple[str, str]]) -> None:
        self.update(CPPDEFINES)


class BuildDataTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.file = self.root / "library.json"
        shutil.copy(ROOT / "library.json", self.file)
        shutil.copytree(ROOT / "include", self.root / "include")

    def git(self, *args: str) -> str:
        who = ("-c", "user.name=test", "-c", "user.email=test@example.invalid", "-c", "commit.gpgsign=false")
        return subprocess.run(["git", *who, *args], cwd=self.root, check=True, capture_output=True, text=True).stdout.strip()

    def build_data(self) -> tuple[str, str]:
        """Commit and status as the compiler gets them."""
        env = Environment(PROJECT_DIR=str(self.root))
        runpy.run_path(str(ROOT / "scripts/generate_version.py"), {"Import": lambda name: None, "env": env, "projenv": env})
        return env["SSD1315_GIT_COMMIT"].strip('\\"'), env["SSD1315_GIT_STATUS"].strip('\\"')

    def commit(self) -> str:
        self.git("init", "-q")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "first")
        return self.git("rev-parse", "HEAD")

    def test_commit_has_all_digits_and_status_is_true(self) -> None:
        commit = self.commit()
        self.assertEqual(len(commit), 40)
        self.assertEqual(self.build_data(), (commit, "clean"))
        self.file.write_text("{}", encoding="utf-8")
        self.assertEqual(self.build_data(), (commit, "dirty"))
        (self.root / ".git/index").write_bytes(b"damaged")  # git status fails and prints nothing
        self.assertEqual(self.build_data(), (commit, "unknown"))

    def test_the_commit_of_another_repository_is_not_taken(self) -> None:
        """The library lies as a folder inside of an application."""
        shutil.copytree(self.root / "include", self.root / "lib/SSD1315/include")
        shutil.copy(self.file, self.root / "lib/SSD1315")
        self.commit()
        self.root /= "lib/SSD1315"
        self.assertEqual(self.build_data(), ("unknown", "unknown"))

    def test_without_git_nothing_is_claimed(self) -> None:
        self.assertEqual(self.build_data(), ("unknown", "unknown"))


if __name__ == "__main__":
    unittest.main()
