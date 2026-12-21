# RoboCute

**LuisaCompute-backed Vulkan 1.4+ Frontier R&D Sandbox for HatFactory (HF)**

RoboCute 是独立游戏 **《帽子工厂》（HatFactory / HF）** 的前沿技术试验场，与 HF 共享 **LuisaCompute (`next` / Vulkan 1.4+ / XIR)** 底层，用于在零生产噪音环境下探索渲染、物理与 AI 效果上限，技术稳定后再重写合入 HF 的自研 Godot 引擎。

## 核心研究方向

- **实时稀疏 SDF 场景渲染、流送与动画**
- **四面体 Splat 渲染与混合可见性管线**
- **物理模拟耦合（IPC 齿轮物理等）**
- **自研 NPR 材质与光线追踪**
- **AI 动画、决策与 BattleSim 强化学习接入、论文复现**

## 保留骨架

- **基础渲染器**：`rbc/render_plugin`、`rbc/oidn_plugin`、`rbc/shader`（Vulkan 主线）、`rbc/clangcxx`、`rbc/rbcxx`
- **基础场景定义与运行时**：`rbc/core`、`rbc/runtime`（`rbc_world` / `rbc_graphics` / `rbc_anim`）、`rbc/project_plugin`、`rbc/importer_plugin`、`rbc/sample_graphics`
- **Python 实验接口**：`rbc/extensions/{ext_c,lcapi_c}` + 精简版 `src/robocute`（`App` / `Scene` / `ResourceManager` / `rbc_ext` / `luisa`）
- **构建与代码生成**：`xmake` + `src/rbc_build` + `src/rbc_meta`（`@reflect`）

> Qt 编辑器与旧 ComfyUI/FastAPI 节点服务端已移除；Electron 扩展（`rbc/extensions/ext_node`、`samples/electron`）暂停开发，默认关闭。

## 文档导航

- [路线图与北极星指标](dev/Roadmap.md)
- [SIGGRAPH 2025–2026 前沿论文调研与 PhaseTree 复现](dev/siggraph-2025-2026-sdf-survey.md)
- [SailZen PM 接入指南](sailzen-integration.md)
- [构建与验证指南](BUILD.md)
- [架构总览](design/Architecture.md)
- [着色器变体系统](design/shader-variants.md)
- [开发者指南](DeveloperGuide.md)
- [Python & World API](api/world_api.md)
