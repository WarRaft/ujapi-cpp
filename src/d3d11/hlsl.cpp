// Direct3D 8's fixed-function pipeline as HLSL (Shader Model 4): one shader
// a vertex format (its inputs: pretransformed or not, normal, colours,
// texture coordinate sets), the states (texture stages, lights, material,
// fog, alpha test) constants it branches on. D3D's lighting (in view
// space, its attenuation, spots, material sources), its texture stage
// operations, its fog. wc3-run's (src/win/d3d8/gpu.rs: COMMON_WGSL,
// shader_source) in HLSL.
//
// The sun's shadows (wc3-run's): a lit draw of the world receives (the
// sun's part of its vertex lighting kept apart, dn and sn, taken away
// where the shadow map says so); `vs_shadow` and `ps_shadow` draw a caster
// into the shadow map (the alpha test's holes kept).
//
// D3D 8's pixel centres are on integers, Direct3D 11's on halves:
// pretransformed vertices are put half a pixel right and down, transformed
// ones too (by their clip position).
//
// Vulkan's (src/vk): one shader for every vertex format (generic: all the
// inputs, which are there in U's vf), compiled to SPIR-V when ujapi is built
// (tools/spirv.sh). Nothing of Windows here: the tool runs where it's built.
#include "hlsl.h"

#include <cstdarg>
#include <cstdio>

