// Textures, surfaces, vertex and index buffers: their bytes in our memory
// (what Lock gives the game), their GPU copies made by gpu.cpp. As
// wc3-run's src/win/d3d8/res.rs.
#include "d3d8.h"

#include <cstring>

namespace ujapi {
namespace d11 {

const D3DFORMAT DXT1 = static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '1'));
const D3DFORMAT DXT3 = static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '3'));
const D3DFORMAT DXT5 = static_cast<D3DFORMAT>(MAKEFOURCC('D', 'X', 'T', '5'));

bool format(D3DFORMAT f, Format &out) {
    switch (f) {
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8:
        out = {4, 0};
        return true;
    case D3DFMT_R5G6B5:
    case D3DFMT_X1R5G5B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
    case D3DFMT_A8L8:
        out = {2, 0};
        return true;
    case D3DFMT_A8:
    case D3DFMT_L8:
        out = {1, 0};
        return true;
    default:
        break;
    }
    if (f == DXT1) {
        out = {0, 8};
        return true;
    }
    if (f == DXT3 || f == DXT5) {
        out = {0, 16};
        return true;
    }
    return false;
}

Level level(D3DFORMAT f, UINT w, UINT h) {
    Level l;
    l.w = w;
    l.h = h;
    Format k;
    UINT size;
    if (!format(f, k)) {
        // Depth and the rest: 4 bytes a pixel.
        k = {4, 0};
    }
    if (k.bytes == 0) {
        UINT bw = (w + 3) / 4, bh = (h + 3) / 4;
        bw = bw ? bw : 1;
        bh = bh ? bh : 1;
        l.pitch = bw * k.block;
        size = bw * bh * k.block;
    } else {
        l.pitch = w * k.bytes;
        size = l.pitch * h;
    }
    l.mem.assign(size < 4 ? 4 : size, 0);
    return l;
}

namespace {

void lock(Level &l, D3DFORMAT fmt, D3DLOCKED_RECT *locked, const RECT *rect) {
    l.ready();
    // (The game locks a whole level by its rectangle.)
    if (!rect || (rect->left == 0 && rect->top == 0 && rect->right == static_cast<LONG>(l.w) && rect->bottom == static_cast<LONG>(l.h))) {
        l.picture = load::picture_for(l.mem.data(), l.w, l.h, fmt);
    }
    UINT at = 0;
    if (rect) {
        Format k;
        if (!format(fmt, k)) {
            k = {4, 0};
        }
        UINT x = rect->left, y = rect->top;
        at = k.bytes == 0 ? (y / 4) * l.pitch + (x / 4) * k.block : y * l.pitch + x * k.bytes;
    }
    locked->Pitch = static_cast<INT>(l.pitch);
    locked->pBits = l.mem.data() + at;
}

void describe(D3DSURFACE_DESC *d, D3DFORMAT fmt, DWORD usage, const Level &l) {
    d->Format = fmt;
    d->Type = D3DRTYPE_SURFACE;
    d->Usage = usage;
    d->Pool = D3DPOOL_MANAGED;
    d->Size = static_cast<UINT>(l.mem.size());
    d->MultiSampleType = D3DMULTISAMPLE_NONE;
    d->Width = l.w;
    d->Height = l.h;
}

} // namespace

#define UJAPI_GET_DEVICE(CLASS)                                                                                                                     \
    HRESULT CLASS::GetDevice(IDirect3DDevice8 **out) {                                                                                             \
        dev->AddRef();                                                                                                                              \
        *out = dev;                                                                                                                                 \
        return D3D_OK;                                                                                                                              \
    }
UJAPI_GET_DEVICE(Texture)
UJAPI_GET_DEVICE(Surface)
UJAPI_GET_DEVICE(VertexBuffer)
UJAPI_GET_DEVICE(IndexBuffer)

