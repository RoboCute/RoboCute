"""OGC x PhaseTree Bidirectional Mutual-Query Engine — Python Scene Builder & Vulkan Runtime.

Couples:
  - Offset Geometric Contact (OGC, Chen et al., ACM TOG / SIGGRAPH 2025)
  - Planar Divide-and-Truncate (Planar-DAT, SIGGRAPH 2026)
  - Vertex Block Descent (VBD, SIGGRAPH 2024) + IPC / libuipc-compatible C^2 barrier & C^1 friction
  - The PhaseTree (Galin et al., SIGGRAPH 2026) + 8-byte Top-2 Sparse PhaseBrick

All physics simulation, Sparse PhaseBrick queries, persistent world stamping, dirty-brick
rebaking, and hybrid multiphase ray-marching execute natively on Vulkan 1.4+ (Strict-XIR).
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Sequence

import numpy as np

import robocute.rbc_ext.luisa as lc
from robocute.phasetree import (
    HF_PHASE_BRASS,
    HF_PHASE_CLAY,
    HF_PHASE_EMBER,
    HF_PHASE_GLASS,
    HF_PHASE_KINTSUGI,
    HF_PHASE_LACQUER,
    HF_PHASE_PORCELAIN,
    HF_PHASE_WATER,
)

# Solver ablation modes matching ogc_pt_common.hpp
SOLVER_NAIVE_PENALTY = 0
SOLVER_GLOBAL_CCD = 1
SOLVER_OGC_ISOTROPIC = 2
SOLVER_OGC_PLANAR_DAT = 3

SOLVER_NAMES = {
    SOLVER_NAIVE_PENALTY: "Naive Penalty",
    SOLVER_GLOBAL_CCD: "Global-CCD Scale",
    SOLVER_OGC_ISOTROPIC: "OGC Isotropic",
    SOLVER_OGC_PLANAR_DAT: "OGC + Planar-DAT",
}

# Body flags matching ogc_pt_common.hpp
BODY_FLAG_SOFT_CLAY = 1 << 0
BODY_FLAG_PLASTIC = 1 << 1
BODY_FLAG_THIN_SHELL = 1 << 2
BODY_FLAG_FRACTURABLE = 1 << 3
BODY_FLAG_STAMP_WORLD = 1 << 4
BODY_FLAG_MUSCLE_TARGET = 1 << 5
BODY_FLAG_RIGID_LIKE = 1 << 6
BODY_FLAG_MENISCUS_BLEND = 1 << 7

OGC_MAX_BODIES = 16
OGC_MAX_STAMPS = 64
OGC_MAX_GEARS = 4

DEFAULT_SHADER_DIR = Path(__file__).resolve().parents[2] / "build" / "shader_vk" / "ogc_pt"


@dataclass
class KinematicGearSpec:
    center: tuple[float, float, float]
    major_r: float = 0.95
    half_thickness: float = 0.24
    tooth_count: float = 10.0
    angular_vel: float = 1.8
    axis: tuple[float, float, float] = (0.0, 0.0, 1.0)
    tooth_depth: float = 0.20
    angle: float = 0.0


@dataclass
class BodyHandle:
    body_id: int
    vert_start: int
    vert_count: int
    edge_start: int
    edge_count: int
    prim_start: int
    prim_count: int
    phase_id: int
    flags: int
    local_offsets: np.ndarray  # (vert_count, 3) rest offsets relative to spawn center


class OgcSceneBuilder:
    """Procedural pure-code builder for coupled OGC deformable bodies, shells, hats, and puppets."""

    def __init__(self) -> None:
        self._pos: list[list[float]] = []
        self._rad: list[float] = []
        self._inv_mass: list[float] = []
        self._vel: list[list[float]] = []
        self._rest: list[list[float]] = []
        self._wet: list[float] = []
        self._fire: list[float] = []
        self._phase: list[int] = []
        self._body_id: list[int] = []
        self._target: list[list[float]] = []
        self._muscle_k: list[float] = []

        # Edges: (v0, v1, rest_len, stiffness, yield_strain, fracture_strain, kind)
        self._edges: list[tuple[int, int, float, float, float, float, int]] = []
        # Render prims: (v0, v1, edge_idx_or_0xFFFF, body_id, rad_a_scale, rad_b_scale, phase_override)
        self._prims: list[tuple[int, int, int, int, float, float, float]] = []
        self._bodies: list[BodyHandle] = []
        self.gears: list[KinematicGearSpec] = []

    def _add_vertex(
        self,
        pos: Sequence[float],
        rad: float,
        inv_mass: float,
        body_id: int,
        phase_id: int,
        vel: Sequence[float] = (0.0, 0.0, 0.0),
        wetness: float = 0.15,
        firing: float = 0.0,
        muscle_k: float = 0.0,
        rest_pos: Sequence[float] | None = None,
    ) -> int:
        idx = len(self._pos)
        p = [float(pos[0]), float(pos[1]), float(pos[2])]
        rp = p if rest_pos is None else [float(rest_pos[0]), float(rest_pos[1]), float(rest_pos[2])]
        self._pos.append(p)
        self._rad.append(float(rad))
        self._inv_mass.append(float(inv_mass))
        self._vel.append([float(vel[0]), float(vel[1]), float(vel[2])])
        self._rest.append(rp)
        self._wet.append(float(wetness))
        self._fire.append(float(firing))
        self._phase.append(int(phase_id))
        self._body_id.append(int(body_id))
        self._target.append(list(p))
        self._muscle_k.append(float(muscle_k))
        return idx

    def _add_edge(
        self,
        v0: int,
        v1: int,
        stiffness: float,
        yield_strain: float = 0.0,
        fracture_strain: float = 0.0,
        kind: int = 0,
        rest_len: float | None = None,
    ) -> int:
        p0 = np.array(self._pos[v0], dtype=np.float64)
        p1 = np.array(self._pos[v1], dtype=np.float64)
        L0 = float(np.linalg.norm(p1 - p0)) if rest_len is None else float(rest_len)
        eidx = len(self._edges)
        self._edges.append((int(v0), int(v1), max(L0, 1e-4), float(stiffness), float(yield_strain), float(fracture_strain), int(kind)))
        return eidx

    def _add_prim(
        self,
        v0: int,
        v1: int,
        edge_idx: int,
        body_id: int,
        rad_a_scale: float = 1.0,
        rad_b_scale: float = 1.0,
        phase_override: float = -1.0,
    ) -> int:
        pidx = len(self._prims)
        self._prims.append((int(v0), int(v1), int(edge_idx), int(body_id), float(rad_a_scale), float(rad_b_scale), float(phase_override)))
        return pidx

    def add_gear(self, gear: KinematicGearSpec) -> None:
        self.gears.append(gear)

    def add_clay_blob(
        self,
        center: Sequence[float],
        nx: int = 3,
        ny: int = 3,
        nz: int = 3,
        spacing: float = 0.28,
        rad: float = 0.145,
        mass_per_vert: float = 0.35,
        stiffness: float = 420.0,
        phase_id: int = HF_PHASE_CLAY,
        flags: int = BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_MENISCUS_BLEND,
        vel: Sequence[float] = (0.0, 0.0, 0.0),
        wetness: float = 0.20,
        firing: float = 0.0,
        yield_strain: float = 0.18,
        fracture_strain: float = 0.0,
    ) -> BodyHandle:
        """Build a 3D volumetric soft-clay lattice with structural + shear + diagonal bracing."""
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)

        cx, cy, cz = center
        grid: dict[tuple[int, int, int], int] = {}
        offsets: list[list[float]] = []

        for ix in range(nx):
            for iy in range(ny):
                for iz in range(nz):
                    ox = (ix - 0.5 * (nx - 1)) * spacing
                    oy = (iy - 0.5 * (ny - 1)) * spacing
                    oz = (iz - 0.5 * (nz - 1)) * spacing
                    vid = self._add_vertex(
                        (cx + ox, cy + oy, cz + oz),
                        rad=rad,
                        inv_mass=1.0 / mass_per_vert,
                        body_id=bid,
                        phase_id=phase_id,
                        vel=vel,
                        wetness=wetness,
                        firing=firing,
                    )
                    grid[(ix, iy, iz)] = vid
                    offsets.append([ox, oy, oz])

        # Structural, shear, and 3D diagonal edges for volume preservation!
        for ix in range(nx):
            for iy in range(ny):
                for iz in range(nz):
                    u = grid[(ix, iy, iz)]
                    for dx in (0, 1):
                        for dy in (-1, 0, 1):
                            for dz in (-1, 0, 1):
                                if dx == 0 and dy == 0 and dz == 0:
                                    continue
                                if dx == 0 and (dy < 0 or (dy == 0 and dz < 0)):
                                    continue
                                jx, jy, jz = ix + dx, iy + dy, iz + dz
                                if (jx, jy, jz) not in grid:
                                    continue
                                v = grid[(jx, jy, jz)]
                                man = abs(dx) + abs(dy) + abs(dz)
                                k_mul = 1.0 if man == 1 else (0.72 if man == 2 else 0.55)
                                eidx = self._add_edge(
                                    u, v, stiffness * k_mul,
                                    yield_strain=yield_strain,
                                    fracture_strain=fracture_strain,
                                    kind=0 if man == 1 else 1,
                                )
                                if man == 1:
                                    self._add_prim(u, v, eidx, bid, 1.08, 1.08)

        # Also add center/corner spheres if 1x1x1
        if len(self._prims) == p_start:
            for vid in range(v_start, len(self._pos)):
                self._add_prim(vid, vid, 0xFFFF, bid, 1.05, 1.05)

        handle = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=len(self._pos) - v_start,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=phase_id,
            flags=flags,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(handle)
        return handle

    def add_clay_puppet(
        self,
        center: Sequence[float],
        scale: float = 1.0,
        stiffness: float = 520.0,
        muscle_k: float = 68.0,
        wetness: float = 0.22,
        include_scarf: bool = True,
    ) -> tuple[BodyHandle, BodyHandle | None]:
        """Build a HatFactory 3-head-ratio skeletal-free live-clay figurine + optional scarf ribbon.

        Pure elastic + target-pose muscle SDF sculpture (NO Skeleton3D!).
        Deforms organically on jump/landing and squeezes cleanly through narrow ceramic arches via OGC!
        """
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)
        cx, cy, cz = center
        s = float(scale)

        # 14 sculptural clay nodes: feet(2), pelvis(1), waist ring(4), chest(1), shoulders(2), head(2), hands(2)
        nodes = [
            # (ox, oy, oz, rad, mass)
            (-0.22 * s, 0.16 * s,  0.00 * s, 0.16 * s, 0.45),  # 0: left foot
            ( 0.22 * s, 0.16 * s,  0.00 * s, 0.16 * s, 0.45),  # 1: right foot
            ( 0.00 * s, 0.46 * s,  0.00 * s, 0.24 * s, 0.60),  # 2: pelvis
            ( 0.00 * s, 0.72 * s,  0.22 * s, 0.20 * s, 0.40),  # 3: belly front
            ( 0.00 * s, 0.72 * s, -0.22 * s, 0.20 * s, 0.40),  # 4: back
            (-0.26 * s, 0.76 * s,  0.00 * s, 0.20 * s, 0.40),  # 5: left hip/rib
            ( 0.26 * s, 0.76 * s,  0.00 * s, 0.20 * s, 0.40),  # 6: right hip/rib
            ( 0.00 * s, 1.02 * s,  0.00 * s, 0.25 * s, 0.55),  # 7: chest/neck
            (-0.36 * s, 0.96 * s,  0.04 * s, 0.15 * s, 0.30),  # 8: left shoulder
            ( 0.36 * s, 0.96 * s,  0.04 * s, 0.15 * s, 0.30),  # 9: right shoulder
            (-0.56 * s, 0.72 * s,  0.14 * s, 0.13 * s, 0.24),  # 10: left hand
            ( 0.56 * s, 0.72 * s,  0.14 * s, 0.13 * s, 0.24),  # 11: right hand
            ( 0.00 * s, 1.38 * s,  0.00 * s, 0.30 * s, 0.55),  # 12: head core
            ( 0.00 * s, 1.56 * s,  0.00 * s, 0.22 * s, 0.35),  # 13: crown (hat seat!)
        ]

        vids: list[int] = []
        offsets: list[list[float]] = []
        for ox, oy, oz, r, m in nodes:
            vid = self._add_vertex(
                (cx + ox, cy + oy, cz + oz),
                rad=r,
                inv_mass=1.0 / m,
                body_id=bid,
                phase_id=HF_PHASE_CLAY,
                wetness=wetness,
                muscle_k=muscle_k,
            )
            vids.append(vid)
            offsets.append([ox, oy, oz])

        # Sculptural capsule edges (rendered as smooth-unioned clay limbs & torso!)
        render_links = [
            (0, 2), (1, 2),
            (2, 3), (2, 4), (2, 5), (2, 6), (2, 7),
            (3, 7), (4, 7), (5, 7), (6, 7),
            (3, 5), (5, 4), (4, 6), (6, 3),
            (7, 8), (7, 9), (8, 10), (9, 11),
            (7, 12), (12, 13),
        ]
        # Structural cross-braces (internal skeleton-free volume stiffness, not extra capsules)
        brace_links = [
            (0, 1), (0, 5), (1, 6), (0, 3), (1, 3), (0, 4), (1, 4),
            (3, 4), (5, 6),
            (5, 8), (6, 9), (8, 9),
            (3, 12), (4, 12), (5, 12), (6, 12), (8, 12), (9, 12),
            (7, 13), (8, 13), (9, 13),
        ]

        for a, b in render_links:
            eidx = self._add_edge(vids[a], vids[b], stiffness, yield_strain=0.28, kind=0)
            self._add_prim(vids[a], vids[b], eidx, bid, 1.05, 1.05)

        for a, b in brace_links:
            self._add_edge(vids[a], vids[b], stiffness * 0.85, yield_strain=0.30, kind=1)

        # Highlight head sphere cleanly
        self._add_prim(vids[12], vids[12], 0xFFFF, bid, 1.06, 1.06)

        flags = BODY_FLAG_SOFT_CLAY | BODY_FLAG_MUSCLE_TARGET | BODY_FLAG_MENISCUS_BLEND | BODY_FLAG_STAMP_WORLD
        puppet = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=len(self._pos) - v_start,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=HF_PHASE_CLAY,
            flags=flags,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(puppet)

        scarf_handle: BodyHandle | None = None
        if include_scarf:
            # Codimensional trailing lacquer-red cloth scarf tethered to neck (vids[7])!
            sbid = len(self._bodies)
            sv_start = len(self._pos)
            se_start = len(self._edges)
            sp_start = len(self._prims)
            svids: list[int] = []
            soffsets: list[list[float]] = []
            n_seg = 7
            for k in range(n_seg):
                ox = -0.14 * s - k * 0.17 * s
                oy = 1.06 * s - k * 0.06 * s
                oz = -0.18 * s - k * 0.04 * s
                vid = self._add_vertex(
                    (cx + ox, cy + oy, cz + oz),
                    rad=0.075 * s,
                    inv_mass=1.0 / 0.14,
                    body_id=sbid,
                    phase_id=HF_PHASE_LACQUER,
                    wetness=0.0,
                    muscle_k=0.0,
                )
                svids.append(vid)
                soffsets.append([ox, oy, oz])
            # Attach first scarf node to puppet's neck via soft tether!
            self._add_edge(vids[7], svids[0], stiffness * 0.9, kind=0)
            self._add_edge(vids[4], svids[0], stiffness * 0.5, kind=1)
            for k in range(n_seg - 1):
                eidx = self._add_edge(svids[k], svids[k + 1], stiffness * 1.1, kind=0)
                self._add_prim(svids[k], svids[k + 1], eidx, sbid, 1.05, 0.95)
            for k in range(n_seg - 2):
                self._add_edge(svids[k], svids[k + 2], stiffness * 0.25, kind=2)  # bending!

            scarf_handle = BodyHandle(
                body_id=sbid,
                vert_start=sv_start,
                vert_count=len(self._pos) - sv_start,
                edge_start=se_start,
                edge_count=len(self._edges) - se_start,
                prim_start=sp_start,
                prim_count=len(self._prims) - sp_start,
                phase_id=HF_PHASE_LACQUER,
                flags=BODY_FLAG_THIN_SHELL,
                local_offsets=np.array(soffsets, dtype=np.float32),
            )
            self._bodies.append(scarf_handle)

        return puppet, scarf_handle

    def add_porcelain_douli_hat(
        self,
        center: Sequence[float],
        brim_radius: float = 0.62,
        crown_height: float = 0.34,
        n_ring: int = 8,
        phase_id: int = HF_PHASE_PORCELAIN,
        stiffness: float = 2200.0,
        mass_per_vert: float = 0.26,
        vel: Sequence[float] = (0.0, 0.0, 0.0),
    ) -> BodyHandle:
        """Build a stiff Celadon Porcelain Douli Hat (粗陶斗笠) as an independent OGC body.

        Sits physically on a clay puppet's head via OGC contact + friction (never clipped or welded!),
        wobbles naturally, and can be knocked askew ("打歪敌帽")!
        """
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)
        cx, cy, cz = center
        vids: list[int] = []
        offsets: list[list[float]] = []

        # Apex node (index 0)
        vids.append(self._add_vertex((cx, cy + crown_height, cz), rad=0.11, inv_mass=1.0 / (mass_per_vert * 1.4), body_id=bid, phase_id=phase_id, vel=vel, wetness=0.0))
        offsets.append([0.0, crown_height, 0.0])

        # Mid crown ring (indices 1..n_ring)
        for k in range(n_ring):
            ang = 2.0 * math.pi * k / n_ring
            ox = math.cos(ang) * brim_radius * 0.52
            oz = math.sin(ang) * brim_radius * 0.52
            oy = crown_height * 0.48
            vids.append(self._add_vertex((cx + ox, cy + oy, cz + oz), rad=0.095, inv_mass=1.0 / mass_per_vert, body_id=bid, phase_id=phase_id, vel=vel, wetness=0.0))
            offsets.append([ox, oy, oz])

        # Outer brim ring (indices n_ring+1..2*n_ring)
        for k in range(n_ring):
            ang = 2.0 * math.pi * k / n_ring
            ox = math.cos(ang) * brim_radius
            oz = math.sin(ang) * brim_radius
            oy = 0.0
            vids.append(self._add_vertex((cx + ox, cy + oy, cz + oz), rad=0.085, inv_mass=1.0 / mass_per_vert, body_id=bid, phase_id=phase_id, vel=vel, wetness=0.0))
            offsets.append([ox, oy, oz])

        # Stiff radial ribs + circumferential rings + cross-chords (rigid-like ceramic dome!)
        for k in range(n_ring):
            mid = 1 + k
            mid_n = 1 + ((k + 1) % n_ring)
            mid_opp = 1 + ((k + n_ring // 2) % n_ring)
            out = 1 + n_ring + k
            out_n = 1 + n_ring + ((k + 1) % n_ring)
            out_2 = 1 + n_ring + ((k + 2) % n_ring)

            e0 = self._add_edge(vids[0], vids[mid], stiffness, kind=0)
            e1 = self._add_edge(vids[mid], vids[out], stiffness, kind=0)
            e2 = self._add_edge(vids[out], vids[out_n], stiffness, kind=0)
            self._add_edge(vids[mid], vids[mid_n], stiffness, kind=0)
            self._add_edge(vids[0], vids[out], stiffness * 0.85, kind=1)
            self._add_edge(vids[mid], vids[out_n], stiffness * 0.75, kind=1)
            self._add_edge(vids[out], vids[out_2], stiffness * 0.65, kind=2)
            if k < n_ring // 2:
                self._add_edge(vids[mid], vids[mid_opp], stiffness * 0.8, kind=1)

            self._add_prim(vids[0], vids[mid], e0, bid, 1.08, 1.08)
            self._add_prim(vids[mid], vids[out], e1, bid, 1.05, 1.02)
            self._add_prim(vids[out], vids[out_n], e2, bid, 1.02, 1.02)

        handle = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=len(self._pos) - v_start,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=phase_id,
            flags=BODY_FLAG_RIGID_LIKE,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(handle)
        return handle

    def add_peeling_lacquer_shell(
        self,
        center: Sequence[float],
        nx: int = 5,
        ny: int = 5,
        width: float = 1.25,
        height: float = 1.25,
        rad: float = 0.068,
        stiffness: float = 820.0,
        bend_stiffness: float = 190.0,
        fracture_strain: float = 0.24,
        phase_id: int = HF_PHASE_LACQUER,
        curved_radius: float = 0.72,
    ) -> BodyHandle:
        """Build a codimensional thin-shell Vermilion Gloss Lacquer sheet (peels & curls via OGC!)."""
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)
        cx, cy, cz = center
        grid: dict[tuple[int, int], int] = {}
        offsets: list[list[float]] = []

        for ix in range(nx):
            for iy in range(ny):
                u = (ix / max(nx - 1, 1) - 0.5) * width
                v = (iy / max(ny - 1, 1) - 0.5) * height
                if curved_radius > 0.1:
                    ang = u / curved_radius
                    ox = math.sin(ang) * curved_radius
                    oz = math.cos(ang) * curved_radius - curved_radius
                    oy = v
                else:
                    ox, oy, oz = u, 0.0, v
                vid = self._add_vertex(
                    (cx + ox, cy + oy, cz + oz),
                    rad=rad,
                    inv_mass=1.0 / 0.16,
                    body_id=bid,
                    phase_id=phase_id,
                    wetness=0.0,
                )
                grid[(ix, iy)] = vid
                offsets.append([ox, oy, oz])

        for ix in range(nx):
            for iy in range(ny):
                u = grid[(ix, iy)]
                if ix + 1 < nx:
                    v = grid[(ix + 1, iy)]
                    eidx = self._add_edge(u, v, stiffness, fracture_strain=fracture_strain, kind=0)
                    self._add_prim(u, v, eidx, bid, 1.12, 1.12)
                if iy + 1 < ny:
                    v = grid[(ix, iy + 1)]
                    eidx = self._add_edge(u, v, stiffness, fracture_strain=fracture_strain, kind=0)
                    self._add_prim(u, v, eidx, bid, 1.12, 1.12)
                if ix + 1 < nx and iy + 1 < ny:
                    self._add_edge(u, grid[(ix + 1, iy + 1)], stiffness * 0.65, fracture_strain=fracture_strain, kind=1)
                    self._add_edge(grid[(ix + 1, iy)], grid[(ix, iy + 1)], stiffness * 0.65, fracture_strain=fracture_strain, kind=1)
                if ix + 2 < nx:
                    self._add_edge(u, grid[(ix + 2, iy)], bend_stiffness, fracture_strain=fracture_strain * 1.4, kind=2)
                if iy + 2 < ny:
                    self._add_edge(u, grid[(ix, iy + 2)], bend_stiffness, fracture_strain=fracture_strain * 1.4, kind=2)

        handle = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=len(self._pos) - v_start,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=phase_id,
            flags=BODY_FLAG_THIN_SHELL | BODY_FLAG_FRACTURABLE | BODY_FLAG_STAMP_WORLD,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(handle)
        return handle

    def add_clay_bridge_ribbon(
        self,
        x_start: float = -1.32,
        x_end: float = 1.32,
        y_level: float = 1.18,
        nx: int = 9,
        nz: int = 3,
        width_z: float = 0.78,
        rad: float = 0.125,
        stiffness: float = 480.0,
        wetness: float = 0.72,
        firing: float = 0.0,
    ) -> BodyHandle:
        """Build an extruded live-clay slab spanning a ravine (Bonus Gameplay Demo A!).

        Pinned at both porcelain abutments (ix == 0 and ix == nx-1):
          - When wet/unfired: sags heavily under gravity & collapses under brass weights.
          - Once kiln-fired by the brazier: stiffens 6.5x and locks into a load-bearing ceramic bridge!
        """
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)
        grid: dict[tuple[int, int, int], int] = {}
        offsets: list[list[float]] = []

        # 2 vertical layers so bridge has true bending thickness (beam stiffness!)
        for ix in range(nx):
            t = ix / max(nx - 1, 1)
            px = x_start + t * (x_end - x_start)
            arch_y = math.sin(t * math.pi) * 0.14  # slight initial camber
            pinned = (ix == 0 or ix == nx - 1)
            for iy in range(2):
                py = y_level + arch_y + iy * 0.21
                for iz in range(nz):
                    pz = (iz / max(nz - 1, 1) - 0.5) * width_z
                    vid = self._add_vertex(
                        (px, py, pz),
                        rad=rad,
                        inv_mass=0.0 if pinned else (1.0 / 0.34),
                        body_id=bid,
                        phase_id=HF_PHASE_CLAY,
                        wetness=wetness,
                        firing=firing,
                    )
                    grid[(ix, iy, iz)] = vid
                    offsets.append([px, py, pz])

        for ix in range(nx):
            for iy in range(2):
                for iz in range(nz):
                    u = grid[(ix, iy, iz)]
                    for dx in (0, 1):
                        for dy in (-1, 0, 1):
                            for dz in (-1, 0, 1):
                                if dx == 0 and dy == 0 and dz == 0:
                                    continue
                                if dx == 0 and (dy < 0 or (dy == 0 and dz < 0)):
                                    continue
                                nxt = (ix + dx, iy + dy, iz + dz)
                                if nxt not in grid:
                                    continue
                                v = grid[nxt]
                                man = abs(dx) + abs(dy) + abs(dz)
                                km = 1.0 if man == 1 else (0.75 if man == 2 else 0.55)
                                eidx = self._add_edge(u, v, stiffness * km, yield_strain=0.14, kind=0 if man == 1 else 1)
                                if man == 1:
                                    self._add_prim(u, v, eidx, bid, 1.08, 1.08)

        handle = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=len(self._pos) - v_start,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=HF_PHASE_CLAY,
            flags=BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_MENISCUS_BLEND,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(handle)
        return handle

    def add_brass_boulder(
        self,
        center: Sequence[float],
        radius: float = 0.34,
        mass: float = 2.6,
        vel: Sequence[float] = (0.0, 0.0, 0.0),
        phase_id: int = HF_PHASE_BRASS,
    ) -> BodyHandle:
        """Build a heavy stiff 5-node brass weight (core + 4 tetrahedral nodes) for load tests & hat knocks."""
        bid = len(self._bodies)
        v_start = len(self._pos)
        e_start = len(self._edges)
        p_start = len(self._prims)
        cx, cy, cz = center
        r_sub = radius * 0.58
        d = radius * 0.45
        pts = [
            (0.0, 0.0, 0.0),
            ( d,  d,  d),
            ( d, -d, -d),
            (-d,  d, -d),
            (-d, -d,  d),
        ]
        vids: list[int] = []
        offsets: list[list[float]] = []
        for ox, oy, oz in pts:
            vid = self._add_vertex(
                (cx + ox, cy + oy, cz + oz),
                rad=r_sub,
                inv_mass=1.0 / (mass / 5.0),
                body_id=bid,
                phase_id=phase_id,
                vel=vel,
                wetness=0.0,
            )
            vids.append(vid)
            offsets.append([ox, oy, oz])

        for a in range(5):
            for b in range(a + 1, 5):
                eidx = self._add_edge(vids[a], vids[b], 4500.0, kind=0)
                if a == 0:
                    self._add_prim(vids[a], vids[b], eidx, bid, 1.15, 1.05)

        handle = BodyHandle(
            body_id=bid,
            vert_start=v_start,
            vert_count=5,
            edge_start=e_start,
            edge_count=len(self._edges) - e_start,
            prim_start=p_start,
            prim_count=len(self._prims) - p_start,
            phase_id=phase_id,
            flags=BODY_FLAG_RIGID_LIKE | BODY_FLAG_STAMP_WORLD,
            local_offsets=np.array(offsets, dtype=np.float32),
        )
        self._bodies.append(handle)
        return handle

    def build_graph_coloring_and_csr(self) -> tuple[np.ndarray, int, np.ndarray, np.ndarray, np.ndarray]:
        """Greedy graph coloring for race-free GPU VBD Gauss-Seidel + CSR adjacency."""
        N = len(self._pos)
        adj: list[list[tuple[int, int]]] = [[] for _ in range(N)]
        for eidx, (u, v, *_rest) in enumerate(self._edges):
            adj[u].append((v, eidx))
            adj[v].append((u, eidx))

        colors = np.full(N, -1, dtype=np.int32)
        for u in range(N):
            used = {colors[v] for v, _ in adj[u] if colors[v] >= 0}
            c = 0
            while c in used:
                c += 1
            colors[u] = c
        num_colors = int(colors.max()) + 1 if N > 0 else 1

        offsets = np.zeros(N, dtype=np.uint32)
        counts = np.zeros(N, dtype=np.uint32)
        flat_adj: list[tuple[int, int]] = []
        for u in range(N):
            offsets[u] = len(flat_adj)
            counts[u] = len(adj[u])
            flat_adj.extend(adj[u])
        csr = np.array(flat_adj if flat_adj else [(0, 0)], dtype=np.uint32)
        return colors, num_colors, offsets, counts, csr


class OgcPhaseTreeWorld:
    """Live Vulkan 1.4+ GPU Engine coupling OGC + Planar-DAT Physics with Sparse PhaseBrick PhaseTree."""

    def __init__(
        self,
        world_id: int,
        builder: OgcSceneBuilder,
        top_dim: tuple[int, int, int] = (24, 16, 24),
        bmin: tuple[float, float, float] = (-5.4, -2.0, -4.4),
        bmax: tuple[float, float, float] = ( 5.4,  4.2,  4.4),
        max_bricks: int = 8192,
        shader_dir: Path = DEFAULT_SHADER_DIR,
    ) -> None:
        self.world_id = int(world_id)
        self.builder = builder
        self.top_dim = top_dim
        self.bmin = bmin
        self.bmax = bmax
        self.max_bricks = int(max_bricks)
        self.shader_dir = Path(shader_dir)

        self.num_verts = len(builder._pos)
        self.num_edges = len(builder._edges)
        self.num_prims = len(builder._prims)
        self.num_bodies = len(builder._bodies)
        self.gears = list(builder.gears)
        self.sim_time = 0.0

        # Load all 7 standalone-compiled Vulkan shaders via absolute path!
        self._sh_classify = lc.Shader(str(self.shader_dir / "env_brick_classify.bin"))
        self._sh_bake = lc.Shader(str(self.shader_dir / "env_brick_bake.bin"))
        self._sh_predict = lc.Shader(str(self.shader_dir / "ogc_predict_and_bounds.bin"))
        self._sh_vbd = lc.Shader(str(self.shader_dir / "ogc_vbd_solve.bin"))
        self._sh_vbd_fused = lc.Shader(str(self.shader_dir / "ogc_vbd_fused.bin"))
        self._sh_finalize = lc.Shader(str(self.shader_dir / "ogc_finalize_and_stamp.bin"))
        self._sh_pack = lc.Shader(str(self.shader_dir / "ogc_pack_render.bin"))
        self._sh_render = lc.Shader(str(self.shader_dir / "render_ogc_phasetree.bin"))

        # Static/Sculptable Sparse PhaseBrick buffers
        self.total_top_bricks = top_dim[0] * top_dim[1] * top_dim[2]
        self.top_grid = lc.Buffer(self.total_top_bricks, lc.uint)
        self.coarse_sdf = lc.Buffer(self.total_top_bricks, float)
        self.active_bricks = lc.Buffer(max_bricks, lc.uint4)
        self.brick_counters = lc.Buffer(4, lc.uint)
        self.brick_pool = lc.Buffer(max_bricks * 1000, lc.uint2)

        # Persistent WorldStamp ring buffer (Physics -> PhaseBrick writeback!)
        self.stamp_pos_r = lc.Buffer(OGC_MAX_STAMPS, lc.float4)
        self.stamp_meta = lc.Buffer(OGC_MAX_STAMPS, lc.float4)
        self.stamp_counter = lc.Buffer(4, lc.uint)
        self.dirty_box_out = lc.Buffer(2, lc.float4)
        self.stamp_pos_r.copy_from(np.zeros((OGC_MAX_STAMPS, 4), dtype=np.float32))
        self.stamp_meta.copy_from(np.zeros((OGC_MAX_STAMPS, 4), dtype=np.float32))
        self.stamp_counter.copy_from(np.zeros(4, dtype=np.uint32))
        self.dirty_box_out.copy_from(np.zeros((2, 4), dtype=np.float32))
        self.stamp_count = 0

        # Kinematic Rotating Brass Gears
        self.gear_pose = lc.Buffer(OGC_MAX_GEARS, lc.float4)
        self.gear_geom = lc.Buffer(OGC_MAX_GEARS, lc.float4)
        self.gear_axis = lc.Buffer(OGC_MAX_GEARS, lc.float4)
        self._upload_gears()

        # Dynamic OGC Physics Vertex/Edge/Primitive Buffers
        n_alloc = max(self.num_verts, 1)
        e_alloc = max(self.num_edges, 1)
        p_alloc = max(self.num_prims, 1)

        colors, self.num_colors, csr_off, csr_cnt, csr_arr = builder.build_graph_coloring_and_csr()
        self._colors = colors

        self.pos_rad = lc.Buffer(n_alloc, lc.float4)
        self.prev_invm = lc.Buffer(n_alloc, lc.float4)
        self.vel_press = lc.Buffer(n_alloc, lc.float4)
        self.tilde_iso = lc.Buffer(n_alloc, lc.float4)
        self.rest_phase = lc.Buffer(n_alloc, lc.float4)
        self.mat_state = lc.Buffer(n_alloc, lc.float4)
        self.target_musc = lc.Buffer(n_alloc, lc.float4)
        self.vmeta = lc.Buffer(n_alloc, lc.uint4)
        self.v_env_hit = lc.Buffer(n_alloc, lc.float4)
        self.v_env_vel = lc.Buffer(n_alloc, lc.float4)
        self.v_planes = lc.Buffer(n_alloc * 4, lc.float4)
        self.global_ccd_u32 = lc.Buffer(2, lc.uint)

        self.csr_adj = lc.Buffer(len(csr_arr), lc.uint2)
        self.edge_idx_fl = lc.Buffer(e_alloc, lc.uint4)
        self.edge_params = lc.Buffer(e_alloc, lc.float4)

        self.prim_spec = lc.Buffer(p_alloc, lc.uint4)
        self.prim_rad_override = lc.Buffer(p_alloc, lc.float4)
        self.rprim_a = lc.Buffer(p_alloc, lc.float4)
        self.rprim_b = lc.Buffer(p_alloc, lc.float4)
        self.rprim_meta = lc.Buffer(p_alloc, lc.float4)

        self.body_bsphere = lc.Buffer(OGC_MAX_BODIES, lc.float4)
        self.body_meta = lc.Buffer(OGC_MAX_BODIES, lc.uint4)
        self.metrics_buf = lc.Buffer(16, lc.uint)

        # Upload initial physics state
        self._upload_initial_state(colors, csr_off, csr_cnt, csr_arr)
        self.build_info = self.build_env_phasebrick()
        self.pack_render_primitives()

    def _upload_gears(self) -> None:
        gp = np.zeros((OGC_MAX_GEARS, 4), dtype=np.float32)
        gg = np.zeros((OGC_MAX_GEARS, 4), dtype=np.float32)
        ga = np.zeros((OGC_MAX_GEARS, 4), dtype=np.float32)
        for i, g in enumerate(self.gears[:OGC_MAX_GEARS]):
            gp[i] = [g.center[0], g.center[1], g.center[2], g.angle]
            gg[i] = [g.major_r, g.half_thickness, g.tooth_count, g.angular_vel]
            ga[i] = [g.axis[0], g.axis[1], g.axis[2], g.tooth_depth]
        self.gear_pose.copy_from(gp)
        self.gear_geom.copy_from(gg)
        self.gear_axis.copy_from(ga)

    def _upload_initial_state(
        self,
        colors: np.ndarray,
        csr_off: np.ndarray,
        csr_cnt: np.ndarray,
        csr_arr: np.ndarray,
    ) -> None:
        b = self.builder
        N = max(self.num_verts, 1)
        pos_rad = np.zeros((N, 4), dtype=np.float32)
        prev_invm = np.zeros((N, 4), dtype=np.float32)
        vel_press = np.zeros((N, 4), dtype=np.float32)
        rest_phase = np.zeros((N, 4), dtype=np.float32)
        mat_state = np.zeros((N, 4), dtype=np.float32)
        target_musc = np.zeros((N, 4), dtype=np.float32)
        vmeta = np.zeros((N, 4), dtype=np.uint32)

        for i in range(self.num_verts):
            pos_rad[i, :3] = b._pos[i]
            pos_rad[i, 3] = b._rad[i]
            prev_invm[i, :3] = b._pos[i]
            prev_invm[i, 3] = b._inv_mass[i]
            vel_press[i, :3] = b._vel[i]
            rest_phase[i, :3] = b._rest[i]
            rest_phase[i, 3] = float(b._body_id[i])
            mat_state[i] = [b._wet[i], b._fire[i], 0.0, float(b._phase[i])]
            target_musc[i, :3] = b._target[i]
            target_musc[i, 3] = b._muscle_k[i]
            vmeta[i] = [b._body_id[i], int(colors[i]), int(csr_off[i]), int(csr_cnt[i])]

        self.pos_rad.copy_from(pos_rad)
        self.prev_invm.copy_from(prev_invm)
        self.vel_press.copy_from(vel_press)
        self.tilde_iso.copy_from(pos_rad)
        self.rest_phase.copy_from(rest_phase)
        self.mat_state.copy_from(mat_state)
        self.target_musc.copy_from(target_musc)
        self.vmeta.copy_from(vmeta)
        self.v_env_hit.copy_from(np.zeros((N, 4), dtype=np.float32))
        self.v_env_vel.copy_from(np.zeros((N, 4), dtype=np.float32))
        self.v_planes.copy_from(np.full((N * 4, 4), 100.0, dtype=np.float32))
        self.csr_adj.copy_from(csr_arr.astype(np.uint32))

        E = max(self.num_edges, 1)
        e_idx = np.zeros((E, 4), dtype=np.uint32)
        e_par = np.zeros((E, 4), dtype=np.float32)
        for i, (u, v, L0, k, ys, fs, kind) in enumerate(b._edges):
            e_idx[i] = [u, v, 0, kind]
            e_par[i] = [L0, k, ys, fs]
        self.edge_idx_fl.copy_from(e_idx)
        self.edge_params.copy_from(e_par)

        P = max(self.num_prims, 1)
        p_sp = np.zeros((P, 4), dtype=np.uint32)
        p_ro = np.zeros((P, 4), dtype=np.float32)
        for i, (v0, v1, eidx, bid, ra, rb, po) in enumerate(b._prims):
            p_sp[i] = [v0, v1, eidx, bid]
            p_ro[i] = [ra, rb, po, 0.0]
        self.prim_spec.copy_from(p_sp)
        self.prim_rad_override.copy_from(p_ro)

        bm = np.zeros((OGC_MAX_BODIES, 4), dtype=np.uint32)
        for bh in b._bodies[:OGC_MAX_BODIES]:
            bm[bh.body_id] = [bh.prim_start, bh.prim_count, bh.phase_id, bh.flags]
        self.body_meta.copy_from(bm)
        self.body_bsphere.copy_from(np.zeros((OGC_MAX_BODIES, 4), dtype=np.float32))
        self.metrics_buf.copy_from(np.zeros(16, dtype=np.uint32))
        self.global_ccd_u32.copy_from(np.array([1000000, 0], dtype=np.uint32))

    def build_env_phasebrick(self) -> dict[str, float | int]:
        """Full 1-Lipschitz Sparse PhaseBrick build for the testbed environment."""
        self.brick_counters.copy_from(np.zeros(4, dtype=np.uint32))
        lc.synchronize()
        t0 = time.perf_counter()
        self._sh_classify(
            self.top_grid,
            self.coarse_sdf,
            self.active_bricks,
            self.brick_counters,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            lc.uint4(self.world_id, self.max_bricks, 0, self.stamp_count),
            lc.float4(0.0, 0.0, 0.0, 0.0),
            self.stamp_pos_r,
            self.stamp_meta,
            dispatch_size=self.top_dim,
        )
        lc.synchronize()
        t1 = time.perf_counter()
        cnt = np.empty(4, dtype=np.uint32)
        self.brick_counters.copy_to(cnt)
        allocated = min(int(cnt[0]), self.max_bricks)
        if allocated > 0:
            self._sh_bake(
                self.active_bricks,
                self.brick_pool,
                self.brick_counters,
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                lc.uint4(self.world_id, self.max_bricks, 0, self.stamp_count),
                self.stamp_pos_r,
                self.stamp_meta,
                dispatch_size=(10, 10, allocated * 10),
            )
            lc.synchronize()
        t2 = time.perf_counter()
        return {
            "allocated_bricks": allocated,
            "uniform_solid_bricks": int(cnt[2]),
            "total_bricks": self.total_top_bricks,
            "sparsity_pct": round(100.0 * allocated / max(self.total_top_bricks, 1), 2),
            "classify_ms": round((t1 - t0) * 1000.0, 3),
            "bake_ms": round((t2 - t1) * 1000.0, 3),
            "total_build_ms": round((t2 - t0) * 1000.0, 3),
            "vram_mb": round((allocated * 1000 * 8) / (1024.0 * 1024.0), 2),
        }

    def dirty_rebake_sphere(self, center: Sequence[float], radius: float) -> dict[str, float | int]:
        """Sub-millisecond incremental Sparse PhaseBrick rebake after physics stamps the world!"""
        cnt = np.empty(4, dtype=np.uint32)
        self.brick_counters.copy_to(cnt)
        cnt[1] = 0
        self.brick_counters.copy_from(cnt)
        lc.synchronize()
        t0 = time.perf_counter()
        self._sh_classify(
            self.top_grid,
            self.coarse_sdf,
            self.active_bricks,
            self.brick_counters,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            lc.uint4(self.world_id, self.max_bricks, 1, self.stamp_count),
            lc.float4(float(center[0]), float(center[1]), float(center[2]), float(radius)),
            self.stamp_pos_r,
            self.stamp_meta,
            dispatch_size=self.top_dim,
        )
        lc.synchronize()
        self.brick_counters.copy_to(cnt)
        dirty_n = min(int(cnt[1]), self.max_bricks)
        if dirty_n > 0:
            self._sh_bake(
                self.active_bricks,
                self.brick_pool,
                self.brick_counters,
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                lc.uint4(self.world_id, self.max_bricks, 1, self.stamp_count),
                self.stamp_pos_r,
                self.stamp_meta,
                dispatch_size=(10, 10, dirty_n * 10),
            )
            lc.synchronize()
        t1 = time.perf_counter()
        return {"dirty_bricks": dirty_n, "dirty_ms": round((t1 - t0) * 1000.0, 3)}

    def set_body_muscle_targets(
        self,
        body: BodyHandle,
        root_pos: Sequence[float],
        scale_xyz: Sequence[float] = (1.0, 1.0, 1.0),
        muscle_k: float | None = None,
    ) -> None:
        """Update skeletal-free animation target poses for a clay puppet on GPU."""
        arr = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        self.target_musc.copy_to(arr)
        rx, ry, rz = root_pos
        sx, sy, sz = scale_xyz
        for local_i in range(body.vert_count):
            gi = body.vert_start + local_i
            ox, oy, oz = body.local_offsets[local_i]
            arr[gi, 0] = rx + ox * sx
            arr[gi, 1] = ry + oy * sy
            arr[gi, 2] = rz + oz * sz
            if muscle_k is not None:
                arr[gi, 3] = float(muscle_k)
        self.target_musc.copy_from(arr)

    def add_impulse_to_body(self, body: BodyHandle, dv: Sequence[float]) -> None:
        """Apply instantaneous velocity impulse to a body (e.g., jump or hat-knock strike!)."""
        arr = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        self.vel_press.copy_to(arr)
        s0, s1 = body.vert_start, body.vert_start + body.vert_count
        arr[s0:s1, 0] += float(dv[0])
        arr[s0:s1, 1] += float(dv[1])
        arr[s0:s1, 2] += float(dv[2])
        self.vel_press.copy_from(arr)

    def set_body_thermal_state(self, body: BodyHandle, wetness: float | None = None, firing: float | None = None) -> None:
        arr = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        self.mat_state.copy_to(arr)
        s0, s1 = body.vert_start, body.vert_start + body.vert_count
        if wetness is not None:
            arr[s0:s1, 0] = float(wetness)
        if firing is not None:
            arr[s0:s1, 1] = float(firing)
        self.mat_state.copy_from(arr)

    def pack_render_primitives(self) -> None:
        self._sh_pack(
            self.pos_rad,
            self.vel_press,
            self.mat_state,
            self.edge_idx_fl,
            self.prim_spec,
            self.prim_rad_override,
            self.body_meta,
            self.rprim_a,
            self.rprim_b,
            self.rprim_meta,
            self.body_bsphere,
            self.metrics_buf,
            lc.uint4(self.num_prims, self.num_bodies, self.num_edges, 0),
            dispatch_size=max(self.num_prims, self.num_bodies, self.num_edges, 1),
        )
        lc.synchronize()

    def step(
        self,
        dt: float = 1.0 / 60.0,
        substeps: int = 4,
        vbd_iters: int = 8,
        solver_mode: int = SOLVER_OGC_PLANAR_DAT,
        gravity: float = -9.8,
        d_hat: float = 0.045,
        kappa_env: float = 12000.0,
        kappa_dyn: float = 9000.0,
        vel_damping: float = 0.994,
        enable_thermal: bool = True,
        enable_stamping: bool = True,
        stamp_yield_fn: float = 18.0,
        stamp_radius: float = 0.16,
        plastic_rate: float = 0.08,
        update_render_prims: bool = True,
    ) -> dict[str, float | int]:
        """Advance OGC x PhaseTree simulation by ``dt`` seconds across ``substeps`` on Vulkan GPU."""
        sub_dt = dt / max(substeps, 1)
        max_step_cap = max(0.06, d_hat * 2.4)
        self.metrics_buf.copy_from(np.zeros(16, dtype=np.uint32))

        lc.synchronize()
        t0 = time.perf_counter()
        dirty_total_ms = 0.0
        dirty_total_bricks = 0

        for _sub in range(substeps):
            # Advance GPU gear clock cleanly with ZERO host-to-device flushes inside substeps!
            self.sim_time += sub_dt
            t_cur = float(self.sim_time)

            # Pass 1: Predict + PhaseBrick Oracle + Thermal/Wetness + OGC/Planar-DAT Bounds
            self._sh_predict(
                self.pos_rad,
                self.prev_invm,
                self.vel_press,
                self.tilde_iso,
                self.rest_phase,
                self.mat_state,
                self.vmeta,
                self.v_env_hit,
                self.v_env_vel,
                self.v_planes,
                self.global_ccd_u32,
                self.body_meta,
                self.top_grid,
                self.coarse_sdf,
                self.brick_pool,
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                self.gear_pose,
                self.gear_geom,
                self.gear_axis,
                lc.uint4(self.num_verts, self.max_bricks, len(self.gears), solver_mode),
                lc.float4(sub_dt, gravity, d_hat, max_step_cap),
                lc.float4(1.35, 0.85, 0.04, 1.0 if enable_thermal else 0.0),
                t_cur,
                dispatch_size=max(self.num_verts, 1),
            )

            # Pass 2: Graph-Colored VBD 3x3 SPD Newton Solver
            # Fast-path: Fused Single-Workgroup Shared-Memory VBD (1 dispatch for ALL iters x colors!)
            if self.num_verts <= 256:
                self._sh_vbd_fused(
                    self.pos_rad,
                    self.prev_invm,
                    self.vel_press,
                    self.tilde_iso,
                    self.rest_phase,
                    self.mat_state,
                    self.target_musc,
                    self.vmeta,
                    self.v_planes,
                    self.global_ccd_u32,
                    self.body_meta,
                    self.csr_adj,
                    self.edge_idx_fl,
                    self.edge_params,
                    self.top_grid,
                    self.coarse_sdf,
                    self.brick_pool,
                    lc.uint3(*self.top_dim),
                    lc.float3(*self.bmin),
                    lc.float3(*self.bmax),
                    self.gear_pose,
                    self.gear_geom,
                    self.gear_axis,
                    lc.uint4(self.num_verts, self.max_bricks, len(self.gears), solver_mode),
                    lc.uint4(vbd_iters, self.num_colors, 0, 0),
                    lc.float4(sub_dt, d_hat, kappa_env, kappa_dyn),
                    lc.float4(max_step_cap, 0.20, 1.0, plastic_rate),
                    t_cur,
                    dispatch_size=256,
                )
            else:
                for it in range(vbd_iters):
                    is_last = 1 if (it == vbd_iters - 1) else 0
                    for cpass in range(self.num_colors):
                        self._sh_vbd(
                            self.pos_rad,
                            self.prev_invm,
                            self.vel_press,
                            self.tilde_iso,
                            self.rest_phase,
                            self.mat_state,
                            self.target_musc,
                            self.vmeta,
                            self.v_env_hit,
                            self.v_env_vel,
                            self.v_planes,
                            self.global_ccd_u32,
                            self.body_meta,
                            self.csr_adj,
                            self.edge_idx_fl,
                            self.edge_params,
                            self.top_grid,
                            self.coarse_sdf,
                            self.brick_pool,
                            lc.uint3(*self.top_dim),
                            lc.float3(*self.bmin),
                            lc.float3(*self.bmax),
                            self.gear_pose,
                            self.gear_geom,
                            self.gear_axis,
                            lc.uint4(self.num_verts, self.max_bricks, len(self.gears), solver_mode),
                            int(cpass),
                            int(is_last),
                            lc.float4(sub_dt, d_hat, kappa_env, kappa_dyn),
                            lc.float4(max_step_cap, 0.20, 1.0, plastic_rate),
                            t_cur,
                            dispatch_size=max(self.num_verts, 1),
                        )

            # Pass 3: Commit Velocity + Exact Penetration Audit + Persistent World Stamp Emission
            self._sh_finalize(
                self.pos_rad,
                self.prev_invm,
                self.vel_press,
                self.rest_phase,
                self.mat_state,
                self.vmeta,
                self.v_env_vel,
                self.body_meta,
                self.stamp_pos_r,
                self.stamp_meta,
                self.stamp_counter,
                self.dirty_box_out,
                self.metrics_buf,
                self.top_grid,
                self.coarse_sdf,
                self.brick_pool,
                lc.uint3(*self.top_dim),
                lc.float3(*self.bmin),
                lc.float3(*self.bmax),
                self.gear_pose,
                self.gear_geom,
                self.gear_axis,
                self.global_ccd_u32,
                lc.uint4(self.num_verts, self.max_bricks, len(self.gears), 1 if enable_stamping else 0),
                lc.float4(sub_dt, vel_damping, stamp_yield_fn, stamp_radius),
                t_cur,
                dispatch_size=max(self.num_verts, 1),
            )

        if update_render_prims:
            self.pack_render_primitives()

        lc.synchronize()
        sim_ms = (time.perf_counter() - t0) * 1000.0

        # Check if physics emitted any persistent WorldStamp -> trigger sub-ms dirty-brick rebake!
        if enable_stamping:
            sc = np.empty(4, dtype=np.uint32)
            self.stamp_counter.copy_to(sc)
            if int(sc[1]) > 0:
                self.stamp_count = min(int(sc[0]), OGC_MAX_STAMPS)
                dbox = np.empty((2, 4), dtype=np.float32)
                self.dirty_box_out.copy_to(dbox)
                sc[1] = 0
                self.stamp_counter.copy_from(sc)
                dinfo = self.dirty_rebake_sphere(dbox[0, :3], float(max(dbox[0, 3], 0.45)))
                dirty_total_ms += dinfo["dirty_ms"]
                dirty_total_bricks += dinfo["dirty_bricks"]

        m = np.empty(16, dtype=np.uint32)
        self.metrics_buf.copy_to(m)
        contact_v = max(int(m[5]), 1)
        return {
            "sim_ms": round(sim_ms, 3),
            "dirty_ms": round(dirty_total_ms, 3),
            "dirty_bricks": dirty_total_bricks,
            "env_pen_count": int(m[0]),
            "max_env_pen_mm": round(float(m[1]) / 100.0, 4),
            "dyn_pen_count": int(m[2]),
            "max_dyn_pen_mm": round(float(m[3]) / 100.0, 4),
            "mean_slide_speed": round((float(m[4]) / 1000.0) / contact_v, 4),
            "contact_verts": int(m[5]),
            "mean_pressure": round((float(m[6]) / 10.0) / contact_v, 2),
            "fired_verts": int(m[7]),
            "wet_verts": int(m[8]),
            "broken_edges": int(m[9]),
            "total_stamps": self.stamp_count,
        }

    def read_body_centroid_and_state(self, body: BodyHandle) -> dict[str, float | list[float]]:
        pos = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        vel = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        ms = np.empty((max(self.num_verts, 1), 4), dtype=np.float32)
        self.pos_rad.copy_to(pos)
        self.vel_press.copy_to(vel)
        self.mat_state.copy_to(ms)
        s0, s1 = body.vert_start, body.vert_start + body.vert_count
        p = pos[s0:s1, :3]
        v = vel[s0:s1, :3]
        return {
            "centroid": p.mean(axis=0).tolist(),
            "min_y": float(p[:, 1].min()),
            "max_y": float(p[:, 1].max()),
            "span_z": float(p[:, 2].max() - p[:, 2].min()),
            "mean_speed": float(np.linalg.norm(v, axis=1).mean()),
            "mean_wetness": float(ms[s0:s1, 0].mean()),
            "mean_firing": float(ms[s0:s1, 1].mean()),
            "max_pressure": float(vel[s0:s1, 3].max()),
        }

    def render(
        self,
        width: int,
        height: int,
        cam_pos: Sequence[float],
        cam_target: Sequence[float],
        fov_deg: float = 38.0,
        viz_mode: int = 0,
        stop_motion_seed: float = 0.0,
    ) -> tuple[np.ndarray, float]:
        """Render the live coupled OGC x PhaseTree scene on Vulkan 1.4+ GPU."""
        key = (int(width), int(height))
        if not hasattr(self, "_render_imgs"):
            self._render_imgs: dict[tuple[int, int], lc.Image2D] = {}
        if key not in self._render_imgs:
            self._render_imgs[key] = lc.Image2D.empty(width, height, 4, float)
        img = self._render_imgs[key]
        fov_rad = math.radians(fov_deg)
        lc.synchronize()
        t0 = time.perf_counter()
        self._sh_render(
            img,
            self.top_grid,
            self.coarse_sdf,
            self.brick_pool,
            lc.uint3(*self.top_dim),
            lc.float3(*self.bmin),
            lc.float3(*self.bmax),
            self.gear_pose,
            self.gear_geom,
            self.gear_axis,
            self.body_bsphere,
            self.body_meta,
            self.rprim_a,
            self.rprim_b,
            self.rprim_meta,
            lc.float3(*cam_pos),
            lc.float3(*cam_target),
            lc.float4(fov_rad, float(width), float(height), float(stop_motion_seed)),
            lc.uint4(self.max_bricks, len(self.gears), self.num_bodies, viz_mode),
            float(self.sim_time),
            dispatch_size=(width, height, 1),
        )
        lc.synchronize()
        render_ms = (time.perf_counter() - t0) * 1000.0
        arr = np.empty((height, width, 4), dtype=np.float32)
        img.copy_to(arr)
        return np.clip(arr[:, :, :3], 0.0, 1.0), render_ms

    def export_libuipc_bridge_spec(self) -> dict[str, object]:
        """Export a concrete libuipc interoperability specification for CUDA/Vulkan coupling."""
        return {
            "bridge_protocol": "RoboCute Vulkan 1.4+ Sparse PhaseBrick <-> libuipc CUDA External Memory (CUDAExternalExt / interop_copy)",
            "shared_phasebrick_buffers": {
                "top_grid_u32": {"shape": list(self.top_dim), "bytes": self.total_top_bricks * 4},
                "coarse_sdf_f32": {"shape": list(self.top_dim), "bytes": self.total_top_bricks * 4},
                "brick_pool_u32x2": {
                    "allocated_bricks": self.build_info["allocated_bricks"],
                    "bytes_per_voxel": 8,
                    "format": "word0=snorm16(d0)|snorm16(d1), word1=u8(m0)|u8(m1)|u8(prox_water)|u8(prox_ember)",
                },
            },
            "ipc_contact_alignment": {
                "barrier_form": "C^2 IPC log-barrier b(d; d_hat) = -kappa*(d-d_hat)^2*ln(d/d_hat)",
                "friction_form": "C^1 mollified Coulomb friction f1(u; eps_v)",
                "trust_region": "OGC (SIGGRAPH 2025) + Planar-DAT (SIGGRAPH 2026) half-space truncation",
                "suggested_uipc_constitutions": [
                    "AffineBody (ABD) for rigid ceramic hats & meshing brass gear trains",
                    "NeoHookean / Co-rotational FEM for high-stiffness clay & pottery wheel sculpting",
                    "Codimensional Shell / DiscreteShell for peeling thick gloss lacquer & silk scarves",
                    "Custom PhaseBrickSDFCollider (read-only zero-copy VkBuffer -> CUdeviceptr via interop_copy)",
                ],
            },
            "scene_summary": {
                "world_id": self.world_id,
                "num_verts": self.num_verts,
                "num_edges": self.num_edges,
                "num_bodies": self.num_bodies,
                "num_colors_vbd": self.num_colors,
                "num_kinematic_gears": len(self.gears),
            },
        }
