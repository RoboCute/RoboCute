// Bidirectional OGC x PhaseTree Hybrid Multiphase Renderer (Vulkan 1.4+)
// Composes THREE live spatial layers into a single unified 1-Lipschitz Multiphase SDF:
//   Layer 1: 8-Byte Top-2 Sparse PhaseBrick Static/Sculpted Terrain (O(1) + permanent footprints/carves!)
//   Layer 2: Live Kinematic Rotating Toothed Brass Gears (exact analytic SDF!)
//   Layer 3: Dynamic OGC Physics Bodies (2-level Body Bounding-Sphere BVH) with:
//            - OGC Contact-Pressure-Modulated PhaseSmoothOver / ContactSmooth wet clay meniscus!
//            - Live Thermal-Humidity Dynamic Material Morphing (wet mud -> terracotta -> kiln-fired porcelain!)
//            - Fractured Kintsugi gold seams on broken ceramic/lacquer edges!
//            - Optional 12fps Stop-Motion Clay Thumbprint Micro-Relief & Physics Telemetry Debug Modes!

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

struct HybridHit {
    float d;
    uint phase_id;
    float wetness;      // dynamic clay wetness OR static prox_water
    float firing;       // dynamic clay kiln cure OR static prox_ember
    float pressure;     // OGC normal contact pressure F_n
    float kintsugi_mix; // glowing kintsugi seam factor on fractured ceramic/lacquer
    bool is_dynamic;
    bool is_water_or_glass;
};

// Fast smooth capsule with interpolated endpoints
inline float sd_capsule_t(float3 p, float3 a, float3 b, float ra, float rb, float& out_t) {
    float3 pa = p - a;
    float3 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-8f), 0.0f, 1.0f);
    out_t = h;
    return length(pa - ba * h) - lerp(ra, rb, h);
}

