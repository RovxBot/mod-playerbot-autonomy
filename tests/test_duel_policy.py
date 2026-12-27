"""Compile the live duel-selection and lifecycle policy for both supported standards."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class DuelPolicyTests(unittest.TestCase):
    def test_policy_and_missing_capability(self):
        for standard in ("c++17", "c++20"):
            with self.subTest(standard=standard), tempfile.TemporaryDirectory() as tmp:
                binary = Path(tmp) / "duel-policy-tests"
                args = [os.environ.get("CXX", "c++"), f"-std={standard}", "-Wall",
                        "-Wextra", "-Werror", "-pedantic", "-I", str(ROOT / "src")]
                subprocess.run(args + [str(ROOT / "tests/DuelPolicyTests.cpp"), "-o", str(binary)],
                               check=True)
                subprocess.run([str(binary)], check=True)
                # A missing optional capability must compile and stay inert.
                subprocess.run(args + ["-I", str(ROOT / "tests/runtime_fakes"), "-c",
                                       str(ROOT / "src/Social/DuelRuntime.cpp"), "-o",
                                       str(Path(tmp) / "dormant.o")], check=True)
                # Exercise the actual scheduler, with core, guild and lease
                # adapters replaced by deterministic boundary fakes.
                for header in ("BotDuel", "Guild", "GuildMgr", "Guild/GuildRuntime",
                               "ObjectAccessor", "Operations/OperationRuntime",
                               "Player", "WorldSession", "Log"):
                    path = Path(tmp) / f"{header}.h"
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text('#include "DuelRuntimeFakes.h"\n')
                subprocess.run([os.environ.get("CXX", "c++"), f"-std={standard}", "-Wall",
                                "-Wextra", "-Werror", "-pedantic", "-I", tmp, "-I", str(ROOT / "tests"),
                                "-I", str(ROOT / "src"), str(ROOT / "tests/DuelRuntimeTests.cpp"),
                                "-o", str(binary)], check=True)
                subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