Texture::Texture(Device *d, UINT w, UINT h, UINT n, DWORD usage, D3DFORMAT fmt) : fmt(fmt), usage(usage) {
    dev = d;
    UINT full = 0;
    for (UINT s = w > h ? w : h; s; s >>= 1) {
        full++;
    }
    full = full ? full : 1;
    n = n == 0 || n > full ? full : n;
    for (UINT i = 0; i < n; i++) {
        UINT lw = w >> i, lh = h >> i;
        levels.push_back(level(fmt, lw ? lw : 1, lh ? lh : 1));
    }
}

Texture::~Texture() {
    for (Level &l : levels) {
        l.ready();
    }
    if (view) {
        view->Release();
    }
    if (gpu) {
        gpu->Release();
    }
}

HRESULT Texture::GetLevelDesc(UINT i, D3DSURFACE_DESC *desc) {
    if (i >= levels.size()) {
        return D3DERR_INVALIDCALL;
    }
    describe(desc, fmt, usage, levels[i]);
    return D3D_OK;
}

HRESULT Texture::GetSurfaceLevel(UINT i, IDirect3DSurface8 **out) {
    if (i >= levels.size()) {
        return D3DERR_INVALIDCALL;
    }
    *out = new Surface(dev, fmt, usage, this, i, 0, 0);
    return D3D_OK;
}

HRESULT Texture::LockRect(UINT i, D3DLOCKED_RECT *locked, const RECT *rect, DWORD) {
    if (i >= levels.size()) {
        return D3DERR_INVALIDCALL;
    }
    lock(levels[i], fmt, locked, rect);
    return D3D_OK;
}

HRESULT Texture::UnlockRect(UINT) {
    dirty = true;
    return D3D_OK;
}

HRESULT Texture::AddDirtyRect(const RECT *) {
    dirty = true;
    return D3D_OK;
}

Surface::Surface(Device *d, D3DFORMAT fmt, DWORD usage, Texture *of, UINT index, UINT w, UINT h)
    : dev(d), fmt(fmt), usage(usage), of(of), index(index) {
    if (of) {
        of->AddRef();
    } else {
        own = level(fmt, w, h);
    }
}

Surface::~Surface() {
    if (of) {
        of->Release();
    }
}

HRESULT Surface::GetDesc(D3DSURFACE_DESC *desc) {
    describe(desc, fmt, usage, pixels());
    return D3D_OK;
}

HRESULT Surface::LockRect(D3DLOCKED_RECT *locked, const RECT *rect, DWORD) {
    lock(pixels(), fmt, locked, rect);
    return D3D_OK;
}

HRESULT Surface::UnlockRect() {
    if (of) {
        of->dirty = true;
    }
    return D3D_OK;
}

Bytes::~Bytes() {
    if (gpu) {
        gpu->Release();
    }
}

VertexBuffer::VertexBuffer(Device *d, UINT size, DWORD usage, DWORD fvf) {
    dev = d;
    b.mem.assign(size < 4 ? 4 : size, 0);
    b.usage = usage;
    b.fvf_or_format = fvf;
}

VertexBuffer::~VertexBuffer() {}

HRESULT VertexBuffer::Lock(UINT offset, UINT, BYTE **data, DWORD) {
    if (offset >= b.mem.size()) {
        return D3DERR_INVALIDCALL;
    }
    b.dirty = true;
    *data = b.mem.data() + offset;
    return D3D_OK;
}

HRESULT VertexBuffer::GetDesc(D3DVERTEXBUFFER_DESC *d) {
    d->Format = D3DFMT_VERTEXDATA;
    d->Type = D3DRTYPE_VERTEXBUFFER;
    d->Usage = b.usage;
    d->Pool = D3DPOOL_MANAGED;
    d->Size = static_cast<UINT>(b.mem.size());
    d->FVF = b.fvf_or_format;
    return D3D_OK;
}

IndexBuffer::IndexBuffer(Device *d, UINT size, DWORD usage, D3DFORMAT fmt) {
    dev = d;
    b.mem.assign(size < 4 ? 4 : size, 0);
    b.usage = usage;
    b.fvf_or_format = fmt;
}

