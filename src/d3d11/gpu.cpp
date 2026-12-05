// The GPU's side: what a draw takes from the device's state (as wc3-run's
// gpu.rs `snap`) set on Direct3D 11 and drawn at once.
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
#include "d3d8.h"
#include "../hook/patch.h"

#include <d3dcommon.h>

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

struct Shader {
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *layout = nullptr;
    bool tried = false;
};

const UINT VRING = 32u << 20, IRING = 8u << 20;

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
    ID3D11Buffer *cu = nullptr, *cl = nullptr, *cc = nullptr;
    U last_u;
    bool have_u = false;
    LightC last_l[8];
    UINT last_ln = ~0u;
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
        bool targets;
    } bound;

    void forget() {
        std::memset(&bound, 0, sizeof bound);
        bound.topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    }

    // The back buffer and depth of the game's size, set as the targets.
    bool targets(UINT w, UINT h);
    bool window_targets();
    // Bytes put in a ring: their offset.
    UINT put(ID3D11Buffer *ring, UINT &at, UINT size, const void *data, UINT ring_size);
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

UINT Gpu::put(ID3D11Buffer *ring, UINT &at, UINT size, const void *data, UINT ring_size) {
    UINT o = (at + 15) & ~15u;
    D3D11_MAP how = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (o + size > ring_size) {
        o = 0;
        how = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(ring, 0, how, 0, &m))) {
        return 0;
    }
    std::memcpy(static_cast<uint8_t *>(m.pData) + o, data, size);
    ctx->Unmap(ring, 0);
    at = o + size;
    return o;
}

