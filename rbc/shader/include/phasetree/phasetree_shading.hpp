#pragma once
// Multiphase Shading, Distance-Driven Context-Aware Materials (Paper Sec 8),
// Studio Sky, AgX Tonemapping & False-Color Step Heatmaps for PhaseTree Reproduction.

#include <phasetree/phasetree_core.hpp>

namespace phasetree {

using namespace luisa::shader;

struct PhaseMaterial {
    float3 albedo;
    float roughness;
    float metallic;
    float clearcoat;
    float ior;          // > 1.0 && transparent > 0.5 -> refractive phase
    float transparent;  // 0 = opaque, 1 = transmissive
    float3 absorption;  // Beer-Lambert sigma_a per unit distance
    float3 emissive;
};

// Studio sky + warm kiln horizon gradient
inline float3 sample_studio_sky(float3 rd, uint scene_id) {
    float t = clamp(rd.y * 0.5f + 0.5f, 0.0f, 1.0f);
    if (scene_id == 2u) {
        // Warm HatFactory ceramic-kiln studio backdrop
        float3 low = float3(0.14f, 0.12f, 0.13f);
        float3 mid = float3(0.28f, 0.25f, 0.24f);
        float3 top = float3(0.48f, 0.56f, 0.68f);
        float3 c = (t < 0.5f) ? lerp(low, mid, t * 2.0f) : lerp(mid, top, (t - 0.5f) * 2.0f);
        float3 sun_dir = normalize(float3(0.55f, 0.65f, 0.52f));
        float sun_glow = pow(max(dot(rd, sun_dir), 0.0f), 24.0f);
        c += float3(1.0f, 0.85f, 0.62f) * sun_glow * 0.55f;
        return c;
    }
    // Clean academic paper backdrop (cool neutral sky + floor reflection hint)
    float3 bot = float3(0.45f, 0.47f, 0.54f);
    float3 top = float3(0.76f, 0.80f, 0.92f);
    float3 c = lerp(bot, top, pow(t, 0.8f));
    float3 key_dir = normalize(float3(-0.45f, 0.72f, 0.52f));
    c += float3(1.0f, 0.96f, 0.90f) * pow(max(dot(rd, key_dir), 0.0f), 32.0f) * 0.35f;
    return c;
}

// Checkered studio ground plane (for Hourglass glass refraction parity, Paper Fig. 22)
inline float3 sample_studio_floor(float3 p, uint scene_id) {
    if (scene_id == 2u) {
        // Subtle matte clay-workbench table
        float r = length(p.xz);
        float vignette = exp(-r * r * 0.008f);
        float grain = pt_value_noise3(p * 3.5f) * 0.03f;
        return float3(0.18f + grain, 0.16f + grain, 0.15f + grain) * (0.35f + 0.65f * vignette);
    }
    int cx = pt_floor_int(p.x * 0.35f);
    int cz = pt_floor_int(p.z * 0.35f);
    int parity = (cx + cz) & 1;
    float r = length(p.xz);
    float fade = exp(-r * r * 0.0012f);
    float3 tile = select(float3(0.84f, 0.85f, 0.87f), float3(0.32f, 0.34f, 0.38f), parity == 0);
    return lerp(float3(0.62f, 0.65f, 0.72f), tile, fade);
}

// Official Arches-Team/PhaseTree debug palette (0 red, 1 green, 2 yellow, 3 blue + 4..7 extended)
inline float3 phase_debug_color(uint m) {
    if (m == 0u) return float3(0.95f, 0.18f, 0.16f);
    if (m == 1u) return float3(0.10f, 0.78f, 0.25f);
    if (m == 2u) return float3(0.92f, 0.80f, 0.12f);
    if (m == 3u) return float3(0.14f, 0.38f, 0.92f);
    if (m == 4u) return float3(0.35f, 0.85f, 0.95f);
    if (m == 5u) return float3(0.12f, 0.55f, 0.82f);
    if (m == 6u) return float3(0.98f, 0.42f, 0.08f);
    return float3(0.82f, 0.64f, 0.26f);
}

// Per-scene physically based material lookup + Distance-Driven Context-Aware Shading!
// prox_water / prox_ember in [0, 1]: driven directly by exp(-phi_other / length_scale)
// without ANY extra spatial query (Paper Section 8 Future Work!)
inline PhaseMaterial get_phase_material(
    uint scene_id,
    uint phase_id,
    float3 p,
    float3 n,
    float prox_water,
    float prox_ember,
    float prox_lacquer,
    bool enable_refraction) {

    PhaseMaterial mat;
    mat.albedo = float3(0.75f);
    mat.roughness = 0.5f;
    mat.metallic = 0.0f;
    mat.clearcoat = 0.0f;
    mat.ior = 1.5f;
    mat.transparent = 0.0f;
    mat.absorption = float3(0.0f);
    mat.emissive = float3(0.0f);

    if (scene_id == 0u) {
        // Hourglass: 0=Metal, 1=Glass, 2=Sand, 3=Wood
        if (phase_id == 0u) {
            mat.albedo = float3(0.56f, 0.58f, 0.62f);
            mat.roughness = 0.24f;
            mat.metallic = 0.88f;
        } else if (phase_id == 1u) {
            mat.albedo = float3(0.82f, 0.89f, 0.98f);
            mat.roughness = 0.05f;
            mat.clearcoat = 1.0f;
            mat.ior = 1.48f;
            mat.transparent = enable_refraction ? 1.0f : 0.0f;
            mat.absorption = float3(0.18f, 0.10f, 0.05f);
        } else if (phase_id == 2u) {
            float grain = pt_value_noise3(p * 12.0f) * 0.06f;
            mat.albedo = float3(0.74f + grain, 0.66f + grain, 0.46f + grain * 0.5f);
            mat.roughness = 0.86f;
        } else {
            float ring = sin(length(p.xz) * 5.0f + pt_value_noise3(p * 2.0f) * 2.5f) * 0.5f + 0.5f;
            mat.albedo = lerp(float3(0.46f, 0.28f, 0.14f), float3(0.68f, 0.45f, 0.25f), ring);
            mat.roughness = 0.62f;
        }
        return mat;
    }

    if (scene_id == 1u) {
        // Operators Gallery (Entremet / Contact / Interface)
        if (phase_id == 0u) {
            mat.albedo = float3(0.92f, 0.88f, 0.72f); // Vanilla cream
            mat.roughness = 0.48f;
        } else if (phase_id == 1u) {
            mat.albedo = float3(0.84f, 0.58f, 0.42f); // Terracotta / biscuit
            mat.roughness = 0.72f;
        } else if (phase_id == 2u) {
            mat.albedo = float3(0.22f, 0.62f, 0.56f); // Celadon / pistachio
            mat.roughness = 0.35f;
            mat.clearcoat = 0.4f;
        } else {
            mat.albedo = float3(0.32f, 0.16f, 0.09f); // Dark glossy chocolate / glaze
            mat.roughness = 0.25f;
            mat.clearcoat = 0.85f;
        }
        return mat;
    }

    if (scene_id == 2u) {
        // HatFactory 8-Phase Diorama!
        if (phase_id == HF_PHASE_CLAY) {
            // Live Clay: warm terracotta-buff + subtle procedural fingerprints/clay pores
            float fp = sin(length(p.xy * 18.0f + float2(pt_value_noise3(p * 3.0f) * 4.0f))) * 0.035f;
            float pores = pt_value_noise3(p * 16.0f) * 0.04f;
            float3 dry_clay = float3(0.68f + fp + pores, 0.52f + fp * 0.8f + pores, 0.40f + pores * 0.7f);
            float3 wet_clay = float3(0.24f, 0.17f, 0.12f);
            float3 baked_clay = float3(0.56f, 0.26f, 0.14f);

            // DISTANCE-DRIVEN CONTEXT-AWARE SHADING (Paper Sec 8 Future Work!):
            // 1) Capillary wetness near WATER phase -> darkens clay & drops roughness to glistening wet sheen!
            float w = smoothstep(0.08f, 0.92f, prox_water);
            // 2) Kiln thermal baking near EMBER phase -> warms clay & adds subtle kiln-scorch & glow!
            float h = smoothstep(0.10f, 0.95f, prox_ember);
            // 3) Lacquer peel contact darkening right near the GLOSS_LACQUER rim!
            float rim_ao = 1.0f - 0.32f * smoothstep(0.35f, 0.95f, prox_lacquer);

            float3 col = lerp(dry_clay, baked_clay, h * 0.75f);
            col = lerp(col, wet_clay, w * 0.78f) * rim_ao;

            mat.albedo = col;
            mat.roughness = lerp(0.84f, 0.18f, w);
            mat.clearcoat = w * 0.65f;
            mat.emissive = float3(1.1f, 0.28f, 0.04f) * (h * h * 0.35f);
        } else if (phase_id == HF_PHASE_LACQUER) {
            // Thick Gloss Lacquer Shell ("油漆小丑"): high-chroma vermilion lacquer + thick clearcoat
            float peel_var = pt_value_noise3(p * 9.0f) * 0.03f;
            mat.albedo = float3(0.76f + peel_var, 0.12f, 0.10f);
            mat.roughness = 0.14f;
            mat.clearcoat = 1.0f;
        } else if (phase_id == HF_PHASE_KINTSUGI) {
            // Molten Kintsugi Gold Seam: warm metallic gold + kiln ember accent
            mat.albedo = float3(0.98f, 0.78f, 0.28f);
            mat.roughness = 0.16f;
            mat.metallic = 0.94f;
            mat.emissive = float3(0.85f, 0.45f, 0.08f) * (0.28f + 0.45f * prox_ember);
        } else if (phase_id == HF_PHASE_PORCELAIN) {
            // Fired Celadon Porcelain Hat: luminous jade-celadon glaze + crisp clearcoat
            float glaze_grad = clamp((p.y - 3.3f) * 0.5f, 0.0f, 1.0f);
            float crackle = smoothstep(0.06f, 0.0f, pt_voronoi3_edge(p * 6.5f).y);
            float3 celadon = lerp(float3(0.56f, 0.78f, 0.72f), float3(0.82f, 0.92f, 0.88f), glaze_grad);
            mat.albedo = lerp(celadon, float3(0.32f, 0.44f, 0.42f), crackle * 0.22f);
            mat.roughness = 0.12f;
            mat.clearcoat = 0.95f;
        } else if (phase_id == HF_PHASE_GLASS) {
            // Transparent Glass Extraction Vessel
            mat.albedo = float3(0.86f, 0.94f, 0.96f);
            mat.roughness = 0.04f;
            mat.clearcoat = 1.0f;
            mat.ior = 1.50f;
            mat.transparent = enable_refraction ? 1.0f : 0.0f;
            mat.absorption = float3(0.16f, 0.07f, 0.05f);
        } else if (phase_id == HF_PHASE_WATER) {
            // Luminous Shallow Water / Ceramic Slip Pool
            mat.albedo = float3(0.22f, 0.66f, 0.74f);
            mat.roughness = 0.06f;
            mat.clearcoat = 0.9f;
            mat.ior = 1.333f;
            mat.transparent = enable_refraction ? 1.0f : 0.0f;
            mat.absorption = float3(0.75f, 0.28f, 0.18f);
        } else if (phase_id == HF_PHASE_EMBER) {
            // Glowing Kiln Hearth Embers
            float pulse = pt_value_noise3(p * 8.0f) * 0.5f + 0.5f;
            mat.albedo = float3(0.18f, 0.06f, 0.04f);
            mat.roughness = 0.82f;
            mat.emissive = lerp(float3(1.6f, 0.25f, 0.02f), float3(3.2f, 1.35f, 0.22f), pulse);
        } else {
            // HF_PHASE_BRASS: Steam-Factory Brass Gear Ring
            float brush = pt_value_noise3(float3(p.x * 14.0f, p.y * 4.0f, p.z * 14.0f)) * 0.06f;
            float3 brass = float3(0.76f + brush, 0.56f + brush * 0.8f, 0.22f);
            // Wet tarnish near water!
            mat.albedo = lerp(brass, float3(0.28f, 0.38f, 0.34f), prox_water * 0.45f);
            mat.roughness = lerp(0.28f, 0.42f, prox_water);
            mat.metallic = 0.86f;
        }
        return mat;
    }

    // Scene 3: Scaling Stress Test (distinct pastel-ceramic palette for 8 phases)
    mat.albedo = lerp(float3(0.78f), phase_debug_color(phase_id), 0.72f);
    mat.roughness = 0.38f;
    mat.clearcoat = 0.35f;
    return mat;
}

// Compute simplified GGX + Clearcoat + Kiln Fill lighting
inline float3 evaluate_pbr_lighting(
    float3 p,
    float3 n,
    float3 v,
    PhaseMaterial mat,
    float shadow,
    float ao,
    uint scene_id) {

    float3 key_dir = (scene_id == 2u)
        ? normalize(float3(0.55f, 0.72f, 0.42f))
        : normalize(float3(-0.42f, 0.75f, 0.50f));
    float3 key_col = (scene_id == 2u)
        ? float3(2.35f, 2.05f, 1.65f)
        : float3(2.15f, 2.08f, 1.98f);

    float ndotl = max(dot(n, key_dir), 0.0f);
    float ndotv = max(dot(n, v), 1e-4f);
    float3 h = normalize(key_dir + v);
    float ndoth = max(dot(n, h), 0.0f);
    float vdoth = max(dot(v, h), 0.0f);

    // Base F0
    float3 f0 = lerp(float3(0.04f), mat.albedo, mat.metallic);
    float3 fres = f0 + (float3(1.0f) - f0) * pow(1.0f - vdoth, 5.0f);

    // GGX specular
    float alpha = max(mat.roughness * mat.roughness, 0.015f);
    float a2 = alpha * alpha;
    float denom = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    float D = a2 / max(PT_PI * denom * denom, 1e-5f);
    float k = (mat.roughness + 1.0f);
    k = (k * k) * 0.125f;
    float gv = ndotv / (ndotv * (1.0f - k) + k);
    float gl = ndotl / (ndotl * (1.0f - k) + k);
    float3 spec = (D * gv * gl * fres) / max(4.0f * ndotv * ndotl, 1e-4f);

    // Clearcoat lobe (porcelain / lacquer / wet clay)
    float cc_spec = 0.0f;
    if (mat.clearcoat > 0.01f) {
        float ca2 = 0.008f;
        float cd = ndoth * ndoth * (ca2 - 1.0f) + 1.0f;
        float cD = ca2 / max(PT_PI * cd * cd, 1e-5f);
        float cF = 0.04f + 0.96f * pow(1.0f - vdoth, 5.0f);
        cc_spec = mat.clearcoat * cD * cF * 0.25f;
    }

    float3 kd = (float3(1.0f) - fres) * (1.0f - mat.metallic);
    float3 direct = (kd * mat.albedo * (1.0f / PT_PI) + spec + float3(cc_spec)) * key_col * ndotl * shadow;

    // Warm kiln point light bounce for HatFactory Diorama (Scene 2)!
    if (scene_id == 2u) {
        float3 ember_pos = float3(-2.35f, 0.55f, 1.35f);
        float3 to_e = ember_pos - p;
        float d2 = dot(to_e, to_e) + 0.35f;
        float3 l_e = normalize(to_e);
        float nl_e = max(dot(n, l_e), 0.0f);
        float atten = 2.8f / d2;
        direct += (kd * mat.albedo * (1.0f / PT_PI) + spec * 0.5f) * float3(2.8f, 0.95f, 0.25f) * nl_e * atten;
    }

    // Hemisphere + Reflection IBL ambient
    float3 sky_amb = sample_studio_sky(n, scene_id);
    float3 refl = reflect(-v, n);
    float3 env_refl = sample_studio_sky(refl, scene_id);
    float3 f_ibl = f0 + (max(float3(1.0f - mat.roughness), f0) - f0) * pow(1.0f - ndotv, 5.0f);
    float3 ambient = (kd * mat.albedo * sky_amb * 0.65f + f_ibl * env_refl * (0.45f + 0.55f * (1.0f - mat.roughness))) * ao;
    if (mat.clearcoat > 0.01f) {
        float f_cc = 0.04f + 0.96f * pow(1.0f - ndotv, 5.0f);
        ambient += env_refl * f_cc * mat.clearcoat * 0.55f * ao;
    }

    return direct + ambient + mat.emissive;
}

// AgX-inspired Filmic Tone Mapping + sRGB gamma
inline float3 tonemap_agx(float3 c) {
    c = max(c, float3(0.0f));
    // ACES/AgX warm-preserving curve
    float3 a = c * (2.51f * c + 0.03f);
    float3 b = c * (2.43f * c + 0.59f) + 0.14f;
    float3 mapped = clamp(a / max(b, float3(1e-5f)), float3(0.0f), float3(1.0f));
    return pow(mapped, float3(1.0f / 2.2f));
}

// Smooth Viridis-like false-color heatmap for Sphere Tracing step counts
inline float3 heatmap_steps(uint steps, uint max_steps) {
    float t = clamp(float(steps) / max(float(max_steps), 1.0f), 0.0f, 1.0f);
    float3 c0 = float3(0.08f, 0.05f, 0.22f);
    float3 c1 = float3(0.14f, 0.42f, 0.56f);
    float3 c2 = float3(0.28f, 0.76f, 0.42f);
    float3 c3 = float3(0.98f, 0.88f, 0.18f);
    float3 c4 = float3(0.98f, 0.22f, 0.12f);
    if (t < 0.25f) return lerp(c0, c1, t * 4.0f);
    if (t < 0.50f) return lerp(c1, c2, (t - 0.25f) * 4.0f);
    if (t < 0.75f) return lerp(c2, c3, (t - 0.50f) * 4.0f);
    return lerp(c3, c4, (t - 0.75f) * 4.0f);
}

// Camera ray generator (matches perspective pinhole)
inline float3 make_camera_ray(
    uint2 coord,
    uint2 size,
    float3 ro,
    float3 ta,
    float focal_len,
    bool z_up) {
    float2 uv = (float2(coord) + 0.5f) / float2(size);
    // Flip Y so row 0 (top of PNG) is +up
    float2 p = float2((uv.x * 2.0f - 1.0f) * (float(size.x) / float(size.y)), 1.0f - uv.y * 2.0f);
    float3 up = z_up ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
    float3 ww = normalize(ta - ro);
    float3 uu = normalize(cross(ww, up));
    float3 vv = normalize(cross(uu, ww));
    return normalize(p.x * uu + p.y * vv + focal_len * ww);
}

} // namespace phasetree
