---
name: maintain-project
description: Project maintenance and development workflow for RoboCute (HF frontier R&D sandbox)
triggers:
  - file_types: [".py", ".cpp", ".hpp", ".h", ".lua", ".md"]
  - keywords: ["build", "compile", "test", "debug", "clean", "vulkan", "sdf"]
---

# RoboCute Project Maintenance Skill

This skill guides development and maintenance of **RoboCute** after its 2026-12 reboot as the **frontier R&D sandbox for HatFactory (HF)**.

## Project Positioning

- **Mission**: Explore rendering, sparse SDF streaming/animation, tetrahedral splatting, physics (IPC), NPR/ray tracing, AI animation, and BattleSim RL on top of **LuisaCompute (`next` / Vulkan 1.4+ / XIR)** without disrupting HF production. Proven techniques are later ported into HF's modded Godot engine.
- **Primary Backend**: Pure **Vulkan (`vk`)** (`lc_vk_backend = true`, `lc_dx_backend = false`, `shader_variants.json` -> `["vk"]`).
- **Removed**: Qt editor (`rbc/editor`, `rbc/tool`, `xmake/qt`, `qt_node_editor`), `rbc/node_graph`, legacy ComfyUI/FastAPI node-graph server (`custom_nodes/`, `src/robocute/*service*`).
- **Paused**: Electron (`rbc/extensions/ext_node`, `samples/electron`), disabled by default (`rbc_ext_node = false`).

## Project Structure

```text
RoboCute/
├── rbc/
│   ├── core/              # rbc_core.dll - Core data structures, RTTI, serde, coroutines
│   ├── runtime/           # rbc_runtime.dll - rbc_world, rbc_graphics, rbc_anim, rbc_io, rbc_plugin
│   ├── render_plugin/     # Base path tracing / raster / post-process render pipeline
│   ├── oidn_plugin/       # Open Image Denoise plugin
│   ├── project_plugin/    # Project schema & asset scanner
│   ├── importer_plugin/   # Mesh / texture / skeleton / animation importers
│   ├── clangcxx/ & rbcxx/ # LLVM 22 + LC XIR shader compiler & variant build driver
│   ├── shader/            # Shaders and shader_variants.json (vk)
│   ├── sample_graphics/   # Standalone graphics runtime & library
│   ├── extensions/        # Python bindings (rbc_ext_c, lcapi_c); ext_node (paused)
│   └── tests/             # C++ Boost.UT tests (ut_*)
├── src/
│   ├── rbc_meta/          # @reflect metadata for C++ serde & pybind11 codegen
│   ├── rbc_build/         # prepare / gen / pre-pack CLI
│   └── robocute/          # Lean Python runtime wrapper (App, Scene, Resource, rbc_ext, luisa)
├── samples/               # Core graphics/material/shader/codegen samples (electron paused)
├── test/                  # Python pytest tests
├── thirdparty/            # LuisaCompute (next) + minimal third-party libs
└── xmake/                 # Xmake rules & options
```

## Build & Verification Workflow

```powershell
# 1. Sync Python environment
uv sync --extra dev

# 2. Prepare environment / tools / options.json
uv run prepare -y

# 3. Generate C++ serde & pybind11 code from src/rbc_meta
uv run gen

# 4. Configure & build (releasedbg builds rbcxx and Vulkan shaders)
xmake f -p windows -m releasedbg --toolchain=clang-cl -c
xmake

# 5. Stage binaries & Vulkan shaders into Python package
uv run pre-pack releasedbg

# 6. Run tests
uv run pytest
xmake run ut_core
xmake run ut_render
xmake run ut_shader_runtime
```

## Key Notes

- Always run `uv run gen` after modifying `src/rbc_meta/` definitions.
- `rbc/clangcxx` and `rbc/rbcxx` skip `debug` mode; use `releasedbg` or `release` for full builds including shader compilation.
- Run `xmake project -k compile_commands` to refresh `compile_commands.json` for `clangd`.
- Default standalone runtime invocation: `xmake run sample_graphics_bin vk <binary_dir> <project_dir>`.