namespace ujapi {
namespace d11 {
namespace {

// The constants (gpu.cpp's struct U, L) and what every shader has.
const char *const COMMON = R"(
cbuffer U : register(b0) {
    row_major float4x4 wvp;
    row_major float4x4 wv;
    row_major float4x4 tex[4];
    float4 viewport;
    float4 mat_d;
    float4 mat_a;
    float4 mat_s;
    float4 mat_e;
    float4 ambient;
    float4 fog_color;
    float4 fogp;
    float4 tfactor;
    uint4 sa[4];
    uint4 sb[4];
    uint4 flags;
    uint4 src;
    uint4 sc[4];
    row_major float4x4 world;
    uint4 ex;
    uint4 vf;
};
struct Light { float4 d; float4 s; float4 a; float4 p; float4 dir; float4 att; float4 spot; };
cbuffer L : register(b1) { Light lt[8]; };
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
// The sun's shadow map: where it sees from (light), 1 / its side, the
// depth's bias, the shadows' strength; on.
cbuffer S : register(b2) {
    row_major float4x4 slight;
    float4 sparams;
    uint4 son;
};
Texture2D<float> smap : register(t4);
SamplerComparisonState scmp : register(s4);
// The ambient occlusion (red) and the contact shadows (green), of half the
// picture (gpu.cpp's AO): read where the pixel is in the world's viewport.
Texture2D aot : register(t8);
SamplerState aos : register(s8);

// How much of the sun reaches a point (1 all): the shadow map compared at
// 9 places around it, each filtered (a soft edge).
float sunlit(float3 wp) {
    float4 lp = mul(float4(wp, 1.0), slight);
    float2 uv = float2(lp.x * 0.5 + 0.5, 0.5 - lp.y * 0.5);
    if (any(uv < 0.0) || any(uv > 1.0) || lp.z > 1.0) return 1.0;
    float d = lp.z - sparams.y;
    float sum = 0.0;
    [unroll] for (int y = -1; y <= 1; y++) {
        [unroll] for (int x = -1; x <= 1; x++) {
            sum += smap.SampleCmpLevelZero(scmp, uv + float2(x, y) * sparams.x * 1.5, d);
        }
    }
    return 1.0 - sparams.z * (1.0 - sum / 9.0);
}

float4 expand4(float4 v, uint n) {
    if (n == 1u) return float4(v.x, 1.0, 0.0, 0.0);
    if (n == 2u) return float4(v.xy, 1.0, 0.0);
    if (n == 3u) return float4(v.xyz, 1.0);
    return v;
}

float4 msrc(uint s, float4 m, float4 d, float4 sp) {
    if (s == 1u) return d;
    if (s == 2u) return sp;
    return m;
}

float4 arg(uint a, float4 cur, float4 t, float4 d, float4 s, float4 tmp) {
    uint k = a & 15u;
    float4 v = cur;
    if (k == 0u) v = d;
    else if (k == 2u) v = t;
    else if (k == 3u) v = tfactor;
    else if (k == 4u) v = s;
    else if (k == 5u) v = tmp;
    if ((a & 0x20u) != 0u) v = v.aaaa;
    if ((a & 0x10u) != 0u) v = 1.0 - v;
    return v;
}

float4 op(uint o, float4 a1, float4 a2, float4 a0, float4 cur, float4 t, float4 d) {
    float4 r = a1;
    switch (o) {
    case 2u: r = a1; break;
    case 3u: r = a2; break;
    case 4u: r = a1 * a2; break;
    case 5u: r = a1 * a2 * 2.0; break;
    case 6u: r = a1 * a2 * 4.0; break;
    case 7u: r = a1 + a2; break;
    case 8u: r = a1 + a2 - 0.5; break;
    case 9u: r = (a1 + a2 - 0.5) * 2.0; break;
    case 10u: r = a1 - a2; break;
    case 11u: r = a1 + a2 - a1 * a2; break;
    case 12u: r = lerp(a2, a1, d.a); break;
    case 13u: r = lerp(a2, a1, t.a); break;
    case 14u: r = lerp(a2, a1, tfactor.a); break;
    case 15u: r = a1 + a2 * (1.0 - t.a); break;
    case 16u: r = lerp(a2, a1, cur.a); break;
    case 18u: r = float4(a1.rgb + a1.a * a2.rgb, a1.a); break;
    case 19u: r = float4(a1.rgb * a2.rgb + a1.a, a1.a); break;
    case 20u: r = float4((1.0 - a1.a) * a2.rgb + a1.rgb, a1.a); break;
    case 21u: r = float4((1.0 - a1.rgb) * a2.rgb + a1.a, a1.a); break;
    case 24u: r = saturate(4.0 * dot(a1.rgb - 0.5, a2.rgb - 0.5)).xxxx; break;
    case 25u: r = a0 + a1 * a2; break;
    case 26u: r = lerp(a2, a1, a0); break;
    default: r = a1; break;
    }
    return r;
}

float fog_factor(float z) {
    float d = abs(z);
    uint m = flags.z & 255u;
    if (m == 1u) return exp(-fogp.z * d);
    if (m == 2u) { float x = fogp.z * d; return exp(-x * x); }
    if (m == 3u) {
        if (fogp.y == fogp.x) return d >= fogp.y ? 0.0 : 1.0;
        return (fogp.y - d) / (fogp.y - fogp.x);
    }
    return 1.0;
}

// The game's fixed-function pipeline's colour.
float4 ffp(Out i) {
    float4 tx[4];
    tx[0] = t0.Sample(s0, i.c0.xy);
    tx[1] = t1.Sample(s1, i.c1.xy);
    tx[2] = t2.Sample(s2, i.c2.xy);
    tx[3] = t3.Sample(s3, i.c3.xy);
    float4 dd = i.d;
    float4 ss = i.s;
    if ((ex.x & 1u) != 0u && son.x != 0u) {
        float f = sunlit(i.wpos);
        dd = lerp(i.dn, i.d, f);
        ss = float4(lerp(i.sn.rgb, i.s.rgb, f), i.s.a);
    }
    if ((ex.x & 8u) != 0u && son.y != 0u) {
        float4 o = aot.SampleLevel(aos, (i.pos.xy - viewport.xy) / viewport.zw, 0.0);
        if ((son.y & 2u) != 0u && (ex.x & 1u) != 0u) {
            // The sun's light (what the shadow map left) as much as a short
            // way towards it is open, by the shadows' strength.
            float c = 1.0 - (1.0 - o.g) * sparams.z;
            dd = float4(i.dn.rgb + (dd.rgb - i.dn.rgb) * c, dd.a);
            ss = float4(i.sn.rgb + (ss.rgb - i.sn.rgb) * c, ss.a);
        }
        if ((son.y & 1u) != 0u) {
            // The sky's light (all but the sun's) as much as gets here.
            dd = float4(max(dd.rgb - i.dn.rgb * (1.0 - o.r), 0.0), dd.a);
        }
    }
    float4 cur = dd;
    float4 tmp = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (uint s = 0u; s < 4u; s++) {
        uint4 a = sa[s];
        uint4 b = sb[s];
        uint4 c = sc[s];
        if (a.x == 1u) break;
        if ((b.w & 1u) == 0u) continue;
        float4 t = tx[s];
        float3 rgb = op(a.x, arg(a.y, cur, t, dd, ss, tmp), arg(a.z, cur, t, dd, ss, tmp), arg(c.x, cur, t, dd, ss, tmp), cur, t, dd).rgb;
        float al = cur.a;
        if (a.w != 1u) {
            al = op(a.w, arg(b.x, cur, t, dd, ss, tmp), arg(b.y, cur, t, dd, ss, tmp), arg(c.y, cur, t, dd, ss, tmp), cur, t, dd).a;
        }
        cur = saturate(float4(rgb, al));
    }
    if ((flags.x & 4u) != 0u) {
        cur = float4(min(cur.rgb + ss.rgb, 1.0), cur.a);
    }
    if ((flags.x & 2u) != 0u) {
        float f = i.s.a;
        if ((flags.z & 255u) != 0u) f = fog_factor(i.fog);
        f = saturate(f);
        cur = float4(lerp(fog_color.rgb, cur.rgb, f), cur.a);
    }
    if ((flags.x & 32u) != 0u) {
        uint av = (uint)round(saturate(cur.a) * 255.0);
        uint r = (flags.y >> 8u) & 255u;
        bool ok = true;
        switch (flags.y & 255u) {
        case 1u: ok = false; break;
        case 2u: ok = av < r; break;
        case 3u: ok = av == r; break;
        case 4u: ok = av <= r; break;
        case 5u: ok = av > r; break;
        case 6u: ok = av != r; break;
        case 7u: ok = av >= r; break;
        default: ok = true; break;
        }
        if (!ok) discard;
    }
    return cur;
}

float4 ps(Out i) : SV_Target {
    return ffp(i);
}

// Reflections on the game's water (ex.x & 4, wc3-run's): the game draws it
// as it does (ffp), and over it what it mirrors, found on the last frame's
// picture (scene, copied as a batch with water ends) where the depth from
// the camera (sdepth, half size, this frame's casters) says: from the water
// along the reflected ray, steps growing, the first place behind what was
// drawn there. Ripples (the waves' tile, two layers moving apart) bend the
// ray; Fresnel decides how much.
Texture2D scene : register(t5);
SamplerState scene_s : register(s5);
Texture2D<float> sdepth : register(t6);
Texture2D wtex : register(t7);
SamplerState wsamp : register(s7);

// The depth buffer's value as a distance from the eye (D3D's projection:
// z = _33 + _43 / distance).
float wdist(float z) {
    return asfloat(ex.w) / min(z - asfloat(ex.z), -1e-7);
}
float wdepth_at(float2 uv) {
    uint w, h;
    sdepth.GetDimensions(w, h);
    int2 size = int2(w, h);
    return sdepth.Load(int3(clamp(int2(uv * float2(size)), int2(0, 0), size - 1), 0));
}
// A point of the world on the picture: its place (0 to 1) and depth.
float3 wproject(float3 wp) {
    float4 c = mul(float4(wp, 1.0), wvp);
    float3 n = c.xyz / c.w;
    return float3(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5, n.z);
}
// What's mirrored from p along r (the world's); .a: how sure (0: nothing
// found).
float4 wreflect(float3 p, float3 r) {
    float step = 8.0;
    float prev = 0.0;
    float t = 6.0;
    [loop] for (int k = 0; k < 24; k++) {
        float3 q = wproject(p + r * t);
        if (any(q.xy < 0.0) || any(q.xy > 1.0) || q.z <= 0.0 || q.z >= 1.0) break;
        float z = wdepth_at(q.xy);
        if (z < 1.0 && q.z > z) {
            // Behind it, little enough to be what's seen there (no more than
            // a thing's thickness: further, the ray passed behind it, and
            // goes on).
            if (wdist(q.z) - wdist(z) < min(step, 48.0) + 24.0) {
                float lo = prev;
                float hi = t;
                [unroll] for (int j = 0; j < 4; j++) {
                    float mid = (lo + hi) * 0.5;
                    float3 m = wproject(p + r * mid);
                    if (m.z > wdepth_at(m.xy)) hi = mid; else lo = mid;
                }
                float3 h = wproject(p + r * hi);
                // Faded at the world's edges.
                float edge = smoothstep(0.0, 0.06, min(min(h.x, 1.0 - h.x), min(h.y, 1.0 - h.y)));
                float far = 1.0 - smoothstep(0.6, 1.0, float(k) / 24.0);
                // The picture's place: the world's is the draw's viewport
                // (above the interface's bar), the depth's all its texture.
                uint sw, sh;
                scene.GetDimensions(sw, sh);
                float2 at = (viewport.xy + h.xy * viewport.zw) / float2(sw, sh);
                return float4(scene.SampleLevel(scene_s, at, 0.0).rgb, edge * far);
            }
        }
        prev = t;
        t += step;
        step *= 1.22;
    }
    return float4(0.0, 0.0, 0.0, 0.0);
}
float4 ps_water(Out i) : SV_Target {
    float4 base = ffp(i);
    float t = float(ex.y) / 1000.0;
    float2 p = i.wpos.xy;
    float4 l1 = wtex.SampleLevel(wsamp, p / 512.0 + float2(t * 0.016, t * 0.009), 0.0);
    float2 pr = float2(0.8 * p.x - 0.6 * p.y, 0.6 * p.x + 0.8 * p.y);
    float4 l2 = wtex.SampleLevel(wsamp, pr / 290.0 - float2(t * 0.011, -t * 0.021), 0.0);
    float2 g = ((l1.xy - 0.5) + (l2.xy - 0.5) * 0.6) * 0.5;
    float3 n = normalize(mul(float4(normalize(float3(-g, 1.0)), 0.0), wv).xyz);
    float3 pe = mul(float4(i.wpos, 1.0), wv).xyz;
    float3 v = normalize(-pe);
    float3 rw = normalize(mul((float3x3)wv, reflect(-v, n)));
    if (rw.z <= 0.0) return base;
    float4 hit = wreflect(i.wpos + float3(0.0, 0.0, 1.0), rw);
    float fres = 0.25 + 0.75 * pow(1.0 - max(dot(n, v), 0.0), 5.0);
    float k = saturate(fres * hit.a);
    if (k <= 0.001) return base;
    // Blended as the game's (its alpha over what's there) with the mirrored
    // over it: the same picture as the game's, k of it the reflection.
    float a = 1.0 - (1.0 - k) * (1.0 - base.a);
    return float4(((1.0 - k) * base.rgb * base.a + k * hit.rgb) / max(a, 1e-4), a);
}
)";

} // namespace

// The ambient occlusion and the contact shadows (wc3-run's AO_WGSL), from
// the camera's depth (half the picture). The occlusion: around each place
// (its normal from its neighbours), 12 places of the depth within a reach
// (a spiral turned by a noise each texel): how much of the half space over
// it they close (each that's above its surface and near, by its angle), at
// half the depth's size (fs_ao); then blurred 3x3 up to its size, weighted
// by the distance from the camera (edges kept), with the contact shadows
// (fs_blur).
const char *const AO_HLSL = R"(
cbuffer A : register(b0) {
    row_major float4x4 inv;
    row_major float4x4 cam;
    float4 p;
    float4 sun;
    float4 pad;
};
Texture2D<float> dep : register(t0);
Texture2D src : register(t1);

float4 vs(uint i : SV_VertexID) : SV_Position {
    float x = float((i << 1u) & 2u);
    float y = float(i & 2u);
    return float4(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
}

int2 size() {
    uint w, h;
    dep.GetDimensions(w, h);
    return int2(w, h);
}

// The world's position at a texel; .w 0: nothing there (the sky).
float4 world_at(int2 t) {
    int2 s = size();
    int2 q = clamp(t, int2(0, 0), s - 1);
    float z = dep.Load(int3(q, 0));
    if (z >= 1.0) return float4(0.0, 0.0, 0.0, 0.0);
    float2 uv = (float2(q) + 0.5) / float2(s);
    float4 h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, z, 1.0), inv);
    return float4(h.xyz / h.w, 1.0);
}

