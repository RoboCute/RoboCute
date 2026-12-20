#!/usr/bin/env python3
"""RoboCute 标准 SailZen Studio Worker 任务执行器。

由 `sailzen worker run` 调用，输入 `--job-json`，输出 `--output-json`。
支持 job_type:
  - gate_check   : fast（C++ Boost.UT + uv run pytest）或 full（追加 RBCXX_RUN_BUILD_TESTS=1 + GPU 冒烟）
  - vulkan_build : uv run gen -> xmake f -m releasedbg --toolchain=clang-cl -> xmake -> uv run pre-pack releasedbg
  - benchmark_run: 执行指定性能/渲染实验脚本并回传结果 JSON/图像产物路径
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List

SCRIPTS_DIR = Path(__file__).resolve().parent
ROOT = SCRIPTS_DIR.parent

CPP_UT_BINARIES = [
    "ut_test.exe",
    "ut_basic.exe",
    "ut_core.exe",
    "ut_anim.exe",
    "ut_render.exe",
    "ut_shader_runtime.exe",
    "ut_coro.exe",
]


def _run_cmd(
    cmd: List[str],
    cwd: Path = ROOT,
    env_extra: Dict[str, str] | None = None,
    timeout_s: int = 900,
) -> Dict[str, Any]:
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout_s,
    )
    return {
        "cmd": " ".join(cmd),
        "returncode": proc.returncode,
        "passed": proc.returncode == 0,
        "output_tail": ((proc.stdout or "") + "\n" + (proc.stderr or "")).strip()[-2000:],
    }


def _handle_gate_check(payload: Dict[str, Any]) -> Dict[str, Any]:
    suite = str(payload.get("suite") or "fast").strip().lower()
    mode = str(payload.get("mode") or "releasedbg").strip()
    checks: Dict[str, Any] = {}

    # 1. C++ Boost.UT 套件
    bin_dir = ROOT / "build" / "windows" / "x64" / mode
    cpp_results: Dict[str, Any] = {}
    cpp_ok = True
    for exe in CPP_UT_BINARIES:
        exe_path = bin_dir / exe
        if not exe_path.is_file():
            cpp_results[exe] = {"passed": False, "error": f"missing binary: {exe_path.relative_to(ROOT)}"}
            cpp_ok = False
            continue
        res = _run_cmd([str(exe_path)], timeout_s=180)
        cpp_results[exe] = {"passed": res["passed"], "returncode": res["returncode"]}
        if not res["passed"]:
            cpp_results[exe]["output_tail"] = res["output_tail"]
            cpp_ok = False
    checks["cpp_ut"] = {"passed": cpp_ok, "suites": cpp_results}

    # 2. Python pytest
    env_extra = {"RBCXX_RUN_BUILD_TESTS": "1"} if suite == "full" else None
    py_res = _run_cmd(["uv", "run", "pytest", "-q"], env_extra=env_extra, timeout_s=900)
    checks["pytest"] = py_res

    # 3. full 模式追加实机 Vulkan 1.4 AOT shader GPU 冒烟
    if suite == "full":
        smoke_code = (
            "import tempfile; from pathlib import Path; import numpy as np; "
            "from robocute.app import App; import robocute.rbc_ext.luisa as lc; "
            "tmp = Path(tempfile.mkdtemp(prefix='rbc_vk_gate_')); "
            "app = App(); app.init('vk', project_path=None, world_path=tmp, require_render=True); "
            "s = lc.Shader('texture_process/height_to_normal.bin'); "
            "h = lc.Image2D.empty(64, 64, 1, float); n = lc.Image2D.empty(64, 64, 4, float); "
            "h.copy_from(np.full((64, 64), 0.5, dtype=np.float32)); "
            "s(h, n, 1.0, dispatch_size=(64, 64, 1)); "
            "out = np.zeros((64, 64, 4), dtype=np.float32); n.copy_to(out); "
            "assert np.isfinite(out[32, 32]).all() and np.linalg.norm(out[32, 32, :3]) > 0.5; "
            "print('GPU_SMOKE_OK', out[32, 32].tolist())"
        )
        checks["vulkan_gpu_smoke"] = _run_cmd(["uv", "run", "python", "-c", smoke_code], timeout_s=180)

    passed = all(bool(v.get("passed")) for v in checks.values())
    failed_names = [k for k, v in checks.items() if not v.get("passed")]
    summary = (
        f"RoboCute gate_check ({suite}) 全部通过"
        if passed
        else f"RoboCute gate_check ({suite}) 失败项: {', '.join(failed_names)}"
    )
    return {
        "ok": passed,
        "status": "succeeded" if passed else "failed",
        "artifact_paths": [],
        "result": {"passed": passed, "suite": suite, "summary": summary, "checks": checks},
        "error": "" if passed else summary,
        "create_review_ticket": False,
    }


def _handle_vulkan_build(payload: Dict[str, Any]) -> Dict[str, Any]:
    mode = str(payload.get("mode") or "releasedbg").strip()
    jobs = int(payload.get("jobs") or 24)
    reconfigure = bool(payload.get("reconfigure", False))
    steps: List[Dict[str, Any]] = []

    cmds: List[List[str]] = [["uv", "run", "gen"]]
    if reconfigure:
        cmds.append(["xmake", "f", "-p", "windows", "-m", mode, "--toolchain=clang-cl", "-c"])
    cmds.append(["xmake", "-j", str(jobs)])
    cmds.append(["uv", "run", "pre-pack", mode])

    for cmd in cmds:
        res = _run_cmd(cmd, timeout_s=1800)
        steps.append(res)
        if not res["passed"]:
            return {
                "ok": False,
                "status": "failed",
                "artifact_paths": [],
                "result": {"passed": False, "summary": f"构建失败: {res['cmd']}", "steps": steps},
                "error": res["output_tail"][-600:],
                "create_review_ticket": False,
            }

    return {
        "ok": True,
        "status": "succeeded",
        "artifact_paths": [],
        "result": {"passed": True, "summary": f"RoboCute pure-Vulkan ({mode}) 构建与 pre-pack 全部通过", "steps": steps},
        "error": "",
        "create_review_ticket": False,
    }


def _handle_benchmark_run(payload: Dict[str, Any]) -> Dict[str, Any]:
    script_rel = str(payload.get("script") or "").strip().replace("\\", "/")
    if not script_rel or ".." in script_rel.split("/") or Path(script_rel).is_absolute():
        return {
            "ok": False,
            "status": "failed",
            "artifact_paths": [],
            "result": {"passed": False, "summary": "非法 benchmark 脚本相对路径"},
            "error": f"invalid script path: {script_rel}",
            "create_review_ticket": False,
        }
    script_path = ROOT / script_rel
    if not script_path.is_file():
        return {
            "ok": False,
            "status": "failed",
            "artifact_paths": [],
            "result": {"passed": False, "summary": f"脚本不存在: {script_rel}"},
            "error": f"missing script: {script_rel}",
            "create_review_ticket": False,
        }
    extra_args = [str(a) for a in (payload.get("args") or [])]
    res = _run_cmd(["uv", "run", "python", str(script_path), *extra_args], timeout_s=int(payload.get("timeout_s") or 600))
    artifacts = [
        str((ROOT / rel).resolve())
        for rel in (payload.get("artifact_paths") or [])
        if isinstance(rel, str) and (ROOT / rel).is_file()
    ]
    return {
        "ok": res["passed"],
        "status": "succeeded" if res["passed"] else "failed",
        "artifact_paths": artifacts,
        "result": {"passed": res["passed"], "summary": f"benchmark {script_rel} rc={res['returncode']}", **res},
        "error": "" if res["passed"] else res["output_tail"][-600:],
        "create_review_ticket": bool(payload.get("create_review_ticket", False)),
    }


def dispatch_job(job: Dict[str, Any]) -> Dict[str, Any]:
    job_type = str(job.get("job_type") or "").strip()
    payload = dict(job.get("payload") or {})
    if job_type == "gate_check":
        return _handle_gate_check(payload)
    if job_type == "vulkan_build":
        return _handle_vulkan_build(payload)
    if job_type == "benchmark_run":
        return _handle_benchmark_run(payload)
    return {
        "ok": False,
        "status": "failed",
        "artifact_paths": [],
        "result": {"passed": False, "summary": f"不支持的 RoboCute job_type: {job_type}"},
        "error": f"unsupported job_type: {job_type}",
        "create_review_ticket": False,
    }


def main(argv: List[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="RoboCute SailZen Studio Worker Handler")
    parser.add_argument("--job-json", required=True)
    parser.add_argument("--output-json", required=True)
    args = parser.parse_args(argv)

    job = json.loads(Path(args.job_json).read_text(encoding="utf-8"))
    output = dispatch_job(job)
    out_path = Path(args.output_json)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(output, ensure_ascii=False, indent=2), encoding="utf-8")
    return 0 if output.get("ok") else 1


if __name__ == "__main__":
    raise SystemExit(main())