// Evaluate Static Sparse PhaseBrick (including WATER phase so translucent water renders!)
inline void sample_static_render(
    float3 p,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    bool ignore_water,
    float& out_d,
    uint& out_m,
    float& out_pw,
    float& out_pe) {

    float3 world_sz = bmax - bmin;
    float3 cp = clamp(p, bmin + float3(1e-4f), bmax - float3(1e-4f));
    float ext = length(p - cp);
    float3 rel = (cp - bmin) / world_sz;
    float3 bf = rel * float3(top_dim);
    uint3 bid = uint3(
        clamp(uint(bf.x), 0u, top_dim.x - 1u),
        clamp(uint(bf.y), 0u, top_dim.y - 1u),
        clamp(uint(bf.z), 0u, top_dim.z - 1u)
    );
    uint flat_idx = bid.x + top_dim.x * (bid.y + top_dim.y * bid.z);
    uint entry = top_grid.read(flat_idx);
    float3 brick_sz = world_sz / float3(top_dim);
    float half_diag = 0.5f * length(brick_sz);

    out_pw = 0.0f;
    out_pe = 0.0f;

    if (entry == 0xFFFFFFFFu) {
        float cd = coarse_sdf.read(flat_idx);
        out_d = max(cd - half_diag, 0.02f) + ext;
        out_m = PT_EMPTY_PHASE;
        return;
    }
    if ((entry & 0x80000000u) != 0u) {
        uint ph = entry & 0xFFu;
        float cd = coarse_sdf.read(flat_idx);
        out_m = ph;
        if (ignore_water && ph == HF_PHASE_WATER) {
            out_d = max(abs(cd) - half_diag, 0.04f) + ext;
        } else {
            out_d = min(cd, -0.02f) - ext;
        }
        if (ph == HF_PHASE_WATER) out_pw = 1.0f;
        if (ph == HF_PHASE_EMBER) out_pe = 1.0f;
        return;
    }
    if (entry >= max_bricks) {
        out_d = 1.0f + ext;
        out_m = PT_EMPTY_PHASE;
        return;
    }

    // Trilinear Top-2 reconstruction inside 10^3 brick
    float3 local = (bf - float3(bid)) * 8.0f + 1.0f;
    int3 c0 = clamp(int3(int(floor(local.x)), int(floor(local.y)), int(floor(local.z))), int3(0), int3(8));
    float3 f = clamp(local - float3(c0), float3(0.0f), float3(1.0f));
    uint base = entry * 1000u;

    std::array<UnpackedPhaseVoxel, 8> c;
    bool all_same = true;
    uint ref_m0 = PT_EMPTY_PHASE;
    float pw = 0.0f;
    float pe = 0.0f;

    for (uint ci = 0u; ci < 8u; ci++) {
        uint ox = ci & 1u;
        uint oy = (ci >> 1u) & 1u;
        uint oz = (ci >> 2u) & 1u;
        uint vidx = base + uint(c0.x + int(ox)) + 10u * (uint(c0.y + int(oy)) + 10u * uint(c0.z + int(oz)));
        c[ci] = unpack_phase_voxel(brick_pool.read(vidx));
        if (ci == 0u) ref_m0 = c[ci].m0;
        else if (c[ci].m0 != ref_m0) all_same = false;

        float w = ((ox != 0u) ? f.x : (1.0f - f.x))
                * ((oy != 0u) ? f.y : (1.0f - f.y))
                * ((oz != 0u) ? f.z : (1.0f - f.z));
        pw += w * c[ci].prox_a;
        pe += w * c[ci].prox_b;
    }
    out_pw = pw;
    out_pe = pe;

    if (all_same && !(ignore_water && ref_m0 == HF_PHASE_WATER)) {
        float x00 = lerp(c[0].d0, c[1].d0, f.x);
        float x10 = lerp(c[2].d0, c[3].d0, f.x);
        float x01 = lerp(c[4].d0, c[5].d0, f.x);
        float x11 = lerp(c[6].d0, c[7].d0, f.x);
        out_d = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z) + ext;
        out_m = ref_m0;
        return;
    }

    // Multi-phase exact per-phase trilinear reconstruction across up to 3 candidate phases!
    std::array<uint, 3> cands;
    cands[0] = PT_EMPTY_PHASE; cands[1] = PT_EMPTY_PHASE; cands[2] = PT_EMPTY_PHASE;
    uint nc = 0u;
    for (uint ci = 0u; ci < 8u; ci++) {
        uint mm = c[ci].m0;
        if (ignore_water && mm == HF_PHASE_WATER) mm = c[ci].m1;
        if (mm == PT_EMPTY_PHASE || (ignore_water && mm == HF_PHASE_WATER)) continue;
        bool exists = false;
        for (uint k = 0u; k < nc; k++) {
            if (cands[k] == mm) exists = true;
        }
        if (!exists && nc < 3u) cands[nc++] = mm;
    }

    float best_d = PT_INF;
    uint best_m = HF_PHASE_CLAY;
    for (uint k = 0u; k < nc; k++) {
        uint pm = cands[k];
        std::array<float, 8> vals;
        for (uint ci = 0u; ci < 8u; ci++) {
            if (c[ci].m0 == pm) vals[ci] = c[ci].d0;
            else if (c[ci].m1 == pm) vals[ci] = c[ci].d1;
            else vals[ci] = max(c[ci].d1, abs(c[ci].d0));
        }
        float x00 = lerp(vals[0], vals[1], f.x);
        float x10 = lerp(vals[2], vals[3], f.x);
        float x01 = lerp(vals[4], vals[5], f.x);
        float x11 = lerp(vals[6], vals[7], f.x);
        float dk = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z);
        if (dk < best_d) {
            best_d = dk;
            best_m = pm;
        }
    }
    out_d = best_d + ext;
    out_m = best_m;
}

