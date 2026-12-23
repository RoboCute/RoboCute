#pragma once
// OGC x PhaseTree Bidirectional Mutual-Query Engine (Vulkan 1.4+ / Strict-XIR)
// Combines:
//   1. Offset Geometric Contact (OGC, Chen et al., ACM TOG / SIGGRAPH 2025)
//   2. Planar Divide-and-Truncate (Planar-DAT, SIGGRAPH 2026)
//   3. Vertex Block Descent (VBD, Chen et al., SIGGRAPH 2024) + IPC C^2 Barrier / C^1 Friction (libuipc-compatible)
//   4. The PhaseTree: Multiphase Signed Distance Fields (Galin et al., SIGGRAPH 2026) + 8-byte Top-2 Sparse PhaseBrick
//
// Bidirectional Coupling:
//   Physics -> PhaseTree:
//     * O(1) 1-Lipschitz clearance, surface normal, phase ID, prox_water & prox_ember from Sparse PhaseBrick
//     * Analytical kinematic rotating brass gear teeth (exact tangential velocity for zero-slip gear riding)
//     * Dynamic thermal-humidity elastoplasticity ("泥土三性"): water softens clay, kiln ember permanently cures clay
//   PhaseTree -> Physics Writeback:
//     * Yield-driven persistent WorldStamps (carved footprints, clay bridge deposits, kintsugi seams, paint smears)
//       triggering sub-millisecond dirty-brick Sparse PhaseBrick rebaking
//     * OGC contact-pressure-modulated PhaseSmoothOver / ContactSmooth wet clay meniscus in rendering
//     * Live dynamic OGC bodies composed mathematically inside PhaseTree with zero penetration & crisp interfaces

#include <phasetree/phasetree_shading.hpp>

