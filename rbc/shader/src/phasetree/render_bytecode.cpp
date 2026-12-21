// Data-Driven GPU PhaseTree Bytecode VM Renderer (HF-DSL v2 Multiphase Prototype)
// Evaluates Python-compiled PhaseTree bytecode uploaded in a GPU SSBO with ZERO shader recompilation!

#include <phasetree/phasetree_shading.hpp>

using namespace luisa::shader;
using namespace phasetree;

inline float3 eval_bc_normal(float3 p, Buffer<float4>& bytecode, uint op_count, uint phase_idx, float eps) {
    float3 g = float3(0.0f);
    for (uint k = 0u; k < 4u; ++k) {
        float3 dir = float3(
            (k == 0u || k == 3u) ? 1.0f : -1.0f,
            (k == 2u || k == 3u) ? 1.0f : -1.0f,
            (k == 1u || k == 3u) ? 1.0f : -1.0f
        );
        float d = pt8_get(eval_bytecode_phasetree(p + dir * eps, bytecode, op_count), phase_idx);
        g += dir * d;
    }
    float len = length(g);
    return (len > 1e-6f) ? (g / len) : float3(0.0f, 1.0f, 0.0f);
}

[[kernel_2d(16, 8)]] int kernel(
    Image<float>& out_img,
    Buffer<uint>& stats_buf,
    Buffer<float4>& bytecode,
    int op_count_i,
    float3 cam_pos,
    float3 cam_target,
    uint4 config,       // x=palette_scene_id, y=0, z=shading_mode, w=flags
    float4 trace_params) { // x=focal_len, y=max_dist, z=omega, w=base_eps

    uint op_count = uint(op_count_i);

    uint2 coord = dispatch_id().xy;
    uint2 size = dispatch_size().xy;
    if (coord.x >= size.x || coord.y >= size.y) return 0;

    uint palette_id = config.x;
    uint shading_mode = config.z;
    bool enable_floor = (config.w & 1u) != 0u;
    bool enable_refract = (config.w & 2u) != 0u;

    float3 ro = cam_pos;
    float3 rd = make_camera_ray(coord, size, ro, cam_target, trace_params.x, false);

    float t = 0.0f;
    float prev_r = 0.0f;
    float prev_step = 0.0f;
    float omega = trace_params.z;
    float base_eps = trace_params.w;
    bool use_relax = omega > 1.01f;

    uint steps = 0u;
    uint hit_phase = PT_EMPTY_PHASE;
    Phase8 hit_phi = pt8_inf();
    bool hit = false;

    float t_floor = trace_params.y;
    bool hit_floor = false;
    if (enable_floor && rd.y < -1e-4f) {
        float tf = (-1.39f - ro.y) / rd.y;
        if (tf > 0.002f && tf < trace_params.y) {
            t_floor = tf;
            hit_floor = true;
        }
    }
    float t_max = hit_floor ? t_floor : trace_params.y;

    for (uint i = 0u; i < 200u; ++i) {
        steps = i + 1u;
        float3 p = ro + rd * t;
        Phase8 phi = eval_bytecode_phasetree(p, bytecode, op_count);
        float d = pt8_min_phase(phi);
        float r = max(d, 0.0f);

        if (use_relax && prev_step > prev_r && (prev_r + r) < prev_step) {
            t -= (prev_step - prev_r);
            prev_step = 0.0f;
            prev_r = 0.0f;
            continue;
        }

        float eps = max(base_eps, t * 0.00045f);
        if (d < eps) {
            hit = true;
            hit_phase = pt8_min_index(phi);
            hit_phi = phi;
            break;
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
            break;
        }
    }

    float3 accum = float3(0.0f);
    if (hit) {
        float3 hp = ro + rd * t;
        float3 n = eval_bc_normal(hp, bytecode, op_count, hit_phase, 0.002f);
        if (dot(n, rd) > 0.0f) n = -n;

        float prox_water = (palette_id == 2u) ? exp(-max(pt8_get(hit_phi, HF_PHASE_WATER), 0.0f) / 0.58f) : 0.0f;
        float prox_ember = (palette_id == 2u) ? exp(-max(pt8_get(hit_phi, HF_PHASE_EMBER), 0.0f) / 1.15f) : 0.0f;
        float prox_lacq  = (palette_id == 2u) ? exp(-max(pt8_get(hit_phi, HF_PHASE_LACQUER), 0.0f) / 0.16f) : 0.0f;

        PhaseMaterial mat = get_phase_material(
            palette_id, hit_phase, hp, n, prox_water, prox_ember, prox_lacq, enable_refract
        );

        float3 key_dir = normalize(float3(0.55f, 0.72f, 0.42f));
        // Soft shadow
        float sh = 1.0f;
        float st = 0.08f;
        for (uint si = 0u; si < 24u; ++si) {
            float sd = pt8_min_phase(eval_bytecode_phasetree(hp + n * 0.03f + key_dir * st, bytecode, op_count));
            if (sd < 0.002f) { sh = 0.05f; break; }
            sh = min(sh, 10.0f * sd / st);
            st += clamp(sd, 0.03f, 0.75f);
            if (st > 16.0f) break;
        }
        // Cone AO
        float occ = 0.0f;
        float wt = 1.0f;
        for (uint ai = 1u; ai <= 4u; ++ai) {
            float ah = 0.06f + 0.18f * float(ai);
            float ad = pt8_min_phase(eval_bytecode_phasetree(hp + n * ah, bytecode, op_count));
            occ += max(ah - ad, 0.0f) * wt;
            wt *= 0.65f;
        }
        float ao = clamp(1.0f - 1.35f * occ, 0.15f, 1.0f);
        accum = evaluate_pbr_lighting(hp, n, -rd, mat, clamp(sh, 0.05f, 1.0f), ao, palette_id);
    } else if (hit_floor) {
        float3 fp = ro + rd * t_floor;
        float3 fn = float3(0.0f, 1.0f, 0.0f);
        PhaseMaterial fmat;
        fmat.albedo = sample_studio_floor(fp, palette_id);
        fmat.roughness = 0.78f;
        fmat.metallic = 0.0f;
        fmat.clearcoat = 0.0f;
        fmat.ior = 1.5f;
        fmat.transparent = 0.0f;
        fmat.absorption = float3(0.0f);
        fmat.emissive = float3(0.0f);
        accum = evaluate_pbr_lighting(fp, fn, -rd, fmat, 1.0f, 0.9f, palette_id);
    } else {
        accum = sample_studio_sky(rd, palette_id);
    }

    float3 rgb = (shading_mode == 2u) ? heatmap_steps(steps, 160u) : tonemap_agx(accum);
    out_img.write(coord, float4(rgb, 1.0f));
    uint packed_stat = (steps & 0xFFFFu) | ((hit_phase & 0xFFu) << 16u);
    stats_buf.write(coord.y * size.x + coord.x, packed_stat);
    return 0;
}
