# RoboCute Agent Guidelines

## Project Positioning (2026-12 Reboot)

**RoboCute** is the **frontier graphics, sparse SDF, physics, and AI R&D sandbox** for the indie game **HatFactory (HF)** (`d:\ws\repos\HF`).

- **Why separate from HF**: HF's production Godot repo must protect content production and stability. RoboCute shares the same **LuisaCompute (`next` / Vulkan 1.4+ / XIR)** backend so we can iterate freely on high-ceiling technical research—sparse SDF scene rendering/streaming & animation, tetrahedral splat rendering, IPC physics simulation (e.g. gear physics), custom NPR materials, ray tracing, AI animation/decision-making, RL integration (BattleSim), and paper reproductions—then port proven architectures back into HF's modded Godot engine.
- **Primary Backend**: **Vulkan (`vk`)** via latest `thirdparty/LuisaCompute` (`origin/next`, Vulkan 1.4+ & XIR). DirectX (`lc_dx_backend`) is disabled by default; CUDA is disabled by default until needed for physics/RL interop.
- **Kept Core**: Basic renderer (`rbc/render_plugin`, `rbc/shader`, `rbc/clangcxx`, `rbc/rbcxx`), basic scene/world & runtime (`rbc/core`, `rbc/runtime`, `rbc/project_plugin`, `rbc/importer_plugin`, `rbc/oidn_plugin`, `rbc/sample_graphics`), Python runtime bindings (`rbc/extensions/{ext_c,lcapi_c}`, `src/robocute`), build & `@reflect` codegen (`xmake/`, `src/rbc_build/`, `src/rbc_meta/`), and C++/Python test suites (`rbc/tests/`, `test/`).
- **Removed / Paused**: Qt editor (`rbc/editor`, `rbc/tool`, `xmake/qt`, `qt_node_editor`), legacy ComfyUI/FastAPI node-graph server (`custom_nodes/`, `src/robocute/*service/*node*`), and dead robotics/IPC/SQLite remnants are **removed**. Electron (`rbc/extensions/ext_node`, `samples/electron`) is **paused** (`rbc_ext_node = false` by default).

## Rules

- Do not hand-edit files under `generated/` (regenerate via `uv run gen`).
- Avoid ad-hoc edits to vendored libraries under `thirdparty/` except intentional `thirdparty/LuisaCompute` (`next`) upgrades/fixes coordinated with upstream.
- Always use `uv sync --extra dev` to manage Python packages and `uv run` to run Python scripts.
- Target **Vulkan (`vk`)** as the default graphics backend for builds, shaders, tests, and samples.

## Build & Verification Workflow

Refer to the `build` skill (`.agent/skills/build/SKILL.md`), `maintain-project` skill (`.agent/skills/maintain-project/SKILL.md`), and `sailzen-pm` skill (`.agent/skills/sailzen-pm/SKILL.md`) for details.

```powershell
# 1. Sync Python environment
uv sync --extra dev

# 2. Prepare tools/resources & xmake options (skip git pull if LC is already synced)
uv run prepare -y

# 3. Run @reflect C++/Python codegen
uv run gen

# 4. Configure and build (clang-cl + releasedbg builds rbcxx & Vulkan shaders)
xmake f -p windows -m releasedbg --toolchain=clang-cl -c
xmake

# 5. Stage binaries & Vulkan shaders into Python package
uv run pre-pack releasedbg

# 6. Verify tests
uv run pytest
```

## SailZen PM & North Star Workflow

- **North Star**: Efficient sparse SDF scene rendering/streaming/animation + production-grade LuisaCompute Vulkan 1.4+ / XIR renderer R&D (see `docs/dev/Roadmap.md` and `docs/sailzen-integration.md`).
- **SailZen Studio & Alignment Board (`slug = robocute`, prefix `ROBO`)**:
  ```powershell
  uv run python scripts/rbc_req.py list --status all
  uv run python scripts/rbc_req.py tracks
  uv run python scripts/rbc_req.py fetch ROBO-2 --write
  uv run python scripts/rbc_req.py board show
  uv run python scripts/rbc_req.py sync-plan docs/meta/roadmap-plan.json --update-existing
  uv run python scripts/rbc_req.py readiness
  ```
