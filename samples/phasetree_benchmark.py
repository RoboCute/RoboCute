"""The PhaseTree (SIGGRAPH 2026) — Full Reproduction, Verification & Optimization Suite.

Runs 6 GPU Vulkan 1.4+ experiments on RoboCute:
  1. Mathematical Invariant Verification (2,097,152 3D lattice points x 5 scenes)
  2. Official Paper Parity Renders (Fig. 11/13/18/22/25) & Table 1 Monolithic vs Multiphase
  3. Optimization 1 Ablation: Enhanced Over-Relaxation Multiphase Sphere Tracing + Heatmaps
  4. Optimization 2 & 3: HatFactory 8-Phase Diorama (Distance-Driven Shading + Sparse Top-2 PhaseBrick + Dirty Brush)
  5. Beating Paper Fig. 20: Primitive & Phase-Count Scaling (Analytic vs O(1) Sparse PhaseBrick)
  6. Optimization 4: Data-Driven Python-to-GPU PhaseTree Bytecode VM + Bytecode-to-PhaseBrick Bake

Usage:
    uv run python samples/phasetree_benchmark.py --out-dir <dir>
    uv run python samples/phasetree_benchmark.py --res 1080p --out-dir build/phasetree_2060s
"""

from __future__ import annotations

import argparse
import datetime
import json
import math
import platform
import subprocess
import time
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

import robocute as rbc
import robocute.rbc_ext.luisa as lc
from robocute.phasetree import SparsePhaseBrickGrid, build_hatfactory_bytecode_totem


def readback_rgb(img: lc.Image2D, width: int, height: int) -> np.ndarray:
    arr = np.empty((height, width, 4), dtype=np.float32)
    img.copy_to(arr)
    return np.clip(arr[:, :, :3], 0.0, 1.0)


def save_rgb(rgb: np.ndarray, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    u8 = np.clip(rgb * 255.0 + 0.5, 0.0, 255.0).astype(np.uint8)
    Image.fromarray(u8, mode="RGB").save(path)


def make_labeled_grid(
    panels: list[tuple[str, np.ndarray]],
    cols: int,
    out_path: Path,
    pad: int = 8,
    header_h: int = 28,
) -> None:
    """Compose labeled side-by-side comparison grids for visual inspection & report."""
    h, w, _ = panels[0][1].shape
    rows = math.ceil(len(panels) / cols)
    canvas_w = cols * w + (cols + 1) * pad
    canvas_h = rows * (h + header_h) + (rows + 1) * pad
    canvas = Image.new("RGB", (canvas_w, canvas_h), (24, 24, 28))
    draw = ImageDraw.Draw(canvas)

    for idx, (label, rgb) in enumerate(panels):
        r = idx // cols
        c = idx % cols
        x0 = pad + c * (w + pad)
        y0 = pad + r * (h + header_h + pad)
        draw.rectangle([x0, y0, x0 + w, y0 + header_h], fill=(38, 40, 48))
        draw.text((x0 + 8, y0 + 7), label, fill=(235, 240, 248))
        u8 = np.clip(rgb * 255.0 + 0.5, 0.0, 255.0).astype(np.uint8)
        canvas.paste(Image.fromarray(u8, mode="RGB"), (x0, y0 + header_h))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out_path)


def compute_psnr_mae(img_a: np.ndarray, img_b: np.ndarray) -> tuple[float, float]:
    diff = img_a.astype(np.float64) - img_b.astype(np.float64)
    mae = float(np.mean(np.abs(diff)))
    mse = float(np.mean(diff * diff))
    psnr = 99.0 if mse < 1e-12 else float(10.0 * math.log10(1.0 / mse))
    return psnr, mae


def decode_step_stats(stats_buf: lc.Buffer, width: int, height: int) -> dict[str, float]:
    raw = np.empty(width * height, dtype=np.uint32)
    stats_buf.copy_to(raw)
    steps = (raw & 0xFFFF).astype(np.float64)
    phases = (raw >> 16) & 0xFF
    hit_mask = phases != 255
    hit_steps = steps[hit_mask] if np.any(hit_mask) else steps
    return {
        "mean_steps_all": float(np.mean(steps)),
        "p95_steps_all": float(np.percentile(steps, 95)),
        "p99_steps_all": float(np.percentile(steps, 99)),
        "max_steps": float(np.max(steps)),
        "mean_steps_hit": float(np.mean(hit_steps)),
        "hit_coverage_pct": float(100.0 * np.mean(hit_mask)),
    }


def time_gpu_dispatch(fn, warmup: int = 4, iters: int = 20) -> dict[str, float]:
    """Measure synchronized per-dispatch GPU latency (ms), syncing every warmup to avoid WDDM TDR."""
    for _ in range(warmup):
        fn()
        lc.synchronize()

    samples_ms: list[float] = []
    for _ in range(iters):
        t0 = time.perf_counter()
        fn()
        lc.synchronize()
        t1 = time.perf_counter()
        samples_ms.append((t1 - t0) * 1000.0)

    arr = np.array(samples_ms, dtype=np.float64)
    med = float(np.median(arr))
    return {
        "mean_ms": float(np.mean(arr)),
        "p50_ms": med,
        "p95_ms": float(np.percentile(arr, 95)),
        "p99_ms": float(np.percentile(arr, 99)),
        "fps_p50": float(1000.0 / max(med, 1e-6)),
    }


