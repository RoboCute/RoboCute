#pragma once
// The PhaseTree: Multiphase Signed Distance Fields (Galin et al., ACM TOG / SIGGRAPH 2026)
// Faithful reproduction + 8-phase extension + Top-2 Sparse PhaseBrick packing + Bytecode VM
// Target: RoboCute / LuisaCompute Vulkan 1.4+ (Strict-XIR via rbcxx)

#include <luisa/std.hpp>
#include <std/array>

namespace phasetree {

using namespace luisa::shader;

constexpr float PT_INF = 1e4f;
constexpr float PT_PI = 3.14159265359f;
constexpr uint PT_EMPTY_PHASE = 255u;

// HatFactory 8-Phase Material IDs (shared across scenes, shading & PhaseBrick)
constexpr uint HF_PHASE_CLAY      = 0u; // Live Clay figurine & sculpted base
constexpr uint HF_PHASE_LACQUER   = 1u; // Thick Gloss Lacquer peeling shell
constexpr uint HF_PHASE_KINTSUGI  = 2u; // Molten Gold Kintsugi seam / crack repair
constexpr uint HF_PHASE_PORCELAIN = 3u; // Fired Celadon Porcelain hat & basin
constexpr uint HF_PHASE_GLASS     = 4u; // Transparent Glass extraction dome/tube
constexpr uint HF_PHASE_WATER     = 5u; // Shallow Water / Wet Mud basin (drives wetness!)
constexpr uint HF_PHASE_EMBER     = 6u; // Glowing Kiln Hearth Embers (drives thermal bake!)
constexpr uint HF_PHASE_BRASS     = 7u; // Precision Steam-Factory Brass Gear ring

// Exact Snell refraction (returns float3(0) on Total Internal Reflection)
inline float3 pt_refract(float3 I, float3 N, float eta) {
    float ndoti = dot(N, I);
    float k = 1.0f - eta * eta * (1.0f - ndoti * ndoti);
    if (k < 0.0f) return float3(0.0f);
    return eta * I - (eta * ndoti + sqrt(k)) * N;
}

// ============================================================================
// 1. Standard 1-Lipschitz SDF Primitives & Operators (Paper Sec 4 & App 9.3)
// ============================================================================

inline float sd_sphere(float3 p, float3 c, float r) {
    return length(p - c) - r;
}

inline float sd_box(float3 p, float3 c, float3 r) {
    float3 q = abs(p - c) - r;
    return length(max(q, float3(0.0f))) + min(max(q.x, max(q.y, q.z)), 0.0f);
}

inline float sd_slab(float3 p, float3 c, float3 n, float r) {
    return abs(dot(p - c, normalize(n))) - r;
}

inline float sd_plane(float3 p, float3 n, float h) {
    return dot(p, normalize(n)) + h;
}

inline float sd_capsule(float3 p, float3 a, float3 b, float r) {
    float3 pa = p - a;
    float3 ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-8f), 0.0f, 1.0f);
    return length(pa - ba * h) - r;
}

inline float sd_cylinder(float3 p, float3 a, float3 b, float r) {
    float3 ba = b - a;
    float3 pa = p - a;
    float baba = dot(ba, ba);
    float paba = dot(pa, ba);
    float x = length(pa * baba - ba * paba) - r * baba;
    float y = abs(paba - baba * 0.5f) - baba * 0.5f;
    float x2 = x * x;
    float y2 = y * y * baba;
    float d = (max(x, y) < 0.0f)
        ? -min(x2, y2)
        : (((x > 0.0f) ? x2 : 0.0f) + ((y > 0.0f) ? y2 : 0.0f));
    float sgn = select(1.0f, -1.0f, d < 0.0f);
    sgn = select(sgn, 0.0f, d == 0.0f);
    return sgn * sqrt(abs(d)) / max(baba, 1e-8f);
}

// Cone with apex at origin and base at z = -h (matches official common/sdf.glsl)
inline float sd_cone_z(float3 p, float2 cs, float h) {
    float2 q = h * float2(cs.x / cs.y, -1.0f);
    float3 px = float3(p.x, p.z, p.y);
    float2 w = float2(length(px.xz), px.y);
    float2 a = w - q * clamp(dot(w, q) / max(dot(q, q), 1e-8f), 0.0f, 1.0f);
    float2 b = w - q * float2(clamp(w.x / q.x, 0.0f, 1.0f), 1.0f);
    float k = select(1.0f, -1.0f, q.y < 0.0f);
    float d = min(dot(a, a), dot(b, b));
    float s = max(k * (w.x * q.y - w.y * q.x), k * (w.y - q.y));
    float sgn = select(1.0f, -1.0f, s < 0.0f);
    return sqrt(d) * sgn;
}

inline float sd_torus_y(float3 p, float3 c, float major_r, float minor_r) {
    float3 q = p - c;
    float2 t = float2(length(q.xz) - major_r, q.y);
    return length(t) - minor_r;
}

inline float sd_ellipsoid_bound(float3 p, float3 c, float3 r) {
    float3 q = p - c;
    float k0 = length(q / r);
    float k1 = length(q / (r * r));
    return (k0 * (k0 - 1.0f)) / max(k1, 1e-6f);
}

