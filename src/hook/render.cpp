// Which renderer draws the game (ujapi.ini's renderer): Game.dll loads
// d3d8.dll and asks it for Direct3DCreate8 (GetProcAddress); for d3d11 it's
// given ours (src/d3d11), which makes Direct3D 8's objects on Direct3D 11,
// or, where there's no Direct3D 11 to have, the system's.
//
// With our shadows (shadows=1, src/d3d11/gpu.cpp), as wc3-run's:
// - The game's option `unitshadows` (the units' round shadows) is read as
//   0 and not written (the registry keeps the player's).
// - Which models the game draws (wc3-run's game/view.rs): a model is tested
//   against the picture by its sphere (+0x7b7510), the sphere its current
//   sequence's (+0x509260). The sphere is made every sequence's and the
//   model's together (a model whose sequence's extents are too small
//   popped), and a model is drawn while its shadow is in the picture (a
//   capsule from it along the sun as far as a shadow of its height reaches
//   the ground): trees beside the picture still shadow the ground in it.
//   The camera is each player's own: nothing of the game's state.
#include "../d3d11/d3d8.h"
#include "config.h"
#include "hook.h"
#include "patch.h"
#include "stages.h"

#include <cmath>
#include <cstring>

namespace ujapi {
namespace {

using create8_t = IDirect3D8 *(WINAPI *)(UINT);
create8_t system_create8;

IDirect3D8 *WINAPI create8(UINT sdk) {
    if (config().renderer == Renderer::VULKAN) {
        if (IDirect3D8 *d = d11::create_vulkan()) {
            log("render: Direct3D 8 on Vulkan");
            return d;
        }
        log("render: no Vulkan: Direct3D 11 tried");
    }
    if (IDirect3D8 *d = d11::create()) {
        log("render: Direct3D 8 on Direct3D 11");
        return d;
    }
    d11::set_shadows(false, 0);
    d11::set_reflections(false);
    d11::set_ao(false, false, 0);
    log("render: the game's own Direct3D 8");
    return system_create8 ? system_create8(sdk) : nullptr;
}

FARPROC WINAPI get_proc_address(HMODULE module, LPCSTR name) {
    FARPROC f = GetProcAddress(module, name);
    if (f && HIWORD(reinterpret_cast<uintptr_t>(name)) && std::strcmp(name, "Direct3DCreate8") == 0) {
        system_create8 = reinterpret_cast<create8_t>(reinterpret_cast<void *>(f));
        return reinterpret_cast<FARPROC>(reinterpret_cast<void *>(create8));
    }
    return f;
}

// The units' round shadows: off while ours are drawn.
bool unit_shadows(LPCSTR name) {
    return name && HIWORD(reinterpret_cast<uintptr_t>(name)) && _stricmp(name, "unitshadows") == 0;
}

LSTATUS WINAPI reg_query(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    LSTATUS r = RegQueryValueExA(key, name, reserved, type, data, size);
    if (unit_shadows(name) && d11::shadows()) {
        if (type) {
            *type = REG_DWORD;
        }
        if (data && size && *size >= 4) {
            DWORD zero = 0;
            std::memcpy(data, &zero, 4);
        }
        if (size) {
            *size = 4;
        }
        return ERROR_SUCCESS;
    }
    return r;
}

LSTATUS WINAPI reg_set(HKEY key, LPCSTR name, DWORD reserved, DWORD type, const BYTE *data, DWORD size) {
    if (unit_shadows(name) && d11::shadows()) {
        return ERROR_SUCCESS;
    }
    return RegSetValueExA(key, name, reserved, type, data, size);
}

// Game.dll's: a model's sphere for culling (EBX the instance, EDI the
// model, ESI where it goes: the centre, the radius): its sequence's (the
// model +0x38, 0x28 bytes each, the sphere at +0x18; +0x34 how many), else
// the model's (+0x20).
const uint32_t SPHERE = 0x509260;
const uint8_t SPHERE_STARTS[7] = {0x51, 0x83, 0x7F, 0x34, 0x00, 0x74, 0x48};
// Game.dll's: a sphere in the picture (ECX the centre, EDX six planes: the
// normal, out of the picture, and the distance; the stack the radius; pops
// 4): 1 if it's in no plane's outside by more than its radius.
const uint32_t IN_VIEW = 0x7B7510;
const uint8_t IN_VIEW_STARTS[7] = {0x83, 0xEC, 0x10, 0xD9, 0x01, 0x56, 0xD9};

// Two spheres' enclosing one.
void enclose(float *a, const float *b) {
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len + b[3] <= a[3]) {
        return;
    }
    if (len + a[3] <= b[3]) {
        std::memcpy(a, b, 16);
        return;
    }
    float r = (len + a[3] + b[3]) / 2;
    float t = (r - a[3]) / len;
    for (int i = 0; i < 3; i++) {
        a[i] += d[i] * t;
    }
    a[3] = r;
}

// The model's sphere: its own and every sequence's together.
extern "C" void __cdecl ujapi_sphere(const uint8_t *model, float *out) {
    float s[4];
    std::memcpy(s, model + 0x20, 16);
    uint32_t n, seqs;
    std::memcpy(&n, model + 0x34, 4);
    std::memcpy(&seqs, model + 0x38, 4);
    if (seqs) {
        for (uint32_t i = 0; i < n; i++) {
            float q[4];
            std::memcpy(q, reinterpret_cast<const uint8_t *>(seqs) + 0x28 * i + 0x18, 16);
            if (q[3] > 0 && std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2]) && std::isfinite(q[3])) {
                if (s[3] > 0) {
                    enclose(s, q);
                } else {
                    std::memcpy(s, q, 16);
                }
            }
        }
    }
    std::memcpy(out, s, 16);
}

