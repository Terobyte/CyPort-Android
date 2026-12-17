#!/usr/bin/env python3
"""GoogleTest of the indexed draw split (runtime/graphics/metal/indexed_draw_split.hpp, Mesa issue 17166) on this PC
(zig c++). Header-only code: one test file, no runtime objects.

    python tests/test_draw_split/run_draw_split_test.py [--build-only]
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEST_DIR = Path(__file__).resolve().parent
WORK = ROOT / "work" / "draw_split_test"

sys.path.insert(0, str(ROOT / "tools"))
import toolchain  # noqa: E402

TC = toolchain.find()
GTEST = TC.ndk / "sources" / "third_party" / "googletest"


def run(cmd: list, check: bool = True) -> subprocess.CompletedProcess:
    str_cmd = [str(c) for c in cmd]
    print(">>", " ".join(str_cmd[:6]), "...", flush=True)
    return subprocess.run(str_cmd, check=check)


def build() -> Path:
    zig = shutil.which("zig")
    if not zig:
        raise SystemExit("zig not found")
    # Windows keeps its cross target; elsewhere (macOS, Linux) the test runs natively.
    target = ["-target", "x86_64-windows-gnu"] if sys.platform == "win32" else []
    work = WORK if sys.platform == "win32" else WORK / "host"
    work.mkdir(parents=True, exist_ok=True)
    objs = []
    for name in ("gtest-all", "gtest_main"):
        obj = work / f"{name}.o"
        if not obj.exists():
            run([zig, "c++", *target, "-std=c++20", "-O2", "-I", GTEST / "include", "-I", GTEST,
                 "-c", GTEST / "src" / f"{name}.cc", "-o", obj])
        objs.append(obj)
    exe = work / ("draw_split_test.exe" if sys.platform == "win32" else "draw_split_test")
    run([zig, "c++", *target, "-std=c++20", "-O1", "-Wall", "-Wextra", "-I", GTEST / "include",
         TEST_DIR / "draw_split_test.cpp", *objs, "-o", exe])
    return exe


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-only", action="store_true")
    args = ap.parse_args()
    exe = build()
    if args.build_only:
        print(f"Built {exe}")
        return 0
    return run([exe, "--gtest_color=no"], check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
