// OGC x PhaseTree Step 2: Graph-Colored Vertex Block Descent (VBD) 3x3 SPD Newton Solver
// Unifies:
//   - Elasticity + Wet/Kiln Thermal-Humidity Stiffness Morphing + Plasticity + Brittle Fracture
//   - Skeletal-Free Target-Pose Animation Muscle Springs
//   - IPC / libuipc-Compatible C^2 Log-Barrier + C^1 Mollified Coulomb Friction (with spinning gear velocity!)
//   - 4-Mode Ablation: Naive Penalty | Global-CCD | OGC Isotropic | OGC + Planar-DAT (Ours!)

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
    Buffer<float4>& target_musc,
    Buffer<uint4>& vmeta,
    Buffer<float4>& v_env_hit,
    Buffer<float4>& v_env_vel,
    Buffer<float4>& v_planes,
    Buffer<uint>& global_ccd_u32,
    Buffer<uint4>& body_meta,
    // CSR Edge Graph
    Buffer<uint2>& csr_adj,
    Buffer<uint4>& edge_idx_fl,
    Buffer<float4>& edge_params,
    // Sparse PhaseBrick world buffers
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    // Kinematic Rotating Brass Gears
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    // Dispatch & Solver Controls
    uint4 sim_counts,                // x=num_verts, y=max_bricks, z=gear_count, w=solver_mode
    int color_pass,                  // >=0: graph-colored Gauss-Seidel VBD; <0: Jacobi all vertices
    int is_final_iter,               // 1 on last VBD iteration -> apply plasticity & fracture
    float4 sim_params0,              // x=dt, y=d_hat, z=kappa_env, w=kappa_dyn
    float4 sim_params1,              // x=max_step_cap, y=eps_v_fric, z=relax_omega, w=plastic_rate
    float sim_time) {

    uint i = dispatch_id().x;
    uint N = sim_counts.x;
    if (i >= N) return 0;

    uint4 vm = vmeta.read(i);
    if (color_pass >= 0 && int(vm.y) != color_pass) return 0;

    float4 pi = prev_invm.read(i);
    float inv_m = pi.w;
    if (inv_m <= 1e-8f) return 0; // Pinned vertex

    float3 x_prev = pi.xyz;
    float mass = 1.0f / inv_m;

    float4 pr = pos_rad.read(i);
    float3 x = pr.xyz;
    float rc = pr.w;

    float4 ti = tilde_iso.read(i);
    float3 x_tilde = ti.xyz;
    float b_iso = ti.w;

    float4 rp = rest_phase.read(i);
    float4 ms = mat_state.read(i);
    float wet = ms.x;
    float fire = ms.y;

    uint body_id = vm.x;
    uint bflags = body_meta.read(min(body_id, OGC_MAX_BODIES - 1u)).w;

    float dt = sim_params0.x;
    float d_hat = sim_params0.y;
    float kappa_env = sim_params0.z;
    float kappa_dyn = sim_params0.w;
    float max_step_cap = sim_params1.x;
    float eps_v = sim_params1.y;
    float omega = sim_params1.z;
    float plastic_rate = sim_params1.w;
    uint mode = sim_counts.w;

    // 1. Inertia gradient & Hessian: (m / dt^2) * (x - x_tilde)
    float m_dt2 = mass / max(dt * dt, 1e-8f);
    float3 grad = (x - x_tilde) * m_dt2;
    float3 h_diag = float3(m_dt2);
    float3 h_off = float3(0.0f);

    // 2. Skeletal-Free Target-Pose Muscle Spring (for animated clay puppet!)
    float4 tm = target_musc.read(i);
    if ((bflags & BODY_FLAG_MUSCLE_TARGET) != 0u && tm.w > 0.0f) {
        // Muscle relaxes when very wet, stiffens when fired
        float k_m = tm.w * lerp(1.0f, 0.35f, wet);
        grad += (x - tm.xyz) * k_m;
        h_diag += float3(k_m);
    }

    // 3. Elastic / Bending / Plastic / Fracturable Edges via CSR Gather
    // Material stiffness morphing ("泥土三性"):
    //   - Wet unfired clay: 0.22x soft squishy mud!
    //   - Standard clay: 1.0x
    //   - Kiln-fired ceramic: 6.5x rigid load-bearing ceramic!
    float mat_k_scale = 1.0f;
    if ((bflags & BODY_FLAG_SOFT_CLAY) != 0u) {
        float soft_wet = lerp(1.0f, 0.22f, wet);
        float stiff_fire = lerp(1.0f, 6.5f, fire * fire);
        mat_k_scale = soft_wet * stiff_fire;
    }

    uint e_off = vm.z;
    uint e_cnt = vm.w;
    for (uint k = 0u; k < e_cnt; k++) {
        uint2 adj = csr_adj.read(e_off + k);
        uint j = adj.x;
        uint eidx = adj.y;
        uint4 efl = edge_idx_fl.read(eidx);
        if ((efl.z & 1u) != 0u) continue; // Edge already fractured!

        float4 ep = edge_params.read(eidx);
        float L0 = ep.x;
        float k_e = ep.y * mat_k_scale;
        float yield_s = ep.z;
        float frac_s = ep.w;

        float3 xj = pos_rad.read(j).xyz;
        float3 dvec = x - xj;
        float L = length(dvec);
        if (L < 1e-6f) continue;
        float3 dir = dvec / L;

        float stretch = L - L0;
        grad += dir * (k_e * stretch);

        // Positive-definite 3x3 spring Hessian (clamped PSD under compression!)
        float c_tan = max(0.0f, 1.0f - L0 / L);
        float3 dd = dir * dir;
        h_diag += k_e * (dd + c_tan * (float3(1.0f) - dd));
        h_off += k_e * (1.0f - c_tan) * float3(dir.x * dir.y, dir.x * dir.z, dir.y * dir.z);

        // Plasticity & Brittle Fracture on final iteration (only v0 updates shared edge to avoid races!)
        if (is_final_iter != 0 && efl.x == i) {
            float strain = abs(stretch) / max(L0, 1e-4f);
            // Wet clay plastic yielding (locks shape permanently once kiln-fired!)
            if ((bflags & BODY_FLAG_PLASTIC) != 0u && fire < 0.55f && yield_s > 0.0f && strain > yield_s) {
                float p_alpha = clamp(plastic_rate * (0.35f + 1.4f * wet) * (1.0f - fire), 0.0f, 0.35f);
                float new_L0 = clamp(lerp(L0, L, p_alpha), 0.52f * L0, 1.55f * L0);
                edge_params.write(eidx, float4(new_L0, ep.y, yield_s, frac_s));
                float new_pstrain = clamp(ms.z + abs(new_L0 - L0), 0.0f, 4.0f);
                mat_state.write(i, float4(wet, fire, new_pstrain, ms.w));
            }
            // Brittle Fracture (or Thermal Shock "窑变急冷": fired clay splashed with water!)
            if ((bflags & BODY_FLAG_FRACTURABLE) != 0u && frac_s > 0.0f) {
                float eff_frac = lerp(frac_s, frac_s * 0.45f, fire); // fired ceramic is stiffer but more brittle!
                bool snap = (strain > eff_frac);
                if (snap) {
                    edge_idx_fl.write(eidx, uint4(efl.x, efl.y, efl.z | 1u, efl.w));
                }
            }
        }
    }

    // 4. PhaseTree Environment Contact (Sparse PhaseBrick + Kinematic Spinning Gears!)
    float3 surf_vel = float3(0.0f);
    PhaseBrickHit env = query_phasetree_physics(
        x, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, sim_counts.y,
        gear_pose, gear_geom, gear_axis, sim_counts.z, sim_time, surf_vel
    );
    float d_env = env.solid_d - rc;
    float3 n_env = env.normal;
    float total_pressure = 0.0f;

    if (mode == SOLVER_NAIVE_PENALTY) {
        // Naive quadratic penalty (only resists AFTER penetrating d_env < 0!)
        if (d_env < 0.0f) {
            float k_pen = kappa_env * 8.0f;
            float f_n = -k_pen * d_env;
            total_pressure += f_n;
            grad += n_env * (k_pen * d_env);
            h_diag += k_pen * (n_env * n_env);
            h_off += k_pen * float3(n_env.x * n_env.y, n_env.x * n_env.z, n_env.y * n_env.z);
        }
    } else if (d_env < d_hat) {
        // Exact IPC / libuipc C^2 Log-Barrier!
        float2 gh = ipc_barrier_derivs(d_env, d_hat, kappa_env);
        float db = gh.x; // < 0
        float d2b = gh.y; // > 0
        float f_n = -db;
        total_pressure += f_n;

        grad += n_env * db;
        h_diag += d2b * (n_env * n_env);
        h_off += d2b * float3(n_env.x * n_env.y, n_env.x * n_env.z, n_env.y * n_env.z);

        // IPC C^1 Mollified Coulomb Friction (with exact spinning brass gear surface displacement!)
        float mu = phase_friction_mu(env.phase_id, max(wet, env.prox_water));
        float3 rel_dx = (x - x_prev) - surf_vel * dt;
        float3 u_t = rel_dx - n_env * dot(rel_dx, n_env);
        float u_len = length(u_t);
        if (u_len > 1e-7f && mu > 1e-4f) {
            float fc = mu * f_n * ipc_friction_coeff(u_len, eps_v * dt);
            // Tangential projection matrix T = I - n n^T
            float3 t_diag = float3(1.0f) - n_env * n_env;
            float3 t_off = -float3(n_env.x * n_env.y, n_env.x * n_env.z, n_env.y * n_env.z);
            grad += u_t * fc;
            h_diag += t_diag * fc;
            h_off += t_off * fc;
        }
    }

    // 5. Dynamic-to-Dynamic OGC / IPC C^2 Barrier + C^1 Friction!
    float query_r = d_hat * 1.25f;
    for (uint j = 0u; j < N; j++) {
        if (j == i) continue;
        float4 pr_j = pos_rad.read(j);
        float r_sum = rc + pr_j.w;
        float3 diff = x - pr_j.xyz;
        float dist2 = dot(diff, diff);
        float max_d = r_sum + query_r;
        if (dist2 >= max_d * max_d) continue;

        float4 rp_j = rest_phase.read(j);
        if (uint(rp_j.w + 0.5f) == body_id) {
            if (length(rp.xyz - rp_j.xyz) < 2.05f * r_sum) continue;
        }

        float dist = sqrt(max(dist2, 1e-12f));
        float d_ij = dist - r_sum;
        float3 n_ij = (dist > 1e-6f) ? (diff / dist) : float3(0.0f, 1.0f, 0.0f);

        if (mode == SOLVER_NAIVE_PENALTY) {
            if (d_ij < 0.0f) {
                float k_pen = kappa_dyn * 8.0f;
                total_pressure += -k_pen * d_ij;
                grad += n_ij * (k_pen * d_ij);
                h_diag += k_pen * (n_ij * n_ij);
                h_off += k_pen * float3(n_ij.x * n_ij.y, n_ij.x * n_ij.z, n_ij.y * n_ij.z);
            }
        } else if (d_ij < d_hat) {
            float2 gh = ipc_barrier_derivs(d_ij, d_hat, kappa_dyn);
            float f_n = -gh.x;
            total_pressure += f_n;
            grad += n_ij * gh.x;
            h_diag += gh.y * (n_ij * n_ij);
            h_off += gh.y * float3(n_ij.x * n_ij.y, n_ij.x * n_ij.z, n_ij.y * n_ij.z);

            // Dynamic-dynamic friction (critical for hat resting on wobbling head & stacked clay!)
            float3 xj_prev = prev_invm.read(j).xyz;
            float3 rel_dx = (x - x_prev) - (pr_j.xyz - xj_prev);
            float3 u_t = rel_dx - n_ij * dot(rel_dx, n_ij);
            float u_len = length(u_t);
            if (u_len > 1e-7f) {
                float mu_d = lerp(0.45f, 0.12f, wet);
                float fc = mu_d * f_n * ipc_friction_coeff(u_len, eps_v * dt);
                float3 t_diag = float3(1.0f) - n_ij * n_ij;
                float3 t_off = -float3(n_ij.x * n_ij.y, n_ij.x * n_ij.z, n_ij.y * n_ij.z);
                grad += u_t * fc;
                h_diag += t_diag * fc;
                h_off += t_off * fc;
            }
        }
    }

    // 6. Solve Local 3x3 SPD VBD Newton Step: H * step = -grad
    // Add tiny Levenberg-Marquardt regularization for conditioning
    h_diag += float3(1e-4f);
    float3 step = solve_sym3x3(h_diag, h_off, -grad) * omega;

    // Cap single-iteration Newton overshoot
    float step_len = length(step);
    if (step_len > max_step_cap * 0.5f && step_len > 1e-8f) {
        step *= (max_step_cap * 0.5f / step_len);
    }

    float3 dx_total = (x + step) - x_prev;

    // 7. Apply Mode-Specific Trust-Region / Penetration-Free Filter!
    if (mode == SOLVER_GLOBAL_CCD) {
        // IPC-style global scalar line-search bottleneck: ALL vertices scaled by global min safe ratio!
        float g_scale = clamp(float(global_ccd_u32.read(0u)) * 1e-6f, 0.02f, 1.0f);
        dx_total *= g_scale;
        float dl = length(dx_total);
        if (dl > b_iso && dl > 1e-8f) dx_total *= (b_iso / dl);
    } else if (mode == SOLVER_OGC_ISOTROPIC) {
        // OGC Per-Vertex Isotropic Ball Trust Region ||dx|| <= b_iso
        float dl = length(dx_total);
        if (dl > b_iso && dl > 1e-8f) {
            dx_total *= (b_iso / dl);
        }
    } else if (mode == SOLVER_OGC_PLANAR_DAT) {
        // OGC + Planar-DAT (SIGGRAPH 2025 + 2026): Directional half-space truncation!
        // Preserves full tangential sliding while mathematically forbidding obstacle penetration!
        float4 pl0 = v_planes.read(i * 4u + 0u);
        float4 pl1 = v_planes.read(i * 4u + 1u);
        float4 pl2 = v_planes.read(i * 4u + 2u);
        float4 pl3 = v_planes.read(i * 4u + 3u);
        dx_total = apply_planar_dat_filter(dx_total, pl0, pl1, pl2, pl3, max_step_cap);

        // Live curved-surface PhaseTree safety safeguard (handles concave bowls & moving gear teeth!)
        float min_clear = 0.003f;
        for (uint g_it = 0u; g_it < 2u; g_it++) {
            float3 cand = x_prev + dx_total;
            float3 sv_c = float3(0.0f);
            PhaseBrickHit chk = query_phasetree_physics(
                cand, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, sim_counts.y,
                gear_pose, gear_geom, gear_axis, sim_counts.z, sim_time, sv_c
            );
            if (chk.solid_d - rc < min_clear) {
                float grad_gain = (chk.phase_id == HF_PHASE_BRASS) ? 1.50f : 1.05f;
                float push = (min_clear - (chk.solid_d - rc)) * grad_gain;
                dx_total += chk.normal * push;
            } else {
                break;
            }
        }
    }

    float3 x_new = x_prev + dx_total;
    pos_rad.write(i, float4(x_new, rc));

    // Store instantaneous contact pressure for meniscus shading & persistent world stamping!
    float4 vp = vel_press.read(i);
    vel_press.write(i, float4(vp.xyz, max(vp.w * 0.5f, total_pressure)));
    return 0;
}
