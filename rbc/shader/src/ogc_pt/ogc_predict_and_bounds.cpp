// OGC x PhaseTree Step 1: Inertia Prediction + PhaseBrick Oracle + Thermal-Humidity Morphing
// + OGC Conservative Trust-Region Bounds & Planar-DAT Active Half-Space Extraction!
//
// Exploits PhaseTree's 1-Lipschitz guarantee (|grad phi| <= 1):
//   A single O(1) Sparse PhaseBrick sample gives the EXACT global conservative clearance
//   to all static/sculpted multi-material obstacles, plus wetness & kiln heat proximities!

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

[[kernel_1d(64)]] int kernel(
    Buffer<float4>& pos_rad,
    Buffer<float4>& prev_invm,
    Buffer<float4>& vel_press,
    Buffer<float4>& tilde_iso,
    Buffer<float4>& rest_phase,
    Buffer<float4>& mat_state,
    Buffer<uint4>& vmeta,
    Buffer<float4>& v_env_hit,
    Buffer<float4>& v_env_vel,
    Buffer<float4>& v_planes,        // 4 * N active Planar-DAT half-spaces
    Buffer<uint>& global_ccd_u32,    // [0] = atomicMin fixed-point global CCD scale (1e6 = 1.0)
    Buffer<uint4>& body_meta,
    // Sparse PhaseBrick world buffers
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    // Kinematic rotating brass gears
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    // Simulation parameters
    uint4 sim_counts,                // x=num_verts, y=max_bricks, z=gear_count, w=solver_mode
    float4 sim_dt_grav,              // x=dt, y=grav_y, z=d_hat, w=max_step_cap
    float4 phys_rates,               // x=wet_rate, y=fire_rate, z=dry_rate, w=thermal_active
    float sim_time) {

    uint i = dispatch_id().x;
    uint N = sim_counts.x;
    if (i >= N) return 0;

    float4 pr = pos_rad.read(i);
    float3 x = pr.xyz;
    float rc = pr.w;

    float4 pi = prev_invm.read(i);
    float inv_m = pi.w;

    float4 vp = vel_press.read(i);
    float3 v = vp.xyz;

    float4 rp = rest_phase.read(i);
    float4 ms = mat_state.read(i);
    uint4 vm = vmeta.read(i);
    uint body_id = vm.x;
    uint bflags = body_meta.read(min(body_id, OGC_MAX_BODIES - 1u)).w;

    float dt = sim_dt_grav.x;
    float grav_y = sim_dt_grav.y;
    float d_hat = sim_dt_grav.z;
    float max_step_cap = sim_dt_grav.w;

    // Save x_prev at the start of this substep!
    prev_invm.write(i, float4(x, inv_m));

    // 1. O(1) Query into Sparse PhaseBrick + Kinematic Rotating Gears!
    float3 surf_vel = float3(0.0f);
    PhaseBrickHit env = query_phasetree_physics(
        x, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, sim_counts.y,
        gear_pose, gear_geom, gear_axis, sim_counts.z, sim_time, surf_vel
    );

    float env_clear = env.solid_d - rc;
    v_env_hit.write(i, float4(env.normal, env_clear));
    v_env_vel.write(i, float4(surf_vel, float(env.phase_id)));

    // 2. "泥土三性" Thermal-Humidity Elastoplastic State Evolution driven by PhaseTree proximities!
    float wet = ms.x;
    float fire = ms.y;
    if ((bflags & BODY_FLAG_SOFT_CLAY) != 0u && phys_rates.w > 0.5f) {
        // Capillary wetting near WATER phase (reduced if already kiln-fired!)
        float w_gain = env.prox_water * phys_rates.x * dt * (1.0f - 0.85f * fire);
        // Kiln firing near EMBER phase: evaporates wetness AND irreversibly cures clay -> terracotta/ceramic!
        float e_heat = smoothstep(0.18f, 0.85f, env.prox_ember);
        float dry_loss = (phys_rates.z + e_heat * phys_rates.y * 2.5f) * dt;
        wet = clamp(wet + w_gain - dry_loss, 0.0f, 1.0f);

        // Once wetness drops below 0.65 near ember, firing_temp climbs irreversibly!
        float f_gain = e_heat * phys_rates.y * dt * (1.15f - 0.65f * wet);
        fire = clamp(fire + f_gain, fire, 1.0f);
        mat_state.write(i, float4(wet, fire, ms.z, ms.w));
    }

    // Pinned vertex (inv_mass == 0): zero motion, infinite planes
    if (inv_m <= 1e-8f) {
        tilde_iso.write(i, float4(x, 0.0f));
        for (uint k = 0u; k < 4u; k++) {
            v_planes.write(i * 4u + k, float4(0.0f, 1.0f, 0.0f, 100.0f));
        }
        return 0;
    }

    // 3. Inertia prediction x_tilde (with mild buoyancy & fluid drag when submerged in WATER!)
    float3 acc = float3(0.0f, grav_y, 0.0f);
    if (env.prox_water > 0.72f) {
        acc.y += 4.5f * (env.prox_water - 0.72f); // subtle water buoyancy
        v *= exp(-2.2f * dt);                     // water viscous drag
    }
    float3 x_tilde = x + v * dt + acc * (dt * dt);
    float3 dx_pred = x_tilde - x;

    // 4. Compute OGC Conservative Trust-Region Bounds:
    //    - b_iso: isotropic safe ball radius ||dx|| <= b_iso
    //    - 4 tightest Planar-DAT directional half-space planes (n_k, safe_d_k)
    float gear_motion_margin = length(surf_vel) * dt * 1.15f;
    float gamma_env = (length(surf_vel) > 1e-4f) ? 0.80f : 0.88f;
    float env_safe_d = max(gamma_env * (env_clear - gear_motion_margin), 0.0f);

    float b_iso = min(env_safe_d, max_step_cap);

    // Initialize 4 Planar-DAT plane slots (slot 0 = environment plane!)
    float4 pl0 = float4(env.normal, (env_clear < d_hat * 5.0f) ? env_safe_d : 100.0f);
    float4 pl1 = float4(0.0f, 1.0f, 0.0f, 100.0f);
    float4 pl2 = float4(0.0f, 1.0f, 0.0f, 100.0f);
    float4 pl3 = float4(0.0f, 1.0f, 0.0f, 100.0f);

    // Dynamic-to-Dynamic OGC conservative bounds (Divide principle: each moving vertex claims <= 0.44 * gap!)
    float bp_rad = d_hat * 6.0f + max_step_cap * 2.0f;
    for (uint j = 0u; j < N; j++) {
        if (j == i) continue;
        float4 pr_j = pos_rad.read(j);
        float r_sum = rc + pr_j.w;
        float3 diff = x - pr_j.xyz;
        float dist2 = dot(diff, diff);
        float max_q = r_sum + bp_rad;
        if (dist2 > max_q * max_q) continue;

        // Exclude directly bonded self-neighbors via rest-pose distance
        float4 rp_j = rest_phase.read(j);
        if (uint(rp_j.w + 0.5f) == body_id) {
            float rest_d = length(rp.xyz - rp_j.xyz);
            if (rest_d < 2.05f * r_sum) continue;
        }

        float dist = sqrt(max(dist2, 1e-12f));
        float gap = dist - r_sum;
        float3 n_ij = (dist > 1e-6f) ? (diff / dist) : float3(0.0f, 1.0f, 0.0f);

        // If vertex j is pinned, vertex i can claim 0.85*gap; if both move, each claims strictly 0.44*gap < 0.5!
        float inv_mj = prev_invm.read(j).w;
        float gamma_dyn = (inv_mj <= 1e-8f) ? 0.85f : 0.44f;
        float safe_ij = max(gamma_dyn * gap, 0.0f);

        b_iso = min(b_iso, safe_ij);

        // Insert into the 3 dynamic Planar-DAT slots, keeping the 3 tightest approaching half-spaces!
        if (safe_ij < pl1.w) {
            pl3 = pl2; pl2 = pl1; pl1 = float4(n_ij, safe_ij);
        } else if (safe_ij < pl2.w) {
            pl3 = pl2; pl2 = float4(n_ij, safe_ij);
        } else if (safe_ij < pl3.w) {
            pl3 = float4(n_ij, safe_ij);
        }
    }

    // Record conservative global CCD step-scale factor for SOLVER_GLOBAL_CCD ablation baseline!
    float pred_len = length(dx_pred);
    if (pred_len > 1e-6f) {
        float ratio = clamp(b_iso / pred_len, 0.02f, 1.0f);
        uint r_fixed = uint(ratio * 1000000.0f);
        global_ccd_u32.atomic_fetch_min(0u, r_fixed);
    }

    tilde_iso.write(i, float4(x_tilde, b_iso));
    v_planes.write(i * 4u + 0u, pl0);
    v_planes.write(i * 4u + 1u, pl1);
    v_planes.write(i * 4u + 2u, pl2);
    v_planes.write(i * 4u + 3u, pl3);

    // 5. Full momentum-conserving VBD warm-start inside the mode's feasible region!
    // (Chen et al., SIGGRAPH 2024 VBD Sec 4.1 + SIGGRAPH 2025 OGC TrustRegion::warm_start:
    //  using 1.0 * dx_pred ensures rigid translation is an exact zero-residual fixed point on iter 0!)
    uint mode = sim_counts.w;
    if (mode == SOLVER_NAIVE_PENALTY) {
        pos_rad.write(i, float4(x_tilde, rc));
    } else if (mode == SOLVER_OGC_ISOTROPIC) {
        float3 dx = dx_pred;
        float l = length(dx);
        if (l > b_iso && l > 1e-8f) dx *= (b_iso / l);
        pos_rad.write(i, float4(x + dx, rc));
    } else if (mode == SOLVER_OGC_PLANAR_DAT) {
        float3 dx = apply_planar_dat_filter(dx_pred, pl0, pl1, pl2, pl3, max_step_cap);
        pos_rad.write(i, float4(x + dx, rc));
    }
    // SOLVER_GLOBAL_CCD warm-starts in VBD iter 0 once global_ccd_u32 atomicMin completes!
    return 0;
}
