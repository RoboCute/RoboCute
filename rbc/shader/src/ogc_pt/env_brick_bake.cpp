// OGC x PhaseTree Static/Sculptable Environment: 10^3 Halo Top-2 8-Byte Brick Baker
// Packs (snorm16 d0, snorm16 d1, u8 m0, u8 m1, u8 prox_water, u8 prox_ember) per voxel.

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

[[kernel_3d(4, 4, 4)]] int kernel(
    Buffer<uint4>& active_bricks,   // [idx] = uint4(bx, by, bz, brick_slot)
    Buffer<uint2>& brick_pool,      // [brick_slot * 1000 + local_idx]
    Buffer<uint>& counters,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint4 cfg,                      // x=world_id, y=max_bricks, z=dirty_mode, w=stamp_count
    Buffer<float4>& stamp_pos_r,
    Buffer<float4>& stamp_meta) {

    uint3 tid = dispatch_id().xyz;
    uint bake_count = (cfg.z != 0u) ? counters.read(1u) : counters.read(0u);
    bake_count = min(bake_count, cfg.y);

    uint brick_list_idx = tid.z / 10u;
    uint lz = tid.z % 10u;
    if (tid.x >= 10u || tid.y >= 10u || brick_list_idx >= bake_count) return 0;

    uint4 binfo = active_bricks.read(brick_list_idx);
    uint3 bid = binfo.xyz;
    uint slot = binfo.w;
    if (slot >= cfg.y) return 0;

    float3 world_size = bmax - bmin;
    float3 brick_sz = world_size / float3(top_dim);
    float3 voxel_sz = brick_sz * 0.125f;
    float3 brick_min = bmin + float3(bid) * brick_sz;
    float3 p = brick_min + float3(float(int(tid.x) - 1), float(int(tid.y) - 1), float(int(lz) - 1)) * voxel_sz;

    Phase8 phi = eval_ogc_world_static(cfg.x, p, stamp_pos_r, stamp_meta, cfg.w);

    // Extract Top-2 smallest phase distances
    float d0 = PT_INF;
    float d1 = PT_INF;
    uint m0 = PT_EMPTY_PHASE;
    uint m1 = PT_EMPTY_PHASE;
    for (uint i = 0u; i < 8u; i++) {
        float v = pt8_get(phi, i);
        if (v < d0) {
            d1 = d0; m1 = m0;
            d0 = v;  m0 = i;
        } else if (v < d1) {
            d1 = v;  m1 = i;
        }
    }

    // Distance-driven cross-phase proximities (consumed BOTH by shading AND by physics elastoplasticity!)
    float prox_w = exp(-max(pt8_get(phi, HF_PHASE_WATER), 0.0f) / 0.65f);
    float prox_e = exp(-max(pt8_get(phi, HF_PHASE_EMBER), 0.0f) / 1.25f);

    uint2 packed = pack_phase_voxel(d0, d1, m0, m1, prox_w, prox_e);
    uint local_idx = tid.x + 10u * (tid.y + 10u * lz);
    brick_pool.write(slot * 1000u + local_idx, packed);
    return 0;
}
