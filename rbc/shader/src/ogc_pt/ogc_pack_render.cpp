// OGC x PhaseTree Step 4: Pack Live GPU Physics Vertices/Edges into Dynamic PhaseTree Render Primitives
// + Compute Tight Per-Body Bounding Spheres (2-Level BVH for 200+ FPS Dynamic PhaseTree Rendering!)

#include <ogc_pt/ogc_pt_common.hpp>

using namespace luisa::shader;
using namespace phasetree;
using namespace ogc_pt;

[[kernel_1d(64)]] int kernel(
    Buffer<float4>& pos_rad,
    Buffer<float4>& vel_press,
    Buffer<float4>& mat_state,
    Buffer<uint4>& edge_idx_fl,
    // Render primitive descriptors (prim_spec[p] = uint4(v0, v1_or_self, edge_idx_or_0xFFFF, body_id))
    Buffer<uint4>& prim_spec,
    Buffer<float4>& prim_rad_override, // x=rad_a_scale, y=rad_b_scale, z=phase_override(<0 use body), w=blend_k
    Buffer<uint4>& body_meta,          // [b] = uint4(prim_start, prim_count, phase_id, body_flags)
    // Outputs consumed directly by render_ogc_phasetree.cpp:
    Buffer<float4>& rprim_a,
    Buffer<float4>& rprim_b,
    Buffer<float4>& rprim_meta,
    Buffer<float4>& body_bsphere,
    Buffer<uint>& metrics,             // [9] = broken edge count
    uint4 pack_counts) {               // x=num_prims, y=num_bodies, z=num_edges, w=unused

    uint tid = dispatch_id().x;

    // 1. Pack each dynamic render primitive (capsule or sphere) from live physics vertices!
    if (tid < pack_counts.x) {
        uint4 spec = prim_spec.read(tid);
        float4 rovr = prim_rad_override.read(tid);
        uint v0 = spec.x;
        uint v1 = spec.y;
        uint eidx = spec.z;
        uint bid = spec.w;

        bool broken = false;
        if (eidx < pack_counts.z) {
            uint4 efl = edge_idx_fl.read(eidx);
            broken = ((efl.z & 1u) != 0u);
        }

        float4 p0 = pos_rad.read(v0);
        float4 p1 = pos_rad.read(v1);
        float4 m0 = mat_state.read(v0);
        float4 m1 = mat_state.read(v1);
        float fn0 = vel_press.read(v0).w;
        float fn1 = vel_press.read(v1).w;
        uint4 bm = body_meta.read(min(bid, OGC_MAX_BODIES - 1u));

        float phase_f = (rovr.z >= 0.0f) ? rovr.z : float(bm.z);
        float wet = 0.5f * (m0.x + m1.x);
        float fire = 0.5f * (m0.y + m1.y);
        float press = max(fn0, fn1);

        if (v0 == v1 || broken) {
            // Sphere primitive (or fractured shard node -> cleanly splits visually when edge breaks!)
            float r = p0.w * max(rovr.x, 0.25f);
            rprim_a.write(tid, float4(p0.xyz, r));
            rprim_b.write(tid, float4(p0.xyz, broken ? -2.0f : -1.0f)); // -2 marks fractured kintsugi edge!
            rprim_meta.write(tid, float4(phase_f, wet, fire, press));
        } else {
            // Capsule spanning live physics vertices v0 -> v1!
            float ra = p0.w * max(rovr.x, 0.25f);
            float rb = p1.w * max(rovr.y, 0.25f);
            rprim_a.write(tid, float4(p0.xyz, ra));
            rprim_b.write(tid, float4(p1.xyz, rb));
            rprim_meta.write(tid, float4(phase_f, wet, fire, press));
        }
    }

    // 2. Count broken edges (threads 0..num_edges-1)
    if (tid < pack_counts.z) {
        if ((edge_idx_fl.read(tid).z & 1u) != 0u) {
            metrics.atomic_fetch_add(9u, 1u);
        }
    }

    // 3. First num_bodies threads compute tight bounding spheres over their primitives!
    if (tid < pack_counts.y && tid < OGC_MAX_BODIES) {
        uint4 bm = body_meta.read(tid);
        uint p0 = bm.x;
        uint pc = bm.y;
        if (pc == 0u) {
            body_bsphere.write(tid, float4(0.0f, -100.0f, 0.0f, 0.0f));
            return 0;
        }
        float3 bmin_v = float3(1e5f);
        float3 bmax_v = float3(-1e5f);
        float max_r = 0.05f;
        for (uint k = 0u; k < pc; k++) {
            uint4 spec = prim_spec.read(p0 + k);
            float4 rovr = prim_rad_override.read(p0 + k);
            float4 pa = pos_rad.read(spec.x);
            float4 pb = pos_rad.read(spec.y);
            float r_k = max(pa.w * rovr.x, pb.w * rovr.y);
            bmin_v = min(bmin_v, min(pa.xyz, pb.xyz));
            bmax_v = max(bmax_v, max(pa.xyz, pb.xyz));
            max_r = max(max_r, r_k);
        }
        float3 center = 0.5f * (bmin_v + bmax_v);
        float rad = 0.5f * length(bmax_v - bmin_v) + max_r + 0.35f;
        body_bsphere.write(tid, float4(center, rad));
    }

    return 0;
}