// The camera's place: what the projection takes to (0, 0, _43, 0).
float3 eye() {
    float4 h = mul(float4(0.0, 0.0, 1.0, 0.0), inv);
    return h.xyz / h.w;
}

float2 ndc(float3 q) {
    float4 c = mul(float4(q, 1.0), cam);
    return c.xy / c.w;
}

// How far from the camera (in proportion) the depth at a texel is (1 / the
// clip's w); 0: nothing there.
float far_at(int2 t) {
    int2 s = size();
    int2 q = clamp(t, int2(0, 0), s - 1);
    float z = dep.Load(int3(q, 0));
    if (z >= 1.0) return 0.0;
    float2 uv = (float2(q) + 0.5) / float2(s);
    return 1.0 / mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, z, 1.0), inv).w;
}

// A place's normal from its nearer neighbours (towards the camera).
float3 normal_at(int2 t, float3 q) {
    float4 l = world_at(t - int2(1, 0));
    float4 r = world_at(t + int2(1, 0));
    float4 d = world_at(t - int2(0, 1));
    float4 u = world_at(t + int2(0, 1));
    bool use_l = l.w != 0.0 && (r.w == 0.0 || distance(l.xyz, q) < distance(r.xyz, q));
    bool use_d = d.w != 0.0 && (u.w == 0.0 || distance(d.xyz, q) < distance(u.xyz, q));
    float3 dx = use_l ? q - l.xyz : r.xyz - q;
    float3 dy = use_d ? q - d.xyz : u.xyz - q;
    float3 n = normalize(cross(dx, dy));
    if (dot(n, eye() - q) < 0.0) n = -n;
    return n;
}

