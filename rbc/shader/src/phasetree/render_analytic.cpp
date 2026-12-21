// The PhaseTree (SIGGRAPH 2026) — Analytic Multiphase Sphere Tracing Kernel
// Supports:
//   trace_mode 0: Paper Baseline Naive Multiphase Sphere Tracing (Sec 7.3)
//   trace_mode 1: Enhanced Multiphase Over-Relaxation (Keinert omega + Lipschitz fallback + cone eps)
//   trace_mode 2: Monolithic Single-Phase Baseline (Paper Table 1 comparison)
//   shading_mode 0: Official Paper Debug Palette + PiP step view
//   shading_mode 1: Full Multiphase PBR + Refractive Internal Tracing (Fig. 22) + Distance-Driven Materials (Sec 8)
//   shading_mode 2: False-Color Step Count Heatmap

#include <phasetree/phasetree_scenes.hpp>
#include <phasetree/phasetree_shading.hpp>

using namespace luisa::shader;
using namespace phasetree;

inline float3 eval_phase_normal(uint scene_id, float3 p, float4 scene_params, uint phase_idx, float eps) {
    float3 k0 = float3( 1.0f, -1.0f, -1.0f);
    float3 k1 = float3(-1.0f, -1.0f,  1.0f);
    float3 k2 = float3(-1.0f,  1.0f, -1.0f);
    float3 k3 = float3( 1.0f,  1.0f,  1.0f);
    float d0 = pt8_get(eval_scene_multiphase(scene_id, p + k0 * eps, scene_params), phase_idx);
    float d1 = pt8_get(eval_scene_multiphase(scene_id, p + k1 * eps, scene_params), phase_idx);
    float d2 = pt8_get(eval_scene_multiphase(scene_id, p + k2 * eps, scene_params), phase_idx);
    float d3 = pt8_get(eval_scene_multiphase(scene_id, p + k3 * eps, scene_params), phase_idx);
    return normalize(k0 * d0 + k1 * d1 + k2 * d2 + k3 * d3);
}

inline float3 eval_mono_normal(uint scene_id, float3 p, float4 scene_params, float eps) {
    float3 k0 = float3( 1.0f, -1.0f, -1.0f);
    float3 k1 = float3(-1.0f, -1.0f,  1.0f);
    float3 k2 = float3(-1.0f,  1.0f, -1.0f);
    float3 k3 = float3( 1.0f,  1.0f,  1.0f);
    float d0 = eval_scene_monolithic(scene_id, p + k0 * eps, scene_params);
    float d1 = eval_scene_monolithic(scene_id, p + k1 * eps, scene_params);
    float d2 = eval_scene_monolithic(scene_id, p + k2 * eps, scene_params);
    float d3 = eval_scene_monolithic(scene_id, p + k3 * eps, scene_params);
    return normalize(k0 * d0 + k1 * d1 + k2 * d2 + k3 * d3);
}

