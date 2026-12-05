// Direct3D 8's fixed-function pipeline as HLSL (Shader Model 4): one shader
// a vertex format (its inputs: pretransformed or not, normal, colours,
// texture coordinate sets), the states (texture stages, lights, material,
// fog, alpha test) constants it branches on. D3D's lighting (in view
// space, its attenuation, spots, material sources), its texture stage
// operations, its fog. wc3-run's (src/win/d3d8/gpu.rs: COMMON_WGSL,
// shader_source) in HLSL.
//
// D3D 8's pixel centres are on integers, Direct3D 11's on halves:
// pretransformed vertices are put half a pixel right and down, transformed
// ones too (by their clip position).
#include "d3d8.h"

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
float4 ps(Out i) : SV_Target {
    float4 tx[4];
    tx[0] = t0.Sample(s0, i.c0.xy);
    tx[1] = t1.Sample(s1, i.c1.xy);
    tx[2] = t2.Sample(s2, i.c2.xy);
    tx[3] = t3.Sample(s3, i.c3.xy);
    float4 dd = i.d;
    float4 ss = i.s;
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

std::string ffp_source(DWORD fvf, bool flat) {
    Layout l = Layout::of(fvf);
    const char *fl = flat ? "nointerpolation " : "";
    std::string s;
    s += "struct In {\n";
    s += l.rhw ? "    float4 p : POSITION;\n" : "    float3 p : POSITION;\n";
    if (l.normal >= 0 && !l.rhw) {
        s += "    float3 n : NORMAL;\n";
    }
    if (l.diffuse >= 0) {
        s += "    float4 d : COLOR0;\n";
    }
    if (l.specular >= 0) {
        s += "    float4 s : COLOR1;\n";
    }
    static const char *const types[5] = {"", "float", "float2", "float3", "float4"};
    for (UINT i = 0; i < l.sets; i++) {
        add(s, "    %s t%u : TEXCOORD%u;\n", types[l.tex_n[i]], i, i);
    }
    s += "};\n";
    add(s,
        "struct Out {\n    float4 pos : SV_Position;\n    %sfloat4 d : COLOR0;\n    %sfloat4 s : COLOR1;\n"
        "    float4 c0 : TEXCOORD0;\n    float4 c1 : TEXCOORD1;\n    float4 c2 : TEXCOORD2;\n    float4 c3 : TEXCOORD3;\n"
        "    float fog : TEXCOORD4;\n};\n",
        fl, fl);
    s += COMMON;
    // A texture set by its number, as 4 components.
    s += "float4 tset(In i, uint k) {\n";
    for (UINT k = 0; k < l.sets; k++) {
        UINT n = l.tex_n[k];
        const char *v = n == 1 ? "float4(i.t%u, 0.0, 0.0, 0.0)" : n == 2 ? "float4(i.t%u, 0.0, 0.0)" : n == 3 ? "float4(i.t%u, 0.0)" : "i.t%u";
        char e[64];
        snprintf(e, sizeof e, v, k);
        add(s, "    if (k == %uu) return expand4(%s, %uu);\n", k, e, n);
    }
    s += "    return float4(0.0, 0.0, 1.0, 0.0);\n}\n";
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
)";
    add(s, "    float4 dif = %s;\n", l.diffuse >= 0 ? "i.d.zyxw" : "float4(1.0, 1.0, 1.0, 1.0)");
    add(s, "    float4 spe = %s;\n", l.specular >= 0 ? "i.s.zyxw" : "float4(0.0, 0.0, 0.0, 0.0)");
    if (l.rhw) {
        s += R"(    float wq = i.p.w == 0.0 ? 1.0 : 1.0 / i.p.w;
    float x = (i.p.x + 0.5 - viewport.x) / viewport.z * 2.0 - 1.0;
    float y = 1.0 - (i.p.y + 0.5 - viewport.y) / viewport.w * 2.0;
    o.pos = float4(x * wq, y * wq, i.p.z * wq, wq);
    float3 pe = float3(0.0, 0.0, i.p.z);
    float3 n = float3(0.0, 0.0, 0.0);
)";
    } else {
        s += R"(    float4 p4 = float4(i.p, 1.0);
    float4 c = mul(p4, wvp);
    c.x += c.w / viewport.z;
    c.y -= c.w / viewport.w;
    o.pos = c;
    float3 pe = mul(p4, wv).xyz;
)";
        if (l.normal >= 0) {
            s += "    float3 n = mul(float4(i.n, 0.0), wv).xyz;\n"
                 "    if ((flags.x & 8u) != 0u && dot(n, n) > 0.0) n = normalize(n);\n";
        } else {
            s += "    float3 n = float3(0.0, 0.0, 0.0);\n";
        }
        s += R"(    if ((flags.x & 1u) != 0u) {
        float4 md = msrc(src.x, mat_d, dif, spe);
        float4 ms = msrc(src.y, mat_s, dif, spe);
        float4 ma = msrc(src.z, mat_a, dif, spe);
        float4 me = msrc(src.w, mat_e, dif, spe);
        float3 ad = float3(0.0, 0.0, 0.0);
        float3 aa = float3(0.0, 0.0, 0.0);
        float3 asp = float3(0.0, 0.0, 0.0);
        for (uint k = 0u; k < flags.w; k++) {
            Light l = lt[k];
            float3 ld;
            float att = 1.0;
            if (l.p.w == 3.0) {
                ld = -l.dir.xyz;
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
                if ((flags.x & 4u) != 0u) {
                    float3 eye = float3(0.0, 0.0, -1.0);
                    if ((flags.x & 16u) != 0u) eye = -normalize(pe);
                    float3 h = normalize(ld + eye);
                    float ndh = max(dot(n, h), 0.0);
                    if (ndh > 0.0) asp += att * pow(ndh, fogp.w) * l.s.rgb;
                }
            }
        }
        dif = saturate(float4(me.rgb + ma.rgb * (ambient.rgb + aa) + md.rgb * ad, md.a));
        spe = saturate(float4(ms.rgb * asp, spe.a));
    }
)";
    }
    s += R"(    o.d = dif;
    o.s = spe;
    o.c0 = coords(i, 0u, pe, n);
    o.c1 = coords(i, 1u, pe, n);
    o.c2 = coords(i, 2u, pe, n);
    o.c3 = coords(i, 3u, pe, n);
    o.fog = (flags.z & 256u) != 0u ? length(pe) : pe.z;
    return o;
}
)";
    return s;
}

} // namespace d11
} // namespace ujapi
