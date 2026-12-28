// IDirect3D8: the adapter (Direct3D 11's, through DXGI, or Vulkan's
// device), its modes (the display's), what it can do (a fixed-function
// device), CreateDevice.
#include "d3d8.h"
#include "../hook/patch.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace ujapi {
namespace d11 {
namespace {

using create_t = HRESULT(WINAPI *)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **,
                                   D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

create_t d3d11_create() {
    static create_t c;
    static bool tried;
    if (!tried) {
        tried = true;
        if (HMODULE m = LoadLibraryW(L"d3d11.dll")) {
            c = reinterpret_cast<create_t>(reinterpret_cast<void *>(GetProcAddress(m, "D3D11CreateDevice")));
        }
    }
    return c;
}

// Feature level 10.0 or later: Shader Model 4 (the shaders' integers).
HRESULT make(ID3D11Device **dev, ID3D11DeviceContext **ctx, D3D_FEATURE_LEVEL *got) {
    create_t c = d3d11_create();
    if (!c) {
        return E_FAIL;
    }
    const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    return c(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED, want, 3, D3D11_SDK_VERSION, dev, got, ctx);
}

// Direct3D's x87 control word on the calling thread, as Direct3D 8 sets it
// without D3DCREATE_FPU_PRESERVE: single precision, rounding to nearest,
// every exception masked (players of a game together simulate alike).
void fpu_single() {
    unsigned short cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    cw = static_cast<unsigned short>((cw & ~0xF3F) | 0x3F);
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
}

std::vector<std::pair<UINT, UINT>> modes() {
    std::vector<std::pair<UINT, UINT>> m;
    DEVMODEW dm = {};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); i++) {
        if (dm.dmBitsPerPel == 32 && dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480) {
            m.push_back({dm.dmPelsWidth, dm.dmPelsHeight});
        }
    }
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) {
        m.push_back({dm.dmPelsWidth, dm.dmPelsHeight});
    }
    std::sort(m.begin(), m.end());
    m.erase(std::unique(m.begin(), m.end()), m.end());
    return m;
}

class Direct3D final : public IDirect3D8 {
  public:
    ULONG refs = 1;
    // Drawn by Vulkan (src/vk/vk.cpp), not Direct3D 11.
    bool vulkan;
    std::vector<std::pair<UINT, UINT>> list = modes();

    explicit Direct3D(bool vk) : vulkan(vk) {}

