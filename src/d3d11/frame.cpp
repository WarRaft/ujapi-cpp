// What a draw takes from the device's state (as wc3-run's gpu.rs `snap`):
// its constants, lights, vertices and states, the batch's world (the
// camera, the sun, the ground's bounds) and what it draws before the
// picture (plan); the same for every renderer (frame.h's Backend).
#include "frame.h"
#include "../hook/config.h"
#include "../hook/patch.h"
#include "../hook/stages.h"
#include "../load/load.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <utility>

namespace ujapi {
namespace d11 {

bool shadows_on = false, reflections_on = false, ssao_on = false, contact_on = false;
float strength = 0.5f, contact_length = 32.0f;

bool camera_depth() {
    return reflections_on || ssao_on || contact_on;
}

namespace {

// Above the ground's highest point, how far a caster may stand and still
// shadow it (a tree's top, a building's).
const float CASTERS_ABOVE = 3000.0f;
// The most bytes of vertices or indices a draw copies.
const UINT MAX_BYTES = 32u << 20;
const float WAVES_TILE = 512.0f;

// The sun the last frame drew by.
bool last_sun_set = false;
float last_sun[3];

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

} // namespace

// The ripples on the water (wc3-run's waves_texture): one tile of 512 world
// units, its slopes (red, green: x, y; 0.5 flat) and height (blue). Sharp
// waves (exp(sin - 1): narrow crests, wide troughs), each pushing the next
// (still seamless: the push is the waves'). The shader takes two layers of
// it, scaled and moving apart.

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


Plan plan(const World &world, bool casters, bool water, bool aod) {
    Plan p = {};
    // The occlusion made this batch (its world's camera known).
    double inv[16];
    bool ao_frame = aod && world.camera_set && invert(world.camera, inv);
    // The water's reflections, the occlusion: the casters' depth from the
    // camera.
    p.camera = (water || ao_frame) && world.camera_set;
    std::memcpy(p.cam.light, world.camera, sizeof p.cam.light);
    float depth = 1;
    if (shadows_on && casters && light_space(world, p.sc.light, depth)) {
        p.sc.params[0] = 1.0f / SHADOW;
        p.sc.params[1] = 4.0f / depth;
        p.sc.params[2] = strength;
        p.sc.on[0] = 1;
    }
    // Contact shadows only with this batch's shadow map.
    bool contact = contact_on && p.sc.on[0] && world.sun_set;
    p.sc.on[1] = ao_frame ? (ssao_on ? 1u : 0u) | (contact ? 2u : 0u) : 0u;
    if (p.sc.on[1]) {
        A &a = p.a;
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
    }
    return p;
}

void Device::draw(D3DPRIMITIVETYPE type, UINT count, const Source &src) {
    Backend *g = gpu;
    if (!g) {
        return;
    }
    UINT n;
    Prim topo;
    bool fan = false;
    switch (type) {
    case D3DPT_POINTLIST:
        n = count, topo = PRIM_POINTS;
        break;
    case D3DPT_LINELIST:
        n = 2 * count, topo = PRIM_LINES;
        break;
    case D3DPT_LINESTRIP:
        n = count + 1, topo = PRIM_LINE_STRIP;
        break;
    case D3DPT_TRIANGLESTRIP:
        n = count + 2, topo = PRIM_TRIANGLE_STRIP;
        break;
    case D3DPT_TRIANGLEFAN:
        n = count + 2, topo = PRIM_TRIANGLES, fan = true;
        break;
    default:
        n = 3 * count, topo = PRIM_TRIANGLES;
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
    Draw dr = {};
    UINT first = 0, cnt = n;
    INT base = 0;
    bool indexed = false;
    static std::vector<uint32_t> fan_ix;
    fan_ix.clear();
    auto fan_list = [&](auto index) {
        for (UINT i = 1; i + 1 < n; i++) {
            fan_ix.push_back(index(0));
            fan_ix.push_back(index(i));
            fan_ix.push_back(index(i + 1));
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
        dr.vdata = data;
        dr.vbytes = bytes;
    };
    auto put_indices = [&](UINT bytes, const void *data, bool wide) {
        dr.idata = data;
        dr.ibytes = bytes;
        dr.wide = wide;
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
            dr.vbuf = &b;
            first = src.start;
        } else {
            size_t from = static_cast<size_t>(src.start) * stride, bytes = static_cast<size_t>(n) * stride;
            if (from + bytes > b.mem.size() || bytes > MAX_BYTES) {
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
            dr.vbuf = &b;
            base = static_cast<INT>(base_vertex);
        } else {
            size_t from = static_cast<size_t>(base_vertex + src.min) * stride, bytes = static_cast<size_t>(src.num) * stride;
            if (from >= b.mem.size() || bytes > MAX_BYTES) {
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
            dr.ibuf = &ix;
            dr.wide = wide;
            first = src.start;
        } else {
            put_indices(n * isz, ix.mem.data() + src.start * isz, wide);
        }
        break;
    }
    case Source::UP: {
        size_t bytes = static_cast<size_t>(n) * stride;
        if (bytes > MAX_BYTES) {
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
        if (bytes > MAX_BYTES) {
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
            put_indices(n * isz, at, src.wide);
        }
        break;
    }
    }
    if (!dr.vbuf && !dr.vdata) {
        return;
    }
    if (fan) {
        if (fan_ix.empty()) {
            return;
        }
        dr.ibuf = nullptr;
        put_indices(static_cast<UINT>(fan_ix.size() * 4), fan_ix.data(), true);
        cnt = static_cast<UINT>(fan_ix.size());
        indexed = true;
        // The list's indices say the vertices themselves.
        first = 0;
    }
    if (indexed && !dr.ibuf && !dr.idata) {
        return;
    }

    // The viewport, inside the back buffer.
    float x0 = static_cast<float>(viewport.X), y0 = static_cast<float>(viewport.Y);
    float x1 = x0 + viewport.Width, y1 = y0 + viewport.Height;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > g->width ? g->width : x1, y1 = y1 > g->height ? g->height : y1;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    float z0 = viewport.MinZ < 0 ? 0 : viewport.MinZ > 1 ? 1 : viewport.MinZ;
    float z1 = viewport.MaxZ < 0 ? 0 : viewport.MaxZ > 1 ? 1 : viewport.MaxZ;
    if (z0 > z1) {
        std::swap(z0, z1);
    }
    const float vp[6] = {x0, y0, x1 - x0, y1 - y0, z0, z1};
    std::memcpy(dr.vp, vp, sizeof vp);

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
    uint32_t smp[4];
    for (int s = 0; s < 4; s++) {
        u.sa[s][0] = 1, u.sa[s][1] = 2, u.sa[s][2] = 1, u.sa[s][3] = 1;
        u.sb[s][0] = 2, u.sb[s][1] = 1;
        smp[s] = 0;
    }
    for (int s = 0; s < 4; s++) {
        const DWORD *t = tss[s];
        Texture *v = static_cast<Texture *>(textures[s]);
        bool has = v != nullptr;
        dr.tex[s] = v;
        u.sa[s][0] = t[1], u.sa[s][1] = t[2], u.sa[s][2] = t[3], u.sa[s][3] = t[4];
        u.sb[s][0] = t[5], u.sb[s][1] = t[6], u.sb[s][2] = t[11];
        u.sb[s][3] = (has ? 1u : 0u) | (t[24] & 0xFF) << 8 | (t[24] & 0x100) << 8;
        u.sc[s][0] = t[26], u.sc[s][1] = t[27];
        smp[s] = ((t[16] & 7) | (t[17] & 7) << 3 | (t[18] & 3) << 6 | (t[13] & 7) << 8 | (t[14] & 7) << 11);
        if (t[1] == D3DTOP_DISABLE) {
            break;
        }
    }
    for (int s = 0; s < 4; s++) {
        if (!smp[s]) {
            smp[s] = 1 | 1 << 3 | 1 << 8 | 1 << 11;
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
    u.vf[0] = (l.rhw ? 1u : 0u) | (l.normal >= 0 && !l.rhw ? 2u : 0u) | (l.diffuse >= 0 ? 4u : 0u) | (l.specular >= 0 ? 8u : 0u) | l.sets << 8;
    for (UINT k = 0; k < l.sets && k < 8; k++) {
        u.vf[1] |= l.tex_n[k] << (4 * k);
    }
    u.ex[0] = (in_world && lit ? 1u : 0u) | (rs[D3DRS_ALPHABLENDENABLE] ? 2u : 0u) | (water ? 4u : 0u) | (ao ? 8u : 0u);
    if (water) {
        static DWORD start = GetTickCount();
        u.ex[1] = GetTickCount() - start;
        std::memcpy(&u.ex[2], &projection._33, 4);
        std::memcpy(&u.ex[3], &projection._43, 4);
    }

    DWORD bop = rs[D3DRS_BLENDOP] ? rs[D3DRS_BLENDOP] : 1;
    dr.blend = (rs[D3DRS_ALPHABLENDENABLE] ? 1u : 0u) | (rs[D3DRS_SRCBLEND] & 15) << 1 | (rs[D3DRS_DESTBLEND] & 15) << 5 | (bop & 7) << 9 |
               (rs[D3DRS_COLORWRITEENABLE] & 15) << 12;
    dr.depth = (zon ? 1u : 0u) | (rs[D3DRS_ZFUNC] & 15) << 1 | (zwrite ? 1u << 5 : 0u);
    DWORD bias = rs[D3DRS_ZBIAS] > 16 ? 16 : rs[D3DRS_ZBIAS];
    dr.raster = (rs[D3DRS_CULLMODE] & 3) | (rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? 4u : 0u) | (bias & 31) << 3;
    std::memcpy(dr.smp, smp, sizeof smp);
    dr.fvf = fvf;
    dr.flat = rs[D3DRS_SHADEMODE] == D3DSHADE_FLAT;
    dr.prim = topo;
    dr.stride = stride;
    dr.indexed = indexed;
    dr.count = cnt;
    dr.first = first;
    dr.base = base;
    dr.u = &u;
    dr.lights = lc;
    dr.ln = ln;
    dr.water = water;
    dr.ao = ao;
    // Casters (the shadows' and the camera's depth): what the world's lit
    // draws write depth with.
    dr.caster = (shadows_on || camera_depth()) && in_world && lit && zwrite && !fog && (topo == PRIM_TRIANGLES || topo == PRIM_TRIANGLE_STRIP);
    g->draw(dr);
}

void Device::clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR argb, float z) {
    Backend *g = gpu;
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
        d11::Clear c = {};
        c.x0 = x0, c.y0 = y0, c.x1 = x1, c.y1 = y1;
        std::memcpy(c.color, col, sizeof col);
        c.z = z;
        c.target = target, c.zbuffer = zb, c.stencil = st;
        g->clear(c);
    }
}

void Device::present() {
    if (gpu) {
        // While a map loads every step of its bar is a whole picture shown:
        // waiting for the screen each time would be much of the loading.
        bool vsync = !params.Windowed && params.FullScreen_PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE;
        gpu->present(vsync && (config().loading_vsync || !load::loading()));
    }
}

void Device::resize(UINT w, UINT h) {
    if (gpu) {
        gpu->resize(w, h);
    }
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

} // namespace d11
} // namespace ujapi
