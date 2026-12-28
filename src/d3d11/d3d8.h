// Direct3D 8 on Direct3D 11: the game's device, its textures, surfaces and
// buffers as objects of ours (d3d8.h's interfaces), drawn by Direct3D 11
// as wc3-run draws them by wgpu (its src/win/d3d8): the fixed-function
// pipeline as shaders (ffp.cpp), the pixels and vertices kept in our
// memory and copied to the GPU when they change (gpu.cpp).
#pragma once

#include <windows.h>

#include <d3d8.h>
// d3d8types.h's D3DCOLORVALUE: DXGI's then not made again.
#define D3DCOLORVALUE_DEFINED
#include <d3d11.h>
#include <dxgi.h>

#include "../load/pictures.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ujapi {
namespace d11 {

// The Direct3D 8 object, if Direct3D 11 (feature level 10.0 or later) and
// the shader compiler are here; nullptr otherwise (logged).
IDirect3D8 *create();
// The same drawn by Vulkan (1.1 or later), if it's here (src/vk/vk.cpp).
IDirect3D8 *create_vulkan();
// Vulkan's instance made and a device chosen (its name copied to name).
bool vulkan_ready(char *name, size_t size);

class Device;

// A texture's level, or a surface's own pixels.
struct Level {
    std::vector<uint8_t> mem;
    UINT pitch = 0, w = 0, h = 0;
    // A picture a thread is putting in `mem` (src/load/pictures.cpp): waited
    // for before `mem` is read, written or freed.
    std::shared_ptr<load::Picture> picture;
    void ready() {
        if (picture) {
            load::wait(*picture);
            picture = nullptr;
        }
    }
};

// Bytes a pixel (0: DXT, blocks of 4x4), a DXT block's bytes.
struct Format {
    UINT bytes;
    UINT block;
};
bool format(D3DFORMAT f, Format &out);
Level level(D3DFORMAT f, UINT w, UINT h);

// IUnknown and IDirect3DResource8's methods, counted references.
#define UJAPI_RESOURCE(TYPE)                                                                                                                        \
    ULONG refs = 1;                                                                                                                                 \
    Device *dev;                                                                                                                                    \
    STDMETHOD_(HRESULT, QueryInterface)(REFIID, void **out) override {                                                                              \
        *out = nullptr;                                                                                                                             \
        return E_NOINTERFACE;                                                                                                                       \
    }                                                                                                                                               \
    STDMETHOD_(ULONG, AddRef)() override { return ++refs; }                                                                                         \
    STDMETHOD_(ULONG, Release)() override {                                                                                                         \
        ULONG r = --refs;                                                                                                                           \
        if (r == 0) {                                                                                                                               \
            delete this;                                                                                                                            \
        }                                                                                                                                           \
        return r;                                                                                                                                   \
    }                                                                                                                                               \
    STDMETHOD(GetDevice)(IDirect3DDevice8 * *out) override;                                                                                         \
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) override { return D3D_OK; }                                                      \
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) override { return D3DERR_NOTFOUND; }                                                        \
    STDMETHOD(FreePrivateData)(REFGUID) override { return D3D_OK; }                                                                                 \
    STDMETHOD_(DWORD, SetPriority)(DWORD) override { return 0; }                                                                                    \
    STDMETHOD_(DWORD, GetPriority)() override { return 0; }                                                                                         \
    STDMETHOD_(void, PreLoad)() override {}                                                                                                         \
    STDMETHOD_(D3DRESOURCETYPE, GetType)() override { return TYPE; }

class Texture final : public IDirect3DTexture8 {
  public:
    UJAPI_RESOURCE(D3DRTYPE_TEXTURE)
    D3DFORMAT fmt;
    DWORD usage;
    std::vector<Level> levels;
    // Changed since the GPU's copy was made.
    bool dirty = true;
    // Its GPU copy, the renderer's (Direct3D 11's texture and view, Vulkan's
    // image): counted references.
    IUnknown *gpu = nullptr;
    IUnknown *view = nullptr;
    // Its GPU copy's format (DXT as BC, the rest as BGRA8).
    uint32_t gpu_format = 0;
    // The batch its GPU copy was last drawn in.
    uint64_t batch = 0;
    // The game's fog of war (its shadows in it too): copied without them
    // when the shadows are ours.
    bool fog = false;