inline float op_u(float a, float b) { return min(a, b); }
inline float op_u3(float a, float b, float c) { return min(a, min(b, c)); }
inline float op_i(float a, float b) { return max(a, b); }
inline float op_d(float a, float b) { return max(a, -b); }
inline float op_round(float a, float r) { return a - r; }

// Strictly 1-Lipschitz C^1 cubic smooth union (Dekkers et al. 2004, Paper App 9.3)
inline float op_su(float a, float b, float r) {
    if (r <= 1e-6f) return min(a, b);
    float r6 = r * 6.0f;
    float h = max(r6 - abs(a - b), 0.0f) / r6;
    return min(a, b) - h * h * h * r6 * (1.0f / 6.0f);
}

// Strictly 1-Lipschitz C^1 smooth difference (matches official common/sdf.glsl)
inline float op_sd(float a, float b, float r) {
    if (r <= 1e-6f) return max(a, -b);
    float r6 = r * 6.0f;
    float h = max(r6 - abs(a + b), 0.0f) / r6;
    return max(a, -b) + h * h * h * r6 * (1.0f / 6.0f);
}

// ============================================================================
// 2. BlobTree Helpers (Paper App 9.2)
// ============================================================================

inline float blob_falloff(float x, float R) {
    float u = clamp(x / R, 0.0f, 1.0f);
    float v = 1.0f - u * u;
    return v * v * v;
}

inline float2 blob_point(float3 p, float3 c, float e, float R) {
    float d = length(p - c);
    return float2(e * blob_falloff(d, R), d - R);
}

inline float2 blob_blend(float2 a, float2 b) {
    return float2(a.x + b.x, min(a.y, b.y));
}

inline float blob_to_sdf(float2 v, float threshold, float k) {
    if (v.y < 0.0f) {
        return -v.x / k;
    }
    return threshold / k + v.y;
}

// ============================================================================
// 3. Deterministic 3D Hash & Smooth Procedural Noise (1-Lipschitz Bounded)
// ============================================================================

inline int pt_floor_int(float x) {
    return int(floor(x));
}

inline uint pt_hash3(int3 v) {
    uint h = uint(v.x) * 73856093u ^ uint(v.y) * 19349663u ^ uint(v.z) * 83492791u;
    h ^= (h >> 13u);
    h *= 1274126177u;
    h ^= (h >> 16u);
    return h;
}

inline float pt_hash3_f(int3 v) {
    return float(pt_hash3(v) & 0x00FFFFFFu) / float(0x01000000u);
}

inline float3 pt_hash33_f(int3 v) {
    uint h0 = pt_hash3(v);
    uint h1 = pt_hash3(v + int3(17, 31, 53));
    uint h2 = pt_hash3(v + int3(97, 13, 71));
    return float3(
        float(h0 & 0xFFFFu) / 65535.0f,
        float(h1 & 0xFFFFu) / 65535.0f,
        float(h2 & 0xFFFFu) / 65535.0f
    );
}

// 3D value noise in [-1, 1] with bounded gradient (~1.8 * freq)
inline float pt_value_noise3(float3 p) {
    int3 i = int3(pt_floor_int(p.x), pt_floor_int(p.y), pt_floor_int(p.z));
    float3 f = p - float3(float(i.x), float(i.y), float(i.z));
    float3 u = f * f * (3.0f - 2.0f * f);

    float n000 = pt_hash3_f(i + int3(0, 0, 0));
    float n100 = pt_hash3_f(i + int3(1, 0, 0));
    float n010 = pt_hash3_f(i + int3(0, 1, 0));
    float n110 = pt_hash3_f(i + int3(1, 1, 0));
    float n001 = pt_hash3_f(i + int3(0, 0, 1));
    float n101 = pt_hash3_f(i + int3(1, 0, 1));
    float n011 = pt_hash3_f(i + int3(0, 1, 1));
    float n111 = pt_hash3_f(i + int3(1, 1, 1));

    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);

    float nxy0 = lerp(nx00, nx10, u.y);
    float nxy1 = lerp(nx01, nx11, u.y);
    return lerp(nxy0, nxy1, u.z) * 2.0f - 1.0f;
}

// 3D Voronoi cell edge distance (F2 - F1) for Kintsugi cracks & lacquer shell peeling
// Returns float2(f1_dist, f2_minus_f1_edge_dist)
inline float2 pt_voronoi3_edge(float3 p) {
    int3 cell = int3(pt_floor_int(p.x), pt_floor_int(p.y), pt_floor_int(p.z));
    float3 f = p - float3(float(cell.x), float(cell.y), float(cell.z));
    float md1 = 8.0f;
    float md2 = 8.0f;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
                int3 g = int3(dx, dy, dz);
                float3 o = pt_hash33_f(cell + g) * 0.82f + 0.09f;
                float3 r = float3(float(dx), float(dy), float(dz)) + o - f;
                float d = length(r);
                if (d < md1) {
                    md2 = md1;
                    md1 = d;
                } else if (d < md2) {
                    md2 = d;
                }
            }
        }
    }
    return float2(md1, md2 - md1);
}