// Trace until phase != start_phase (Paper Sec 7.3 Fig. 21)
// Supports both Naive (trace_mode == 0) and Enhanced Over-Relaxation (trace_mode == 1)
inline bool trace_multiphase_segment(
    uint scene_id,
    float4 scene_params,
    float3 ro,
    float3 rd,
    float t_max,
    uint start_phase,
    uint trace_mode,
    float omega,
    float base_eps,
    uint max_steps,
    float& out_t,
    uint& out_steps,
    uint& out_new_phase,
    Phase8& out_phi) {

    float t = 0.0f;
    float prev_r = 0.0f;
    float prev_step = 0.0f;
    bool use_relax = (trace_mode == 1u) && (omega > 1.01f);

    for (uint i = 0u; i < max_steps; ++i) {
        out_steps = i + 1u;
        float3 p = ro + rd * t;
        Phase8 phi = eval_scene_multiphase(scene_id, p, scene_params);
        uint cur = pt8_active_phase(phi);

        // Conservative 1-Lipschitz distance to nearest interface from start_phase
        float r = (start_phase == PT_EMPTY_PHASE)
            ? max(pt8_min_phase(phi), 0.0f)
            : pt8_min_abs_interface(phi);

        // Enhanced Over-Relaxation safety check (Keinert et al. 2014):
        // If relaxed step overshot disjoint spheres, retract to safe conservative boundary and clear prev_step!
        if (use_relax && prev_step > prev_r && (prev_r + r) < prev_step) {
            t -= (prev_step - prev_r);
            prev_step = 0.0f;
            prev_r = 0.0f;
            continue;
        }

        float eps = use_relax ? max(base_eps, t * 0.00045f) : base_eps;
        if (cur != start_phase || r < eps) {
            // Confirm outgoing phase slightly past interface if stopped on epsilon band
            if (cur == start_phase) {
                float3 p_probe = ro + rd * (t + max(eps * 2.0f, 0.002f));
                Phase8 phi_probe = eval_scene_multiphase(scene_id, p_probe, scene_params);
                uint probed = pt8_active_phase(phi_probe);
                if (probed != start_phase) {
                    out_t = t;
                    out_new_phase = probed;
                    out_phi = phi_probe;
                    return true;
                }
                if (start_phase == PT_EMPTY_PHASE && pt8_min_phase(phi) < eps * 2.0f) {
                    out_t = t;
                    out_new_phase = pt8_min_index(phi);
                    out_phi = phi;
                    return true;
                }
            } else {
                out_t = t;
                out_new_phase = cur;
                out_phi = phi;
                return true;
            }
        }

        float eff_omega = (use_relax && r > eps * 8.0f) ? omega : 1.0f;
        float step = max(base_eps, r * eff_omega);
        prev_r = r;
        prev_step = step;
        t += step;
        if (t > t_max) {
            if (use_relax && prev_step > prev_r && (t - prev_step + prev_r) < t_max) {
                t = t - prev_step + prev_r;
                prev_step = 0.0f;
                prev_r = 0.0f;
                continue;
            }
            out_t = t;
            out_new_phase = start_phase;
            out_phi = phi;
            return false;
        }
    }
    out_t = t;
    out_new_phase = start_phase;
    out_phi = pt8_inf();
    return false;
}

inline bool trace_monolithic(
    uint scene_id,
    float4 scene_params,
    float3 ro,
    float3 rd,
    float t_max,
    float base_eps,
    uint max_steps,
    float& out_t,
    uint& out_steps) {

    float t = 0.0f;
    for (uint i = 0u; i < max_steps; ++i) {
        out_steps = i + 1u;
        float d = eval_scene_monolithic(scene_id, ro + rd * t, scene_params);
        if (d < base_eps) {
            out_t = t;
            return true;
        }
        t += max(base_eps, d);
        if (t > t_max) break;
    }
    out_t = t;
    return false;
}

inline float trace_soft_shadow(uint scene_id, float4 scene_params, float3 ro, float3 rd, float max_t) {
    float res = 1.0f;
    float t = 0.08f;
    for (uint i = 0u; i < 28u; ++i) {
        float3 p = ro + rd * t;
        Phase8 phi = eval_scene_multiphase(scene_id, p, scene_params);
        // Ignore transparent phases (Glass/Water) in opaque shadow pass so light enters glass vessels!
        if (scene_id == 0u) {
            phi = pt8_remove(phi, 1u);
        } else if (scene_id == 2u) {
            phi = pt8_remove(phi, HF_PHASE_GLASS);
            phi = pt8_remove(phi, HF_PHASE_WATER);
        }
        float d = pt8_min_phase(phi);
        if (d < 0.002f) return 0.05f;
        res = min(res, 10.0f * d / t);
        t += clamp(d, 0.03f, 0.75f);
        if (t > max_t) break;
    }
    return clamp(res, 0.05f, 1.0f);
}

inline float compute_cone_ao(uint scene_id, float4 scene_params, float3 p, float3 n) {
    float occ = 0.0f;
    float weight = 1.0f;
    for (uint i = 1u; i <= 5u; ++i) {
        float h = 0.06f + 0.18f * float(i);
        float d = pt8_min_phase(eval_scene_multiphase(scene_id, p + n * h, scene_params));
        occ += max(h - d, 0.0f) * weight;
        weight *= 0.65f;
    }
    return clamp(1.0f - 1.35f * occ, 0.15f, 1.0f);
}

