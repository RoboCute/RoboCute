// Sparse Top-2 PhaseBrick Renderer (Optimization 3: Direct HF WorldBrickField Bridge)
// Key Algorithmic Contribution:
//   - Traverses 32^3..64^3 TopGrid via coarse empty/uniform skipping + 3D DDA
//   - Inside allocated 10^3 Top-2 bricks (8 bytes/voxel):
//       * Bulk fast-path: single trilinear interpolation of d0 when all 8 corners agree on m0
//       * Multi-phase interface path: exact per-phase trilinear reconstruction across up to 3 phases
//         present in the 2x2x2 voxel cell -> recovers sub-voxel sharp interfaces, exact opposite
//         normals n_i = -n_j, AND supports Multiphase Refractive Ray Marching!
//   - O(1) frame cost independent of scene phase count (4..255) and PhaseTree node count (10..5000+)!

#include <phasetree/phasetree_shading.hpp>

using namespace luisa::shader;
using namespace phasetree;

struct SampledPhaseCell {
    float d0;          // smallest phase distance
    float d1;          // second-smallest phase distance
    uint m0;           // primary phase ID
    uint m1;           // secondary phase ID
    float prox_water;
    float prox_ember;
    bool is_uniform;
    float safe_step;   // conservative step to nearest surface/interface
};

inline bool intersect_aabb(float3 ro, float3 rd, float3 bmin, float3 bmax, float& t_near, float& t_far) {
    float3 inv_d = float3(
        (abs(rd.x) > 1e-7f) ? (1.0f / rd.x) : 1e7f,
        (abs(rd.y) > 1e-7f) ? (1.0f / rd.y) : 1e7f,
        (abs(rd.z) > 1e-7f) ? (1.0f / rd.z) : 1e7f
    );
    float3 t0 = (bmin - ro) * inv_d;
    float3 t1 = (bmax - ro) * inv_d;
    float3 tmin = min(t0, t1);
    float3 tmax = max(t0, t1);
    t_near = max(max(tmin.x, tmin.y), max(tmin.z, 0.0f));
    t_far = min(min(tmax.x, tmax.y), tmax.z);
    return t_far >= t_near;
}

// Smooth trilinear sampling of the TopGrid brick-center coarse SDF (eliminates brick-grid AO/Shadow artifacts!)
inline float sample_coarse_sdf_trilinear(
    float3 p,
    Buffer<float>& coarse_sdf,
    uint3 top_dim,
    float3 bmin,
    float3 bmax) {

    float3 rel = (p - bmin) / (bmax - bmin);
    float3 g = rel * float3(top_dim) - 0.5f;
    int3 c0 = int3(int(floor(g.x)), int(floor(g.y)), int(floor(g.z)));
    float3 f = clamp(g - float3(c0), float3(0.0f), float3(1.0f));
    int3 mx = int3(int(top_dim.x) - 1, int(top_dim.y) - 1, int(top_dim.z) - 1);
    int3 i0 = clamp(c0, int3(0), mx);
    int3 i1 = clamp(c0 + int3(1), int3(0), mx);

    uint td_x = top_dim.x;
    uint td_y = top_dim.y;
    float d000 = coarse_sdf.read(uint(i0.x) + td_x * (uint(i0.y) + td_y * uint(i0.z)));
    float d100 = coarse_sdf.read(uint(i1.x) + td_x * (uint(i0.y) + td_y * uint(i0.z)));
    float d010 = coarse_sdf.read(uint(i0.x) + td_x * (uint(i1.y) + td_y * uint(i0.z)));
    float d110 = coarse_sdf.read(uint(i1.x) + td_x * (uint(i1.y) + td_y * uint(i0.z)));
    float d001 = coarse_sdf.read(uint(i0.x) + td_x * (uint(i0.y) + td_y * uint(i1.z)));
    float d101 = coarse_sdf.read(uint(i1.x) + td_x * (uint(i0.y) + td_y * uint(i1.z)));
    float d011 = coarse_sdf.read(uint(i0.x) + td_x * (uint(i1.y) + td_y * uint(i1.z)));
    float d111 = coarse_sdf.read(uint(i1.x) + td_x * (uint(i1.y) + td_y * uint(i1.z)));

    float x00 = lerp(d000, d100, f.x);
    float x10 = lerp(d010, d110, f.x);
    float x01 = lerp(d001, d101, f.x);
    float x11 = lerp(d011, d111, f.x);
    float interp = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z);

    // If p is outside [bmin, bmax], add Euclidean distance to the bounding box!
    float3 clamped_p = clamp(p, bmin, bmax);
    return interp + length(p - clamped_p);
}

