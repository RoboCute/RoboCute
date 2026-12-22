"""Standalone fast compiler for OGC x PhaseTree Vulkan 1.4+ compute shaders.

Compiles only ``rbc/shader/src/ogc_pt/*.cpp`` into ``build/shader_vk/ogc_pt/*.bin``
using RoboCute's prebuilt ``rbcxx.exe`` without touching the main workspace.
"""

from __future__ import annotations

import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

SIDE_ROOT = Path(__file__).resolve().parent.parent
MAIN_ROBOCUTE_ROOT = SIDE_ROOT.parent / "RoboCute"
RBCXX_EXE = MAIN_ROBOCUTE_ROOT / "build" / "tool" / "rbcxx" / "rbcxx.exe"
SRC_DIR = SIDE_ROOT / "rbc" / "shader" / "src" / "ogc_pt"
INC_DIR = SIDE_ROOT / "rbc" / "shader" / "include"
OUT_DIR = SIDE_ROOT / "build" / "shader_vk" / "ogc_pt"


def compile_one(src: Path) -> tuple[str, int, str]:
    out = OUT_DIR / f"{src.stem}.bin"
    if out.exists():
        out.unlink()
    cmd = [
        str(RBCXX_EXE),
        "--backend=vk",
        "--opt=on",
        f"--in={src}",
        f"--out={out}",
        f"--include={INC_DIR}",
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    msg = (res.stdout + "\n" + res.stderr).strip()
    return src.name, res.returncode, msg


def main() -> int:
    if not RBCXX_EXE.exists():
        print(f"ERROR: rbcxx.exe not found at {RBCXX_EXE}", file=sys.stderr)
        return 1
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    sources = sorted(SRC_DIR.glob("*.cpp"))
    if not sources:
        print(f"No shader sources found in {SRC_DIR}", file=sys.stderr)
        return 1

    t0 = time.perf_counter()
    failed = 0
    # Compile sequentially to avoid concurrent disk SPIR-V cache lock contention inside rbcxx
    for src in sources:
        name, rc, msg = compile_one(src)
        if rc == 0:
            sz = (OUT_DIR / f"{Path(name).stem}.bin").stat().st_size
            print(f"  [OK] {name:<30} -> {sz:>8} bytes")
        else:
            failed += 1
            print(f"  [FAIL] {name}\n{msg}\n", file=sys.stderr)

    elapsed = time.perf_counter() - t0
    print(f"Compiled {len(sources) - failed}/{len(sources)} Vulkan shaders in {elapsed:.2f}s -> {OUT_DIR}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
