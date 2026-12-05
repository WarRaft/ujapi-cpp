// IDirect3DDevice8: its state kept as Direct3D 8 has it (transforms, render
// and texture stage states, lights, material, the stream and indices),
// read by each draw (gpu.cpp). As wc3-run's src/win/d3d8/device.rs.
#include "frame.h"
#include "../hook/patch.h"

#include <cstring>

namespace ujapi {
namespace d11 {
namespace {

const D3DMATRIX IDENTITY = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};

DWORD bits(float f) {
    DWORD v;
    std::memcpy(&v, &f, 4);
    return v;
}

DWORD rs_default(DWORD s) {
    switch (s) {
    case D3DRS_ZENABLE:
        return D3DZB_TRUE;
    case D3DRS_FILLMODE:
        return D3DFILL_SOLID;
    case D3DRS_SHADEMODE:
        return D3DSHADE_GOURAUD;
    case D3DRS_ZWRITEENABLE:
        return TRUE;
    case D3DRS_SRCBLEND:
        return D3DBLEND_ONE;
    case D3DRS_DESTBLEND:
        return D3DBLEND_ZERO;
    case D3DRS_CULLMODE:
        return D3DCULL_CCW;
    case D3DRS_ZFUNC:
        return D3DCMP_LESSEQUAL;
    case D3DRS_ALPHAFUNC:
        return D3DCMP_ALWAYS;
    case D3DRS_FOGEND:
    case D3DRS_FOGDENSITY:
        return bits(1.0f);
    case D3DRS_TEXTUREFACTOR:
        return 0xFFFFFFFF;
    case D3DRS_CLIPPING:
    case D3DRS_LIGHTING:
    case D3DRS_COLORVERTEX:
    case D3DRS_LOCALVIEWER:
        return TRUE;
    case D3DRS_DIFFUSEMATERIALSOURCE:
        return D3DMCS_COLOR1;
    case D3DRS_SPECULARMATERIALSOURCE:
        return D3DMCS_COLOR2;
    case D3DRS_COLORWRITEENABLE:
        return 0xF;
    case D3DRS_BLENDOP:
        return D3DBLENDOP_ADD;
    default:
        return 0;
    }
}

DWORD tss_default(DWORD stage, DWORD t) {
    switch (t) {
    case D3DTSS_COLOROP:
        return stage == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
    case D3DTSS_COLORARG1:
    case D3DTSS_ALPHAARG1:
        return D3DTA_TEXTURE;
    case D3DTSS_COLORARG2:
    case D3DTSS_ALPHAARG2:
        return D3DTA_CURRENT;
    case D3DTSS_ALPHAOP:
        return stage == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
    case D3DTSS_TEXCOORDINDEX:
        return stage;
    case D3DTSS_ADDRESSU:
    case D3DTSS_ADDRESSV:
    case D3DTSS_ADDRESSW:
        return D3DTADDRESS_WRAP;
    case D3DTSS_MAGFILTER:
    case D3DTSS_MINFILTER:
        return D3DTEXF_POINT;
    case D3DTSS_MAXANISOTROPY:
        return 1;
    default:
        return 0;
    }
}

template <class T> void hold(T *&slot, T *v) {
    if (v) {
        v->AddRef();
    }
    if (slot) {
        slot->Release();
    }
    slot = v;
}

} // namespace

// D3DCAPS8 of a fixed-function device with no shaders (the game then
// draws with vertex formats and skins on the CPU): wc3-run's.
void caps(D3DCAPS8 *c) {
    auto f = [](float x) { return bits(x); };
    const DWORD v[53] = {1,          0,        0x20000,    0,         0,         0x80000001, 0,          0x90650, 0x8F2, 0x00336191, 0xFF,
                         0x1FFF,     0x1FFF,   0xFF,       0x84208,   0x4405,    0x03030700, 0x03030700, 0,       0x3F,  0,          0x1F,
                         4096,       4096,     0,          8192,      4096,      16,         f(1e10f),   f(-1e8f), f(-1e8f), f(1e8f), f(1e8f),
                         f(0.0f),    0xFF,     8,          0x03FFFFFF, 8,        4,          0x3B,       8,       6,     0,          0,
                         f(64.0f),   0xFFFFF,  0xFFFFF,    1,         256,       0,          0,          0,       f(0.0f)};
    std::memset(c, 0, sizeof *c);
    std::memcpy(c, v, sizeof v < sizeof *c ? sizeof v : sizeof *c);
}

Device::Device(IDirect3D8 *d3d, HWND window, const D3DPRESENT_PARAMETERS &p) : d3d(d3d), window(window), params(p) {
    d3d->AddRef();
    width = p.BackBufferWidth;
    height = p.BackBufferHeight;
    if (width == 0 || height == 0) {
        RECT r;
        GetClientRect(window, &r);
        width = r.right - r.left;
        height = r.bottom - r.top;
    }
    width = width ? width : 1;
    height = height ? height : 1;
    world = view = projection = IDENTITY;
    for (auto &t : tex) {
        t = IDENTITY;
    }
    viewport = {0, 0, width, height, 0, 1};
    for (DWORD s = 0; s < 256; s++) {
        rs[s] = rs_default(s);
    }
    for (DWORD s = 0; s < 8; s++) {
        for (DWORD t = 0; t < 32; t++) {
            tss[s][t] = tss_default(s, t);
        }
    }
    back = new Surface(this, D3DFMT_X8R8G8B8, D3DUSAGE_RENDERTARGET, nullptr, 0, width, height);
    depth = new Surface(this, D3DFMT_D24S8, D3DUSAGE_DEPTHSTENCIL, nullptr, 0, width, height);
}

Device::~Device() {
    for (auto &t : textures) {
        hold<IDirect3DBaseTexture8>(t, nullptr);
    }
    hold<VertexBuffer>(stream, nullptr);
    hold<IndexBuffer>(indices, nullptr);
    if (back) {
        back->Release();
    }
    if (depth) {
        depth->Release();
    }
    if (gpu) {
        gpu->destroy();
    }
    d3d->Release();
}

void Device::cover() {
    // Full screen asked: a window without borders over its monitor (the
    // display's mode kept, the picture stretched over it).
    if (!params.Windowed) {
        MONITORINFO mi = {};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
}

bool Device::start(ID3D11Device *d, ID3D11DeviceContext *c) {
    cover();
    gpu = d3d11_backend(this, d, c);
    return gpu != nullptr;
}

bool Device::start_vulkan() {
    cover();
    gpu = vulkan_backend(this);
    return gpu != nullptr;
}

ULONG Device::Release() {
    ULONG r = --refs;
    if (r == 0) {
        delete this;
    }
    return r;
}

HRESULT Device::GetDirect3D(IDirect3D8 **out) {
    d3d->AddRef();
    *out = d3d;
    return D3D_OK;
}

HRESULT Device::GetDeviceCaps(D3DCAPS8 *c) {
    caps(c);
    return D3D_OK;
}

HRESULT Device::GetDisplayMode(D3DDISPLAYMODE *m) {
    m->Width = width;
    m->Height = height;
    m->RefreshRate = 60;
    m->Format = D3DFMT_X8R8G8B8;
    return D3D_OK;
}

HRESULT Device::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *p) {
    p->AdapterOrdinal = 0;
    p->DeviceType = D3DDEVTYPE_HAL;
    p->hFocusWindow = window;
    p->BehaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
    return D3D_OK;
}

HRESULT Device::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain8 **) {
    log("d3d11: CreateAdditionalSwapChain (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::Reset(D3DPRESENT_PARAMETERS *p) {
    params = *p;
    UINT w = p->BackBufferWidth, h = p->BackBufferHeight;
    if (w == 0 || h == 0) {
        RECT r;
        GetClientRect(window, &r);
        w = r.right - r.left;
        h = r.bottom - r.top;
    }
    if (w && h && (w != width || h != height)) {
        width = w;
        height = h;
        back->own = level(D3DFMT_X8R8G8B8, w, h);
        depth->own = level(D3DFMT_D24S8, w, h);
        resize(w, h);
    }
    viewport = {0, 0, width, height, 0, 1};
    log("d3d11: Reset %ux%u", width, height);
    return D3D_OK;
}

HRESULT Device::Present(const RECT *, const RECT *, HWND, const RGNDATA *) {
    present();
    return D3D_OK;
}

HRESULT Device::GetBackBuffer(UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface8 **out) {
    back->AddRef();
    *out = back;
    return D3D_OK;
}

HRESULT Device::GetRasterStatus(D3DRASTER_STATUS *s) {
    s->InVBlank = FALSE;
    s->ScanLine = 0;
    return D3D_OK;
}

void Device::GetGammaRamp(D3DGAMMARAMP *ramp) {
    for (int i = 0; i < 256; i++) {
        ramp->red[i] = ramp->green[i] = ramp->blue[i] = static_cast<WORD>(i * 257);
    }
}

HRESULT Device::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL, IDirect3DTexture8 **out) {
    Format k;
    if (!format(fmt, k) || w == 0 || h == 0) {
        log("d3d11: CreateTexture %ux%u format 0x%x (not done)", w, h, static_cast<unsigned>(fmt));
        return D3DERR_INVALIDCALL;
    }
    *out = new Texture(this, w, h, levels, usage, fmt);
    return D3D_OK;
}

