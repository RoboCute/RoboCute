# RoboCute Roadmap（2026-12 重启 · HF 前沿科研实验场版）

**最后更新**: 2026-12-20  
**当前分支**: `hf_dev`（旧版重启前基线已归档为 tag `archive/pre-hf-reboot-202612`）  
**云端项目管理**: SailZen Studio (`slug = robocute`, 前缀 `ROBO`) · 接入指南见 [sailzen-integration.md](../sailzen-integration.md)  
**前沿论文调研池**: [SIGGRAPH 2025–2026 全景调研与 PhaseTree 复现报告](siggraph-2025-2026-sdf-survey.md)（覆盖 `sparse-sdf-scene` / `prod-vk-renderer` / `physics-ipc-sim` / `ai-anim-battlesim-rl` 五大方向，供各主轴复用）

---

## 1. 北极星指标（North Star）

RoboCute 不再承担通用桌面编辑器或旧版 ComfyUI 节点流宿主职责，而是作为独立游戏 **HatFactory (HF)** 的**前沿图形、稀疏 SDF、物理与 AI 科研实验场**，与 HF 共用 **LuisaCompute (`next` / Vulkan 1.4+ / XIR)** 后端。未来迭代严格围绕两条北极星主轴展开：

1. **高效稀疏 SDF 场景渲染、流送与动态形变/动画**：攻克大规模稀疏体素/Brick 流送压缩、GPU 空间查询、实时 Raymarch/混合渲染及泥塑动态形变动画的性能与画质上限。
2. **产品级 Vulkan 1.4+ / XIR 渲染器与科研复现底座**：沉淀面向生产可移植的渲染器架构，系统性探索稳定四面体 Splat 渲染、自研泥塑/瓷偶 NPR 材质、实时/离线光线追踪、IPC 接触物理（齿轮/刚柔体）、AI 动画决策与 BattleSim RL / 论文复现，验证成熟后反哺 HF 魔改 Godot 引擎。

---

## 2. 真实演进线与 2026-12-20 重启基线

| 阶段 | 时间 | 关键里程碑与状态 |
|---|---|---|
| 引擎地基 | 2026-02 ~ 03 | `codegenx` 反射代码生成、`AnimComponent`、`lcpp`/`lcgs` 迁移完成 |
| 管线重构 | 2026-07 ~ 08 | 离线路径追踪模块化、`shader_variants`、`rbcxx` + LLVM 22 + Python 3.14 升级完成 |
| 桌面壳探索（已暂停） | 2026-10 | Electron N-API (`rbc/extensions/ext_node`) 与 `samples/electron` 已冻结暂停；未提交的 `@robocute/dsh-plugin` 草稿已清理，`feature/sikao-node-runtime` 历史提交 `92b7a152` 保留备查 |
| **重启清场与纯 Vulkan 升级** | **2026-12-20** | **已完成**：移除 Qt 编辑器、旧版 ComfyUI/FastAPI 节点流与死第三方库（净删 36.7 万行）；`thirdparty/LuisaCompute` 升级至最新 `origin/next`（`65122a352`，含已推送上游的 `ast2xir` 修复与 `EASTL 8b64146` 对齐修复）；全线切换纯 Vulkan 1.4+；`xmake`、`pre-pack`、7 个 C++ Boost.UT、30 项 `pytest`（含冷缓存增量着色器构建）与 RTX 5070 Ti 实机 GPU 冒烟全部通过；接入 SailZen PM 控制面 |

---

## 3. 五大科研长期主题与阶段路线

| Track Key | 科研方向 | 阶段目标与验收指标 |
|---|---|---|
| `sparse-sdf-scene` | **高效稀疏 SDF 场景渲染、流送与动态形变/动画**（北极星 1） | 1) 构建稀疏体素/Brick 流送与压缩渲染基线（RTX 5070 Ti 1440p 帧耗时、显存占用与流送吞吐基准）；<br>2) 验证动态稀疏 SDF 局部脏区更新与无骨骼/物理驱动形变动画 |
| `prod-vk-renderer` | **产品级 Vulkan 1.4+ / XIR 渲染器与 NPR / 光追 / 四面体 Splat**（北极星 2） | 1) 梳理 `rbc_render_plugin` 可组合 Pass 框架；<br>2) 探索稳定四面体 Splat 渲染原型；<br>3) 验证自研泥塑/瓷偶 NPR 材质与光追/路径追踪混合着色 |
| `physics-ipc-sim` | **IPC 增量势接触物理（齿轮/刚柔体耦合）** | 接入 IPC 求解器原型，验证复杂机械齿轮无穿透啮合及与稀疏 SDF 场景的双向碰撞交互 |
| `ai-anim-battlesim-rl` | **AI 动画决策、BattleSim RL 与论文复现** | 搭建低摩擦 Python + Vulkan 实验脚手架，支持 BattleSim 强化学习训练循环与物理/AI 动画顶会论文复现 |
| `lc-vk-infra` | **LuisaCompute `next` / Vulkan 1.4+ / `rbcxx` 编译链** | 维护与 HF 一致的 Strict-XIR / Vulkan 1.4+ 底座与自动化门禁，持续向上游反哺编译器与后端修复 |

---

## 4. 近期里程碑规划（2026-12 ~ 2027-Q1）

- **M0（已完成 · 2026-12-20）— 重启清场、纯 Vulkan 1.4+ 基线与 SailZen PM 接入**（`ROBO-1`）
  - 精简代码库、升级 LC `next` + 上游修复推送、全量构建/单测/GPU 冒烟全绿、接入 SailZen Studio 与对齐白板。
- **M1（计划中 · 2027-W02）— 稀疏 SDF 场景渲染与流送量化基线**（`ROBO-2`）
  - 跑通稀疏体素 SDF 场景加载/流送/实时渲染与性能/显存评测脚本，形成面向 HF 的可迁移结论。
- **M2（计划中 · 2027-W04）— 产品级渲染器 Pass 抽象与四面体 Splat / NPR + 光追原型**（`ROBO-3`, `ROBO-4`）
  - 建立可复用实验 Pass 接口，跑通稳定四面体 Splat 与泥塑 NPR + 光追混合着色验证，以及动态 SDF 形变原型。
- **M3（计划中 · 2027-W06）— IPC 齿轮物理耦合与 BattleSim RL / AI 动画实验闭环**（`ROBO-5`, `ROBO-6`）
  - 完成 IPC 齿轮接触仿真最小闭环与 BattleSim RL / AI 动画脚手架验证。

---

## 5. 快速回归与同步入口

```powershell
# 全量构建与打包
uv run gen
xmake f -p windows -m releasedbg --toolchain=clang-cl -c
xmake -j 24
uv run pre-pack releasedbg

# 测试门禁
uv run pytest -v

# SailZen PM 同步与体检
uv run python scripts/rbc_req.py list --status all
uv run python scripts/rbc_req.py readiness
```