def detect_gpu_info() -> dict[str, str]:
    """Query local GPU name, VRAM, and driver via nvidia-smi when available."""
    info = {"host": platform.node(), "name": "unknown", "vram": "unknown", "driver": "unknown"}
    try:
        out = subprocess.check_output(
            ["nvidia-smi", "--query-gpu=name,memory.total,driver_version", "--format=csv,noheader"],
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=5,
        ).strip()
        if out:
            first_line = out.splitlines()[0]
            parts = [p.strip() for p in first_line.split(",")]
            if len(parts) >= 3:
                info["name"], info["vram"], info["driver"] = parts[0], parts[1], parts[2]
    except Exception:
        pass
    return info


def main() -> None:
    parser = argparse.ArgumentParser(description="PhaseTree (SIGGRAPH 2026) RoboCute Benchmark Suite")
    parser.add_argument(
        "--out-dir",
        type=str,
        default="build/phasetree_results",
        help="Directory for rendered PNGs and benchmark_results.json",
    )
    parser.add_argument(
        "--res",
        choices=["1080p", "1440p"],
        default="1440p",
        help="Primary benchmark resolution for Exp 3/5/6 (use 1080p on RTX 2060S/3060-class GPUs)",
    )
    parser.add_argument("--iters", type=int, default=20, help="Timed GPU iterations per benchmark")
    args = parser.parse_args()

    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    gpu_info = detect_gpu_info()
    print(
        f"[PhaseTree Benchmark] Host={gpu_info['host']} | GPU={gpu_info['name']} "
        f"({gpu_info['vram']}, driver {gpu_info['driver']}) | primary_res={args.res}, iters={args.iters}"
    )

    app = rbc.app.App()
    app.init("vk", None, ".")
    if not app.ctx:
        raise RuntimeError("Failed to initialize RoboCute Vulkan context!")

    sh_analytic = lc.Shader("phasetree/render_analytic.bin")
    sh_verify = lc.Shader("phasetree/verify_invariants.bin")
    sh_bytecode = lc.Shader("phasetree/render_bytecode.bin")

    res_tag = args.res
    results: dict[str, object] = {
        "paper": "The PhaseTree: Multiphase Signed Distance Fields (Galin et al., ACM TOG / SIGGRAPH 2026)",
        "backend": "RoboCute LuisaCompute Vulkan 1.4+ (Strict-XIR)",
        "timestamp": datetime.datetime.now().isoformat(timespec="seconds"),
        "gpu": gpu_info,
        "primary_res": res_tag,
    }

    # =========================================================================
    # EXPERIMENT 1: Mathematical Invariant Verification (128^3 = 2,097,152 pts)
    # =========================================================================
    print("\n[Exp 1] GPU Mathematical Invariant Verification (128^3 = 2,097,152 samples/scene)...")
    diag_buf = lc.Buffer(8, lc.uint)
    inv_cases = [
        ("hourglass_cutaway", 0, (1.0, 0.0, 0.0, 0.0), (-6.5, -3.0, -6.5), (6.5, 13.5, 6.5)),
        ("entremet_smooth_layered", 1, (0.0, 0.0, 0.0, 0.0), (-4.0, -0.5, -4.0), (4.0, 4.0, 4.0)),
        ("contact_smooth_change", 1, (1.0, 0.5, 0.0, 0.0), (-5.0, -3.5, -4.0), (5.0, 4.5, 4.0)),
        ("non_manifold_interface", 1, (2.0, 1.0, 0.0, 0.0), (-4.0, -4.0, -4.0), (4.0, 4.0, 4.0)),
        ("hatfactory_8phase_diorama", 2, (0.55, 0.0, 0.0, 0.0), (-5.2, -1.6, -5.2), (5.2, 5.2, 5.2)),
    ]
    exp1: dict[str, dict[str, float | int]] = {}
    for name, sid, params, bmin, bmax in inv_cases:
        diag_buf.copy_from(np.zeros(8, dtype=np.uint32))
        lc.synchronize()
        sh_verify(
            diag_buf,
            lc.uint3(128, 128, 128),
            lc.float3(*bmin),
            lc.float3(*bmax),
            int(sid),
            lc.float4(*params),
            dispatch_size=(128, 128, 128),
        )
        lc.synchronize()
        d = np.empty(8, dtype=np.uint32)
        diag_buf.copy_to(d)
        iface = int(d[4])
        mean_neg_ndotn = (float(d[6]) / (1000.0 * iface)) if iface > 0 else 1.0
        entry = {
            "total_samples": int(d[0]),
            "neg_phase_violations": int(d[1]),
            "lipschitz_violations": int(d[2]),
            "max_grad_norm": float(d[3]) / 10000.0,
            "interface_samples": iface,
            "normal_mismatch_count": int(d[5]),
            "mean_neg_ni_dot_nj": round(mean_neg_ndotn, 5),
            "active_surface_voxels": int(d[7]),
        }
        exp1[name] = entry
        print(
            f"  {name:26s}: neg_viol={entry['neg_phase_violations']}, "
            f"lip_viol={entry['lipschitz_violations']} (max|grad|={entry['max_grad_norm']:.3f}), "
            f"iface={iface}, mean(-n_i.n_j)={mean_neg_ndotn:.4f}"
        )
    results["exp1_invariants"] = exp1

    # Reusable image + stats buffers for 960x540 visual renders & 1920x1080 / 2560x1440 benchmarks
    W_VIS, H_VIS = 960, 540
    img_vis = lc.Image2D.empty(W_VIS, H_VIS, 4, float)
    stats_vis = lc.Buffer(W_VIS * H_VIS, lc.uint)

    W_1080, H_1080 = 1920, 1080
    img_1080 = lc.Image2D.empty(W_1080, H_1080, 4, float)
    stats_1080 = lc.Buffer(W_1080 * H_1080, lc.uint)

    W_1440, H_1440 = 2560, 1440
    img_1440 = lc.Image2D.empty(W_1440, H_1440, 4, float)
    stats_1440 = lc.Buffer(W_1440 * H_1440, lc.uint)

    if res_tag == "1080p":
        W_PRIM, H_PRIM, img_prim, stats_prim = W_1080, H_1080, img_1080, stats_1080
    else:
        W_PRIM, H_PRIM, img_prim, stats_prim = W_1440, H_1440, img_1440, stats_1440

    # =========================================================================
    # EXPERIMENT 2: Official Paper Parity Renders & Table 1 Overhead Comparison
    # =========================================================================
    print("\n[Exp 2] Paper Parity Renders (Fig. 11/13/18/22/25) & Table 1 Monolithic vs Multiphase...")

    def render_vis(
        sid: int,
        cam_pos: tuple[float, float, float],
        cam_ta: tuple[float, float, float],
        scene_params: tuple[float, float, float, float],
        trace_mode: int = 1,
        shading_mode: int = 1,
        flags: int = 3,
        focal: float = 2.6,
        omega: float = 1.45,
        eps: float = 0.0015,
    ) -> tuple[np.ndarray, dict[str, float]]:
        sh_analytic(
            img_vis,
            stats_vis,
            lc.float3(*cam_pos),
            lc.float3(*cam_ta),
            lc.float4(*scene_params),
            lc.uint4(sid, trace_mode, shading_mode, flags),
            lc.float4(focal, 80.0, omega, eps),
            dispatch_size=(W_VIS, H_VIS),
        )
        lc.synchronize()
        return readback_rgb(img_vis, W_VIS, H_VIS), decode_step_stats(stats_vis, W_VIS, H_VIS)

    # 2a. Official Hourglass (Fig. 18 cutaway debug + PBR, Fig. 22 intact refractive glass!)
    # Camera in (-X, +Z) looks straight INTO the quarter cutaway!
    hg_cam = (-15.5, 11.2, 16.5)
    hg_ta = (0.0, 4.8, 0.0)
    rgb_hg_dbg, _ = render_vis(0, hg_cam, hg_ta, (1.0, 0.0, 0.0, 0.0), trace_mode=0, shading_mode=0, flags=0, focal=2.8)
    rgb_hg_cut, _ = render_vis(0, hg_cam, hg_ta, (1.0, 0.0, 0.0, 0.0), trace_mode=1, shading_mode=1, flags=1, focal=2.8)
    rgb_hg_glass, _ = render_vis(0, (-15.0, 10.5, 16.0), hg_ta, (0.0, 0.0, 0.0, 0.0), trace_mode=1, shading_mode=1, flags=3, focal=2.8)
    rgb_entremet, _ = render_vis(1, (6.0, 4.6, 6.2), (0.0, 1.1, 0.0), (0.0, 0.0, 0.0, 0.0), trace_mode=1, shading_mode=1, flags=1, focal=2.5)
    rgb_contact, _ = render_vis(1, (5.8, 3.6, 8.2), (0.0, 0.2, 0.0), (1.0, 0.55, 0.0, 0.0), trace_mode=1, shading_mode=1, flags=0, focal=2.4)
    rgb_iface, _ = render_vis(1, (6.2, 4.2, 6.2), (0.0, 0.0, 0.0), (2.0, 1.0, 0.0, 0.0), trace_mode=1, shading_mode=1, flags=0, focal=2.5)

    save_rgb(rgb_hg_glass, out_dir / "fig22_hourglass_refraction.png")
    make_labeled_grid(
        [
            ("Hourglass Cutaway (Paper Debug Parity)", rgb_hg_dbg),
            ("Hourglass Cutaway (Multiphase PBR, Fig. 18)", rgb_hg_cut),
            ("Hourglass Refractive Glass (Fig. 22, Sec 7.3)", rgb_hg_glass),
            ("Entremet SmoothLayered (Fig. 13, Sec 4.5)", rgb_entremet),
            ("ContactSmooth + Localized Change (Fig. 11/16)", rgb_contact),
            ("Non-Manifold 4-Phase Interfaces (Fig. 25, Sec 7.4)", rgb_iface),
        ],
        cols=3,
        out_path=out_dir / "exp2_paper_parity_gallery.png",
    )

    # 2b. Replicate Paper Table 1: Monolithic vs Multiphase at 1080p & 1440p (pure opaque naive tracing)
    table1 = {}
    for res_name, (W, H, img, sbuf) in [
        ("1080p", (W_1080, H_1080, img_1080, stats_1080)),
        ("1440p", (W_1440, H_1440, img_1440, stats_1440)),
    ]:
        t1_res = {}
        for label, sid, cam, ta, params, focal in [
            ("Hourglass_4Phase", 0, hg_cam, hg_ta, (1.0, 0.0, 0.0, 0.0), 3.0),
            ("HatFactory_8Phase", 2, (7.8, 6.4, 8.6), (0.1, 1.35, 0.2), (0.55, 0.0, 0.0, 0.0), 2.55),
        ]:
            mono_t = time_gpu_dispatch(
                lambda: sh_analytic(
                    img, sbuf, lc.float3(*cam), lc.float3(*ta), lc.float4(*params),
                    lc.uint4(sid, 2, 3, 0), lc.float4(focal, 60.0, 1.0, 0.0015), dispatch_size=(W, H)
                ),
                iters=args.iters,
            )
            multi_t = time_gpu_dispatch(
                lambda: sh_analytic(
                    img, sbuf, lc.float3(*cam), lc.float3(*ta), lc.float4(*params),
                    lc.uint4(sid, 0, 3, 0), lc.float4(focal, 60.0, 1.0, 0.0015), dispatch_size=(W, H)
                ),
                iters=args.iters,
            )
            overhead_pct = 100.0 * (multi_t["p50_ms"] - mono_t["p50_ms"]) / max(mono_t["p50_ms"], 1e-6)
            t1_res[label] = {
                "monolithic_p50_ms": round(mono_t["p50_ms"], 3),
                "multiphase_p50_ms": round(multi_t["p50_ms"], 3),
                "overhead_pct": round(overhead_pct, 1),
            }
            print(
                f"  Table1 [{res_name}] {label:18s}: mono={mono_t['p50_ms']:.3f}ms, "
                f"multi={multi_t['p50_ms']:.3f}ms ({overhead_pct:+.1f}%)"
            )
        table1[res_name] = t1_res
    results["exp2_table1_parity"] = table1

    # =========================================================================
    # EXPERIMENT 3: Opt 1 — Naive vs Enhanced Over-Relaxation Multiphase Tracing
    # =========================================================================
    print(f"\n[Exp 3] Opt 1 Ablation ({res_tag}): Enhanced Over-Relaxation Multiphase Sphere Tracing...")
    hf_cam = (7.6, 6.2, 8.4)
    hf_ta = (0.1, 1.35, 0.2)
    hf_params = (0.55, 0.0, 0.0, 0.0)

    # Exact naive reference (omega=1.0)
    rgb_ref_hf, st_ref_hf = render_vis(2, hf_cam, hf_ta, hf_params, trace_mode=0, shading_mode=1, flags=3, focal=2.55, omega=1.0)
    rgb_hm_naive, _ = render_vis(2, hf_cam, hf_ta, hf_params, trace_mode=0, shading_mode=2, flags=3, focal=2.55, omega=1.0)

    exp3 = []
    rgb_hm_relax = None
    for omega in [1.0, 1.2, 1.4, 1.55, 1.7]:
        tmode = 0 if omega <= 1.01 else 1
        rgb_w, st_w = render_vis(2, hf_cam, hf_ta, hf_params, trace_mode=tmode, shading_mode=1, flags=3, focal=2.55, omega=omega)
        psnr, mae = compute_psnr_mae(rgb_w, rgb_ref_hf)
        t_prim = time_gpu_dispatch(
            lambda tmode=tmode, omega=omega: sh_analytic(
                img_prim, stats_prim, lc.float3(*hf_cam), lc.float3(*hf_ta), lc.float4(*hf_params),
                lc.uint4(2, tmode, 1, 3), lc.float4(2.55, 60.0, omega, 0.0015), dispatch_size=(W_PRIM, H_PRIM)
            ),
            iters=args.iters,
        )
        if abs(omega - 1.55) < 1e-3:
            rgb_hm_relax, _ = render_vis(2, hf_cam, hf_ta, hf_params, trace_mode=1, shading_mode=2, flags=3, focal=2.55, omega=omega)
        rec = {
            "resolution": res_tag,
            "omega": omega,
            "mode": "naive" if tmode == 0 else "over_relax_cone",
            "p50_ms": round(t_prim["p50_ms"], 3),
            "p95_ms": round(t_prim["p95_ms"], 3),
            "fps": round(t_prim["fps_p50"], 1),
            "mean_steps": round(st_w["mean_steps_all"], 2),
            "p95_steps": round(st_w["p95_steps_all"], 1),
            "psnr_vs_naive_db": round(psnr, 2),
            "mae": round(mae, 5),
        }
        exp3.append(rec)
        print(
            f"  omega={omega:.2f}: {res_tag}={rec['p50_ms']:.3f}ms ({rec['fps']:.0f} FPS), "
            f"steps mean={rec['mean_steps']:.1f} p95={rec['p95_steps']:.0f}, PSNR={rec['psnr_vs_naive_db']:.2f}dB"
        )
    results["exp3_over_relaxation_ablation"] = exp3

    # =========================================================================
    # EXPERIMENT 4: Opt 2 & 3 — HatFactory 8-Phase Diorama: Analytic vs Sparse PhaseBrick + Dirty Brush
    # =========================================================================
    print("\n[Exp 4] Opt 2 & 3: HatFactory 8-Phase Diorama — Sparse Top-2 PhaseBrick (256^3 & 384^3) + Dirty Brush...")
    hf_bmin = (-5.2, -1.6, -5.2)
    hf_bmax = (5.2, 5.2, 5.2)

    exp4_bricks: dict[str, dict] = {}
    rgb_pb_384 = None
    rgb_hm_pb_384 = None
    rgb_pb_384_brushed = None

    for grid_label, top_dim, max_b in [
        ("256x192x256", (32, 24, 32), 16384),
        ("384x256x384", (48, 32, 48), 32768),
    ]:
        grid = SparsePhaseBrickGrid(top_dim=top_dim, bmin=hf_bmin, bmax=hf_bmax, max_bricks=max_b)
        # Warmup Vulkan PSO once before measuring steady-state GPU build time
        grid.build(scene_id=2, scene_params=hf_params)
        build_info = grid.build(scene_id=2, scene_params=hf_params)

        # Visual render + quality comparison vs analytic ground truth (identical max_dist=80.0!)
        grid.render(img_vis, stats_vis, W_VIS, H_VIS, 2, hf_cam, hf_ta, shading_mode=1, flags=3, focal_len=2.55, max_dist=80.0, omega=1.45, base_eps=0.002)
        lc.synchronize()
        rgb_pb = readback_rgb(img_vis, W_VIS, H_VIS)
        st_pb = decode_step_stats(stats_vis, W_VIS, H_VIS)
        psnr_pb, mae_pb = compute_psnr_mae(rgb_pb, rgb_ref_hf)

        # 1080p & 1440p benchmarks
        t_1080 = time_gpu_dispatch(
            lambda g=grid: g.render(img_1080, stats_1080, W_1080, H_1080, 2, hf_cam, hf_ta, 1, 3, 2.55, 80.0, 1.45, 0.002),
            iters=args.iters,
        )
        t_1440 = time_gpu_dispatch(
            lambda g=grid: g.render(img_1440, stats_1440, W_1440, H_1440, 2, hf_cam, hf_ta, 1, 3, 2.55, 80.0, 1.45, 0.002),
            iters=args.iters,
        )

        # Dynamic live brush dirty-brick benchmark (kiln-bake Clay -> Kintsugi + Carve!)
        brush_params = (0.55, 1.0, -0.35, 1.0)
        dirty_times = []
        dirty_info = {}
        for step_i in range(10):
            bx = -0.75 + 0.12 * step_i
            bp = (0.55, 1.0, bx, 1.0)
            di = grid.update_dirty((bx, 1.35, 0.85), 0.78, scene_id=2, scene_params=bp)
            dirty_times.append(di["total_dirty_ms"])
            dirty_info = di

        if grid_label == "384x256x384":
            rgb_pb_384 = rgb_pb
            # Render heatmap (rebuild clean first so heatmap matches unbrushed scene)
            grid.build(scene_id=2, scene_params=hf_params)
            grid.render(img_vis, stats_vis, W_VIS, H_VIS, 2, hf_cam, hf_ta, shading_mode=2, flags=3, focal_len=2.55, max_dist=80.0, omega=1.45, base_eps=0.002)
            lc.synchronize()
            rgb_hm_pb_384 = readback_rgb(img_vis, W_VIS, H_VIS)
            # Apply dramatic live kiln-kintsugi carve brush & capture after-brush render!
            grid.update_dirty((-0.35, 1.35, 0.85), 0.80, scene_id=2, scene_params=brush_params)
            grid.render(img_vis, stats_vis, W_VIS, H_VIS, 2, hf_cam, hf_ta, shading_mode=1, flags=3, focal_len=2.55, max_dist=80.0, omega=1.45, base_eps=0.002)
            lc.synchronize()
            rgb_pb_384_brushed = readback_rgb(img_vis, W_VIS, H_VIS)

        rec = {
            **build_info,
            "p50_ms_1080p": round(t_1080["p50_ms"], 3),
            "fps_1080p": round(t_1080["fps_p50"], 1),
            "p50_ms_1440p": round(t_1440["p50_ms"], 3),
            "p95_ms_1440p": round(t_1440["p95_ms"], 3),
            "fps_1440p": round(t_1440["fps_p50"], 1),
            "mean_steps": round(st_pb["mean_steps_all"], 2),
            "p95_steps": round(st_pb["p95_steps_all"], 1),
            "psnr_vs_analytic_db": round(psnr_pb, 2),
            "mae_vs_analytic": round(mae_pb, 5),
            "dirty_brush_median_ms": round(float(np.median(dirty_times)), 3),
            "dirty_bricks_last": dirty_info["dirty_bricks"],
        }
        exp4_bricks[grid_label] = rec
        print(
            f"  PhaseBrick [{grid_label}]: alloc={rec['allocated_bricks']}/{rec['total_top_bricks']} "
            f"({rec['sparsity_pct']:.2f}%), VRAM={rec['sparse_vram_mb']:.2f}MB ({rec['compression_ratio']:.1f}x vs dense), "
            f"build={rec['total_build_ms']:.2f}ms, dirty={rec['dirty_brush_median_ms']:.3f}ms ({rec['dirty_bricks_last']} bricks), "
            f"1080p={rec['p50_ms_1080p']:.3f}ms ({rec['fps_1080p']:.0f} FPS), "
            f"1440p={rec['p50_ms_1440p']:.3f}ms ({rec['fps_1440p']:.0f} FPS), PSNR={rec['psnr_vs_analytic_db']:.2f}dB"
        )
    # Release Exp 4 atlas buffers before Exp 5 & Exp 6 to keep peak VRAM low on 8GB GPUs
    del grid

    # Ensure both 1080p and 1440p Analytic Naive & Over-Relaxed timings are recorded accurately
    if res_tag == "1080p":
        an_naive_1080_ms = exp3[0]["p50_ms"]
        an_relax_1080_ms = exp3[3]["p50_ms"]
        t_an_naive_1440 = time_gpu_dispatch(
            lambda: sh_analytic(
                img_1440, stats_1440, lc.float3(*hf_cam), lc.float3(*hf_ta), lc.float4(*hf_params),
                lc.uint4(2, 0, 1, 3), lc.float4(2.55, 60.0, 1.0, 0.0015), dispatch_size=(W_1440, H_1440)
            ),
            iters=args.iters,
        )
        t_an_relax_1440 = time_gpu_dispatch(
            lambda: sh_analytic(
                img_1440, stats_1440, lc.float3(*hf_cam), lc.float3(*hf_ta), lc.float4(*hf_params),
                lc.uint4(2, 1, 1, 3), lc.float4(2.55, 60.0, 1.55, 0.0015), dispatch_size=(W_1440, H_1440)
            ),
            iters=args.iters,
        )
        an_naive_1440_ms = round(t_an_naive_1440["p50_ms"], 3)
        an_relax_1440_ms = round(t_an_relax_1440["p50_ms"], 3)
    else:
        t_an_naive_1080 = time_gpu_dispatch(
            lambda: sh_analytic(
                img_1080, stats_1080, lc.float3(*hf_cam), lc.float3(*hf_ta), lc.float4(*hf_params),
                lc.uint4(2, 0, 1, 3), lc.float4(2.55, 60.0, 1.0, 0.0015), dispatch_size=(W_1080, H_1080)
            ),
            iters=args.iters,
        )
        t_an_relax_1080 = time_gpu_dispatch(
            lambda: sh_analytic(
                img_1080, stats_1080, lc.float3(*hf_cam), lc.float3(*hf_ta), lc.float4(*hf_params),
                lc.uint4(2, 1, 1, 3), lc.float4(2.55, 60.0, 1.55, 0.0015), dispatch_size=(W_1080, H_1080)
            ),
            iters=args.iters,
        )
        an_naive_1080_ms = round(t_an_naive_1080["p50_ms"], 3)
        an_relax_1080_ms = round(t_an_relax_1080["p50_ms"], 3)
        an_naive_1440_ms = exp3[0]["p50_ms"]
        an_relax_1440_ms = exp3[3]["p50_ms"]

    results["exp4_hatfactory_diorama"] = {
        "analytic_naive_1080p_ms": an_naive_1080_ms,
        "analytic_relax_1080p_ms": an_relax_1080_ms,
        "analytic_naive_1440p_ms": an_naive_1440_ms,
        "analytic_relax_1440p_ms": an_relax_1440_ms,
        "phasebrick": exp4_bricks,
    }

    # Save hero HatFactory render & Distance-Driven Shading ablation (Paper Sec 8 Future Work!)
    rgb_hf_no_dist, _ = render_vis(2, hf_cam, hf_ta, hf_params, trace_mode=1, shading_mode=1, flags=3 | 8, focal=2.55, omega=1.55)
    save_rgb(rgb_ref_hf, out_dir / "hero_hatfactory_8phase_analytic.png")
    save_rgb(rgb_pb_384, out_dir / "hero_hatfactory_8phase_phasebrick384.png")
    make_labeled_grid(
        [
            ("Standard Shading (Distance-Driven OFF)", rgb_hf_no_dist),
            ("Distance-Driven Cross-Phase Shading ON (Paper Sec 8)", rgb_ref_hf),
        ],
        cols=2,
        out_path=out_dir / "exp4_distance_driven_shading_ablation.png",
    )
    pb384_prim_ms = exp4_bricks["384x256x384"][f"p50_ms_{res_tag}"]
    make_labeled_grid(
        [
            (f"Analytic Naive ({res_tag} {exp3[0]['p50_ms']:.2f}ms, {exp3[0]['mean_steps']:.1f} steps)", rgb_ref_hf),
            (f"Sparse PhaseBrick 384^3 ({res_tag} {pb384_prim_ms:.2f}ms, PSNR {exp4_bricks['384x256x384']['psnr_vs_analytic_db']:.1f}dB)", rgb_pb_384),
            (f"Live Dirty-Brick Brush ({exp4_bricks['384x256x384']['dirty_brush_median_ms']:.2f}ms rebuild)", rgb_pb_384_brushed),
            ("Step Heatmap: Analytic Naive (omega=1.0)", rgb_hm_naive),
            ("Step Heatmap: Enhanced Over-Relax (omega=1.55)", rgb_hm_relax),
            ("Step Heatmap: Sparse Top-2 PhaseBrick (Coarse Skip)", rgb_hm_pb_384),
        ],
        cols=3,
        out_path=out_dir / "exp4_hatfactory_comparison.png",
    )

    # =========================================================================
    # EXPERIMENT 5: Beating Paper Fig. 20 — Complexity & Phase-Count Scaling
    # =========================================================================
    print(f"\n[Exp 5] Complexity Scaling ({res_tag}, Paper Fig. 20): Analytic O(M*N) vs Sparse PhaseBrick O(1)...")
    sc_cam = (8.8, 5.2, 8.8)
    sc_ta = (0.0, 1.0, 0.0)
    sc_bmin = (-4.8, -3.8, -4.8)
    sc_bmax = (4.8, 5.8, 4.8)

    grid_sc = SparsePhaseBrickGrid(top_dim=(32, 32, 32), bmin=sc_bmin, bmax=sc_bmax, max_bricks=20000)
    exp5 = []
    rgb_sc_128_an = None
    rgb_sc_128_pb = None
    # Scale M up to 128 primitives (safe against WDDM 2s TDR even on mid-tier GPUs)
    for n_prims in [16, 48, 96, 128]:
        for n_phases in [4, 8]:
            sparams = (float(n_prims), float(n_phases), 0.0, 0.0)
            t_an_n = time_gpu_dispatch(
                lambda sp=sparams: sh_analytic(
                    img_prim, stats_prim, lc.float3(*sc_cam), lc.float3(*sc_ta), lc.float4(*sp),
                    lc.uint4(3, 0, 1, 0), lc.float4(2.6, 50.0, 1.0, 0.002), dispatch_size=(W_PRIM, H_PRIM)
                ),
                warmup=2,
                iters=6,
            )
            t_an_r = time_gpu_dispatch(
                lambda sp=sparams: sh_analytic(
                    img_prim, stats_prim, lc.float3(*sc_cam), lc.float3(*sc_ta), lc.float4(*sp),
                    lc.uint4(3, 1, 1, 0), lc.float4(2.6, 50.0, 1.55, 0.002), dispatch_size=(W_PRIM, H_PRIM)
                ),
                warmup=2,
                iters=6,
            )
            binfo = grid_sc.build(scene_id=3, scene_params=sparams)
            t_pb = time_gpu_dispatch(
                lambda: grid_sc.render(img_prim, stats_prim, W_PRIM, H_PRIM, 3, sc_cam, sc_ta, 1, 0, 2.6, 50.0, 1.45, 0.002),
                warmup=3,
                iters=12,
            )
            speedup_vs_naive = t_an_n["p50_ms"] / max(t_pb["p50_ms"], 1e-6)
            speedup_vs_relax = t_an_r["p50_ms"] / max(t_pb["p50_ms"], 1e-6)

            if n_prims == 128 and n_phases == 8:
                rgb_sc_128_an, _ = render_vis(3, sc_cam, sc_ta, sparams, trace_mode=1, shading_mode=1, flags=0, focal=2.6, omega=1.55)
                grid_sc.render(img_vis, stats_vis, W_VIS, H_VIS, 3, sc_cam, sc_ta, 1, 0, 2.6, 50.0, 1.45, 0.002)
                lc.synchronize()
                rgb_sc_128_pb = readback_rgb(img_vis, W_VIS, H_VIS)

            row = {
                "resolution": res_tag,
                "num_primitives": n_prims,
                "num_phases": n_phases,
                "analytic_naive_ms": round(t_an_n["p50_ms"], 3),
                "analytic_relax_ms": round(t_an_r["p50_ms"], 3),
                "phasebrick_ms": round(t_pb["p50_ms"], 3),
                "phasebrick_fps": round(t_pb["fps_p50"], 1),
                "speedup_vs_naive": round(speedup_vs_naive, 2),
                "speedup_vs_relax": round(speedup_vs_relax, 2),
                "bake_ms": round(binfo["total_build_ms"], 2),
                "allocated_bricks": binfo["allocated_bricks"],
            }
            exp5.append(row)
            print(
                f"  M={n_prims:3d}, P={n_phases}: naive={row['analytic_naive_ms']:6.2f}ms, "
                f"relax={row['analytic_relax_ms']:6.2f}ms, "
                f"PhaseBrick={row['phasebrick_ms']:5.2f}ms "
                f"({row['speedup_vs_naive']:5.1f}x vs naive, {row['speedup_vs_relax']:4.1f}x vs relax)"
            )
    del grid_sc
    results["exp5_complexity_scaling"] = exp5

    # =========================================================================
    # EXPERIMENT 6: Opt 4 — Data-Driven Python-to-GPU PhaseTree Bytecode VM
    # =========================================================================
    print(f"\n[Exp 6] Opt 4 ({res_tag}): Data-Driven Python-to-GPU PhaseTree Bytecode VM + PhaseBrick Bake...")
    bc_arr, op_count = build_hatfactory_bytecode_totem()
    bc_buf = lc.Buffer(bc_arr.shape[0], lc.float4)
    bc_buf.copy_from(bc_arr)
    lc.synchronize()

    bc_cam = (6.6, 5.0, 7.2)
    bc_ta = (0.0, 1.15, 0.0)
    sh_bytecode(
        img_vis,
        stats_vis,
        bc_buf,
        int(op_count),
        lc.float3(*bc_cam),
        lc.float3(*bc_ta),
        lc.uint4(2, 0, 1, 1),
        lc.float4(2.55, 50.0, 1.5, 0.0018),
        dispatch_size=(W_VIS, H_VIS),
    )
    lc.synchronize()
    rgb_bc_vm = readback_rgb(img_vis, W_VIS, H_VIS)

    t_bc_vm = time_gpu_dispatch(
        lambda: sh_bytecode(
            img_prim, stats_prim, bc_buf, int(op_count),
            lc.float3(*bc_cam), lc.float3(*bc_ta),
            lc.uint4(2, 0, 1, 1), lc.float4(2.55, 50.0, 1.5, 0.0018),
            dispatch_size=(W_PRIM, H_PRIM),
        ),
        iters=args.iters,
    )

    # Bake the exact same Python Bytecode PhaseTree straight into Sparse PhaseBrick!
    grid_bc = SparsePhaseBrickGrid(top_dim=(32, 32, 32), bmin=(-3.8, -1.6, -3.8), bmax=(3.8, 4.6, 3.8), max_bricks=20000)
    bc_bake_info = grid_bc.build(scene_id=2, bytecode_buf=bc_buf, op_count=op_count)
    grid_bc.render(img_vis, stats_vis, W_VIS, H_VIS, 2, bc_cam, bc_ta, 1, 1, 2.55, 50.0, 1.45, 0.002)
    lc.synchronize()
    rgb_bc_pb = readback_rgb(img_vis, W_VIS, H_VIS)
    psnr_bc, mae_bc = compute_psnr_mae(rgb_bc_pb, rgb_bc_vm)

    t_bc_pb = time_gpu_dispatch(
        lambda: grid_bc.render(img_prim, stats_prim, W_PRIM, H_PRIM, 2, bc_cam, bc_ta, 1, 1, 2.55, 50.0, 1.45, 0.002),
        iters=args.iters,
    )

    exp6 = {
        "resolution": res_tag,
        "python_dsl_op_count": op_count,
        "bytecode_bytes": int(bc_arr.nbytes),
        "bytecode_vm_ms": round(t_bc_vm["p50_ms"], 3),
        "bytecode_vm_fps": round(t_bc_vm["fps_p50"], 1),
        "bytecode_to_phasebrick_bake_ms": round(bc_bake_info["total_build_ms"], 2),
        "bytecode_phasebrick_ms": round(t_bc_pb["p50_ms"], 3),
        "bytecode_phasebrick_fps": round(t_bc_pb["fps_p50"], 1),
        "speedup_pb_over_vm": round(t_bc_vm["p50_ms"] / max(t_bc_pb["p50_ms"], 1e-6), 2),
        "psnr_pb_vs_vm_db": round(psnr_bc, 2),
        "allocated_bricks": bc_bake_info["allocated_bricks"],
        "sparse_vram_mb": round(bc_bake_info["sparse_vram_mb"], 2),
    }
    results["exp6_bytecode_dsl"] = exp6
    print(
        f"  Python DSL ({op_count} ops, {bc_arr.nbytes} B, {res_tag}): VM={exp6['bytecode_vm_ms']:.2f}ms "
        f"({exp6['bytecode_vm_fps']:.0f} FPS) -> Baked PhaseBrick ({exp6['bytecode_to_phasebrick_bake_ms']:.2f}ms) = "
        f"{exp6['bytecode_phasebrick_ms']:.2f}ms ({exp6['bytecode_phasebrick_fps']:.0f} FPS, "
        f"{exp6['speedup_pb_over_vm']:.1f}x faster, PSNR={exp6['psnr_pb_vs_vm_db']:.1f}dB)"
    )

    make_labeled_grid(
        [
            (f"128-Prim 8-Phase Analytic ({res_tag} {exp5[-1]['analytic_relax_ms']:.2f}ms)", rgb_sc_128_an),
            (f"128-Prim 8-Phase PhaseBrick ({res_tag} {exp5[-1]['phasebrick_ms']:.2f}ms, {exp5[-1]['speedup_vs_naive']:.1f}x)", rgb_sc_128_pb),
            (f"Python DSL Bytecode VM ({op_count} ops, {exp6['bytecode_vm_ms']:.2f}ms)", rgb_bc_vm),
            (f"Python DSL -> Baked PhaseBrick ({exp6['bytecode_phasebrick_ms']:.2f}ms, {exp6['speedup_pb_over_vm']:.1f}x)", rgb_bc_pb),
        ],
        cols=2,
        out_path=out_dir / "exp5_exp6_scaling_and_bytecode.png",
    )

    json_path = out_dir / "benchmark_results.json"
    json_path.write_text(json.dumps(results, indent=2), encoding="utf-8")

    pb384 = exp4_bricks["384x256x384"]
    print("\n" + "=" * 78)
    print(f"SUMMARY SCORECARD | {gpu_info['name']} ({gpu_info['vram']}) | primary_res={res_tag}")
    print("-" * 78)
    print(
        f"  HatFactory 8-Phase (1080p) : Analytic={an_naive_1080_ms:6.2f}ms ({1000.0/max(an_naive_1080_ms,1e-6):5.1f} FPS)"
        f" | PhaseBrick 384^3={pb384['p50_ms_1080p']:5.2f}ms ({pb384['fps_1080p']:5.1f} FPS, "
        f"{an_naive_1080_ms/max(pb384['p50_ms_1080p'],1e-6):.2f}x)"
    )
    print(
        f"  HatFactory 8-Phase (1440p) : Analytic={an_naive_1440_ms:6.2f}ms ({1000.0/max(an_naive_1440_ms,1e-6):5.1f} FPS)"
        f" | PhaseBrick 384^3={pb384['p50_ms_1440p']:5.2f}ms ({pb384['fps_1440p']:5.1f} FPS, "
        f"{an_naive_1440_ms/max(pb384['p50_ms_1440p'],1e-6):.2f}x)"
    )
    print(
        f"  PhaseBrick 384^3 Overhead  : build={pb384['total_build_ms']:.2f}ms | dirty_brush={pb384['dirty_brush_median_ms']:.3f}ms "
        f"| VRAM={pb384['sparse_vram_mb']:.1f}MB ({pb384['sparsity_pct']:.1f}% sparse) | PSNR={pb384['psnr_vs_analytic_db']:.2f}dB"
    )
    print(
        f"  128-Prim x 8-Phase ({res_tag}) : Analytic={exp5[-1]['analytic_naive_ms']:6.2f}ms"
        f" | PhaseBrick={exp5[-1]['phasebrick_ms']:5.2f}ms ({exp5[-1]['phasebrick_fps']:5.1f} FPS, "
        f"{exp5[-1]['speedup_vs_naive']:.1f}x)"
    )
    print(
        f"  Python DSL Bytecode ({res_tag}): VM={exp6['bytecode_vm_ms']:6.2f}ms ({exp6['bytecode_vm_fps']:5.1f} FPS)"
        f" -> Baked PhaseBrick={exp6['bytecode_phasebrick_ms']:5.2f}ms ({exp6['bytecode_phasebrick_fps']:5.1f} FPS, "
        f"{exp6['speedup_pb_over_vm']:.1f}x)"
    )
    print("=" * 78)
    print(f"All 6 experiments completed! Results saved to: {json_path}")


if __name__ == "__main__":
    main()