// ============================================================================
// 4. Phase4 (Exact Paper Reference Representation: vec4)
// ============================================================================

inline float pt4_get(float4 v, uint i) {
    float r = v.x;
    r = select(r, v.y, i == 1u);
    r = select(r, v.z, i == 2u);
    r = select(r, v.w, i == 3u);
    return r;
}

inline float4 pt4_set_lane(float4 v, uint i, float val) {
    v.x = select(v.x, val, i == 0u);
    v.y = select(v.y, val, i == 1u);
    v.z = select(v.z, val, i == 2u);
    v.w = select(v.w, val, i == 3u);
    return v;
}

inline float pt4_min_phase(float4 v) {
    return min(min(v.x, v.y), min(v.z, v.w));
}

inline uint pt4_min_index(float4 v) {
    uint i01 = select(0u, 1u, v.y < v.x);
    float v01 = min(v.x, v.y);
    uint i23 = select(2u, 3u, v.w < v.z);
    float v23 = min(v.z, v.w);
    return select(i01, i23, v23 < v01);
}

// Paper Sec 3.1: empty space distance phi_0 = -min_i phi_i
inline float pt4_empty_phi0(float4 v) {
    return -pt4_min_phase(v);
}

// Paper Sec 7.3 Fig 21: conservative step to ANY phase interface (including empty space!)
inline float pt4_min_abs_interface(float4 v) {
    float phi0 = -pt4_min_phase(v);
    float m = min(min(abs(v.x), abs(v.y)), min(abs(v.z), abs(v.w)));
    return min(m, abs(phi0));
}

// Active phase index in [0..3], or PT_EMPTY_PHASE (255) if outside all phases
inline uint pt4_active_phase(float4 v) {
    float m = pt4_min_phase(v);
    return select(PT_EMPTY_PHASE, pt4_min_index(v), m < 0.0f);
}

// Paper Sec 4.1: Set(f, m)
inline float4 pt4_set(float a, uint m) {
    return pt4_set_lane(float4(PT_INF), m, a);
}

// Paper Sec 4.1: Two-phase Thin Shell
inline float4 pt4_thin_shell(float f, float t, uint m_shell, uint m_inner) {
    float4 v = float4(PT_INF);
    v = pt4_set_lane(v, m_shell, abs(f) - t);
    v = pt4_set_lane(v, m_inner, f + t);
    return v;
}

inline float4 pt4_get_only(float4 v, uint m) {
    return pt4_set(pt4_get(v, m), m);
}

inline float4 pt4_remove(float4 v, uint m) {
    return pt4_set_lane(v, m, PT_INF);
}

inline float4 pt4_shrink(float4 v, float r) {
    return v + r;
}

// Paper Sec 4.3: Under (b placed under a, i.e., a replaces b where they overlap)
// Matches official common/multiphase.glsl: Under(a, b) = max(min(a, b), -other(a))
inline float4 pt4_under(float4 a, float4 b) {
    float a01 = min(a.x, a.y);
    float a23 = min(a.z, a.w);
    float4 o = float4(min(a.y, a23), min(a.x, a23), min(a01, a.w), min(a01, a.z));
    return max(min(a, b), -o);
}

inline float4 pt4_under_single(float4 a, float b, uint m) {
    return pt4_under(a, pt4_set(b, m));
}

// Paper Sec 4.3: Over (b placed over a)
inline float4 pt4_over(float4 a, float4 b) {
    return pt4_under(b, a);
}

// Paper Sec 4.4: Contact between two single-phase SDFs
inline float4 pt4_contact(float a, float b, uint ma, uint mb, float r) {
    float s = a * r - b * (1.0f - r);
    float4 v = float4(PT_INF);
    v = pt4_set_lane(v, ma, max(a, s));
    v = pt4_set_lane(v, mb, max(b, -s));
    return v;
}

// Paper Sec 4.4: Smooth Contact (smooth union silhouette + exact internal separation)
inline float4 pt4_contact_smooth(float a, float b, uint ma, uint mb, float blend_r, float c) {
    float s = a * c - b * (1.0f - c);
    float u = op_su(a, b, blend_r);
    float4 v = float4(PT_INF);
    v = pt4_set_lane(v, ma, max(u, s));
    v = pt4_set_lane(v, mb, max(u, -s));
    return v;
}

// Paper Sec 4.5: Layered operator L(A) — embeds all existing phases into a new coating layer m_new of thickness t
inline float4 pt4_layered(float4 a, float t, uint m_new) {
    float phi0 = -pt4_min_phase(a);
    float layer = max(-phi0 - t, phi0);
    return pt4_under_single(a, layer, m_new);
}

// Paper Sec 4.5: Smooth Layered operator L*(A) — smooth union coating over all existing phases
inline float4 pt4_smooth_layered(float4 a, float t, float r, uint m_new) {
    float u = op_su(op_su(a.x, a.y, r), op_su(a.z, a.w, r), r);
    float phi0 = -pt4_min_phase(a);
    float layer = max(u - t, phi0);
    return pt4_under_single(a, layer, m_new);
}