namespace ogc_pt {

using namespace luisa::shader;
using namespace phasetree;

// ============================================================================
// 1. Constants & Layout Definitions
// ============================================================================

constexpr uint OGC_MAX_BODIES   = 16u;
constexpr uint OGC_MAX_STAMPS   = 64u;
constexpr uint OGC_MAX_GEARS    = 4u;

// Solver ablation modes (for apples-to-apples Exp 1 verification)
constexpr uint SOLVER_NAIVE_PENALTY  = 0u; // Quadratic penalty only (penetrates / tunnels!)
constexpr uint SOLVER_GLOBAL_CCD     = 1u; // IPC-style global scalar step scaling (stalls all vertices!)
constexpr uint SOLVER_OGC_ISOTROPIC  = 2u; // OGC per-vertex isotropic trust ball ||dx|| <= b_iso
constexpr uint SOLVER_OGC_PLANAR_DAT = 3u; // OGC + Planar-DAT directional half-space trust region (Ours!)

// Dynamic body flags (bitmask)
constexpr uint BODY_FLAG_SOFT_CLAY      = 1u << 0u; // Responsive to water softening & kiln curing
constexpr uint BODY_FLAG_PLASTIC        = 1u << 1u; // Rest-length plastic adaptation when strain > yield
constexpr uint BODY_FLAG_THIN_SHELL     = 1u << 2u; // Codimensional shell / ribbon (peeling lacquer / scarf)
constexpr uint BODY_FLAG_FRACTURABLE    = 1u << 3u; // Edges snap cleanly under high stress or thermal shock
constexpr uint BODY_FLAG_STAMP_WORLD    = 1u << 4u; // High contact pressure stamps footprints/clay into PhaseBrick
constexpr uint BODY_FLAG_MUSCLE_TARGET  = 1u << 5u; // Driven by target-pose skeletal-free animation springs
constexpr uint BODY_FLAG_RIGID_LIKE     = 1u << 6u; // High stiffness (porcelain hat / brass weight)
constexpr uint BODY_FLAG_MENISCUS_BLEND = 1u << 7u; // Pressure-modulated ContactSmooth fillet with clay terrain

// Persistent WorldStamp ops
constexpr uint STAMP_NONE          = 0u;
constexpr uint STAMP_CARVE_CLAY    = 1u; // Carve footprint/groove out of clay terrain
constexpr uint STAMP_DEPOSIT_CLAY  = 2u; // Deposit wet/fired clay mound onto world
constexpr uint STAMP_PAINT_LACQUER = 3u; // Transfer vermilion gloss lacquer stain onto surface (Change op)
constexpr uint STAMP_KINTSUGI_SEAM = 4u; // Stamp molten kintsugi gold crack line (Change op)

// ============================================================================
// 2. GPU-Resident Data Structures (Packed float4/uint4 for clean ABI with Python)
// ============================================================================
// Buffer layout per vertex (SoA of float4/uint4 avoids alignment drift between host & Vulkan XIR):
//   pos_rad[i]      = float4(x, y, z, contact_radius_rc)
//   prev_invm[i]    = float4(x_prev, y_prev, z_prev, inv_mass)     // inv_mass == 0 -> pinned
//   vel_press[i]    = float4(vx, vy, vz, contact_pressure_Fn)
//   tilde_iso[i]    = float4(x_tilde.xyz, b_iso_trust_radius)      // inertia target + OGC iso bound
//   rest_phase[i]   = float4(X0.x, X0.y, X0.z, float(body_id))     // rest pos for self-collision exclusion
//   mat_state[i]    = float4(wetness, firing_temp, plastic_strain, phase_id_float)
//   target_musc[i]  = float4(tx, ty, tz, muscle_stiffness)         // skeletal-free animation muscle target
//   vmeta[i]        = uint4(body_id, color_id, edge_offset, edge_count)
//   v_env_hit[i]    = float4(env_nx, env_ny, env_nz, env_d)        // cached PhaseTree contact plane
//   v_env_vel[i]    = float4(surf_vx, surf_vy, surf_vz, env_mat_id)// gear tangential velocity + phase ID
//   v_planes[i*4+k] = float4(plane_nx, plane_ny, plane_nz, safe_dist_gamma_d) // Planar-DAT half-spaces!
//
// Buffer layout per edge (E edges):
//   edge_idx_fl[e]  = uint4(v0, v1, flags, kind)                   // flags: bit0=broken, kind: 0=struct,1=shear,2=bend
//   edge_params[e]  = float4(rest_len, stiffness, yield_strain, fracture_strain)
//   csr_adj[k]      = uint2(other_vert, edge_idx)                  // CSR adjacency for race-free VBD gather
//
// Buffer layout per dynamic render primitive (P prims, capsules or spheres):
//   rprim_a[p]      = float4(ax, ay, az, radius_a)                 // capsule endpoint A (or sphere center)
//   rprim_b[p]      = float4(bx, by, bz, radius_b)                 // capsule endpoint B (radius_b < 0 => sphere)
//   rprim_meta[p]   = float4(phase_id, wetness, firing_temp, meniscus_pressure)
//   rprim_body[p]   = uint4(body_id, flags, v0, v1)
//
// Body metadata (MAX_BODIES = 16):
//   body_bsphere[b] = float4(cx, cy, cz, bounding_radius)
//   body_meta[b]    = uint4(prim_start, prim_count, phase_id, body_flags)
//
// Kinematic Rotating Brass Gears (MAX_GEARS = 4):
//   gear_pose[g]    = float4(cx, cy, cz, angle_rad)
//   gear_geom[g]    = float4(major_r, thickness_half, tooth_count, angular_vel_rad_s)
//   gear_axis[g]    = float4(axis_x, axis_y, axis_z, tooth_depth)  // axis = (0,1,0) horizontal or (0,0,1) vertical
//
// Persistent World Stamps (MAX_STAMPS = 64):
//   stamp_pos_r[s]  = float4(x, y, z, radius)
//   stamp_meta[s]   = float4(op_type, strength, phase_id, blend_k)

// ============================================================================
// 3. Analytical 1-Lipschitz Rotating Brass Gear SDF + Surface Velocity
// ============================================================================

struct GearSample {
    float d;
    float3 surf_vel;
    uint gear_idx;
};

// Exact-ish 1-Lipschitz toothed spur gear aligned around Y axis (axis_y > 0.5) or Z axis (axis_z > 0.5)
inline float sd_single_gear(float3 p, float4 pose, float4 geom, float4 axis_info, float sim_time) {
    float major_r = geom.x;
    if (major_r <= 1e-4f) return PT_INF;
    float half_h = geom.y;
    float teeth = geom.z;
    float angle = pose.w + geom.w * sim_time;
    float tooth_depth = axis_info.w;

    float3 q = p - pose.xyz;
    // Map local coordinates so gear axis is local Y and theta = atan2(loc.z, loc.x) follows
    // the exact right-hand rule matching surf_vel = cross(axis * omega, q)!
    float3 loc = (abs(axis_info.z) > 0.5f)
        ? float3(q.x, q.z, q.y)
        : ((abs(axis_info.x) > 0.5f) ? float3(q.y, q.x, q.z) : float3(q.x, q.y, -q.z));

    float r = length(loc.xz);
    float theta = atan2(loc.z, loc.x) - angle;

    // Smooth trapezoidal spur tooth profile (Lipschitz-safe factor ~ 0.65)
    float tooth_wave = clamp(cos(theta * teeth) * 1.45f, -1.0f, 1.0f);
    float rim_r = major_r + tooth_depth * 0.5f * tooth_wave;

    // Radial distance to toothed outer rim + hollow hub axle
    float d_outer = (r - rim_r) * 0.68f;
    float d_slab = abs(loc.y) - half_h;
    float2 w = float2(d_outer, d_slab);
    float d_gear = length(max(w, float2(0.0f))) + min(max(w.x, w.y), 0.0f) - 0.03f;

    // Central axle boss
    float d_hub = max(r - major_r * 0.28f, abs(loc.y) - half_h * 1.45f) - 0.02f;
    return min(d_gear, d_hub);
}

inline GearSample eval_kinematic_gears(
    float3 p,
    Buffer<float4>& gear_pose,
    Buffer<float4>& gear_geom,
    Buffer<float4>& gear_axis,
    uint gear_count,
    float sim_time) {

    GearSample out;
    out.d = PT_INF;
    out.surf_vel = float3(0.0f);
    out.gear_idx = 0xFFFFFFFFu;

    uint n = min(gear_count, OGC_MAX_GEARS);
    for (uint g = 0u; g < n; g++) {
        float4 pose = gear_pose.read(g);
        float4 geom = gear_geom.read(g);
        float4 ax = gear_axis.read(g);
        float dg = sd_single_gear(p, pose, geom, ax, sim_time);
        if (dg < out.d) {
            out.d = dg;
            out.gear_idx = g;
            float3 omega = normalize(ax.xyz) * geom.w;
            out.surf_vel = cross(omega, p - pose.xyz);
        }
    }
    return out;
}

// ============================================================================
// 4. Five Dedicated OGC x PhaseTree Testbed Worlds (1-Lipschitz Phase8)
// ============================================================================
// world_id:
//   0 = Exp 1: Rotating Brass Gear & Porcelain Catch Bowl (OGC vs Penalty vs Global-CCD Ablation)
//   1 = Exp 2: Skeletal-Free Clay Puppet Squeeze-Tunnel & Step Platform (No-Skeleton SDF Animation)
//   2 = Exp 3: "泥土三性" Three-Zone Terrain (Water Pool -> Soft Mud Basin -> Glowing Kiln Hearth)
//   3 = Exp 4: Hat-Knock & Peeling Lacquer Stage (Porcelain Plinth + Stepped Clay Workshop)
//   4 = Exp 5: Bonus Gameplay — "活泥铸桥 · 烤泥成拱" Ravine with Two Pillars, Kiln Brazier & Water Chasm

inline Phase8 eval_ogc_world_static(
    uint world_id,
    float3 p,
    Buffer<float4>& stamp_pos_r,
    Buffer<float4>& stamp_meta,
    uint stamp_count) {

    Phase8 world = pt8_inf();

    if (world_id == 0u) {
        // Exp 1: Porcelain Bowl + Stepped Workshop Floor + Water Rim + Kiln Ember Pedestal
        float floor_d = sd_box(p, float3(0.0f, -0.55f, 0.0f), float3(4.6f, 0.45f, 4.2f));
        floor_d = op_round(floor_d, 0.08f);
        // Sculpted shallow porcelain catch basin on the right
        float bowl_outer = sd_sphere(p, float3(1.15f, 1.35f, 0.0f), 2.15f);
        float bowl_inner = sd_sphere(p, float3(1.15f, 1.62f, 0.0f), 1.88f);
        float bowl_clip = p.y - 0.85f;
        float bowl_d = max(op_d(bowl_outer, bowl_inner), bowl_clip);

        // Ramp chute on the left sloping DOWNWARD left-to-right to feed clay onto the spinning gear!
        float3 pr = p - float3(-2.72f, 2.22f, 0.0f);
        float c = cos(0.36f);
        float s = sin(0.36f);
        float3 pr_rot = float3(c * pr.x - s * pr.y, s * pr.x + c * pr.y, pr.z);
        float ramp_d = op_round(sd_box(pr_rot, float3(0.0f), float3(1.02f, 0.13f, 1.05f)), 0.05f);

        world = pt8_set(floor_d, HF_PHASE_CLAY);
        world = pt8_over(world, pt8_set(bowl_d, HF_PHASE_PORCELAIN));
        world = pt8_over(world, pt8_set(ramp_d, HF_PHASE_PORCELAIN));

        // Decorative water moat & ember corner for PhaseTree distance-driven shading
        float water_d = max(sd_box(p, float3(2.8f, -0.10f, 1.6f), float3(1.0f, 0.16f, 1.1f)), p.y - 0.02f);
        world = pt8_under(world, pt8_set(water_d, HF_PHASE_WATER));
        float ember_d = sd_sphere(p, float3(-2.6f, 0.12f, -1.6f), 0.48f);
        world = pt8_over(world, pt8_set(ember_d, HF_PHASE_EMBER));
    } else if (world_id == 1u) {
        // Exp 2: Skeletal-Free Clay Animation Stage — Stepped Porcelain Landing + Narrow Arch Gap
        float ground = op_round(sd_box(p, float3(0.0f, -0.50f, 0.0f), float3(4.8f, 0.48f, 3.8f)), 0.06f);
        // Elevated starting terrace on the left
        float step_l = op_round(sd_box(p, float3(-2.45f, 0.42f, 0.0f), float3(1.15f, 0.46f, 1.65f)), 0.08f);
        // Narrow ceramic squeeze pillars in the center (gap width ~0.92m in Z so puppet visibly compresses!)
        // Slender pillars in X (0.28m) so the doorway & squeezing clay puppet are clearly visible from 3/4 view!
        float pil_f = op_round(sd_box(p, float3(0.15f, 1.15f,  0.98f), float3(0.28f, 1.15f, 0.44f)), 0.09f);
        float pil_b = op_round(sd_box(p, float3(0.15f, 1.15f, -0.98f), float3(0.28f, 1.15f, 0.44f)), 0.09f);
        float arch_top = op_round(sd_box(p, float3(0.15f, 2.38f, 0.0f), float3(0.34f, 0.22f, 1.48f)), 0.08f);
        float arch_d = op_su(op_u(pil_f, pil_b), arch_top, 0.14f);

        // Shallow water puddle right after the arch (makes landing wet!)
        float pool_cut = sd_sphere(p, float3(2.25f, 0.35f, 0.0f), 1.15f);
        float clay_bed = op_d(ground, pool_cut);
        float water_d = op_i(sd_box(p, float3(2.25f, -0.15f, 0.0f), float3(1.15f, 0.25f, 1.15f)), pool_cut);

        world = pt8_set(clay_bed, HF_PHASE_CLAY);
        world = pt8_over(world, pt8_set(step_l, HF_PHASE_PORCELAIN));
        world = pt8_over(world, pt8_set(arch_d, HF_PHASE_PORCELAIN));
        // Gloss lacquer decorative trim on arch
        float trim_box = sd_box(p, float3(0.20f, 2.22f, 0.0f), float3(0.60f, 0.12f, 1.90f));
        world = pt8_change(world, trim_box, HF_PHASE_PORCELAIN, HF_PHASE_LACQUER);
        world = pt8_under(world, pt8_set(water_d, HF_PHASE_WATER));

        // Warm kiln lantern beside right exit
        float ember_d = sd_sphere(p, float3(3.15f, 0.22f, -1.35f), 0.42f);
        world = pt8_over(world, pt8_set(ember_d, HF_PHASE_EMBER));
    } else if (world_id == 2u) {
        // Exp 3: "泥土三性" Three-Zone Terrain (Water Pool -> Soft Sculptable Mud -> Glowing Kiln Hearth)
        float base_slab = op_round(sd_box(p, float3(0.0f, -0.58f, 0.0f), float3(5.2f, 0.52f, 3.4f)), 0.08f);
        // Sculptable soft clay ridge in the middle (x in [-1.5, 1.6]) where heavy rolling clay leaves footprints!
        float mud_mound = op_round(sd_box(p, float3(0.05f, 0.04f, 0.0f), float3(1.75f, 0.26f, 1.85f)), 0.18f);
        // Left shallow water basin (x < -1.8)
        float water_cut = op_round(sd_box(p, float3(-3.10f, 0.18f, 0.0f), float3(1.35f, 0.36f, 2.10f)), 0.12f);
        float clay_terrain = op_d(op_su(base_slab, mud_mound, 0.24f), water_cut);

        // Water filling left basin up to y = 0.02
        float water_d = op_i(
            sd_box(p, float3(-3.10f, -0.22f, 0.0f), float3(1.45f, 0.26f, 2.20f)),
            water_cut
        );
        // Porcelain retaining curb around water pool
        float curb = op_d(
            op_round(sd_box(p, float3(-3.10f, -0.02f, 0.0f), float3(1.52f, 0.22f, 2.28f)), 0.06f),
            op_round(sd_box(p, float3(-3.10f, 0.12f, 0.0f), float3(1.32f, 0.38f, 2.08f)), 0.08f)
        );

        // Right kiln hearth pit (x > 2.0): glowing ember bed + brick rim!
        float kiln_rim = op_d(
            sd_torus_y(p, float3(3.05f, 0.10f, 0.0f), 1.25f, 0.24f),
            sd_box(p, float3(1.85f, 0.25f, 0.0f), float3(0.55f, 0.45f, 0.72f)) // open front entry!
        );
        float ember_bed = op_u3(
            sd_sphere(p, float3(3.05f, -0.05f, 0.0f), 0.82f),
            sd_sphere(p, float3(3.45f, 0.04f, 0.42f), 0.55f),
            sd_sphere(p, float3(2.85f, 0.02f, -0.45f), 0.52f)
        );
        ember_bed = max(ember_bed, p.y - 0.16f);

        world = pt8_set(clay_terrain, HF_PHASE_CLAY);
        world = pt8_over(world, pt8_set(curb, HF_PHASE_PORCELAIN));
        world = pt8_under(world, pt8_set(water_d, HF_PHASE_WATER));
        world = pt8_over(world, pt8_set(kiln_rim, HF_PHASE_LACQUER));
        world = pt8_over(world, pt8_set(ember_bed, HF_PHASE_EMBER));
    } else if (world_id == 3u) {
        // Exp 4: Hat-Knock & Peeling Lacquer Workshop Plinth
        float floor_d = op_round(sd_box(p, float3(0.0f, -0.52f, 0.0f), float3(4.5f, 0.48f, 4.0f)), 0.08f);
        float plinth = sd_cylinder(p, float3(0.0f, -0.05f, 0.0f), float3(0.0f, 0.42f, 0.0f), 1.38f);
        plinth = op_round(plinth, 0.06f);
        float ring = sd_torus_y(p, float3(0.0f, 0.42f, 0.0f), 1.42f, 0.09f);

        world = pt8_set(floor_d, HF_PHASE_CLAY);
        world = pt8_over(world, pt8_set(plinth, HF_PHASE_PORCELAIN));
        world = pt8_over(world, pt8_set(ring, HF_PHASE_KINTSUGI));

        // Flanking water cup and kiln brazier for ambiance
        float ember_d = sd_sphere(p, float3(-2.6f, 0.18f, -1.5f), 0.45f);
        world = pt8_over(world, pt8_set(ember_d, HF_PHASE_EMBER));
        float water_d = op_i(sd_cylinder(p, float3(2.5f, -0.25f, 1.3f), float3(2.5f, 0.12f, 1.3f), 0.85f), p.y - 0.06f);
        world = pt8_under(world, pt8_set(water_d, HF_PHASE_WATER));
    } else {
        // Exp 5: Bonus Gameplay — "活泥铸桥 · 烤泥成拱" (Ravine + Two Cliffs + Kiln Brazier + Water Chasm!)
        float cliff_l = op_round(sd_box(p, float3(-2.75f, -0.15f, 0.0f), float3(1.65f, 1.15f, 2.55f)), 0.12f);
        float cliff_r = op_round(sd_box(p, float3( 2.75f, -0.15f, 0.0f), float3(1.65f, 1.15f, 2.55f)), 0.12f);
        float chasm_floor = op_round(sd_box(p, float3(0.0f, -1.55f, 0.0f), float3(5.0f, 0.35f, 3.2f)), 0.08f);
        float chasm_water = sd_box(p, float3(0.0f, -1.05f, 0.0f), float3(1.25f, 0.25f, 2.65f));

        // Porcelain bridge abutments (anchor ledges on both cliff rims)
        float abut_l = op_round(sd_box(p, float3(-1.32f, 0.92f, 0.0f), float3(0.32f, 0.18f, 1.25f)), 0.05f);
        float abut_r = op_round(sd_box(p, float3( 1.32f, 0.92f, 0.0f), float3(0.32f, 0.18f, 1.25f)), 0.05f);

        // Glowing Kiln Firepit sitting right below the bridge midspan (activates to fire the sagging clay bridge!)
        float brazier_post = sd_cylinder(p, float3(0.0f, -1.35f, -1.45f), float3(0.0f, 0.25f, -1.45f), 0.38f);
        float ember_core = sd_sphere(p, float3(0.0f, 0.42f, -1.35f), 0.46f);

        world = pt8_set(op_u3(cliff_l, cliff_r, chasm_floor), HF_PHASE_CLAY);
        world = pt8_over(world, pt8_set(op_u(abut_l, abut_r), HF_PHASE_PORCELAIN));
        world = pt8_over(world, pt8_set(brazier_post, HF_PHASE_BRASS));
        world = pt8_over(world, pt8_set(ember_core, HF_PHASE_EMBER));
        world = pt8_under(world, pt8_set(chasm_water, HF_PHASE_WATER));
    }

    // Apply persistent GPU WorldStamps written back by OGC physics (footprints, clay deposits, paint smears, kintsugi!)
    uint sc = min(stamp_count, OGC_MAX_STAMPS);
    for (uint s = 0u; s < sc; s++) {
        float4 pr = stamp_pos_r.read(s);
        float4 sm = stamp_meta.read(s);
        uint op = uint(sm.x + 0.5f);
        if (op == STAMP_NONE || pr.w <= 1e-4f) continue;
        float sd = sd_sphere(p, pr.xyz, pr.w);
        if (op == STAMP_CARVE_CLAY) {
            // Carve permanent footprint/groove in CLAY while leaving porcelain/brass intact!
            world = pt8_phase_difference(world, sd, HF_PHASE_CLAY);
        } else if (op == STAMP_DEPOSIT_CLAY) {
            uint pid = uint(sm.z + 0.5f);
            float blend_k = max(sm.w, 0.02f);
            world = pt8_phase_smooth_over(world, sd, pid, blend_k);
        } else if (op == STAMP_PAINT_LACQUER) {
            world = pt8_change(world, sd, HF_PHASE_CLAY, HF_PHASE_LACQUER);
        } else if (op == STAMP_KINTSUGI_SEAM) {
            world = pt8_change(world, sd, HF_PHASE_CLAY, HF_PHASE_KINTSUGI);
            world = pt8_change(world, sd, HF_PHASE_PORCELAIN, HF_PHASE_KINTSUGI);
        }
    }

    return world;
}

// ============================================================================
// 5. O(1) Sparse PhaseBrick Physics Oracle (Distance + Normal + Phase + Prox!)
// ============================================================================

struct PhaseBrickHit {
    float solid_d;     // 1-Lipschitz signed distance to solid obstacle phases (excludes WATER!)
    float water_d;     // approximate distance/proximity to WATER
    float3 normal;     // outward normal of nearest solid surface
    uint phase_id;     // nearest solid phase ID
    float prox_water;  // [0, 1] capillary wetness proximity
    float prox_ember;  // [0, 1] kiln ember thermal proximity
};

// Sample raw Top-2 PhaseBrick at point p (returns solid_d excluding water so physics sinks into water!)
inline void sample_phasebrick_raw(
    float3 p,
    Buffer<uint>& top_grid,
    Buffer<float>& coarse_sdf,
    Buffer<uint2>& brick_pool,
    uint3 top_dim,
    float3 bmin,
    float3 bmax,
    uint max_bricks,
    float& out_d,
    uint& out_phase,
    float& out_prox_w,
    float& out_prox_e) {

    float3 world_sz = bmax - bmin;
    float3 clamped_p = clamp(p, bmin + float3(1e-4f), bmax - float3(1e-4f));
    float ext_d = length(p - clamped_p);
    float3 rel = (clamped_p - bmin) / world_sz;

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

    out_prox_w = 0.0f;
    out_prox_e = 0.0f;

    if (entry == 0xFFFFFFFFu) {
        // Uniform empty brick -> trilinearly sample brick-center coarse_sdf for smooth conservative distance!
        float3 g = rel * float3(top_dim) - 0.5f;
        int3 c0 = int3(int(floor(g.x)), int(floor(g.y)), int(floor(g.z)));
        float3 f = clamp(g - float3(c0), float3(0.0f), float3(1.0f));
        int3 mx = int3(int(top_dim.x) - 1, int(top_dim.y) - 1, int(top_dim.z) - 1);
        int3 i0 = clamp(c0, int3(0), mx);
        int3 i1 = clamp(c0 + int3(1), int3(0), mx);
        uint tdx = top_dim.x;
        uint tdy = top_dim.y;
        float d000 = coarse_sdf.read(uint(i0.x) + tdx * (uint(i0.y) + tdy * uint(i0.z)));
        float d100 = coarse_sdf.read(uint(i1.x) + tdx * (uint(i0.y) + tdy * uint(i0.z)));
        float d010 = coarse_sdf.read(uint(i0.x) + tdx * (uint(i1.y) + tdy * uint(i0.z)));
        float d110 = coarse_sdf.read(uint(i1.x) + tdx * (uint(i1.y) + tdy * uint(i0.z)));
        float d001 = coarse_sdf.read(uint(i0.x) + tdx * (uint(i0.y) + tdy * uint(i1.z)));
        float d101 = coarse_sdf.read(uint(i1.x) + tdx * (uint(i0.y) + tdy * uint(i1.z)));
        float d011 = coarse_sdf.read(uint(i0.x) + tdx * (uint(i1.y) + tdy * uint(i1.z)));
        float d111 = coarse_sdf.read(uint(i1.x) + tdx * (uint(i1.y) + tdy * uint(i1.z)));
        float interp = lerp(
            lerp(lerp(d000, d100, f.x), lerp(d010, d110, f.x), f.y),
            lerp(lerp(d001, d101, f.x), lerp(d011, d111, f.x), f.y),
            f.z
        );
        out_d = max(interp, 0.02f) + ext_d;
        out_phase = HF_PHASE_CLAY;
        return;
    }

    if ((entry & 0x80000000u) != 0u) {
        // Uniform solid brick!
        uint ph = entry & 0xFFu;
        float cd = coarse_sdf.read(flat_idx);
        out_phase = ph;
        out_d = (ph == HF_PHASE_WATER) ? max(abs(cd) - half_diag, 0.05f) : (min(cd, -0.02f) - ext_d);
        if (ph == HF_PHASE_WATER) out_prox_w = 1.0f;
        if (ph == HF_PHASE_EMBER) out_prox_e = 1.0f;
        return;
    }

    if (entry >= max_bricks) {
        out_d = 1.0f + ext_d;
        out_phase = HF_PHASE_CLAY;
        return;
    }

    // Allocated 10^3 Top-2 brick! Trilinear interpolation on solid distance (excluding water phase!)
    float3 local = (bf - float3(bid)) * 8.0f + 1.0f;
    int3 c0 = int3(int(floor(local.x)), int(floor(local.y)), int(floor(local.z)));
    c0 = clamp(c0, int3(0), int3(8));
    float3 f = clamp(local - float3(c0), float3(0.0f), float3(1.0f));
    uint base = entry * 1000u;

    std::array<float, 8> sd_c;
    float pw_acc = 0.0f;
    float pe_acc = 0.0f;
    uint best_m = HF_PHASE_CLAY;
    float best_d = PT_INF;

    for (uint ci = 0u; ci < 8u; ci++) {
        uint ox = ci & 1u;
        uint oy = (ci >> 1u) & 1u;
        uint oz = (ci >> 2u) & 1u;
        uint vidx = base + uint(c0.x + int(ox)) + 10u * (uint(c0.y + int(oy)) + 10u * uint(c0.z + int(oz)));
        UnpackedPhaseVoxel v = unpack_phase_voxel(brick_pool.read(vidx));

        // If primary phase is WATER, use secondary solid phase distance so bodies splash INTO water!
        float dv = (v.m0 == HF_PHASE_WATER) ? v.d1 : v.d0;
        uint mv = (v.m0 == HF_PHASE_WATER) ? v.m1 : v.m0;
        if (mv == HF_PHASE_WATER || mv == PT_EMPTY_PHASE) {
            dv = max(abs(v.d0), 0.15f);
            mv = HF_PHASE_CLAY;
        }
        sd_c[ci] = dv;
        float w = ((ox != 0u) ? f.x : (1.0f - f.x))
                * ((oy != 0u) ? f.y : (1.0f - f.y))
                * ((oz != 0u) ? f.z : (1.0f - f.z));
        pw_acc += w * v.prox_a;
        pe_acc += w * v.prox_b;
        if (dv < best_d) {
            best_d = dv;
            best_m = mv;
        }
    }

    float x00 = lerp(sd_c[0], sd_c[1], f.x);
    float x10 = lerp(sd_c[2], sd_c[3], f.x);
    float x01 = lerp(sd_c[4], sd_c[5], f.x);
    float x11 = lerp(sd_c[6], sd_c[7], f.x);
    out_d = lerp(lerp(x00, x10, f.y), lerp(x01, x11, f.y), f.z) + ext_d;
    out_phase = best_m;
    out_prox_w = pw_acc;
    out_prox_e = pe_acc;
}

// Full Physics Oracle: queries Sparse PhaseBrick + Kinematic Rotating Brass Gears in one call!
inline PhaseBrickHit query_phasetree_physics(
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
    float3& out_surf_vel) {

    PhaseBrickHit hit;
    float d_static = PT_INF;
    uint m_static = HF_PHASE_CLAY;
    float pw = 0.0f;
    float pe = 0.0f;
    sample_phasebrick_raw(p, top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, d_static, m_static, pw, pe);

    GearSample gs = eval_kinematic_gears(p, gear_pose, gear_geom, gear_axis, gear_count, sim_time);

    float3 brick_sz = (bmax - bmin) / float3(top_dim);
    float eps = max(max(brick_sz.x, max(brick_sz.y, brick_sz.z)) * 0.14f, 0.012f);

    if (gs.d < d_static) {
        hit.solid_d = gs.d;
        hit.phase_id = HF_PHASE_BRASS;
        out_surf_vel = gs.surf_vel;
        // Analytical finite-difference normal of kinematic gear
        float gx = eval_kinematic_gears(p + float3(eps, 0.0f, 0.0f), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d
                 - eval_kinematic_gears(p - float3(eps, 0.0f, 0.0f), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d;
        float gy = eval_kinematic_gears(p + float3(0.0f, eps, 0.0f), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d
                 - eval_kinematic_gears(p - float3(0.0f, eps, 0.0f), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d;
        float gz = eval_kinematic_gears(p + float3(0.0f, 0.0f, eps), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d
                 - eval_kinematic_gears(p - float3(0.0f, 0.0f, eps), gear_pose, gear_geom, gear_axis, gear_count, sim_time).d;
        float3 n = float3(gx, gy, gz);
        float nl = length(n);
        hit.normal = (nl > 1e-6f) ? (n / nl) : float3(0.0f, 1.0f, 0.0f);
    } else {
        hit.solid_d = d_static;
        hit.phase_id = m_static;
        out_surf_vel = float3(0.0f);
        // Tetrahedron normal on PhaseBrick (4 taps -> accurate smooth gradient!)
        float d0, d1, d2, d3, tw, te;
        uint tm;
        sample_phasebrick_raw(p + float3( eps, -eps, -eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, d0, tm, tw, te);
        sample_phasebrick_raw(p + float3(-eps, -eps,  eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, d1, tm, tw, te);
        sample_phasebrick_raw(p + float3(-eps,  eps, -eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, d2, tm, tw, te);
        sample_phasebrick_raw(p + float3( eps,  eps,  eps), top_grid, coarse_sdf, brick_pool, top_dim, bmin, bmax, max_bricks, d3, tm, tw, te);
        float3 n = float3(1.0f, -1.0f, -1.0f) * d0
                 + float3(-1.0f, -1.0f, 1.0f) * d1
                 + float3(-1.0f, 1.0f, -1.0f) * d2
                 + float3(1.0f, 1.0f, 1.0f) * d3;
        float nl = length(n);
        hit.normal = (nl > 1e-6f) ? (n / nl) : float3(0.0f, 1.0f, 0.0f);
    }

    hit.prox_water = pw;
    hit.prox_ember = pe;
    hit.water_d = (pw > 0.01f) ? (-log(max(pw, 1e-4f)) * 0.58f) : 4.0f;
    return hit;
}

// ============================================================================
// 6. IPC / libuipc-Compatible C^2 Barrier, C^1 Friction & 3x3 SPD Solver
// ============================================================================

// C^2 IPC Barrier: b(d; d_hat) = -kappa * (d - d_hat)^2 * ln(d / d_hat) for 0 < d < d_hat
// Returns (db_dd, d2b_dd2) clamped cleanly against numerical blow-up near d -> 0+
inline float2 ipc_barrier_derivs(float d, float d_hat, float kappa) {
    if (d >= d_hat) return float2(0.0f, 0.0f);
    float ds = max(d, 1e-4f * d_hat);
    float ratio = ds / d_hat;
    float ln_r = log(ratio);
    float diff = ds - d_hat; // < 0
    float g = -kappa * (2.0f * diff * ln_r + (diff * diff) / ds); // < 0 (repulsive!)
    float h = -kappa * (2.0f * ln_r + (diff * (3.0f * ds + d_hat)) / (ds * ds)); // > 0 (convex!)
    return float2(g, max(h, 0.0f));
}

// IPC C^1 Mollified Coulomb Friction scalar weight f1(u)/u for tangential slip u = ||u_T||
inline float ipc_friction_coeff(float u, float eps_v) {
    if (u >= eps_v) return 1.0f / max(u, 1e-8f);
    return (-u / (eps_v * eps_v)) + (2.0f / eps_v);
}

// Closed-form 3x3 Symmetric Positive-Definite solver: solve H * x = b
// H stored as (h00, h11, h22) diagonal + (h01, h02, h12) off-diagonal
inline float3 solve_sym3x3(float3 diag, float3 off, float3 b) {
    float a = diag.x;
    float d = diag.y;
    float f = diag.z;
    float b01 = off.x;
    float c02 = off.y;
    float e12 = off.z;

    // Cofactors of symmetric 3x3
    float c00 = d * f - e12 * e12;
    float c01 = -(b01 * f - e12 * c02);
    float c02_cof = b01 * e12 - d * c02;
    float c11 = a * f - c02 * c02;
    float c12 = -(a * e12 - b01 * c02);
    float c22 = a * d - b01 * b01;

    float det = a * c00 + b01 * c01 + c02 * c02_cof;
    if (det <= 1e-10f) {
        // Fallback diagonal damped step (never NaNs!)
        return float3(b.x / max(a, 1e-4f), b.y / max(d, 1e-4f), b.z / max(f, 1e-4f));
    }
    float inv_det = 1.0f / det;
    return float3(
        (c00 * b.x + c01 * b.y + c02_cof * b.z) * inv_det,
        (c01 * b.x + c11 * b.y + c12 * b.z) * inv_det,
        (c02_cof * b.x + c12 * b.y + c22 * b.z) * inv_det
    );
}

// Phase-aware friction coefficient driven directly by PhaseTree material & capillary wetness
inline float phase_friction_mu(uint env_phase, float wetness) {
    float base_mu = 0.55f;
    if (env_phase == HF_PHASE_CLAY)      base_mu = 0.65f;
    if (env_phase == HF_PHASE_PORCELAIN) base_mu = 0.20f;
    if (env_phase == HF_PHASE_LACQUER)   base_mu = 0.25f;
    if (env_phase == HF_PHASE_BRASS)     base_mu = 0.72f; // high traction on spinning brass gear teeth!
    if (env_phase == HF_PHASE_EMBER)     base_mu = 0.60f;
    return lerp(base_mu, 0.08f, clamp(wetness * 0.85f, 0.0f, 1.0f));
}

// Planar-DAT directional half-space filter: projects displacement dx so that for every
// active obstacle plane (n_k, safe_d_k), motion TOWARD the obstacle satisfies:
//    -dot(dx, n_k) <= safe_d_k
// while leaving tangential sliding completely unconstrained!
inline float3 apply_planar_dat_filter(
    float3 dx,
    float4 p0,
    float4 p1,
    float4 p2,
    float4 p3,
    float max_step_cap) {

    float3 out = dx;
    // 2 sweeps of Dykstra/POCS half-space projection over up to 4 active contact planes
    for (uint iter = 0u; iter < 2u; iter++) {
        if (p0.w < 99.0f) {
            float pen = -dot(out, p0.xyz) - p0.w;
            if (pen > 0.0f) out += p0.xyz * pen;
        }
        if (p1.w < 99.0f) {
            float pen = -dot(out, p1.xyz) - p1.w;
            if (pen > 0.0f) out += p1.xyz * pen;
        }
        if (p2.w < 99.0f) {
            float pen = -dot(out, p2.xyz) - p2.w;
            if (pen > 0.0f) out += p2.xyz * pen;
        }
        if (p3.w < 99.0f) {
            float pen = -dot(out, p3.xyz) - p3.w;
            if (pen > 0.0f) out += p3.xyz * pen;
        }
    }
    float len = length(out);
    if (len > max_step_cap && len > 1e-8f) {
        out *= (max_step_cap / len);
    }
    return out;
}

} // namespace ogc_pt
