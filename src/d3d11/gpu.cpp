// The GPU's side: what a draw takes from the device's state (as wc3-run's
// gpu.rs `snap`), recorded; a frame's draws drawn at Present (a batch):
// the sun's shadow map from its casters first, then the picture.
//
// - Shaders: one a vertex format and shading (hlsl.cpp), compiled the first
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
//   receives (hlsl.cpp); one writing depth casts. The game's own: the
//   units' round ones off (its option, render.cpp), the rest (buildings',
//   trees', the map's .shd) taken out of its fog of war's textures, which
//   hold both.
// - Water reflections (wc3-run's; ujapi.ini's reflections=0: none): the
//   draws of the game's water stage (src/hook/stages.cpp) mirror what's
//   around (hlsl.cpp's ps_water): the casters' depth from the camera (half
//   size) drawn before the picture, the last picture with water kept.
// - Ambient occlusion and contact shadows (wc3-run's; ujapi.ini's ssao=0,
//   contact_shadows=0: none): from the same depth, before the picture
//   (hlsl.cpp's AO_HLSL), read by the draws of the world's opaque stages:
//   the sky's light taken where things close a place in, the sun's where a
//   short way towards it is closed.
#include "frame.h"
#include "hlsl.h"
#include "../hook/patch.h"

#include <d3dcommon.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace ujapi {
namespace d11 {

namespace {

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

// The fixed-function pipeline's shader of a vertex format (hlsl.cpp).
std::string ffp_source(DWORD fvf, bool flat) {
    Layout l = Layout::of(fvf);
    Inputs in = {};
    in.rhw = l.rhw;
    in.normal = l.normal >= 0;
    in.diffuse = l.diffuse >= 0;
    in.specular = l.specular >= 0;
    in.sets = l.sets;
    for (UINT k = 0; k < l.sets && k < 8; k++) {
        in.tex_n[k] = l.tex_n[k];
    }
    return ffp_hlsl(&in, flat);
}

} // namespace

struct Gpu final : Backend {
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
    std::map<uint64_t, Shader> shaders;
    std::map<uint32_t, ID3D11BlendState *> blends;
    std::map<uint32_t, ID3D11DepthStencilState *> depths;
    std::map<uint32_t, ID3D11RasterizerState *> rasters;
    std::map<uint32_t, ID3D11SamplerState *> samplers;
    ID3D11ShaderResourceView *white = nullptr;
    ID3D11VertexShader *blit_vs = nullptr, *clear_vs = nullptr;
    ID3D11PixelShader *blit_ps = nullptr, *clear_ps = nullptr;
    ID3D11SamplerState *linear = nullptr;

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
    ID3D11ShaderResourceView *texture(Texture *t);
    // The batch drawn: the shadow map, then the picture.
    void submit();
    void draw(const Draw &d) override;
    void clear(const Clear &c) override;
    void present(bool vsync) override;
    void resize(UINT w, UINT h) override;
    void destroy() override;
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
        return static_cast<ID3D11Buffer *>(b.gpu);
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
        ID3D11Buffer *made = nullptr;
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &made))) {
            return nullptr;
        }
        b.gpu = made;
    }
    ID3D11Buffer *buf = static_cast<ID3D11Buffer *>(b.gpu);
    D3D11_BOX box = {0, 0, 0, static_cast<UINT>(b.mem.size()), 1, 1};
    ctx->UpdateSubresource(buf, 0, &box, b.mem.data(), 0, 0);
    b.dirty = false;
    use(b);
    return buf;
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

Backend *d3d11_backend(Device *d, ID3D11Device *dev, ID3D11DeviceContext *ctx) {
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
        g->destroy();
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
        g->destroy();
        return nullptr;
    }
    g->bind_common();
    return g;
}

