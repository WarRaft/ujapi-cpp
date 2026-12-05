// The GPU's side: what a draw takes from the device's state (as wc3-run's
// gpu.rs `snap`), recorded; a frame's draws drawn at Present (a batch):
// the sun's shadow map from its casters first, then the picture.
//
// - Shaders: one a vertex format and shading (ffp.cpp), compiled the first
//   time a draw needs it (the system's d3dcompiler_47.dll).
// - States: blending, depth, rasterizer and samplers made the first time,
//   kept by what they say; set again only when they change.
// - Buffers: a static one (not D3DUSAGE_DYNAMIC) copied to the GPU at its
//   first draw after a Lock, drawn from there; a dynamic one's vertices
//   and indices a draw uses, and the UP draws', copied into rings (a fan
//   made a list: Direct3D 11 has no fans).
// - Textures: copied at the first draw after an unlock (DXT as BC when its
//   size is whole blocks, the rest as BGRA8).
// - The picture: drawn into a texture of the back buffer's size (the
//   game's), stretched onto the window at Present.
// - What a recorded draw uses stays as it was: a static buffer or a
//   texture written again in its batch is given a new GPU copy (the old
//   kept until the batch is drawn), a ring that's full a new ring.
// - Shadows (wc3-run's; ujapi.ini's shadows=0: the game's): the sun is the
//   first directional light of what the world's camera draws; its shadow
//   map covers what the camera sees of the ground. A lit draw of the world
//   receives (ffp.cpp); one writing depth casts. The game's own: the
//   units' round ones off (its option, render.cpp), the rest (buildings',
//   trees', the map's .shd) taken out of its fog of war's textures, which
//   hold both.
// - Water reflections (wc3-run's; ujapi.ini's reflections=0: none): the
//   draws of the game's water stage (src/hook/stages.cpp) mirror what's
//   around (ffp.cpp's ps_water): the casters' depth from the camera (half
//   size) drawn before the picture, the last picture with water kept.
// - Ambient occlusion and contact shadows (wc3-run's; ujapi.ini's ssao=0,
//   contact_shadows=0: none): from the same depth, before the picture
//   (ffp.cpp's AO_HLSL), read by the draws of the world's opaque stages:
//   the sky's light taken where things close a place in, the sun's where a
//   short way towards it is closed.
#include "d3d8.h"
#include "../hook/patch.h"
#include "../hook/stages.h"

#include <d3dcommon.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace ujapi {
namespace d11 {

namespace {

// The constants of a draw (ffp.cpp's cbuffer U).
struct U {
    float wvp[16], wv[16], tex[4][16];
    float viewport[4], mat[4][4], ambient[4], fog_color[4], fog[4], tfactor[4];
    uint32_t sa[4][4], sb[4][4], flags[4], src[4], sc[4][4];
    float world[16];
    uint32_t ex[4];
};
static_assert(sizeof(U) == 832, "U as the shader has it");

// A light (ffp.cpp's struct Light), in view space.
struct LightC {
    float d[4], s[4], a[4], p[4], dir[4], att[4], spot[4];
};

// The sun's shadow map's constants (ffp.cpp's cbuffer S).
struct S {
    float light[16];
    float params[4];
    uint32_t on[4];
};

struct Shader {
    DWORD fvf = 0;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *layout = nullptr;
    bool tried = false;
    // The shadow pass's.
    ID3D11VertexShader *svs = nullptr;
    ID3D11PixelShader *sps = nullptr;
    bool stried = false;
    // The water's (its reflections).
    ID3D11PixelShader *wps = nullptr;
    bool wtried = false;
};

const UINT VRING = 32u << 20, IRING = 8u << 20;
// The sun's shadow map's side.
const UINT SHADOW = 4096;
// Above the ground's highest point, how far a caster may stand and still
// shadow it (a tree's top, a building's).
const float CASTERS_ABOVE = 3000.0f;

// A draw or a clear, recorded.
struct Cmd {
    bool clear;
    bool indexed;
    bool caster;
    bool water;
    bool ao;
    Shader *sh;
    ID3D11BlendState *bs;
    ID3D11DepthStencilState *ds;
    ID3D11RasterizerState *rsx;
    ID3D11SamplerState *smp[4];
    ID3D11ShaderResourceView *srv[4];
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11Buffer *vb;
    UINT stride, voff;
    ID3D11Buffer *ib;
    DXGI_FORMAT ifmt;
    UINT ioff;
    UINT cnt, first;
    INT base;
    D3D11_VIEWPORT vp;
    // Its constants: U's index, the lights' first and how many.
    UINT u, l, ln;
    // A clear's.
    D3D11_RECT rect;
    float color[4];
    float z;
    bool target, zbuffer, stencil;
};

// What a batch tells of the world it draws: the camera (view by
// projection), the sun's way, the ground's bounds.
struct World {
    bool camera_set = false, sun_set = false, ground = false;
    float camera[16];
    float sun[3];
    float lo[3], hi[3];
};

bool shadows_on = false;
float strength = 0.5f;
bool reflections_on = false;
bool ssao_on = false, contact_on = false;
float contact_length = 32.0f;
// The ambient occlusion's reach (world units) and strength (wc3-run's).
const float SSAO_RADIUS = 96.0f, SSAO_STRENGTH = 3.0f;

// The ambient occlusion's constants (AO_HLSL's cbuffer A).
struct A {
    float inv[16], cam[16], p[4], sun[4], pad[4];
};

// The camera's depth (half the picture) made: the water's or the
// occlusion's.
bool camera_depth() {
    return reflections_on || ssao_on || contact_on;
}

// The ripples on the water (wc3-run's waves_texture): one tile of 512 world
// units, its slopes (red, green: x, y; 0.5 flat) and height (blue). Sharp
// waves (exp(sin - 1): narrow crests, wide troughs), each pushing the next
// (still seamless: the push is the waves'). The shader takes two layers of
// it, scaled and moving apart.
const int WAVES = 256;
const float WAVES_TILE = 512.0f;

std::vector<std::vector<uint8_t>> waves_levels() {
    const float TAU = 6.2831853f;
    const float ks[14][2] = {{6, 1}, {-2, 5}, {4, -5}, {-7, -3}, {3, 8}, {9, -2}, {-5, 9}, {11, 5}, {-12, 4}, {7, -13}, {15, 9}, {-4, -18}, {21, -6}, {-17, 19}};
    auto height = [&](float x, float y) {
        float px = x, py = y, h = 0, total = 0, weight = 1;
        for (int i = 0; i < 14; i++) {
            float kx = ks[i][0], ky = ks[i][1];
            float a = TAU * (kx * px + ky * py) + i * 1.7f;
            float wv = std::exp(std::sin(a) - 1);
            float dx = wv * std::cos(a);
            h += wv * weight;
            total += weight;
            float len = std::sqrt(kx * kx + ky * ky);
            px -= kx / len * dx * weight * 0.012f;
            py -= ky / len * dx * weight * 0.012f;
            weight *= 0.82f;
        }
        return h / total;
    };
    const int n = WAVES;
    std::vector<float> hs(n * n);
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            hs[y * n + x] = height(static_cast<float>(x) / n, static_cast<float>(y) / n);
        }
    }
    // Slopes of a surface whose waves rise 6 units, per world unit.
    const float rise = 6, unit = WAVES_TILE / n;
    auto byte = [](float v) { return static_cast<uint8_t>(std::lround((v < 0 ? 0 : v > 1 ? 1 : v) * 255)); };
    std::vector<std::vector<uint8_t>> levels(1, std::vector<uint8_t>(n * n * 4));
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            auto at = [&](int dx, int dy) { return hs[((y + dy + n) % n) * n + (x + dx + n) % n]; };
            float sx = (at(1, 0) - at(-1, 0)) * rise / (2 * unit);
            float sy = (at(0, 1) - at(0, -1)) * rise / (2 * unit);
            uint8_t *o = &levels[0][(y * n + x) * 4];
            o[0] = byte(sx * 0.5f + 0.5f);
            o[1] = byte(sy * 0.5f + 0.5f);
            o[2] = byte(hs[y * n + x]);
            o[3] = 255;
        }
    }
    // The next level: each texel four's average.
    for (int side = n; side > 1; side /= 2) {
        std::vector<uint8_t> d = levels.back();
        int half = side / 2;
        std::vector<uint8_t> next(half * half * 4);
        for (int y = 0; y < half; y++) {
            for (int x = 0; x < half; x++) {
                for (int c = 0; c < 4; c++) {
                    auto p = [&](int dx, int dy) { return static_cast<unsigned>(d[((2 * y + dy) * side + 2 * x + dx) * 4 + c]); };
                    next[(y * half + x) * 4 + c] = static_cast<uint8_t>((p(0, 0) + p(1, 0) + p(0, 1) + p(1, 1) + 2) / 4);
                }
            }
        }
        levels.push_back(std::move(next));
    }
    return levels;
}
// The sun the last frame drew by.
bool last_sun_set = false;
float last_sun[3];

using compile_t = HRESULT(WINAPI *)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **,
                                    ID3DBlob **);

compile_t compiler() {
    static compile_t c;
    static bool tried;
    if (!tried) {
        tried = true;
        if (HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll")) {
            c = reinterpret_cast<compile_t>(reinterpret_cast<void *>(GetProcAddress(m, "D3DCompile")));
        }
    }
    return c;
}

ID3DBlob *compile(const std::string &source, const char *entry, const char *target) {
    compile_t c = compiler();
    if (!c) {
        return nullptr;
    }
    ID3DBlob *code = nullptr, *errors = nullptr;
    HRESULT hr = c(source.data(), source.size(), nullptr, nullptr, nullptr, entry, target, 1 << 15 /* OPTIMIZATION_LEVEL3 */, 0, &code, &errors);
    if (FAILED(hr)) {
        log("d3d11: %s %s not compiled: %s", entry, target, errors ? static_cast<const char *>(errors->GetBufferPointer()) : "?");
    }
    if (errors) {
        errors->Release();
    }
    return SUCCEEDED(hr) ? code : nullptr;
}

template <class T> void release(T *&p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

const char *const BLIT = R"(
Texture2D back : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint i : SV_VertexID) {
    V o;
    float2 p = float2((i & 1u) * 4.0 - 1.0, (i >> 1u) * 4.0 - 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}
float4 ps(V i) : SV_Target { return float4(back.Sample(smp, i.uv).rgb, 1.0); }
)";

const char *const CLEAR = R"(
cbuffer C : register(b0) { float4 color; float4 z; };
float4 vs(uint i : SV_VertexID) : SV_Position {
    float2 p = float2((i & 1u) * 4.0 - 1.0, (i >> 1u) * 4.0 - 1.0);
    return float4(p, z.x, 1.0);
}
float4 ps() : SV_Target { return color; }
)";

