# RoboCute 构建与验证文档

RoboCute 使用 **Xmake（C++20 / `clang-cl`）+ uv（Python 3.14+）** 组织构建，默认锁定 **Vulkan (`vk`)** 单后端并基于最新 `thirdparty/LuisaCompute`（`next` / XIR）。

## 前置环境

1. **Windows x64** 及支持 **Vulkan 1.4+** 的最新显卡驱动
2. **Xmake** `3.0.6+`
3. **LLVM / Clang**（`clang-cl` 在 `PATH` 中）
4. **uv**（管理 Python 3.14+ 虚拟环境与构建脚本）
5. **7-Zip**（解压预构建工具链与渲染资源）

## 完整构建流程

```powershell
# 1. 同步 Python 依赖（含开发与测试工具）
uv sync --extra dev

# 2. 准备第三方仓库、LLVM 22 / OIDN / render_resources 与 xmake 配置
uv run prepare -y

# 3. 运行 @reflect 代码生成（C++ 序列化与 pybind11 绑定）
uv run gen

# 4. 配置并全量编译（使用 releasedbg 模式以启用 rbcxx 与 Vulkan 着色器编译）
xmake f -p windows -m releasedbg --toolchain=clang-cl -c
xmake

# 5. 打包 DLL / .pyd / Vulkan shader 到 src/robocute/rbc_ext/_C
uv run pre-pack releasedbg
```

> **说明**：`rbc/clangcxx` 与 `rbc/rbcxx` 仅在非 `debug` 模式（`releasedbg` / `release`）下构建，日常开发推荐使用 `releasedbg`。

## 验证与测试

### C++ 单元测试（Boost.UT）

```powershell
xmake run ut_test
xmake run ut_basic
xmake run ut_core
xmake run ut_anim
xmake run ut_render
xmake run ut_shader_runtime
xmake run ut_coro
```

### Python 测试

```powershell
uv run pytest
```

若需顺带执行 `rbcxx` 真实 Vulkan 着色器增量构建回归测试：

```powershell
$env:RBCXX_RUN_BUILD_TESTS = "1"
uv run pytest test/test_rbcxx_variant_build.py
```

### 独立图形运行时

```powershell
xmake run sample_graphics_bin vk <binary_dir> <project_dir>
```

## IDE 支持

- 生成 `compile_commands.json`（供 `clangd`）：
  ```powershell
  xmake project -k compile_commands
  ```
- 生成 Shader LSP `compile_commands.json`：运行 `rbc/shader/gen_json.cmd`

## Electron 扩展（已暂停）

`rbc/extensions/ext_node` 与 `samples/electron` 已暂停开发，`xmake/option_meta.lua` 中 `rbc_ext_node` 默认关闭，常规构建与 `uv run prepare -y` 不会触发任何 Node/Electron 依赖。
