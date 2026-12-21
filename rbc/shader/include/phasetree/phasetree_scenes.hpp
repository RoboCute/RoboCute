#pragma once
// Benchmark & HatFactory Showcase Scenes for The PhaseTree (SIGGRAPH 2026) Reproduction
// Scene 0: Official Hourglass (Paper Fig. 18 cutaway & Fig. 22 refractive glass) + Monolithic parity
// Scene 1: Official Operators Showcase (Entremet SmoothLayered Fig. 13 + Contact + Non-manifold Interface Fig. 25)
// Scene 2: HatFactory 8-Phase Clay/Porcelain/Lacquer/Kintsugi/Glass/Water/Ember/Gear Diorama (+ dynamic brush)
// Scene 3: Parametric Phase-Count & Primitive-Count Scaling Stress Benchmark (Paper Fig. 20)

#include <phasetree/phasetree_core.hpp>

namespace phasetree {

using namespace luisa::shader;

// ============================================================================
// Scene 0: Official Hourglass (Arches-Team/PhaseTree/GLSL/hourglass.glsl)
// Phases: 0=Metal, 1=Glass (transparent in PBR mode!), 2=Sand, 3=Wood
// params.x: cutaway enable (>0.5 = Fig. 18 quarter cutaway, <=0.5 = Fig. 22 intact glass)
// ============================================================================

inline float hourglass_wood(float3 p) {
    float3 pz = float3(p.x, p.y, abs(p.z));
    return op_d(
        op_round(sd_cylinder(pz, float3(0.0f, 0.0f, 6.1f), float3(0.0f, 0.0f, 6.7f), 5.3f), 0.1f),
        sd_cylinder(pz, float3(0.0f, 0.0f, 5.8f), float3(0.0f, 0.0f, 7.0f), 2.2f)
    );
}

inline float hourglass_metal(float3 p) {
    const float offset = 0.2f;
    float3 q = float3(abs(p.x), abs(p.y), p.z);
    q -= float3(3.0f, 3.0f, 0.0f);

    float b = sd_capsule(q, float3(0.0f, 0.0f, -8.0f), float3(0.0f, 0.0f, 8.0f), 1.0f + offset);
    if (b > 0.0f) return b + offset;

    float angle = q.z;
    float ca = cos(angle);
    float sa = sin(angle);
    float3 qr = float3(q.x * ca - q.y * sa, q.x * sa + q.y * ca, q.z);
    float c = sd_box(qr, float3(0.0f), float3(0.35f, 0.35f, 5.9f)) / 1.5f;

    float3 qq = float3(q.x, q.y, abs(q.z));
    c = op_u(c, sd_cylinder(qq, float3(0.0f, 0.0f, 5.8f), float3(0.0f, 0.0f, 6.0f), 0.6f));
    c = op_u(c, sd_cylinder(qq, float3(0.0f, 0.0f, 5.9f), float3(0.0f, 0.0f, 7.1f), 0.4f));
    c = op_u(c, sd_cylinder(qq, float3(0.0f, 0.0f, 6.8f), float3(0.0f, 0.0f, 7.0f), 0.6f));
    c = op_su(c, sd_sphere(qq, float3(0.0f, 0.0f, 7.7f), 0.5f), 0.1f);
    return c;
}

inline float4 hourglass_glass_and_sand(float3 p) {
    const float offset = 0.2f;
    float gu = sd_sphere(p, float3(0.0f, 0.0f, 3.5f), 3.1f);
    float gl = sd_sphere(p, float3(0.0f, 0.0f, -3.5f), 3.1f);

    float b = op_round(op_u(gu, gl), 1.0f) + offset;
    if (b > 0.0f) {
        return float4(PT_INF, b + offset, b + offset, PT_INF);
    }

    float g = op_su(gl, gu, 0.54f);
    float gg = op_su(
        sd_sphere(p, float3(0.0f, 0.0f, -3.5f), 3.0f),
        sd_sphere(p, float3(0.0f, 0.0f, 3.5f), 3.0f),
        0.51f
    );
    g = op_sd(g, gg, 0.0005f);

    float s = op_i(sd_box(p, float3(0.0f, 0.0f, 1.25f), float3(4.0f, 4.0f, 1.25f)), gg);
    float t = op_i(
        op_round(sd_cone_z(p - float3(0.0f, 0.0f, -3.0f), float2(sin(PT_PI / 3.5f), cos(PT_PI / 3.5f)), 3.5f), 0.2f),
        gg
    );
    s = op_u(s, t);
    return pt4_under(pt4_set(g, 1u), pt4_set(s, 2u));
}

inline Phase8 scene_hourglass_multiphase(float3 p, float4 params) {
    // Convert Y-up camera space to Z-up official Hourglass space (so all scenes share Y-up!)
    // Actually keep official Z-up if params.w > 0.5, else Y-up: map (x, y, z) -> (x, -z, y)
    float3 q = (params.w > 0.5f) ? p : float3(p.x, -p.z, p.y);
    q.z -= 5.0f;

    float4 glass = hourglass_glass_and_sand(q);
    float4 metal = pt4_set(hourglass_metal(q), 0u);
    float4 wood  = pt4_set(hourglass_wood(q), 3u);

    float4 v = pt4_over(glass, wood);
    v = pt4_under(metal, v);

    if (params.x > 0.5f) {
        // Cut out a quarter (matches official hourglass.glsl)
        v = pt4_difference(v, sd_box(q, float3(-5.0f, -5.0f, 0.0f), float3(5.0f, 5.0f, 11.0f)));
        const float a = PT_PI * 0.25f;
        float ca = cos(a);
        float sa = sin(a);
        float3 qr = float3(q.x * ca - q.y * sa, q.x * sa + q.y * ca, q.z);
        v = pt4_difference(v, sd_box(qr, float3(-5.0f, -5.0f, 0.0f), float3(5.0f, 5.0f, 11.0f)));
    }

    return pt8_from_pt4(v);
}

// Monolithic single-phase equivalent for Table 1 parity benchmark
inline float scene_hourglass_monolithic(float3 p, float4 params) {
    float3 q = (params.w > 0.5f) ? p : float3(p.x, -p.z, p.y);
    q.z -= 5.0f;

    float w = hourglass_wood(q);
    float m = hourglass_metal(q);

    const float offset = 0.2f;
    float gu = sd_sphere(q, float3(0.0f, 0.0f, 3.5f), 3.1f);
    float gl = sd_sphere(q, float3(0.0f, 0.0f, -3.5f), 3.1f);
    float b = op_round(op_u(gu, gl), 1.0f) + offset;
    float gs = b + offset;
    if (b <= 0.0f) {
        float g = op_su(gl, gu, 0.54f);
        float gg = op_su(
            sd_sphere(q, float3(0.0f, 0.0f, -3.5f), 3.0f),
            sd_sphere(q, float3(0.0f, 0.0f, 3.5f), 3.0f),
            0.51f
        );
        g = op_sd(g, gg, 0.0005f);
        float s = op_i(sd_box(q, float3(0.0f, 0.0f, 1.25f), float3(4.0f, 4.0f, 1.25f)), gg);
        float t = op_i(
            op_round(sd_cone_z(q - float3(0.0f, 0.0f, -3.0f), float2(sin(PT_PI / 3.5f), cos(PT_PI / 3.5f)), 3.5f), 0.2f),
            gg
        );
        gs = op_u(g, op_u(s, t));
    }

    float d = op_u3(w, m, gs);
    if (params.x > 0.5f) {
        d = op_d(d, sd_box(q, float3(-5.0f, -5.0f, 0.0f), float3(5.0f, 5.0f, 11.0f)));
        const float a = PT_PI * 0.25f;
        float ca = cos(a);
        float sa = sin(a);
        float3 qr = float3(q.x * ca - q.y * sa, q.x * sa + q.y * ca, q.z);
        d = op_d(d, sd_box(qr, float3(-5.0f, -5.0f, 0.0f), float3(5.0f, 5.0f, 11.0f)));
    }
    return d;
}

// ============================================================================
// Scene 1: Paper Operators Gallery (Entremet Fig. 13 + ContactSmooth + Interface Fig. 25)
// params.x: submode (0 = Entremet SmoothLayered Fig. 13, 1 = ContactSmooth Fig. 11, 2 = Non-manifold Interface Fig. 25)
// params.y: animated contact alpha / cutaway parameter
// ============================================================================

inline Phase8 scene_operators_showcase(float3 p, float4 params) {
    uint sub = uint(params.x + 0.5f);
    if (sub == 0u) {
        // Entremet (Paper Fig. 13): inner cream half-sphere -> Layer (biscuit) -> Over (nuts) -> SmoothLayered (chocolate shell)
        float base = op_i(sd_sphere(p, float3(0.0f, 0.0f, 0.0f), 2.4f), -p.y);
        float4 v = pt4_set(base, 0u);
        v = pt4_layered(v, 0.35f, 1u);

        // Ring of embedded nuts (phase 2) placed Over cream + biscuit
        float nuts = PT_INF;
        for (int k = 0; k < 8; ++k) {
            float ang = float(k) * (2.0f * PT_PI / 8.0f);
            float3 nc = float3(cos(ang) * 1.95f, 1.35f, sin(ang) * 1.95f);
            nuts = op_u(nuts, sd_sphere(p, nc, 0.42f));
        }
        v = pt4_over(v, pt4_set(nuts, 2u));
        // Outer smooth chocolate coating (phase 3) via SmoothLayered!
        v = pt4_smooth_layered(v, 0.45f, 0.55f, 3u);
        // Quarter cutaway in (+X, +Z) to reveal all 4 nested phase layers cleanly!
        float cut = sd_box(p, float3(2.5f, 2.0f, 2.5f), float3(2.5f, 3.0f, 2.5f));
        v = pt4_difference(v, cut);
        return pt8_from_pt4(v);
    } else if (sub == 1u) {
        // Animated ContactSmooth (Paper Fig. 11) + Change
        float a = op_su(sd_sphere(p, float3(-1.8f, 0.0f, 0.0f), 2.4f), sd_sphere(p, float3(0.0f, 2.2f, 0.0f), 1.6f), 0.45f);
        float b = sd_sphere(p, float3(1.8f, 0.0f, 0.0f), 2.4f);
        float alpha = clamp(params.y, 0.05f, 0.95f);
        float4 v = pt4_contact_smooth(a, b, 1u, 2u, 0.45f, alpha);
        // Localized Change patch on left lobe
        float patch = sd_sphere(p, float3(-2.6f, 0.8f, 1.4f), 1.25f);
        v = pt4_change(v, patch, 1u, 3u);
        // Front cutaway to inspect internal contact interface
        v = pt4_difference(v, sd_box(p, float3(0.0f, 0.0f, 5.2f), float3(6.0f, 6.0f, 5.0f)));
        return pt8_from_pt4(v);
    } else {
        // Non-manifold 4-phase triple & quadruple junction Interface Extraction (Paper Fig. 25)
        float s0 = sd_sphere(p, float3(-1.2f,  0.9f,  0.5f), 2.2f);
        float s1 = sd_sphere(p, float3( 1.2f,  0.9f, -0.5f), 2.2f);
        float s2 = sd_sphere(p, float3( 0.0f, -1.1f,  0.9f), 2.2f);
        float s3 = sd_sphere(p, float3( 0.0f, -0.4f, -1.3f), 2.2f);
        float4 v01 = pt4_contact(s0, s1, 0u, 1u, 0.5f);
        float4 v23 = pt4_contact(s2, s3, 2u, 3u, 0.5f);
        float4 v = pt4_over(v01, v23);
        if (params.y > 0.5f) {
            // Extract thin non-manifold interfaces!
            v = pt4_interface_all(v, 0.09f);
        }
        return pt8_from_pt4(v);
    }
}

// ============================================================================
// Scene 2: HatFactory 8-Phase Clay/Porcelain/Lacquer/Kintsugi/Glass/Water/Ember/Gear Diorama
// World box: [-5.5, 5.5] x [-2.2, 6.2] x [-5.5, 5.5]
// params.x: lacquer peel amount [0..1] (0.55 default)
// params.y: kiln/rain brush intensity [0..1]
// params.z: dynamic brush x-offset
// params.w: dynamic brush active (>0.5 enables live PhaseChange/Carve brush!)
// ============================================================================

inline float hf_clay_figurine_sdf(float3 p) {
    // Bounding proxy for fast early-out
    float proxy = sd_sphere(p, float3(0.0f, 1.9f, 0.0f), 2.95f);
    if (proxy > 0.35f) return proxy + 0.15f;

    // Hand-pinched asymmetric clay torso + belly + head + short arms
    float torso = sd_ellipsoid_bound(p, float3(0.0f, 1.18f, 0.0f), float3(1.18f, 1.32f, 1.12f));
    float hips  = sd_sphere(p, float3(0.0f, 0.58f, 0.05f), 1.08f);
    float head  = sd_ellipsoid_bound(p, float3(0.05f, 2.75f, 0.04f), float3(0.86f, 0.80f, 0.84f));
    float neck  = sd_capsule(p, float3(0.0f, 2.0f, 0.0f), float3(0.04f, 2.55f, 0.02f), 0.44f);
    float arm_l = sd_capsule(p, float3(-0.92f, 1.65f, 0.1f), float3(-1.55f, 0.92f, 0.45f), 0.30f);
    float arm_r = sd_capsule(p, float3( 0.95f, 1.65f, 0.05f), float3( 1.58f, 1.18f, 0.35f), 0.30f);

    float d = op_su(torso, hips, 0.25f);
    d = op_su(d, neck, 0.20f);
    d = op_su(d, head, 0.18f);
    d = op_su(d, arm_l, 0.22f);
    d = op_su(d, arm_r, 0.22f);

    // Subtle hand-pinched clay thumbprints (bounded 1-Lipschitz displacement)
    float pinch = 0.045f * sin(p.x * 3.1f + p.y * 2.2f) * cos(p.z * 2.9f - p.y * 1.7f);
    float thumb = sd_sphere(p, float3(0.68f, 1.25f, 0.98f), 0.40f);
    d = op_sd(d + pinch, thumb, 0.12f);
    return d * 0.92f; // conservative 1-Lipschitz factor for pinch + ellipsoid
}

inline float hf_celadon_hat_sdf(float3 p) {
    // Iconic tilted HatFactory bamboo/celadon conical hat ("HAT-02 粗陶斗笠")
    // Slight whimsical tilt around Z and X
    float3 q = p - float3(0.08f, 3.38f, 0.04f);
    float ca = cos(-0.14f);
    float sa = sin(-0.14f);
    q = float3(q.x * ca - q.y * sa, q.x * sa + q.y * ca, q.z);

    float proxy = sd_sphere(q, float3(0.0f, 0.35f, 0.0f), 2.35f);
    if (proxy > 0.3f) return proxy + 0.1f;

    // Outer cone + hollow underside via smooth difference + rounded brim torus
    float3 qc = float3(q.x, q.z, q.y - 1.35f);
    float outer_cone = op_round(sd_cone_z(qc, float2(sin(0.95f), cos(0.95f)), 1.25f), 0.08f);
    float inner_cone = sd_cone_z(qc + float3(0.0f, 0.0f, 0.22f), float2(sin(0.92f), cos(0.92f)), 1.20f);
    float hat = op_sd(outer_cone, inner_cone, 0.06f);
    float brim = sd_torus_y(q, float3(0.0f, 0.16f, 0.0f), 1.76f, 0.11f);
    float crown_knob = sd_sphere(q, float3(0.0f, 1.40f, 0.0f), 0.20f);
    return op_u(op_su(hat, brim, 0.10f), crown_knob);
}

inline float hf_brass_gear_sdf(float3 p) {
    float3 q = p - float3(0.0f, -0.58f, 0.0f);
    float proxy = sd_cylinder(q, float3(0.0f, -0.5f, 0.0f), float3(0.0f, 0.5f, 0.0f), 4.85f);
    if (proxy > 0.35f) return proxy + 0.1f;

    float ring_outer = sd_cylinder(q, float3(0.0f, -0.32f, 0.0f), float3(0.0f, 0.32f, 0.0f), 4.15f);
    float ring_inner = sd_cylinder(q, float3(0.0f, -0.45f, 0.0f), float3(0.0f, 0.45f, 0.0f), 3.35f);
    float gear = op_d(ring_outer, ring_inner);

    // 16 gear teeth via angular domain repetition (1-Lipschitz safe)
    float ang = atan2(q.z, q.x);
    float sector = 2.0f * PT_PI / 16.0f;
    float a = ang - sector * round(ang / sector);
    float rad = length(q.xz);
    float3 qt = float3(rad * cos(a) - 4.28f, q.y, rad * sin(a));
    float tooth = op_round(sd_box(qt, float3(0.0f), float3(0.28f, 0.26f, 0.24f)), 0.04f);
    return op_u(gear, tooth);
}

inline float hf_glass_vessel_sdf(float3 p) {
    // Transparent glass paint-extraction vessel standing beside the figurine
    float3 c = float3(2.35f, 1.30f, 1.15f);
    float bulb = sd_sphere(p, c, 1.05f);
    float neck = sd_cylinder(p, c + float3(0.0f, 0.75f, 0.0f), c + float3(0.0f, 1.72f, 0.0f), 0.38f);
    return op_su(bulb, neck, 0.22f);
}

inline float hf_kiln_hearth_sdf(float3 p) {
    // Glowing kiln embers nested in a small ceramic pit on the left-front
    float3 c = float3(-2.35f, 0.22f, 1.35f);
    float e0 = sd_sphere(p, c + float3(-0.22f, 0.05f,  0.10f), 0.42f);
    float e1 = sd_sphere(p, c + float3( 0.25f, 0.00f, -0.15f), 0.38f);
    float e2 = sd_sphere(p, c + float3( 0.02f, 0.20f,  0.22f), 0.34f);
    return op_su(op_su(e0, e1, 0.14f), e2, 0.14f);
}

inline Phase8 scene_hatfactory_diorama(float3 p, float4 params) {
    // 1. Sculpted Diorama Clay Base (terraced clay island with water basin + kiln hollow)
    float base_cyl = op_round(sd_cylinder(p, float3(0.0f, -1.25f, 0.0f), float3(0.0f, 0.02f, 0.0f), 3.75f), 0.14f);
    float terrace  = op_round(sd_cylinder(p, float3(-0.35f, -0.30f, -0.45f), float3(-0.35f, 0.36f, -0.45f), 2.15f), 0.16f);
    float clay_base = op_su(base_cyl, terrace, 0.28f);

    // Carve water pool basin on right-front & kiln hearth pit on left-front
    float pool_cut = sd_ellipsoid_bound(p, float3(1.65f, 0.22f, 1.45f), float3(1.55f, 0.55f, 1.35f));
    float kiln_cut = sd_sphere(p, float3(-2.35f, 0.40f, 1.35f), 0.85f);
    clay_base = op_sd(clay_base, pool_cut, 0.16f);
    clay_base = op_sd(clay_base, kiln_cut, 0.12f);

    // 2. Live Clay Figurine + Thick Gloss Lacquer Shell via PhaseTree SmoothLayered!
    float fig = hf_clay_figurine_sdf(p);
    Phase8 fig_pt = pt8_set(fig, HF_PHASE_CLAY);
    fig_pt = pt8_smooth_layered(fig_pt, 0.14f, 0.12f, HF_PHASE_LACQUER);

    // Phase-Specific Difference: Peel away part of the lacquer shell to reveal exposed clay core!
    // Peel mask = diagonal wave + window controlled by params.x
    float peel_amt = clamp(params.x, 0.0f, 1.0f);
    float peel_plane = (p.x * 0.72f + p.z * 0.55f - (p.y - 1.55f) * 0.42f) + (peel_amt - 0.5f) * 2.6f;
    float peel_wave = 0.22f * sin(p.y * 4.5f + p.z * 3.8f) + 0.15f * cos(p.x * 5.2f);
    float peel_region = (peel_plane + peel_wave) * 0.75f;
    // Also cut a dramatic torso peel window on the front-right so both shell thickness & core show clearly
    float peel_window = sd_sphere(p, float3(0.45f, 1.35f, 0.92f), 0.45f + 0.65f * peel_amt);
    float peel_cut = op_u(peel_region, peel_window);
    fig_pt = pt8_phase_difference(fig_pt, peel_cut, HF_PHASE_LACQUER);

    // 4. Kintsugi Molten Gold Seams via PhaseTree Change operator along 3D crack planes!
    float crack_warp = 0.18f * sin(p.y * 5.5f + p.x * 3.1f) + 0.10f * cos(p.z * 6.0f);
    float crack1 = abs((p.x * 0.85f - p.y * 0.45f + 0.52f) + crack_warp) - 0.045f;
    float crack2 = abs((p.z * 0.80f + p.y * 0.50f - 0.72f) - crack_warp * 0.8f) - 0.040f;
    float crack_mask = op_i(op_u(crack1, crack2), sd_sphere(p, float3(0.0f, 1.55f, 0.0f), 2.3f));
    fig_pt = pt8_change(fig_pt, crack_mask, HF_PHASE_CLAY, HF_PHASE_KINTSUGI);

    // Fuse figurine seamlessly with sculpted clay base using Paper Sec 5.3 PhaseSmoothOver!
    Phase8 world = pt8_phase_smooth_over(fig_pt, clay_base, HF_PHASE_CLAY, 0.22f);

    // 5. Shallow Water Pool (phase 5) in contact with clay base via ContactSmooth (zero seam overlap!)
    float water_box = op_i(
        sd_ellipsoid_bound(p, float3(1.65f, -0.05f, 1.45f), float3(1.65f, 0.42f, 1.45f)),
        p.y - (-0.02f)
    );
    world = pt8_under_single(world, water_box, HF_PHASE_WATER);

    // 6. Celadon Porcelain Hat (phase 3) placed Over head
    float hat = hf_celadon_hat_sdf(p);
    // Add thin Kintsugi repair rim along one fracture line on the porcelain hat!
    Phase8 hat_pt = pt8_set(hat, HF_PHASE_PORCELAIN);
    float hat_crack = abs(p.x - p.z * 0.6f - 0.45f + 0.12f * sin(p.y * 8.0f)) - 0.032f;
    hat_pt = pt8_change(hat_pt, hat_crack, HF_PHASE_PORCELAIN, HF_PHASE_KINTSUGI);
    world = pt8_over(world, hat_pt);

    // 7. Transparent Glass Extraction Vessel (phase 4) filled halfway with glowing liquid (water phase 5)
    //    Demonstrates PhaseTree ThinShell + internal phase contact with zero non-manifold cracks!
    float vessel_f = hf_glass_vessel_sdf(p);
    Phase8 vessel_pt = pt8_thin_shell(vessel_f, 0.085f, HF_PHASE_GLASS, HF_PHASE_WATER);
    // Keep water only in the bottom half of the vessel interior!
    float liquid_level = p.y - 1.38f;
    vessel_pt = pt8_phase_intersect(vessel_pt, liquid_level, HF_PHASE_WATER);
    // Trim top of vessel neck open cleanly above y = 2.95
    float neck_top_cut = sd_box(p, float3(2.35f, 3.45f, 1.15f), float3(0.6f, 0.52f, 0.6f));
    vessel_pt = pt8_difference(vessel_pt, neck_top_cut);
    world = pt8_over(world, vessel_pt);

    // 8. Kiln Hearth Embers (phase 6) + Steam-Factory Brass Gear Ring (phase 7)
    float embers = hf_kiln_hearth_sdf(p);
    world = pt8_over(world, pt8_set(embers, HF_PHASE_EMBER));

    float gear = hf_brass_gear_sdf(p);
    world = pt8_under_single(world, gear, HF_PHASE_BRASS);

    // 9. Optional Dynamic Live Brush (params.w > 0.5):
    //    Demonstrates real-time PhaseChange (kiln-bake Clay->Porcelain) or Carve brush for dirty-brick benchmarks!
    if (params.w > 0.5f) {
        float3 bc = float3(params.z, 1.35f, 0.85f);
        float brush = sd_sphere(p, bc, 0.72f);
        if (params.y > 0.5f) {
            // Localized kiln transmutation: Clay -> Kintsugi Gold + Carve hollow core
            world = pt8_change(world, brush, HF_PHASE_CLAY, HF_PHASE_KINTSUGI);
            world = pt8_difference(world, sd_sphere(p, bc, 0.42f));
        } else {
            // Localized lacquer stripping + carving
            world = pt8_phase_difference(world, brush, HF_PHASE_LACQUER);
            world = pt8_difference(world, sd_sphere(p, bc, 0.45f));
        }
    }

    return world;
}

// Monolithic single-phase equivalent of Scene 2 for Table 1 overhead benchmarking
inline float scene_hatfactory_monolithic(float3 p, float4 params) {
    float base_cyl = op_round(sd_cylinder(p, float3(0.0f, -1.25f, 0.0f), float3(0.0f, 0.02f, 0.0f), 3.75f), 0.14f);
    float terrace  = op_round(sd_cylinder(p, float3(-0.35f, -0.30f, -0.45f), float3(-0.35f, 0.36f, -0.45f), 2.15f), 0.16f);
    float clay_base = op_su(base_cyl, terrace, 0.28f);
    float pool_cut = sd_ellipsoid_bound(p, float3(1.65f, 0.22f, 1.45f), float3(1.55f, 0.55f, 1.35f));
    float kiln_cut = sd_sphere(p, float3(-2.35f, 0.40f, 1.35f), 0.85f);
    clay_base = op_sd(clay_base, pool_cut, 0.16f);
    clay_base = op_sd(clay_base, kiln_cut, 0.12f);

    float fig = hf_clay_figurine_sdf(p);
    float peel_amt = clamp(params.x, 0.0f, 1.0f);
    float peel_plane = (p.x * 0.72f + p.z * 0.55f - (p.y - 1.55f) * 0.42f) + (peel_amt - 0.5f) * 2.6f;
    float peel_wave = 0.22f * sin(p.y * 4.5f + p.z * 3.8f) + 0.15f * cos(p.x * 5.2f);
    float peel_cut = op_u((peel_plane + peel_wave) * 0.75f, sd_sphere(p, float3(0.45f, 1.35f, 0.92f), 0.45f + 0.65f * peel_amt));
    float shell = op_d(op_d(fig - 0.14f, fig), peel_cut);

    float water_box = op_i(
        sd_ellipsoid_bound(p, float3(1.65f, -0.05f, 1.45f), float3(1.65f, 0.42f, 1.45f)),
        p.y + 0.02f
    );
    float hat = hf_celadon_hat_sdf(p);
    float vessel = op_d(abs(hf_glass_vessel_sdf(p)) - 0.085f, sd_box(p, float3(2.35f, 3.45f, 1.15f), float3(0.6f, 0.52f, 0.6f)));
    float embers = hf_kiln_hearth_sdf(p);
    float gear = hf_brass_gear_sdf(p);

    float d = op_u(clay_base, op_u(fig, shell));
    d = op_u(d, op_u(water_box, hat));
    d = op_u(d, op_u3(vessel, embers, gear));
    return d;
}

// ============================================================================
// Scene 3: Parametric Complexity & Phase-Count Scaling Stress Benchmark (Fig. 20)
// params.x: num_primitives (16..192, arranged in Fibonacci spiral clusters)
// params.y: num_phases (2..8 active phases in Phase8; for 16/32 simulated loops in scaling test)
// ============================================================================

inline Phase8 scene_scaling_stress(float3 p, float4 params) {
    float proxy = sd_sphere(p, float3(0.0f, 1.0f, 0.0f), 4.8f);
    if (proxy > 0.35f) {
        Phase8 infp = pt8_inf();
        infp.lo.x = proxy + 0.1f;
        return infp;
    }

    uint n_prims = uint(clamp(params.x, 8.0f, 192.0f));
    uint n_phases = uint(clamp(params.y, 2.0f, 8.0f));

    // Core central sphere
    Phase8 acc = pt8_set(sd_sphere(p, float3(0.0f, 1.0f, 0.0f), 1.65f), 0u);

    // Fibonacci spiral multiphase beads & layered tendrils
    const float golden = 2.39996323f;
    for (uint i = 0u; i < n_prims; ++i) {
        float fi = float(i) + 0.5f;
        float fn = float(n_prims);
        float y = 1.0f - (2.0f * fi) / fn;
        float r_xy = sqrt(max(1.0f - y * y, 0.0f));
        float theta = golden * fi;
        float shell_r = 1.85f + 0.65f * sin(fi * 0.73f);
        float3 c = float3(cos(theta) * r_xy * shell_r, 1.0f + y * shell_r, sin(theta) * r_xy * shell_r);
        float rad = 0.38f + 0.14f * cos(fi * 1.17f);
        float s = sd_sphere(p, c, rad);
        uint ph = i % n_phases;
        acc = pt8_over(acc, pt8_set(s, ph));
    }
    return acc;
}

// Unified scene dispatcher
inline Phase8 eval_scene_multiphase(uint scene_id, float3 p, float4 params) {
    if (scene_id == 0u) return scene_hourglass_multiphase(p, params);
    if (scene_id == 1u) return scene_operators_showcase(p, params);
    if (scene_id == 2u) return scene_hatfactory_diorama(p, params);
    return scene_scaling_stress(p, params);
}

inline float eval_scene_monolithic(uint scene_id, float3 p, float4 params) {
    if (scene_id == 0u) return scene_hourglass_monolithic(p, params);
    if (scene_id == 2u) return scene_hatfactory_monolithic(p, params);
    return pt8_min_phase(eval_scene_multiphase(scene_id, p, params));
}

} // namespace phasetree