// Paper Sec 5.1: Hybrid Intersection / Difference
inline float4 pt4_intersect(float4 a, float b) {
    return max(a, float4(b));
}

inline float4 pt4_difference(float4 a, float b) {
    return max(a, float4(-b));
}

// Paper Sec 5.1: Phase-specific Difference (removes shape b ONLY from phase k!)
inline float4 pt4_phase_difference(float4 a, float b, uint k) {
    float ak = pt4_get(a, k);
    return pt4_set_lane(a, k, max(ak, -b));
}

// Paper Sec 5.1: Phase-specific Intersection (intersects shape b ONLY with phase k)
inline float4 pt4_phase_intersect(float4 a, float b, uint k) {
    float ak = pt4_get(a, k);
    return pt4_set_lane(a, k, max(ak, b));
}

// Paper Sec 5.2: Localized Phase Change C_{ma -> mb}(A, b)
inline float4 pt4_change(float4 a, float b, uint ma, uint mb) {
    float ama = pt4_get(a, ma);
    float amb = pt4_get(a, mb);
    float4 c = a;
    c = pt4_set_lane(c, ma, op_d(ama, b));
    c = pt4_set_lane(c, mb, op_u(amb, op_i(ama, b)));
    return c;
}

// Paper Sec 5.3: Phase-specific Smooth Union over other phases
inline float4 pt4_phase_smooth_over(float4 a, float f, uint k, float r) {
    float fk = op_su(pt4_get(a, k), f, r);
    float4 res = max(a, float4(-fk));
    return pt4_set_lane(res, k, fk);
}

// Paper Sec 7.4: Thin Interface Extraction between phases i and j
inline float4 pt4_interface_pair(float4 a, uint i, uint j, float eps) {
    float f = max(pt4_get(a, i) - eps, pt4_get(a, j) - eps);
    float4 res = float4(PT_INF);
    res = pt4_set_lane(res, i, max(f, pt4_get(a, i)));
    res = pt4_set_lane(res, j, max(f, pt4_get(a, j)));
    return res;
}

// Paper Sec 7.4: Complete set of ALL interfaces between all 4 phases (Fig. 25)
inline float4 pt4_interface_all(float4 a, float eps) {
    float f = PT_INF;
    f = min(f, max(a.x - eps, a.y - eps));
    f = min(f, max(a.x - eps, a.z - eps));
    f = min(f, max(a.x - eps, a.w - eps));
    f = min(f, max(a.y - eps, a.z - eps));
    f = min(f, max(a.y - eps, a.w - eps));
    f = min(f, max(a.z - eps, a.w - eps));
    return max(a, float4(f));
}

// Paper Sec 9.1: Infinite two-phase checker
inline float4 pt4_checker2(float3 p, uint a, uint b) {
    float3 q = fract(p);
    int k = (pt_floor_int(p.x) + pt_floor_int(p.y) + pt_floor_int(p.z)) & 1;
    float3 e = min(q, 1.0f - q);
    float d = min(min(e.x, e.y), e.z);
    d = select(-d, d, k == 0);
    float4 v = float4(PT_INF);
    v = pt4_set_lane(v, a, d);
    v = pt4_set_lane(v, b, -d);
    return v;
}

// Paper Sec 9.1: Infinite random n-phase checker
inline float4 pt4_checker_n(float3 p, uint n) {
    float3 u = fract(p);
    float3 v = 1.0f - u;
    int3 c = int3(pt_floor_int(p.x), pt_floor_int(p.y), pt_floor_int(p.z));
    float4 r = float4(PT_INF);
    for (uint i = 0u; i < n; ++i) {
        r = pt4_set_lane(r, i, 1.0f);
    }
    for (int ix = -1; ix <= 1; ++ix) {
        for (int iy = -1; iy <= 1; ++iy) {
            for (int iz = -1; iz <= 1; ++iz) {
                int3 ijk = int3(ix, iy, iz);
                uint aijk = (pt_hash3(c + ijk) & 0x7FFFFFFFu) % n;
                float dx = select(select(0.0f, v.x, ix >= 1), u.x, ix < 0);
                float dy = select(select(0.0f, v.y, iy >= 1), u.y, iy < 0);
                float dz = select(select(0.0f, v.z, iz >= 1), u.z, iz < 0);
                float dist = length(float3(dx, dy, dz));
                r = pt4_set_lane(r, aijk, min(pt4_get(r, aijk), dist));
            }
        }
    }
    uint ca = (pt_hash3(c) & 0x7FFFFFFFu) % n;
    float3 e = min(u, v);
    float d = min(min(e.x, e.y), e.z);
    r = pt4_set_lane(r, ca, -d);
    return r;
}

// Paper Sec 9.1: Infinite wavy two-phase slabs
inline float4 pt4_slicer(float3 p, uint a, uint b, float3 uz, float e) {
    float3 ux = normalize(float3(-uz.y, uz.x, 0.0f));
    float x = dot(ux, p);
    p -= 0.5f * e * sin(x / (0.5f * e)) * uz;
    float d = dot(uz, p);
    int k = pt_floor_int(d / e) & 1;
    d = fract(d / e) * e;
    d = min(d, e - d);
    d = select(d, -d, k == 0);
    float4 v = float4(PT_INF);
    v = pt4_set_lane(v, a, d);
    v = pt4_set_lane(v, b, -d);
    return v;
}