float noise_at(float2 fp) {
    return frac(52.9829189 * frac(dot(fp, float2(0.06711056, 0.00583715))));
}

float4 fs_ao(float4 fp : SV_Position) : SV_Target {
    if (p.y == 0.0) return float4(1.0, 1.0, 1.0, 1.0);
    int2 t = int2(fp.xy) * 2;
    float4 q = world_at(t);
    if (q.w == 0.0) return float4(1.0, 1.0, 1.0, 1.0);
    float3 n = normal_at(t, q.xyz);
    float radius = p.x;
    // The reach on the picture, in texels.
    float2 c = ndc(q.xyz);
    float2 half_size = float2(size()) * 0.5;
    float rx = length((ndc(q.xyz + float3(radius, 0.0, 0.0)) - c) * half_size);
    float ry = length((ndc(q.xyz + float3(0.0, radius, 0.0)) - c) * half_size);
    float rpx = clamp(max(rx, ry), 2.0, 64.0);
    float noise = noise_at(fp.xy);
    float occ = 0.0;
    [loop] for (int k = 0; k < 12; k++) {
        float f = (float(k) + noise) / 12.0;
        float ang = float(k) * 2.39996 + noise * 6.2832;
        float2 o = float2(cos(ang), sin(ang)) * rpx * sqrt(f);
        float4 w = world_at(t + int2(round(o)));
        if (w.w == 0.0) continue;
        float3 v = w.xyz - q.xyz;
        float len = length(v);
        occ += max(dot(v / max(len, 1e-3), n) - 0.15, 0.0) * (1.0 - smoothstep(radius * 0.5, radius, len));
    }
    return float4(saturate(1.0 - p.y * occ / 12.0 * 1.7), 0.0, 0.0, 1.0);
}

