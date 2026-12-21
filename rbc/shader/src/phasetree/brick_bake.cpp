// Sparse PhaseBrick Pass 2 — Bake Active or Dirty 10^3 Padded Bricks into 8-Byte Top-2 Voxels
// Each voxel stores ONLY 8 bytes (uint2):
//   fp16(d0), fp16(d1), u8(m0), u8(m1), u8(prox_water), u8(prox_ember)
// O(1) runtime storage & evaluation cost regardless of N phases or tree depth!

#include <phasetree/phasetree_scenes.hpp>

using namespace luisa::shader;
using namespace phasetree;

[[kernel_1d(128)]] int kernel(
    Buffer<uint2>& brick_pool,      // max_bricks * 1000 voxels
    Buffer<uint4>& bake_list,       // [i] = uint4(bx, by, bz, brick_slot)
    int num_bricks_to_bake_i,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint4 scene_cfg,                // x=scene_id, y=0, z=0, w=use_bytecode
    float4 scene_params,
    Buffer<float4>& bytecode,
    int op_count_i) {

    uint num_bricks_to_bake = uint(num_bricks_to_bake_i);
    uint op_count = uint(op_count_i);

    uint tid = dispatch_id().x;
    uint total_voxels = num_bricks_to_bake * 1000u;
    if (tid >= total_voxels) return 0;

    uint list_idx = tid / 1000u;
    uint local_idx = tid - list_idx * 1000u;

    uint lx = local_idx % 10u;
    uint ly = (local_idx / 10u) % 10u;
    uint lz = local_idx / 100u;

    uint4 entry = bake_list.read(list_idx);
    uint3 bid = uint3(entry.x, entry.y, entry.z);
    uint slot = entry.w;

    float3 brick_sz = (bmax - bmin) / float3(top_dim);
    float3 voxel_sz = brick_sz * 0.125f;
    // Local index 1..8 maps to brick cell corners 0..7; 0 and 9 are 1-voxel halo!
    float3 p = bmin + float3(bid) * brick_sz + (float3(float(lx), float(ly), float(lz)) - 1.0f) * voxel_sz;

    Phase8 phi = (scene_cfg.w != 0u)
        ? eval_bytecode_phasetree(p, bytecode, op_count)
        : eval_scene_multiphase(scene_cfg.x, p, scene_params);

    float4 top2 = pt8_top2(phi);
    float d0 = top2.x;
    float d1 = top2.y;
    uint m0 = uint(top2.z + 0.5f);
    uint m1 = uint(top2.w + 0.5f);

    float prox_water = 0.0f;
    float prox_ember = 0.0f;
    if (scene_cfg.x == 2u) {
        prox_water = exp(-max(pt8_get(phi, HF_PHASE_WATER), 0.0f) / 0.58f);
        prox_ember = exp(-max(pt8_get(phi, HF_PHASE_EMBER), 0.0f) / 1.15f);
    }

    uint2 packed = pack_phase_voxel(d0, d1, m0, m1, prox_water, prox_ember);
    brick_pool.write(slot * 1000u + local_idx, packed);
    return 0;
}
