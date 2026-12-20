import json
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import rbc_req  # noqa: E402
import worker_handlers  # noqa: E402


def test_validate_and_format_issue_key() -> None:
    assert rbc_req.validate_issue_key("robo-2") == "ROBO-2"
    assert rbc_req.format_commit_message("robo-2", "add sparse sdf benchmark") == "[ROBO-2] add sparse sdf benchmark"
    assert rbc_req.format_commit_message("ROBO-2", "[ROBO-2] already tagged") == "[ROBO-2] already tagged"
    with pytest.raises(rbc_req.ReqCliError):
        rbc_req.validate_issue_key("invalid_key")


def test_extract_and_check_commit_messages() -> None:
    assert rbc_req.extract_issue_keys_from_message("[ROBO-2] fix brick pool & ROBO-3") == ["ROBO-2"]
    assert rbc_req.extract_issue_keys_from_message("ROBO-4: dynamic sdf deform") == ["ROBO-4"]
    ok, keys, _ = rbc_req.check_commit_message_has_key("[ROBO-1] reboot baseline")
    assert ok and keys == ["ROBO-1"]
    ok_chore, keys_chore, _ = rbc_req.check_commit_message_has_key("chore(docs): update readme", allow_chore=True)
    assert ok_chore and keys_chore == []
    ok_bad, _, _ = rbc_req.check_commit_message_has_key("random message")
    assert not ok_bad


def test_parse_git_log_lines() -> None:
    sample = "917e7441\x1fsailing\x1f2026-12-20 21:00:00 +0800\x1f[ROBO-1] restart\nabcdef01\x1fsailing\x1f2026-12-20 21:05:00 +0800\x1fchore: misc\n"
    records = rbc_req.parse_git_log_lines(sample, vcs="git", branch="hf_dev")
    assert len(records) == 1
    assert records[0]["issue_key"] == "ROBO-1"
    assert records[0]["rev"] == "917e7441"
    assert records[0]["branch"] == "hf_dev"


def test_enrich_context_with_local_files(tmp_path: Path) -> None:
    doc = tmp_path / "docs" / "note.md"
    doc.parent.mkdir(parents=True)
    doc.write_text("# Sparse SDF Notes\nTarget: 1440p P99 < 2ms", encoding="utf-8")
    enriched = rbc_req.enrich_context_with_local_files(
        "# Base Context",
        repo_paths=["docs/note.md", "../escape.md"],
        vault_notes=["project.robocute.research.sparse-sdf"],
        repo_root=tmp_path,
    )
    assert "Sparse SDF Notes" in enriched
    assert "escape.md" not in enriched
    assert "project.robocute.research.sparse-sdf" in enriched


def test_meta_manifests_are_valid_json() -> None:
    meta_dir = REPO_ROOT / "docs" / "meta"
    project_meta = json.loads((meta_dir / "project-meta.json").read_text(encoding="utf-8"))
    board_state = json.loads((meta_dir / "board-state.json").read_text(encoding="utf-8"))
    roadmap_plan = json.loads((meta_dir / "roadmap-plan.json").read_text(encoding="utf-8"))

    assert project_meta["workbench"]["slug"] == "robocute"
    assert project_meta["workbench"]["archetype"] == "research"
    assert len(board_state["current_goals"]) >= 2
    assert len(roadmap_plan["tracks"]) == 5
    assert len(roadmap_plan["gates"]) == 2
    assert len(roadmap_plan["requirements"]) >= 5


def test_worker_handler_rejects_unknown_job() -> None:
    res = worker_handlers.dispatch_job({"job_type": "unknown_type", "payload": {}})
    assert not res["ok"]
    assert res["status"] == "failed"