// How much of the sun gets to a place past what's near it: from it (lifted
// off its surface) towards the sun, 8 steps begun at a noise, the first
// point behind what's drawn there (closer to the camera by more than two
// of the depth's texels, by less than a thing's thickness) shades it, less
// the further. Faces turned from the sun are the sun's own business.
float contact(int2 t, float2 fp) {
    float len = sun.w;
    if (len == 0.0) return 1.0;
    float4 q = world_at(t);
    if (q.w == 0.0) return 1.0;
    float3 n = normal_at(t, q.xyz);
    if (dot(n, sun.xyz) <= 0.05) return 1.0;
    float noise = noise_at(fp);
    float2 s = float2(size());
    float3 start = q.xyz + n * 3.0;
    // The clip's coordinates are linear along the ray: its ends projected.
    float4 c0 = mul(float4(start, 1.0), cam);
    float4 c1 = mul(float4(start + sun.xyz * len, 1.0), cam);
    [loop] for (int k = 0; k < 8; k++) {
        float f = (float(k) + noise) / 8.0;
        float4 c = lerp(c0, c1, f);
        float2 nd = c.xy / c.w;
        float2 uv = float2(nd.x * 0.5 + 0.5, 0.5 - nd.y * 0.5);
        if (any(uv < 0.0) || any(uv > 1.0)) break;
        float d = far_at(int2(uv * s));
        if (d == 0.0) continue;
        float behind = c.w - d;
        float bias = c.w * 2.5 / s.y;
        if (behind > bias && behind < 32.0) return f * f;
    }
    return 1.0;
}

