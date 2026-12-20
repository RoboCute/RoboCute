# RoboCute 接入 SailZen PM 控制面指南

本文档定义 **RoboCute**（Venture `#9`，`slug = robocute`，单号前缀 `ROBO`）如何接入 **SailZen Studio 控制面**、**Project Owner 人机公用对齐白板** 与 **Workbench 科研立项章程**。

---

## 1. 定位与北极星指标

- **项目定位**：独立游戏 **HatFactory (HF)** 的前沿图形、稀疏 SDF、物理仿真与 AI 科研实验场（`archetype = research`），与 HF 共用 **LuisaCompute (`next` / Vulkan 1.4+ / XIR)** 后端。
- **北极星主轴**：
  1. **高效稀疏 SDF 场景渲染、流送与动态形变/动画**：攻克大规模稀疏体素/Brick 流送与压缩、GPU 空间查询与动态泥塑形变动画上限。
  2. **产品级 LuisaCompute Vulkan 1.4+ / XIR 渲染器科研迭代**：探索稳定四面体 Splat、自研泥塑/瓷偶 NPR 材质、实时/离线光追混合管线，以及 IPC 接触物理（齿轮/刚柔体）、AI 动画决策与 BattleSim RL / 论文复现；成熟架构反哺 HF 魔改 Godot 引擎。

---

## 2. 仓内 PM 工具链与单一信源

| 路径 | 职责 |
|---|---|
| `scripts/rbc_req.py` | SailZen PM 本地闭环 CLI（需求单 `ROBO-N`、长期主题、门禁、6 周 Milestone、对齐白板、云端文档、科研章程） |
| `scripts/worker_handlers.py` | SailZen Studio Worker 执行器（`gate_check` / `vulkan_build` / `benchmark_run`） |
| `.agent/skills/sailzen-pm/SKILL.md` | 仓内 AI Agent 协作规范与命令速查 |
| `docs/meta/project-meta.json` | Venture `#9` 描述与 Workbench `ResearchCharter` 源定义 |
| `docs/meta/board-state.json` | Project Owner 人机公用对齐白板源定义 |
| `docs/meta/roadmap-plan.json` | Studio 长期主题（5 轨）、自动化门禁（2 项）与 `ROBO-N` 需求单声明式计划 |

连接配置自动按优先级读取：`--server` / `--token` → 环境变量 `SAIL_SERVER_URL` / `SAILZEN_API_TOKEN` → `~/.sailzen/machine.json`。

---

## 3. 五大长期科研主题（Long-term Research Tracks）

所有主题采用 `cadence_policy = "milestone"`（不强求每周版本产出，每 6 周 Milestone 验收体检需有检查点或实验推进）：

| `track_key` | 主题 | 定位 |
|---|---|---|
| `sparse-sdf-scene` | 高效稀疏 SDF 场景渲染、流送与动态形变/动画体系 | 北极星主轴 1 |
| `prod-vk-renderer` | 产品级 LuisaCompute Vulkan 1.4+ / XIR 渲染器与 NPR / 光追 / 四面体 Splat | 北极星主轴 2 |
| `physics-ipc-sim` | IPC 增量势接触物理（齿轮/刚柔体耦合）与 SDF 场景交互仿真 | 前沿物理耦合 |
| `ai-anim-battlesim-rl` | AI 动画决策、BattleSim 强化学习与前沿图形/AI 论文复现 | AI & 论文复现 |
| `lc-vk-infra` | LuisaCompute `next` / Vulkan 1.4+ / `rbcxx` 编译链与上游协同底座 | 底层基础设施 |

---

## 4. 常用工作流速查

```powershell
# 1) 初始化长期主题与 6 周周六节奏（可先 --dry-run）
uv run python scripts/rbc_req.py bootstrap-rbc --weeks 6

# 2) 幂等同步声明式科研计划（主题 + 门禁 + ROBO-N 需求单）
uv run python scripts/rbc_req.py sync-plan docs/meta/roadmap-plan.json --update-existing

# 3) 同步 Venture 描述 / ResearchCharter 与 Project Owner 对齐白板
uv run python scripts/rbc_req.py meta update docs/meta/project-meta.json
uv run python scripts/rbc_req.py board sync docs/meta/board-state.json --note "同步仓库重启基线与北极星"

# 4) 按单号接单 → 推进 → 带 [ROBO-N] 提交并回写
uv run python scripts/rbc_req.py fetch ROBO-2 --write
uv run python scripts/rbc_req.py status ROBO-2 in_progress --note "启动稀疏体素 SDF 流送实验"
uv run python scripts/rbc_req.py commit ROBO-2 --vcs git -m "完成稀疏体素流送原型" --status in_review

# 5) 查看 6 周 Milestone 验收体检
uv run python scripts/rbc_req.py readiness
```