// The sphere at `c` (radius `r`), or its shadow, in the picture.
int __fastcall in_view(const float *c, const float *planes, float r) {
    float a[3] = {c[0], c[1], c[2]}, b[3] = {c[0], c[1], c[2]};
    float l[3];
    if (d11::shadows_fall(l)) {
        // Where the shadow of something 2r high ends: from it along the sun
        // until it has come down 2r (a low sun: at most 8 times as far).
        float n = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
        if (n > 0) {
            for (float &x : l) {
                x /= n;
            }
            if (l[2] < -0.1f) {
                float t = std::fmin(2 * r / -l[2], 16 * r);
                for (int i = 0; i < 3; i++) {
                    b[i] = a[i] + l[i] * t;
                }
            }
        }
    }
    for (int i = 0; i < 6; i++) {
        const float *p = planes + 4 * i;
        float da = p[0] * a[0] + p[1] * a[1] + p[2] * a[2] + p[3];
        float db = p[0] * b[0] + p[1] * b[1] + p[2] * b[2] + p[3];
        if (std::fmin(da, db) - r > 0) {
            return 0;
        }
    }
    return 1;
}

// SPHERE's registers to ujapi_sphere's arguments; EAX 0, the rest kept.
extern "C" void ujapi_sphere_thunk();
__asm__(".globl _ujapi_sphere_thunk\n"
        "_ujapi_sphere_thunk:\n"
        "    pushal\n"
        "    pushl %esi\n"
        "    pushl %edi\n"
        "    call _ujapi_sphere\n"
        "    addl $8, %esp\n"
        "    popal\n"
        "    xorl %eax, %eax\n"
        "    ret\n");

void replace(HMODULE game, uint32_t at, const uint8_t *starts, size_t n, void *to, const char *what) {
    uint8_t *p = reinterpret_cast<uint8_t *>(game) + at;
    if (!is(p, starts, n)) {
        log("render: Game.dll's %s (+0x%x) isn't what's expected", what, at);
        return;
    }
    uint8_t j[5] = {0xE9};
    int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(p + 5));
    std::memcpy(j + 1, &rel, 4);
    if (!write(p, j, 5)) {
        log("render: Game.dll's %s not replaced", what);
    }
}

} // namespace

void renderer(HMODULE game) {
    const Config &c = config();
    switch (c.renderer) {
    case Renderer::NATIVE:
        return;
    case Renderer::VULKAN:
    case Renderer::D3D11:
        break;
    }
    if (!import(game, "KERNEL32.dll", "GetProcAddress", reinterpret_cast<void *>(get_proc_address))) {
        log("render: Game.dll's GetProcAddress not found");
        return;
    }
    // Reflections (over the draws of the water's stage), ambient occlusion
    // and contact shadows (the opaque stages'): the stages known.
    bool contact = c.contact_shadows && c.shadows;
    if ((c.reflections || c.ssao || contact) && stages(game)) {
        d11::set_reflections(c.reflections);
        d11::set_ao(c.ssao, contact, c.contact_shadow_length);
        log("render: reflections %d, ambient occlusion %d, contact shadows %d", c.reflections ? 1 : 0, c.ssao ? 1 : 0, contact ? 1 : 0);
    }
    d11::set_shadows(c.shadows, c.shadow_strength);
    if (!c.shadows) {
        return;
    }
    for (HMODULE m : {GetModuleHandleA(nullptr), GetModuleHandleA("storm.dll"), game}) {
        if (m) {
            import(m, "ADVAPI32.dll", "RegQueryValueExA", reinterpret_cast<void *>(reg_query));
            import(m, "ADVAPI32.dll", "RegSetValueExA", reinterpret_cast<void *>(reg_set));
        }
    }
    replace(game, SPHERE, SPHERE_STARTS, sizeof SPHERE_STARTS, reinterpret_cast<void *>(ujapi_sphere_thunk), "model sphere");
    replace(game, IN_VIEW, IN_VIEW_STARTS, sizeof IN_VIEW_STARTS, reinterpret_cast<void *>(in_view), "sphere in view");
    log("render: our shadows (strength %.2f); the units' round ones off", c.shadow_strength);
}

} // namespace ujapi