inline SampledPhaseCell sample_phasebrick(
    float3 p,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks) {

    SampledPhaseCell res;
    res.d0 = PT_INF;
    res.d1 = PT_INF;
    res.m0 = PT_EMPTY_PHASE;
    res.m1 = PT_EMPTY_PHASE;
    res.prox_water = 0.0f;
    res.prox_ember = 0.0f;
    res.is_uniform = true;
    res.safe_step = 1.0f;

    float3 world_sz = bmax - bmin;
    float3 rel = (p - bmin) / world_sz;
    if (any(rel < float3(0.0f)) || any(rel >= float3(1.0f))) {
        return res;
    }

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
    float voxel_sz = max(brick_sz.x, max(brick_sz.y, brick_sz.z)) * 0.125f;

    if (entry == 0xFFFFFFFFu) {
        // Uniform empty brick! Brick center stores true min_phase -> subtract half_diag for strict lower bound!
        float cd = coarse_sdf.read(flat_idx);
        float safe_d = max(cd - half_diag, 0.0f);
        res.d0 = max(cd, 0.0f);
        res.m0 = PT_EMPTY_PHASE;
        res.safe_step = safe_d;
        return res;
    }
    if ((entry & 0x80000000u) != 0u) {
        // Uniform solid brick!
        uint solid_m = entry & 0x7FFFFFFFu;
        float cd = abs(coarse_sdf.read(flat_idx));
        float safe_d = max(cd - half_diag, 0.0f);
        res.d0 = -max(cd, 1e-4f);
        res.d1 = max(cd, 1e-4f);
        res.m0 = solid_m;
        res.m1 = PT_EMPTY_PHASE;
        res.safe_step = safe_d;
        return res;
    }

    // Allocated 10^3 brick! Local coordinates in [0, 8) -> padded [1, 9)
    res.is_uniform = false;
    float3 local_f = (bf - float3(bid)) * 8.0f;
    int3 c0 = int3(
        clamp(int(floor(local_f.x)), 0, 7),
        clamp(int(floor(local_f.y)), 0, 7),
        clamp(int(floor(local_f.z)), 0, 7)
    );
    float3 f = clamp(local_f - float3(c0), float3(0.0f), float3(1.0f));
    uint px = uint(c0.x + 1);
    uint py = uint(c0.y + 1);
    uint pz = uint(c0.z + 1);
    uint base = entry * 1000u;

    UnpackedPhaseVoxel v000 = unpack_phase_voxel(brick_pool.read(base + (px + 0u) + 10u * ((py + 0u) + 10u * (pz + 0u))));
    UnpackedPhaseVoxel v100 = unpack_phase_voxel(brick_pool.read(base + (px + 1u) + 10u * ((py + 0u) + 10u * (pz + 0u))));
    UnpackedPhaseVoxel v010 = unpack_phase_voxel(brick_pool.read(base + (px + 0u) + 10u * ((py + 1u) + 10u * (pz + 0u))));
    UnpackedPhaseVoxel v110 = unpack_phase_voxel(brick_pool.read(base + (px + 1u) + 10u * ((py + 1u) + 10u * (pz + 0u))));
    UnpackedPhaseVoxel v001 = unpack_phase_voxel(brick_pool.read(base + (px + 0u) + 10u * ((py + 0u) + 10u * (pz + 1u))));
    UnpackedPhaseVoxel v101 = unpack_phase_voxel(brick_pool.read(base + (px + 1u) + 10u * ((py + 0u) + 10u * (pz + 1u))));
    UnpackedPhaseVoxel v011 = unpack_phase_voxel(brick_pool.read(base + (px + 0u) + 10u * ((py + 1u) + 10u * (pz + 1u))));
    UnpackedPhaseVoxel v111 = unpack_phase_voxel(brick_pool.read(base + (px + 1u) + 10u * ((py + 1u) + 10u * (pz + 1u))));

    // Trilinear env proximity (always smooth scalar)
    float w00 = lerp(v000.prox_a, v100.prox_a, f.x);
    float w10 = lerp(v010.prox_a, v110.prox_a, f.x);
    float w01 = lerp(v001.prox_a, v101.prox_a, f.x);
    float w11 = lerp(v011.prox_a, v111.prox_a, f.x);
    res.prox_water = lerp(lerp(w00, w10, f.y), lerp(w01, w11, f.y), f.z);

    float e00 = lerp(v000.prox_b, v100.prox_b, f.x);
    float e10 = lerp(v010.prox_b, v110.prox_b, f.x);
    float e01 = lerp(v001.prox_b, v101.prox_b, f.x);
    float e11 = lerp(v011.prox_b, v111.prox_b, f.x);
    res.prox_ember = lerp(lerp(e00, e10, f.y), lerp(e01, e11, f.y), f.z);

    // Check Bulk Fast-Path: all 8 corners share identical primary phase m0 AND secondary m1 is far!
    uint m_ref = v000.m0;
    bool same_m0 = (v100.m0 == m_ref) && (v010.m0 == m_ref) && (v110.m0 == m_ref)
                && (v001.m0 == m_ref) && (v101.m0 == m_ref) && (v011.m0 == m_ref) && (v111.m0 == m_ref);

    if (same_m0 && v000.d1 > voxel_sz * 2.5f && v111.d1 > voxel_sz * 2.5f) {
        float d00 = lerp(v000.d0, v100.d0, f.x);
        float d10 = lerp(v010.d0, v110.d0, f.x);
        float d01 = lerp(v001.d0, v101.d0, f.x);
        float d11 = lerp(v011.d0, v111.d0, f.x);
        float d = lerp(lerp(d00, d10, f.y), lerp(d01, d11, f.y), f.z);
        res.d0 = d;
        res.d1 = min(v000.d1, v111.d1);
        res.m0 = m_ref;
        res.m1 = v000.m1;
        res.safe_step = min(abs(d), abs(res.d1));
        return res;
    }

    // Multi-Phase Interface Path: gather up to 3 distinct candidate phase IDs across 8 corners
    // and perform EXACT per-phase trilinear interpolation!
    uint cand0 = v000.m0;
    uint cand1 = v000.m1;
    uint cand2 = PT_EMPTY_PHASE;

    // Scan remaining corners for a 3rd distinct primary phase (handles triple junctions!)
    std::array<uint, 7> corner_m;
    corner_m[0] = v100.m0; corner_m[1] = v010.m0; corner_m[2] = v110.m0;
    corner_m[3] = v001.m0; corner_m[4] = v101.m0; corner_m[5] = v011.m0; corner_m[6] = v111.m0;
    for (uint ci = 0u; ci < 7u; ++ci) {
        uint cm = corner_m[ci];
        if (cm != cand0 && cm != cand1) {
            cand2 = cm;
            break;
        }
    }

    float best0 = PT_INF;
    float best1 = PT_INF;
    uint bm0 = cand0;
    uint bm1 = cand1;

    std::array<uint, 3> cands;
    cands[0] = cand0; cands[1] = cand1; cands[2] = cand2;
    for (uint k = 0u; k < 3u; ++k) {
        uint cm = cands[k];
        if (cm == PT_EMPTY_PHASE) continue;
        float c000 = corner_phase_dist(v000, cm, voxel_sz);
        float c100 = corner_phase_dist(v100, cm, voxel_sz);
        float c010 = corner_phase_dist(v010, cm, voxel_sz);
        float c110 = corner_phase_dist(v110, cm, voxel_sz);
        float c001 = corner_phase_dist(v001, cm, voxel_sz);
        float c101 = corner_phase_dist(v101, cm, voxel_sz);
        float c011 = corner_phase_dist(v011, cm, voxel_sz);
        float c111 = corner_phase_dist(v111, cm, voxel_sz);

        float x00 = lerp(c000, c100, f.x);
        float x10 = lerp(c010, c110, f.x);
        float x01 = lerp(c001, c101, f.x);
        float x11 = lerp(c011, c111, f.x);
        float val = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z);

        if (val < best0) {
            best1 = best0;
            bm1 = bm0;
            best0 = val;
            bm0 = cm;
        } else if (val < best1) {
            best1 = val;
            bm1 = cm;
        }
    }

    res.d0 = best0;
    res.d1 = best1;
    res.m0 = bm0;
    res.m1 = bm1;
    res.safe_step = min(abs(best0), abs(best1));
    return res;
}