// ============================================================================
// 5. Phase8 (8-Phase Vector Extension for HatFactory Diorama & Scaling Study)
// ============================================================================

struct Phase8 {
    float4 lo; // phases 0..3
    float4 hi; // phases 4..7
};

inline Phase8 pt8_inf() {
    Phase8 p;
    p.lo = float4(PT_INF);
    p.hi = float4(PT_INF);
    return p;
}

inline Phase8 pt8_from_pt4(float4 lo) {
    Phase8 p;
    p.lo = lo;
    p.hi = float4(PT_INF);
    return p;
}

inline float pt8_get(Phase8 v, uint i) {
    return select(pt4_get(v.hi, i - 4u), pt4_get(v.lo, i), i < 4u);
}

inline Phase8 pt8_set_lane(Phase8 v, uint i, float val) {
    if (i < 4u) {
        v.lo = pt4_set_lane(v.lo, i, val);
    } else {
        v.hi = pt4_set_lane(v.hi, i - 4u, val);
    }
    return v;
}

inline Phase8 pt8_set(float a, uint m) {
    return pt8_set_lane(pt8_inf(), m, a);
}

inline Phase8 pt8_thin_shell(float f, float t, uint m_shell, uint m_inner) {
    Phase8 v = pt8_inf();
    v = pt8_set_lane(v, m_shell, abs(f) - t);
    v = pt8_set_lane(v, m_inner, f + t);
    return v;
}

inline float pt8_min_phase(Phase8 v) {
    return min(pt4_min_phase(v.lo), pt4_min_phase(v.hi));
}

inline uint pt8_min_index(Phase8 v) {
    float ml = pt4_min_phase(v.lo);
    float mh = pt4_min_phase(v.hi);
    return select(pt4_min_index(v.lo), pt4_min_index(v.hi) + 4u, mh < ml);
}

inline uint pt8_active_phase(Phase8 v) {
    float m = pt8_min_phase(v);
    return select(PT_EMPTY_PHASE, pt8_min_index(v), m < 0.0f);
}

inline float pt8_min_abs_interface(Phase8 v) {
    float phi0 = -pt8_min_phase(v);
    float ml = min(min(abs(v.lo.x), abs(v.lo.y)), min(abs(v.lo.z), abs(v.lo.w)));
    float mh = min(min(abs(v.hi.x), abs(v.hi.y)), min(abs(v.hi.z), abs(v.hi.w)));
    return min(min(ml, mh), abs(phi0));
}

// Compute Top-2 smallest phases: returns float4(d0, d1, float(m0), float(m1))
inline float4 pt8_top2(Phase8 v) {
    float d0 = PT_INF;
    float d1 = PT_INF;
    uint m0 = 0u;
    uint m1 = 1u;
    for (uint i = 0u; i < 8u; ++i) {
        float val = pt8_get(v, i);
        if (val < d0) {
            d1 = d0;
            m1 = m0;
            d0 = val;
            m0 = i;
        } else if (val < d1) {
            d1 = val;
            m1 = i;
        }
    }
    return float4(d0, d1, float(m0), float(m1));
}

// O(N) Under for 8 phases using pairwise tree reduction (zero O(N^2) blowup!)
inline Phase8 pt8_under(Phase8 a, Phase8 b) {
    float a01 = min(a.lo.x, a.lo.y);
    float a23 = min(a.lo.z, a.lo.w);
    float a45 = min(a.hi.x, a.hi.y);
    float a67 = min(a.hi.z, a.hi.w);
    float alo = min(a01, a23);
    float ahi = min(a45, a67);

    float4 o_lo = float4(
        min(min(a.lo.y, a23), ahi),
        min(min(a.lo.x, a23), ahi),
        min(min(a01, a.lo.w), ahi),
        min(min(a01, a.lo.z), ahi)
    );
    float4 o_hi = float4(
        min(min(a.hi.y, a67), alo),
        min(min(a.hi.x, a67), alo),
        min(min(a45, a.hi.w), alo),
        min(min(a45, a.hi.z), alo)
    );

    Phase8 res;
    res.lo = max(min(a.lo, b.lo), -o_lo);
    res.hi = max(min(a.hi, b.hi), -o_hi);
    return res;
}

inline Phase8 pt8_under_single(Phase8 a, float b, uint m) {
    return pt8_under(a, pt8_set(b, m));
}

inline Phase8 pt8_over(Phase8 a, Phase8 b) {
    return pt8_under(b, a);
}

inline Phase8 pt8_remove(Phase8 v, uint m) {
    return pt8_set_lane(v, m, PT_INF);
}

inline Phase8 pt8_shrink(Phase8 v, float r) {
    v.lo += r;
    v.hi += r;
    return v;
}

