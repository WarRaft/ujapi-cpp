// Which renderer draws the game (ujapi.ini's renderer): Game.dll loads
// d3d8.dll and asks it for Direct3DCreate8 (GetProcAddress); for d3d11 it's
// given ours (src/d3d11), which makes Direct3D 8's objects on Direct3D 11,
// or, where there's no Direct3D 11 to have, the system's.
#include "../d3d11/d3d8.h"
#include "config.h"
#include "hook.h"
#include "patch.h"

#include <cstring>

namespace ujapi {
namespace {

using create8_t = IDirect3D8 *(WINAPI *)(UINT);
create8_t system_create8;

IDirect3D8 *WINAPI create8(UINT sdk) {
    if (IDirect3D8 *d = d11::create()) {
        log("render: Direct3D 8 on Direct3D 11");
        return d;
    }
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

} // namespace

void renderer(HMODULE game) {
    switch (config().renderer) {
    case Renderer::NATIVE:
        return;
    case Renderer::VULKAN:
        log("render: vulkan not made yet: the game's own Direct3D 8");
        return;
    case Renderer::D3D11:
        if (!import(game, "KERNEL32.dll", "GetProcAddress", reinterpret_cast<void *>(get_proc_address))) {
            log("render: Game.dll's GetProcAddress not found");
        }
        return;
    }
}

} // namespace ujapi