    Texture(Device *d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt);
    ~Texture();
    STDMETHOD_(DWORD, SetLOD)(DWORD) override { return 0; }
    STDMETHOD_(DWORD, GetLOD)() override { return 0; }
    STDMETHOD_(DWORD, GetLevelCount)() override { return static_cast<DWORD>(levels.size()); }
    STDMETHOD(GetLevelDesc)(UINT level, D3DSURFACE_DESC *desc) override;
    STDMETHOD(GetSurfaceLevel)(UINT level, IDirect3DSurface8 **out) override;
    STDMETHOD(LockRect)(UINT level, D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags) override;
    STDMETHOD(UnlockRect)(UINT level) override;
    STDMETHOD(AddDirtyRect)(const RECT *) override;
};

// A surface: a texture's level, or pixels of its own (an image surface,
// the back buffer and the depth buffer as the game sees them).
class Surface final : public IDirect3DSurface8 {
  public:
    ULONG refs = 1;
    Device *dev;
    D3DFORMAT fmt;
    DWORD usage;
    Texture *of = nullptr;
    UINT index = 0;
    Level own;

    Surface(Device *d, D3DFORMAT fmt, DWORD usage, Texture *of, UINT index, UINT w, UINT h);
    ~Surface();
    Level &pixels() { return of ? of->levels[index] : own; }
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
    STDMETHOD(GetDevice)(IDirect3DDevice8 **out) override;
    STDMETHOD(SetPrivateData)(REFGUID, const void *, DWORD, DWORD) override { return D3D_OK; }
    STDMETHOD(GetPrivateData)(REFGUID, void *, DWORD *) override { return D3DERR_NOTFOUND; }
    STDMETHOD(FreePrivateData)(REFGUID) override { return D3D_OK; }
    STDMETHOD(GetContainer)(REFIID, void **out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD(GetDesc)(D3DSURFACE_DESC *desc) override;
    STDMETHOD(LockRect)(D3DLOCKED_RECT *locked, const RECT *rect, DWORD flags) override;
    STDMETHOD(UnlockRect)() override;
};

// A vertex or index buffer's bytes, its GPU copy (a static one's: a
// dynamic one's vertices are copied with each draw).
struct Bytes {
    std::vector<uint8_t> mem;
    DWORD usage;
    DWORD fvf_or_format;
    bool dirty = true;
    // Its GPU copy, the renderer's.
    IUnknown *gpu = nullptr;
    // The batch its GPU copy was last drawn in.
    uint64_t batch = 0;
    ~Bytes();
    bool dynamic() const { return (usage & D3DUSAGE_DYNAMIC) != 0; }
};

class VertexBuffer final : public IDirect3DVertexBuffer8 {
  public:
    UJAPI_RESOURCE(D3DRTYPE_VERTEXBUFFER)
    Bytes b;
    VertexBuffer(Device *d, UINT size, DWORD usage, DWORD fvf);
    ~VertexBuffer();
    STDMETHOD(Lock)(UINT offset, UINT size, BYTE **data, DWORD flags) override;
    STDMETHOD(Unlock)() override { return D3D_OK; }
    STDMETHOD(GetDesc)(D3DVERTEXBUFFER_DESC *desc) override;
};

class IndexBuffer final : public IDirect3DIndexBuffer8 {
  public:
    UJAPI_RESOURCE(D3DRTYPE_INDEXBUFFER)
    Bytes b;
    IndexBuffer(Device *d, UINT size, DWORD usage, D3DFORMAT fmt);
    ~IndexBuffer();
    STDMETHOD(Lock)(UINT offset, UINT size, BYTE **data, DWORD flags) override;
    STDMETHOD(Unlock)() override { return D3D_OK; }
    STDMETHOD(GetDesc)(D3DINDEXBUFFER_DESC *desc) override;
    bool wide() const { return b.fvf_or_format == D3DFMT_INDEX32; }
};

// Where a draw's vertices (and indices) are.
struct Source {
    enum Kind { STREAM, INDEXED, UP, INDEXED_UP } kind;
    UINT start = 0, min = 0, num = 0;
    const void *data = nullptr, *indices = nullptr;
    UINT stride = 0;
    bool wide = false;
};

struct Light {
    D3DLIGHT8 light;
    bool on = false;
};

// The renderer (frame.h).
class Backend;

class Device final : public IDirect3DDevice8 {
  public:
    ULONG refs = 1;
    IDirect3D8 *d3d;
    HWND window;
    D3DPRESENT_PARAMETERS params;
    UINT width, height;
    D3DMATRIX world, view, projection, tex[8];
    D3DVIEWPORT8 viewport;
    DWORD rs[256];
    DWORD tss[8][32];
    IDirect3DBaseTexture8 *textures[8] = {};
    std::map<DWORD, Light> lights;
    D3DMATERIAL8 material = {};
    DWORD fvf = 0;
    VertexBuffer *stream = nullptr;
    UINT stream_stride = 0;
    IndexBuffer *indices = nullptr;
    UINT base_vertex = 0;
    Surface *back = nullptr, *depth = nullptr;
    DWORD state_blocks = 0;
    Backend *gpu = nullptr;