float4 fs_blur(float4 fp : SV_Position) : SV_Target {
    int2 t = int2(fp.xy);
    float d0 = far_at(t);
    if (d0 == 0.0) return float4(1.0, 1.0, 1.0, 1.0);
    float cs = contact(t, fp.xy);
    uint sw, sh;
    src.GetDimensions(sw, sh);
    int2 s = int2(sw, sh);
    int2 c = t / 2;
    float sum = 0.0;
    float wsum = 0.0;
    [unroll] for (int y = -1; y <= 1; y++) {
        [unroll] for (int x = -1; x <= 1; x++) {
            int2 q = clamp(c + int2(x, y), int2(0, 0), s - 1);
            float d = far_at(q * 2);
            if (d == 0.0) continue;
            float wt = 1.0 / (1.0 + abs(d - d0) / (abs(d0) * 0.02));
            sum += src.Load(int3(q, 0)).r * wt;
            wsum += wt;
        }
    }
    if (wsum == 0.0) return float4(1.0, cs, 0.0, 1.0);
    return float4(sum / wsum, cs, 0.0, 1.0);
}
)";

namespace {

const char *const LIGHTING = R"(    if ((flags.x & 1u) != 0u) {
        float4 md = msrc(src.x, mat_d, dif, spe);
        float4 ms = msrc(src.y, mat_s, dif, spe);
        float4 ma = msrc(src.z, mat_a, dif, spe);
        float4 me = msrc(src.w, mat_e, dif, spe);
        float3 ad = float3(0.0, 0.0, 0.0);
        float3 aa = float3(0.0, 0.0, 0.0);
        float3 asp = float3(0.0, 0.0, 0.0);
        // The sun (the first directional light): its part apart, for the
        // shadow.
        uint sunk = 99u;
        float3 ads = float3(0.0, 0.0, 0.0);
        float3 asps = float3(0.0, 0.0, 0.0);
        for (uint k = 0u; k < flags.w; k++) {
            Light l = lt[k];
            float3 ld;
            float att = 1.0;
            if (l.p.w == 3.0) {
                ld = -l.dir.xyz;
                if (sunk == 99u) sunk = k;
            } else {
                float3 v = l.p.xyz - pe;
                float dist = length(v);
                ld = v / max(dist, 1e-20);
                if (dist > l.dir.w) {
                    att = 0.0;
                } else {
                    att = 1.0 / max(l.att.x + l.att.y * dist + l.att.z * dist * dist, 1e-20);
                }
                if (l.p.w == 2.0) {
                    float rho = dot(-ld, l.dir.xyz);
                    if (rho <= l.spot.y) {
                        att = 0.0;
                    } else if (rho < l.spot.x) {
                        att *= pow((rho - l.spot.y) / max(l.spot.x - l.spot.y, 1e-20), l.att.w);
                    }
                }
            }
            aa += att * l.a.rgb;
            float ndl = dot(n, ld);
            if (ndl > 0.0) {
                ad += att * ndl * l.d.rgb;
                if (k == sunk) ads = att * ndl * l.d.rgb;
                if ((flags.x & 4u) != 0u) {
                    float3 eye = float3(0.0, 0.0, -1.0);
                    if ((flags.x & 16u) != 0u) eye = -normalize(pe);
                    float3 h = normalize(ld + eye);
                    float ndh = max(dot(n, h), 0.0);
                    if (ndh > 0.0) {
                        asp += att * pow(ndh, fogp.w) * l.s.rgb;
                        if (k == sunk) asps = att * pow(ndh, fogp.w) * l.s.rgb;
                    }
                }
            }
        }
        dn = saturate(float4(me.rgb + ma.rgb * (ambient.rgb + aa) + md.rgb * (ad - ads), md.a));
        sn = saturate(float4(ms.rgb * (asp - asps), spe.a));
        dif = saturate(float4(me.rgb + ma.rgb * (ambient.rgb + aa) + md.rgb * ad, md.a));
        spe = saturate(float4(ms.rgb * asp, spe.a));
    }
)";

