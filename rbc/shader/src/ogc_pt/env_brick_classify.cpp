// OGC x PhaseTree Static/Sculptable Environment: 1-Lipschitz Sparse PhaseBrick Classifier
// Supports both full initial build and sub-millisecond dirty-sphere incremental update
// when OGC physics stamps permanent footprints, clay deposits, or lacquer/kintsugi smears!

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

[[kernel_3d(4, 4, 4)]] int kernel(
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint4>& active_bricks,   // [slot] = uint4(bx, by, bz, brick_slot)
    Buffer<uint>& counters,         // [0]=total_allocated, [1]=dirty_bake_count, [2]=uniform_solid
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint4 cfg,                      // x=world_id, y=max_bricks, z=dirty_mode, w=stamp_count
    float4 dirty_sphere,            // xyz=center, w=radius
    Buffer<float4>& stamp_pos_r,
    Buffer<float4>& stamp_meta) {

    uint3 bid = dispatch_id().xyz;
    if (bid.x >= top_dim.x || bid.y >= top_dim.y || bid.z >= top_dim.z) return 0;

    uint flat_idx = bid.x + top_dim.x * (bid.y + top_dim.y * bid.z);
    float3 world_size = bmax - bmin;
    float3 brick_sz = world_size / float3(top_dim);
    float3 voxel_sz = brick_sz * 0.125f;
    float3 brick_min = bmin + float3(bid) * brick_sz;
    float3 brick_center = brick_min + brick_sz * 0.5f;

    bool dirty_mode = (cfg.z != 0u) && (dirty_sphere.w > 0.0f);
    if (dirty_mode) {
        float3 closest = clamp(dirty_sphere.xyz, brick_min, brick_min + brick_sz);
        float margin = dirty_sphere.w + length(voxel_sz) * 3.0f;
        if (length(closest - dirty_sphere.xyz) > margin) {
            return 0;
        }
    }

    Phase8 phi = eval_ogc_world_static(cfg.x, brick_center, stamp_pos_r, stamp_meta, cfg.w);
    float center_signed_d = pt8_min_phase(phi);
    float brick_r = 0.5f * length(brick_sz) + 2.0f * max(voxel_sz.x, max(voxel_sz.y, voxel_sz.z));
    float min_abs = pt8_min_abs_interface(phi);

    coarse_sdf.write(flat_idx, center_signed_d);

    if (min_abs > brick_r) {
        uint act = pt8_active_phase(phi);
        if (!dirty_mode) {
            if (act == PT_EMPTY_PHASE) {
                top_grid.write(flat_idx, 0xFFFFFFFFu);
            } else {
                top_grid.write(flat_idx, 0x80000000u | act);
                counters.atomic_fetch_add(2u, 1u);
            }
        } else {
            uint prev = top_grid.read(flat_idx);
            if (prev < cfg.y) {
                uint bake_idx = counters.atomic_fetch_add(1u, 1u);
                if (bake_idx < cfg.y) {
                    active_bricks.write(bake_idx, uint4(bid.x, bid.y, bid.z, prev));
                }
            }
        }
        return 0;
    }

    uint slot = 0xFFFFFFFFu;
    if (dirty_mode) {
        uint prev = top_grid.read(flat_idx);
        if (prev < cfg.y) {
            slot = prev;
        } else {
            slot = counters.atomic_fetch_add(0u, 1u);
            if (slot < cfg.y) {
                top_grid.write(flat_idx, slot);
            }
        }
        if (slot < cfg.y) {
            uint bake_idx = counters.atomic_fetch_add(1u, 1u);
            if (bake_idx < cfg.y) {
                active_bricks.write(bake_idx, uint4(bid.x, bid.y, bid.z, slot));
            }
        }
    } else {
        slot = counters.atomic_fetch_add(0u, 1u);
        if (slot < cfg.y) {
            top_grid.write(flat_idx, slot);
            active_bricks.write(slot, uint4(bid.x, bid.y, bid.z, slot));
        } else {
            top_grid.write(flat_idx, 0xFFFFFFFFu);
        }
    }
    return 0;
}
