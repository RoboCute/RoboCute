// OGC x PhaseTree Step 3: Commit Velocity + Exact GPU Penetration/Invariant Verifier
// + Yield-Driven Persistent WorldStamp Emission (Physics -> PhaseTree Writeback!)
// + Dynamic Render Primitive & Per-Body Bounding-Sphere Packing

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

[[kernel_1d(64)]] int kernel(
    Buffer<float4>& pos_rad,
    Buffer<float4>& prev_invm,
    Buffer<float4>& vel_press,
    Buffer<float4>& rest_phase,
    Buffer<float4>& mat_state,
    Buffer<uint4>& vmeta,
    Buffer<float4>& v_env_vel,
    Buffer<uint4>& body_meta,
    // Persistent WorldStamps (Physics -> Static PhaseBrick writeback!)
    Buffer<float4>& stamp_pos_r,
    Buffer<float4>& stamp_meta,
    Buffer<uint>& stamp_counter,     // [0]=total_stamps, [1]=new_stamp_this_frame_flag
    Buffer<float4>& dirty_box_out,   // [0]=float4(cx, cy, cz, radius) for dirty-brick PhaseBrick rebake!
    // GPU Telemetry & Invariant Verifier:
    //   [0]=env_pen_count, [1]=max_env_pen_um (0.01mm), [2]=dyn_pen_count, [3]=max_dyn_pen_um,
    //   [4]=sum_tangential_speed_mm_s, [5]=contact_vert_count, [6]=sum_pressure_x10,
    //   [7]=fired_vert_count, [8]=wet_vert_count, [9]=broken_edge_count
    Buffer<uint>& metrics,
    // Sparse PhaseBrick + Gears (for exact post-step penetration audit!)
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    // Controls
    Buffer<uint>& global_ccd_u32,    // reset to 1_000_000 by thread 0 for next substep (zero host flush!)
    uint4 sim_counts,                // x=num_verts, y=max_bricks, z=gear_count, w=enable_stamping
    float4 commit_params,            // x=dt, y=vel_damping, z=stamp_yield_Fn, w=stamp_radius
    float sim_time) {

    uint i = dispatch_id().x;
    uint N = sim_counts.x;
    if (i == 0u) {
        global_ccd_u32.write(0u, 1000000u);
    }
    if (i >= N) return 0;

    float4 pr = pos_rad.read(i);
    float3 x = pr.xyz;
    float rc = pr.w;

    float4 pi = prev_invm.read(i);
    float3 x_prev = pi.xyz;
    float inv_m = pi.w;

    float4 vp = vel_press.read(i);
    float fn = vp.w;
    float4 ms = mat_state.read(i);
    float4 rp = rest_phase.read(i);
    uint4 vm = vmeta.read(i);
    uint body_id = vm.x;
    uint4 bm = body_meta.read(min(body_id, OGC_MAX_BODIES - 1u));
    uint bflags = bm.w;

    float dt = commit_params.x;
    float damp = commit_params.y;
    float stamp_yield = commit_params.z;
    float stamp_rad = commit_params.w;

    float3 v_new = (inv_m > 1e-8f) ? ((x - x_prev) / max(dt, 1e-6f)) * damp : float3(0.0f);
    // Clamp velocity against runaway in Naive Penalty baseline
    float vlen = length(v_new);
    if (vlen > 25.0f) v_new *= (25.0f / vlen);

    // Decay pressure slightly for smooth meniscus rendering
    vel_press.write(i, float4(v_new, fn));

    // Exact Post-Step Penetration & Physics Telemetry Audit (free dynamic vertices only!)
    float3 surf_vel = float3(0.0f);
    PhaseBrickHit env = query_phasetree_physics(
        x, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, sim_counts.y,
        gear_pose, gear_geom, gear_axis, sim_counts.z, sim_time, surf_vel
    );
    float env_gap = env.solid_d - rc;
    if (inv_m > 1e-8f && env_gap < -0.0005f) {
        metrics.atomic_fetch_add(0u, 1u);
        uint pen_um = uint(clamp((-env_gap) * 100000.0f, 0.0f, 10000000.0f));
        metrics.atomic_fetch_max(1u, pen_um);
    }

    // Dynamic-dynamic penetration check (i < j to count each pair once; skip pinned-pinned pairs)
    for (uint j = i + 1u; j < N; j++) {
        float inv_mj = prev_invm.read(j).w;
        if (inv_m <= 1e-8f && inv_mj <= 1e-8f) continue;
        float4 pr_j = pos_rad.read(j);
        float r_sum = rc + pr_j.w;
        float3 diff = x - pr_j.xyz;
        float d2 = dot(diff, diff);
        if (d2 >= r_sum * r_sum) continue;
        float4 rp_j = rest_phase.read(j);
        if (uint(rp_j.w + 0.5f) == body_id) {
            if (length(rp.xyz - rp_j.xyz) < 2.05f * r_sum) continue;
        }
        float pen = r_sum - sqrt(max(d2, 1e-12f));
        if (pen > 0.0005f) {
            metrics.atomic_fetch_add(2u, 1u);
            uint pen_um = uint(clamp(pen * 100000.0f, 0.0f, 10000000.0f));
            metrics.atomic_fetch_max(3u, pen_um);
        }
    }

    // Contact & tangential sliding telemetry (proves Planar-DAT eliminates isotropic sliding stall!)
    if (env_gap < 0.06f && inv_m > 1e-8f) {
        metrics.atomic_fetch_add(5u, 1u);
        float3 vt = v_new - env.normal * dot(v_new, env.normal);
        metrics.atomic_fetch_add(4u, uint(clamp(length(vt) * 1000.0f, 0.0f, 100000.0f)));
        metrics.atomic_fetch_add(6u, uint(clamp(fn * 10.0f, 0.0f, 1000000.0f)));
    }
    if (ms.y > 0.55f) metrics.atomic_fetch_add(7u, 1u);
    if (ms.x > 0.45f) metrics.atomic_fetch_add(8u, 1u);

    // Yield-Driven Persistent World Stamping (Physics -> PhaseBrick!)
    // When a stamping body presses hard enough into soft clay terrain (yield lowered by wetness!),
    // emit a permanent footprint / mud carve / paint smear into the PhaseTree world!
    if (sim_counts.w != 0u && (bflags & BODY_FLAG_STAMP_WORLD) != 0u && inv_m > 1e-8f) {
        float eff_yield = stamp_yield * lerp(1.0f, 0.35f, max(ms.x, env.prox_water));
        if (env.phase_id == HF_PHASE_CLAY && env_gap < 0.045f && fn > eff_yield) {
            float3 stamp_p = x - env.normal * (rc * 0.85f);
            uint cur_cnt = min(stamp_counter.read(0u), OGC_MAX_STAMPS);
            bool too_close = false;
            for (uint s = 0u; s < cur_cnt; s++) {
                float4 sp = stamp_pos_r.read(s);
                if (length(sp.xyz - stamp_p) < stamp_rad * 0.72f) {
                    too_close = true;
                    break;
                }
            }
            if (!too_close && cur_cnt < OGC_MAX_STAMPS) {
                uint slot = stamp_counter.atomic_fetch_add(0u, 1u);
                if (slot < OGC_MAX_STAMPS) {
                    uint op = (bm.z == HF_PHASE_LACQUER) ? STAMP_PAINT_LACQUER : STAMP_CARVE_CLAY;
                    stamp_pos_r.write(slot, float4(stamp_p, stamp_rad));
                    stamp_meta.write(slot, float4(float(op), 1.0f, float(bm.z), 0.08f));
                    stamp_counter.atomic_fetch_add(1u, 1u);
                    dirty_box_out.write(0u, float4(stamp_p, stamp_rad * 2.2f));
                }
            }
        }
    }

    return 0;
}
