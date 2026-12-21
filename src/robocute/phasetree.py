"""Python PhaseTree DSL Compiler & Sparse PhaseBrick Vulkan Runtime.

Implements data-driven authoring and GPU execution for:
  Eric Galin et al., "The PhaseTree: Multiphase Signed Distance Fields",
  ACM Transactions on Graphics (SIGGRAPH 2026), 45(4), Article 55.

Extends the paper with:
  1. Python-to-GPU PhaseTree Bytecode Compiler (zero-recompile HF-DSL v2 prototype).
  2. Compact 8-Byte Top-2 Sparse PhaseBrick GPU Atlas (O(1) phase/node scaling &
     sub-millisecond dirty-brick incremental rebaking).
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from typing import Sequence

import numpy as np

import robocute.rbc_ext.luisa as lc

# HatFactory 8-phase material IDs matching phasetree_core.hpp
HF_PHASE_CLAY = 0
HF_PHASE_LACQUER = 1
HF_PHASE_KINTSUGI = 2
HF_PHASE_PORCELAIN = 3
HF_PHASE_GLASS = 4
HF_PHASE_WATER = 5
HF_PHASE_EMBER = 6
HF_PHASE_BRASS = 7

# Bytecode opcodes matching phasetree_core.hpp
OP_SDF_SPHERE = 0
OP_SDF_BOX = 1
OP_SDF_CAPSULE = 2
OP_SDF_TORUS_Y = 3
OP_SDF_UNION = 4
OP_SDF_SMOOTH_UNION = 5
OP_SDF_DIFF = 6
OP_SDF_INTERSECT = 7
OP_SDF_ROUND = 8
OP_PT_SET = 10
OP_PT_THIN_SHELL = 11
OP_PT_OVER = 12
OP_PT_UNDER = 13
OP_PT_CONTACT = 14
OP_PT_CONTACT_SMOOTH = 15
OP_PT_LAYERED = 16
OP_PT_SMOOTH_LAYERED = 17
OP_PT_DIFFERENCE = 18
OP_PT_INTERSECT = 19
OP_PT_PHASE_DIFF = 20
OP_PT_CHANGE = 21
OP_PT_SHRINK = 22
OP_PT_REMOVE = 23
OP_PT_CHECKER2 = 24
OP_PT_PHASE_SMOOTH_OVER = 25


@dataclass(frozen=True)
class SdfExpr:
    """Handle representing a scalar 1-Lipschitz SDF expression in the PhaseTree DSL."""

    node_id: int


@dataclass(frozen=True)
class PhaseExpr:
    """Handle representing a multiphase SDF expression in the PhaseTree DSL."""

    node_id: int


class PhaseTreeBuilder:
    """Builds a PhaseTree AST in Python and compiles it into flat GPU bytecode.

    Each bytecode instruction packs into two float4 vectors (32 bytes) consumed by
    ``eval_bytecode_phasetree`` in ``phasetree_core.hpp``.
    """

    def __init__(self) -> None:
        self._nodes: list[tuple[str, int, tuple[float, ...], tuple[int, ...]]] = []

    def _add(
        self,
        kind: str,
        opcode: int,
        params: Sequence[float] = (),
        children: Sequence[int] = (),
    ) -> int:
        idx = len(self._nodes)
        padded = tuple(float(x) for x in params) + (0.0,) * max(0, 7 - len(params))
        self._nodes.append((kind, opcode, padded[:7], tuple(children)))
        return idx

    # ---- Scalar SDF Primitives ----

    def sphere(self, center: Sequence[float], radius: float) -> SdfExpr:
        cx, cy, cz = center
        return SdfExpr(self._add("sdf", OP_SDF_SPHERE, (cx, cy, cz, radius)))

    def box(self, center: Sequence[float], half_ext: Sequence[float]) -> SdfExpr:
        cx, cy, cz = center
        rx, ry, rz = half_ext
        return SdfExpr(self._add("sdf", OP_SDF_BOX, (cx, cy, cz, rx, ry, rz)))

    def capsule(self, a: Sequence[float], b: Sequence[float], radius: float) -> SdfExpr:
        ax, ay, az = a
        bx, by, bz = b
        return SdfExpr(self._add("sdf", OP_SDF_CAPSULE, (ax, ay, az, bx, by, bz, radius)))

    def torus_y(self, center: Sequence[float], major_r: float, minor_r: float) -> SdfExpr:
        cx, cy, cz = center
        return SdfExpr(self._add("sdf", OP_SDF_TORUS_Y, (cx, cy, cz, major_r, minor_r)))

    # ---- Scalar SDF Operators ----

    def union(self, a: SdfExpr, b: SdfExpr) -> SdfExpr:
        return SdfExpr(self._add("sdf", OP_SDF_UNION, (), (a.node_id, b.node_id)))

    def smooth_union(self, a: SdfExpr, b: SdfExpr, radius: float) -> SdfExpr:
        return SdfExpr(self._add("sdf", OP_SDF_SMOOTH_UNION, (radius,), (a.node_id, b.node_id)))

    def diff(self, a: SdfExpr, b: SdfExpr) -> SdfExpr:
        return SdfExpr(self._add("sdf", OP_SDF_DIFF, (), (a.node_id, b.node_id)))

    def intersect(self, a: SdfExpr, b: SdfExpr) -> SdfExpr:
        return SdfExpr(self._add("sdf", OP_SDF_INTERSECT, (), (a.node_id, b.node_id)))

    def round(self, a: SdfExpr, radius: float) -> SdfExpr:
        return SdfExpr(self._add("sdf", OP_SDF_ROUND, (radius,), (a.node_id,)))

    # ---- Multiphase Primitives & Conversion (Paper Sec 4.1 & 9.1) ----

    def set(self, sdf: SdfExpr, phase: int) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_SET, (float(phase),), (sdf.node_id,)))

    def thin_shell(
        self, sdf: SdfExpr, thickness: float, shell_phase: int, inner_phase: int
    ) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_THIN_SHELL,
                (thickness, float(shell_phase), float(inner_phase)),
                (sdf.node_id,),
            )
        )

    def checker2(self, scale: float, phase_a: int, phase_b: int) -> PhaseExpr:
        return PhaseExpr(
            self._add("pt", OP_PT_CHECKER2, (scale, float(phase_a), float(phase_b)))
        )

    # ---- Multiphase Combination & Layering Operators (Paper Sec 4.3-4.5) ----

    def over(self, a: PhaseExpr, b: PhaseExpr) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_OVER, (), (a.node_id, b.node_id)))

    def under(self, a: PhaseExpr, b: PhaseExpr) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_UNDER, (), (a.node_id, b.node_id)))

    def contact(
        self, a: SdfExpr, b: SdfExpr, phase_a: int, phase_b: int, alpha: float = 0.5
    ) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_CONTACT,
                (float(phase_a), float(phase_b), alpha),
                (a.node_id, b.node_id),
            )
        )

    def contact_smooth(
        self,
        a: SdfExpr,
        b: SdfExpr,
        phase_a: int,
        phase_b: int,
        blend_radius: float,
        alpha: float = 0.5,
    ) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_CONTACT_SMOOTH,
                (float(phase_a), float(phase_b), blend_radius, alpha),
                (a.node_id, b.node_id),
            )
        )

    def layered(self, a: PhaseExpr, thickness: float, new_phase: int) -> PhaseExpr:
        return PhaseExpr(
            self._add("pt", OP_PT_LAYERED, (thickness, float(new_phase)), (a.node_id,))
        )

    def smooth_layered(
        self, a: PhaseExpr, thickness: float, blend_radius: float, new_phase: int
    ) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_SMOOTH_LAYERED,
                (thickness, blend_radius, float(new_phase)),
                (a.node_id,),
            )
        )

    # ---- Hybrid & Phase-Specific Operators (Paper Sec 5.1-5.3) ----

    def difference(self, a: PhaseExpr, cutter: SdfExpr) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_DIFFERENCE, (), (a.node_id, cutter.node_id)))

    def intersection(self, a: PhaseExpr, mask: SdfExpr) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_INTERSECT, (), (a.node_id, mask.node_id)))

    def phase_difference(self, a: PhaseExpr, cutter: SdfExpr, phase: int) -> PhaseExpr:
        return PhaseExpr(
            self._add("pt", OP_PT_PHASE_DIFF, (float(phase),), (a.node_id, cutter.node_id))
        )

    def change(self, a: PhaseExpr, region: SdfExpr, src_phase: int, dst_phase: int) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_CHANGE,
                (float(src_phase), float(dst_phase)),
                (a.node_id, region.node_id),
            )
        )

    def shrink(self, a: PhaseExpr, offset: float) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_SHRINK, (offset,), (a.node_id,)))

    def remove(self, a: PhaseExpr, phase: int) -> PhaseExpr:
        return PhaseExpr(self._add("pt", OP_PT_REMOVE, (float(phase),), (a.node_id,)))

    def phase_smooth_over(
        self, a: PhaseExpr, sdf: SdfExpr, phase: int, blend_radius: float
    ) -> PhaseExpr:
        return PhaseExpr(
            self._add(
                "pt",
                OP_PT_PHASE_SMOOTH_OVER,
                (float(phase), blend_radius),
                (a.node_id, sdf.node_id),
            )
        )

    def compile(self, root: PhaseExpr) -> tuple[np.ndarray, int]:
        """Compile AST rooted at ``root`` into flat post-order GPU bytecode.

        Returns:
            (bytecode_f4, op_count) where ``bytecode_f4`` has shape ``(op_count * 2, 4)``
            and dtype ``np.float32``.
        """
        ops: list[tuple[int, tuple[float, ...]]] = []

        def emit(nid: int) -> None:
            _kind, opcode, params, children = self._nodes[nid]
            for cid in children:
                emit(cid)
            ops.append((opcode, params))

        emit(root.node_id)
        arr = np.zeros((len(ops) * 2, 4), dtype=np.float32)
        for i, (opcode, p) in enumerate(ops):
            arr[i * 2, 0] = float(opcode)
            arr[i * 2, 1] = p[0]
            arr[i * 2, 2] = p[1]
            arr[i * 2, 3] = p[2]
            arr[i * 2 + 1, 0] = p[3]
            arr[i * 2 + 1, 1] = p[4]
            arr[i * 2 + 1, 2] = p[5]
            arr[i * 2 + 1, 3] = p[6]
        return arr, len(ops)


def build_hatfactory_bytecode_totem() -> tuple[np.ndarray, int]:
    """Author a HatFactory multi-material figurine totem purely in Python PhaseTree DSL."""
    pt = PhaseTreeBuilder()

    # Clay base pedestal + figurine body
    pedestal = pt.round(pt.box((0.0, -0.75, 0.0), (2.2, 0.45, 2.2)), 0.18)
    torso = pt.sphere((0.0, 0.95, 0.0), 1.05)
    head = pt.sphere((0.0, 2.30, 0.0), 0.72)
    arm_l = pt.capsule((-0.82, 1.35, 0.0), (-1.45, 0.72, 0.35), 0.25)
    arm_r = pt.capsule((0.82, 1.35, 0.0), (1.45, 0.95, 0.30), 0.25)
    clay_body = pt.smooth_union(
        pt.smooth_union(pt.smooth_union(torso, head, 0.22), arm_l, 0.18),
        arm_r,
        0.18,
    )

    # Coat figurine with thick Gloss Lacquer shell via SmoothLayered, then peel a window!
    fig = pt.smooth_layered(pt.set(clay_body, HF_PHASE_CLAY), 0.13, 0.12, HF_PHASE_LACQUER)
    peel_sphere = pt.sphere((0.45, 1.05, 0.88), 0.85)
    fig = pt.phase_difference(fig, peel_sphere, HF_PHASE_LACQUER)

    # Kintsugi gold band via localized Change
    gold_crack = pt.box((0.0, 1.05, 0.0), (1.8, 0.055, 1.8))
    fig = pt.change(fig, gold_crack, HF_PHASE_CLAY, HF_PHASE_KINTSUGI)

    # Fuse smoothly with clay pedestal via PhaseSmoothOver (Paper Sec 5.3)
    world = pt.phase_smooth_over(fig, pedestal, HF_PHASE_CLAY, 0.20)

    # Celadon Porcelain conical-rimmed hat (torus + dome cap)
    hat_dome = pt.sphere((0.0, 2.90, 0.0), 0.95)
    hat_cut = pt.box((0.0, 2.25, 0.0), (1.8, 0.65, 1.8))
    hat_brim = pt.torus_y((0.0, 2.92, 0.0), 1.25, 0.14)
    hat_sdf = pt.smooth_union(pt.diff(hat_dome, hat_cut), hat_brim, 0.12)
    world = pt.over(world, pt.set(hat_sdf, HF_PHASE_PORCELAIN))

    # Brass Gear Collar around pedestal + Kiln Ember orb on left + Water pool on right
    gear_ring = pt.torus_y((0.0, -0.55, 0.0), 2.55, 0.24)
    world = pt.under(world, pt.set(gear_ring, HF_PHASE_BRASS))

    ember_orb = pt.sphere((-1.75, 0.12, 1.25), 0.45)
    world = pt.over(world, pt.set(ember_orb, HF_PHASE_EMBER))

    water_puddle = pt.intersect(
        pt.sphere((1.45, -0.22, 1.25), 0.95),
        pt.box((1.45, -0.50, 1.25), (1.2, 0.35, 1.2)),
    )
    world = pt.under(world, pt.set(water_puddle, HF_PHASE_WATER))

    return pt.compile(world)


class SparsePhaseBrickGrid:
    """GPU Sparse Top-2 Multiphase Brick Grid (8 bytes/voxel, 10^3 padded bricks)."""

    def __init__(
        self,
        top_dim: tuple[int, int, int],
        bmin: tuple[float, float, float],
        bmax: tuple[float, float, float],
        max_bricks: int = 32768,
    ) -> None:
        self.top_dim = top_dim
        self.bmin = bmin
        self.bmax = bmax
        self.max_bricks = max_bricks
        self.total_top_bricks = top_dim[0] * top_dim[1] * top_dim[2]

        self.top_grid = lc.Buffer(self.total_top_bricks, lc.uint)
        self.coarse_sdf = lc.Buffer(self.total_top_bricks, float)
        self.active_bricks = lc.Buffer(max_bricks, lc.uint4)
        self.counters = lc.Buffer(4, lc.uint)
        self.brick_pool = lc.Buffer(max_bricks * 1000, lc.uint2)
        self._dummy_bytecode = lc.Buffer(2, lc.float4)

        self._classify_shader = lc.Shader("phasetree/brick_classify.bin")
        self._bake_shader = lc.Shader("phasetree/brick_bake.bin")
        self._render_shader = lc.Shader("phasetree/render_phasebrick.bin")

        self.allocated_bricks = 0
        self.uniform_solid_bricks = 0

    def build(
        self,
        scene_id: int,
        scene_params: tuple[float, float, float, float] = (0.55, 0.0, 0.0, 0.0),
        bytecode_buf: lc.Buffer | None = None,
        op_count: int = 0,
    ) -> dict[str, float | int]:
        """Full 1-Lipschitz classification + sparse 10^3 Top-2 voxel bake on GPU."""
        zeros = np.zeros(4, dtype=np.uint32)
        self.counters.copy_from(zeros)
        use_bc = 1 if (bytecode_buf is not None and op_count > 0) else 0
        bc_buf = bytecode_buf if use_bc else self._dummy_bytecode

        lc.synchronize()
        t0 = time.perf_counter()
        self._classify_shader(
            self.top_grid,
            self.coarse_sdf,
            self.active_bricks,
            self.counters,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            lc.uint4(scene_id, self.max_bricks, 0, use_bc),
            lc.float4(*scene_params),
            lc.float4(0.0, 0.0, 0.0, 0.0),
            bc_buf,
            int(op_count),
            dispatch_size=self.top_dim,
        )
        lc.synchronize()
        t1 = time.perf_counter()

        cnt = np.empty(4, dtype=np.uint32)
        self.counters.copy_to(cnt)
        alloc = min(int(cnt[0]), self.max_bricks)
        self.allocated_bricks = alloc
        self.uniform_solid_bricks = int(cnt[2])

        t2 = time.perf_counter()
        if alloc > 0:
            self._bake_shader(
                self.brick_pool,
                self.active_bricks,
                int(alloc),
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                lc.uint4(scene_id, 0, 0, use_bc),
                lc.float4(*scene_params),
                bc_buf,
                int(op_count),
                dispatch_size=(alloc * 1000,),
            )
            lc.synchronize()
        t3 = time.perf_counter()

        logical_voxels = (self.top_dim[0] * 8) * (self.top_dim[1] * 8) * (self.top_dim[2] * 8)
        brick_vram_mb = (alloc * 1000 * 8) / (1024.0 * 1024.0)
        top_vram_mb = (self.total_top_bricks * 8) / (1024.0 * 1024.0)
        dense_8phase_f32_mb = (logical_voxels * 8 * 4) / (1024.0 * 1024.0)

        return {
            "logical_dim": [self.top_dim[0] * 8, self.top_dim[1] * 8, self.top_dim[2] * 8],
            "logical_voxels": logical_voxels,
            "total_top_bricks": self.total_top_bricks,
            "allocated_bricks": alloc,
            "uniform_solid_bricks": self.uniform_solid_bricks,
            "sparsity_pct": 100.0 * alloc / max(self.total_top_bricks, 1),
            "classify_ms": (t1 - t0) * 1000.0,
            "bake_ms": (t3 - t2) * 1000.0,
            "total_build_ms": ((t1 - t0) + (t3 - t2)) * 1000.0,
            "sparse_vram_mb": brick_vram_mb + top_vram_mb,
            "dense_8phase_vram_mb": dense_8phase_f32_mb,
            "compression_ratio": dense_8phase_f32_mb / max(brick_vram_mb + top_vram_mb, 1e-6),
        }

    def update_dirty(
        self,
        dirty_center: tuple[float, float, float],
        dirty_radius: float,
        scene_id: int,
        scene_params: tuple[float, float, float, float],
    ) -> dict[str, float | int]:
        """Incremental GPU dirty-brick re-classification & rebake for live brushes."""
        cnt_in = np.array([self.allocated_bricks, 0, self.uniform_solid_bricks, 0], dtype=np.uint32)
        self.counters.copy_from(cnt_in)
        lc.synchronize()

        t0 = time.perf_counter()
        self._classify_shader(
            self.top_grid,
            self.coarse_sdf,
            self.active_bricks,
            self.counters,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            lc.uint4(scene_id, self.max_bricks, 1, 0),
            lc.float4(*scene_params),
            lc.float4(dirty_center[0], dirty_center[1], dirty_center[2], dirty_radius),
            self._dummy_bytecode,
            0,
            dispatch_size=self.top_dim,
        )
        lc.synchronize()
        t1 = time.perf_counter()

        cnt_out = np.empty(4, dtype=np.uint32)
        self.counters.copy_to(cnt_out)
        self.allocated_bricks = min(int(cnt_out[0]), self.max_bricks)
        dirty_count = min(int(cnt_out[1]), self.max_bricks)

        t2 = time.perf_counter()
        if dirty_count > 0:
            self._bake_shader(
                self.brick_pool,
                self.active_bricks,
                int(dirty_count),
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                lc.uint4(scene_id, 0, 0, 0),
                lc.float4(*scene_params),
                self._dummy_bytecode,
                0,
                dispatch_size=(dirty_count * 1000,),
            )
            lc.synchronize()
        t3 = time.perf_counter()

        return {
            "dirty_bricks": dirty_count,
            "total_allocated_bricks": self.allocated_bricks,
            "classify_ms": (t1 - t0) * 1000.0,
            "bake_ms": (t3 - t2) * 1000.0,
            "total_dirty_ms": ((t1 - t0) + (t3 - t2)) * 1000.0,
        }

    def render(
        self,
        out_img: lc.Image2D,
        stats_buf: lc.Buffer,
        width: int,
        height: int,
        scene_id: int,
        cam_pos: tuple[float, float, float],
        cam_target: tuple[float, float, float],
        shading_mode: int = 1,
        flags: int = 3,
        focal_len: float = 2.4,
        max_dist: float = 50.0,
        omega: float = 1.45,
        base_eps: float = 0.002,
    ) -> None:
        self._render_shader(
            out_img,
            stats_buf,
            self.top_grid,
            self.coarse_sdf,
            self.brick_pool,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            lc.float3(*cam_pos),
            lc.float3(*cam_target),
            lc.uint4(scene_id, self.max_bricks, shading_mode, flags),
            lc.float4(focal_len, max_dist, omega, base_eps),
            dispatch_size=(width, height),
        )