void color(D3DCOLOR c, float *out) {
    out[0] = (c >> 16 & 0xFF) / 255.0f;
    out[1] = (c >> 8 & 0xFF) / 255.0f;
    out[2] = (c & 0xFF) / 255.0f;
    out[3] = (c >> 24) / 255.0f;
}

void mul(const D3DMATRIX &a, const D3DMATRIX &b, float *r) {
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            r[i * 4 + j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
        }
    }
}

float f(DWORD v) {
    float x;
    std::memcpy(&x, &v, 4);
    return x;
}

bool invert(const float *m, double *inv) {
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::fabs(det) < 1e-30) {
        return false;
    }
    for (int i = 0; i < 16; i++) {
        inv[i] /= det;
    }
    return true;
}

// The sun's view of what the camera sees of the ground (wc3-run's
// light_space): an orthographic projection along the sun (D3D's matrix: x,
// y to -1..1, depth to 0..1), and its depth's length. What the camera
// sees: its frustum's corner rays cut at the ground's lowest and highest
// heights, inside the ground's bounds; the depth from the casters above
// it. Its pixels on a grid of their own size (still while the camera
// moves).
bool light_space(const World &w, float *m, float &depth) {
    if (!w.camera_set || !w.sun_set || !w.ground) {
        return false;
    }
    double inv[16];
    if (!invert(w.camera, inv)) {
        return false;
    }
    auto at = [&](float x, float y, float z, float *out) {
        const double v[4] = {x, y, z, 1.0};
        double r[4];
        for (int j = 0; j < 4; j++) {
            r[j] = v[0] * inv[j] + v[1] * inv[4 + j] + v[2] * inv[8 + j] + v[3] * inv[12 + j];
        }
        for (int j = 0; j < 3; j++) {
            out[j] = static_cast<float>(r[j] / r[3]);
        }
    };
    float pts[8][3];
    int np = 0;
    const float corners[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (auto &c : corners) {
        float n[3], fa[3];
        at(c[0], c[1], 0, n);
        at(c[0], c[1], 1, fa);
        for (float z : {w.lo[2], w.hi[2]}) {
            float dz = fa[2] - n[2];
            float t = std::fabs(dz) > 1e-6f ? (z - n[2]) / dz : 1.0f;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float *p = pts[np++];
            for (int i = 0; i < 3; i++) {
                p[i] = n[i] + t * (fa[i] - n[i]);
            }
            p[0] = p[0] < w.lo[0] ? w.lo[0] : p[0] > w.hi[0] ? w.hi[0] : p[0];
            p[1] = p[1] < w.lo[1] ? w.lo[1] : p[1] > w.hi[1] ? w.hi[1] : p[1];
        }
    }
    float len = std::sqrt(w.sun[0] * w.sun[0] + w.sun[1] * w.sun[1] + w.sun[2] * w.sun[2]);
    if (len < 1e-6f) {
        return false;
    }
    const float fw[3] = {w.sun[0] / len, w.sun[1] / len, w.sun[2] / len};
    float up[3] = {0, 0, 1};
    if (std::fabs(fw[2]) > 0.99f) {
        up[1] = 1, up[2] = 0;
    }
    auto cross = [](const float *a, const float *b, float *r) {
        r[0] = a[1] * b[2] - a[2] * b[1];
        r[1] = a[2] * b[0] - a[0] * b[2];
        r[2] = a[0] * b[1] - a[1] * b[0];
    };
    auto dot = [](const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float r[3], u[3];
    cross(up, fw, r);
    float rl = std::sqrt(dot(r, r));
    for (float &x : r) {
        x /= rl;
    }
    cross(fw, r, u);
    float x0 = FLT_MAX, x1 = -FLT_MAX, y0 = FLT_MAX, y1 = -FLT_MAX, z0 = FLT_MAX, z1 = -FLT_MAX;
    for (auto &p : pts) {
        float x = dot(p, r), y = dot(p, u), z = dot(p, fw);
        x0 = std::min(x0, x), x1 = std::max(x1, x);
        y0 = std::min(y0, y), y1 = std::max(y1, y);
        z0 = std::min(z0, z), z1 = std::max(z1, z);
    }
    // Casters above the ground stand toward the sun (a smaller depth).
    z0 -= CASTERS_ABOVE;
    z1 += 64.0f;
    float side = std::max(std::ceil(std::max(x1 - x0, y1 - y0) / 256.0f), 1.0f) * 256.0f;
    float texel = side / SHADOW;
    auto snap = [&](float c) { return std::floor((c - side / 2) / texel) * texel; };
    float ox = snap((x0 + x1) / 2), oy = snap((y0 + y1) / 2);
    depth = z1 - z0;
    float sx = 2.0f / side, sz = 1.0f / depth;
    // p * M: X = (p.r - ox) * sx - 1, Y = (p.u - oy) * sx - 1, Z = (p.f - z0) * sz.
    const float mm[16] = {r[0] * sx, u[0] * sx, fw[0] * sz, 0, r[1] * sx, u[1] * sx, fw[1] * sz, 0,
                          r[2] * sx, u[2] * sx, fw[2] * sz, 0, -ox * sx - 1, -oy * sx - 1, -z0 * sz, 1};
    std::memcpy(m, mm, sizeof mm);
    return true;
}

// The game's fog texture without its shadows (wc3-run's fog_only). A
// texel is the fog's black (alpha to 0xE6) and the shadows' blue-black
// (0x0C0C18, alpha 0x82 where whole) added: a shadow's alpha goes with its
// blue (130 to 24), the rest is the fog's.
void fog_only(std::vector<uint8_t> &px) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        float a = px[i + 3] - px[i] * (130.0f / 24.0f);
        a = a < 0 ? 0 : a > 255 ? 255 : a;
        px[i] = px[i + 1] = px[i + 2] = 0;
        px[i + 3] = static_cast<uint8_t>(std::lround(a));
    }
}

} // namespace

struct Gpu {
    Device *d;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain *chain = nullptr;
    ID3D11RenderTargetView *window_rtv = nullptr;
    UINT win_w = 0, win_h = 0;
    ID3D11Texture2D *back = nullptr;
    ID3D11RenderTargetView *back_rtv = nullptr;
    ID3D11ShaderResourceView *back_srv = nullptr;
    ID3D11Texture2D *depth = nullptr;
    ID3D11DepthStencilView *dsv = nullptr;
    UINT width = 0, height = 0;
    ID3D11Buffer *vring = nullptr, *iring = nullptr;
    UINT vat = VRING, iat = IRING;
    ID3D11Buffer *cu = nullptr, *cl = nullptr, *cc = nullptr, *cs = nullptr, *cs_camera = nullptr;
    // The water's reflections: the last picture with water, the casters'
    // depth from the camera (half size), the waves.
    ID3D11Texture2D *scene = nullptr;
    ID3D11ShaderResourceView *scene_srv = nullptr;
    ID3D11Texture2D *dhalf = nullptr;
    ID3D11DepthStencilView *dhalf_dsv = nullptr;
    ID3D11ShaderResourceView *dhalf_srv = nullptr;
    UINT dhalf_w = 1, dhalf_h = 1;
    ID3D11ShaderResourceView *waves = nullptr;
    ID3D11SamplerState *wsamp = nullptr;
    // The ambient occlusion (a quarter of the picture) and it blurred with
    // the contact shadows (half).
    ID3D11Texture2D *ao = nullptr, *ao_blur = nullptr;
    ID3D11RenderTargetView *ao_rtv = nullptr, *ao_blur_rtv = nullptr;
    ID3D11ShaderResourceView *ao_srv = nullptr, *ao_blur_srv = nullptr;
    UINT ao_w = 1, ao_h = 1, ao_blur_w = 1, ao_blur_h = 1;
    ID3D11Buffer *ca = nullptr;
    ID3D11VertexShader *ao_vs = nullptr;
    ID3D11PixelShader *ao_ps = nullptr, *blur_ps = nullptr;
    // The sun's shadow map.
    ID3D11Texture2D *smap = nullptr;
    ID3D11DepthStencilView *smap_dsv = nullptr;
    ID3D11ShaderResourceView *smap_srv = nullptr;
    ID3D11SamplerState *scmp = nullptr;
    ID3D11DepthStencilState *shadow_ds = nullptr;
    ID3D11RasterizerState *shadow_rs = nullptr;
    // The batch: its commands, their constants, what they use (a reference
    // each, given back once it's drawn).
    std::vector<Cmd> cmds;
    std::vector<U> us;
    std::vector<LightC> ls;
    std::vector<IUnknown *> keep;
    // How many lights the last recorded ones were (the next draw's the same,
    // not recorded again).
    UINT last_ln = 0;
    uint64_t batch = 1;
    World world;
    std::map<uint64_t, Shader> shaders;
    std::map<uint32_t, ID3D11BlendState *> blends;
    std::map<uint32_t, ID3D11DepthStencilState *> depths;
    std::map<uint32_t, ID3D11RasterizerState *> rasters;
    std::map<uint32_t, ID3D11SamplerState *> samplers;
    ID3D11ShaderResourceView *white = nullptr;
    ID3D11VertexShader *blit_vs = nullptr, *clear_vs = nullptr;
    ID3D11PixelShader *blit_ps = nullptr, *clear_ps = nullptr;
    ID3D11SamplerState *linear = nullptr;
    std::vector<uint32_t> fan;

    // What's set (each set again only when it changes).
    struct Bound {
        ID3D11VertexShader *vs;
        ID3D11PixelShader *ps;
        ID3D11InputLayout *layout;
        ID3D11BlendState *blend;
        ID3D11DepthStencilState *depth;
        ID3D11RasterizerState *raster;
        ID3D11SamplerState *smp[4];
        ID3D11ShaderResourceView *srv[4];
        D3D11_PRIMITIVE_TOPOLOGY topo;
        ID3D11Buffer *vb;
        UINT vstride, voff;
        ID3D11Buffer *ib;
        DXGI_FORMAT ifmt;
        UINT ioff;
        D3D11_VIEWPORT vp;
        UINT u, l, ln;
    } bound;

    void forget() {
        std::memset(&bound, 0, sizeof bound);
        bound.topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        bound.u = bound.l = bound.ln = ~0u;
    }

    // Kept until the batch is drawn.
    void use(Bytes &b) {
        if (b.batch != batch) {
            b.batch = batch;
            b.gpu->AddRef();
            keep.push_back(b.gpu);
        }
    }
    void use(Texture *t) {
        if (t->batch != batch) {
            t->batch = batch;
            t->view->AddRef();
            keep.push_back(t->view);
        }
    }
    // The batch drawn: the shadow map, then the picture.
    void submit();
    // The casters' depth into `dsv` (w by h), as `consts` (cbuffer S) says.
    void depth_pass(ID3D11DepthStencilView *dsv, UINT w, UINT h, ID3D11Buffer *consts);
    bool water_shader(Shader *s);
    // The occlusion's two passes (the camera's depth drawn).
    void ao_pass(const A &a);
    void issue(const Cmd &c);
    void clear_rect(const Cmd &c);
    bool shadow_shader(Shader *s);
    bool make_buffer(UINT size, UINT bind, ID3D11Buffer *&out);

