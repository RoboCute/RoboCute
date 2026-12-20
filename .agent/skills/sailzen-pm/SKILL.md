---
name: sailzen-pm
description: |
  RoboCute 接入 SailZen PM（Studio 需求单/长期主题/自动化门禁 + Project Owner 人机对齐白板 + Workbench 科研章程）的项目协作技能。
  在 RoboCute 仓库内接单、拉取 ROBO-N 上下文、带单号提交并回写、同步科研计划、更新云端对齐白板/项目文档、或扩展 worker_handlers.py 时必须阅读本技能。
---

# RoboCute × SailZen PM 协作规范

本技能约束在 `RoboCute` 仓库工作的 AI Agent 如何通过 **SailZen Studio 控制面** 与 **Project Owner 人机对齐白板** 协同推进面向 HatFactory (HF) 的前沿科研迭代。

关联资产与单一信源：
- 项目接入指南：[docs/sailzen-integration.md](../../../docs/sailzen-integration.md)
- 路线图与北极星：[docs/dev/Roadmap.md](../../../docs/dev/Roadmap.md)
- 本地 PM 闭环 CLI：[scripts/rbc_req.py](../../../scripts/rbc_req.py)
- Studio Worker 执行器：[scripts/worker_handlers.py](../../../scripts/worker_handlers.py)
- 声明式计划与白板快照：`docs/meta/{project-meta.json,board-state.json,roadmap-plan.json}`

---

## 0. 北极星与项目红线

1. **北极星指标（North Star）**：聚焦 **高效稀疏 SDF 场景渲染/流送/动画** 与 **基于 LuisaCompute Vulkan 1.4+ / XIR 的产品级渲染器科研迭代**（含四面体 Splat、自研 NPR、光追、IPC 接触物理、AI 动画决策与 BattleSim RL / 论文复现），成熟架构按需移植回 `HatFactory (HF)` 魔改 Godot 引擎。
2. **纯 Vulkan 1.4+ 基线**：所有构建、着色器变体与门禁验证默认走 `vk`（`rbc/shader/shader_variants.json = ["vk"]`），不恢复已移除的 Qt 编辑器与旧版 ComfyUI/FastAPI 节点流；Electron（`rbc/extensions/ext_node`、`samples/electron`）保持暂停冻结。
3. **禁止在云端载荷或白板中硬编码本机盘符**：`repo_paths`、`repo_hints`、`patrol_workspace_rel_path` 一律使用项目相对 POSIX 路径或语义仓库名（如 `RoboCute`、`LuisaCompute`）。
4. **双仓协同原则**：`RoboCute`（主开发分支 `hf_dev`）与 `thirdparty/LuisaCompute`（`next`）+ `EASTL`（`master`）共用同一套 Vulkan 1.4+ / XIR 后端；遇到上游 LC/EASTL 缺陷应沉淀最小可验证修复，经确认后回推上游。
5. **通过脚本读写 SailZen 云端状态**：一切需求单流转、计划同步、白板更新与云端文档归档统一走 `uv run python scripts/rbc_req.py ...`，保留可审计的 JSON 快照与 revision 历史。

---

## 1. 按单号接单 → 开发/实验 → 带单号提交闭环（`ROBO-N`）

当 SailZen Studio（`project_slug = robocute`，前缀 `ROBO`）存在待办科研/工程需求单时，遵循以下闭环：

1. **拉取单号前因后果 Context Pack**：
   ```powershell
   uv run python scripts/rbc_req.py fetch ROBO-2 --write
   ```
   自动写入 `.cache/req-context/ROBO-2.md`（不污染 Git 工作区），聚合云端单号描述、验收标准、所属长期主题、前置依赖及本地仓库文档摘录。
2. **开始推进并记录状态/批注**：
   ```powershell
   uv run python scripts/rbc_req.py status ROBO-2 in_progress --note "启动稀疏体素 SDF 流送原型"
   uv run python scripts/rbc_req.py comment ROBO-2 "RTX 5070 Ti 1440p 首轮基线 P99=1.8ms"
   ```
3. **带 `[ROBO-N]` 单号规范提交并回写 SailZen**：
   - Git 提交说明携带 `[ROBO-N]` 前缀（如 `[ROBO-2] 实现稀疏体素砖池流送与 Vulkan 渲染原型`）。
   - 推荐直接一键提交并回写：
     ```powershell
     uv run python scripts/rbc_req.py commit ROBO-2 --vcs git -m "完成稀疏体素流送原型" --status in_review
     ```
   - 若已手动 `git commit`，执行 `uv run python scripts/rbc_req.py sync-commits --vcs both` 幂等回写近期带单号提交。
4. **6 周 Milestone 长期主题检查点**：
   - 科研主题采用 `cadence_policy="milestone"`（不强求每周产出，但每 6 周 Milestone 体检需留存检查点或实验结论）：
     ```powershell
     uv run python scripts/rbc_req.py checkpoint sparse-sdf-scene --status progressed --summary "完成砖池流送初版压测" --evidence "docs/dev/Roadmap.md"
     uv run python scripts/rbc_req.py readiness
     ```

---

## 2. 同步云端计划、对齐白板与科研章程

| 目的 | 命令 |
|---|---|
| 查看当前需求单 / 长期主题 / 门禁 | `uv run python scripts/rbc_req.py list --status all` / `tracks` / `gates` |
| 幂等同步声明式计划（先 `--dry-run`） | `uv run python scripts/rbc_req.py sync-plan docs/meta/roadmap-plan.json --update-existing` |
| 初始化 5 个科研主题与 6 周周六节奏 | `uv run python scripts/rbc_req.py bootstrap-rbc --weeks 6` |
| 查看 / 同步 Project Owner 对齐白板 | `uv run python scripts/rbc_req.py board show` / `board sync docs/meta/board-state.json --note "..."` |
| 列出 / 归档 / 更新云端项目文档 | `uv run python scripts/rbc_req.py docs list --all` / `docs archive <id>` / `docs upsert --slug ... --title ... --file ...` |
| 查看 / 更新 Venture 描述与科研章程 | `uv run python scripts/rbc_req.py meta show` / `meta update docs/meta/project-meta.json` |

---

## 3. 扩展自动化门禁与跨机 Worker 任务（`scripts/worker_handlers.py`）

`sailzen worker run` 通过 `--job-json` / `--output-json` 调用 `scripts/worker_handlers.py`：
- `gate_check`：`suite=fast` 跑 7 个 C++ Boost.UT + `uv run pytest`；`suite=full` 追加 `RBCXX_RUN_BUILD_TESTS=1` 增量着色器测试与 RTX 5070 Ti 实机 Vulkan GPU 冒烟。
- `vulkan_build`：执行 `uv run gen` → `xmake` → `uv run pre-pack releasedbg`。
- `benchmark_run`：运行指定相对路径 Python 渲染/物理基准脚本并回传指标与图像产物。

新增 `job_type` 时在 `scripts/worker_handlers.py` 中新增 `_handle_<job_type>(payload)` 并在本地用临时 `--job-json` / `--output-json` 演练通过后再派单。
