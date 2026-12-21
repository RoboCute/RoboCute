// Sparse PhaseBrick Pass 1 — 1-Lipschitz Brick Classification & Allocation
// Exploits PhaseTree's 1-Lipschitz guarantee:
//   If min_i |phi_i(brick_center)| > R_brick + halo, then the brick contains
//   ZERO surfaces and ZERO internal phase interfaces -> allocate 0 bytes!
//   Mark TopGrid as Uniform Empty (0xFFFFFFFF) or Uniform Solid (0x80000000 | phase_id)
//   and store safe leap distance in coarse_sdf.
// Also supports incremental dirty-region classification when dirty_sphere.w > 0.

#include <phasetree/phasetree_scenes.hpp>

using namespace luisa::shader;
using namespace phasetree;

[[kernel_3d(4, 4, 4)]] int kernel(
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint4>& active_bricks,   // [slot] = uint4(bx, by, bz, brick_slot)
    Buffer<uint>& counters,         // [0]=total_allocated_bricks, [1]=dirty_bake_count, [2]=uniform_solid_bricks
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint4 scene_cfg,                // x=scene_id, y=max_bricks, z=use_dirty_mode, w=use_bytecode
    float4 scene_params,
    float4 dirty_sphere,            // xyz=brush_center, w=brush_radius (0 for full build)
    Buffer<float4>& bytecode,
    int op_count_i) {

    uint op_count = uint(op_count_i);

    uint3 bid = dispatch_id().xyz;
    if (bid.x >= top_dim.x || bid.y >= top_dim.y || bid.z >= top_dim.z) return 0;

    uint flat_idx = bid.x + top_dim.x * (bid.y + top_dim.y * bid.z);
    float3 world_size = bmax - bmin;
    float3 brick_sz = world_size / float3(top_dim);
    float3 voxel_sz = brick_sz * 0.125f; // 8^3 interior voxels per brick
    float3 brick_min = bmin + float3(bid) * brick_sz;
    float3 brick_center = brick_min + brick_sz * 0.5f;

    bool dirty_mode = (scene_cfg.z != 0u) && (dirty_sphere.w > 0.0f);
    if (dirty_mode) {
        // Test AABB vs dirty brush sphere (including margin for 1-voxel halo + SmoothLayered)
        float3 closest = clamp(dirty_sphere.xyz, brick_min, brick_min + brick_sz);
        float margin = dirty_sphere.w + length(voxel_sz) * 2.5f;
        if (length(closest - dirty_sphere.xyz) > margin) {
            return 0;
        }
    }

    Phase8 phi = (scene_cfg.w != 0u)
        ? eval_bytecode_phasetree(brick_center, bytecode, op_count)
        : eval_scene_multiphase(scene_cfg.x, brick_center, scene_params);

    // Always record exact brick-center min_phase into coarse_sdf for smooth trilinear AO/Shadow & safe leaps!
    float center_signed_d = pt8_min_phase(phi);

    // Conservative circumradius of brick + 2.0-voxel halo (ensures normal taps never hit uniform bricks!)
    float brick_r = 0.5f * length(brick_sz) + 2.0f * max(voxel_sz.x, max(voxel_sz.y, voxel_sz.z));
    float min_abs = pt8_min_abs_interface(phi);

    if (min_abs > brick_r) {
        // Guaranteed zero surfaces & zero internal interfaces in this brick!
        uint act = pt8_active_phase(phi);
        if (!dirty_mode) {
            if (act == PT_EMPTY_PHASE) {
                top_grid.write(flat_idx, 0xFFFFFFFFu);
            } else {
                top_grid.write(flat_idx, 0x80000000u | act);
                counters.atomic_fetch_add(2u, 1u);
            }
            coarse_sdf.write(flat_idx, center_signed_d);
        } else {
            coarse_sdf.write(flat_idx, center_signed_d);
            // If previously allocated, keep it updated if brush carved it away cleanly
            uint prev = top_grid.read(flat_idx);
            if (prev < scene_cfg.y) {
                uint bake_idx = counters.atomic_fetch_add(1u, 1u);
                if (bake_idx < scene_cfg.y) {
                    active_bricks.write(bake_idx, uint4(bid.x, bid.y, bid.z, prev));
                }
            }
        }
        return 0;
    }

    // Brick contains a surface or internal phase interface -> needs allocated 10^3 brick!
    coarse_sdf.write(flat_idx, center_signed_d);
    uint slot = 0xFFFFFFFFu;
    if (dirty_mode) {
        uint prev = top_grid.read(flat_idx);
        if (prev < scene_cfg.y) {
            slot = prev;
        } else {
            slot = counters.atomic_fetch_add(0u, 1u);
            if (slot < scene_cfg.y) {
                top_grid.write(flat_idx, slot);
            }
        }
        if (slot < scene_cfg.y) {
            uint bake_idx = counters.atomic_fetch_add(1u, 1u);
            if (bake_idx < scene_cfg.y) {
                active_bricks.write(bake_idx, uint4(bid.x, bid.y, bid.z, slot));
            }
        }
    } else {
        slot = counters.atomic_fetch_add(0u, 1u);
        if (slot < scene_cfg.y) {
            top_grid.write(flat_idx, slot);
            active_bricks.write(slot, uint4(bid.x, bid.y, bid.z, slot));
        } else {
            top_grid.write(flat_idx, 0xFFFFFFFFu);
        }
    }
    return 0;
}