    // The back buffer and depth of the game's size, set as the targets.
    bool targets(UINT w, UINT h);
    bool window_targets();
    // Bytes put in a ring: their offset (~0u: not put).
    UINT put(ID3D11Buffer *&ring, UINT &at, UINT size, const void *data, UINT ring_size, UINT bind);
    ID3D11Buffer *static_buffer(Bytes &b);
    Shader *shader(DWORD fvf, bool flat);
    ID3D11BlendState *blend(uint32_t key);
    ID3D11DepthStencilState *depth_state(uint32_t key);
    ID3D11RasterizerState *raster(uint32_t key);
    ID3D11SamplerState *sampler(uint32_t key);
    void bind_common();
};

bool Gpu::targets(UINT w, UINT h) {
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    release(back_srv);
    release(back_rtv);
    release(back);
    release(dsv);
    release(depth);
    release(scene_srv);
    release(scene);
    release(dhalf_srv);
    release(dhalf_dsv);
    release(dhalf);
    release(ao_srv);
    release(ao_rtv);
    release(ao);
    release(ao_blur_srv);
    release(ao_blur_rtv);
    release(ao_blur);
    width = w;
    height = h;
    D3D11_TEXTURE2D_DESC t = {};
    t.Width = w;
    t.Height = h;
    t.MipLevels = 1;
    t.ArraySize = 1;
    t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&t, nullptr, &back)) || FAILED(dev->CreateRenderTargetView(back, nullptr, &back_rtv)) ||
        FAILED(dev->CreateShaderResourceView(back, nullptr, &back_srv))) {
        log("d3d11: the back buffer %ux%u not made", w, h);
        return false;
    }
    t.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    t.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(dev->CreateTexture2D(&t, nullptr, &depth)) || FAILED(dev->CreateDepthStencilView(depth, nullptr, &dsv))) {
        log("d3d11: the depth buffer %ux%u not made", w, h);
        return false;
    }
    // The water's: the last picture with water (as big; 1 by 1 without
    // reflections), the casters' depth from the camera (half).
    t.Width = reflections_on ? w : 1;
    t.Height = reflections_on ? h : 1;
    t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dhalf_w = camera_depth() ? std::max(w / 2, 1u) : 1;
    dhalf_h = camera_depth() ? std::max(h / 2, 1u) : 1;
    D3D11_TEXTURE2D_DESC td = t;
    td.Width = dhalf_w;
    td.Height = dhalf_h;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dv = {};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(dev->CreateTexture2D(&t, nullptr, &scene)) || FAILED(dev->CreateShaderResourceView(scene, nullptr, &scene_srv)) ||
        FAILED(dev->CreateTexture2D(&td, nullptr, &dhalf)) || FAILED(dev->CreateDepthStencilView(dhalf, &dv, &dhalf_dsv)) ||
        FAILED(dev->CreateShaderResourceView(dhalf, &sv, &dhalf_srv))) {
        log("d3d11: the reflections' textures not made");
        return false;
    }
    ctx->ClearDepthStencilView(dhalf_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    // The occlusion's (1 by 1 without it), white: nothing taken.
    bool aon = ssao_on || contact_on;
    ao_w = aon ? std::max(w / 4, 1u) : 1, ao_h = aon ? std::max(h / 4, 1u) : 1;
    ao_blur_w = aon ? std::max(w / 2, 1u) : 1, ao_blur_h = aon ? std::max(h / 2, 1u) : 1;
    D3D11_TEXTURE2D_DESC ta = t;
    ta.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ta.Width = ao_w, ta.Height = ao_h, ta.Format = DXGI_FORMAT_R8_UNORM;
    D3D11_TEXTURE2D_DESC tb = ta;
    tb.Width = ao_blur_w, tb.Height = ao_blur_h, tb.Format = DXGI_FORMAT_R8G8_UNORM;
    if (FAILED(dev->CreateTexture2D(&ta, nullptr, &ao)) || FAILED(dev->CreateRenderTargetView(ao, nullptr, &ao_rtv)) ||
        FAILED(dev->CreateShaderResourceView(ao, nullptr, &ao_srv)) || FAILED(dev->CreateTexture2D(&tb, nullptr, &ao_blur)) ||
        FAILED(dev->CreateRenderTargetView(ao_blur, nullptr, &ao_blur_rtv)) || FAILED(dev->CreateShaderResourceView(ao_blur, nullptr, &ao_blur_srv))) {
        log("d3d11: the ambient occlusion's textures not made");
        return false;
    }
    const float white[4] = {1, 1, 1, 1};
    ctx->ClearRenderTargetView(ao_rtv, white);
    ctx->ClearRenderTargetView(ao_blur_rtv, white);
    float black[4] = {0, 0, 0, 1};
    ctx->ClearRenderTargetView(back_rtv, black);
    ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    forget();
    return true;
}

// The swap chain's buffers of the window's client size.
bool Gpu::window_targets() {
    RECT r;
    GetClientRect(d->window, &r);
    UINT w = r.right - r.left, h = r.bottom - r.top;
    if (w == 0 || h == 0) {
        return false;
    }
    if (window_rtv && w == win_w && h == win_h) {
        return true;
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    release(window_rtv);
    if (FAILED(chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0))) {
        return false;
    }
    ID3D11Texture2D *b = nullptr;
    if (FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&b)))) {
        return false;
    }
    HRESULT hr = dev->CreateRenderTargetView(b, nullptr, &window_rtv);
    b->Release();
    win_w = w;
    win_h = h;
    forget();
    return SUCCEEDED(hr);
}

bool Gpu::make_buffer(UINT size, UINT bind, ID3D11Buffer *&out) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = size;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = bind;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &out));
}

UINT Gpu::put(ID3D11Buffer *&ring, UINT &at, UINT size, const void *data, UINT ring_size, UINT bind) {
    UINT o = (at + 15) & ~15u;
    D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (o + size > ring_size) {
        o = 0;
        how = D3D11_MAP_WRITE_DISCARD;
        if (!cmds.empty()) {
            // What the batch drew from it is still to be drawn: a new ring,
            // the old kept until then.
            keep.push_back(ring);
            ring = nullptr;
            if (!make_buffer(ring_size, bind, ring)) {
                return ~0u;
            }
        }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(ring, 0, how, 0, &m))) {
        return ~0u;
    }
    std::memcpy(static_cast<uint8_t *>(m.pData) + o, data, size);
    ctx->Unmap(ring, 0);
    at = o + size;
    return o;
}

ID3D11Buffer *Gpu::static_buffer(Bytes &b) {
    if (b.gpu && !b.dirty) {
        use(b);
        return b.gpu;
    }
    if (b.gpu && b.batch == batch) {
        // Drawn in this batch as it was: a new copy.
        release(b.gpu);
        b.batch = 0;
    }
    if (!b.gpu) {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = static_cast<UINT>((b.mem.size() + 3) & ~size_t(3));
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &b.gpu))) {
            return nullptr;
        }
    }
    D3D11_BOX box = {0, 0, 0, static_cast<UINT>(b.mem.size()), 1, 1};
    ctx->UpdateSubresource(b.gpu, 0, &box, b.mem.data(), 0, 0);
    b.dirty = false;
    use(b);
    return b.gpu;
}

Shader *Gpu::shader(DWORD fvf, bool flat) {
    Shader &s = shaders[static_cast<uint64_t>(fvf) | static_cast<uint64_t>(flat) << 32];
    if (s.tried) {
        return s.vs ? &s : nullptr;
    }
    s.tried = true;
    s.fvf = fvf;
    std::string src = ffp_source(fvf, flat);
    ID3DBlob *v = compile(src, "vs", "vs_4_0");
    ID3DBlob *p = compile(src, "ps", "ps_4_0");
    if (v && p) {
        dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &s.vs);
        dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &s.ps);
        Layout l = Layout::of(fvf);
        D3D11_INPUT_ELEMENT_DESC e[12];
        UINT n = 0;
        e[n++] = {"POSITION", 0, l.rhw ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
        if (l.normal >= 0 && !l.rhw) {
            e[n++] = {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, static_cast<UINT>(l.normal), D3D11_INPUT_PER_VERTEX_DATA, 0};
        }
        if (l.diffuse >= 0) {
            e[n++] = {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, static_cast<UINT>(l.diffuse), D3D11_INPUT_PER_VERTEX_DATA, 0};
        }
        if (l.specular >= 0) {
            e[n++] = {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, static_cast<UINT>(l.specular), D3D11_INPUT_PER_VERTEX_DATA, 0};
        }
        static const DXGI_FORMAT formats[5] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT,
                                               DXGI_FORMAT_R32G32B32A32_FLOAT};
        for (UINT i = 0; i < l.sets; i++) {
            e[n++] = {"TEXCOORD", i, formats[l.tex_n[i]], 0, l.tex_at[i], D3D11_INPUT_PER_VERTEX_DATA, 0};
        }
        dev->CreateInputLayout(e, n, v->GetBufferPointer(), v->GetBufferSize(), &s.layout);
    }
    if (v) {
        v->Release();
    }
    if (p) {
        p->Release();
    }
    if (!s.vs || !s.ps || !s.layout) {
        log("d3d11: no shader for the vertex format 0x%lx", static_cast<unsigned long>(fvf));
        release(s.vs);
        release(s.ps);
        release(s.layout);
        return nullptr;
    }
    return &s;
}