// Unified Hybrid PhaseTree Evaluation: Static PhaseBrick + Rotating Gears + Dynamic OGC Bodies!
inline HybridHit eval_hybrid_scene(
    float3 p,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    uint gear_count,
    float sim_time,
    Buffer<float4>& body_bsphere,
    Buffer<uint4>& body_meta,
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    uint num_bodies,
    bool ignore_water) {

    HybridHit res;
    res.d = PT_INF;
    res.phase_id = HF_PHASE_CLAY;
    res.wetness = 0.0f;
    res.firing = 0.0f;
    res.pressure = 0.0f;
    res.kintsugi_mix = 0.0f;
    res.is_dynamic = false;
    res.is_water_or_glass = false;

    // 1. Static/Sculpted Sparse PhaseBrick
    float d_st = PT_INF;
    uint m_st = HF_PHASE_CLAY;
    float pw_st = 0.0f;
    float pe_st = 0.0f;
    sample_static_render(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, ignore_water, d_st, m_st, pw_st, pe_st);

    res.d = d_st;
    res.phase_id = m_st;
    res.wetness = pw_st;
    res.firing = pe_st;
    res.is_water_or_glass = (m_st == HF_PHASE_WATER || m_st == HF_PHASE_GLASS);

    // 2. Kinematic Rotating Brass Gears (crisp PhaseTree Over!)
    GearSample gs = eval_kinematic_gears(p, gear_pose, gear_geom, gear_axis, gear_count, sim_time);
    if (gs.d < res.d) {
        res.d = gs.d;
        res.phase_id = HF_PHASE_BRASS;
        res.wetness = pw_st;
        res.firing = pe_st;
        res.is_dynamic = false;
        res.is_water_or_glass = false;
    }

    // 3. Dynamic OGC Physics Bodies (2-Level Body Bounding-Sphere Hierarchy!)
    uint nb = min(num_bodies, OGC_MAX_BODIES);
    for (uint b = 0u; b < nb; b++) {
        float4 bs = body_bsphere.read(b);
        if (bs.w <= 1e-4f) continue;
        float d_bound = length(p - bs.xyz) - bs.w;
        // Skip entire body cleanly if outside bounding sphere + meniscus margin!
        if (d_bound > res.d + 0.16f) continue;

        uint4 bm = body_meta.read(b);
        uint p_start = bm.x;
        uint p_cnt = bm.y;
        uint bflags = bm.w;

        // Smooth-union primitives within a soft clay / thin-shell body; crisp union for rigid hats/gears
        float body_k = ((bflags & BODY_FLAG_SOFT_CLAY) != 0u) ? 0.068f
                     : (((bflags & BODY_FLAG_THIN_SHELL) != 0u) ? 0.055f : 0.032f);

        float bd = PT_INF;
        uint b_phase = bm.z;
        float b_wet = 0.0f;
        float b_fire = 0.0f;
        float b_press = 0.0f;
        float b_kint = 0.0f;
        float w_sum = 0.0f;

        for (uint k = 0u; k < p_cnt; k++) {
            float4 pa = rprim_a.read(p_start + k);
            float4 pb = rprim_b.read(p_start + k);
            float4 pm = rprim_meta.read(p_start + k);

            float dp = PT_INF;
            float t_cap = 0.0f;
            if (pb.w < 0.0f) {
                dp = length(p - pa.xyz) - pa.w;
            } else {
                dp = sd_capsule_t(p, pa.xyz, pb.xyz, pa.w, pb.w, t_cap);
            }

            if (k == 0u) {
                bd = dp;
            } else {
                bd = op_su(bd, dp, body_k);
            }

            // Distance-weighted material attributes (wetness, firing, pressure, kintsugi fracture glow)
            float w = exp(-max(dp, 0.0f) * 8.0f);
            b_wet += w * pm.y;
            b_fire += w * pm.z;
            b_press += w * pm.w;
            if (pb.w < -1.5f && dp < 0.12f) {
                b_kint = max(b_kint, smoothstep(0.12f, 0.0f, abs(dp)));
            }
            w_sum += w;
            if (dp < bd + 0.04f) {
                b_phase = uint(pm.x + 0.5f);
            }
        }

        if (w_sum > 1e-6f) {
            b_wet /= w_sum;
            b_fire /= w_sum;
            b_press /= w_sum;
        }

        // OGC Contact-Pressure-Modulated PhaseTree ContactSmooth / PhaseSmoothOver Meniscus!
        // When a wet soft-clay OGC body presses hard into CLAY terrain, OGC prevents clipping while
        // PhaseTree dynamically grows a glistening wet clay meniscus fillet proportional to F_n * wetness!
        bool allow_meniscus = ((bflags & BODY_FLAG_MENISCUS_BLEND) != 0u)
                           && !res.is_dynamic
                           && (res.phase_id == HF_PHASE_CLAY)
                           && (b_fire < 0.70f);
        if (allow_meniscus) {
            float press_n = clamp(b_press / 35.0f, 0.0f, 1.0f);
            float wet_eff = max(b_wet, pw_st);
            float k_men = 0.14f * press_n * (0.25f + 0.75f * wet_eff);
            if (k_men > 0.008f) {
                float d_blend = op_su(res.d, bd, k_men);
                if (bd < res.d + k_men * 1.15f) {
                    float mix_t = clamp(0.5f + 0.5f * (res.d - bd) / max(k_men * 2.0f, 1e-4f), 0.0f, 1.0f);
                    res.d = d_blend;
                    if (mix_t > 0.35f) {
                        res.phase_id = b_phase;
                        res.is_dynamic = true;
                    }
                    res.wetness = max(res.wetness, lerp(pw_st, b_wet, mix_t));
                    res.firing = lerp(res.firing, b_fire, mix_t);
                    res.pressure = max(res.pressure, b_press * mix_t);
                    res.kintsugi_mix = max(res.kintsugi_mix, b_kint * mix_t);
                    res.is_water_or_glass = false;
                    continue;
                }
            }
        }

        // Standard crisp PhaseTree Over (zero bleeding, exact contact boundary!)
        if (bd < res.d) {
            res.d = bd;
            res.phase_id = b_phase;
            res.wetness = max(b_wet, pw_st * 0.65f);
            res.firing = b_fire;
            res.pressure = b_press;
            res.kintsugi_mix = b_kint;
            res.is_dynamic = true;
            res.is_water_or_glass = (b_phase == HF_PHASE_GLASS || b_phase == HF_PHASE_WATER);
        }
    }

    return res;
}