IndexBuffer::~IndexBuffer() {}

HRESULT IndexBuffer::Lock(UINT offset, UINT, BYTE **data, DWORD) {
    if (offset >= b.mem.size()) {
        return D3DERR_INVALIDCALL;
    }
    b.dirty = true;
    *data = b.mem.data() + offset;
    return D3D_OK;
}

HRESULT IndexBuffer::GetDesc(D3DINDEXBUFFER_DESC *d) {
    d->Format = static_cast<D3DFORMAT>(b.fvf_or_format);
    d->Type = D3DRTYPE_INDEXBUFFER;
    d->Usage = b.usage;
    d->Pool = D3DPOOL_MANAGED;
    d->Size = static_cast<UINT>(b.mem.size());
    return D3D_OK;
}

Layout Layout::of(DWORD fvf) {
    Layout l;
    UINT o;
    switch (fvf & 0xE) {
    case 4:
    case 6:
        o = 16;
        break;
    case 8:
        o = 20;
        break;
    case 0xA:
        o = 24;
        break;
    case 0xC:
        o = 28;
        break;
    case 0xE:
        o = 32;
        break;
    default:
        o = 12;
    }
    l.rhw = (fvf & 0xE) == 4;
    if (fvf & 0x10) {
        l.normal = static_cast<int>(o);
        o += 12;
    }
    if (fvf & 0x20) {
        o += 4;
    }
    if (fvf & 0x40) {
        l.diffuse = static_cast<int>(o);
        o += 4;
    }
    if (fvf & 0x80) {
        l.specular = static_cast<int>(o);
        o += 4;
    }
    l.sets = (fvf >> 8) & 0xF;
    if (l.sets > 8) {
        l.sets = 8;
    }
    for (UINT i = 0; i < l.sets; i++) {
        static const UINT sizes[4] = {2, 3, 4, 1};
        UINT n = sizes[(fvf >> (16 + 2 * i)) & 3];
        l.tex_at[i] = o;
        l.tex_n[i] = n;
        o += 4 * n;
    }
    l.stride = o;
    return l;
}

namespace {

// DXT1/3/5 decoded to BGRA8 (a size not of whole blocks).
std::vector<uint8_t> decode_dxt(D3DFORMAT fmt, UINT wd, UINT ht, const uint8_t *d) {
    UINT block = fmt == DXT1 ? 8 : 16;
    UINT bw = (wd + 3) / 4, bh = (ht + 3) / 4;
    std::vector<uint8_t> out(wd * ht * 4);
    auto rgb = [](uint16_t c, int *p) {
        int r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
        p[0] = (b << 3) | (b >> 2);
        p[1] = (g << 2) | (g >> 4);
        p[2] = (r << 3) | (r >> 2);
    };
    for (UINT by = 0; by < bh; by++) {
        for (UINT bx = 0; bx < bw; bx++) {
            const uint8_t *b = d + (by * bw + bx) * block;
            const uint8_t *c = b + block - 8;
            uint16_t c0 = c[0] | c[1] << 8, c1 = c[2] | c[3] << 8;
            int p0[3], p1[3];
            rgb(c0, p0);
            rgb(c1, p1);
            bool four = fmt != DXT1 || c0 > c1;
            int pal[4][4];
            for (int k = 0; k < 3; k++) {
                pal[0][k] = p0[k];
                pal[1][k] = p1[k];
                pal[2][k] = four ? (2 * p0[k] + p1[k]) / 3 : (p0[k] + p1[k]) / 2;
                pal[3][k] = four ? (p0[k] + 2 * p1[k]) / 3 : 0;
            }
            pal[0][3] = pal[1][3] = pal[2][3] = 255;
            pal[3][3] = four ? 255 : 0;
            uint32_t idx = c[4] | c[5] << 8 | c[6] << 16 | static_cast<uint32_t>(c[7]) << 24;
            uint64_t bits = 0;
            for (int k = 0; k < 6; k++) {
                bits |= static_cast<uint64_t>(b[2 + k]) << (8 * k);
            }
            for (UINT i = 0; i < 16; i++) {
                UINT x = bx * 4 + i % 4, y = by * 4 + i / 4;
                if (x >= wd || y >= ht) {
                    continue;
                }
                const int *p = pal[idx >> (2 * i) & 3];
                uint8_t *o = &out[(y * wd + x) * 4];
                o[0] = static_cast<uint8_t>(p[0]);
                o[1] = static_cast<uint8_t>(p[1]);
                o[2] = static_cast<uint8_t>(p[2]);
                o[3] = static_cast<uint8_t>(p[3]);
                if (fmt == DXT3) {
                    o[3] = static_cast<uint8_t>(((b[i / 2] >> (4 * (i % 2))) & 15) * 17);
                } else if (fmt == DXT5) {
                    int a0 = b[0], a1 = b[1];
                    int k = static_cast<int>(bits >> (3 * i) & 7);
                    int a = k == 0   ? a0
                            : k == 1 ? a1
                            : a0 > a1 ? ((8 - k) * a0 + (k - 1) * a1) / 7
                            : k == 6  ? 0
                            : k == 7  ? 255
                                      : ((6 - k) * a0 + (k - 1) * a1) / 5;
                    o[3] = static_cast<uint8_t>(a);
                }
            }
        }
    }
    return out;
}

} // namespace