inline Phase8 pt8_intersect(Phase8 a, float b) {
    Phase8 res;
    res.lo = max(a.lo, float4(b));
    res.hi = max(a.hi, float4(b));
    return res;
}

inline Phase8 pt8_difference(Phase8 a, float b) {
    Phase8 res;
    res.lo = max(a.lo, float4(-b));
    res.hi = max(a.hi, float4(-b));
    return res;
}

inline Phase8 pt8_phase_difference(Phase8 a, float b, uint k) {
    float ak = pt8_get(a, k);
    return pt8_set_lane(a, k, max(ak, -b));
}

inline Phase8 pt8_phase_intersect(Phase8 a, float b, uint k) {
    float ak = pt8_get(a, k);
    return pt8_set_lane(a, k, max(ak, b));
}

inline Phase8 pt8_change(Phase8 a, float b, uint ma, uint mb) {
    float ama = pt8_get(a, ma);
    float amb = pt8_get(a, mb);
    Phase8 c = a;
    c = pt8_set_lane(c, ma, op_d(ama, b));
    c = pt8_set_lane(c, mb, op_u(amb, op_i(ama, b)));
    return c;
}

inline Phase8 pt8_contact(float a, float b, uint ma, uint mb, float r) {
    float s = a * r - b * (1.0f - r);
    Phase8 v = pt8_inf();
    v = pt8_set_lane(v, ma, max(a, s));
    v = pt8_set_lane(v, mb, max(b, -s));
    return v;
}

inline Phase8 pt8_contact_smooth(float a, float b, uint ma, uint mb, float blend_r, float c) {
    float s = a * c - b * (1.0f - c);
    float u = op_su(a, b, blend_r);
    Phase8 v = pt8_inf();
    v = pt8_set_lane(v, ma, max(u, s));
    v = pt8_set_lane(v, mb, max(u, -s));
    return v;
}

inline Phase8 pt8_layered(Phase8 a, float t, uint m_new) {
    float phi0 = -pt8_min_phase(a);
    float layer = max(-phi0 - t, phi0);
    return pt8_under_single(a, layer, m_new);
}

inline Phase8 pt8_smooth_layered(Phase8 a, float t, float r, uint m_new) {
    float ul = op_su(op_su(a.lo.x, a.lo.y, r), op_su(a.lo.z, a.lo.w, r), r);
    float uh = op_su(op_su(a.hi.x, a.hi.y, r), op_su(a.hi.z, a.hi.w, r), r);
    float u = op_su(ul, uh, r);
    float phi0 = -pt8_min_phase(a);
    float layer = max(u - t, phi0);
    return pt8_under_single(a, layer, m_new);
}

inline Phase8 pt8_phase_smooth_over(Phase8 a, float f, uint k, float r) {
    float fk = op_su(pt8_get(a, k), f, r);
    Phase8 res;
    res.lo = max(a.lo, float4(-fk));
    res.hi = max(a.hi, float4(-fk));
    return pt8_set_lane(res, k, fk);
}

// ============================================================================
// 6. Compact 8-Byte Top-2 PhaseVoxel Packing (Sparse PhaseBrick Engine)
//    word0: snorm16(d0) | (snorm16(d1) << 16)  in [-16.0, +16.0], res = 0.000488
//    word1: m0 | (m1 << 8) | (prox_a_u8 << 16) | (prox_b_u8 << 24)
// ============================================================================

constexpr float PT_VOXEL_DIST_RANGE = 16.0f;
constexpr float PT_VOXEL_DIST_SCALE = 2047.0f;      // 16 * 2047 = 32752 <= 32767
constexpr float PT_VOXEL_DIST_INV   = 1.0f / 2047.0f;

struct UnpackedPhaseVoxel {
    float d0;
    float d1;
    uint m0;
    uint m1;
    float prox_a; // [0, 1] proximity to env phase A (e.g. Water)
    float prox_b; // [0, 1] proximity to env phase B (e.g. Kiln Ember)
};

inline uint pack_snorm16_dist(float d) {
    float c = clamp(d, -PT_VOXEL_DIST_RANGE, PT_VOXEL_DIST_RANGE);
    int q = int(round(c * PT_VOXEL_DIST_SCALE));
    return uint(q + 32768) & 0xFFFFu;
}

inline float unpack_snorm16_dist(uint u) {
    int q = int(u & 0xFFFFu) - 32768;
    return float(q) * PT_VOXEL_DIST_INV;
}

inline uint2 pack_phase_voxel(float d0, float d1, uint m0, uint m1, float prox_a, float prox_b) {
    uint h0 = pack_snorm16_dist(d0);
    uint h1 = pack_snorm16_dist(d1);
    uint pa = uint(clamp(prox_a, 0.0f, 1.0f) * 255.0f + 0.5f) & 0xFFu;
    uint pb = uint(clamp(prox_b, 0.0f, 1.0f) * 255.0f + 0.5f) & 0xFFu;
    uint w0 = h0 | (h1 << 16u);
    uint w1 = (m0 & 0xFFu) | ((m1 & 0xFFu) << 8u) | (pa << 16u) | (pb << 24u);
    return uint2(w0, w1);
}