// enable 1 | src 4 << 1 | dst 4 << 5 | op 3 << 9 | mask 4 << 12
ID3D11BlendState *Gpu::blend(uint32_t key) {
    auto &b = blends[key];
    if (b) {
        return b;
    }
    UINT src = key >> 1 & 15, dst = key >> 5 & 15, op = key >> 9 & 7;
    auto factor = [](UINT x) { return static_cast<D3D11_BLEND>(x >= 1 && x <= 11 ? x : 2); };
    // Direct3D 11's alpha takes no colours.
    auto alpha = [](D3D11_BLEND x) {
        switch (x) {
        case D3D11_BLEND_SRC_COLOR:
            return D3D11_BLEND_SRC_ALPHA;
        case D3D11_BLEND_INV_SRC_COLOR:
            return D3D11_BLEND_INV_SRC_ALPHA;
        case D3D11_BLEND_DEST_COLOR:
            return D3D11_BLEND_DEST_ALPHA;
        case D3D11_BLEND_INV_DEST_COLOR:
            return D3D11_BLEND_INV_DEST_ALPHA;
        default:
            return x;
        }
    };
    D3D11_BLEND s = factor(src), t = factor(dst);
    if (src == D3DBLEND_BOTHSRCALPHA) {
        s = D3D11_BLEND_SRC_ALPHA, t = D3D11_BLEND_INV_SRC_ALPHA;
    } else if (src == D3DBLEND_BOTHINVSRCALPHA) {
        s = D3D11_BLEND_INV_SRC_ALPHA, t = D3D11_BLEND_SRC_ALPHA;
    }
    D3D11_BLEND_OP o = op >= 1 && op <= 5 ? static_cast<D3D11_BLEND_OP>(op) : D3D11_BLEND_OP_ADD;
    if (o == D3D11_BLEND_OP_MIN || o == D3D11_BLEND_OP_MAX) {
        s = t = D3D11_BLEND_ONE;
    }
    D3D11_BLEND_DESC bd = {};
    auto &r = bd.RenderTarget[0];
    r.BlendEnable = key & 1;
    r.SrcBlend = s;
    r.DestBlend = t;
    r.BlendOp = o;
    r.SrcBlendAlpha = alpha(s);
    r.DestBlendAlpha = alpha(t);
    r.BlendOpAlpha = o;
    r.RenderTargetWriteMask = static_cast<UINT8>(key >> 12 & 15);
    dev->CreateBlendState(&bd, &b);
    return b;
}

// enable 1 | func 4 << 1 | write 1 << 5
ID3D11DepthStencilState *Gpu::depth_state(uint32_t key) {
    auto &s = depths[key];
    if (s) {
        return s;
    }
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = key & 1;
    dd.DepthWriteMask = key >> 5 & 1 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    UINT fn = key >> 1 & 15;
    dd.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(fn >= 1 && fn <= 8 ? fn : 8);
    dev->CreateDepthStencilState(&dd, &s);
    return s;
}

// cull 2 | wire 1 << 2 | bias 5 << 3
ID3D11RasterizerState *Gpu::raster(uint32_t key) {
    auto &s = rasters[key];
    if (s) {
        return s;
    }
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = key >> 2 & 1 ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    // D3DCULL_CW culls the clockwise (Direct3D 11's front, clockwise by
    // default), D3DCULL_CCW the counter-clockwise.
    UINT cull = key & 3;
    rd.CullMode = cull == 2 ? D3D11_CULL_FRONT : cull == 3 ? D3D11_CULL_BACK : D3D11_CULL_NONE;
    rd.DepthBias = -static_cast<INT>(key >> 3 & 31);
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    dev->CreateRasterizerState(&rd, &s);
    return s;
}

// mag 3 | min 3 << 3 | mip 2 << 6 | u 3 << 8 | v 3 << 11
ID3D11SamplerState *Gpu::sampler(uint32_t key) {
    auto &s = samplers[key];
    if (s) {
        return s;
    }
    UINT mag = key & 7, min = key >> 3 & 7, mip = key >> 6 & 3;
    D3D11_SAMPLER_DESC sd = {};
    // Linear both ways: anisotropic, 16 times (as wc3-run).
    if (mag >= 2 && min >= 2) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 16;
    } else {
        sd.Filter = static_cast<D3D11_FILTER>((min >= 2 ? 0x10 : 0) | (mag >= 2 ? 0x4 : 0) | (mip >= 2 ? 0x1 : 0));
        sd.MaxAnisotropy = 1;
    }
    auto address = [](UINT a) {
        return a == 2 ? D3D11_TEXTURE_ADDRESS_MIRROR : a == 3 || a == 4 ? D3D11_TEXTURE_ADDRESS_CLAMP : a == 5 ? D3D11_TEXTURE_ADDRESS_MIRROR_ONCE
                                                                                                    : D3D11_TEXTURE_ADDRESS_WRAP;
    };
    sd.AddressU = address(key >> 8 & 7);
    sd.AddressV = address(key >> 11 & 7);
    sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = mip == 0 ? 0 : FLT_MAX;
    dev->CreateSamplerState(&sd, &s);
    return s;
}

// The shadow pass's shaders of a vertex format (its transformed ones).
bool Gpu::shadow_shader(Shader *s) {
    if (s->stried) {
        return s->svs != nullptr;
    }
    s->stried = true;
    std::string src = ffp_source(s->fvf, false);
    ID3DBlob *v = compile(src, "vs_shadow", "vs_4_0");
    ID3DBlob *p = compile(src, "ps_shadow", "ps_4_0");
    if (v && p) {
        dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &s->svs);
        dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &s->sps);
    }
    if (v) {
        v->Release();
    }
    if (p) {
        p->Release();
    }
    if (!s->svs || !s->sps) {
        release(s->svs);
        release(s->sps);
        return false;
    }
    return true;
}

// The water's pixel shader of a vertex format.
bool Gpu::water_shader(Shader *s) {
    if (s->wtried) {
        return s->wps != nullptr;
    }
    s->wtried = true;
    ID3DBlob *p = compile(ffp_source(s->fvf, false), "ps_water", "ps_4_0");
    if (p) {
        dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &s->wps);
        p->Release();
    }
    return s->wps != nullptr;
}

void Gpu::bind_common() {
    ID3D11Buffer *b[3] = {cu, cl, cs};
    ctx->VSSetConstantBuffers(0, 3, b);
    ctx->PSSetConstantBuffers(0, 3, b);
    ctx->OMSetRenderTargets(1, &back_rtv, dsv);
    D3D11_RECT r = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    ctx->RSSetScissorRects(1, &r);
    ID3D11ShaderResourceView *srv[5] = {smap_srv, scene_srv, dhalf_srv, waves, ao_blur_srv};
    ctx->PSSetShaderResources(4, 5, srv);
    ID3D11SamplerState *smp[5] = {scmp, linear, linear, wsamp, linear};
    ctx->PSSetSamplers(4, 5, smp);
}

Gpu *gpu_create(Device *d, ID3D11Device *dev, ID3D11DeviceContext *ctx) {
    Gpu *g = new Gpu();
    g->d = d;
    g->dev = dev;
    g->ctx = ctx;
    g->forget();
    IDXGIDevice *xd = nullptr;
    IDXGIAdapter *xa = nullptr;
    IDXGIFactory *xf = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&xd))) && SUCCEEDED(xd->GetAdapter(&xa)) &&
        SUCCEEDED(xa->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&xf)))) {
        DXGI_SWAP_CHAIN_DESC sd = {};
        sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 1;
        sd.OutputWindow = d->window;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (FAILED(xf->CreateSwapChain(dev, &sd, &g->chain))) {
            log("d3d11: no swap chain on the window");
        }
        xf->MakeWindowAssociation(d->window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    }
    release(xf);
    release(xa);
    release(xd);
    if (!g->chain || !g->targets(d->width, d->height)) {
        gpu_destroy(g);
        return nullptr;
    }
    auto buffer = [&](UINT size, UINT bind, ID3D11Buffer *&out) { return g->make_buffer(size, bind, out); };
    bool ok = buffer(VRING, D3D11_BIND_VERTEX_BUFFER, g->vring) && buffer(IRING, D3D11_BIND_INDEX_BUFFER, g->iring) &&
              buffer(sizeof(U), D3D11_BIND_CONSTANT_BUFFER, g->cu) && buffer(sizeof(LightC) * 8, D3D11_BIND_CONSTANT_BUFFER, g->cl) &&
              buffer(32, D3D11_BIND_CONSTANT_BUFFER, g->cc) && buffer(sizeof(S), D3D11_BIND_CONSTANT_BUFFER, g->cs) &&
              buffer(sizeof(S), D3D11_BIND_CONSTANT_BUFFER, g->cs_camera) && buffer(sizeof(A), D3D11_BIND_CONSTANT_BUFFER, g->ca);
    {
        ID3DBlob *v = compile(AO_HLSL, "vs", "vs_4_0"), *a = compile(AO_HLSL, "fs_ao", "ps_4_0"), *b = compile(AO_HLSL, "fs_blur", "ps_4_0");
        ok = ok && v && a && b && SUCCEEDED(dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g->ao_vs)) &&
             SUCCEEDED(dev->CreatePixelShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &g->ao_ps)) &&
             SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g->blur_ps));
        for (ID3DBlob *x : {v, a, b}) {
            if (x) {
                x->Release();
            }
        }
    }
    // The waves (their mipmaps), repeated.
    {
        std::vector<std::vector<uint8_t>> lv = waves_levels();
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = t.Height = WAVES;
        t.MipLevels = static_cast<UINT>(lv.size());
        t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_IMMUTABLE;
        t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<D3D11_SUBRESOURCE_DATA> init;
        UINT side = WAVES;
        for (auto &l : lv) {
            init.push_back({l.data(), side * 4, 0});
            side = side > 1 ? side / 2 : 1;
        }
        ID3D11Texture2D *wt = nullptr;
        ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, init.data(), &wt)) && SUCCEEDED(dev->CreateShaderResourceView(wt, nullptr, &g->waves));
        release(wt);
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 8;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = FLT_MAX;
        ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g->wsamp));
    }
    // The sun's shadow map (1 by 1 without our shadows: bound all the same).
    {
        D3D11_TEXTURE2D_DESC t = {};
        t.Width = t.Height = shadows_on ? SHADOW : 1;
        t.MipLevels = t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R32_TYPELESS;
        t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_DEFAULT;
        t.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {};
        dv.Format = DXGI_FORMAT_D32_FLOAT;
        dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = DXGI_FORMAT_R32_FLOAT;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &g->smap)) && SUCCEEDED(dev->CreateDepthStencilView(g->smap, &dv, &g->smap_dsv)) &&
             SUCCEEDED(dev->CreateShaderResourceView(g->smap, &sv, &g->smap_srv));
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        sd.MaxLOD = FLT_MAX;
        ok = ok && SUCCEEDED(dev->CreateSamplerState(&sd, &g->scmp));
        // Depth only, both faces, biased by its slope.
        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&dd, &g->shadow_ds));
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.SlopeScaledDepthBias = 1.5f;
        rd.DepthClipEnable = TRUE;
        ok = ok && SUCCEEDED(dev->CreateRasterizerState(&rd, &g->shadow_rs));
        if (ok) {
            g->ctx->ClearDepthStencilView(g->smap_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        }
    }
    ID3DBlob *bv = compile(BLIT, "vs", "vs_4_0"), *bp = compile(BLIT, "ps", "ps_4_0");
    ID3DBlob *cv = compile(CLEAR, "vs", "vs_4_0"), *cp = compile(CLEAR, "ps", "ps_4_0");
    ok = ok && bv && bp && cv && cp;
    if (ok) {
        dev->CreateVertexShader(bv->GetBufferPointer(), bv->GetBufferSize(), nullptr, &g->blit_vs);
        dev->CreatePixelShader(bp->GetBufferPointer(), bp->GetBufferSize(), nullptr, &g->blit_ps);
        dev->CreateVertexShader(cv->GetBufferPointer(), cv->GetBufferSize(), nullptr, &g->clear_vs);
        dev->CreatePixelShader(cp->GetBufferPointer(), cp->GetBufferSize(), nullptr, &g->clear_ps);
    }
    for (ID3DBlob *b : {bv, bp, cv, cp}) {
        if (b) {
            b->Release();
        }
    }
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = FLT_MAX;
    dev->CreateSamplerState(&sd, &g->linear);
    // A white texel: a stage without a texture.
    D3D11_TEXTURE2D_DESC t = {};
    t.Width = t.Height = 1;
    t.MipLevels = t.ArraySize = 1;
    t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_IMMUTABLE;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    uint32_t px = 0xFFFFFFFF;
    D3D11_SUBRESOURCE_DATA init = {&px, 4, 4};
    ID3D11Texture2D *wt = nullptr;
    if (SUCCEEDED(dev->CreateTexture2D(&t, &init, &wt))) {
        dev->CreateShaderResourceView(wt, nullptr, &g->white);
        wt->Release();
    }
    if (!ok || !g->white || !g->blit_vs || !g->clear_ps) {
        log("d3d11: the device's objects not made");
        gpu_destroy(g);
        return nullptr;
    }
    g->bind_common();
    return g;
}