std::vector<uint8_t> to_bgra(D3DFORMAT fmt, UINT wd, UINT ht, UINT pitch, const uint8_t *d) {
    if (fmt == DXT1 || fmt == DXT3 || fmt == DXT5) {
        return decode_dxt(fmt, wd, ht, d);
    }
    std::vector<uint8_t> out(wd * ht * 4);
    auto e5 = [](uint16_t x) { return static_cast<uint8_t>((x << 3) | (x >> 2)); };
    auto e6 = [](uint16_t x) { return static_cast<uint8_t>((x << 2) | (x >> 4)); };
    for (UINT y = 0; y < ht; y++) {
        const uint8_t *row = d + y * pitch;
        for (UINT x = 0; x < wd; x++) {
            uint8_t *o = &out[(y * wd + x) * 4];
            uint16_t v = static_cast<uint16_t>(row[2 * x] | row[2 * x + 1] << 8);
            switch (fmt) {
            case D3DFMT_A8R8G8B8:
                std::memcpy(o, row + 4 * x, 4);
                break;
            case D3DFMT_X8R8G8B8:
                std::memcpy(o, row + 4 * x, 3);
                o[3] = 255;
                break;
            case D3DFMT_R5G6B5:
                o[0] = e5(v & 31), o[1] = e6(v >> 5 & 63), o[2] = e5(v >> 11 & 31), o[3] = 255;
                break;
            case D3DFMT_X1R5G5B5:
            case D3DFMT_A1R5G5B5:
                o[0] = e5(v & 31), o[1] = e5(v >> 5 & 31), o[2] = e5(v >> 10 & 31);
                o[3] = fmt == D3DFMT_X1R5G5B5 || (v & 0x8000) ? 255 : 0;
                break;
            case D3DFMT_A4R4G4B4:
                o[0] = (v & 15) * 17, o[1] = (v >> 4 & 15) * 17, o[2] = (v >> 8 & 15) * 17, o[3] = (v >> 12 & 15) * 17;
                break;
            case D3DFMT_A8:
                o[0] = o[1] = o[2] = 0, o[3] = row[x];
                break;
            case D3DFMT_L8:
                o[0] = o[1] = o[2] = row[x], o[3] = 255;
                break;
            case D3DFMT_A8L8:
                o[0] = o[1] = o[2] = row[2 * x], o[3] = row[2 * x + 1];
                break;
            default:
                o[0] = 255, o[1] = 0, o[2] = 255, o[3] = 255;
            }
        }
    }
    return out;
}

} // namespace d11
} // namespace ujapi
