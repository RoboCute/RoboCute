// The PhaseTree (SIGGRAPH 2026) — GPU Mathematical Invariant Verifier
// Verifies across a 3D lattice (e.g. 128^3 = 2,097,152 points):
//   1) Single-Negative-Phase Invariant: at most one phi_i(p) < -1e-4
//   2) 1-Lipschitz Guarantee: ||grad phi_i(p)|| <= 1.05 near active phases
//   3) Opposite Interface Normals: n_i . n_j ~= -1.0 on partial Omega_ij

#include <phasetree/phasetree_scenes.hpp>

using namespace luisa::shader;
using namespace phasetree;

[[kernel_3d(8, 8, 8)]] int kernel(
    Buffer<uint>& out_diag,
    uint3 grid_dim,
    float3 bmin,
    float3 bmax,
    int scene_id_i,
    float4 scene_params) {

    uint scene_id = uint(scene_id_i);

    uint3 gid = dispatch_id().xyz;
    if (gid.x >= grid_dim.x || gid.y >= grid_dim.y || gid.z >= grid_dim.z) return 0;

    float3 uvw = (float3(gid) + 0.5f) / float3(grid_dim);
    float3 p = lerp(bmin, bmax, uvw);
    float3 cell_sz = (bmax - bmin) / float3(grid_dim);
    float h = min(cell_sz.x, min(cell_sz.y, cell_sz.z)) * 0.25f;

    Phase8 phi = eval_scene_multiphase(scene_id, p, scene_params);
    out_diag.atomic_fetch_add(0u, 1u); // total_samples

    // 1. Single-Negative-Phase Invariant
    uint neg_count = 0u;
    for (uint i = 0u; i < 8u; ++i) {
        if (pt8_get(phi, i) < -1e-4f) {
            neg_count += 1u;
        }
    }
    if (neg_count > 1u) {
        out_diag.atomic_fetch_add(1u, 1u); // neg_phase_violations
    }

    // 2. Active surface/interface detection & 1-Lipschitz gradient check
    float4 top2 = pt8_top2(phi);
    float d0 = top2.x;
    float d1 = top2.y;
    uint m0 = uint(top2.z + 0.5f);
    uint m1 = uint(top2.w + 0.5f);

    float band = max(cell_sz.x, max(cell_sz.y, cell_sz.z)) * 1.5f;
    if (abs(d0) < band) {
        out_diag.atomic_fetch_add(7u, 1u); // active_surface_voxels

        // Central difference gradient of primary phase m0
        float inv2h = 0.5f / h;
        float gx = (pt8_get(eval_scene_multiphase(scene_id, p + float3(h, 0.0f, 0.0f), scene_params), m0)
                  - pt8_get(eval_scene_multiphase(scene_id, p - float3(h, 0.0f, 0.0f), scene_params), m0)) * inv2h;
        float gy = (pt8_get(eval_scene_multiphase(scene_id, p + float3(0.0f, h, 0.0f), scene_params), m0)
                  - pt8_get(eval_scene_multiphase(scene_id, p - float3(0.0f, h, 0.0f), scene_params), m0)) * inv2h;
        float gz = (pt8_get(eval_scene_multiphase(scene_id, p + float3(0.0f, 0.0f, h), scene_params), m0)
                  - pt8_get(eval_scene_multiphase(scene_id, p - float3(0.0f, 0.0f, h), scene_params), m0)) * inv2h;
        float3 g0 = float3(gx, gy, gz);
        float gnorm = length(g0);

        uint g_fixed = uint(clamp(gnorm, 0.0f, 100.0f) * 10000.0f);
        out_diag.atomic_fetch_max(3u, g_fixed); // max_grad_x10000
        if (gnorm > 1.05f) {
            out_diag.atomic_fetch_add(2u, 1u); // lipschitz_violations
        }

        // 3. Opposite Interface Normal Check: when both m0 and m1 are near 0 (on partial Omega_{m0, m1})
        if (abs(d1) < band && m1 != m0 && gnorm > 0.25f) {
            float g1x = (pt8_get(eval_scene_multiphase(scene_id, p + float3(h, 0.0f, 0.0f), scene_params), m1)
                       - pt8_get(eval_scene_multiphase(scene_id, p - float3(h, 0.0f, 0.0f), scene_params), m1)) * inv2h;
            float g1y = (pt8_get(eval_scene_multiphase(scene_id, p + float3(0.0f, h, 0.0f), scene_params), m1)
                       - pt8_get(eval_scene_multiphase(scene_id, p - float3(0.0f, h, 0.0f), scene_params), m1)) * inv2h;
            float g1z = (pt8_get(eval_scene_multiphase(scene_id, p + float3(0.0f, 0.0f, h), scene_params), m1)
                       - pt8_get(eval_scene_multiphase(scene_id, p - float3(0.0f, 0.0f, h), scene_params), m1)) * inv2h;
            float3 g1 = float3(g1x, g1y, g1z);
            float g1norm = length(g1);
            if (g1norm > 0.25f) {
                float ndot = dot(g0 / gnorm, g1 / g1norm);
                out_diag.atomic_fetch_add(4u, 1u); // interface_samples
                // Accumulate (-ndot) scaled to [0..1000] for mean computation
                uint neg_dot_q = uint(clamp(-ndot, 0.0f, 1.0f) * 1000.0f + 0.5f);
                out_diag.atomic_fetch_add(6u, neg_dot_q);
                if (ndot > -0.90f) {
                    out_diag.atomic_fetch_add(5u, 1u); // normal_mismatch_count
                }
            }
        }
    }
    return 0;
}