void gpu_destroy(Gpu *g) {
    if (!g) {
        return;
    }
    if (g->ctx) {
        g->ctx->ClearState();
    }
    for (IUnknown *k : g->keep) {
        k->Release();
    }
    for (auto &s : g->shaders) {
        release(s.second.vs);
        release(s.second.ps);
        release(s.second.layout);
        release(s.second.svs);
        release(s.second.sps);
        release(s.second.wps);
    }
    for (auto &b : g->blends) {
        release(b.second);
    }
    for (auto &b : g->depths) {
        release(b.second);
    }
    for (auto &b : g->rasters) {
        release(b.second);
    }
    for (auto &b : g->samplers) {
        release(b.second);
    }
    release(g->white);
    release(g->blit_vs);
    release(g->blit_ps);
    release(g->clear_vs);
    release(g->clear_ps);
    release(g->linear);
    release(g->cu);
    release(g->cl);
    release(g->cc);
    release(g->cs);
    release(g->cs_camera);
    release(g->scene_srv);
    release(g->scene);
    release(g->dhalf_srv);
    release(g->dhalf_dsv);
    release(g->dhalf);
    release(g->waves);
    release(g->wsamp);
    release(g->ao_srv);
    release(g->ao_rtv);
    release(g->ao);
    release(g->ao_blur_srv);
    release(g->ao_blur_rtv);
    release(g->ao_blur);
    release(g->ca);
    release(g->ao_vs);
    release(g->ao_ps);
    release(g->blur_ps);
    release(g->smap_srv);
    release(g->smap_dsv);
    release(g->smap);
    release(g->scmp);
    release(g->shadow_ds);
    release(g->shadow_rs);
    release(g->vring);
    release(g->iring);
    release(g->back_srv);
    release(g->back_rtv);
    release(g->back);
    release(g->dsv);
    release(g->depth);
    release(g->window_rtv);
    release(g->chain);
    delete g;
}

ID3D11ShaderResourceView *gpu_texture(Gpu *g, Texture *t) {
    if (t->view && !t->dirty) {
        g->use(t);
        return t->view;
    }
    if (t->gpu && t->batch == g->batch) {
        // Drawn in this batch as it was: a new copy.
        release(t->view);
        release(t->gpu);
        t->batch = 0;
    }
    const Level &l0 = t->levels[0];
    DXGI_FORMAT f = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (l0.w % 4 == 0 && l0.h % 4 == 0) {
        if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '1'))) {
            f = DXGI_FORMAT_BC1_UNORM;
        } else if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '3'))) {
            f = DXGI_FORMAT_BC2_UNORM;
        } else if (t->fmt == static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '5'))) {
            f = DXGI_FORMAT_BC3_UNORM;
        }
    }
    if (!t->gpu || t->gpu_format != f) {
        release(t->view);
        release(t->gpu);
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = l0.w;
        td.Height = l0.h;
        td.MipLevels = static_cast<UINT>(t->levels.size());
        td.ArraySize = 1;
        td.Format = f;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g->dev->CreateTexture2D(&td, nullptr, &t->gpu)) || FAILED(g->dev->CreateShaderResourceView(t->gpu, nullptr, &t->view))) {
            log("d3d11: a texture %ux%u (format 0x%x) not made", l0.w, l0.h, static_cast<unsigned>(t->fmt));
            release(t->gpu);
            t->dirty = false;
            return nullptr;
        }
        t->gpu_format = f;
    }
    for (UINT i = 0; i < t->levels.size(); i++) {
        const Level &l = t->levels[i];
        if (f == DXGI_FORMAT_B8G8R8A8_UNORM) {
            std::vector<uint8_t> px = to_bgra(t->fmt, l.w, l.h, l.pitch, l.mem.data());
            if (t->fog && shadows_on) {
                fog_only(px);
            }
            g->ctx->UpdateSubresource(t->gpu, i, nullptr, px.data(), l.w * 4, 0);
        } else {
            g->ctx->UpdateSubresource(t->gpu, i, nullptr, l.mem.data(), l.pitch, 0);
        }
    }
    t->dirty = false;
    g->use(t);
    return t->view;
}

void set_reflections(bool on) {
    reflections_on = on;
}

void set_ao(bool ssao, bool contact, float length) {
    ssao_on = ssao;
    contact_on = contact;
    contact_length = length < 8 ? 8 : length > 64 ? 64 : length;
}

void set_shadows(bool on, float s) {
    shadows_on = on;
    strength = s < 0 ? 0 : s > 1 ? 1 : s;
}

bool shadows() {
    return shadows_on;
}

bool shadows_fall(float out[3]) {
    if (!shadows_on || !last_sun_set) {
        return false;
    }
    std::memcpy(out, last_sun, sizeof last_sun);
    return true;
}