inline UnpackedPhaseVoxel unpack_phase_voxel(uint2 packed) {
    UnpackedPhaseVoxel u;
    u.d0 = unpack_snorm16_dist(packed.x & 0xFFFFu);
    u.d1 = unpack_snorm16_dist((packed.x >> 16u) & 0xFFFFu);
    u.m0 = packed.y & 0xFFu;
    u.m1 = (packed.y >> 8u) & 0xFFu;
    u.prox_a = float((packed.y >> 16u) & 0xFFu) / 255.0f;
    u.prox_b = float((packed.y >> 24u) & 0xFFu) / 255.0f;
    return u;
}

// Estimate phase distance for phase `target_m` at a single packed Top-2 voxel corner
inline float corner_phase_dist(UnpackedPhaseVoxel v, uint target_m, float voxel_size) {
    if (v.m0 == target_m) return v.d0;
    if (v.m1 == target_m) return v.d1;
    // Conservative lower bound on any 3rd+ phase: strictly >= d1 (and >= 0)
    return max(v.d1, 0.0f) + voxel_size;
}

// ============================================================================
// 7. Data-Driven GPU PhaseTree Bytecode VM (HF-DSL v2 Multiphase Prototype)
//    Each instruction occupies 2 float4s (32 bytes):
//      inst0 = (op_code_f, p0, p1, p2)  [or packed meta in x]
//      inst1 = (p3, p4, p5, p6)
//    OpCodes:
//      0: PUSH_SDF_SPHERE      (cx, cy, cz, r)
//      1: PUSH_SDF_BOX         (cx, cy, cz, rx, ry, rz)
//      2: PUSH_SDF_CAPSULE     (ax, ay, az, bx, by, bz, r) -- uses p0..p6
//      3: PUSH_SDF_TORUS_Y     (cx, cy, cz, major_r, minor_r)
//      4: SDF_UNION            pop 2 scalars, push min
//      5: SDF_SMOOTH_UNION     pop 2 scalars, push op_su(a, b, p0)
//      6: SDF_DIFF             pop 2 scalars, push max(a, -b)
//      7: SDF_INTERSECT        pop 2 scalars, push max(a, b)
//      8: SDF_ROUND            pop 1 scalar, push a - p0
//     10: PT_SET               pop 1 scalar, push Phase8 Set(a, uint(p0))
//     11: PT_THIN_SHELL        pop 1 scalar, push ThinShell(a, p0, uint(p1), uint(p2))
//     12: PT_OVER              pop 2 Phase8 (A, B), push Over(A, B)
//     13: PT_UNDER             pop 2 Phase8 (A, B), push Under(A, B)
//     14: PT_CONTACT           pop 2 scalars (a, b), push Contact(a, b, uint(p0), uint(p1), p2)
//     15: PT_CONTACT_SMOOTH    pop 2 scalars (a, b), push ContactSmooth(a, b, uint(p0), uint(p1), p2, p3)
//     16: PT_LAYERED           pop 1 Phase8, push Layered(A, p0, uint(p1))
//     17: PT_SMOOTH_LAYERED    pop 1 Phase8, push SmoothLayered(A, p0, p1, uint(p2))
//     18: PT_DIFFERENCE        pop 1 Phase8 + 1 scalar, push Difference(A, s)
//     19: PT_INTERSECT         pop 1 Phase8 + 1 scalar, push Intersection(A, s)
//     20: PT_PHASE_DIFF        pop 1 Phase8 + 1 scalar, push PhaseDifference(A, s, uint(p0))
//     21: PT_CHANGE            pop 1 Phase8 + 1 scalar, push Change(A, s, uint(p0), uint(p1))
//     22: PT_SHRINK            pop 1 Phase8, push Shrink(A, p0)
//     23: PT_REMOVE            pop 1 Phase8, push Remove(A, uint(p0))
//     24: PT_CHECKER2          push Checker2(p * p0, uint(p1), uint(p2))
//     25: PT_PHASE_SMOOTH_OVER pop 1 Phase8 + 1 scalar, push PhaseSmoothOver(A, s, uint(p0), p1)
// ============================================================================

// Register-only 6-deep scalar stack + 3-deep Phase8 stack (ZERO local-memory spills on Vulkan!)
struct BcScalarStack {
    float v0; float v1; float v2; float v3; float v4; float v5;
    int top;
};

inline void bc_push_s(BcScalarStack& s, float val) {
    int idx = s.top;
    if (idx == 0) s.v0 = val;
    else if (idx == 1) s.v1 = val;
    else if (idx == 2) s.v2 = val;
    else if (idx == 3) s.v3 = val;
    else if (idx == 4) s.v4 = val;
    else s.v5 = val;
    s.top = min(idx + 1, 6);
}

inline float bc_pop_s(BcScalarStack& s) {
    int idx = max(s.top - 1, 0);
    s.top = idx;
    if (idx == 0) return s.v0;
    if (idx == 1) return s.v1;
    if (idx == 2) return s.v2;
    if (idx == 3) return s.v3;
    if (idx == 4) return s.v4;
    return s.v5;
}

