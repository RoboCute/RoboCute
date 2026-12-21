"""Unit and GPU verification tests for the SIGGRAPH 2026 PhaseTree reproduction."""

from __future__ import annotations

import os
from pathlib import Path

import numpy as np
import pytest

from robocute.phasetree import (
    HF_PHASE_CLAY,
    HF_PHASE_LACQUER,
    OP_PT_LAYERED,
    OP_PT_SET,
    OP_SDF_SPHERE,
    PhaseTreeBuilder,
    build_hatfactory_bytecode_totem,
)

SHADER_ROOT = (
    Path(__file__).resolve().parents[1]
    / "src"
    / "robocute"
    / "rbc_ext"
    / "_C"
    / "shader_build_vk"
    / "phasetree"
)


def test_phasetree_bytecode_compiler_structure() -> None:
    pt = PhaseTreeBuilder()
    s = pt.sphere((0.0, 1.0, 0.0), 1.5)
    c = pt.set(s, HF_PHASE_CLAY)
    coated = pt.layered(c, 0.12, HF_PHASE_LACQUER)
    bc, op_count = pt.compile(coated)

    assert op_count == 3
    assert bc.shape == (6, 4)
    assert bc.dtype == np.float32
    assert int(bc[0, 0]) == OP_SDF_SPHERE
    assert np.allclose(bc[0, 1:4], [0.0, 1.0, 0.0])
    assert np.isclose(bc[1, 0], 1.5)
    assert int(bc[2, 0]) == OP_PT_SET
    assert int(bc[2, 1]) == HF_PHASE_CLAY
    assert int(bc[4, 0]) == OP_PT_LAYERED
    assert np.isclose(bc[4, 1], 0.12)
    assert int(bc[4, 2]) == HF_PHASE_LACQUER


def test_hatfactory_totem_bytecode_compiles_compactly() -> None:
    bc, op_count = build_hatfactory_bytecode_totem()
    assert op_count >= 20
    assert bc.shape == (op_count * 2, 4)
    assert bc.dtype == np.float32
    assert np.all(np.isfinite(bc))


@pytest.mark.skipif(
    not (SHADER_ROOT / "verify_invariants.bin").is_file()
    or os.environ.get("RBC_SKIP_GPU_TESTS") == "1",
    reason="Compiled Vulkan PhaseTree shaders unavailable or GPU tests disabled",
)
def test_phasetree_gpu_invariants_and_phasebrick_smoke() -> None:
    import robocute as rbc
    import robocute.rbc_ext.luisa as lc
    from robocute.phasetree import SparsePhaseBrickGrid

    app = rbc.app.App()
    if not app.ctx:
        app.init("vk", None, ".")
    assert app.ctx, "Failed to initialize Vulkan context"

    # 1. Verify single-negative-phase & 1-Lipschitz invariants on 64^3 HatFactory 8-phase scene
    sh_verify = lc.Shader("phasetree/verify_invariants.bin")
    diag = lc.Buffer(8, lc.uint)
    diag.copy_from(np.zeros(8, dtype=np.uint32))
    sh_verify(
        diag,
        lc.uint3(64, 64, 64),
        lc.float3(-5.2, -1.6, -5.2),
        lc.float3(5.2, 5.2, 5.2),
        2,
        lc.float4(0.55, 0.0, 0.0, 0.0),
        dispatch_size=(64, 64, 64),
    )
    lc.synchronize()
    d = np.empty(8, dtype=np.uint32)
    diag.copy_to(d)
    assert int(d[0]) == 64 * 64 * 64
    assert int(d[1]) == 0, f"Single-negative-phase violations detected: {d[1]}"
    assert int(d[2]) == 0, f"1-Lipschitz violations detected: {d[2]} (max|grad|={d[3]/10000:.3f})"
    assert int(d[7]) > 1000, "Expected non-trivial active surface voxels"

    # 2. Smoke-test Python Bytecode -> Sparse PhaseBrick build & render
    bc_arr, op_count = build_hatfactory_bytecode_totem()
    bc_buf = lc.Buffer(bc_arr.shape[0], lc.float4)
    bc_buf.copy_from(bc_arr)
    grid = SparsePhaseBrickGrid(
        top_dim=(16, 16, 16), bmin=(-3.8, -1.6, -3.8), bmax=(3.8, 4.6, 3.8), max_bricks=4096
    )
    info = grid.build(scene_id=2, bytecode_buf=bc_buf, op_count=op_count)
    assert info["allocated_bricks"] > 50
    assert info["sparsity_pct"] < 50.0

    img = lc.Image2D.empty(128, 128, 4, float)
    sbuf = lc.Buffer(128 * 128, lc.uint)
    grid.render(img, sbuf, 128, 128, 2, (6.6, 5.0, 7.2), (0.0, 1.15, 0.0))
    lc.synchronize()
    out = np.empty((128, 128, 4), dtype=np.float32)
    img.copy_to(out)
    assert np.all(np.isfinite(out))
    assert float(np.std(out[:, :, :3])) > 0.05