void Device::draw(D3DPRIMITIVETYPE type, UINT count, const Source &src) {
    Gpu *g = gpu;
    if (!g) {
        return;
    }
    UINT n;
    D3D11_PRIMITIVE_TOPOLOGY topo;
    bool fan = false;
    switch (type) {
    case D3DPT_POINTLIST:
        n = count, topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
        break;
    case D3DPT_LINELIST:
        n = 2 * count, topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
        break;
    case D3DPT_LINESTRIP:
        n = count + 1, topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
        break;
    case D3DPT_TRIANGLESTRIP:
        n = count + 2, topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        break;
    case D3DPT_TRIANGLEFAN:
        n = count + 2, topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, fan = true;
        break;
    default:
        n = 3 * count, topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
    if (count == 0) {
        return;
    }
    Layout l = Layout::of(fvf);
    bool up = src.kind == Source::UP || src.kind == Source::INDEXED_UP;
    UINT stride = up ? src.stride : stream_stride ? stream_stride : l.stride;
    if (stride == 0) {
        return;
    }

    // The vertices and indices.
    ID3D11Buffer *vb = nullptr, *ib = nullptr;
    UINT voff = 0, ioff = 0, first = 0, cnt = n;
    INT base = 0;
    DXGI_FORMAT ifmt = DXGI_FORMAT_R16_UINT;
    bool indexed = false;
    g->fan.clear();
    auto fan_list = [&](auto index) {
        for (UINT i = 1; i + 1 < n; i++) {
            g->fan.push_back(index(0));
            g->fan.push_back(index(i));
            g->fan.push_back(index(i + 1));
        }
    };
    auto read_index = [](const uint8_t *at, bool wide, UINT i) -> uint32_t {
        if (wide) {
            uint32_t v;
            std::memcpy(&v, at + 4 * i, 4);
            return v;
        }
        return static_cast<uint32_t>(at[2 * i] | at[2 * i + 1] << 8);
    };
    // The draw's place in the world (as wc3-run's snap): the world's camera
    // (perspective, most of the picture), lit, its world matrix the identity
    // (the ground; what's skinned on the CPU).
    bool lit = rs[D3DRS_LIGHTING] != 0 && !l.rhw;
    bool in_world = !l.rhw && projection._34 != 0 && (height == 0 || 2 * viewport.Height >= height);
    static const D3DMATRIX IDENTITY = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};
    bool identity = std::memcmp(&world, &IDENTITY, sizeof world) == 0;
    // The game's fog of war (16x16 textures over the ground, its shadows in
    // them too): copied without the shadows when we make our own.
    bool fog = false;
    if (shadows_on && in_world && identity && fvf == 0x112 && textures[0]) {
        Texture *t = static_cast<Texture *>(textures[0]);
        if (t->fmt == D3DFMT_A8R8G8B8 && t->levels[0].w == 16 && t->levels[0].h == 16) {
            fog = true;
            if (!t->fog) {
                t->fog = true;
                t->dirty = true;
            }
        }
    }
    // The lights on (8 at most): the sun the first directional one.
    const D3DLIGHT8 *on[8];
    UINT ln = 0;
    const D3DLIGHT8 *sun = nullptr;
    for (auto &e : lights) {
        if (e.second.on && ln < 8) {
            on[ln++] = &e.second.light;
            if (!sun && e.second.light.Type == D3DLIGHT_DIRECTIONAL) {
                sun = &e.second.light;
            }
        }
    }
    World &w = g->world;
    if (in_world) {
        if (!w.camera_set) {
            mul(view, projection, w.camera);
            w.camera_set = true;
        }
        if (lit && !w.sun_set && sun) {
            w.sun[0] = sun->Direction.x, w.sun[1] = sun->Direction.y, w.sun[2] = sun->Direction.z;
            w.sun_set = true;
            std::memcpy(last_sun, w.sun, sizeof last_sun);
            last_sun_set = true;
        }
    }
    bool ground = shadows_on && in_world && lit && identity && !fog;
    // The ground's bounds grown by its vertices (their positions first).
    auto grow = [&](const uint8_t *data, UINT bytes) {
        if (!ground || stride < 12) {
            return;
        }
        float lo[3], hi[3];
        for (int k = 0; k < 3; k++) {
            lo[k] = w.ground ? w.lo[k] : FLT_MAX;
            hi[k] = w.ground ? w.hi[k] : -FLT_MAX;
        }
        for (UINT o = 0; o + stride <= bytes; o += stride) {
            float p[3];
            std::memcpy(p, data + o, 12);
            for (int k = 0; k < 3; k++) {
                if (std::isfinite(p[k])) {
                    lo[k] = std::min(lo[k], p[k]);
                    hi[k] = std::max(hi[k], p[k]);
                }
            }
        }
        if (lo[0] <= hi[0]) {
            std::memcpy(w.lo, lo, sizeof lo);
            std::memcpy(w.hi, hi, sizeof hi);
            w.ground = true;
        }
    };
    auto vertices = [&](const uint8_t *data, UINT bytes) {
        grow(data, bytes);
        voff = g->put(g->vring, g->vat, bytes, data, VRING, D3D11_BIND_VERTEX_BUFFER);
        vb = voff == ~0u ? nullptr : g->vring;
    };
    auto put_indices = [&](UINT bytes, const void *data) {
        ioff = g->put(g->iring, g->iat, bytes, data, IRING, D3D11_BIND_INDEX_BUFFER);
        ib = ioff == ~0u ? nullptr : g->iring;
    };
    if (src.kind == Source::STREAM || src.kind == Source::INDEXED) {
        if (!stream) {
            return;
        }
    }
    switch (src.kind) {
    case Source::STREAM: {
        Bytes &b = stream->b;
        if (!b.dynamic()) {
            vb = g->static_buffer(b);
            first = src.start;
        } else {
            size_t from = static_cast<size_t>(src.start) * stride, bytes = static_cast<size_t>(n) * stride;
            if (from + bytes > b.mem.size() || bytes > VRING) {
                return;
            }
            vertices(b.mem.data() + from, static_cast<UINT>(bytes));
        }
        if (fan) {
            UINT f0 = first;
            fan_list([&](UINT k) { return f0 + k; });
        }
        break;
    }
    case Source::INDEXED: {
        if (!indices) {
            return;
        }
        Bytes &b = stream->b;
        Bytes &ix = indices->b;
        bool wide = indices->wide();
        UINT isz = wide ? 4 : 2;
        if (static_cast<size_t>(src.start + n) * isz > ix.mem.size()) {
            return;
        }
        if (!b.dynamic()) {
            vb = g->static_buffer(b);
            base = static_cast<INT>(base_vertex);
        } else {
            size_t from = static_cast<size_t>(base_vertex + src.min) * stride, bytes = static_cast<size_t>(src.num) * stride;
            if (from >= b.mem.size() || bytes > VRING) {
                return;
            }
            if (from + bytes > b.mem.size()) {
                bytes = b.mem.size() - from;
            }
            vertices(b.mem.data() + from, static_cast<UINT>(bytes));
            base = -static_cast<INT>(src.min);
        }
        indexed = true;
        if (fan) {
            const uint8_t *at = ix.mem.data();
            UINT s0 = src.start;
            fan_list([&](UINT k) { return read_index(at, wide, s0 + k); });
        } else if (!ix.dynamic()) {
            ib = g->static_buffer(ix);
            ifmt = wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
            first = src.start;
        } else {
            put_indices(n * isz, ix.mem.data() + src.start * isz);
            ifmt = wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
        }
        break;
    }
    case Source::UP: {
        size_t bytes = static_cast<size_t>(n) * stride;
        if (bytes > VRING) {
            return;
        }
        vertices(static_cast<const uint8_t *>(src.data), static_cast<UINT>(bytes));
        if (fan) {
            fan_list([](UINT k) { return k; });
        }
        break;
    }
    case Source::INDEXED_UP: {
        size_t bytes = static_cast<size_t>(src.num) * stride;
        if (bytes > VRING) {
            return;
        }
        vertices(static_cast<const uint8_t *>(src.data) + static_cast<size_t>(src.min) * stride, static_cast<UINT>(bytes));
        base = -static_cast<INT>(src.min);
        indexed = true;
        const uint8_t *at = static_cast<const uint8_t *>(src.indices);
        if (fan) {
            fan_list([&](UINT k) { return read_index(at, src.wide, k); });
        } else {
            UINT isz = src.wide ? 4 : 2;
            put_indices(n * isz, at);
            ifmt = src.wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
        }
        break;
    }
    }
    if (!vb) {
        return;
    }
    if (fan) {
        if (g->fan.empty()) {
            return;
        }
        put_indices(static_cast<UINT>(g->fan.size() * 4), g->fan.data());
        ifmt = DXGI_FORMAT_R32_UINT;
        cnt = static_cast<UINT>(g->fan.size());
        indexed = true;
        // The list's indices say the vertices themselves.
        first = 0;
    }
    if (indexed && !ib) {
        return;
    }

    // The viewport, inside the back buffer.
    D3D11_VIEWPORT vp;
    float x0 = static_cast<float>(viewport.X), y0 = static_cast<float>(viewport.Y);
    float x1 = x0 + viewport.Width, y1 = y0 + viewport.Height;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > g->width ? g->width : x1, y1 = y1 > g->height ? g->height : y1;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    vp.TopLeftX = x0, vp.TopLeftY = y0, vp.Width = x1 - x0, vp.Height = y1 - y0;
    vp.MinDepth = viewport.MinZ < 0 ? 0 : viewport.MinZ > 1 ? 1 : viewport.MinZ;
    vp.MaxDepth = viewport.MaxZ < 0 ? 0 : viewport.MaxZ > 1 ? 1 : viewport.MaxZ;
    if (vp.MinDepth > vp.MaxDepth) {
        float t = vp.MinDepth;
        vp.MinDepth = vp.MaxDepth, vp.MaxDepth = t;
    }

    // The constants (as wc3-run's `snap`).
    U u = {};
    D3DMATRIX wv;
    mul(world, view, &wv.m[0][0]);
    mul(wv, projection, u.wvp);
    std::memcpy(u.wv, &wv, 64);
    for (int s = 0; s < 4; s++) {
        std::memcpy(u.tex[s], &tex[s], 64);
    }
    u.viewport[0] = static_cast<float>(viewport.X), u.viewport[1] = static_cast<float>(viewport.Y);
    u.viewport[2] = static_cast<float>(viewport.Width ? viewport.Width : 1);
    u.viewport[3] = static_cast<float>(viewport.Height ? viewport.Height : 1);
    std::memcpy(u.mat, &material, 64);
    color(rs[D3DRS_AMBIENT], u.ambient);
    color(rs[D3DRS_FOGCOLOR], u.fog_color);
    u.fog[0] = f(rs[D3DRS_FOGSTART]), u.fog[1] = f(rs[D3DRS_FOGEND]), u.fog[2] = f(rs[D3DRS_FOGDENSITY]), u.fog[3] = material.Power;
    color(rs[D3DRS_TEXTUREFACTOR], u.tfactor);
    ID3D11ShaderResourceView *srv[4];
    ID3D11SamplerState *smp[4];
    for (int s = 0; s < 4; s++) {
        u.sa[s][0] = 1, u.sa[s][1] = 2, u.sa[s][2] = 1, u.sa[s][3] = 1;
        u.sb[s][0] = 2, u.sb[s][1] = 1;
        srv[s] = g->white;
        smp[s] = nullptr;
    }
    for (int s = 0; s < 4; s++) {
        const DWORD *t = tss[s];
        ID3D11ShaderResourceView *v = textures[s] ? gpu_texture(g, static_cast<Texture *>(textures[s])) : nullptr;
        bool has = v != nullptr;
        srv[s] = has ? v : g->white;
        u.sa[s][0] = t[1], u.sa[s][1] = t[2], u.sa[s][2] = t[3], u.sa[s][3] = t[4];
        u.sb[s][0] = t[5], u.sb[s][1] = t[6], u.sb[s][2] = t[11];
        u.sb[s][3] = (has ? 1u : 0u) | (t[24] & 0xFF) << 8 | (t[24] & 0x100) << 8;
        u.sc[s][0] = t[26], u.sc[s][1] = t[27];
        smp[s] = g->sampler((t[16] & 7) | (t[17] & 7) << 3 | (t[18] & 3) << 6 | (t[13] & 7) << 8 | (t[14] & 7) << 11);
        if (t[1] == D3DTOP_DISABLE) {
            break;
        }
    }
    for (int s = 0; s < 4; s++) {
        if (!smp[s]) {
            smp[s] = g->sampler(1 | 1 << 3 | 1 << 8 | 1 << 11);
        }
    }
    DWORD mode = rs[D3DRS_FOGTABLEMODE] ? rs[D3DRS_FOGTABLEMODE] : l.rhw ? 0 : rs[D3DRS_FOGVERTEXMODE];
    uint32_t fog_mode = mode >= 1 && mode <= 3 ? mode : 0;
    LightC lc[8];
    if (!lit) {
        ln = 0;
    }
    if (lit) {
        for (UINT k = 0; k < ln; k++) {
            const D3DLIGHT8 &x = *on[k];
            LightC &c = lc[k];
            std::memcpy(c.d, &x.Diffuse, 16);
            std::memcpy(c.s, &x.Specular, 16);
            std::memcpy(c.a, &x.Ambient, 16);
            const float pos[3] = {x.Position.x, x.Position.y, x.Position.z}, dir[3] = {x.Direction.x, x.Direction.y, x.Direction.z};
            float dv[3];
            for (int j = 0; j < 3; j++) {
                c.p[j] = pos[0] * view.m[0][j] + pos[1] * view.m[1][j] + pos[2] * view.m[2][j] + view.m[3][j];
                dv[j] = dir[0] * view.m[0][j] + dir[1] * view.m[1][j] + dir[2] * view.m[2][j];
            }
            float len = std::sqrt(dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]);
            for (int j = 0; j < 3; j++) {
                c.dir[j] = len > 0 ? dv[j] / len : dv[j];
            }
            c.p[3] = static_cast<float>(x.Type);
            c.dir[3] = x.Range;
            c.att[0] = x.Attenuation0, c.att[1] = x.Attenuation1, c.att[2] = x.Attenuation2, c.att[3] = x.Falloff;
            c.spot[0] = std::cos(x.Theta / 2), c.spot[1] = std::cos(x.Phi / 2), c.spot[2] = c.spot[3] = 0;
        }
    }
    u.flags[0] = (lit ? 1u : 0u) | (rs[D3DRS_FOGENABLE] ? 2u : 0u) | (rs[D3DRS_SPECULARENABLE] ? 4u : 0u) | (rs[D3DRS_NORMALIZENORMALS] ? 8u : 0u) |
                 (rs[D3DRS_LOCALVIEWER] ? 16u : 0u) | (rs[D3DRS_ALPHATESTENABLE] ? 32u : 0u);
    u.flags[1] = (rs[D3DRS_ALPHAFUNC] & 0xFF) | (rs[D3DRS_ALPHAREF] & 0xFF) << 8;
    u.flags[2] = fog_mode | (rs[D3DRS_RANGEFOGENABLE] ? 256u : 0u);
    u.flags[3] = lit ? ln : 0;
    auto source = [&](DWORD s) -> uint32_t {
        bool has = s == 1 ? l.diffuse >= 0 : s == 2 ? l.specular >= 0 : false;
        return rs[D3DRS_COLORVERTEX] && has ? s : 0;
    };
    u.src[0] = source(rs[D3DRS_DIFFUSEMATERIALSOURCE]);
    u.src[1] = source(rs[D3DRS_SPECULARMATERIALSOURCE]);
    u.src[2] = source(rs[D3DRS_AMBIENTMATERIALSOURCE]);
    u.src[3] = source(rs[D3DRS_EMISSIVEMATERIALSOURCE]);
    std::memcpy(u.world, &world, 64);
    bool zon = rs[D3DRS_ZENABLE] != 0;
    bool zwrite = zon && rs[D3DRS_ZWRITEENABLE];
    // The game's water: reflections over it, blended as the game's water
    // is (its alpha over what's there), no depth written.
    bool water = reflections_on && in_world && stage() == STAGE_WATER && !zwrite && rs[D3DRS_ALPHABLENDENABLE] &&
                 rs[D3DRS_SRCBLEND] == D3DBLEND_SRCALPHA && rs[D3DRS_DESTBLEND] == D3DBLEND_INVSRCALPHA;
    // ex: receives the sun's shadow (1), blended (2), the water's
    // reflections (4); the time in ms (its ripples); the projection's _33
    // and _43 (the depth buffer's values to distances).
    // Ambient occlusion on the world's opaque things: the ground, doodads,
    // units, destructibles, buildings.
    uint32_t st = (ssao_on || contact_on) && in_world && lit && zwrite ? stage() : STAGE_NONE;
    bool ao = st == STAGE_GROUND || st == STAGE_DOODADS || st == STAGE_UNITS || st == STAGE_DESTRUCTIBLES || st == STAGE_BUILDINGS;
    u.ex[0] = (in_world && lit ? 1u : 0u) | (rs[D3DRS_ALPHABLENDENABLE] ? 2u : 0u) | (water ? 4u : 0u) | (ao ? 8u : 0u);
    if (water) {
        static DWORD start = GetTickCount();
        u.ex[1] = GetTickCount() - start;
        std::memcpy(&u.ex[2], &projection._33, 4);
        std::memcpy(&u.ex[3], &projection._43, 4);
    }

    Shader *sh = g->shader(fvf, rs[D3DRS_SHADEMODE] == D3DSHADE_FLAT);
    if (!sh || (water && !g->water_shader(sh))) {
        return;
    }
    DWORD bop = rs[D3DRS_BLENDOP] ? rs[D3DRS_BLENDOP] : 1;
    ID3D11BlendState *bs = g->blend((rs[D3DRS_ALPHABLENDENABLE] ? 1u : 0u) | (rs[D3DRS_SRCBLEND] & 15) << 1 | (rs[D3DRS_DESTBLEND] & 15) << 5 |
                                    (bop & 7) << 9 | (rs[D3DRS_COLORWRITEENABLE] & 15) << 12);
    ID3D11DepthStencilState *ds = g->depth_state((zon ? 1u : 0u) | (rs[D3DRS_ZFUNC] & 15) << 1 | (zon && rs[D3DRS_ZWRITEENABLE] ? 1u << 5 : 0u));
    DWORD bias = rs[D3DRS_ZBIAS] > 16 ? 16 : rs[D3DRS_ZBIAS];
    ID3D11RasterizerState *rsx = g->raster((rs[D3DRS_CULLMODE] & 3) | (rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? 4u : 0u) | (bias & 31) << 3);


    // Recorded.
    Cmd c = {};
    c.indexed = indexed;
    c.sh = sh;
    c.bs = bs;
    c.ds = ds;
    c.rsx = rsx;
    std::memcpy(c.smp, smp, sizeof smp);
    std::memcpy(c.srv, srv, sizeof srv);
    c.topo = topo;
    c.vb = vb;
    c.stride = stride;
    c.voff = voff;
    c.ib = ib;
    c.ifmt = ifmt;
    c.ioff = ioff;
    c.cnt = cnt;
    c.first = first;
    c.base = base;
    c.vp = vp;
    if (g->us.empty() || std::memcmp(&g->us.back(), &u, sizeof u) != 0) {
        g->us.push_back(u);
    }
    c.u = static_cast<UINT>(g->us.size() - 1);
    UINT lat = static_cast<UINT>(g->ls.size());
    if (ln && lat >= g->last_ln && g->last_ln == ln && std::memcmp(&g->ls[lat - ln], lc, ln * sizeof(LightC)) == 0) {
        c.l = lat - ln;
    } else {
        c.l = lat;
        g->ls.insert(g->ls.end(), lc, lc + ln);
        g->last_ln = ln;
    }
    c.ln = ln;
    c.water = water;
    c.ao = ao;
    // Casters (the shadows' and the reflections' depth): what the world's
    // lit draws write depth with.
    c.caster = (shadows_on || camera_depth()) && in_world && lit && zwrite && !fog &&
               (topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || topo == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g->cmds.push_back(c);
}