void Gpu::destroy() {
    Gpu *g = this;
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

ID3D11ShaderResourceView *Gpu::texture(Texture *t) {
    Gpu *g = this;
    if (t->view && !t->dirty) {
        g->use(t);
        return static_cast<ID3D11ShaderResourceView *>(t->view);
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
    if (!t->gpu || t->gpu_format != static_cast<uint32_t>(f)) {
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
        ID3D11Texture2D *made = nullptr;
        ID3D11ShaderResourceView *view = nullptr;
        if (FAILED(g->dev->CreateTexture2D(&td, nullptr, &made)) || FAILED(g->dev->CreateShaderResourceView(made, nullptr, &view))) {
            log("d3d11: a texture %ux%u (format 0x%x) not made", l0.w, l0.h, static_cast<unsigned>(t->fmt));
            release(made);
            t->dirty = false;
            return nullptr;
        }
        t->gpu = made;
        t->view = view;
        t->gpu_format = f;
    }
    ID3D11Texture2D *tex = static_cast<ID3D11Texture2D *>(t->gpu);
    for (UINT i = 0; i < t->levels.size(); i++) {
        Level &l = t->levels[i];
        l.ready();
        if (f == DXGI_FORMAT_B8G8R8A8_UNORM) {
            std::vector<uint8_t> px = to_bgra(t->fmt, l.w, l.h, l.pitch, l.mem.data());
            if (t->fog && shadows_on) {
                fog_only(px);
            }
            g->ctx->UpdateSubresource(tex, i, nullptr, px.data(), l.w * 4, 0);
        } else {
            g->ctx->UpdateSubresource(tex, i, nullptr, l.mem.data(), l.pitch, 0);
        }
    }
    t->dirty = false;
    g->use(t);
    return static_cast<ID3D11ShaderResourceView *>(t->view);
}

namespace {

D3D11_PRIMITIVE_TOPOLOGY topology(Prim p) {
    switch (p) {
    case PRIM_POINTS:
        return D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    case PRIM_LINES:
        return D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
    case PRIM_LINE_STRIP:
        return D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case PRIM_TRIANGLE_STRIP:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    default:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

} // namespace

void Gpu::draw(const Draw &d) {
    ID3D11Buffer *vb = nullptr, *ib = nullptr;
    UINT voff = 0, ioff = 0;
    if (d.vbuf) {
        vb = static_buffer(*d.vbuf);
    } else {
        voff = put(vring, vat, d.vbytes, d.vdata, VRING, D3D11_BIND_VERTEX_BUFFER);
        vb = voff == ~0u ? nullptr : vring;
    }
    if (d.indexed) {
        if (d.ibuf) {
            ib = static_buffer(*d.ibuf);
        } else if (d.ibytes <= IRING) {
            ioff = put(iring, iat, d.ibytes, d.idata, IRING, D3D11_BIND_INDEX_BUFFER);
            ib = ioff == ~0u ? nullptr : iring;
        }
    }
    if (!vb || (d.indexed && !ib)) {
        return;
    }
    Shader *sh = shader(d.fvf, d.flat);
    if (!sh || (d.water && !water_shader(sh))) {
        return;
    }
    Cmd c = {};
    c.indexed = d.indexed;
    c.sh = sh;
    c.bs = blend(d.blend);
    c.ds = depth_state(d.depth);
    c.rsx = raster(d.raster);
    for (int s = 0; s < 4; s++) {
        c.smp[s] = sampler(d.smp[s]);
        ID3D11ShaderResourceView *v = d.tex[s] ? texture(d.tex[s]) : nullptr;
        c.srv[s] = v ? v : white;
    }
    c.topo = topology(d.prim);
    c.vb = vb;
    c.stride = d.stride;
    c.voff = voff;
    c.ib = ib;
    c.ifmt = d.wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    c.ioff = ioff;
    c.cnt = d.count;
    c.first = d.first;
    c.base = d.base;
    c.vp = {d.vp[0], d.vp[1], d.vp[2], d.vp[3], d.vp[4], d.vp[5]};
    if (us.empty() || std::memcmp(&us.back(), d.u, sizeof(U)) != 0) {
        us.push_back(*d.u);
    }
    c.u = static_cast<UINT>(us.size() - 1);
    UINT ln = d.ln;
    UINT lat = static_cast<UINT>(ls.size());
    if (ln && lat >= last_ln && last_ln == ln && std::memcmp(&ls[lat - ln], d.lights, ln * sizeof(LightC)) == 0) {
        c.l = lat - ln;
    } else {
        c.l = lat;
        ls.insert(ls.end(), d.lights, d.lights + ln);
        last_ln = ln;
    }
    c.ln = ln;
    c.water = d.water;
    c.ao = d.ao;
    c.caster = d.caster;
    cmds.push_back(c);
}

void Gpu::clear(const Clear &k) {
    Cmd c = {};
    c.clear = true;
    c.rect = {k.x0, k.y0, k.x1, k.y1};
    std::memcpy(c.color, k.color, sizeof c.color);
    c.z = k.z;
    c.target = k.target, c.zbuffer = k.zbuffer, c.stencil = k.stencil;
    cmds.push_back(c);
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
        Plan p = plan(world, casters, water, aod);
        D3D11_MAPPED_SUBRESOURCE m;
        if (p.camera) {
            if (SUCCEEDED(ctx->Map(cs_camera, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                std::memcpy(m.pData, &p.cam, sizeof p.cam);
                ctx->Unmap(cs_camera, 0);
            }
            depth_pass(dhalf_dsv, dhalf_w, dhalf_h, cs_camera);
        }
        if (p.sc.on[1]) {
            ao_pass(p.a);
        }
        if (SUCCEEDED(ctx->Map(cs, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &p.sc, sizeof p.sc);
            ctx->Unmap(cs, 0);
        }
        if (p.sc.on[0]) {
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

void Gpu::present(bool vsync) {
    Gpu *g = this;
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
        g->chain->Present(vsync ? 1 : 0, 0);
    }
    g->forget();
    g->bind_common();
}

void Gpu::resize(UINT w, UINT h) {
    submit();
    targets(w, h);
    bind_common();
}

} // namespace d11
} // namespace ujapi