HRESULT Device::CreateVolumeTexture(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture8 **) {
    log("d3d11: CreateVolumeTexture (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::CreateCubeTexture(UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture8 **) {
    log("d3d11: CreateCubeTexture (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::CreateVertexBuffer(UINT size, DWORD usage, DWORD fvf, D3DPOOL, IDirect3DVertexBuffer8 **out) {
    *out = new VertexBuffer(this, size, usage, fvf);
    return D3D_OK;
}

HRESULT Device::CreateIndexBuffer(UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL, IDirect3DIndexBuffer8 **out) {
    *out = new IndexBuffer(this, size, usage, fmt);
    return D3D_OK;
}

HRESULT Device::CreateRenderTarget(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, WINBOOL, IDirect3DSurface8 **) {
    log("d3d11: CreateRenderTarget (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, IDirect3DSurface8 **out) {
    *out = new Surface(this, fmt, D3DUSAGE_DEPTHSTENCIL, nullptr, 0, w, h);
    return D3D_OK;
}

HRESULT Device::CreateImageSurface(UINT w, UINT h, D3DFORMAT fmt, IDirect3DSurface8 **out) {
    *out = new Surface(this, fmt, 0, nullptr, 0, w, h);
    return D3D_OK;
}

HRESULT Device::CopyRects(IDirect3DSurface8 *, const RECT *, UINT, IDirect3DSurface8 *, const POINT *) {
    log("d3d11: CopyRects (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::UpdateTexture(IDirect3DBaseTexture8 *, IDirect3DBaseTexture8 *) {
    log("d3d11: UpdateTexture (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::GetFrontBuffer(IDirect3DSurface8 *) {
    log("d3d11: GetFrontBuffer (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::SetRenderTarget(IDirect3DSurface8 *target, IDirect3DSurface8 *) {
    if (target && target != back) {
        log("d3d11: SetRenderTarget: not the back buffer (not done)");
    }
    return D3D_OK;
}

HRESULT Device::GetRenderTarget(IDirect3DSurface8 **out) {
    back->AddRef();
    *out = back;
    return D3D_OK;
}

HRESULT Device::GetDepthStencilSurface(IDirect3DSurface8 **out) {
    depth->AddRef();
    *out = depth;
    return D3D_OK;
}

HRESULT Device::Clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD) {
    clear(count, rects, flags, color, z);
    return D3D_OK;
}

namespace {

D3DMATRIX *transform(Device *d, D3DTRANSFORMSTATETYPE s) {
    if (s == D3DTS_VIEW) {
        return &d->view;
    }
    if (s == D3DTS_PROJECTION) {
        return &d->projection;
    }
    if (s == D3DTS_WORLD) {
        return &d->world;
    }
    if (s >= D3DTS_TEXTURE0 && s <= D3DTS_TEXTURE7) {
        return &d->tex[s - D3DTS_TEXTURE0];
    }
    return nullptr;
}

} // namespace

HRESULT Device::SetTransform(D3DTRANSFORMSTATETYPE s, const D3DMATRIX *m) {
    if (D3DMATRIX *t = transform(this, s)) {
        *t = *m;
    }
    return D3D_OK;
}

HRESULT Device::GetTransform(D3DTRANSFORMSTATETYPE s, D3DMATRIX *m) {
    D3DMATRIX *t = transform(this, s);
    *m = t ? *t : IDENTITY;
    return D3D_OK;
}

HRESULT Device::MultiplyTransform(D3DTRANSFORMSTATETYPE s, const D3DMATRIX *m) {
    if (D3DMATRIX *t = transform(this, s)) {
        D3DMATRIX r;
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                r.m[i][j] = m->m[i][0] * t->m[0][j] + m->m[i][1] * t->m[1][j] + m->m[i][2] * t->m[2][j] + m->m[i][3] * t->m[3][j];
            }
        }
        *t = r;
    }
    return D3D_OK;
}

HRESULT Device::SetViewport(const D3DVIEWPORT8 *v) {
    viewport = *v;
    return D3D_OK;
}

HRESULT Device::GetViewport(D3DVIEWPORT8 *v) {
    *v = viewport;
    return D3D_OK;
}

HRESULT Device::SetMaterial(const D3DMATERIAL8 *m) {
    material = *m;
    return D3D_OK;
}

HRESULT Device::GetMaterial(D3DMATERIAL8 *m) {
    *m = material;
    return D3D_OK;
}

HRESULT Device::SetLight(DWORD i, const D3DLIGHT8 *l) {
    lights[i].light = *l;
    return D3D_OK;
}

HRESULT Device::GetLight(DWORD i, D3DLIGHT8 *l) {
    auto it = lights.find(i);
    if (it == lights.end()) {
        return D3DERR_INVALIDCALL;
    }
    *l = it->second.light;
    return D3D_OK;
}

HRESULT Device::LightEnable(DWORD i, WINBOOL on) {
    auto it = lights.find(i);
    if (it == lights.end()) {
        // A light enabled before it's set: D3D's default (white, down).
        Light d;
        std::memset(&d.light, 0, sizeof d.light);
        d.light.Type = D3DLIGHT_DIRECTIONAL;
        d.light.Diffuse = {1, 1, 1, 0};
        d.light.Direction = {0, 0, 1};
        it = lights.emplace(i, d).first;
    }
    it->second.on = on != FALSE;
    return D3D_OK;
}

HRESULT Device::GetLightEnable(DWORD i, WINBOOL *on) {
    auto it = lights.find(i);
    if (it == lights.end()) {
        return D3DERR_INVALIDCALL;
    }
    *on = it->second.on;
    return D3D_OK;
}

HRESULT Device::GetClipPlane(DWORD, float *p) {
    p[0] = p[1] = p[2] = p[3] = 0;
    return D3D_OK;
}

HRESULT Device::SetRenderState(D3DRENDERSTATETYPE s, DWORD v) {
    if (s < 256) {
        rs[s] = v;
    }
    return D3D_OK;
}

HRESULT Device::GetRenderState(D3DRENDERSTATETYPE s, DWORD *v) {
    *v = s < 256 ? rs[s] : 0;
    return D3D_OK;
}

HRESULT Device::EndStateBlock(DWORD *token) {
    *token = ++state_blocks;
    return D3D_OK;
}

HRESULT Device::CreateStateBlock(D3DSTATEBLOCKTYPE, DWORD *token) {
    *token = ++state_blocks;
    return D3D_OK;
}

HRESULT Device::GetClipStatus(D3DCLIPSTATUS8 *s) {
    std::memset(s, 0, sizeof *s);
    return D3D_OK;
}

HRESULT Device::GetTexture(DWORD stage, IDirect3DBaseTexture8 **out) {
    *out = stage < 8 ? textures[stage] : nullptr;
    if (*out) {
        (*out)->AddRef();
    }
    return D3D_OK;
}

HRESULT Device::SetTexture(DWORD stage, IDirect3DBaseTexture8 *t) {
    if (stage < 8) {
        hold(textures[stage], t);
    }
    return D3D_OK;
}

HRESULT Device::GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD *v) {
    *v = stage < 8 && t < 32 ? tss[stage][t] : 0;
    return D3D_OK;
}

HRESULT Device::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
    if (stage < 8 && t < 32) {
        tss[stage][t] = v;
    }
    return D3D_OK;
}

HRESULT Device::ValidateDevice(DWORD *passes) {
    *passes = 1;
    return D3D_OK;
}

HRESULT Device::GetCurrentTexturePalette(UINT *p) {
    *p = 0;
    return D3D_OK;
}

HRESULT Device::DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count) {
    Source s = {Source::STREAM};
    s.start = start;
    draw(type, count, s);
    return D3D_OK;
}

