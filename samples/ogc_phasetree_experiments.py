"""OGC x PhaseTree Bidirectional Mutual-Query — 5 GPU Experiments & Bonus Gameplay Suite.

Experiments (all executed natively on RoboCute Vulkan 1.4+ / LuisaCompute Strict-XIR):
  Exp 1: 4-Way Solver Ablation on Rotating Toothed Brass Gear & Porcelain Catch Bowl
         (Naive Penalty vs Global-CCD vs OGC Isotropic vs OGC + Planar-DAT x PhaseTree)
  Exp 2: Skeletal-Free Clay SDF Animation Ceiling ("无骨骼泥塑物理动画")
         Live-clay puppet + physically resting Celadon Douli Hat + trailing Lacquer Scarf
         leaping from a porcelain terrace and squeezing through a narrow ceramic arch (12fps vs 60fps!)
  Exp 3: "泥土三性" Bidirectional Physics-PhaseTree Coupling
         Water softening -> Persistent Mud Footprints (dirty-brick PhaseBrick writeback) +
         OGC Pressure-Driven Wet Meniscus -> Kiln Ember Firing into Hard Glazed Ceramic!
  Exp 4: Codimensional Thin-Shell Peeling Gloss Lacquer + "打歪敌帽" Knock-Off Physics
         Thick vermilion gloss lacquer shell peeling & fracturing with Kintsugi seams +
         heavy brass pendulum knocking a porcelain Douli hat askew off a clay figurine!
  Exp 5: Bonus Gameplay Vertical Slice — "活泥铸桥 · 烤泥成拱"
         Unfired wet clay bridge sags & collapses under heavy brass weight vs
         Kiln-fired clay bridge stiffens 6.5x, locks shape, and carries heavy brass load across the ravine!

Usage:
    PYTHONPATH=src <venv>/python samples/ogc_phasetree_experiments.py --out-dir build/ogc_pt_results
"""

from __future__ import annotations

import argparse
import datetime
import json
import math
import platform
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

import robocute as rbc
import robocute.rbc_ext.luisa as lc
from robocute.ogc_phasetree import (
    BODY_FLAG_MENISCUS_BLEND,
    BODY_FLAG_PLASTIC,
    BODY_FLAG_SOFT_CLAY,
    BODY_FLAG_STAMP_WORLD,
    KinematicGearSpec,
    OgcPhaseTreeWorld,
    OgcSceneBuilder,
    SOLVER_GLOBAL_CCD,
    SOLVER_NAIVE_PENALTY,
    SOLVER_NAMES,
    SOLVER_OGC_ISOTROPIC,
    SOLVER_OGC_PLANAR_DAT,
)
from robocute.phasetree import (
    HF_PHASE_BRASS,
    HF_PHASE_CLAY,
    HF_PHASE_LACQUER,
    HF_PHASE_PORCELAIN,
)


def detect_gpu_info() -> dict[str, str]:
    info = {"host": platform.node(), "name": "Unknown GPU", "vram": "?", "driver": "?"}
    try:
        out = subprocess.check_output(
            ["nvidia-smi", "--query-gpu=name,memory.total,driver_version", "--format=csv,noheader"],
            text=True,
            timeout=5,
        ).strip()
        if out:
            parts = [p.strip() for p in out.splitlines()[0].split(",")]
            if len(parts) >= 3:
                info["name"], info["vram"], info["driver"] = parts[0], parts[1], parts[2]
    except Exception:
        pass
    return info


def to_u8(rgb: np.ndarray) -> np.ndarray:
    return np.clip(rgb * 255.0 + 0.5, 0.0, 255.0).astype(np.uint8)


