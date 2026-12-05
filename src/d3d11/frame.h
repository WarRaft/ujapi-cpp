// What a draw takes from the device's state (as wc3-run's gpu.rs `snap`),
// the same for every renderer (frame.cpp), and what a renderer does with it
// (Backend: Direct3D 11's gpu.cpp, Vulkan's src/vk/vk.cpp). A frame's draws
// are recorded and drawn at Present (a batch): the camera's depth, the
// ambient occlusion and the sun's shadow map first, then the picture.
#pragma once

#include "d3d8.h"

#include <cstdint>
#include <vector>

namespace ujapi {
namespace d11 {

// The constants of a draw (the shaders' cbuffer U).
struct U {
    float wvp[16], wv[16], tex[4][16];
    float viewport[4], mat[4][4], ambient[4], fog_color[4], fog[4], tfactor[4];
    uint32_t sa[4][4], sb[4][4], flags[4], src[4], sc[4][4];
    float world[16];
    uint32_t ex[4];
    // The vertex format (Vulkan's one shader for all: hlsl.cpp's generic
    // one): rhw 1, normal 2, diffuse 4, specular 8, sets << 8; each set's
    // components (4 bits a set).
    uint32_t vf[4];
};
static_assert(sizeof(U) == 848, "U as the shaders have it");

// A light (the shaders' struct Light), in view space.
struct LightC {
    float d[4], s[4], a[4], p[4], dir[4], att[4], spot[4];
};

// The sun's shadow map's constants (cbuffer S): where it sees from, 1 / its
// side, the depth's bias, the shadows' strength; on (the shadows, the
// occlusion's bits).
struct S {
    float light[16];
    float params[4];
    uint32_t on[4];
};

// The ambient occlusion's constants (AO_HLSL's cbuffer A).
struct A {
    float inv[16], cam[16], p[4], sun[4], pad[4];
};

// What a batch tells of the world it draws: the camera (view by
// projection), the sun's way, the ground's bounds.
struct World {
    bool camera_set = false, sun_set = false, ground = false;
    float camera[16];
    float sun[3];
    float lo[3], hi[3];
};

enum Prim { PRIM_POINTS, PRIM_LINES, PRIM_LINE_STRIP, PRIM_TRIANGLES, PRIM_TRIANGLE_STRIP };

// A draw as the device's state says it (fans made lists).
struct Draw {
    DWORD fvf;
    bool flat;
    Prim prim;
    UINT stride;
    // The vertices: a static buffer's, or bytes to copy.
    Bytes *vbuf;
    const uint8_t *vdata;
    UINT vbytes;
    // The indices (indexed): a static buffer's, or bytes to copy.
    bool indexed;
    Bytes *ibuf;
    const void *idata;
    UINT ibytes;
    bool wide;
    // How many, from which (vertex or index), the base vertex.
    UINT count, first;
    INT base;
    // x, y, width, height, min and max depth: inside the back buffer.
    float vp[6];
    // States (their keys: gpu.cpp's blend, depth_state, raster, sampler).
    uint32_t blend, depth, raster, smp[4];
    // The stages' textures (nullptr: white).
    Texture *tex[4];
    const U *u;
    const LightC *lights;
    UINT ln;
    // Casts (the depth maps), the water's (its reflections), takes the
    // ambient occlusion.
    bool caster, water, ao;
};

// A clear of a rectangle of the back buffer.
struct Clear {
    LONG x0, y0, x1, y1;
    float color[4];
    float z;
    bool target, zbuffer, stencil;
};

// A renderer: the batch's draws recorded, drawn at present.
class Backend {
  public:
    virtual ~Backend() {}
    virtual void draw(const Draw &d) = 0;
    virtual void clear(const Clear &c) = 0;
    // The batch drawn and the picture shown on the window.
    virtual void present(bool vsync) = 0;
    // The batch drawn, the back buffer made w by h.
    virtual void resize(UINT w, UINT h) = 0;
    virtual void destroy() = 0;
    // The back buffer's size.
    UINT width = 0, height = 0;
    // The batch's world (frame.cpp fills it).
    World world;
};

// The renderers (nullptr: not made, logged).
Backend *d3d11_backend(Device *d, ID3D11Device *dev, ID3D11DeviceContext *ctx);
Backend *vulkan_backend(Device *d);

// The effects (render.cpp sets them).
extern bool shadows_on, reflections_on, ssao_on, contact_on;
extern float strength, contact_length;
// The sun's shadow map's side.
const UINT SHADOW = 4096;
// The ambient occlusion's reach (world units) and strength (wc3-run's).
const float SSAO_RADIUS = 96.0f, SSAO_STRENGTH = 3.0f;
// The camera's depth (half the picture) made: the water's or the
// occlusion's.
bool camera_depth();

// The waves' texture (WAVES square, RGBA8): its levels.
const int WAVES = 256;
std::vector<std::vector<uint8_t>> waves_levels();
// The game's fog texture's pixels (BGRA8) without its shadows.
void fog_only(std::vector<uint8_t> &px);

// What a batch draws before its picture (both renderers alike).
struct Plan {
    // The casters' depth from the camera (cam: cbuffer S as the camera).
    bool camera;
    S cam;
    // The sun's shadow map (sc.on[0]) and the constants of the picture.
    S sc;
    // The ambient occlusion's passes (sc.on[1]).
    A a;
};
Plan plan(const World &w, bool casters, bool water, bool ao);

} // namespace d11
} // namespace ujapi