    STDMETHOD_(HRESULT, QueryInterface)(REFIID, void **out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return ++refs; }
    STDMETHOD_(ULONG, Release)() override {
        ULONG r = --refs;
        if (r == 0) {
            delete this;
        }
        return r;
    }
    STDMETHOD(RegisterSoftwareDevice)(void *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD_(UINT, GetAdapterCount)() override { return 1; }
    STDMETHOD(GetAdapterIdentifier)(UINT, DWORD, D3DADAPTER_IDENTIFIER8 *id) override {
        std::memset(id, 0, sizeof *id);
        if (vulkan) {
            std::strcpy(id->Driver, "ujapi vulkan");
            vulkan_ready(id->Description, sizeof id->Description);
            return D3D_OK;
        }
        std::strcpy(id->Driver, "ujapi d3d11");
        std::strcpy(id->Description, "Direct3D 8 on Direct3D 11 (ujapi)");
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        D3D_FEATURE_LEVEL got;
        if (SUCCEEDED(make(&dev, &ctx, &got))) {
            IDXGIDevice *xd = nullptr;
            IDXGIAdapter *xa = nullptr;
            DXGI_ADAPTER_DESC d;
            if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&xd))) && SUCCEEDED(xd->GetAdapter(&xa)) &&
                SUCCEEDED(xa->GetDesc(&d))) {
                WideCharToMultiByte(CP_ACP, 0, d.Description, -1, id->Description, sizeof id->Description - 1, nullptr, nullptr);
                id->VendorId = d.VendorId;
                id->DeviceId = d.DeviceId;
                id->SubSysId = d.SubSysId;
                id->Revision = d.Revision;
            }
            if (xa) {
                xa->Release();
            }
            if (xd) {
                xd->Release();
            }
            ctx->Release();
            dev->Release();
        }
        return D3D_OK;
    }
    STDMETHOD_(UINT, GetAdapterModeCount)(UINT) override { return static_cast<UINT>(list.size()); }
    STDMETHOD(EnumAdapterModes)(UINT, UINT i, D3DDISPLAYMODE *m) override {
        if (i >= list.size()) {
            return D3DERR_INVALIDCALL;
        }
        m->Width = list[i].first;
        m->Height = list[i].second;
        m->RefreshRate = 60;
        m->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(GetAdapterDisplayMode)(UINT, D3DDISPLAYMODE *m) override {
        DEVMODEW dm = {};
        dm.dmSize = sizeof dm;
        EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
        m->Width = dm.dmPelsWidth;
        m->Height = dm.dmPelsHeight;
        m->RefreshRate = dm.dmDisplayFrequency;
        m->Format = D3DFMT_X8R8G8B8;
        return D3D_OK;
    }
    STDMETHOD(CheckDeviceType)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, WINBOOL) override { return D3D_OK; }
    STDMETHOD(CheckDeviceFormat)(UINT, D3DDEVTYPE, D3DFORMAT, DWORD usage, D3DRESOURCETYPE, D3DFORMAT f) override {
        bool depth = f == D3DFMT_D32 || f == D3DFMT_D24S8 || f == D3DFMT_D24X8 || f == D3DFMT_D16;
        Format k;
        bool ok = usage & D3DUSAGE_DEPTHSTENCIL ? depth : format(f, k) || depth;
        return ok ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    STDMETHOD(CheckDeviceMultiSampleType)(UINT, D3DDEVTYPE, D3DFORMAT, WINBOOL, D3DMULTISAMPLE_TYPE t) override {
        return t == D3DMULTISAMPLE_NONE ? D3D_OK : D3DERR_NOTAVAILABLE;
    }
    STDMETHOD(CheckDepthStencilMatch)(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT) override { return D3D_OK; }
    STDMETHOD(GetDeviceCaps)(UINT, D3DDEVTYPE, D3DCAPS8 *c) override {
        caps(c);
        return D3D_OK;
    }
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(UINT) override { return MonitorFromWindow(nullptr, MONITOR_DEFAULTTOPRIMARY); }
    STDMETHOD(CreateDevice)(UINT, D3DDEVTYPE, HWND focus, DWORD behavior, D3DPRESENT_PARAMETERS *p, IDirect3DDevice8 **out) override {
        *out = nullptr;
        HWND window = p->hDeviceWindow ? p->hDeviceWindow : focus;
        if (!(behavior & D3DCREATE_FPU_PRESERVE)) {
            fpu_single();
        }
        if (vulkan) {
            Device *d = new Device(this, window, *p);
            if (!d->start_vulkan()) {
                d->Release();
                return D3DERR_NOTAVAILABLE;
            }
            log("vulkan: device %ux%u (windowed %d)", d->width, d->height, p->Windowed);
            *out = done(d, p);
            return D3D_OK;
        }
        ID3D11Device *dev = nullptr;
        ID3D11DeviceContext *ctx = nullptr;
        D3D_FEATURE_LEVEL got;
        if (FAILED(make(&dev, &ctx, &got))) {
            log("d3d11: CreateDevice: no Direct3D 11 device");
            return D3DERR_NOTAVAILABLE;
        }
        Device *d = new Device(this, window, *p);
        if (!d->start(dev, ctx)) {
            d->Release();
            return D3DERR_NOTAVAILABLE;
        }
        log("d3d11: device %ux%u (windowed %d), feature level %x.%x", d->width, d->height, p->Windowed, got >> 12, got >> 8 & 0xF);
        *out = done(d, p);
        return D3D_OK;
    }

    // The parameters the game gave filled as the device made them.
    static Device *done(Device *d, D3DPRESENT_PARAMETERS *p) {
        load::renderer_is_ours();
        if (p->BackBufferWidth == 0 || p->BackBufferHeight == 0) {
            p->BackBufferWidth = d->width;
            p->BackBufferHeight = d->height;
        }
        if (p->BackBufferFormat == D3DFMT_UNKNOWN) {
            p->BackBufferFormat = D3DFMT_X8R8G8B8;
        }
        return d;
    }
};

} // namespace

IDirect3D8 *create() {
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    D3D_FEATURE_LEVEL got;
    HRESULT hr = make(&dev, &ctx, &got);
    if (FAILED(hr)) {
        log("d3d11: no Direct3D 11 device of feature level 10.0 or later (0x%lx)", static_cast<unsigned long>(hr));
        return nullptr;
    }
    ctx->Release();
    dev->Release();
    HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!compiler || !GetProcAddress(compiler, "D3DCompile")) {
        log("d3d11: no d3dcompiler_47.dll");
        return nullptr;
    }
    return new Direct3D(false);
}

IDirect3D8 *create_vulkan() {
    if (!vulkan_ready(nullptr, 0)) {
        return nullptr;
    }
    return new Direct3D(true);
}

} // namespace d11
} // namespace ujapi