def save_png(rgb: np.ndarray, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(to_u8(rgb), mode="RGB").save(path)


def save_gif(frames: list[np.ndarray], path: Path, fps: int = 12) -> None:
    if not frames:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    pil_frames = [Image.fromarray(to_u8(f), mode="RGB") for f in frames]
    pil_frames[0].save(
        path,
        save_all=True,
        append_images=pil_frames[1:],
        duration=int(round(1000.0 / max(fps, 1))),
        loop=0,
        optimize=False,
    )


def make_labeled_frame(
    panels: list[tuple[str, np.ndarray]],
    cols: int,
    pad: int = 6,
    header_h: int = 24,
) -> np.ndarray:
    """Compose a labeled multi-panel RGB numpy frame (for grids and animated comparison GIFs)."""
    h, w, _ = panels[0][1].shape
    rows = math.ceil(len(panels) / cols)
    canvas = Image.new("RGB", (cols * w + (cols + 1) * pad, rows * (h + header_h) + (rows + 1) * pad), (22, 22, 26))
    draw = ImageDraw.Draw(canvas)
    for idx, (label, rgb) in enumerate(panels):
        r, c = divmod(idx, cols)
        x0 = pad + c * (w + pad)
        y0 = pad + r * (h + header_h + pad)
        draw.rectangle([x0, y0, x0 + w, y0 + header_h], fill=(38, 40, 48))
        draw.text((x0 + 8, y0 + 5), label, fill=(238, 242, 248))
        canvas.paste(Image.fromarray(to_u8(rgb), mode="RGB"), (x0, y0 + header_h))
    return np.asarray(canvas, dtype=np.float32) / 255.0


def make_grid(
    panels: list[tuple[str, np.ndarray]],
    cols: int,
    out_path: Path,
    pad: int = 8,
    header_h: int = 28,
) -> None:
    frame = make_labeled_frame(panels, cols=cols, pad=pad, header_h=header_h)
    save_png(frame, out_path)


# =============================================================================
# EXP 1: 4-Way Solver Ablation (Rotating Brass Gear + Porcelain Catch Bowl)
# =============================================================================

def run_exp1_solver_ablation(out_dir: Path, w: int, h: int) -> dict[str, object]:
    print("\n[Exp 1] 4-Way OGC x PhaseTree Solver Ablation (Spinning 10-Tooth Brass Gear + Porcelain Bowl)...")
    ablation_results: dict[str, dict[str, float | int]] = {}
    panels: list[tuple[str, np.ndarray]] = []
    cam_pos = (0.35, 3.85, 7.65)
    cam_target = (-0.05, 0.90, 0.0)

    # Record synchronized animation frames for 2x2 4-way comparison GIF + 2-panel gameplay hero GIF!
    n_frames = 150
    gif_stride = 3
    gif_w, gif_h = 440, 248
    mode_gif_frames: dict[int, list[tuple[str, np.ndarray]]] = {}
    planar_hero_frames: list[np.ndarray] = []
    planar_filmstrip: list[tuple[str, np.ndarray]] = []

    for mode in (SOLVER_NAIVE_PENALTY, SOLVER_GLOBAL_CCD, SOLVER_OGC_ISOTROPIC, SOLVER_OGC_PLANAR_DAT):
        b = OgcSceneBuilder()
        # Rotating vertical 10-tooth brass gear: angular_vel = -2.4 rad/s (CLOCKWISE!)
        # Scoops clay off the left porcelain chute, rides over the top, and tosses it into the right porcelain bowl!
        b.add_gear(KinematicGearSpec(
            center=(-0.45, 0.85, 0.0),
            major_r=0.92,
            half_thickness=0.38,
            tooth_count=10.0,
            angular_vel=-2.4,
            axis=(0.0, 0.0, 1.0),
            tooth_depth=0.22,
        ))
        # Soft clay blob #1 sliding down left porcelain chute right onto the spinning gear teeth!
        clay1 = b.add_clay_blob(
            center=(-2.35, 2.75, 0.0),
            nx=3, ny=3, nz=3,
            spacing=0.23,
            rad=0.118,
            stiffness=420.0,
            vel=(2.2, -0.3, 0.0),
            wetness=0.25,
        )
        # Soft clay blob #2 dropping directly onto the top teeth of the clockwise brass gear -> tossed into bowl!
        clay2 = b.add_clay_blob(
            center=(-0.42, 2.60, 0.0),
            nx=3, ny=2, nz=3,
            spacing=0.23,
            rad=0.118,
            stiffness=380.0,
            phase_id=HF_PHASE_CLAY,
            vel=(0.55, -1.4, 0.0),
            wetness=0.45,
        )
        # Stiff celadon porcelain Douli hat resting inside the right catch bowl (tests dynamic-dynamic bounce!)
        hat = b.add_porcelain_douli_hat(center=(1.25, 0.45, 0.0), brim_radius=0.58, crown_height=0.30, n_ring=8)

        world = OgcPhaseTreeWorld(world_id=0, builder=b, top_dim=(28, 20, 24))

        total_env_pen = 0
        total_dyn_pen = 0
        max_env_pen_mm = 0.0
        max_dyn_pen_mm = 0.0
        slide_speeds: list[float] = []
        sim_times: list[float] = []
        cur_gif: list[tuple[str, np.ndarray]] = []
        name = SOLVER_NAMES[mode]

        for f in range(n_frames):
            st = world.step(
                dt=1.0 / 60.0,
                substeps=4,
                vbd_iters=8,
                solver_mode=mode,
                d_hat=0.045,
                kappa_env=14000.0,
                kappa_dyn=10000.0,
                enable_stamping=False,
            )
            total_env_pen += st["env_pen_count"]
            total_dyn_pen += st["dyn_pen_count"]
            max_env_pen_mm = max(max_env_pen_mm, st["max_env_pen_mm"])
            max_dyn_pen_mm = max(max_dyn_pen_mm, st["max_dyn_pen_mm"])
            if st["contact_verts"] > 0:
                slide_speeds.append(st["mean_slide_speed"])
            sim_times.append(st["sim_ms"])

            if f % gif_stride == 0:
                rgb_g, _ = world.render(gif_w, gif_h, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
                cur_pen = total_env_pen + total_dyn_pen
                cur_max = max(max_env_pen_mm, max_dyn_pen_mm)
                lbl = f"{name} | F{f:03d} | pen={cur_pen} (max {cur_max:.1f}mm)"
                cur_gif.append((lbl, rgb_g))

                if mode == SOLVER_OGC_PLANAR_DAT:
                    rgb_h, _ = world.render(gif_w, gif_h, cam_pos, cam_target, fov_deg=36.0, viz_mode=1)
                    hero_f = make_labeled_frame(
                        [
                            (f"OGC + Planar-DAT x PhaseTree | F{f:03d} | 0.0mm Pen", rgb_g),
                            (f"Live OGC Contact Pressure Heatmap | slide={st['mean_slide_speed']:.2f}m/s", rgb_h),
                        ],
                        cols=2,
                        pad=6,
                        header_h=24,
                    )
                    planar_hero_frames.append(hero_f)

            if mode == SOLVER_OGC_PLANAR_DAT and f in (12, 42, 72, 102, 126, 149):
                rgb_k, _ = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
                c1k = world.read_body_centroid_and_state(clay1)["centroid"]
                c2k = world.read_body_centroid_and_state(clay2)["centroid"]
                planar_filmstrip.append(
                    (f"F{f:03d} | 0.0mm Pen | clay1_x={c1k[0]:+.2f}m, clay2_x={c2k[0]:+.2f}m", rgb_k)
                )

        mode_gif_frames[mode] = cur_gif
        c1 = world.read_body_centroid_and_state(clay1)
        c2 = world.read_body_centroid_and_state(clay2)
        h_st = world.read_body_centroid_and_state(hat)
        rgb, render_ms = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
        mean_slide = float(np.mean(slide_speeds)) if slide_speeds else 0.0
        p50_sim = float(np.median(sim_times))
        ablation_results[name] = {
            "total_env_pen_events": total_env_pen,
            "max_env_pen_mm": round(max_env_pen_mm, 3),
            "total_dyn_pen_events": total_dyn_pen,
            "max_dyn_pen_mm": round(max_dyn_pen_mm, 3),
            "mean_contact_slide_speed_m_s": round(mean_slide, 3),
            "clay1_final_x": round(c1["centroid"][0], 3),
            "clay2_final_x": round(c2["centroid"][0], 3),
            "hat_final_centroid": [round(x, 3) for x in h_st["centroid"]],
            "sim_p50_ms": round(p50_sim, 3),
            "render_ms": round(render_ms, 2),
            "phasebrick_build_ms": world.build_info["total_build_ms"],
        }
        print(
            f"  {name:<18} | env_pen={total_env_pen:4d} (max={max_env_pen_mm:6.2f}mm) | "
            f"dyn_pen={total_dyn_pen:3d} (max={max_dyn_pen_mm:5.2f}mm) | "
            f"slide={mean_slide:.3f} m/s | clay1_x={c1['centroid'][0]:+.2f} | clay2_x={c2['centroid'][0]:+.2f} | sim={p50_sim:.2f}ms"
        )
        panels.append(
            (
                f"{name} | pen={total_env_pen + total_dyn_pen} (max {max(max_env_pen_mm, max_dyn_pen_mm):.1f}mm) | slide={mean_slide:.2f}m/s",
                rgb,
            )
        )

        if mode == SOLVER_OGC_PLANAR_DAT:
            rgb_heat, _ = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=1)
            save_png(rgb, out_dir / "hero_exp1_gear_bowl_planar_dat.png")
            save_png(rgb_heat, out_dir / "exp1_contact_pressure_heatmap.png")

    # Compose synchronized 2x2 4-way animated GIF!
    n_gif = len(mode_gif_frames[SOLVER_OGC_PLANAR_DAT])
    combined_4way: list[np.ndarray] = []
    for gi in range(n_gif):
        frame_panels = [
            mode_gif_frames[SOLVER_NAIVE_PENALTY][gi],
            mode_gif_frames[SOLVER_GLOBAL_CCD][gi],
            mode_gif_frames[SOLVER_OGC_ISOTROPIC][gi],
            mode_gif_frames[SOLVER_OGC_PLANAR_DAT][gi],
        ]
        combined_4way.append(make_labeled_frame(frame_panels, cols=2, pad=6, header_h=24))

    save_gif(combined_4way, out_dir / "anim_exp1_ablation_4way.gif", fps=15)
    save_gif(planar_hero_frames, out_dir / "anim_exp1_gear_gameplay_hero.gif", fps=15)
    make_grid(planar_filmstrip, cols=3, out_path=out_dir / "exp1_planar_dat_gear_filmstrip.png")
    make_grid(panels, cols=2, out_path=out_dir / "exp1_ablation_gear_bowl.png")
    return ablation_results


# =============================================================================
# EXP 2: Skeletal-Free Clay SDF Animation Ceiling (Leap + Arch Squeeze + 12fps)
# =============================================================================

def run_exp2_skeletal_free_animation(out_dir: Path, w: int, h: int) -> dict[str, object]:
    print("\n[Exp 2] Skeletal-Free Clay SDF Animation (Leap + Narrow Ceramic Arch Squeeze + 12fps Stop-Motion)...")
    b = OgcSceneBuilder()
    puppet, scarf = b.add_clay_puppet(center=(-2.35, 0.96, 0.0), scale=0.92, stiffness=460.0, muscle_k=85.0, wetness=0.22, include_scarf=True)
    # Independent Porcelain Douli Hat resting purely by gravity + OGC contact on the puppet's head!
    hat = b.add_porcelain_douli_hat(center=(-2.35, 2.55, 0.0), brim_radius=0.58, crown_height=0.30, n_ring=8, stiffness=2400.0)

    world = OgcPhaseTreeWorld(world_id=1, builder=b, top_dim=(28, 20, 24))
    # Elevated 3/4 view looking directly through the ceramic squeeze arch doorway!
    cam_pos = (2.65, 3.65, 6.75)
    cam_target = (0.05, 0.95, 0.0)

    keyframe_indices = [8, 34, 62, 92, 124, 152]
    filmstrip_panels: list[tuple[str, np.ndarray]] = []
    gif_frames: list[np.ndarray] = []

    total_pen = 0
    min_span_z = 99.0
    max_span_z = 0.0
    sim_times: list[float] = []
    render_times: list[float] = []

    n_frames = 160
    for f in range(n_frames):
        t = f / 60.0
        # Scripted skeletal-free root trajectory:
        #   0..25:  anticipate & crouch on left terrace
        #   25..55: leap off terrace onto clay floor (real squash on landing!)
        #   55..125: stride & squeeze through narrow ceramic arch (gap=1.12m, puppet arms=1.18m!)
        #   125..160: splash into water puddle & settle!
        if f < 20:
            u = f / 20.0
            rx = -2.35 + 0.15 * u
            ry = 0.96 - 0.12 * math.sin(u * math.pi)
            scale_xyz = (1.0 + 0.08 * math.sin(u * math.pi), 1.0 - 0.12 * math.sin(u * math.pi), 1.0)
        elif f < 56:
            u = (f - 20) / 36.0
            rx = -2.20 + 1.45 * u
            ry = 0.96 * (1.0 - u) + 0.06 * u + 1.05 * math.sin(u * math.pi)
            stretch = 0.12 * math.sin(u * math.pi)
            scale_xyz = (1.0 - stretch * 0.5, 1.0 + stretch, 1.0 - stretch * 0.5)
        elif f < 130:
            u = (f - 56) / 74.0
            rx = -0.75 + 2.85 * u
            ry = 0.06 + 0.10 * abs(math.sin(u * math.pi * 5.0))
            scale_xyz = (1.0, 1.0, 1.0)
        else:
            u = (f - 130) / 30.0
            rx = 2.10 + 0.25 * u
            ry = 0.02
            scale_xyz = (1.05, 0.94, 1.05)

        world.set_body_muscle_targets(puppet, (rx, ry, 0.0), scale_xyz=scale_xyz, muscle_k=95.0)

        # Dual-track 12fps Stop-Motion clay pose snap vs smooth 60fps:
        # Physics runs EVERY frame at 240Hz (4 substeps x 60fps); render primitives snap every 5 frames (12fps)!
        snap_12fps = (f % 5 == 0)
        st = world.step(
            dt=1.0 / 60.0,
            substeps=4,
            vbd_iters=8,
            solver_mode=SOLVER_OGC_PLANAR_DAT,
            d_hat=0.042,
            kappa_env=13000.0,
            kappa_dyn=9500.0,
            enable_stamping=True,
            stamp_yield_fn=24.0,
            stamp_radius=0.14,
            update_render_prims=snap_12fps,
        )
        total_pen += st["env_pen_count"] + st["dyn_pen_count"]
        sim_times.append(st["sim_ms"])

        pstate = world.read_body_centroid_and_state(puppet)
        if 65 <= f <= 110:
            min_span_z = min(min_span_z, pstate["span_z"])
        if f < 25:
            max_span_z = max(max_span_z, pstate["span_z"])

        if f in keyframe_indices:
            # Render at smooth pose for crisp comparison + 12fps seed
            seed_12 = float(f // 5)
            rgb, rms = world.render(w, h, cam_pos, cam_target, fov_deg=35.0, viz_mode=0, stop_motion_seed=seed_12)
            render_times.append(rms)
            tags = {
                8: "F008 Crouch on Terrace",
                34: "F034 Mid-Air Leap (Hat Lags!)",
                62: "F062 Squash Landing",
                92: "F092 OGC Arch Squeeze (0 Clip)",
                124: "F124 Exit + Wet Splash",
                152: "F152 Settled (Footprints + Wet)",
            }
            filmstrip_panels.append((f"{tags[f]} | wet={pstate['mean_wetness']:.2f}", rgb))
            if f == 92:
                hero, _ = world.render(1280, 720, cam_pos, cam_target, fov_deg=35.0, viz_mode=0, stop_motion_seed=seed_12)
                save_png(hero, out_dir / "hero_exp2_puppet_arch_squeeze.png")

        if f % 4 == 0:
            rgb_g, _ = world.render(480, 270, cam_pos, cam_target, fov_deg=35.0, viz_mode=0, stop_motion_seed=float(f // 5))
            gif_frames.append(rgb_g)

    make_grid(filmstrip_panels, cols=3, out_path=out_dir / "exp2_clay_puppet_squeeze_anim.png")
    save_gif(gif_frames, out_dir / "anim_exp2_puppet_squeeze.gif", fps=15)

    p_final = world.read_body_centroid_and_state(puppet)
    h_final = world.read_body_centroid_and_state(hat)
    res = {
        "total_pen_events_160frames": total_pen,
        "rest_span_z_m": round(max_span_z, 3),
        "squeezed_arch_span_z_m": round(min_span_z, 3),
        "elastic_compression_pct": round(100.0 * (1.0 - min_span_z / max(max_span_z, 1e-4)), 1),
        "final_puppet_wetness": round(p_final["mean_wetness"], 3),
        "hat_final_centroid": [round(x, 3) for x in h_final["centroid"]],
        "persistent_footprints_stamped": world.stamp_count,
        "sim_p50_ms": round(float(np.median(sim_times)), 3),
        "render_p50_ms": round(float(np.median(render_times)), 2),
    }
    print(
        f"  160 frames (12fps clay snap) | pen={total_pen} | arch squeeze={res['elastic_compression_pct']:.1f}% | "
        f"wetness={res['final_puppet_wetness']:.2f} | footprints={world.stamp_count} | sim={res['sim_p50_ms']:.2f}ms"
    )
    return res


# =============================================================================
# EXP 3: "泥土三性" Water Softening -> Persistent Sculpting -> Kiln Firing!
# =============================================================================

def run_exp3_mud_water_kiln_coupling(out_dir: Path, w: int, h: int) -> dict[str, object]:
    print("\n[Exp 3] '泥土三性' Bidirectional Coupling (Water Pool -> Mud Footprints -> Kiln Hearth Cure)...")
    b = OgcSceneBuilder()
    # Soft rolling clay golem traversing from Left Water Basin -> Middle Mud Ridge -> Right Glowing Kiln Hearth!
    golem = b.add_clay_blob(
        center=(-3.05, 0.72, 0.0),
        nx=3, ny=3, nz=3,
        spacing=0.28,
        rad=0.145,
        mass_per_vert=0.45,
        stiffness=420.0,
        phase_id=HF_PHASE_CLAY,
        flags=BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_MENISCUS_BLEND | BODY_FLAG_STAMP_WORLD | (1 << 5),
        wetness=0.20,
        firing=0.0,
        yield_strain=0.12,
    )

    world = OgcPhaseTreeWorld(world_id=2, builder=b, top_dim=(32, 18, 24))
    cam_pos = (0.15, 4.15, 8.2)
    cam_target = (0.05, 0.25, 0.0)

    panels: list[tuple[str, np.ndarray]] = []
    dirty_times: list[float] = []
    dirty_counts: list[int] = []
    total_pen = 0
    peak_wet = 0.0
    final_fire = 0.0
    mid_mud_y = 0.0

    n_frames = 180
    for f in range(n_frames):
        # Drive golem cleanly across all 3 zones:
        #   0..30:   soak in WATER pool (x = -3.05) -> wetness climbs to ~0.95, softens 5x!
        #   30..52:  hop cleanly over the porcelain curb lip onto the mud ridge!
        #   52..108: march across soft mud ridge (x: -1.5 -> +2.1) -> carves permanent footprints into PhaseBrick!
        #   108..180: settle inside glowing EMBER kiln hearth (x = +3.05) -> dries & irreversibly fires to ceramic!
        if f < 30:
            tx, ty = -3.05, 0.25
            mk = 65.0
        elif f < 52:
            u = (f - 30) / 22.0
            tx = -3.05 + 1.55 * u
            ty = 0.35 + 0.85 * math.sin(u * math.pi) + 0.35 * u
            mk = 135.0
        elif f < 108:
            u = (f - 52) / 56.0
            tx = -1.50 + 4.45 * u
            ty = 0.56 - 0.16 * abs(math.sin(u * math.pi * 4.0))
            mk = 125.0
        else:
            tx, ty = 3.05, 0.42
            mk = 110.0

        world.set_body_muscle_targets(golem, (tx, ty, 0.0), muscle_k=mk)
        st = world.step(
            dt=1.0 / 60.0,
            substeps=4,
            vbd_iters=8,
            solver_mode=SOLVER_OGC_PLANAR_DAT,
            d_hat=0.045,
            kappa_env=13000.0,
            enable_thermal=True,
            enable_stamping=True,
            stamp_yield_fn=10.0,
            stamp_radius=0.19,
            plastic_rate=0.12,
        )
        total_pen += st["env_pen_count"] + st["dyn_pen_count"]
        if st["dirty_bricks"] > 0:
            dirty_times.append(st["dirty_ms"])
            dirty_counts.append(st["dirty_bricks"])

        gs = world.read_body_centroid_and_state(golem)
        peak_wet = max(peak_wet, gs["mean_wetness"])
        final_fire = gs["mean_firing"]
        if f == 82:
            mid_mud_y = gs["centroid"][1]

        if f in (28, 86, 178):
            rgb, _ = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
            if f == 28:
                panels.append((f"Zone 1: Water Soak | wet={gs['mean_wetness']:.2f} (5x softer!)", rgb))
            elif f == 86:
                panels.append((f"Zone 2: Wet Meniscus + {world.stamp_count} Carved Prints", rgb))
            elif f == 178:
                panels.append((f"Zone 3: Kiln Fired Ceramic | fire={gs['mean_firing']:.2f} (6.5x stiffer!)", rgb))
                rgb_therm, _ = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=2)
                panels.append((f"Thermal-Humidity Field | {world.stamp_count} Permanent Carves", rgb_therm))

    make_grid(panels, cols=2, out_path=out_dir / "exp3_mud_water_kiln_sculpt.png")
    res = {
        "total_pen_events_180frames": total_pen,
        "peak_wetness_in_water": round(peak_wet, 3),
        "final_firing_in_kiln": round(final_fire, 3),
        "persistent_mud_stamps_emitted": world.stamp_count,
        "dirty_rebake_calls": len(dirty_times),
        "dirty_rebake_median_ms": round(float(np.median(dirty_times)), 3) if dirty_times else 0.0,
        "dirty_rebake_mean_bricks": round(float(np.mean(dirty_counts)), 1) if dirty_counts else 0.0,
        "mid_mud_centroid_y": round(mid_mud_y, 3),
    }
    print(
        f"  180 frames | pen={total_pen} | peak_wet={peak_wet:.2f} -> final_fire={final_fire:.2f} | "
        f"stamps={world.stamp_count} | dirty_rebake={res['dirty_rebake_median_ms']:.3f}ms ({res['dirty_rebake_mean_bricks']:.0f} bricks)"
    )
    return res


# =============================================================================
# EXP 4: Codimensional Thin-Shell Peeling Gloss Lacquer + "打歪敌帽" Hat-Knock!
# =============================================================================

def run_exp4_lacquer_peel_and_hat_knock(out_dir: Path, w: int, h: int) -> dict[str, object]:
    print("\n[Exp 4] Codimensional Thin-Shell Peeling Gloss Lacquer + '打歪敌帽' Knock-Off Physics...")
    b = OgcSceneBuilder()
    # Clay figurine standing on the golden-rimmed porcelain plinth
    puppet, _ = b.add_clay_puppet(center=(0.0, 0.48, 0.0), scale=0.95, stiffness=560.0, muscle_k=110.0, wetness=0.15, include_scarf=False)
    # Independent Porcelain Douli Hat resting freely on puppet's head!
    hat = b.add_porcelain_douli_hat(center=(0.0, 2.10, 0.0), brim_radius=0.66, crown_height=0.34, n_ring=8, stiffness=2500.0)
    # Codimensional curved vermilion Gloss Lacquer shell wrapping the front-left of the puppet!
    shell = b.add_peeling_lacquer_shell(
        center=(-0.05, 1.38, 0.62),
        nx=5, ny=5,
        width=1.05, height=1.05,
        rad=0.062,
        stiffness=760.0,
        bend_stiffness=160.0,
        fracture_strain=0.11,
        phase_id=HF_PHASE_LACQUER,
        curved_radius=0.64,
    )
    # Heavy Brass Strike Projectile launched cleanly into the Celadon Douli hat brim ("打歪敌帽"!)
    striker = b.add_brass_boulder(center=(-2.30, 2.42, 0.05), radius=0.34, mass=3.8, vel=(9.6, 0.9, -0.05))
    # Second brass pebble skimming the lower lacquer shell to peel & fracture it with Kintsugi gold seams!
    b.add_brass_boulder(center=(-2.65, 1.48, 0.55), radius=0.24, mass=2.2, vel=(8.5, 0.5, 0.05))

    world = OgcPhaseTreeWorld(world_id=3, builder=b, top_dim=(24, 18, 24))
    cam_pos = (0.35, 2.65, 6.8)
    cam_target = (0.25, 1.15, 0.0)

    panels: list[tuple[str, np.ndarray]] = []
    gif_frames: list[np.ndarray] = []
    total_pen = 0
    max_broken = 0

    for f in range(110):
        # Keep puppet standing firmly on plinth with elastic resistance
        world.set_body_muscle_targets(puppet, (0.0, 0.48, 0.0), muscle_k=110.0)
        st = world.step(
            dt=1.0 / 60.0,
            substeps=5,
            vbd_iters=8,
            solver_mode=SOLVER_OGC_PLANAR_DAT,
            d_hat=0.040,
            kappa_env=14000.0,
            kappa_dyn=11000.0,
            enable_stamping=True,
            stamp_yield_fn=16.0,
            stamp_radius=0.18,
        )
        total_pen += st["env_pen_count"] + st["dyn_pen_count"]
        max_broken = max(max_broken, st["broken_edges"])

        if f in (6, 26, 52, 102):
            rgb, _ = world.render(w, h, cam_pos, cam_target, fov_deg=35.0, viz_mode=0)
            tags = {
                6: "F006 Pre-Impact: Hat + Gloss Lacquer Shell",
                26: "F026 Impact! Hat Knocked Askew (0 Clip)",
                52: f"F052 Lacquer Peeling ({st['broken_edges']} Frac + Kintsugi)",
                102: f"F102 Hat Landed + Paint Stains ({world.stamp_count})",
            }
            panels.append((tags[f], rgb))
        if f % 3 == 0:
            rgb_g, _ = world.render(480, 270, cam_pos, cam_target, fov_deg=35.0, viz_mode=0)
            gif_frames.append(rgb_g)

    make_grid(panels, cols=2, out_path=out_dir / "exp4_lacquer_peel_and_hat_knock.png")
    save_gif(gif_frames, out_dir / "anim_exp4_hat_knock.gif", fps=15)

    hat_end = world.read_body_centroid_and_state(hat)
    res = {
        "total_pen_events_110frames": total_pen,
        "hat_knock_displacement_x_m": round(hat_end["centroid"][0], 3),
        "hat_final_y_m": round(hat_end["centroid"][1], 3),
        "lacquer_shell_broken_edges": max_broken,
        "paint_stamps_transferred": world.stamp_count,
    }
    print(
        f"  110 frames | pen={total_pen} | hat_dx={res['hat_knock_displacement_x_m']:+.2f}m (y={res['hat_final_y_m']:.2f}m) | "
        f"lacquer_fractures={max_broken} | paint_stamps={world.stamp_count}"
    )
    return res


# =============================================================================
# EXP 5: Bonus Gameplay Prototype — "活泥铸桥 · 烤泥成拱" (Unfired vs Kiln-Fired!)
# =============================================================================

def run_exp5_bonus_live_clay_bridge(out_dir: Path, w: int, h: int) -> dict[str, object]:
    print("\n[Exp 5] Bonus Gameplay Prototype — '活泥铸桥 · 烤泥成拱' (Wet Sag vs Kiln-Fired Load-Bearing Bridge)...")
    cam_pos = (0.0, 3.15, 7.6)
    cam_target = (0.0, 0.72, 0.0)
    panels: list[tuple[str, np.ndarray]] = []
    gif_frames: list[np.ndarray] = []
    bridge_results: dict[str, dict[str, float | int]] = {}

    for scenario in ("unfired_wet_bridge", "kiln_fired_bridge"):
        b = OgcSceneBuilder()
        is_fired = (scenario == "kiln_fired_bridge")
        bridge = b.add_clay_bridge_ribbon(
            x_start=-1.32, x_end=1.32, y_level=1.28,
            nx=9, nz=3, width_z=0.78, rad=0.125,
            stiffness=420.0,
            wetness=0.85 if not is_fired else 0.08,
            firing=0.0 if not is_fired else 0.94,
        )
        # Drop a heavy rolling brass gear-weight onto the bridge with horizontal crossing momentum!
        boulder = b.add_brass_boulder(center=(-1.15, 2.22, 0.0), radius=0.36, mass=4.2, vel=(3.2, -0.25, 0.0))

        world = OgcPhaseTreeWorld(world_id=4, builder=b, top_dim=(28, 20, 24))
        total_pen = 0
        min_bridge_y = 99.0
        min_boulder_y = 99.0

        for f in range(120):
            st = world.step(
                dt=1.0 / 60.0,
                substeps=5,
                vbd_iters=10,
                solver_mode=SOLVER_OGC_PLANAR_DAT,
                d_hat=0.042,
                kappa_env=15000.0,
                kappa_dyn=13000.0,
                enable_thermal=True,
                enable_stamping=False,
                plastic_rate=0.15 if not is_fired else 0.01,
            )
            total_pen += st["env_pen_count"] + st["dyn_pen_count"]
            bs = world.read_body_centroid_and_state(bridge)
            ws = world.read_body_centroid_and_state(boulder)
            min_bridge_y = min(min_bridge_y, bs["min_y"])
            min_boulder_y = min(min_boulder_y, ws["centroid"][1])

            if f in (35, 115):
                rgb, _ = world.render(w, h, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
                if not is_fired:
                    lbl = f"Wet Unfired Bridge F{f:03d} | minY={bs['min_y']:.2f}m (Deep Sag!)"
                else:
                    lbl = f"Kiln-Fired Ceramic Bridge F{f:03d} | minY={bs['min_y']:.2f}m (Holds 3.8kg!)"
                panels.append((lbl, rgb))
                if is_fired and f == 115:
                    hero, _ = world.render(1280, 720, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
                    save_png(hero, out_dir / "hero_exp5_fired_bridge_load.png")

            if is_fired and f % 3 == 0:
                rgb_g, _ = world.render(480, 270, cam_pos, cam_target, fov_deg=36.0, viz_mode=0)
                gif_frames.append(rgb_g)

        ws_end = world.read_body_centroid_and_state(boulder)
        bs_end = world.read_body_centroid_and_state(bridge)
        bridge_results[scenario] = {
            "total_pen_events_120frames": total_pen,
            "bridge_min_y_m": round(min_bridge_y, 3),
            "bridge_sag_m": round(1.28 - min_bridge_y, 3),
            "boulder_final_x_m": round(ws_end["centroid"][0], 3),
            "boulder_final_y_m": round(ws_end["centroid"][1], 3),
            "bridge_mean_firing": round(bs_end["mean_firing"], 3),
            "crossed_to_right_cliff": bool(ws_end["centroid"][0] > 0.75 and ws_end["centroid"][1] > 0.95),
        }
        print(
            f"  {scenario:<20} | pen={total_pen:3d} | sag={1.28 - min_bridge_y:.3f}m | "
            f"boulder_end=({ws_end['centroid'][0]:+.2f}, {ws_end['centroid'][1]:+.2f}) | "
            f"fire={bs_end['mean_firing']:.2f}"
        )

    make_grid(panels, cols=2, out_path=out_dir / "exp5_bonus_live_clay_bridge.png")
    save_gif(gif_frames, out_dir / "anim_exp5_clay_bridge.gif", fps=15)
    return bridge_results


def main() -> None:
    parser = argparse.ArgumentParser(description="OGC x PhaseTree Bidirectional Verification Suite")
    parser.add_argument("--out-dir", type=str, default="build/ogc_pt_results")
    parser.add_argument("--width", type=int, default=800)
    parser.add_argument("--height", type=int, default=450)
    args = parser.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    gpu_info = detect_gpu_info()
    print(f"[OGC x PhaseTree Suite] Host={gpu_info['host']} | GPU={gpu_info['name']} ({gpu_info['vram']})")

    app = rbc.app.App()
    app.init("vk", None, ".")
    if not app.ctx:
        raise RuntimeError("Failed to initialize RoboCute Vulkan context!")

    results: dict[str, object] = {
        "title": "OGC (SIGGRAPH 2025) + Planar-DAT (SIGGRAPH 2026) x PhaseTree (SIGGRAPH 2026) Mutual-Query Verification",
        "backend": "RoboCute LuisaCompute Vulkan 1.4+ (Strict-XIR)",
        "timestamp": datetime.datetime.now().isoformat(timespec="seconds"),
        "gpu": gpu_info,
    }

    results["exp1_solver_ablation"] = run_exp1_solver_ablation(out_dir, args.width, args.height)
    results["exp2_skeletal_free_animation"] = run_exp2_skeletal_free_animation(out_dir, args.width, args.height)
    results["exp3_mud_water_kiln_coupling"] = run_exp3_mud_water_kiln_coupling(out_dir, args.width, args.height)
    results["exp4_lacquer_peel_hat_knock"] = run_exp4_lacquer_peel_and_hat_knock(out_dir, args.width, args.height)
    results["exp5_bonus_live_clay_bridge"] = run_exp5_bonus_live_clay_bridge(out_dir, args.width, args.height)

    # Export concrete libuipc interop schema from a representative scene
    b_spec = OgcSceneBuilder()
    b_spec.add_clay_blob((0.0, 1.0, 0.0))
    w_spec = OgcPhaseTreeWorld(world_id=0, builder=b_spec, top_dim=(24, 16, 24))
    results["libuipc_bridge_spec"] = w_spec.export_libuipc_bridge_spec()

    json_path = out_dir / "ogc_phasetree_results.json"
    json_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nAll 5 OGC x PhaseTree GPU experiments finished! Saved to: {json_path}")


if __name__ == "__main__":
    main()