HRESULT Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, UINT min, UINT num, UINT start, UINT count) {
    Source s = {Source::INDEXED};
    s.min = min;
    s.num = num;
    s.start = start;
    draw(type, count, s);
    return D3D_OK;
}

HRESULT Device::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride) {
    Source s = {Source::UP};
    s.data = data;
    s.stride = stride;
    draw(type, count, s);
    return D3D_OK;
}

HRESULT Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT min, UINT num, UINT count, const void *indices, D3DFORMAT fmt, const void *data,
                                       UINT stride) {
    Source s = {Source::INDEXED_UP};
    s.min = min;
    s.num = num;
    s.indices = indices;
    s.wide = fmt == D3DFMT_INDEX32;
    s.data = data;
    s.stride = stride;
    draw(type, count, s);
    return D3D_OK;
}

HRESULT Device::ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer8 *, DWORD) {
    log("d3d11: ProcessVertices (not done)");
    return D3DERR_INVALIDCALL;
}

HRESULT Device::SetStreamSource(UINT n, IDirect3DVertexBuffer8 *vb, UINT stride) {
    if (n == 0) {
        hold(stream, static_cast<VertexBuffer *>(vb));
        stream_stride = stride;
    }
    return D3D_OK;
}

HRESULT Device::GetStreamSource(UINT n, IDirect3DVertexBuffer8 **vb, UINT *stride) {
    *vb = n == 0 ? stream : nullptr;
    *stride = n == 0 ? stream_stride : 0;
    if (*vb) {
        (*vb)->AddRef();
    }
    return D3D_OK;
}

HRESULT Device::SetIndices(IDirect3DIndexBuffer8 *ib, UINT base) {
    hold(indices, static_cast<IndexBuffer *>(ib));
    base_vertex = base;
    return D3D_OK;
}

HRESULT Device::GetIndices(IDirect3DIndexBuffer8 **ib, UINT *base) {
    *ib = indices;
    *base = base_vertex;
    if (*ib) {
        (*ib)->AddRef();
    }
    return D3D_OK;
}

} // namespace d11
} // namespace ujapi