void Device::clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR argb, float z) {
    Gpu *g = gpu;
    if (!g) {
        return;
    }
    bool target = flags & D3DCLEAR_TARGET, zb = flags & D3DCLEAR_ZBUFFER, st = flags & D3DCLEAR_STENCIL;
    if (!target && !zb && !st) {
        return;
    }
    D3DRECT whole = {static_cast<LONG>(viewport.X), static_cast<LONG>(viewport.Y), static_cast<LONG>(viewport.X + viewport.Width),
                     static_cast<LONG>(viewport.Y + viewport.Height)};
    if (count == 0 || !rects) {
        count = 1;
        rects = &whole;
    }
    float col[4];
    color(argb, col);
    z = z < 0 ? 0 : z > 1 ? 1 : z;
    for (DWORD i = 0; i < count; i++) {
        LONG x0 = rects[i].x1 < 0 ? 0 : rects[i].x1, y0 = rects[i].y1 < 0 ? 0 : rects[i].y1;
        LONG x1 = rects[i].x2 > static_cast<LONG>(g->width) ? static_cast<LONG>(g->width) : rects[i].x2;
        LONG y1 = rects[i].y2 > static_cast<LONG>(g->height) ? static_cast<LONG>(g->height) : rects[i].y2;
        if (x1 <= x0 || y1 <= y0) {
            continue;
        }
        Cmd c = {};
        c.clear = true;
        c.rect = {x0, y0, x1, y1};
        std::memcpy(c.color, col, sizeof col);
        c.z = z;
        c.target = target, c.zbuffer = zb, c.stencil = st;
        g->cmds.push_back(c);
    }
}

void Gpu::clear_rect(const Cmd &c) {
    const D3D11_RECT &r = c.rect;
    if (r.left == 0 && r.top == 0 && r.right == static_cast<LONG>(width) && r.bottom == static_cast<LONG>(height)) {
        if (c.target) {
            ctx->ClearRenderTargetView(back_rtv, c.color);
        }
        if (c.zbuffer || c.stencil) {
            ctx->ClearDepthStencilView(dsv, (c.zbuffer ? D3D11_CLEAR_DEPTH : 0) | (c.stencil ? D3D11_CLEAR_STENCIL : 0), c.z, 0);
        }
        return;
    }
    // A part: drawn over with the colour and the depth.
    if (!c.target && !c.zbuffer) {
        return;
    }
    float k[8] = {c.color[0], c.color[1], c.color[2], c.color[3], c.z, 0, 0, 0};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(cc, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, k, sizeof k);
        ctx->Unmap(cc, 0);
    }
    ctx->VSSetShader(clear_vs, nullptr, 0);
    ctx->PSSetShader(clear_ps, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cc);
    ctx->PSSetConstantBuffers(0, 1, &cc);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    float none[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend(2 << 1 | 1 << 5 | 1 << 9 | (c.target ? 15u : 0u) << 12), none, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(depth_state(c.zbuffer ? (1u | D3DCMP_ALWAYS << 1 | 1u << 5) : 0u), 0);
    ctx->RSSetState(raster(1));
    D3D11_VIEWPORT vp = {static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right - r.left), static_cast<float>(r.bottom - r.top), 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetScissorRects(1, &r);
    ctx->Draw(3, 0);
    forget();
    bind_common();
}