[[kernel_2d(16, 8)]] int kernel(
    Image<float>& out_img,
    Buffer<uint>& stats_buf,
    float3 cam_pos,
    float3 cam_target,
    float4 scene_params,
    uint4 config,
    float4 trace_params) {

    uint2 coord = dispatch_id().xy;
    uint2 size = dispatch_size().xy;
    if (coord.x >= size.x || coord.y >= size.y) return 0;

    uint scene_id = config.x;
    uint trace_mode = config.y;
    uint shading_mode = config.z;
    bool enable_floor = (config.w & 1u) != 0u;
    bool enable_refract = (config.w & 2u) != 0u;
    bool z_up = (config.w & 4u) != 0u;
    bool disable_dist_shading = (config.w & 8u) != 0u;

    float focal_len = trace_params.x;
    float max_dist = trace_params.y;
    float omega = trace_params.z;
    float base_eps = trace_params.w;

    float3 ro = cam_pos;
    float3 rd = make_camera_ray(coord, size, ro, cam_target, focal_len, z_up);

    uint total_steps = 0u;
    uint primary_phase = PT_EMPTY_PHASE;
    float3 final_rgb = float3(0.0f);

    // Optional studio floor y = floor_y (flush with scene base)
    float floor_y = (scene_id == 0u) ? -3.18f : ((scene_id == 1u) ? -0.02f : -1.39f);

    if (trace_mode == 2u) {
        // Monolithic single-phase baseline (Paper Table 1 parity)
        float t = 0.0f;
        uint steps = 0u;
        bool hit = trace_monolithic(scene_id, scene_params, ro, rd, max_dist, base_eps, 256u, t, steps);
        total_steps = steps;
        if (hit) {
            primary_phase = 0u;
            float3 p = ro + rd * t;
            float3 n = eval_mono_normal(scene_id, p, scene_params, 0.002f);
            float3 l = normalize(float3(0.5f, 0.75f, 0.45f));
            float diff = 0.25f + 0.75f * max(dot(n, l), 0.0f);
            final_rgb = float3(0.75f, 0.74f, 0.72f) * diff;
        } else {
            final_rgb = sample_studio_sky(rd, scene_id);
        }
        if (shading_mode == 2u) {
            final_rgb = heatmap_steps(total_steps, 160u);
        } else if (shading_mode == 1u) {
            final_rgb = tonemap_agx(final_rgb);
        }
    } else if (shading_mode == 3u) {
        // Apples-to-apples primary ray + normal + diffuse mode (matches trace_mode==2 for exact Paper Table 1!)
        float t = 0.0f;
        uint steps = 0u;
        uint hit_phase = PT_EMPTY_PHASE;
        Phase8 phi = pt8_inf();
        bool hit = trace_multiphase_segment(
            scene_id, scene_params, ro, rd, max_dist, PT_EMPTY_PHASE,
            trace_mode, omega, base_eps, 256u, t, steps, hit_phase, phi
        );
        total_steps = steps;
        primary_phase = hit_phase;
        if (hit && hit_phase != PT_EMPTY_PHASE) {
            float3 p = ro + rd * t;
            float3 n = eval_phase_normal(scene_id, p, scene_params, hit_phase, 0.002f);
            float3 l = normalize(float3(0.5f, 0.75f, 0.45f));
            float diff = 0.25f + 0.75f * max(dot(n, l), 0.0f);
            final_rgb = phase_debug_color(hit_phase) * diff;
        } else {
            final_rgb = sample_studio_sky(rd, scene_id);
        }
    } else if (shading_mode == 0u) {
        // Official Arches-Team/PhaseTree debug shading mode (exact visual parity!)
        float t = 0.0f;
        uint steps = 0u;
        uint hit_phase = PT_EMPTY_PHASE;
        Phase8 phi = pt8_inf();
        bool hit = trace_multiphase_segment(
            scene_id, scene_params, ro, rd, max_dist, PT_EMPTY_PHASE,
            trace_mode, omega, base_eps, 256u, t, steps, hit_phase, phi
        );
        total_steps = steps;
        primary_phase = hit_phase;
        if (hit && hit_phase != PT_EMPTY_PHASE) {
            float3 p = ro + rd * t;
            float3 n = eval_phase_normal(scene_id, p, scene_params, hit_phase, 0.0015f);
            float3 lp = z_up ? float3(-10.0f, -15.0f, 25.0f) : float3(-10.0f, 25.0f, 15.0f);
            float3 ld = normalize(lp - p);
            float diff = pow(0.5f * (1.0f + dot(n, ld)), 2.0f);
            float sh = trace_soft_shadow(scene_id, scene_params, p + n * 0.05f, ld, 25.0f);
            final_rgb = 0.25f + 0.55f * phase_debug_color(hit_phase) * (0.45f + 0.55f * diff * sh);
        } else {
            final_rgb = float3(0.595f, 0.585f, 0.995f);
        }
    } else {
        // Full Multiphase PBR + True Refractive Internal Tracing (Paper Sec 7.3 Fig. 22)
        float3 throughput = float3(1.0f);
        float3 accum = float3(0.0f);
        float3 cur_ro = ro;
        float3 cur_rd = rd;
        uint cur_phase = PT_EMPTY_PHASE;
        float cur_ior = 1.0f;
        float3 cur_abs = float3(0.0f);

        for (uint bounce = 0u; bounce < 6u; ++bounce) {
            float t_hit = 0.0f;
            uint seg_steps = 0u;
            uint next_phase = PT_EMPTY_PHASE;
            Phase8 hit_phi = pt8_inf();

            // Check floor intersection if currently in air
            float t_floor = max_dist;
            bool hit_floor = false;
            if (enable_floor && cur_phase == PT_EMPTY_PHASE && !z_up && cur_rd.y < -1e-4f) {
                float tf = (floor_y - cur_ro.y) / cur_rd.y;
                if (tf > 0.002f && tf < max_dist) {
                    t_floor = tf;
                    hit_floor = true;
                }
            }

            float seg_max = hit_floor ? t_floor : max_dist;
            uint step_budget = (bounce == 0u) ? 256u : 128u;
            bool hit_obj = trace_multiphase_segment(
                scene_id, scene_params, cur_ro, cur_rd, seg_max, cur_phase,
                trace_mode, omega, base_eps, step_budget, t_hit, seg_steps, next_phase, hit_phi
            );
            total_steps += seg_steps;

            if (bounce == 0u && hit_obj) {
                primary_phase = next_phase;
            }

            // Apply Beer-Lambert attenuation along segment inside translucent phase
            if (cur_phase != PT_EMPTY_PHASE) {
                float seg_d = hit_obj ? t_hit : seg_max;
                throughput *= exp(-cur_abs * seg_d);
            }

            if (!hit_obj) {
                if (hit_floor && cur_phase == PT_EMPTY_PHASE) {
                    float3 fp = cur_ro + cur_rd * t_floor;
                    float3 fn = float3(0.0f, 1.0f, 0.0f);
                    float3 key_dir = (scene_id == 2u)
                        ? normalize(float3(0.55f, 0.72f, 0.42f))
                        : normalize(float3(-0.42f, 0.75f, 0.50f));
                    float sh = trace_soft_shadow(scene_id, scene_params, fp + fn * 0.03f, key_dir, 20.0f);
                    float ao = compute_cone_ao(scene_id, scene_params, fp, fn);
                    PhaseMaterial fmat;
                    fmat.albedo = sample_studio_floor(fp, scene_id);
                    fmat.roughness = (scene_id == 2u) ? 0.78f : 0.45f;
                    fmat.metallic = 0.0f;
                    fmat.clearcoat = 0.0f;
                    fmat.ior = 1.5f;
                    fmat.transparent = 0.0f;
                    fmat.absorption = float3(0.0f);
                    fmat.emissive = float3(0.0f);
                    accum += throughput * evaluate_pbr_lighting(fp, fn, -cur_rd, fmat, sh, ao, scene_id);
                } else {
                    accum += throughput * sample_studio_sky(cur_rd, scene_id);
                }
                break;
            }

            float3 hp = cur_ro + cur_rd * t_hit;

            // Compute exact interface normal using PhaseTree's consistent opposite-normal property!
            float3 n = float3(0.0f, 1.0f, 0.0f);
            if (next_phase != PT_EMPTY_PHASE) {
                n = eval_phase_normal(scene_id, hp, scene_params, next_phase, 0.002f);
            } else if (cur_phase != PT_EMPTY_PHASE) {
                n = -eval_phase_normal(scene_id, hp, scene_params, cur_phase, 0.002f);
            }
            // Orient normal against incoming ray
            if (dot(n, cur_rd) > 0.0f) n = -n;

            // Distance-Driven Context-Aware Cross-Phase Proximities (Paper Sec 8 Future Work!)
            float prox_water = (scene_id == 2u && !disable_dist_shading) ? exp(-max(pt8_get(hit_phi, HF_PHASE_WATER), 0.0f) / 0.58f) : 0.0f;
            float prox_ember = (scene_id == 2u && !disable_dist_shading) ? exp(-max(pt8_get(hit_phi, HF_PHASE_EMBER), 0.0f) / 1.15f) : 0.0f;
            float prox_lacq  = (scene_id == 2u && !disable_dist_shading) ? exp(-max(pt8_get(hit_phi, HF_PHASE_LACQUER), 0.0f) / 0.16f) : 0.0f;

            if (next_phase == PT_EMPTY_PHASE) {
                // Exiting a transparent phase back into air!
                float eta = cur_ior / 1.0f;
                float cos_i = clamp(-dot(cur_rd, n), 0.0f, 1.0f);
                float f0 = (cur_ior - 1.0f) / (cur_ior + 1.0f);
                f0 = f0 * f0;
                float fres = f0 + (1.0f - f0) * pow(1.0f - cos_i, 5.0f);

                float3 refr = pt_refract(cur_rd, n, eta);
                bool tir = dot(refr, refr) < 1e-4f;
                if (tir) {
                    cur_ro = hp + n * 0.004f;
                    cur_rd = reflect(cur_rd, n);
                    // Stay in cur_phase
                } else {
                    accum += throughput * fres * sample_studio_sky(reflect(cur_rd, n), scene_id) * 0.45f;
                    throughput *= (1.0f - fres);
                    cur_ro = hp - n * 0.004f;
                    cur_rd = normalize(refr);
                    cur_phase = PT_EMPTY_PHASE;
                    cur_ior = 1.0f;
                    cur_abs = float3(0.0f);
                }
                continue;
            }

            PhaseMaterial mat = get_phase_material(
                scene_id, next_phase, hp, n, prox_water, prox_ember, prox_lacq, enable_refract
            );

            if (mat.transparent > 0.5f && bounce < 5u) {
                // Entering or transitioning into a transparent phase (Air->Glass, Glass->Water, Air->Water)!
                float next_ior = mat.ior;
                float eta = cur_ior / next_ior;
                float cos_i = clamp(-dot(cur_rd, n), 0.0f, 1.0f);
                float r0 = (cur_ior - next_ior) / (cur_ior + next_ior);
                r0 = r0 * r0;
                float fres = r0 + (1.0f - r0) * pow(1.0f - cos_i, 5.0f);

                // Specular reflection highlight + sky reflection at interface
                float3 refl_dir = reflect(cur_rd, n);
                float3 key_dir = (scene_id == 2u)
                    ? normalize(float3(0.55f, 0.72f, 0.42f))
                    : normalize(float3(-0.42f, 0.75f, 0.50f));
                float spec_hl = pow(max(dot(refl_dir, key_dir), 0.0f), 96.0f) * 2.2f;
                accum += throughput * (fres * sample_studio_sky(refl_dir, scene_id) + float3(spec_hl) * 0.45f);

                float3 refr = pt_refract(cur_rd, n, eta);
                if (dot(refr, refr) < 1e-4f) {
                    cur_ro = hp + n * 0.004f;
                    cur_rd = refl_dir;
                } else {
                    throughput *= (1.0f - fres) * lerp(float3(1.0f), mat.albedo, 0.12f);
                    cur_ro = hp - n * 0.004f;
                    cur_rd = normalize(refr);
                    cur_phase = next_phase;
                    cur_ior = next_ior;
                    cur_abs = mat.absorption;
                }
            } else {
                // Opaque surface shading!
                float3 key_dir = (scene_id == 2u)
                    ? normalize(float3(0.55f, 0.72f, 0.42f))
                    : normalize(float3(-0.42f, 0.75f, 0.50f));
                float sh = trace_soft_shadow(scene_id, scene_params, hp + n * 0.03f, key_dir, 22.0f);
                float ao = compute_cone_ao(scene_id, scene_params, hp, n);
                accum += throughput * evaluate_pbr_lighting(hp, n, -cur_rd, mat, sh, ao, scene_id);
                break;
            }
        }

        if (shading_mode == 2u) {
            final_rgb = heatmap_steps(total_steps, 160u);
        } else {
            final_rgb = tonemap_agx(accum);
        }
    }

    out_img.write(coord, float4(final_rgb, 1.0f));
    uint packed_stat = (total_steps & 0xFFFFu) | ((primary_phase & 0xFFu) << 16u);
    stats_buf.write(coord.y * size.x + coord.x, packed_stat);
    return 0;
}
