#!/usr/bin/env python3
"""RoboCute SailZen PM 闭环 CLI（对接 SailZen Studio + Project Owner 白板 + Workbench 元数据 + Git）。

定位：RoboCute 是独立游戏 HatFactory (HF) 的前沿图形与科研实验场（LuisaCompute next / Vulkan 1.4+ / XIR），
北极星指标聚焦「高效稀疏 SDF 场景渲染/流送/动画」与「产品级渲染器科研迭代」。

核心能力：
1. Studio 需求单与 6 周 Milestone / 长期科研主题闭环（默认 project=robocute，单号前缀 ROBO-N）：
   uv run python scripts/rbc_req.py fetch ROBO-1 --write
   uv run python scripts/rbc_req.py list --status open
   uv run python scripts/rbc_req.py create --title "..." --type research --executor ai --hours 4
   uv run python scripts/rbc_req.py status ROBO-2 in_progress --note "开始实现"
   uv run python scripts/rbc_req.py commit ROBO-2 --vcs git -m "完成稀疏体素 SDF 渲染基线" --status in_review
   uv run python scripts/rbc_req.py sync-commits --vcs both --limit 30
   uv run python scripts/rbc_req.py bootstrap-rbc --weeks 6
   uv run python scripts/rbc_req.py sync-plan docs/meta/roadmap-plan.json --update-existing
   uv run python scripts/rbc_req.py readiness
2. Project Owner 人机公用对齐白板与云端文档管理：
   uv run python scripts/rbc_req.py board show
   uv run python scripts/rbc_req.py board sync docs/meta/board-state.json --note "同步仓库状态"
   uv run python scripts/rbc_req.py docs list
   uv run python scripts/rbc_req.py docs archive <doc_id>
   uv run python scripts/rbc_req.py docs upsert --slug ... --title "..." --type spec --file ...
3. Workbench 项目元数据（archetype / description / research_charter）同步：
   uv run python scripts/rbc_req.py meta show
   uv run python scripts/rbc_req.py meta update docs/meta/project-meta.json
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

SCRIPTS_DIR = Path(__file__).resolve().parent
ROOT = SCRIPTS_DIR.parent
LUISA_DIR = ROOT / "thirdparty" / "LuisaCompute"
REQ_CACHE_DIR = ROOT / ".cache" / "req-context"

DEFAULT_PROJECT_SLUG = "robocute"
DEFAULT_VENTURE_ID = 9

ISSUE_KEY_RE = re.compile(r"^[A-Z][A-Z0-9]{0,15}-\d+$")
ISSUE_TAG_SEARCH_RE = re.compile(r"\[([A-Z][A-Z0-9]{0,15}-\d+)\]")
INLINE_ISSUE_RE = re.compile(r"\b([A-Z][A-Z0-9]{1,10}-\d+)\b")

TEXT_SNIPPET_EXTS = {
    ".md",
    ".txt",
    ".json",
    ".toml",
    ".yaml",
    ".yml",
    ".py",
    ".cpp",
    ".c",
    ".h",
    ".hpp",
    ".lua",
}

# RoboCute 科研实验场 5 大长期主题（每 6 周 Milestone 必须有检查点或实验进展）
DEFAULT_RBC_TRACKS: List[Dict[str, Any]] = [
    {
        "track_key": "sparse-sdf-scene",
        "title": "高效稀疏 SDF 场景渲染、流送与动态形变/动画体系",
        "category": "research",
        "cadence_policy": "milestone",
        "owner_type": "hybrid",
        "current_stage": "2026-12-20 重启完成，具备 voxel_sdf / aabb_voxel / height_map 基础资源与纯 Vulkan 1.4+ 管线，启动稀疏体素流送与实时渲染基准建设",
        "goal": "作为 RoboCute 北极星核心主轴 1：突破 HF 最关心的稀疏 SDF 场景渲染、流送压缩、GPU 空间查询与动态形变/动画上限，沉淀可移植回 HF 魔改 Godot 引擎的工业级算法与数据结构。",
        "repo_paths": [
            "docs/dev/Roadmap.md",
            "rbc/runtime/include/rbc_world/resources/voxel_sdf.h",
            "rbc/runtime/include/rbc_world/resources/aabb_voxel.h",
            "rbc/render_plugin/include/rbc_render/pt_pipeline.h",
        ],
        "vault_notes": ["project.robocute.research.sparse-sdf"],
    },
    {
        "track_key": "prod-vk-renderer",
        "title": "产品级 LuisaCompute Vulkan 1.4+ / XIR 渲染器与 NPR / 光追 / 四面体 Splat",
        "category": "rendering",
        "cadence_policy": "milestone",
        "owner_type": "hybrid",
        "current_stage": "已全线切换纯 Vulkan 1.4+（RTX 5070 Ti 实机冒烟通过，shader_build_vk 与 rbc_render_plugin 全绿），进入产品级模块化重构与四面体 Splat / NPR + 光追探索",
        "goal": "作为 RoboCute 北极星核心主轴 2：持续迭代产品级 Vulkan 1.4+ 渲染架构，攻克稳定四面体 Splat 渲染、自研泥塑/瓷偶 NPR 材质与实时/离线光追混合管线。",
        "repo_paths": [
            "docs/dev/Roadmap.md",
            "docs/design/shader-variants.md",
            "rbc/render_plugin/xmake.lua",
            "rbc/shader/shader_variants.json",
        ],
        "vault_notes": ["project.robocute.research.prod-renderer"],
    },
    {
        "track_key": "physics-ipc-sim",
        "title": "IPC 增量势接触物理（齿轮/刚柔体耦合）与 SDF 场景交互仿真",
        "category": "research",
        "cadence_policy": "milestone",
        "owner_type": "hybrid",
        "current_stage": "已完成旧版 cpp-ipc / Jolt 死代码清理，待接入 libuipc / GPU IPC 原型并验证机械齿轮与泥塑场景接触仿真",
        "goal": "探索可无穿透求解复杂齿轮啮合与刚柔耦合的 IPC 物理仿真，并与稀疏 SDF 碰撞查询结合，为 HF 第 2 幕机械工厂与泥塑物理交互探索上限。",
        "repo_paths": [
            "docs/design/pipeline/uipc_physics.md",
            "docs/dev/Roadmap.md",
        ],
        "vault_notes": ["project.robocute.research.physics-ipc"],
    },
    {
        "track_key": "ai-anim-battlesim-rl",
        "title": "AI 动画决策、BattleSim 强化学习与前沿图形/AI 论文复现",
        "category": "research",
        "cadence_policy": "milestone",
        "owner_type": "ai",
        "current_stage": "已剥离旧版 ComfyUI 节点流，保留精简 Python 绑定与 ozz 动画底座，规划 BattleSim RL 接入与物理驱动角色动画论文复现",
        "goal": "建设低摩擦 Python + Vulkan 科研实验脚手架，支撑 BattleSim 强化学习训练、AI 动画控制决策以及顶会图形/仿真论文独立复现。",
        "repo_paths": [
            "docs/dev/Roadmap.md",
            "docs/user-guide/animation.md",
            "src/robocute/animation/",
        ],
        "vault_notes": ["project.robocute.research.ai-anim-rl"],
    },
    {
        "track_key": "lc-vk-infra",
        "title": "LuisaCompute next / Vulkan 1.4+ / rbcxx 编译链与上游协同底座",
        "category": "engine",
        "cadence_policy": "milestone",
        "owner_type": "hybrid",
        "current_stage": "LC next 已升级至 65122a352（含 ast2xir 修复与 EASTL 8b64146 对齐修复已推送上游），rbcxx Strict-XIR 与 clang-cl releasedbg 全量绿灯",
        "goal": "维护 RoboCute 与 HF 共用的 LuisaCompute next / Vulkan 1.4+ / XIR / rbcxx 底座，及时向上游反哺编译器与后端修复，保持双仓零构建摩擦。",
        "repo_paths": [
            "AGENTS.md",
            "docs/BUILD.md",
            "rbc/clangcxx/src/llvm/ASTConsumer.cpp",
            "xmake.lua",
        ],
        "vault_notes": ["project.robocute.infra.luisa-vk"],
    },
]

DEFAULT_RBC_GATES: List[Dict[str, Any]] = [
    {
        "gate_key": "fast-cpp-py-gate",
        "title": "C++ Boost.UT (7 套件) + Python pytest 静态/单测快速门禁",
        "required_caps": ["python"],
        "job_template": {"job_type": "gate_check", "payload": {"suite": "fast"}},
    },
    {
        "gate_key": "vk-shader-e2e-gate",
        "title": "rbcxx 纯 Vulkan 1.4+ 增量着色器构建 + RTX 5070 Ti 实机 GPU 冒烟门禁",
        "required_caps": ["gpu-16g-fast", "python"],
        "job_template": {"job_type": "gate_check", "payload": {"suite": "full"}},
    },
]


class ReqCliError(RuntimeError):
    """RoboCute SailZen PM CLI 错误。"""


def load_machine_config() -> Dict[str, Any]:
    path = Path.home() / ".sailzen" / "machine.json"
    if not path.is_file():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except Exception:
        return {}


def resolve_connection(server: str = "", token: str = "") -> Tuple[str, str]:
    machine = load_machine_config()
    resolved_server = (
        server.strip()
        or os.environ.get("SAIL_SERVER_URL", "").strip()
        or str(machine.get("serverUrl") or machine.get("server_url") or "").strip()
        or "http://localhost:1974"
    ).rstrip("/")
    resolved_token = (
        token.strip()
        or os.environ.get("SAILZEN_API_TOKEN", "").strip()
        or str(machine.get("apiToken") or machine.get("api_token") or "").strip()
    )
    return resolved_server, resolved_token


def raw_api_request(
    method: str,
    full_path: str,
    server: str = "",
    token: str = "",
    params: Optional[Dict[str, Any]] = None,
    payload: Optional[Dict[str, Any]] = None,
    timeout: int = 30,
) -> Any:
    """对 SailZen 后端发起 HTTP JSON 请求（full_path 形如 `/api/v1/studio/...`）。"""
    base_url, api_token = resolve_connection(server, token)
    url = f"{base_url}{full_path}"
    if params:
        clean = {k: str(v) for k, v in params.items() if v is not None and v != ""}
        if clean:
            url = f"{url}?{urllib.parse.urlencode(clean)}"

    headers = {
        "Accept": "application/json",
        "Content-Type": "application/json",
        "User-Agent": "rbc-req-cli/1.0",
    }
    if api_token:
        headers["Authorization"] = f"Bearer {api_token}"

    body_bytes = json.dumps(payload, ensure_ascii=False).encode("utf-8") if payload is not None else None
    req = urllib.request.Request(url, data=body_bytes, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            return json.loads(raw) if raw.strip() else {}
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", errors="replace")[:500]
        raise ReqCliError(f"HTTP {exc.code} {method} {full_path}: {detail}") from exc
    except urllib.error.URLError as exc:
        raise ReqCliError(f"无法连接 SailZen 服务 ({base_url}): {exc.reason}") from exc


def api_request(
    method: str,
    path: str,
    server: str = "",
    token: str = "",
    params: Optional[Dict[str, Any]] = None,
    payload: Optional[Dict[str, Any]] = None,
    timeout: int = 30,
) -> Any:
    """请求 `/api/v1/studio{path}`。"""
    return raw_api_request(
        method,
        f"/api/v1/studio{path}",
        server=server,
        token=token,
        params=params,
        payload=payload,
        timeout=timeout,
    )


def validate_issue_key(issue_key: str) -> str:
    cleaned = issue_key.strip().upper()
    if not ISSUE_KEY_RE.fullmatch(cleaned):
        raise ReqCliError(f"非法需求单号 `{issue_key}`（期望格式如 ROBO-1 / ROBO-12）")
    return cleaned


def format_commit_message(issue_key: str, message: str) -> str:
    key = validate_issue_key(issue_key)
    msg = message.strip()
    if not msg:
        raise ReqCliError("提交说明不能为空")
    prefix = f"[{key}]"
    if msg.upper().startswith(prefix) or prefix in msg.upper():
        return msg
    return f"{prefix} {msg}"


def extract_issue_keys_from_message(message: str) -> List[str]:
    """从提交说明中提取所有单号（优先匹配 `[ROBO-1]`，兼容 `ROBO-1:`）。"""
    found: List[str] = []
    for m in ISSUE_TAG_SEARCH_RE.finditer(message.upper()):
        k = m.group(1)
        if k not in found:
            found.append(k)
    if not found:
        for m in INLINE_ISSUE_RE.finditer(message.upper()):
            k = m.group(1)
            if k not in found:
                found.append(k)
    return found


def check_commit_message_has_key(message: str, allow_chore: bool = False) -> Tuple[bool, List[str], str]:
    msg = message.strip()
    keys = extract_issue_keys_from_message(msg)
    if keys:
        return True, keys, f"OK: 检测到单号 {', '.join(keys)}"
    if allow_chore and re.match(r"^(chore|ci|docs|merge|revert)(\(.+\))?:", msg, re.IGNORECASE):
        return True, [], "OK: 允许的维护类提交前缀"
    return False, [], "提交信息缺少需求单号，规范格式：`[ROBO-1] 改动说明`"


def parse_git_log_lines(stdout: str, vcs: str = "git", branch: str = "hf_dev") -> List[Dict[str, Any]]:
    records: List[Dict[str, Any]] = []
    for line in (stdout or "").splitlines():
        parts = line.split("\x1f")
        if len(parts) < 4:
            continue
        rev, author, committed_at, msg = parts[0].strip(), parts[1].strip(), parts[2].strip(), parts[3].strip()
        for key in extract_issue_keys_from_message(msg):
            records.append(
                {
                    "issue_key": key,
                    "vcs": vcs,
                    "rev": rev,
                    "branch": branch,
                    "author": author,
                    "committed_at": committed_at,
                    "message": msg,
                }
            )
    return records


def enrich_context_with_local_files(
    base_markdown: str,
    repo_paths: List[str],
    vault_notes: List[str],
    repo_root: Path = ROOT,
    max_chars_per_file: int = 2400,
) -> str:
    """将需求单关联的本地仓库文档摘录内联到 Context Pack 中。"""
    additions: List[str] = []
    resolved_root = repo_root.resolve()

    for rel in repo_paths or []:
        cleaned = str(rel).strip().replace("\\", "/").lstrip("/")
        if not cleaned or ".." in cleaned.split("/"):
            continue
        target = (resolved_root / cleaned).resolve()
        try:
            target.relative_to(resolved_root)
        except ValueError:
            continue
        if target.is_file() and target.suffix.lower() in TEXT_SNIPPET_EXTS:
            try:
                content = target.read_text(encoding="utf-8", errors="replace").strip()
            except Exception:
                continue
            snippet = content[:max_chars_per_file]
            if len(content) > max_chars_per_file:
                snippet += "\n... (truncated)"
            additions.append(f"### Repo File: `{cleaned}`\n\n```\n{snippet}\n```")

    if vault_notes:
        notes_list = "\n".join(f"- `{n}`" for n in vault_notes if str(n).strip())
        if notes_list:
            additions.append(f"### Vault Notes\n\n{notes_list}")

    if not additions:
        return base_markdown
    return base_markdown.rstrip() + "\n\n---\n\n## Local Context Excerpts\n\n" + "\n\n".join(additions) + "\n"


def _load_structured_file(path: Path) -> Dict[str, Any]:
    if not path.is_file():
        raise ReqCliError(f"文件不存在: {path}")
    text = path.read_text(encoding="utf-8")
    if path.suffix.lower() in (".yaml", ".yml"):
        try:
            import yaml  # type: ignore
        except ImportError as exc:
            raise ReqCliError("解析 YAML 需要 PyYAML；请改用 .json 或安装 pyyaml") from exc
        data = yaml.safe_load(text)
    else:
        data = json.loads(text)
    if not isinstance(data, dict):
        raise ReqCliError(f"文件顶层必须是 JSON/YAML 对象: {path}")
    return data


def _run_git(cmd: List[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def _resolve_venture_id(args: argparse.Namespace) -> int:
    if getattr(args, "venture_id", None) is not None:
        return int(args.venture_id)
    projects = api_request("GET", "/projects", server=args.server, token=args.token)
    for p in projects:
        if str(p.get("slug") or "") == args.project:
            return int(p["venture_id"])
    return DEFAULT_VENTURE_ID


def _resolve_release_id(args: argparse.Namespace, release_id: Optional[int], release_key: str = "") -> Optional[int]:
    if release_id is not None:
        return release_id
    rkey = (release_key or "").strip()
    if not rkey:
        return None
    releases = api_request("GET", "/releases", server=args.server, token=args.token, params={"project_slug": args.project})
    for r in releases:
        if str(r.get("release_key") or "") == rkey:
            return int(r["id"])
    raise ReqCliError(f"未找到周版本 `{rkey}`")


def _resolve_track_id(args: argparse.Namespace, track_id: Optional[int], track_key: str = "") -> Optional[int]:
    if track_id is not None:
        return track_id
    tkey = (track_key or "").strip()
    if not tkey:
        return None
    tracks = api_request("GET", "/tracks", server=args.server, token=args.token, params={"project_slug": args.project})
    for t in tracks:
        if str(t.get("track_key") or "") == tkey or str(t.get("id")) == tkey:
            return int(t["id"])
    raise ReqCliError(f"未找到长期主题 `{tkey}`")


# ── Studio Requirements / Tracks / Releases / Gates ──────────────────────────


def _cmd_fetch(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    pack = api_request(
        "GET",
        f"/requirements/{key}/context-pack",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
    )
    md = str(pack.get("markdown") or "")
    if not args.no_local_files:
        md = enrich_context_with_local_files(
            md,
            repo_paths=list(pack.get("repo_paths") or []),
            vault_notes=list(pack.get("vault_notes") or []),
        )
    if args.write or args.out:
        dest = Path(args.out) if args.out else (REQ_CACHE_DIR / f"{key}.md")
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(md, encoding="utf-8")
        print(f"[rbc-req] 已写入 AI Context Pack -> {dest}")
    if not args.quiet:
        print(md)
    return 0


def _cmd_list(args: argparse.Namespace) -> int:
    status_param = None if (args.status or "").strip().lower() == "all" else args.status
    rows = api_request(
        "GET",
        "/requirements",
        server=args.server,
        token=args.token,
        params={
            "project_slug": args.project,
            "status": status_param,
            "milestone_id": args.milestone_id,
            "release_id": args.release_id,
            "track_id": args.track_id,
            "executor_type": args.executor,
            "q": args.query,
        },
    )
    if args.as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
        return 0
    if not rows:
        print(f"[rbc-req] 项目 {args.project} 当前筛选下无需求单。")
        return 0
    for r in rows:
        rel = f" {r['release_key']}" if r.get("release_key") else ""
        roll = f" [转单x{r['rollover_count']}]" if r.get("rollover_count", 0) > 0 else ""
        print(
            f"{r['issue_key']:8s} [{r['status']:11s}] {r['priority']} ({r['executor_type']:7s} {r['est_hours']}h)"
            f"{rel}{roll}  {r['title']}"
        )
    return 0


def _cmd_create(args: argparse.Namespace) -> int:
    body: Dict[str, Any] = {
        "project_slug": args.project,
        "title": args.title,
        "description": args.desc,
        "req_type": args.type,
        "priority": args.priority,
        "executor_type": args.executor,
        "assignee": args.assignee,
        "est_hours": args.hours,
        "cadence_mode": args.cadence,
        "milestone_id": args.milestone_id,
        "release_id": _resolve_release_id(args, args.release_id, args.release_key),
        "track_id": _resolve_track_id(args, args.track_id, args.track_key),
        "acceptance_criteria": list(args.criteria or []),
        "vault_notes": list(args.vault_note or []),
        "repo_paths": list(args.repo_path or []),
        "depends_on": list(args.depends or []),
        "sync_to_rhythm": args.sync_rhythm,
    }
    res = api_request("POST", "/requirements", server=args.server, token=args.token, payload=body)
    if args.as_json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
    else:
        print(f"[rbc-req] 已创建 {res['issue_key']}: {res['title']} [{res['status']} · {res['cadence_mode']}]")
    return 0


def _cmd_status(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    res = api_request(
        "PUT",
        f"/requirements/{key}",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload={"status": args.new_status, "note": args.note, "actor": args.actor},
    )
    print(f"[rbc-req] {res['issue_key']} 状态更新为 `{res['status']}`")
    return 0


def _cmd_update_req(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    payload: Dict[str, Any] = {}
    for attr, field in [
        ("title", "title"),
        ("desc", "description"),
        ("status", "status"),
        ("req_type", "req_type"),
        ("priority", "priority"),
        ("executor", "executor_type"),
        ("assignee", "assignee"),
        ("cadence", "cadence_mode"),
        ("milestone_id", "milestone_id"),
    ]:
        val = getattr(args, attr)
        if val is not None:
            payload[field] = val
    if args.hours is not None:
        payload["est_hours"] = float(args.hours)
    if args.release_id is not None or args.release_key:
        payload["release_id"] = _resolve_release_id(args, args.release_id, args.release_key)
    if args.track_id is not None or args.track_key:
        payload["track_id"] = _resolve_track_id(args, args.track_id, args.track_key)
    for attr, field in [
        ("criteria", "acceptance_criteria"),
        ("repo_path", "repo_paths"),
        ("vault_note", "vault_notes"),
        ("depends", "depends_on"),
        ("tag", "tags"),
        ("cap", "required_caps"),
    ]:
        val = getattr(args, attr)
        if val is not None:
            payload[field] = list(val)
    if args.note:
        payload["note"] = args.note
    if args.actor:
        payload["actor"] = args.actor

    if args.dry_run:
        print(json.dumps({"issue_key": key, "payload": payload}, ensure_ascii=False, indent=2))
        return 0
    if not payload:
        raise ReqCliError("未指定任何要更新的字段")

    res = api_request(
        "PUT",
        f"/requirements/{key}",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload=payload,
    )
    if args.as_json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
    else:
        print(f"[rbc-req] 已更新 {res['issue_key']} [{res['status']} · {res['priority']}] {res['title']}")
    return 0


def _cmd_update_track(args: argparse.Namespace) -> int:
    rows = api_request("GET", "/tracks", server=args.server, token=args.token, params={"project_slug": args.project})
    target = next((t for t in rows if t.get("track_key") == args.track_key or str(t.get("id")) == args.track_key), None)
    if target is None:
        raise ReqCliError(f"未找到长期主题 `{args.track_key}`")

    payload: Dict[str, Any] = {}
    for attr, field in [
        ("title", "title"),
        ("goal", "goal"),
        ("stage", "current_stage"),
        ("status", "status"),
        ("category", "category"),
        ("owner", "owner_type"),
        ("cadence_policy", "cadence_policy"),
    ]:
        val = getattr(args, attr)
        if val is not None:
            payload[field] = val
    if args.repo_path is not None:
        payload["repo_paths"] = list(args.repo_path)
    if args.vault_note is not None:
        payload["vault_notes"] = list(args.vault_note)

    if args.dry_run:
        print(json.dumps({"track_id": target["id"], "track_key": target["track_key"], "payload": payload}, ensure_ascii=False, indent=2))
        return 0
    if not payload:
        raise ReqCliError("未指定任何要更新的主题字段")

    res = api_request(
        "PUT",
        f"/tracks/{target['id']}",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload=payload,
    )
    if args.as_json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
    else:
        print(f"[rbc-req] 已更新长期主题 #{res['id']} `{res['track_key']}` [{res.get('status', 'active')}] {res['title']}")
    return 0


def _cmd_comment(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    res = api_request(
        "POST",
        f"/requirements/{key}/comment",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload={"content": args.content, "actor": args.actor},
    )
    print(f"[rbc-req] 已为 {res['issue_key']} 追加进展记录。")
    return 0


def _cmd_commit(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    formatted_msg = format_commit_message(key, args.message)
    if args.dry_run:
        print(f"[rbc-req][dry-run] vcs={args.vcs} message={formatted_msg!r} new_status={args.status}")
        return 0

    cwd = LUISA_DIR if args.vcs == "luisa" else ROOT
    if args.stage_all:
        st = _run_git(["git", "add", "-A"], cwd)
        if st.returncode != 0:
            raise ReqCliError(f"git add -A 失败: {st.stderr or st.stdout}")
    proc = _run_git(["git", "commit", "-m", formatted_msg], cwd)
    if proc.returncode != 0:
        raise ReqCliError(f"git commit 失败: {(proc.stderr or proc.stdout).strip()}")
    rev = (_run_git(["git", "rev-parse", "--short=10", "HEAD"], cwd).stdout or "").strip() or "git-head"
    branch = (_run_git(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd).stdout or "").strip() or "hf_dev"

    res = api_request(
        "POST",
        f"/requirements/{key}/commits",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload={
            "vcs": "git",
            "rev": rev,
            "branch": branch,
            "message": formatted_msg,
            "author": args.author,
            "new_status": args.status or None,
        },
    )
    print(f"[rbc-req] 提交成功并回写 {res['issue_key']}: git:{rev} ({formatted_msg})")
    return 0


def _cmd_sync_commits(args: argparse.Namespace) -> int:
    discovered: List[Dict[str, Any]] = []
    targets: List[Tuple[Path, str]] = []
    if args.vcs in ("repo", "both"):
        targets.append((ROOT, "git"))
    if args.vcs in ("luisa", "both") and LUISA_DIR.is_dir():
        targets.append((LUISA_DIR, "git"))

    for cwd, vcs in targets:
        proc = _run_git(
            ["git", "log", f"-n{args.limit}", "--pretty=format:%h%x1f%an%x1f%ad%x1f%s", "--date=iso"],
            cwd,
        )
        if proc.returncode == 0:
            br = (_run_git(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd).stdout or "").strip() or "hf_dev"
            discovered.extend(parse_git_log_lines(proc.stdout, vcs=vcs, branch=br))

    if args.dry_run:
        print(json.dumps(discovered, ensure_ascii=False, indent=2))
        return 0

    synced = 0
    for item in discovered:
        try:
            api_request(
                "POST",
                f"/requirements/{item['issue_key']}/commits",
                server=args.server,
                token=args.token,
                params={"project_slug": args.project},
                payload={
                    "vcs": item["vcs"],
                    "rev": item["rev"],
                    "branch": item.get("branch", ""),
                    "message": item.get("message", ""),
                    "author": item.get("author", ""),
                    "committed_at": item.get("committed_at", ""),
                },
            )
            synced += 1
        except ReqCliError as exc:
            print(f"[rbc-req] 跳过 {item['issue_key']} ({item['vcs']}:{item['rev']}): {exc}", file=sys.stderr)

    print(f"[rbc-req] 扫描发现 {len(discovered)} 条带单号提交，成功同步 {synced} 条。")
    return 0


def _cmd_bootstrap_rbc(args: argparse.Namespace) -> int:
    if args.dry_run:
        plan = {
            "project_slug": args.project,
            "tracks": DEFAULT_RBC_TRACKS,
            "weekly_cadence": {
                "weeks": args.weeks,
                "release_day": "Saturday",
                "milestone_id": args.milestone_id,
                "milestone_label": args.milestone_label,
                "capacity_hours": args.capacity,
            },
        }
        print(json.dumps(plan, ensure_ascii=False, indent=2))
        return 0

    created_tracks = 0
    for trk in DEFAULT_RBC_TRACKS:
        try:
            api_request(
                "POST",
                "/tracks",
                server=args.server,
                token=args.token,
                payload={"project_slug": args.project, **trk},
            )
            created_tracks += 1
        except ReqCliError as exc:
            if "409" in str(exc) or "already exists" in str(exc):
                continue
            raise

    releases = api_request(
        "POST",
        "/releases/bootstrap-cadence",
        server=args.server,
        token=args.token,
        payload={
            "project_slug": args.project,
            "milestone_id": args.milestone_id,
            "milestone_label": args.milestone_label,
            "weeks": args.weeks,
            "capacity_hours": args.capacity,
        },
    )
    print(
        f"[rbc-req] RoboCute 科研治理底座初始化完成：新建长期主题 {created_tracks} 个（共 {len(DEFAULT_RBC_TRACKS)} 个标准主题），"
        f"周六版本节奏 {len(releases)} 周。"
    )
    return 0


def _cmd_bootstrap_gates(args: argparse.Namespace) -> int:
    if args.dry_run:
        print(json.dumps(DEFAULT_RBC_GATES, ensure_ascii=False, indent=2))
        return 0
    upserted = 0
    for g in DEFAULT_RBC_GATES:
        api_request(
            "POST",
            "/gates",
            server=args.server,
            token=args.token,
            payload={"project_slug": args.project, "milestone_id": args.milestone_id, **g},
        )
        upserted += 1
    print(f"[rbc-req] 已幂等注册 {upserted} 个自动化门禁。")
    return 0


def _cmd_tracks(args: argparse.Namespace) -> int:
    rows = api_request("GET", "/tracks", server=args.server, token=args.token, params={"project_slug": args.project})
    if args.as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
        return 0
    if not rows:
        print(f"[rbc-req] 项目 {args.project} 暂无长期主题。")
        return 0
    for t in rows:
        print(f"#{t['id']:<3d} [{t.get('status', 'active'):8s}] {t['track_key']:24s} {t['title']}")
        if t.get("current_stage"):
            print(f"       阶段: {t['current_stage']}")
    return 0


def _cmd_releases(args: argparse.Namespace) -> int:
    rows = api_request("GET", "/releases", server=args.server, token=args.token, params={"project_slug": args.project})
    if args.as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
        return 0
    for r in rows:
        print(f"#{r['id']:<3d} {r['release_key']:10s} [{r.get('status', ''):9s}] {r.get('release_date', '')}  {r.get('title', '')}")
    return 0


def _cmd_gates(args: argparse.Namespace) -> int:
    rows = api_request("GET", "/gates", server=args.server, token=args.token, params={"project_slug": args.project})
    if args.as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
        return 0
    for g in rows:
        print(f"#{g['id']:<3d} {g['gate_key']:22s} [{g.get('last_status') or 'never':9s}] {g['title']}")
    return 0


def _cmd_checkpoint(args: argparse.Namespace) -> int:
    rows = api_request("GET", "/tracks", server=args.server, token=args.token, params={"project_slug": args.project})
    target = next((t for t in rows if t.get("track_key") == args.track_key or str(t.get("id")) == args.track_key), None)
    if target is None:
        raise ReqCliError(f"未找到长期主题 `{args.track_key}`")
    payload: Dict[str, Any] = {
        "milestone_id": args.milestone_id,
        "summary": args.summary,
        "status": args.status,
        "evidence": args.evidence,
        "new_stage": args.new_stage,
    }
    res = api_request("POST", f"/tracks/{target['id']}/checkpoint", server=args.server, token=args.token, payload=payload)
    print(f"[rbc-req] 已为主题 `{res['track_key']}` 记录检查点 ({args.status})。")
    return 0


def _cmd_dispatch(args: argparse.Namespace) -> int:
    key = validate_issue_key(args.issue_key)
    extra: Dict[str, Any] = json.loads(args.payload_json) if args.payload_json else {}
    if args.suite:
        extra["suite"] = args.suite
    if args.backend:
        extra["backend"] = args.backend
    if args.dry_run_job:
        extra["dry_run"] = True
    body: Dict[str, Any] = {
        "job_type": args.job_type,
        "title": args.title or f"[{key}] {args.job_type}",
        "priority": args.priority,
        "required_caps": list(args.cap or []),
        "preferred_node": args.node or None,
        "payload": extra,
    }
    if args.dry_run:
        print(json.dumps({"issue_key": key, "body": body}, ensure_ascii=False, indent=2))
        return 0
    res = api_request(
        "POST",
        f"/requirements/{key}/dispatch-job",
        server=args.server,
        token=args.token,
        params={"project_slug": args.project},
        payload=body,
    )
    print(f"[rbc-req] 已派发任务 #{res.get('id')} ({args.job_type}) <- {key}")
    return 0


def _cmd_sync_plan(args: argparse.Namespace) -> int:
    plan_path = Path(args.plan_file)
    if not plan_path.is_absolute():
        plan_path = (ROOT / plan_path).resolve()
    plan = _load_structured_file(plan_path)

    tracks_spec = list(plan.get("tracks") or [])
    archive_tracks_spec = list(plan.get("archive_tracks") or [])
    gates_spec = list(plan.get("gates") or [])
    cancel_reqs_spec = list(plan.get("cancel_requirements") or [])
    update_reqs_spec = list(plan.get("update_requirements") or [])
    reqs_spec = list(plan.get("requirements") or [])
    update_existing = bool(args.update_existing)

    if args.dry_run:
        summary = {
            "project_slug": args.project,
            "plan_file": str(plan_path),
            "update_existing": update_existing,
            "tracks": [t.get("track_key") for t in tracks_spec],
            "archive_tracks": [a if isinstance(a, str) else a.get("track_key") for a in archive_tracks_spec],
            "gates": [g.get("gate_key") for g in gates_spec],
            "cancel_requirements": [c if isinstance(c, str) else c.get("issue_key") for c in cancel_reqs_spec],
            "update_requirements": [u.get("issue_key") for u in update_reqs_spec],
            "requirements": [
                {
                    "plan_key": r.get("plan_key", ""),
                    "title": r.get("title", ""),
                    "status": r.get("status", "planned"),
                    "priority": r.get("priority", "P2"),
                    "track_key": r.get("track_key", ""),
                    "release_key": r.get("release_key", ""),
                }
                for r in reqs_spec
            ],
        }
        print(json.dumps(summary, ensure_ascii=False, indent=2))
        return 0

    existing_tracks = api_request("GET", "/tracks", server=args.server, token=args.token, params={"project_slug": args.project})
    track_by_key: Dict[str, Dict[str, Any]] = {str(t["track_key"]): t for t in existing_tracks}
    created_tracks = updated_tracks = archived_tracks = 0

    for trk in tracks_spec:
        tkey = str(trk.get("track_key") or "").strip()
        if not tkey:
            continue
        if tkey in track_by_key:
            if update_existing:
                tid = track_by_key[tkey]["id"]
                patch = {k: v for k, v in trk.items() if k != "track_key"}
                updated = api_request(
                    "PUT",
                    f"/tracks/{tid}",
                    server=args.server,
                    token=args.token,
                    params={"project_slug": args.project},
                    payload=patch,
                )
                track_by_key[tkey] = updated
                updated_tracks += 1
                print(f"  ~ track #{tid:<3d} {tkey:24s} {updated['title']}")
            continue
        created = api_request(
            "POST",
            "/tracks",
            server=args.server,
            token=args.token,
            payload={"project_slug": args.project, **trk},
        )
        track_by_key[tkey] = created
        created_tracks += 1
        print(f"  + track #{created['id']:<3d} {tkey:24s} {created['title']}")

    for arch in archive_tracks_spec:
        if isinstance(arch, str):
            tkey, arch_status, arch_stage = arch.strip(), "archived", ""
        else:
            tkey = str(arch.get("track_key") or "").strip()
            arch_status = str(arch.get("status") or "archived").strip()
            arch_stage = str(arch.get("current_stage") or "").strip()
        if not tkey or tkey not in track_by_key:
            continue
        existing = track_by_key[tkey]
        patch: Dict[str, Any] = {"status": arch_status}
        if arch_stage:
            patch["current_stage"] = arch_stage
        updated = api_request(
            "PUT",
            f"/tracks/{existing['id']}",
            server=args.server,
            token=args.token,
            params={"project_slug": args.project},
            payload=patch,
        )
        track_by_key[tkey] = updated
        archived_tracks += 1
        print(f"  x track #{existing['id']:<3d} {tkey:24s} -> {arch_status}")

    upserted_gates = 0
    for g in gates_spec:
        api_request("POST", "/gates", server=args.server, token=args.token, payload={"project_slug": args.project, **g})
        upserted_gates += 1

    releases = api_request("GET", "/releases", server=args.server, token=args.token, params={"project_slug": args.project})
    release_by_key: Dict[str, int] = {str(r["release_key"]): int(r["id"]) for r in releases}
    release_by_week: Dict[int, int] = {
        int(r["week_index_in_milestone"]): int(r["id"])
        for r in releases
        if r.get("week_index_in_milestone") is not None and r.get("status") in ("active", "planned")
    }

    existing_reqs = api_request(
        "GET", "/requirements", server=args.server, token=args.token, params={"project_slug": args.project, "limit": 200}
    )
    existing_by_key = {str(er.get("issue_key") or "").upper(): er for er in existing_reqs if er.get("issue_key")}
    existing_by_plan_key: Dict[str, str] = {}
    existing_by_title: Dict[str, str] = {}
    for er in existing_reqs:
        ikey = str(er.get("issue_key") or "")
        pkey = str((er.get("meta") or {}).get("plan_key") or "").strip()
        if pkey and ikey:
            existing_by_plan_key[pkey] = ikey
        title = str(er.get("title") or "").strip()
        if title and ikey:
            existing_by_title[title] = ikey

    cancelled_reqs = updated_reqs = created_reqs = skipped_reqs = 0
    for item in cancel_reqs_spec:
        ikey = validate_issue_key(item if isinstance(item, str) else str(item.get("issue_key") or ""))
        note = "重启归档" if isinstance(item, str) else str(item.get("note") or "重启归档")
        cur = existing_by_key.get(ikey)
        if not cur or cur.get("status") == "cancelled":
            continue
        api_request(
            "PUT",
            f"/requirements/{ikey}",
            server=args.server,
            token=args.token,
            params={"project_slug": args.project},
            payload={"status": "cancelled", "note": note, "actor": "ai"},
        )
        cancelled_reqs += 1
        print(f"  x {ikey:8s} -> cancelled")

    deferred_dep_updates: List[Tuple[str, List[str], List[str]]] = []
    for item in reqs_spec:
        pkey = str(item.get("plan_key") or "").strip()
        title = str(item.get("title") or "").strip()
        if not title:
            continue
        existing_ikey = existing_by_plan_key.get(pkey) if pkey else None
        if not existing_ikey:
            existing_ikey = existing_by_title.get(title)
        if existing_ikey and not update_existing:
            skipped_reqs += 1
            continue

        tkey = str(item.get("track_key") or "").strip()
        track_id = track_by_key[tkey]["id"] if tkey and tkey in track_by_key else None

        rel_id = item.get("release_id")
        if rel_id is None and item.get("release_key"):
            rel_id = release_by_key.get(str(item["release_key"]))
        if rel_id is None and item.get("week_index") is not None:
            rel_id = release_by_week.get(int(item["week_index"]))

        depends = list(item.get("depends_on") or [])
        missing_dep_pks: List[str] = []
        for dep_pk in item.get("depends_on_plan_keys") or []:
            mapped = existing_by_plan_key.get(str(dep_pk).strip())
            if mapped:
                if mapped not in depends:
                    depends.append(mapped)
            else:
                missing_dep_pks.append(str(dep_pk).strip())

        req_meta = dict(item.get("meta") or {})
        if pkey:
            req_meta["plan_key"] = pkey
        if item.get("stream"):
            req_meta["stream"] = str(item["stream"])
        if item.get("preferred_node"):
            req_meta["preferred_node"] = str(item["preferred_node"])

        body: Dict[str, Any] = {
            "project_slug": args.project,
            "title": title,
            "description": str(item.get("description") or ""),
            "req_type": str(item.get("req_type") or "research"),
            "status": str(item.get("status") or ("planned" if rel_id else "backlog")),
            "priority": str(item.get("priority") or "P2"),
            "executor_type": str(item.get("executor_type") or "hybrid"),
            "assignee": str(item.get("assignee") or ""),
            "required_caps": list(item.get("required_caps") or []),
            "est_hours": float(item.get("est_hours", 4.0)),
            "cadence_mode": str(item.get("cadence_mode") or ""),
            "milestone_id": item.get("milestone_id"),
            "release_id": rel_id,
            "track_id": track_id,
            "acceptance_criteria": list(item.get("acceptance_criteria") or []),
            "vault_notes": list(item.get("vault_notes") or []),
            "repo_paths": list(item.get("repo_paths") or []),
            "depends_on": depends,
            "tags": list(item.get("tags") or []),
            "meta": req_meta,
        }
        if existing_ikey:
            patch_body = {
                k: v
                for k, v in body.items()
                if k != "project_slug"
                and not (k in ("cadence_mode", "assignee") and v == "")
                and not (k in ("milestone_id", "release_id", "track_id") and v is None)
            }
            patch_body["actor"] = "ai"
            res = api_request(
                "PUT",
                f"/requirements/{existing_ikey}",
                server=args.server,
                token=args.token,
                params={"project_slug": args.project},
                payload=patch_body,
            )
            ikey = str(res.get("issue_key") or existing_ikey)
            updated_reqs += 1
            print(f"  ~ {ikey:8s} [{body['priority']}] ({body['executor_type']:7s}) {title}")
        else:
            created = api_request("POST", "/requirements", server=args.server, token=args.token, payload=body)
            ikey = str(created.get("issue_key") or "")
            created_reqs += 1
            print(f"  + {ikey:8s} [{body['priority']}] ({body['executor_type']:7s}) {title}")
        if pkey and ikey:
            existing_by_plan_key[pkey] = ikey
        existing_by_title[title] = ikey
        if missing_dep_pks and ikey:
            deferred_dep_updates.append((ikey, depends, missing_dep_pks))

    for ikey, base_deps, dep_pks in deferred_dep_updates:
        deps = list(base_deps)
        for dep_pk in dep_pks:
            mapped = existing_by_plan_key.get(dep_pk)
            if mapped and mapped not in deps:
                deps.append(mapped)
        if deps != base_deps:
            api_request(
                "PUT",
                f"/requirements/{ikey}",
                server=args.server,
                token=args.token,
                params={"project_slug": args.project},
                payload={"depends_on": deps, "actor": "ai"},
            )

    print(
        f"[rbc-req] 计划同步完成：主题(+{created_tracks}/~{updated_tracks}/归档{archived_tracks})，"
        f"门禁({upserted_gates})，需求单(新建{created_reqs}/更新{updated_reqs}/取消{cancelled_reqs}/跳过{skipped_reqs})。"
    )
    return 0


def _cmd_readiness(args: argparse.Namespace) -> int:
    res = api_request(
        "GET",
        f"/projects/{args.project}/milestone-readiness",
        server=args.server,
        token=args.token,
        params={"milestone_id": args.milestone_id},
    )
    if args.as_json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0
    print(
        f"[{args.project}] 6-Week Milestone Readiness ({res.get('milestone_title') or 'Current'}): "
        f"{'READY' if res['ready'] else 'NOT READY'}"
    )
    print(
        f"  周版本: {res['releases_completed']}/{res['releases_total']} | "
        f"需求单: {res['requirements_done']}/{res['requirements_total']} | "
        f"门禁: {res['gates_passed']}/{res['gates_total']} | "
        f"长期主题达标: {res['tracks_with_progress']}/{res['tracks_requiring_progress']}"
    )
    for t in res.get("tracks_missing_progress", []):
        print(f"  [!] 缺少 Milestone 进展: {t['track_key']} — {t['title']}")
    return 0


def _cmd_check_commit_msg(args: argparse.Namespace) -> int:
    ok, _keys, detail = check_commit_message_has_key(args.message, allow_chore=args.allow_chore)
    print(f"[rbc-req] {detail}")
    return 0 if ok else 1


# ── Project Owner Alignment Board / Docs / Workbench Meta ────────────────────


def _cmd_board_show(args: argparse.Namespace) -> int:
    res = raw_api_request(
        "GET",
        f"/api/v1/project-owner/{args.project}/board",
        server=args.server,
        token=args.token,
    )
    if args.as_json:
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0
    print(res.get("board_markdown") or json.dumps(res, ensure_ascii=False, indent=2))
    return 0


def _cmd_board_sync(args: argparse.Namespace) -> int:
    board_path = Path(args.board_file)
    if not board_path.is_absolute():
        board_path = (ROOT / board_path).resolve()
    payload = _load_structured_file(board_path)
    if args.note:
        payload["change_note"] = args.note
    if args.actor:
        payload["updated_by"] = args.actor
    if args.dry_run:
        print(json.dumps(payload, ensure_ascii=False, indent=2))
        return 0
    res = raw_api_request(
        "PUT",
        f"/api/v1/project-owner/{args.project}/board",
        server=args.server,
        token=args.token,
        payload=payload,
    )
    print(
        f"[rbc-req] 对齐白板已更新：{args.project} -> rev {res.get('revision')} "
        f"(goals={len(res.get('current_goals') or [])}, actions={len(res.get('next_actions') or [])}, "
        f"memories={len(res.get('long_term_memory') or [])})"
    )
    return 0


def _cmd_docs_list(args: argparse.Namespace) -> int:
    rows = raw_api_request(
        "GET",
        f"/api/v1/project-owner/{args.project}/docs",
        server=args.server,
        token=args.token,
        params={"include_archived": "true" if args.all else "false"},
    )
    if args.as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=2))
        return 0
    for d in rows:
        print(f"#{d['id']:<3d} [{d['status']:8s}] ({d['doc_type']:10s}) v{d['version']:<2d} {d['doc_slug']:36s} {d['title']}")
    return 0


def _cmd_docs_archive(args: argparse.Namespace) -> int:
    res = raw_api_request(
        "PUT",
        f"/api/v1/project-owner/{args.project}/docs/{args.doc_id}",
        server=args.server,
        token=args.token,
        payload={"status": "archived", "updated_by": args.actor},
    )
    print(f"[rbc-req] 已归档文档 #{res['id']} `{res['doc_slug']}` ({res['title']})")
    return 0


def _cmd_docs_upsert(args: argparse.Namespace) -> int:
    src = Path(args.file)
    if not src.is_absolute():
        src = (ROOT / src).resolve()
    if not src.is_file():
        raise ReqCliError(f"文档源文件不存在: {src}")
    content = src.read_text(encoding="utf-8")
    existing = raw_api_request(
        "GET",
        f"/api/v1/project-owner/{args.project}/docs",
        server=args.server,
        token=args.token,
        params={"include_archived": "true"},
    )
    match = next((d for d in existing if d.get("doc_slug") == args.slug), None)
    payload: Dict[str, Any] = {
        "title": args.title,
        "doc_type": args.doc_type,
        "summary": args.summary,
        "content_markdown": content,
        "tags": list(args.tag or []),
        "repo_rel_path": args.repo_path,
        "updated_by": args.actor,
    }
    if match is not None:
        payload["status"] = "active"
        res = raw_api_request(
            "PUT",
            f"/api/v1/project-owner/{args.project}/docs/{match['id']}",
            server=args.server,
            token=args.token,
            payload=payload,
        )
        print(f"[rbc-req] 已更新文档 #{res['id']} `{res['doc_slug']}` -> v{res['version']}")
    else:
        payload["doc_slug"] = args.slug
        res = raw_api_request(
            "POST",
            f"/api/v1/project-owner/{args.project}/docs",
            server=args.server,
            token=args.token,
            payload=payload,
        )
        print(f"[rbc-req] 已创建文档 #{res['id']} `{res['doc_slug']}` (v{res['version']})")
    return 0


def _cmd_meta_show(args: argparse.Namespace) -> int:
    vid = _resolve_venture_id(args)
    affair = raw_api_request("GET", f"/api/v1/rhythm/affair/{vid}", server=args.server, token=args.token)
    print(json.dumps(affair, ensure_ascii=False, indent=2))
    return 0


def _cmd_meta_update(args: argparse.Namespace) -> int:
    vid = _resolve_venture_id(args)
    src = Path(args.meta_file)
    if not src.is_absolute():
        src = (ROOT / src).resolve()
    spec = _load_structured_file(src)

    affair_patch = spec.get("affair")
    workbench_patch = spec.get("workbench")
    if args.dry_run:
        print(json.dumps({"venture_id": vid, "affair": affair_patch, "workbench": workbench_patch}, ensure_ascii=False, indent=2))
        return 0

    if isinstance(affair_patch, dict) and affair_patch:
        raw_api_request(
            "PUT",
            f"/api/v1/rhythm/affair/{vid}",
            server=args.server,
            token=args.token,
            payload=affair_patch,
        )
        print(f"[rbc-req] 已更新 Venture #{vid} 基础信息 ({list(affair_patch.keys())})")

    if isinstance(workbench_patch, dict) and workbench_patch:
        res = raw_api_request(
            "PUT",
            f"/api/v1/workbench/project/{vid}",
            server=args.server,
            token=args.token,
            payload=workbench_patch,
        )
        wb = res.get("workbench") or {}
        print(f"[rbc-req] 已更新 Workbench 元数据：slug={wb.get('slug')} archetype={wb.get('archetype')} repo_hints={wb.get('repo_hints')}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="rbc-req", description="RoboCute SailZen PM 本地闭环 CLI")
    parser.add_argument("--server", default="", help="SailZen 后端地址（留空自动读 SAIL_SERVER_URL / ~/.sailzen/machine.json）")
    parser.add_argument("--token", default="", help="SailZen Bearer Token")
    parser.add_argument("--project", default=DEFAULT_PROJECT_SLUG, help=f"项目语义 slug（默认 {DEFAULT_PROJECT_SLUG}）")

    sub = parser.add_subparsers(dest="command", required=True)

    p_fetch = sub.add_parser("fetch", help="按单号拉取 AI Context Pack（融合本地仓库文档摘录）")
    p_fetch.add_argument("issue_key", help="需求单号，如 ROBO-1")
    p_fetch.add_argument("--write", action="store_true", help="写入 .cache/req-context/<KEY>.md")
    p_fetch.add_argument("--out", default="")
    p_fetch.add_argument("--no-local-files", action="store_true")
    p_fetch.add_argument("--quiet", action="store_true")
    p_fetch.set_defaults(func=_cmd_fetch)

    p_list = sub.add_parser("list", help="列出需求单")
    p_list.add_argument("--status", default="open")
    p_list.add_argument("--milestone-id", type=int, default=None)
    p_list.add_argument("--release-id", type=int, default=None)
    p_list.add_argument("--track-id", type=int, default=None)
    p_list.add_argument("--executor", default="")
    p_list.add_argument("-q", "--query", default="")
    p_list.add_argument("--json", dest="as_json", action="store_true")
    p_list.set_defaults(func=_cmd_list)

    p_create = sub.add_parser("create", help="创建带递增单号的新需求单")
    p_create.add_argument("--title", required=True)
    p_create.add_argument("--desc", default="")
    p_create.add_argument("--type", default="research")
    p_create.add_argument("--priority", default="P1")
    p_create.add_argument("--executor", default="hybrid")
    p_create.add_argument("--assignee", default="")
    p_create.add_argument("--hours", type=float, default=4.0)
    p_create.add_argument("--cadence", default="")
    p_create.add_argument("--milestone-id", type=int, default=None)
    p_create.add_argument("--release-id", type=int, default=None)
    p_create.add_argument("--release-key", default="")
    p_create.add_argument("--track-id", type=int, default=None)
    p_create.add_argument("--track-key", default="")
    p_create.add_argument("--criteria", action="append", default=[])
    p_create.add_argument("--vault-note", action="append", default=[])
    p_create.add_argument("--repo-path", action="append", default=[])
    p_create.add_argument("--depends", action="append", default=[])
    p_create.add_argument("--sync-rhythm", action="store_true")
    p_create.add_argument("--json", dest="as_json", action="store_true")
    p_create.set_defaults(func=_cmd_create)

    p_st = sub.add_parser("status", help="流转需求单状态")
    p_st.add_argument("issue_key")
    p_st.add_argument("new_status")
    p_st.add_argument("--note", default="")
    p_st.add_argument("--actor", default="ai")
    p_st.set_defaults(func=_cmd_status)

    p_ur = sub.add_parser("update-req", help="更新已有需求单")
    p_ur.add_argument("issue_key")
    p_ur.add_argument("--title", default=None)
    p_ur.add_argument("--desc", default=None)
    p_ur.add_argument("--status", default=None)
    p_ur.add_argument("--type", dest="req_type", default=None)
    p_ur.add_argument("--priority", default=None)
    p_ur.add_argument("--executor", default=None)
    p_ur.add_argument("--assignee", default=None)
    p_ur.add_argument("--hours", type=float, default=None)
    p_ur.add_argument("--cadence", default=None)
    p_ur.add_argument("--milestone-id", type=int, default=None)
    p_ur.add_argument("--release-id", type=int, default=None)
    p_ur.add_argument("--release-key", default="")
    p_ur.add_argument("--track-id", type=int, default=None)
    p_ur.add_argument("--track-key", default="")
    p_ur.add_argument("--criteria", action="append", default=None)
    p_ur.add_argument("--repo-path", action="append", default=None)
    p_ur.add_argument("--vault-note", action="append", default=None)
    p_ur.add_argument("--depends", action="append", default=None)
    p_ur.add_argument("--tag", action="append", default=None)
    p_ur.add_argument("--cap", action="append", default=None)
    p_ur.add_argument("--note", default="")
    p_ur.add_argument("--actor", default="ai")
    p_ur.add_argument("--dry-run", action="store_true")
    p_ur.add_argument("--json", dest="as_json", action="store_true")
    p_ur.set_defaults(func=_cmd_update_req)

    p_ut = sub.add_parser("update-track", help="更新或归档已有长期主题")
    p_ut.add_argument("track_key")
    p_ut.add_argument("--title", default=None)
    p_ut.add_argument("--goal", default=None)
    p_ut.add_argument("--stage", default=None)
    p_ut.add_argument("--status", default=None)
    p_ut.add_argument("--category", default=None)
    p_ut.add_argument("--owner", default=None)
    p_ut.add_argument("--cadence-policy", default=None)
    p_ut.add_argument("--repo-path", action="append", default=None)
    p_ut.add_argument("--vault-note", action="append", default=None)
    p_ut.add_argument("--dry-run", action="store_true")
    p_ut.add_argument("--json", dest="as_json", action="store_true")
    p_ut.set_defaults(func=_cmd_update_track)

    p_cm = sub.add_parser("comment", help="追加需求进展说明")
    p_cm.add_argument("issue_key")
    p_cm.add_argument("content")
    p_cm.add_argument("--actor", default="ai")
    p_cm.set_defaults(func=_cmd_comment)

    p_commit = sub.add_parser("commit", help="带单号规范执行 Git 提交并回写 SailZen")
    p_commit.add_argument("issue_key")
    p_commit.add_argument("--vcs", choices=["git", "luisa"], default="git")
    p_commit.add_argument("-m", "--message", required=True)
    p_commit.add_argument("--stage-all", action="store_true")
    p_commit.add_argument("--status", default="")
    p_commit.add_argument("--author", default="ai")
    p_commit.add_argument("--dry-run", action="store_true")
    p_commit.set_defaults(func=_cmd_commit)

    p_sync = sub.add_parser("sync-commits", help="扫描近期 Git 提交历史并回写带 [ROBO-N] 单号的记录")
    p_sync.add_argument("--vcs", choices=["repo", "luisa", "both"], default="both")
    p_sync.add_argument("--limit", type=int, default=30)
    p_sync.add_argument("--dry-run", action="store_true")
    p_sync.set_defaults(func=_cmd_sync_commits)

    p_boot = sub.add_parser("bootstrap-rbc", help="一键初始化 RoboCute 5 个科研长期主题与 6 周周六版本节奏")
    p_boot.add_argument("--milestone-id", type=int, default=None)
    p_boot.add_argument("--milestone-label", default="")
    p_boot.add_argument("--weeks", type=int, default=6)
    p_boot.add_argument("--capacity", type=float, default=6.0)
    p_boot.add_argument("--dry-run", action="store_true")
    p_boot.set_defaults(func=_cmd_bootstrap_rbc)

    p_bg = sub.add_parser("bootstrap-gates", help="幂等注册 RoboCute 标准自动化门禁")
    p_bg.add_argument("--milestone-id", type=int, default=None)
    p_bg.add_argument("--dry-run", action="store_true")
    p_bg.set_defaults(func=_cmd_bootstrap_gates)

    p_tr = sub.add_parser("tracks", help="查看长期主题")
    p_tr.add_argument("--json", dest="as_json", action="store_true")
    p_tr.set_defaults(func=_cmd_tracks)

    p_rel = sub.add_parser("releases", help="查看周六版本日排期列表")
    p_rel.add_argument("--json", dest="as_json", action="store_true")
    p_rel.set_defaults(func=_cmd_releases)

    p_gt = sub.add_parser("gates", help="查看里程碑自动化门禁列表")
    p_gt.add_argument("--json", dest="as_json", action="store_true")
    p_gt.set_defaults(func=_cmd_gates)

    p_cp = sub.add_parser("checkpoint", help="为长期主题记录 Milestone 阶段检查点")
    p_cp.add_argument("track_key")
    p_cp.add_argument("--summary", required=True)
    p_cp.add_argument("--status", default="progressed", choices=["on_track", "progressed", "at_risk", "done"])
    p_cp.add_argument("--evidence", default="")
    p_cp.add_argument("--new-stage", default="")
    p_cp.add_argument("--milestone-id", type=int, default=None)
    p_cp.set_defaults(func=_cmd_checkpoint)

    p_disp = sub.add_parser("dispatch", help="从需求单派发跨机算力任务")
    p_disp.add_argument("issue_key")
    p_disp.add_argument("--job-type", required=True, help="gate_check|vulkan_build|benchmark_run")
    p_disp.add_argument("--node", default="")
    p_disp.add_argument("--cap", action="append", default=[])
    p_disp.add_argument("--title", default="")
    p_disp.add_argument("--priority", type=int, default=7)
    p_disp.add_argument("--suite", default="")
    p_disp.add_argument("--backend", default="vk")
    p_disp.add_argument("--payload-json", default="")
    p_disp.add_argument("--dry-run-job", action="store_true")
    p_disp.add_argument("--dry-run", action="store_true")
    p_disp.set_defaults(func=_cmd_dispatch)

    p_sp = sub.add_parser("sync-plan", help="从 JSON/YAML 计划文件幂等同步主题、门禁与需求单到 SailZen Studio")
    p_sp.add_argument("plan_file")
    p_sp.add_argument("--update-existing", action="store_true")
    p_sp.add_argument("--dry-run", action="store_true")
    p_sp.set_defaults(func=_cmd_sync_plan)

    p_rd = sub.add_parser("readiness", help="查看 6 周 Milestone 验收体检")
    p_rd.add_argument("--milestone-id", type=int, default=None)
    p_rd.add_argument("--json", dest="as_json", action="store_true")
    p_rd.set_defaults(func=_cmd_readiness)

    p_chk = sub.add_parser("check-commit-msg", help="校验提交说明是否携带 [ROBO-N]")
    p_chk.add_argument("message")
    p_chk.add_argument("--allow-chore", action="store_true")
    p_chk.set_defaults(func=_cmd_check_commit_msg)

    # Project Owner Board
    p_board = sub.add_parser("board", help="读写 SailZen Project Owner 人机公用对齐白板")
    b_sub = p_board.add_subparsers(dest="board_cmd", required=True)
    p_bs = b_sub.add_parser("show", help="查看当前云端对齐白板")
    p_bs.add_argument("--json", dest="as_json", action="store_true")
    p_bs.set_defaults(func=_cmd_board_show)
    p_bu = b_sub.add_parser("sync", help="用本地 JSON/YAML 快照同步更新云端对齐白板")
    p_bu.add_argument("board_file")
    p_bu.add_argument("--note", default="")
    p_bu.add_argument("--actor", default="ai")
    p_bu.add_argument("--dry-run", action="store_true")
    p_bu.set_defaults(func=_cmd_board_sync)

    # Project Owner Docs
    p_docs = sub.add_parser("docs", help="管理 SailZen 云端项目通用文档库")
    d_sub = p_docs.add_subparsers(dest="docs_cmd", required=True)
    p_dl = d_sub.add_parser("list", help="列出云端项目文档")
    p_dl.add_argument("--all", action="store_true", help="包含已归档文档")
    p_dl.add_argument("--json", dest="as_json", action="store_true")
    p_dl.set_defaults(func=_cmd_docs_list)
    p_da = d_sub.add_parser("archive", help="归档过时的云端项目文档")
    p_da.add_argument("doc_id", type=int)
    p_da.add_argument("--actor", default="ai")
    p_da.set_defaults(func=_cmd_docs_archive)
    p_du = d_sub.add_parser("upsert", help="从本地 Markdown 文件创建或更新云端项目文档")
    p_du.add_argument("--slug", required=True)
    p_du.add_argument("--title", required=True)
    p_du.add_argument("--type", dest="doc_type", default="spec", choices=["brainstorm", "spec", "decision", "progress", "note"])
    p_du.add_argument("--summary", default="")
    p_du.add_argument("--file", required=True)
    p_du.add_argument("--repo-path", default="")
    p_du.add_argument("--tag", action="append", default=[])
    p_du.add_argument("--actor", default="ai")
    p_du.set_defaults(func=_cmd_docs_upsert)

    # Workbench Meta & Rhythm Venture
    p_meta = sub.add_parser("meta", help="查看或更新 Venture 描述与 Workbench 科研立项章程")
    m_sub = p_meta.add_subparsers(dest="meta_cmd", required=True)
    p_ms = m_sub.add_parser("show", help="查看 Venture 基础元数据")
    p_ms.add_argument("--venture-id", type=int, default=None)
    p_ms.set_defaults(func=_cmd_meta_show)
    p_mu = m_sub.add_parser("update", help="更新 Venture 描述与 Workbench ResearchCharter")
    p_mu.add_argument("meta_file")
    p_mu.add_argument("--venture-id", type=int, default=None)
    p_mu.add_argument("--dry-run", action="store_true")
    p_mu.set_defaults(func=_cmd_meta_update)

    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except ReqCliError as exc:
        print(f"[rbc-req] 错误: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