// A recorded draw's state set (what changed) and the draw.
void Gpu::issue(const Cmd &cm) {
    auto &b = bound;
    ID3D11DeviceContext *c = ctx;
    D3D11_MAPPED_SUBRESOURCE m;
    if (b.u != cm.u) {
        if (SUCCEEDED(c->Map(cu, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &us[cm.u], sizeof(U));
            c->Unmap(cu, 0);
        }
        b.u = cm.u;
    }
    if (cm.ln && (b.l != cm.l || b.ln != cm.ln)) {
        if (SUCCEEDED(c->Map(cl, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &ls[cm.l], cm.ln * sizeof(LightC));
            c->Unmap(cl, 0);
        }
        b.l = cm.l, b.ln = cm.ln;
    }
    if (b.vs != cm.sh->vs) {
        c->VSSetShader(cm.sh->vs, nullptr, 0);
        b.vs = cm.sh->vs;
    }
    ID3D11PixelShader *ps = cm.water ? cm.sh->wps : cm.sh->ps;
    if (b.ps != ps) {
        c->PSSetShader(ps, nullptr, 0);
        b.ps = ps;
    }
    if (b.layout != cm.sh->layout) {
        c->IASetInputLayout(cm.sh->layout);
        b.layout = cm.sh->layout;
    }
    if (b.blend != cm.bs) {
        float k[4] = {0, 0, 0, 0};
        c->OMSetBlendState(cm.bs, k, 0xFFFFFFFF);
        b.blend = cm.bs;
    }
    if (b.depth != cm.ds) {
        c->OMSetDepthStencilState(cm.ds, 0);
        b.depth = cm.ds;
    }
    if (b.raster != cm.rsx) {
        c->RSSetState(cm.rsx);
        b.raster = cm.rsx;
    }
    if (std::memcmp(b.smp, cm.smp, sizeof cm.smp) != 0) {
        c->PSSetSamplers(0, 4, cm.smp);
        std::memcpy(b.smp, cm.smp, sizeof cm.smp);
    }
    if (std::memcmp(b.srv, cm.srv, sizeof cm.srv) != 0) {
        c->PSSetShaderResources(0, 4, cm.srv);
        std::memcpy(b.srv, cm.srv, sizeof cm.srv);
    }
    if (b.topo != cm.topo) {
        c->IASetPrimitiveTopology(cm.topo);
        b.topo = cm.topo;
    }
    if (b.vb != cm.vb || b.vstride != cm.stride || b.voff != cm.voff) {
        c->IASetVertexBuffers(0, 1, &cm.vb, &cm.stride, &cm.voff);
        b.vb = cm.vb, b.vstride = cm.stride, b.voff = cm.voff;
    }
    if (std::memcmp(&b.vp, &cm.vp, sizeof cm.vp) != 0) {
        c->RSSetViewports(1, &cm.vp);
        b.vp = cm.vp;
    }
    if (cm.indexed) {
        if (b.ib != cm.ib || b.ifmt != cm.ifmt || b.ioff != cm.ioff) {
            c->IASetIndexBuffer(cm.ib, cm.ifmt, cm.ioff);
            b.ib = cm.ib, b.ifmt = cm.ifmt, b.ioff = cm.ioff;
        }
        c->DrawIndexed(cm.cnt, cm.first, cm.base);
    } else {
        c->Draw(cm.cnt, cm.first);
    }
}

// The casters drawn into a depth map: depth only, as the sun (the shadow
// map) or the camera (the reflections') sees them; the alpha test's holes
// kept (leaves).
void Gpu::depth_pass(ID3D11DepthStencilView *target, UINT w, UINT h, ID3D11Buffer *consts) {
    ID3D11DeviceContext *c = ctx;
    ID3D11ShaderResourceView *none[4] = {};
    c->PSSetShaderResources(4, 4, none);
    c->OMSetRenderTargets(0, nullptr, target);
    c->ClearDepthStencilView(target, D3D11_CLEAR_DEPTH, 1.0f, 0);
    D3D11_VIEWPORT vp = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    c->RSSetViewports(1, &vp);
    c->RSSetState(shadow_rs);
    c->OMSetDepthStencilState(shadow_ds, 0);
    ID3D11Buffer *bufs[3] = {cu, cl, consts};
    c->VSSetConstantBuffers(0, 3, bufs);
    c->PSSetConstantBuffers(0, 3, bufs);
    forget();
    auto &b = bound;
    D3D11_MAPPED_SUBRESOURCE m;
    for (const Cmd &cm : cmds) {
        if (!cm.caster || !shadow_shader(cm.sh)) {
            continue;
        }
        if (b.u != cm.u) {
            if (SUCCEEDED(c->Map(cu, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                std::memcpy(m.pData, &us[cm.u], sizeof(U));
                c->Unmap(cu, 0);
            }
            b.u = cm.u;
        }
        if (b.vs != cm.sh->svs) {
            c->VSSetShader(cm.sh->svs, nullptr, 0);
            b.vs = cm.sh->svs;
        }
        if (b.ps != cm.sh->sps) {
            c->PSSetShader(cm.sh->sps, nullptr, 0);
            b.ps = cm.sh->sps;
        }
        if (b.layout != cm.sh->layout) {
            c->IASetInputLayout(cm.sh->layout);
            b.layout = cm.sh->layout;
        }
        if (b.smp[0] != cm.smp[0]) {
            c->PSSetSamplers(0, 1, &cm.smp[0]);
            b.smp[0] = cm.smp[0];
        }
        if (b.srv[0] != cm.srv[0]) {
            c->PSSetShaderResources(0, 1, &cm.srv[0]);
            b.srv[0] = cm.srv[0];
        }
        if (b.topo != cm.topo) {
            c->IASetPrimitiveTopology(cm.topo);
            b.topo = cm.topo;
        }
        if (b.vb != cm.vb || b.vstride != cm.stride || b.voff != cm.voff) {
            c->IASetVertexBuffers(0, 1, &cm.vb, &cm.stride, &cm.voff);
            b.vb = cm.vb, b.vstride = cm.stride, b.voff = cm.voff;
        }
        if (cm.indexed) {
            if (b.ib != cm.ib || b.ifmt != cm.ifmt || b.ioff != cm.ioff) {
                c->IASetIndexBuffer(cm.ib, cm.ifmt, cm.ioff);
                b.ib = cm.ib, b.ifmt = cm.ifmt, b.ioff = cm.ioff;
            }
            c->DrawIndexed(cm.cnt, cm.first, cm.base);
        } else {
            c->Draw(cm.cnt, cm.first);
        }
    }
    forget();
}

void Gpu::ao_pass(const A &a) {
    ID3D11DeviceContext *c = ctx;
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(ca, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, &a, sizeof a);
        c->Unmap(ca, 0);
    }
    ID3D11ShaderResourceView *none[5] = {};
    c->PSSetShaderResources(4, 5, none);
    c->VSSetShader(ao_vs, nullptr, 0);
    c->IASetInputLayout(nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->PSSetConstantBuffers(0, 1, &ca);
    float k[4] = {0, 0, 0, 0};
    c->OMSetBlendState(blend(2 << 1 | 1 << 5 | 1 << 9 | 15u << 12), k, 0xFFFFFFFF);
    c->OMSetDepthStencilState(depth_state(0), 0);
    c->RSSetState(raster(1));
    struct {
        ID3D11RenderTargetView *rtv;
        UINT w, h;
        ID3D11PixelShader *ps;
        ID3D11ShaderResourceView *src;
    } passes[2] = {{ao_rtv, ao_w, ao_h, ao_ps, nullptr}, {ao_blur_rtv, ao_blur_w, ao_blur_h, blur_ps, ao_srv}};
    for (auto &p : passes) {
        ID3D11ShaderResourceView *nothing[2] = {};
        c->PSSetShaderResources(0, 2, nothing);
        c->OMSetRenderTargets(1, &p.rtv, nullptr);
        D3D11_VIEWPORT vp = {0, 0, static_cast<float>(p.w), static_cast<float>(p.h), 0, 1};
        c->RSSetViewports(1, &vp);
        D3D11_RECT r = {0, 0, static_cast<LONG>(p.w), static_cast<LONG>(p.h)};
        c->RSSetScissorRects(1, &r);
        c->PSSetShader(p.ps, nullptr, 0);
        ID3D11ShaderResourceView *in[2] = {dhalf_srv, p.src};
        c->PSSetShaderResources(0, 2, in);
        c->Draw(3, 0);
    }
    ID3D11ShaderResourceView *nothing[2] = {};
    c->PSSetShaderResources(0, 2, nothing);
    forget();
}

void Gpu::submit() {
    if (!cmds.empty()) {
        bool casters = false, water = false, aod = false;
        for (const Cmd &c : cmds) {
            casters |= c.caster;
            water |= c.water;
            aod |= c.ao;
        }
        // The occlusion made this batch (its world's camera known).
        double inv[16];
        bool ao_frame = aod && world.camera_set && invert(world.camera, inv);
        // The water's reflections, the occlusion: the casters' depth from
        // the camera.
        if ((water || ao_frame) && world.camera_set) {
            S cam = {};
            std::memcpy(cam.light, world.camera, sizeof cam.light);
            D3D11_MAPPED_SUBRESOURCE cm;
            if (SUCCEEDED(ctx->Map(cs_camera, 0, D3D11_MAP_WRITE_DISCARD, 0, &cm))) {
                std::memcpy(cm.pData, &cam, sizeof cam);
                ctx->Unmap(cs_camera, 0);
            }
            depth_pass(dhalf_dsv, dhalf_w, dhalf_h, cs_camera);
        }
        S sc = {};
        float depth = 1;
        if (shadows_on && casters && light_space(world, sc.light, depth)) {
            sc.params[0] = 1.0f / SHADOW;
            sc.params[1] = 4.0f / depth;
            sc.params[2] = strength;
            sc.on[0] = 1;
        }
        // Contact shadows only with this batch's shadow map.
        bool contact = contact_on && sc.on[0] && world.sun_set;
        sc.on[1] = ao_frame ? (ssao_on ? 1u : 0u) | (contact ? 2u : 0u) : 0u;
        if (sc.on[1]) {
            A a = {};
            for (int i = 0; i < 16; i++) {
                a.inv[i] = static_cast<float>(inv[i]);
            }
            std::memcpy(a.cam, world.camera, sizeof a.cam);
            a.p[0] = SSAO_RADIUS;
            a.p[1] = ssao_on ? SSAO_STRENGTH : 0.0f;
            if (contact) {
                // Towards the sun (the light's way turned), how far.
                float n = std::sqrt(world.sun[0] * world.sun[0] + world.sun[1] * world.sun[1] + world.sun[2] * world.sun[2]);
                if (n > 1e-6f) {
                    for (int i = 0; i < 3; i++) {
                        a.sun[i] = -world.sun[i] / n;
                    }
                    a.sun[3] = contact_length;
                }
            }
            ao_pass(a);
        }
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx->Map(cs, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &sc, sizeof sc);
            ctx->Unmap(cs, 0);
        }
        if (sc.on[0]) {
            depth_pass(smap_dsv, SHADOW, SHADOW, cs);
        }
        forget();
        bind_common();
        for (const Cmd &c : cmds) {
            if (c.clear) {
                clear_rect(c);
            } else {
                issue(c);
            }
        }
        if (water) {
            // The picture the water's reflections take their colours from,
            // the next frame.
            ID3D11ShaderResourceView *none = nullptr;
            ctx->PSSetShaderResources(5, 1, &none);
            ctx->CopyResource(scene, back);
            forget();
            bind_common();
        }
    }
    for (IUnknown *k : keep) {
        k->Release();
    }
    keep.clear();
    cmds.clear();
    us.clear();
    ls.clear();
    last_ln = 0;
    world = World();
    batch++;
}

void Device::present() {
    Gpu *g = gpu;
    if (!g) {
        return;
    }
    g->submit();
    ID3D11DeviceContext *c = g->ctx;
    if (g->window_targets()) {
        c->OMSetRenderTargets(1, &g->window_rtv, nullptr);
        D3D11_VIEWPORT vp = {0, 0, static_cast<float>(g->win_w), static_cast<float>(g->win_h), 0, 1};
        c->RSSetViewports(1, &vp);
        D3D11_RECT r = {0, 0, static_cast<LONG>(g->win_w), static_cast<LONG>(g->win_h)};
        c->RSSetScissorRects(1, &r);
        c->VSSetShader(g->blit_vs, nullptr, 0);
        c->PSSetShader(g->blit_ps, nullptr, 0);
        c->PSSetShaderResources(0, 1, &g->back_srv);
        c->PSSetSamplers(0, 1, &g->linear);
        c->IASetInputLayout(nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        float none[4] = {0, 0, 0, 0};
        c->OMSetBlendState(g->blend(2 << 1 | 1 << 5 | 1 << 9 | 15u << 12), none, 0xFFFFFFFF);
        c->OMSetDepthStencilState(g->depth_state(0), 0);
        c->RSSetState(g->raster(1));
        c->Draw(3, 0);
        ID3D11ShaderResourceView *nothing = nullptr;
        c->PSSetShaderResources(0, 1, &nothing);
        UINT interval = !params.Windowed && params.FullScreen_PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE ? 1 : 0;
        g->chain->Present(interval, 0);
    }
    g->forget();
    g->bind_common();
}

void Device::resize(UINT w, UINT h) {
    if (gpu) {
        gpu->submit();
        gpu->targets(w, h);
        gpu->bind_common();
    }
}

} // namespace d11
} // namespace ujapi