// Evaluate specific phase `target_m` inside PhaseBrick for artifact-free interface normals!
inline float sample_specific_phase(
    float3 p,
    uint target_m,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks) {

    SampledPhaseCell s = sample_phasebrick(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
    if (s.is_uniform && s.m0 == PT_EMPTY_PHASE) {
        return sample_coarse_sdf_trilinear(p, coarse_sdf, top_dim, bmin, bmax);
    }
    if (s.m0 == target_m) return s.d0;
    if (s.m1 == target_m) return s.d1;
    return max(s.d1, 0.0f);
}

inline float3 eval_phasebrick_normal(
    float3 p,
    uint target_m,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    float eps) {

    float3 k0 = float3( 1.0f, -1.0f, -1.0f);
    float3 k1 = float3(-1.0f, -1.0f,  1.0f);
    float3 k2 = float3(-1.0f,  1.0f, -1.0f);
    float3 k3 = float3( 1.0f,  1.0f,  1.0f);
    float d0 = sample_specific_phase(p + k0 * eps, target_m, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
    float d1 = sample_specific_phase(p + k1 * eps, target_m, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
    float d2 = sample_specific_phase(p + k2 * eps, target_m, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
    float d3 = sample_specific_phase(p + k3 * eps, target_m, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
    float3 g = k0 * d0 + k1 * d1 + k2 * d2 + k3 * d3;
    float len = length(g);
    return (len > 1e-6f) ? (g / len) : float3(0.0f, 1.0f, 0.0f);
}

inline bool trace_phasebrick_segment(
    float3 ro,
    float3 rd,
    float t_max,
    uint start_phase,
    float omega,
    float base_eps,
    uint max_steps,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    float& out_t,
    uint& out_steps,
    uint& out_new_phase,
    SampledPhaseCell& out_cell) {

    float t_near = 0.0f;
    float t_far = 0.0f;
    if (!intersect_aabb(ro, rd, bmin, bmax, t_near, t_far)) {
        out_steps = 1u;
        out_t = t_max;
        out_new_phase = start_phase;
        return false;
    }

    float t_end = min(t_far, t_max);
    float t = t_near + 0.0005f;
    float t_prev = t;
    float prev_r = 0.0f;
    float prev_step = 0.0f;
    bool use_relax = omega > 1.01f;

    float3 world_sz = bmax - bmin;
    float3 brick_sz = world_sz / float3(top_dim);
    float3 inv_rd = float3(
        (abs(rd.x) > 1e-7f) ? (1.0f / rd.x) : 1e7f,
        (abs(rd.y) > 1e-7f) ? (1.0f / rd.y) : 1e7f,
        (abs(rd.z) > 1e-7f) ? (1.0f / rd.z) : 1e7f
    );

    for (uint i = 0u; i < max_steps && t < t_end; ++i) {
        out_steps = i + 1u;
        float3 p = ro + rd * t;
        SampledPhaseCell cell = sample_phasebrick(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
        uint cur = (cell.d0 < 0.0f) ? cell.m0 : PT_EMPTY_PHASE;
        float r = (start_phase == PT_EMPTY_PHASE) ? max(cell.d0, 0.0f) : cell.safe_step;

        if (use_relax && prev_step > prev_r && (prev_r + r) < prev_step) {
            t -= (prev_step - prev_r);
            prev_step = 0.0f;
            prev_r = 0.0f;
            continue;
        }

        float eps = max(base_eps, t * 0.00035f);
        if (cur != start_phase || (!cell.is_uniform && r < eps)) {
            if (cur != start_phase && t > t_prev + 1e-5f) {
                // 4-iteration sub-voxel bisection to snap EXACTLY to zero-crossing!
                float lo = t_prev;
                float hi = t;
                SampledPhaseCell hi_cell = cell;
                uint hi_phase = cur;
                for (uint bi = 0u; bi < 4u; ++bi) {
                    float mid = 0.5f * (lo + hi);
                    SampledPhaseCell mc = sample_phasebrick(
                        ro + rd * mid, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
                    );
                    uint mp = (mc.d0 < 0.0f) ? mc.m0 : PT_EMPTY_PHASE;
                    if (mp != start_phase) {
                        hi = mid;
                        hi_cell = mc;
                        hi_phase = mp;
                    } else {
                        lo = mid;
                    }
                }
                out_t = hi;
                out_new_phase = hi_phase;
                out_cell = hi_cell;
                return true;
            }
            if (cur == start_phase) {
                SampledPhaseCell probe = sample_phasebrick(
                    ro + rd * (t + max(eps * 2.5f, 0.003f)),
                    top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
                );
                uint probed = (probe.d0 < 0.0f) ? probe.m0 : PT_EMPTY_PHASE;
                if (probed != start_phase) {
                    out_t = t;
                    out_new_phase = probed;
                    out_cell = probe;
                    return true;
                }
                if (start_phase == PT_EMPTY_PHASE && cell.d0 < eps * 2.0f && cell.m0 != PT_EMPTY_PHASE) {
                    out_t = t;
                    out_new_phase = cell.m0;
                    out_cell = cell;
                    return true;
                }
            } else {
                out_t = t;
                out_new_phase = cur;
                out_cell = cell;
                return true;
            }
        }

        float step = base_eps;
        if (cell.is_uniform) {
            // Exact 3D DDA exit to next brick face, combined with 1-Lipschitz coarse_sdf safe leap!
            float3 rel = (p - bmin) / brick_sz;
            float3 cell_id = floor(rel);
            float3 next_face = bmin + (cell_id + select(float3(0.0f), float3(1.0f), rd > float3(0.0f))) * brick_sz;
            float tx = (abs(rd.x) > 1e-6f) ? max((next_face.x - p.x) * inv_rd.x, 0.0f) : 1e6f;
            float ty = (abs(rd.y) > 1e-6f) ? max((next_face.y - p.y) * inv_rd.y, 0.0f) : 1e6f;
            float tz = (abs(rd.z) > 1e-6f) ? max((next_face.z - p.z) * inv_rd.z, 0.0f) : 1e6f;
            float t_exit = min(tx, min(ty, tz)) + 0.0008f;
            step = max(cell.safe_step, t_exit);
            prev_r = step;
            prev_step = step;
        } else {
            float eff_omega = (use_relax && r > eps * 8.0f) ? omega : 1.0f;
            step = max(r * eff_omega, base_eps);
            prev_r = r;
            prev_step = step;
        }
        t_prev = t;
        t += step;
        if (t >= t_end && use_relax && prev_step > prev_r && (t_prev + prev_r) < t_end) {
            t = t_prev + prev_r;
            prev_step = 0.0f;
            prev_r = 0.0f;
        }
    }

    out_t = t;
    out_new_phase = start_phase;
    return false;
}

inline float trace_phasebrick_shadow(
    uint scene_id,
    float3 ro,
    float3 rd,
    float max_t,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks) {

    float res = 1.0f;
    float t = 0.09f;
    for (uint i = 0u; i < 28u; ++i) {
        float3 p = ro + rd * t;
        SampledPhaseCell c = sample_phasebrick(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
        if (c.is_uniform && c.m0 == PT_EMPTY_PHASE) {
            if (c.d0 > 500.0f) break;
            // Smooth trilinear coarse distance for artifact-free soft shadows in empty space!
            float sd_smooth = max(sample_coarse_sdf_trilinear(p, coarse_sdf, top_dim, bmin, bmax), 0.04f);
            res = min(res, 10.0f * sd_smooth / t);
            t += clamp(sd_smooth, 0.05f, 0.85f);
            if (t > max_t) break;
            continue;
        }
        float d = c.d0;
        // Transparent glass/water pass light through
        if ((scene_id == 0u && c.m0 == 1u) || (scene_id == 2u && (c.m0 == HF_PHASE_GLASS || c.m0 == HF_PHASE_WATER))) {
            d = c.d1;
        }
        if (d < 0.0025f) return 0.05f;
        res = min(res, 10.0f * d / t);
        t += clamp(d, 0.035f, 0.8f);
        if (t > max_t) break;
    }
    return clamp(res, 0.05f, 1.0f);
}

inline float compute_phasebrick_ao(
    float3 p,
    float3 n,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks) {

    float occ = 0.0f;
    float weight = 1.0f;
    for (uint i = 1u; i <= 5u; ++i) {
        float h = 0.06f + 0.18f * float(i);
        float3 sp = p + n * h;
        SampledPhaseCell c = sample_phasebrick(sp, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks);
        float d = c.is_uniform
            ? sample_coarse_sdf_trilinear(sp, coarse_sdf, top_dim, bmin, bmax)
            : c.d0;
        occ += max(h - d, 0.0f) * weight;
        weight *= 0.65f;
    }
    return clamp(1.0f - 1.35f * occ, 0.15f, 1.0f);
}

[[kernel_2d(16, 8)]] int kernel(
    Image<float>& out_img,
    Buffer<uint>& stats_buf,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    float3 cam_pos,
    float3 cam_target,
    uint4 config,       // x=scene_id, y=max_bricks, z=shading_mode (1=PBR, 2=Heatmap), w=flags
    float4 trace_params) { // x=focal_len, y=max_dist, z=omega, w=base_eps

    uint2 coord = dispatch_id().xy;
    uint2 size = dispatch_size().xy;
    if (coord.x >= size.x || coord.y >= size.y) return 0;

    uint scene_id = config.x;
    uint max_bricks = config.y;
    uint shading_mode = config.z;
    bool enable_floor = (config.w & 1u) != 0u;
    bool enable_refract = (config.w & 2u) != 0u;
    bool z_up = (config.w & 4u) != 0u;

    float3 ro = cam_pos;
    float3 rd = make_camera_ray(coord, size, ro, cam_target, trace_params.x, z_up);

    float3 voxel_sz_v = (bmax - bmin) / float3(top_dim * 8u);
    float normal_eps = max(voxel_sz_v.x, max(voxel_sz_v.y, voxel_sz_v.z)) * 0.55f;
    float floor_y = (scene_id == 0u) ? -3.18f : ((scene_id == 1u) ? -0.02f : -1.39f);

    uint total_steps = 0u;
    uint primary_phase = PT_EMPTY_PHASE;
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
        SampledPhaseCell hit_cell;

        float t_floor = trace_params.y;
        bool hit_floor = false;
        if (enable_floor && cur_phase == PT_EMPTY_PHASE && !z_up && cur_rd.y < -1e-4f) {
            float tf = (floor_y - cur_ro.y) / cur_rd.y;
            if (tf > 0.002f && tf < trace_params.y) {
                t_floor = tf;
                hit_floor = true;
            }
        }

        float seg_max = hit_floor ? t_floor : trace_params.y;
        uint step_budget = (bounce == 0u) ? 220u : 120u;
        bool hit_obj = trace_phasebrick_segment(
            cur_ro, cur_rd, seg_max, cur_phase, trace_params.z, trace_params.w, step_budget,
            top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks,
            t_hit, seg_steps, next_phase, hit_cell
        );
        total_steps += seg_steps;

        if (bounce == 0u && hit_obj) {
            primary_phase = next_phase;
        }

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
                float sh = trace_phasebrick_shadow(
                    scene_id, fp + fn * 0.04f, key_dir, 20.0f,
                    top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
                );
                float ao = compute_phasebrick_ao(
                    fp, fn, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
                );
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
        float3 n = float3(0.0f, 1.0f, 0.0f);
        if (next_phase != PT_EMPTY_PHASE) {
            n = eval_phasebrick_normal(hp, next_phase, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, normal_eps);
        } else if (cur_phase != PT_EMPTY_PHASE) {
            n = -eval_phasebrick_normal(hp, cur_phase, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, normal_eps);
        }
        if (dot(n, cur_rd) > 0.0f) n = -n;

        if (next_phase == PT_EMPTY_PHASE) {
            float eta = cur_ior;
            float cos_i = clamp(-dot(cur_rd, n), 0.0f, 1.0f);
            float f0 = (cur_ior - 1.0f) / (cur_ior + 1.0f);
            f0 = f0 * f0;
            float fres = f0 + (1.0f - f0) * pow(1.0f - cos_i, 5.0f);
            float3 refr = pt_refract(cur_rd, n, eta);
            if (dot(refr, refr) < 1e-4f) {
                cur_ro = hp + n * (normal_eps * 0.5f);
                cur_rd = reflect(cur_rd, n);
            } else {
                accum += throughput * fres * sample_studio_sky(reflect(cur_rd, n), scene_id) * 0.45f;
                throughput *= (1.0f - fres);
                cur_ro = hp - n * (normal_eps * 0.6f);
                cur_rd = normalize(refr);
                cur_phase = PT_EMPTY_PHASE;
                cur_ior = 1.0f;
                cur_abs = float3(0.0f);
            }
            continue;
        }

        // Lacquer bevel proximity directly from secondary phase distance d1!
        float prox_lacq = (scene_id == 2u && hit_cell.m1 == HF_PHASE_LACQUER)
            ? exp(-max(hit_cell.d1, 0.0f) / 0.16f)
            : 0.0f;

        PhaseMaterial mat = get_phase_material(
            scene_id, next_phase, hp, n,
            hit_cell.prox_water, hit_cell.prox_ember, prox_lacq, enable_refract
        );

        if (mat.transparent > 0.5f && bounce < 5u) {
            float next_ior = mat.ior;
            float eta = cur_ior / next_ior;
            float cos_i = clamp(-dot(cur_rd, n), 0.0f, 1.0f);
            float r0 = (cur_ior - next_ior) / (cur_ior + next_ior);
            r0 = r0 * r0;
            float fres = r0 + (1.0f - r0) * pow(1.0f - cos_i, 5.0f);
            float3 refl_dir = reflect(cur_rd, n);
            float3 key_dir = (scene_id == 2u)
                ? normalize(float3(0.55f, 0.72f, 0.42f))
                : normalize(float3(-0.42f, 0.75f, 0.50f));
            float spec_hl = pow(max(dot(refl_dir, key_dir), 0.0f), 96.0f) * 2.2f;
            accum += throughput * (fres * sample_studio_sky(refl_dir, scene_id) + float3(spec_hl) * 0.45f);

            float3 refr = pt_refract(cur_rd, n, eta);
            if (dot(refr, refr) < 1e-4f) {
                cur_ro = hp + n * (normal_eps * 0.5f);
                cur_rd = refl_dir;
            } else {
                throughput *= (1.0f - fres) * lerp(float3(1.0f), mat.albedo, 0.15f);
                cur_ro = hp - n * (normal_eps * 0.6f);
                cur_rd = normalize(refr);
                cur_phase = next_phase;
                cur_ior = next_ior;
                cur_abs = mat.absorption;
            }
        } else {
            float3 key_dir = (scene_id == 2u)
                ? normalize(float3(0.55f, 0.72f, 0.42f))
                : normalize(float3(-0.42f, 0.75f, 0.50f));
            float sh = trace_phasebrick_shadow(
                scene_id, hp + n * 0.04f, key_dir, 22.0f,
                top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
            );
            float ao = compute_phasebrick_ao(
                hp, n, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks
            );
            accum += throughput * evaluate_pbr_lighting(hp, n, -cur_rd, mat, sh, ao, scene_id);
            break;
        }
    }

    float3 rgb = (shading_mode == 2u) ? heatmap_steps(total_steps, 160u) : tonemap_agx(accum);
    out_img.write(coord, float4(rgb, 1.0f));
    uint packed_stat = (total_steps & 0xFFFFu) | ((primary_phase & 0xFFu) << 16u);
    stats_buf.write(coord.y * size.x + coord.x, packed_stat);
    return 0;
}