struct BcPhaseStack {
    Phase8 p0; Phase8 p1; Phase8 p2;
    int top;
};

inline void bc_push_p(BcPhaseStack& s, Phase8 val) {
    int idx = s.top;
    if (idx == 0) s.p0 = val;
    else if (idx == 1) s.p1 = val;
    else s.p2 = val;
    s.top = min(idx + 1, 3);
}

inline Phase8 bc_pop_p(BcPhaseStack& s) {
    int idx = max(s.top - 1, 0);
    s.top = idx;
    if (idx == 0) return s.p0;
    if (idx == 1) return s.p1;
    return s.p2;
}

inline Phase8 eval_bytecode_phasetree(
    float3 p,
    Buffer<float4>& bytecode,
    uint op_count) {
    BcScalarStack ss;
    ss.v0 = PT_INF; ss.v1 = PT_INF; ss.v2 = PT_INF;
    ss.v3 = PT_INF; ss.v4 = PT_INF; ss.v5 = PT_INF;
    ss.top = 0;

    BcPhaseStack ps;
    ps.p0 = pt8_inf(); ps.p1 = pt8_inf(); ps.p2 = pt8_inf();
    ps.top = 0;

    uint n_ops = min(op_count, 96u);
    for (uint ip = 0u; ip < n_ops; ++ip) {
        float4 i0 = bytecode.read(ip * 2u);
        float4 i1 = bytecode.read(ip * 2u + 1u);
        uint op = uint(i0.x + 0.5f);

        if (op == 0u) {
            bc_push_s(ss, sd_sphere(p, float3(i0.y, i0.z, i0.w), i1.x));
        } else if (op == 1u) {
            bc_push_s(ss, sd_box(p, float3(i0.y, i0.z, i0.w), float3(i1.x, i1.y, i1.z)));
        } else if (op == 2u) {
            bc_push_s(ss, sd_capsule(p, float3(i0.y, i0.z, i0.w), float3(i1.x, i1.y, i1.z), i1.w));
        } else if (op == 3u) {
            bc_push_s(ss, sd_torus_y(p, float3(i0.y, i0.z, i0.w), i1.x, i1.y));
        } else if (op == 4u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_s(ss, op_u(a, b));
        } else if (op == 5u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_s(ss, op_su(a, b, i0.y));
        } else if (op == 6u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_s(ss, op_d(a, b));
        } else if (op == 7u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_s(ss, op_i(a, b));
        } else if (op == 8u) {
            float a = bc_pop_s(ss);
            bc_push_s(ss, op_round(a, i0.y));
        } else if (op == 10u) {
            float a = bc_pop_s(ss);
            bc_push_p(ps, pt8_set(a, uint(i0.y + 0.5f)));
        } else if (op == 11u) {
            float a = bc_pop_s(ss);
            bc_push_p(ps, pt8_thin_shell(a, i0.y, uint(i0.z + 0.5f), uint(i0.w + 0.5f)));
        } else if (op == 12u) {
            Phase8 b = bc_pop_p(ps);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_over(a, b));
        } else if (op == 13u) {
            Phase8 b = bc_pop_p(ps);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_under(a, b));
        } else if (op == 14u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_p(ps, pt8_contact(a, b, uint(i0.y + 0.5f), uint(i0.z + 0.5f), i0.w));
        } else if (op == 15u) {
            float b = bc_pop_s(ss);
            float a = bc_pop_s(ss);
            bc_push_p(ps, pt8_contact_smooth(a, b, uint(i0.y + 0.5f), uint(i0.z + 0.5f), i0.w, i1.x));
        } else if (op == 16u) {
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_layered(a, i0.y, uint(i0.z + 0.5f)));
        } else if (op == 17u) {
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_smooth_layered(a, i0.y, i0.z, uint(i0.w + 0.5f)));
        } else if (op == 18u) {
            float s = bc_pop_s(ss);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_difference(a, s));
        } else if (op == 19u) {
            float s = bc_pop_s(ss);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_intersect(a, s));
        } else if (op == 20u) {
            float s = bc_pop_s(ss);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_phase_difference(a, s, uint(i0.y + 0.5f)));
        } else if (op == 21u) {
            float s = bc_pop_s(ss);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_change(a, s, uint(i0.y + 0.5f), uint(i0.z + 0.5f)));
        } else if (op == 22u) {
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_shrink(a, i0.y));
        } else if (op == 23u) {
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_remove(a, uint(i0.y + 0.5f)));
        } else if (op == 24u) {
            float sc = max(i0.y, 1e-4f);
            float4 ch = pt4_checker2(p * sc, uint(i0.z + 0.5f), uint(i0.w + 0.5f));
            bc_push_p(ps, pt8_from_pt4(ch / sc));
        } else if (op == 25u) {
            float s = bc_pop_s(ss);
            Phase8 a = bc_pop_p(ps);
            bc_push_p(ps, pt8_phase_smooth_over(a, s, uint(i0.y + 0.5f), i0.z));
        }
    }

    if (ps.top > 0) {
        return bc_pop_p(ps);
    }
    return pt8_inf();
}

} // namespace phasetree
