# RoboCute

**LuisaCompute-backed Vulkan 1.4+ Frontier R&D Sandbox for HatFactory (HF)**

[![Python](https://img.shields.io/badge/Python-3.14+-blue.svg)](https://www.python.org/)
[![Backend](https://img.shields.io/badge/Backend-Vulkan%201.4%2B%20%7C%20LuisaCompute%20XIR-red.svg)](https://github.com/LuisaGroup/LuisaCompute)
[![License](https://img.shields.io/badge/License-Apache%202.0-blue.svg)](Licenses/Apache-2.0.txt)

---

## 🎯 Positioning / 项目定位

RoboCute 是独立游戏 **《帽子工厂》（HatFactory / HF）** 的**前沿图形、稀疏 SDF、物理与 AI 技术攻关试验场**。

- **为什么独立拆分**：游戏主仓需要优先保障内容生产与稳定性；RoboCute 与 HF 共享同一套 **LuisaCompute（`next` / Vulkan 1.4+ / XIR）** 底层，拆出纯粹的科研/原型仓库后，可以无顾虑地冲击技术上限，验证稳定后再重写合入 HF 的自研 Godot 引擎。
- **核心攻关方向**：
  - **实时高效稀疏 SDF 场景渲染、流送与动画**（HF 最核心的效果上限问题）
  - **四面体 Splat 渲染**与混合可见性管线
  - **物理模拟耦合**（如 IPC 齿轮物理 / 刚柔体接触）
  - **自研 NPR / 泥塑瓷釉风格化材质与光线追踪**
  - **AI 动画、决策与 BattleSim 强化学习接入**、相关前沿论文复现

## 🧱 Architecture & Kept Scope / 保留架构

```text
RoboCute/
├── rbc/
│   ├── core/              # 基础数据结构、反射、序列化、内存与协程
│   ├── runtime/           # 场景/世界定义（rbc_world）、图形抽象（rbc_graphics）、动画与 IO
│   ├── render_plugin/     # 基础路径追踪/光栅渲染管线与后处理
│   ├── oidn_plugin/       # Open Image Denoise 降噪插件
│   ├── project_plugin/    # 项目清单与资源管理
│   ├── importer_plugin/   # glTF / OBJ / FBX / EXR / PLY 等资产导入
│   ├── clangcxx/ & rbcxx/ # 基于 LLVM 22 + LC XIR 的着色器编译与变体管理
│   ├── shader/            # 着色器源码与变体清单（Vulkan 主线）
│   ├── sample_graphics/   # 独立图形运行时（sample_graphics_bin / 共享库）
│   ├── extensions/        # Python 绑定（rbc_ext_c / lcapi_c）；ext_node（Electron，暂停）
│   └── tests/             # C++ Boost.UT 单元测试（ut_*）
├── src/
│   ├── robocute/          # 精简 Python 运行时封装（App / Scene / Resource / rbc_ext / luisa）
│   ├── rbc_meta/          # @reflect Python→C++ 反射与序列化定义
│   └── rbc_build/         # prepare / gen / pre-pack 构建与打包脚本
├── samples/               # 核心渲染、材质、Shader、Codegen 样例（samples/electron 暂停）
├── test/                  # Python pytest 测试套件
├── thirdparty/            # LuisaCompute（next）及精简核心三方库
└── xmake/                 # Xmake 构建规则与配置
```

> **已移除**：Qt 编辑器（`rbc/editor`、`rbc/tool`、`xmake/qt`、`qt_node_editor`）、旧 ComfyUI/FastAPI 节点图服务端（`custom_nodes/`、`src/robocute/*service*`）及无用历史残留。  
> **已暂停**：Electron 视口扩展（`rbc/extensions/ext_node`、`samples/electron`），默认 `rbc_ext_node = false`。

## 🚀 Quick Start / 快速开始

### Prerequisites / 前置条件

- **Windows x64** + 支持 **Vulkan 1.4+** 的 GPU 驱动
- **Xmake** `3.0.6+`
- **LLVM / Clang**（`clang-cl` 工具链）
- **uv**（Python 3.14+ 环境管理）
- **7-Zip**（资源解压）

### Build & Verify / 编译与验证

```powershell
# 1. 同步 Python 依赖
uv sync --extra dev

# 2. 准备第三方库、LLVM/OIDN/渲染资源与 xmake 配置
uv run prepare -y

# 3. 执行 @reflect 代码生成（C++ 序列化 + pybind11 绑定）
uv run gen

# 4. 配置并全量构建（releasedbg 模式会同时构建 rbcxx 与 Vulkan 着色器）
xmake f -p windows -m releasedbg --toolchain=clang-cl -c
xmake

# 5. 安装编译产物与 Vulkan Shader 到 Python 扩展目录
uv run pre-pack releasedbg

# 6. 运行测试
uv run pytest
xmake run ut_core
xmake run ut_render
xmake run ut_shader_runtime
```

### Run Standalone Graphics Runtime / 运行独立渲染样例

```powershell
xmake run sample_graphics_bin vk <binary_dir> <project_dir>
```

## 📚 Documentation / 文档

- [构建指南](docs/BUILD.md)
- [架构设计](docs/design/Architecture.md)
- [着色器变体管线](docs/design/shader-variants.md)
- [开发文档](docs/DeveloperGuide.md)

## 📄 License

Licensed under the [Apache-2.0 License](Licenses/Apache-2.0.txt).