ID3D11Buffer *Gpu::static_buffer(Bytes &b) {
    if (b.gpu && !b.dirty) {
        return b.gpu;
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
    return b.gpu;
}

Shader *Gpu::shader(DWORD fvf, bool flat) {
    Shader &s = shaders[static_cast<uint64_t>(fvf) | static_cast<uint64_t>(flat) << 32];
    if (s.tried) {
        return s.vs ? &s : nullptr;
    }
    s.tried = true;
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

void Gpu::bind_common() {
    ID3D11Buffer *b[2] = {cu, cl};
    ctx->VSSetConstantBuffers(0, 2, b);
    ctx->PSSetConstantBuffers(0, 2, b);
    ctx->OMSetRenderTargets(1, &back_rtv, dsv);
    D3D11_RECT r = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    ctx->RSSetScissorRects(1, &r);
    bound.targets = true;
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
    auto buffer = [&](UINT size, UINT bind, ID3D11Buffer *&out) {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = size;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = bind;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &out));
    };
    bool ok = buffer(VRING, D3D11_BIND_VERTEX_BUFFER, g->vring) && buffer(IRING, D3D11_BIND_INDEX_BUFFER, g->iring) &&
              buffer(sizeof(U), D3D11_BIND_CONSTANT_BUFFER, g->cu) && buffer(sizeof(LightC) * 8, D3D11_BIND_CONSTANT_BUFFER, g->cl) &&
              buffer(32, D3D11_BIND_CONSTANT_BUFFER, g->cc);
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
    for (auto &s : g->shaders) {
        release(s.second.vs);
        release(s.second.ps);
        release(s.second.layout);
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
        return t->view;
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
            g->ctx->UpdateSubresource(t->gpu, i, nullptr, px.data(), l.w * 4, 0);
        } else {
            g->ctx->UpdateSubresource(t->gpu, i, nullptr, l.mem.data(), l.pitch, 0);
        }
    }
    t->dirty = false;
    return t->view;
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
    auto vertices = [&](const uint8_t *data, UINT bytes) {
        vb = g->vring;
        voff = g->put(g->vring, g->vat, bytes, data, VRING);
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
            ib = g->iring;
            ioff = g->put(g->iring, g->iat, n * isz, ix.mem.data() + src.start * isz, IRING);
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
            ib = g->iring;
            ioff = g->put(g->iring, g->iat, n * isz, at, IRING);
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
        ib = g->iring;
        ioff = g->put(g->iring, g->iat, static_cast<UINT>(g->fan.size() * 4), g->fan.data(), IRING);
        ifmt = DXGI_FORMAT_R32_UINT;
        cnt = static_cast<UINT>(g->fan.size());
        indexed = true;
        // The list's indices say the vertices themselves.
        first = 0;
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
    bool lit = rs[D3DRS_LIGHTING] != 0 && !l.rhw;
    DWORD mode = rs[D3DRS_FOGTABLEMODE] ? rs[D3DRS_FOGTABLEMODE] : l.rhw ? 0 : rs[D3DRS_FOGVERTEXMODE];
    uint32_t fog_mode = mode >= 1 && mode <= 3 ? mode : 0;
    LightC lc[8];
    UINT ln = 0;
    if (lit) {
        for (auto &e : lights) {
            if (!e.second.on || ln == 8) {
                continue;
            }
            const D3DLIGHT8 &x = e.second.light;
            LightC &c = lc[ln++];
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

    Shader *sh = g->shader(fvf, rs[D3DRS_SHADEMODE] == D3DSHADE_FLAT);
    if (!sh) {
        return;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (!g->have_u || std::memcmp(&u, &g->last_u, sizeof u) != 0) {
        if (SUCCEEDED(g->ctx->Map(g->cu, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &u, sizeof u);
            g->ctx->Unmap(g->cu, 0);
            g->last_u = u;
            g->have_u = true;
        }
    }
    if (ln != g->last_ln || std::memcmp(lc, g->last_l, ln * sizeof(LightC)) != 0) {
        if (SUCCEEDED(g->ctx->Map(g->cl, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, lc, ln * sizeof(LightC));
            g->ctx->Unmap(g->cl, 0);
            std::memcpy(g->last_l, lc, ln * sizeof(LightC));
            g->last_ln = ln;
        }
    }

    bool zon = rs[D3DRS_ZENABLE] != 0;
    DWORD bop = rs[D3DRS_BLENDOP] ? rs[D3DRS_BLENDOP] : 1;
    ID3D11BlendState *bs = g->blend((rs[D3DRS_ALPHABLENDENABLE] ? 1u : 0u) | (rs[D3DRS_SRCBLEND] & 15) << 1 | (rs[D3DRS_DESTBLEND] & 15) << 5 |
                                    (bop & 7) << 9 | (rs[D3DRS_COLORWRITEENABLE] & 15) << 12);
    ID3D11DepthStencilState *ds = g->depth_state((zon ? 1u : 0u) | (rs[D3DRS_ZFUNC] & 15) << 1 | (zon && rs[D3DRS_ZWRITEENABLE] ? 1u << 5 : 0u));
    DWORD bias = rs[D3DRS_ZBIAS] > 16 ? 16 : rs[D3DRS_ZBIAS];
    ID3D11RasterizerState *rsx = g->raster((rs[D3DRS_CULLMODE] & 3) | (rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? 4u : 0u) | (bias & 31) << 3);

    auto &b = g->bound;
    ID3D11DeviceContext *c = g->ctx;
    if (!b.targets) {
        g->bind_common();
    }
    if (b.vs != sh->vs) {
        c->VSSetShader(sh->vs, nullptr, 0);
        b.vs = sh->vs;
    }
    if (b.ps != sh->ps) {
        c->PSSetShader(sh->ps, nullptr, 0);
        b.ps = sh->ps;
    }
    if (b.layout != sh->layout) {
        c->IASetInputLayout(sh->layout);
        b.layout = sh->layout;
    }
    if (b.blend != bs) {
        float k[4] = {0, 0, 0, 0};
        c->OMSetBlendState(bs, k, 0xFFFFFFFF);
        b.blend = bs;
    }
    if (b.depth != ds) {
        c->OMSetDepthStencilState(ds, 0);
        b.depth = ds;
    }
    if (b.raster != rsx) {
        c->RSSetState(rsx);
        b.raster = rsx;
    }
    if (std::memcmp(b.smp, smp, sizeof smp) != 0) {
        c->PSSetSamplers(0, 4, smp);
        std::memcpy(b.smp, smp, sizeof smp);
    }
    if (std::memcmp(b.srv, srv, sizeof srv) != 0) {
        c->PSSetShaderResources(0, 4, srv);
        std::memcpy(b.srv, srv, sizeof srv);
    }
    if (b.topo != topo) {
        c->IASetPrimitiveTopology(topo);
        b.topo = topo;
    }
    if (b.vb != vb || b.vstride != stride || b.voff != voff) {
        c->IASetVertexBuffers(0, 1, &vb, &stride, &voff);
        b.vb = vb, b.vstride = stride, b.voff = voff;
    }
    if (std::memcmp(&b.vp, &vp, sizeof vp) != 0) {
        c->RSSetViewports(1, &vp);
        b.vp = vp;
    }
    if (indexed) {
        if (b.ib != ib || b.ifmt != ifmt || b.ioff != ioff) {
            c->IASetIndexBuffer(ib, ifmt, ioff);
            b.ib = ib, b.ifmt = ifmt, b.ioff = ioff;
        }
        c->DrawIndexed(cnt, first, base);
    } else {
        c->Draw(cnt, first);
    }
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
    bool drawn = false;
    for (DWORD i = 0; i < count; i++) {
        LONG x0 = rects[i].x1 < 0 ? 0 : rects[i].x1, y0 = rects[i].y1 < 0 ? 0 : rects[i].y1;
        LONG x1 = rects[i].x2 > static_cast<LONG>(g->width) ? static_cast<LONG>(g->width) : rects[i].x2;
        LONG y1 = rects[i].y2 > static_cast<LONG>(g->height) ? static_cast<LONG>(g->height) : rects[i].y2;
        if (x1 <= x0 || y1 <= y0) {
            continue;
        }
        if (x0 == 0 && y0 == 0 && x1 == static_cast<LONG>(g->width) && y1 == static_cast<LONG>(g->height)) {
            if (target) {
                g->ctx->ClearRenderTargetView(g->back_rtv, col);
            }
            if (zb || st) {
                g->ctx->ClearDepthStencilView(g->dsv, (zb ? D3D11_CLEAR_DEPTH : 0) | (st ? D3D11_CLEAR_STENCIL : 0), z, 0);
            }
            continue;
        }
        // A part: drawn over with the colour and the depth.
        if (!target && !zb) {
            continue;
        }
        float k[8] = {col[0], col[1], col[2], col[3], z, 0, 0, 0};
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(g->ctx->Map(g->cc, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, k, sizeof k);
            g->ctx->Unmap(g->cc, 0);
        }
        ID3D11DeviceContext *c = g->ctx;
        c->VSSetShader(g->clear_vs, nullptr, 0);
        c->PSSetShader(g->clear_ps, nullptr, 0);
        c->VSSetConstantBuffers(0, 1, &g->cc);
        c->PSSetConstantBuffers(0, 1, &g->cc);
        c->IASetInputLayout(nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        float none[4] = {0, 0, 0, 0};
        c->OMSetBlendState(g->blend(2 << 1 | 1 << 5 | 1 << 9 | (target ? 15u : 0u) << 12), none, 0xFFFFFFFF);
        c->OMSetDepthStencilState(g->depth_state(zb ? (1u | D3DCMP_ALWAYS << 1 | 1u << 5) : 0u), 0);
        c->RSSetState(g->raster(1));
        D3D11_VIEWPORT vp = {static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1 - x0), static_cast<float>(y1 - y0), 0, 1};
        c->RSSetViewports(1, &vp);
        D3D11_RECT r = {x0, y0, x1, y1};
        c->RSSetScissorRects(1, &r);
        c->Draw(3, 0);
        drawn = true;
    }
    if (drawn) {
        g->forget();
        g->bind_common();
        g->have_u = false;
        g->last_ln = ~0u;
    }
}

void Device::present() {
    Gpu *g = gpu;
    if (!g) {
        return;
    }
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
        gpu->targets(w, h);
        gpu->bind_common();
    }
}

} // namespace d11
} // namespace ujapi