const char *const SHADOW_PASS = R"(struct SOut {
    float4 pos : SV_Position;
    float4 c0 : TEXCOORD0;
};
SOut vs_shadow(In i) {
    SOut o;
    float4 p4 = float4(i.p.xyz, 1.0);
    o.pos = mul(mul(p4, world), slight);
    o.c0 = coords(i, 0u, mul(p4, wv).xyz, float3(0.0, 0.0, 1.0));
    return o;
}
void ps_shadow(SOut i) {
    float a = t0.Sample(s0, i.c0.xy).a;
    if ((sb[0].w & 1u) != 0u) {
        if ((flags.x & 32u) != 0u) {
            if (a * 255.0 < float((flags.y >> 8u) & 255u)) discard;
        } else if ((ex.x & 2u) != 0u && a < 0.5) {
            discard;
        }
    }
}
)";

void add(std::string &s, const char *f, ...) {
    char b[512];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    s += b;
}

} // namespace

std::string ffp_hlsl(const Inputs *in, bool flat) {
    bool generic = in == nullptr;
    Inputs all = {};
    const Inputs &l = generic ? all : *in;
    const char *fl = flat ? "nointerpolation " : "";
    std::string s;
    s += "struct In {\n";
    if (generic) {
        // Every input; Vulkan's pipeline gives those a format hasn't zeros.
        s += "    [[vk::location(0)]] float4 p : POSITION;\n    [[vk::location(1)]] float3 n : NORMAL;\n"
             "    [[vk::location(2)]] float4 d : COLOR0;\n    [[vk::location(3)]] float4 s : COLOR1;\n";
        for (unsigned k = 0; k < 8; k++) {
            add(s, "    [[vk::location(%u)]] float4 t%u : TEXCOORD%u;\n", 4 + k, k, k);
        }
    } else {
        s += l.rhw ? "    float4 p : POSITION;\n" : "    float3 p : POSITION;\n";
        if (l.normal && !l.rhw) {
            s += "    float3 n : NORMAL;\n";
        }
        if (l.diffuse) {
            s += "    float4 d : COLOR0;\n";
        }
        if (l.specular) {
            s += "    float4 s : COLOR1;\n";
        }
        static const char *const types[5] = {"", "float", "float2", "float3", "float4"};
        for (unsigned k = 0; k < l.sets; k++) {
            add(s, "    %s t%u : TEXCOORD%u;\n", types[l.tex_n[k]], k, k);
        }
    }
    s += "};\n";
    add(s,
        "struct Out {\n    float4 pos : SV_Position;\n    %sfloat4 d : COLOR0;\n    %sfloat4 s : COLOR1;\n"
        "    float4 c0 : TEXCOORD0;\n    float4 c1 : TEXCOORD1;\n    float4 c2 : TEXCOORD2;\n    float4 c3 : TEXCOORD3;\n"
        "    float fog : TEXCOORD4;\n    float3 wpos : TEXCOORD5;\n    %sfloat4 dn : COLOR2;\n    %sfloat4 sn : COLOR3;\n};\n",
        fl, fl, fl, fl);
    s += COMMON;
    // A texture set by its number, as 4 components.
    s += "float4 tset(In i, uint k) {\n";
    if (generic) {
        s += "    if (k >= ((vf.x >> 8u) & 15u)) return float4(0.0, 0.0, 1.0, 0.0);\n"
             "    float4 v = i.t0;\n";
        for (unsigned k = 1; k < 8; k++) {
            add(s, "    if (k == %uu) v = i.t%u;\n", k, k);
        }
        s += "    return expand4(v, (vf.y >> (4u * k)) & 15u);\n}\n";
    } else {
        for (unsigned k = 0; k < l.sets; k++) {
            unsigned n = l.tex_n[k];
            const char *v = n == 1 ? "float4(i.t%u, 0.0, 0.0, 0.0)" : n == 2 ? "float4(i.t%u, 0.0, 0.0)" : n == 3 ? "float4(i.t%u, 0.0)" : "i.t%u";
            char e[64];
            snprintf(e, sizeof e, v, k);
            add(s, "    if (k == %uu) return expand4(%s, %uu);\n", k, e, n);
        }
        s += "    return float4(0.0, 0.0, 1.0, 0.0);\n}\n";
    }
    s += R"(float4 coords(In i, uint st, float3 pe, float3 n) {
    uint4 b = sb[st];
    float4 c;
    uint mode = b.z >> 16u;
    if (mode == 1u) c = float4(n, 1.0);
    else if (mode == 2u) c = float4(pe, 1.0);
    else if (mode == 3u) { float3 e = normalize(pe); c = float4(e - 2.0 * dot(n, e) * n, 1.0); }
    else c = tset(i, b.z & 0xffffu);
    uint cnt = (b.w >> 8u) & 255u;
    if (cnt != 0u) {
        c = mul(c, tex[st]);
        if ((b.w & 0x10000u) != 0u) {
            float q = cnt == 1u ? c.x : cnt == 2u ? c.y : cnt == 3u ? c.z : c.w;
            if (q != 0.0) c = float4(c.xy / q, c.zw);
        }
    }
    return c;
}
Out vs(In i) {
    Out o;
    float3 pe;
    float3 n;
    float4 dn;
    float4 sn;
)";
    if (generic) {
        s += "    float4 dif = (vf.x & 4u) != 0u ? i.d.zyxw : float4(1.0, 1.0, 1.0, 1.0);\n"
             "    float4 spe = (vf.x & 8u) != 0u ? i.s.zyxw : float4(0.0, 0.0, 0.0, 0.0);\n"
             "    if ((vf.x & 1u) != 0u) {\n";
    } else {
        add(s, "    float4 dif = %s;\n", l.diffuse ? "i.d.zyxw" : "float4(1.0, 1.0, 1.0, 1.0)");
        add(s, "    float4 spe = %s;\n", l.specular ? "i.s.zyxw" : "float4(0.0, 0.0, 0.0, 0.0)");
    }
    if (generic || l.rhw) {
        s += R"(    float wq = i.p.w == 0.0 ? 1.0 : 1.0 / i.p.w;
    float x = (i.p.x + 0.5 - viewport.x) / viewport.z * 2.0 - 1.0;
    float y = 1.0 - (i.p.y + 0.5 - viewport.y) / viewport.w * 2.0;
    o.pos = float4(x * wq, y * wq, i.p.z * wq, wq);
    pe = float3(0.0, 0.0, i.p.z);
    n = float3(0.0, 0.0, 0.0);
    o.wpos = float3(0.0, 0.0, 0.0);
    dn = dif;
    sn = spe;
)";
    }
    if (generic) {
        s += "    } else {\n";
    }
    if (generic || !l.rhw) {
        s += R"(    float4 p4 = float4(i.p.xyz, 1.0);
    float4 c = mul(p4, wvp);
    c.x += c.w / viewport.z;
    c.y -= c.w / viewport.w;
    o.pos = c;
    pe = mul(p4, wv).xyz;
    o.wpos = mul(p4, world).xyz;
)";
        const char *normal = "    n = mul(float4(i.n, 0.0), wv).xyz;\n"
                             "    if ((flags.x & 8u) != 0u && dot(n, n) > 0.0) n = normalize(n);\n";
        if (generic) {
            s += "    n = float3(0.0, 0.0, 0.0);\n    if ((vf.x & 2u) != 0u) {\n";
            s += normal;
            s += "    }\n";
        } else if (l.normal) {
            s += normal;
        } else {
            s += "    n = float3(0.0, 0.0, 0.0);\n";
        }
        s += "    dn = dif;\n    sn = spe;\n";
        s += LIGHTING;
    }
    if (generic) {
        s += "    }\n";
    }
    s += R"(    o.d = dif;
    o.s = spe;
    o.c0 = coords(i, 0u, pe, n);
    o.c1 = coords(i, 1u, pe, n);
    o.c2 = coords(i, 2u, pe, n);
    o.c3 = coords(i, 3u, pe, n);
    o.dn = dn;
    o.sn = sn;
    o.fog = (flags.z & 256u) != 0u ? length(pe) : pe.z;
    return o;
}
)";
    if (generic || !l.rhw) {
        // The shadow pass: the vertex where the sun sees it, the first
        // stage's coordinates for its alpha.
        s += SHADOW_PASS;
    }
    return s;
}

} // namespace d11
} // namespace ujapi