inline float3 eval_hybrid_normal(
    float3 p,
    float eps,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    uint gear_count,
    float sim_time,
    Buffer<float4>& body_bsphere,
    Buffer<uint4>& body_meta,
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    uint num_bodies,
    bool ignore_water) {

    float d0 = eval_hybrid_scene(p + float3( eps, -eps, -eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, ignore_water).d;
    float d1 = eval_hybrid_scene(p + float3(-eps, -eps,  eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, ignore_water).d;
    float d2 = eval_hybrid_scene(p + float3(-eps,  eps, -eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, ignore_water).d;
    float d3 = eval_hybrid_scene(p + float3( eps,  eps,  eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, ignore_water).d;
    float3 n = float3(1.0f, -1.0f, -1.0f) * d0
             + float3(-1.0f, -1.0f, 1.0f) * d1
             + float3(-1.0f, 1.0f, -1.0f) * d2
             + float3(1.0f, 1.0f, 1.0f) * d3;
    float nl = length(n);
    return (nl > 1e-6f) ? (n / nl) : float3(0.0f, 1.0f, 0.0f);
}

inline float eval_hybrid_shadow(
    float3 ro,
    float3 rd,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    uint gear_count,
    float sim_time,
    Buffer<float4>& body_bsphere,
    Buffer<uint4>& body_meta,
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    uint num_bodies) {

    float res = 1.0f;
    float t = 0.08f;
    for (uint s = 0u; s < 32u; s++) {
        float3 p = ro + rd * t;
        HybridHit h = eval_hybrid_scene(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks,
            gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, true);
        if (h.d < 0.004f) return 0.12f;
        res = min(res, 7.0f * h.d / t);
        t += clamp(h.d, 0.04f, 0.55f);
        if (t > 9.5f) break;
    }
    return clamp(res, 0.12f, 1.0f);
}

inline float eval_hybrid_ao(
    float3 p,
    float3 n,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    uint gear_count,
    float sim_time,
    Buffer<float4>& body_bsphere,
    Buffer<uint4>& body_meta,
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    uint num_bodies) {

    float occ = 0.0f;
    float sca = 1.0f;
    for (uint i = 1u; i <= 5u; i++) {
        float h = 0.08f * float(i) * float(i) * 0.55f;
        float d = eval_hybrid_scene(p + n * h, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks,
            gear_pose, gear_geom, gear_axis, gear_count, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, num_bodies, true).d;
        occ += (h - d) * sca;
        sca *= 0.68f;
    }
    return clamp(1.0f - 1.45f * occ, 0.18f, 1.0f);
}

inline float3 shade_hybrid_hit(
    float3 p,
    float3 n,
    float3 v,
    HybridHit h,
    float shadow,
    float ao,
    uint viz_mode,
    float stop_motion_seed) {

    if (viz_mode == 1u) {
        // Physics Telemetry Mode 1: OGC Contact Pressure Heatmap (cool porcelain -> blazing gold contact!)
        float pr = clamp(h.pressure / 55.0f, 0.0f, 1.0f);
        float3 base = h.is_dynamic ? float3(0.24f, 0.42f, 0.68f) : float3(0.22f, 0.24f, 0.28f);
        float3 heat = lerp(float3(0.95f, 0.52f, 0.10f), float3(1.0f, 0.96f, 0.42f), pr);
        float ndl = 0.35f + 0.65f * max(dot(n, normalize(float3(0.55f, 0.75f, 0.40f))), 0.0f);
        return lerp(base * ndl * ao, heat, smoothstep(0.02f, 0.85f, pr));
    }
    if (viz_mode == 2u) {
        // Physics Telemetry Mode 2: "泥土三性" Wetness (Blue) vs Kiln Firing Cure (Orange->Jade)
        float3 dry = float3(0.55f, 0.48f, 0.42f);
        float3 wet_c = float3(0.10f, 0.56f, 0.92f);
        float3 fire_c = lerp(float3(0.96f, 0.38f, 0.08f), float3(0.42f, 0.86f, 0.72f), smoothstep(0.65f, 1.0f, h.firing));
        float3 c = lerp(dry, wet_c, clamp(h.wetness, 0.0f, 1.0f));
        c = lerp(c, fire_c, clamp(h.firing, 0.0f, 1.0f));
        float ndl = 0.35f + 0.65f * max(dot(n, normalize(float3(0.55f, 0.75f, 0.40f))), 0.0f);
        return c * ndl * ao;
    }

    // Beauty PBR + HatFactory Distance-Driven & Thermal-Humidity Dynamic Shading!
    PhaseMaterial mat = get_phase_material(2u, h.phase_id, p, n, h.wetness, h.firing, 0.0f, true);

    if (h.is_dynamic && h.phase_id == HF_PHASE_CLAY) {
        // Subtle 12fps handcrafted clay thumbprint micro-variation!
        float fp = sin(length((p.xy + float2(stop_motion_seed * 0.37f)) * 20.0f + float2(pt_value_noise3(p * 4.5f) * 3.5f))) * 0.032f;
        float3 raw_clay = float3(0.70f + fp, 0.53f + fp * 0.8f, 0.41f);
        float3 wet_clay = float3(0.22f, 0.16f, 0.12f);
        float3 kiln_terra = float3(0.72f, 0.30f, 0.16f);
        float3 cured_celadon = float3(0.54f, 0.76f, 0.70f);

        float w = smoothstep(0.05f, 0.92f, h.wetness);
        float f = clamp(h.firing, 0.0f, 1.0f);

        // Morph smoothly: Wet Mud -> Raw Terracotta -> Glowing Kiln Red -> Hard Glazed Ceramic!
        float3 col = lerp(raw_clay, wet_clay, w * 0.78f);
        col = lerp(col, kiln_terra, smoothstep(0.10f, 0.65f, f));
        col = lerp(col, cured_celadon, smoothstep(0.68f, 1.0f, f) * 0.72f);

        // Glowing Kintsugi seam where a brittle edge fractured!
        col = lerp(col, float3(0.98f, 0.78f, 0.28f), h.kintsugi_mix);

        mat.albedo = col;
        mat.roughness = lerp(lerp(0.84f, 0.16f, w), 0.18f, smoothstep(0.55f, 1.0f, f));
        mat.clearcoat = max(w * 0.70f, smoothstep(0.55f, 1.0f, f) * 0.90f);
        mat.metallic = h.kintsugi_mix * 0.92f;
        // Mid-firing kiln ember glow (fades once fully cooled/glazed!)
        float glow_band = smoothstep(0.15f, 0.55f, f) * (1.0f - 0.55f * smoothstep(0.82f, 1.0f, f));
        mat.emissive = float3(1.25f, 0.34f, 0.05f) * glow_band * 0.45f
                     + float3(0.95f, 0.55f, 0.10f) * h.kintsugi_mix * 0.55f;
    } else if (h.is_dynamic && h.kintsugi_mix > 0.05f) {
        mat.albedo = lerp(mat.albedo, float3(0.98f, 0.78f, 0.28f), h.kintsugi_mix);
        mat.metallic = max(mat.metallic, h.kintsugi_mix * 0.92f);
        mat.emissive += float3(0.95f, 0.55f, 0.10f) * h.kintsugi_mix * 0.45f;
    }

    return evaluate_pbr_lighting(p, n, v, mat, shadow, ao, 2u);
}

[[kernel_2d(8, 8)]] int kernel(
    Image<float>& out_img,
    // Static Sparse PhaseBrick
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    // Kinematic Gears
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    // Dynamic OGC Bodies
    Buffer<float4>& body_bsphere,
    Buffer<uint4>& body_meta,
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    // Camera & Render Config
    float3 cam_pos,
    float3 cam_target,
    float4 cam_fov_wh,               // x=fov_rad, y=width, z=height, w=stop_motion_seed
    uint4 render_cfg,                // x=max_bricks, y=gear_count, z=num_bodies, w=viz_mode
    float sim_time) {

    uint2 px = dispatch_id().xy;
    uint W = uint(cam_fov_wh.y);
    uint H = uint(cam_fov_wh.z);
    if (px.x >= W || px.y >= H) return 0;

    float2 uv = (float2(px) + 0.5f) / float2(float(W), float(H));
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float aspect = float(W) / float(H);

    float3 fwd = normalize(cam_target - cam_pos);
    float3 right = normalize(cross(fwd, float3(0.0f, 1.0f, 0.0f)));
    float3 up = cross(right, fwd);
    float tan_half = tan(cam_fov_wh.x * 0.5f);
    float3 rd = normalize(fwd + right * (ndc.x * aspect * tan_half) + up * (ndc.y * tan_half));
    float3 ro = cam_pos;

    // Intersect expanded scene AABB
    float3 ebmin = bmin - float3(1.5f);
    float3 ebmax = bmax + float3(2.5f);
    float3 inv_d = float3(
        (abs(rd.x) > 1e-7f) ? (1.0f / rd.x) : 1e7f,
        (abs(rd.y) > 1e-7f) ? (1.0f / rd.y) : 1e7f,
        (abs(rd.z) > 1e-7f) ? (1.0f / rd.z) : 1e7f
    );
    float3 t0 = (ebmin - ro) * inv_d;
    float3 t1 = (ebmax - ro) * inv_d;
    float t_near = max(max(min(t0.x, t1.x), min(t0.y, t1.y)), max(min(t0.z, t1.z), 0.05f));
    float t_far = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), max(max(t0.z, t1.z), 0.0f));

    float3 color = sample_studio_sky(rd, 2u);
    bool hit_any = false;
    float t_hit = t_near;
    HybridHit hit_data;

    if (t_far > t_near) {
        float t = t_near;
        for (uint s = 0u; s < 160u; s++) {
            float3 p = ro + rd * t;
            HybridHit h = eval_hybrid_scene(
                p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
                gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time,
                body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z, false
            );
            float eps_hit = max(0.0022f, 0.00045f * t);
            if (h.d < eps_hit) {
                hit_any = true;
                t_hit = t;
                hit_data = h;
                break;
            }
            t += max(h.d * 0.85f, 0.008f);
            if (t > t_far) break;
        }
    }

    if (hit_any) {
        float3 p = ro + rd * t_hit;
        float eps_n = max(0.006f, 0.0012f * t_hit);
        float3 n = eval_hybrid_normal(
            p, eps_n, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
            gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time,
            body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z, false
        );
        float3 v = -rd;

        if (hit_data.phase_id == HF_PHASE_WATER && render_cfg.w == 0u) {
            // Translucent shallow water refraction + Fresnel reflection (PhaseTree signature!)
            float fresnel = 0.04f + 0.96f * pow(1.0f - max(dot(n, v), 0.0f), 5.0f);
            float3 refl_col = sample_studio_sky(reflect(rd, n), 2u);
            float3 r_rd = pt_refract(rd, n, 1.0f / 1.333f);
            if (length(r_rd) < 1e-4f) r_rd = rd;

            // March underwater (ignoring water phase) to hit submerged clay bed or submerged OGC body!
            float t_sub = 0.04f;
            bool sub_hit = false;
            HybridHit sh;
            for (uint k = 0u; k < 64u; k++) {
                float3 sp = p + r_rd * t_sub;
                sh = eval_hybrid_scene(sp, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
                    gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time,
                    body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z, true);
                if (sh.d < 0.004f) { sub_hit = true; break; }
                t_sub += max(sh.d * 0.85f, 0.01f);
                if (t_sub > 4.0f) break;
            }
            float3 sub_col = float3(0.08f, 0.22f, 0.28f);
            if (sub_hit) {
                float3 sp = p + r_rd * t_sub;
                float3 sn = eval_hybrid_normal(sp, 0.01f, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
                    gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time,
                    body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z, true);
                float3 lit = shade_hybrid_hit(sp, sn, -r_rd, sh, 0.72f, 0.80f, 0u, cam_fov_wh.w);
                float3 trans = exp(-float3(0.75f, 0.28f, 0.18f) * t_sub * 1.4f);
                sub_col = lit * trans;
            }
            float3 key_dir = normalize(float3(0.55f, 0.72f, 0.42f));
            float3 hvec = normalize(key_dir + v);
            float spec = pow(max(dot(n, hvec), 0.0f), 128.0f) * 1.4f;
            color = lerp(sub_col, refl_col, clamp(fresnel * 0.85f + 0.08f, 0.0f, 0.92f)) + float3(1.0f, 0.94f, 0.84f) * spec;
        } else {
            float3 key_dir = normalize(float3(0.55f, 0.72f, 0.42f));
            float shd = eval_hybrid_shadow(p + n * 0.025f, key_dir, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
                gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z);
            float ao = eval_hybrid_ao(p, n, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, render_cfg.x,
                gear_pose, gear_geom, gear_axis, render_cfg.y, sim_time, body_bsphere, body_meta, rprim_a, rprim_b, rprim_meta, render_cfg.z);
            color = shade_hybrid_hit(p, n, v, hit_data, shd, ao, render_cfg.w, cam_fov_wh.w);
        }
    } else if (rd.y < -0.001f) {
        // Subtle matte clay-workshop backdrop plane below the diorama
        float t_fl = (-1.95f - ro.y) / rd.y;
        if (t_fl > 0.0f && t_fl < 35.0f) {
            color = sample_studio_floor(ro + rd * t_fl, 2u);
        }
    }

    float3 final_rgb = (render_cfg.w == 0u) ? tonemap_agx(color) : pow(clamp(color, float3(0.0f), float3(1.0f)), float3(1.0f / 2.2f));
    out_img.write(px, float4(final_rgb, 1.0f));
    return 0;
}