    Device(IDirect3D8 *d3d, HWND window, const D3DPRESENT_PARAMETERS &p);
    ~Device();
    // The renderer on the window: Direct3D 11's device, or Vulkan's; false:
    // not made (logged).
    bool start(ID3D11Device *d, ID3D11DeviceContext *c);
    bool start_vulkan();
    // Full screen asked: the window made to cover its monitor.
    void cover();
    void draw(D3DPRIMITIVETYPE type, UINT count, const Source &src);
    void clear(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z);
    void present();
    void resize(UINT w, UINT h);

    STDMETHOD_(HRESULT, QueryInterface)(REFIID, void **out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return ++refs; }
    STDMETHOD_(ULONG, Release)() override;
    STDMETHOD(TestCooperativeLevel)() override { return D3D_OK; }
    STDMETHOD_(UINT, GetAvailableTextureMem)() override { return 512u << 20; }
    STDMETHOD(ResourceManagerDiscardBytes)(DWORD) override { return D3D_OK; }
    STDMETHOD(GetDirect3D)(IDirect3D8 **out) override;
    STDMETHOD(GetDeviceCaps)(D3DCAPS8 *caps) override;
    STDMETHOD(GetDisplayMode)(D3DDISPLAYMODE *mode) override;
    STDMETHOD(GetCreationParameters)(D3DDEVICE_CREATION_PARAMETERS *p) override;
    STDMETHOD(SetCursorProperties)(UINT, UINT, IDirect3DSurface8 *) override { return D3D_OK; }
    STDMETHOD_(void, SetCursorPosition)(UINT, UINT, DWORD) override {}
    STDMETHOD_(WINBOOL, ShowCursor)(WINBOOL) override { return FALSE; }
    STDMETHOD(CreateAdditionalSwapChain)(D3DPRESENT_PARAMETERS *, IDirect3DSwapChain8 **) override;
    STDMETHOD(Reset)(D3DPRESENT_PARAMETERS *p) override;
    STDMETHOD(Present)(const RECT *, const RECT *, HWND, const RGNDATA *) override;
    STDMETHOD(GetBackBuffer)(UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface8 **out) override;
    STDMETHOD(GetRasterStatus)(D3DRASTER_STATUS *s) override;
    STDMETHOD_(void, SetGammaRamp)(DWORD, const D3DGAMMARAMP *) override {}
    STDMETHOD_(void, GetGammaRamp)(D3DGAMMARAMP *ramp) override;
    STDMETHOD(CreateTexture)(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL, IDirect3DTexture8 **out) override;
    STDMETHOD(CreateVolumeTexture)(UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture8 **) override;
    STDMETHOD(CreateCubeTexture)(UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture8 **) override;
    STDMETHOD(CreateVertexBuffer)(UINT size, DWORD usage, DWORD fvf, D3DPOOL, IDirect3DVertexBuffer8 **out) override;
    STDMETHOD(CreateIndexBuffer)(UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL, IDirect3DIndexBuffer8 **out) override;
    STDMETHOD(CreateRenderTarget)(UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, WINBOOL, IDirect3DSurface8 **) override;
    STDMETHOD(CreateDepthStencilSurface)(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE, IDirect3DSurface8 **out) override;
    STDMETHOD(CreateImageSurface)(UINT w, UINT h, D3DFORMAT fmt, IDirect3DSurface8 **out) override;
    STDMETHOD(CopyRects)(IDirect3DSurface8 *, const RECT *, UINT, IDirect3DSurface8 *, const POINT *) override;
    STDMETHOD(UpdateTexture)(IDirect3DBaseTexture8 *, IDirect3DBaseTexture8 *) override;
    STDMETHOD(GetFrontBuffer)(IDirect3DSurface8 *) override;
    STDMETHOD(SetRenderTarget)(IDirect3DSurface8 *target, IDirect3DSurface8 *depth) override;
    STDMETHOD(GetRenderTarget)(IDirect3DSurface8 **out) override;
    STDMETHOD(GetDepthStencilSurface)(IDirect3DSurface8 **out) override;
    STDMETHOD(BeginScene)() override { return D3D_OK; }
    STDMETHOD(EndScene)() override { return D3D_OK; }
    STDMETHOD(Clear)(DWORD count, const D3DRECT *rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override;
    STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *m) override;
    STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE state, D3DMATRIX *m) override;
    STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE state, const D3DMATRIX *m) override;
    STDMETHOD(SetViewport)(const D3DVIEWPORT8 *v) override;
    STDMETHOD(GetViewport)(D3DVIEWPORT8 *v) override;
    STDMETHOD(SetMaterial)(const D3DMATERIAL8 *m) override;
    STDMETHOD(GetMaterial)(D3DMATERIAL8 *m) override;
    STDMETHOD(SetLight)(DWORD index, const D3DLIGHT8 *l) override;
    STDMETHOD(GetLight)(DWORD index, D3DLIGHT8 *l) override;
    STDMETHOD(LightEnable)(DWORD index, WINBOOL on) override;
    STDMETHOD(GetLightEnable)(DWORD index, WINBOOL *on) override;
    STDMETHOD(SetClipPlane)(DWORD, const float *) override { return D3D_OK; }
    STDMETHOD(GetClipPlane)(DWORD, float *plane) override;
    STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE s, DWORD v) override;
    STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE s, DWORD *v) override;
    STDMETHOD(BeginStateBlock)() override { return D3D_OK; }
    STDMETHOD(EndStateBlock)(DWORD *token) override;
    STDMETHOD(ApplyStateBlock)(DWORD) override { return D3D_OK; }
    STDMETHOD(CaptureStateBlock)(DWORD) override { return D3D_OK; }
    STDMETHOD(DeleteStateBlock)(DWORD) override { return D3D_OK; }
    STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE, DWORD *token) override;
    STDMETHOD(SetClipStatus)(const D3DCLIPSTATUS8 *) override { return D3D_OK; }
    STDMETHOD(GetClipStatus)(D3DCLIPSTATUS8 *s) override;
    STDMETHOD(GetTexture)(DWORD stage, IDirect3DBaseTexture8 **out) override;
    STDMETHOD(SetTexture)(DWORD stage, IDirect3DBaseTexture8 *t) override;
    STDMETHOD(GetTextureStageState)(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD *v) override;
    STDMETHOD(SetTextureStageState)(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) override;
    STDMETHOD(ValidateDevice)(DWORD *passes) override;
    STDMETHOD(GetInfo)(DWORD, void *, DWORD) override { return S_FALSE; }
    STDMETHOD(SetPaletteEntries)(UINT, const PALETTEENTRY *) override { return D3D_OK; }
    STDMETHOD(GetPaletteEntries)(UINT, PALETTEENTRY *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(SetCurrentTexturePalette)(UINT) override { return D3D_OK; }
    STDMETHOD(GetCurrentTexturePalette)(UINT *p) override;
    STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE type, UINT start, UINT count) override;
    STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE type, UINT min, UINT num, UINT start, UINT count) override;
    STDMETHOD(DrawPrimitiveUP)(D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride) override;
    STDMETHOD(DrawIndexedPrimitiveUP)(D3DPRIMITIVETYPE type, UINT min, UINT num, UINT count, const void *indices, D3DFORMAT fmt,
                                      const void *data, UINT stride) override;
    STDMETHOD(ProcessVertices)(UINT, UINT, UINT, IDirect3DVertexBuffer8 *, DWORD) override;
    STDMETHOD(CreateVertexShader)(const DWORD *, const DWORD *, DWORD *, DWORD) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(SetVertexShader)(DWORD handle) override {
        fvf = handle;
        return D3D_OK;
    }
    STDMETHOD(GetVertexShader)(DWORD *handle) override {
        *handle = fvf;
        return D3D_OK;
    }
    STDMETHOD(DeleteVertexShader)(DWORD) override { return D3D_OK; }
    STDMETHOD(SetVertexShaderConstant)(DWORD, const void *, DWORD) override { return D3D_OK; }
    STDMETHOD(GetVertexShaderConstant)(DWORD, void *, DWORD) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(GetVertexShaderDeclaration)(DWORD, void *, DWORD *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(GetVertexShaderFunction)(DWORD, void *, DWORD *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(SetStreamSource)(UINT n, IDirect3DVertexBuffer8 *vb, UINT stride) override;
    STDMETHOD(GetStreamSource)(UINT n, IDirect3DVertexBuffer8 **vb, UINT *stride) override;
    STDMETHOD(SetIndices)(IDirect3DIndexBuffer8 *ib, UINT base) override;
    STDMETHOD(GetIndices)(IDirect3DIndexBuffer8 **ib, UINT *base) override;
    STDMETHOD(CreatePixelShader)(const DWORD *, DWORD *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(SetPixelShader)(DWORD) override { return D3D_OK; }
    STDMETHOD(GetPixelShader)(DWORD *h) override {
        *h = 0;
        return D3D_OK;
    }
    STDMETHOD(DeletePixelShader)(DWORD) override { return D3D_OK; }
    STDMETHOD(SetPixelShaderConstant)(DWORD, const void *, DWORD) override { return D3D_OK; }
    STDMETHOD(GetPixelShaderConstant)(DWORD, void *, DWORD) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(GetPixelShaderFunction)(DWORD, void *, DWORD *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(DrawRectPatch)(UINT, const float *, const D3DRECTPATCH_INFO *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(DrawTriPatch)(UINT, const float *, const D3DTRIPATCH_INFO *) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(DeletePatch)(UINT) override { return D3D_OK; }
};

// Shadows of our own (the sun's, gpu.cpp): on (the game's units' round
// ones then off), and how much of the sun a shadow takes (0 to 1).
void set_shadows(bool on, float strength);
// Reflections on the game's water (its stage known: src/hook/stages.cpp).
void set_reflections(bool on);
// Ambient occlusion and contact shadows (with our shadows; how far towards
// the sun they look, world units, 8 to 64): the world's opaque stages'
// (src/hook/stages.cpp).
void set_ao(bool ssao, bool contact, float contact_length);
bool shadows();
// Which way our shadows fall (the last frame's sun, its light's way in the
// world); false: we draw none.
bool shadows_fall(float out[3]);


// A vertex format's layout.
struct Layout {
    bool rhw = false;
    int normal = -1, diffuse = -1, specular = -1;
    UINT tex_at[8] = {}, tex_n[8] = {};
    UINT sets = 0;
    UINT stride = 0;
    static Layout of(DWORD fvf);
};

// What the device can do (D3DCAPS8).
void caps(D3DCAPS8 *c);

// A level's pixels as BGRA8 (DXT decoded).
std::vector<uint8_t> to_bgra(D3DFORMAT fmt, UINT w, UINT h, UINT pitch, const uint8_t *d);

} // namespace d11
} // namespace ujapi
