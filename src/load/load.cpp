// When a map is loading, how long it took (ujapi.log), and what is put in.
#include "load.h"

#include "../hook/config.h"
#include "../hook/patch.h"

namespace ujapi {
namespace load {
namespace {

// The loading screen's state set: thiscall(the screen; the state).
//   0 "Loading", as the map's file is opened to be loaded;
//   1 "Press any key", 2 "Waiting for other players": it's loaded;
//   3 nothing, 4 given up (a save that didn't load).
const uint32_t SET_STATE = 0x58a410;
const uint8_t SET_STATE_STARTS[] = {0x81, 0xEC, 0x88, 0x00, 0x00, 0x00}; // sub esp, 0x88
using set_state_t = void(__fastcall *)(void *screen, void *, uint32_t state);

set_state_t set_state;
bool on;
LARGE_INTEGER since;
DWORD thread;

// A thiscall function as a fastcall one: ECX the object, EDX not used, the
// rest on the stack; both take their arguments off it. (C++ has no plain
// function that is thiscall.) So everywhere here.
void __fastcall on_set_state(void *screen, void *edx, uint32_t state) {
    if (state == 0 && !on) {
        on = true;
        thread = GetCurrentThreadId();
        QueryPerformanceCounter(&since);
    } else if (state != 0 && on) {
        on = false;
        LARGE_INTEGER now, per;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&per);
        log("loading: %.2f s", static_cast<double>(now.QuadPart - since.QuadPart) / static_cast<double>(per.QuadPart));
        if (config().loading_check) {
            fields_said();
            normals_said();
            pictures_said();
        }
    }
    set_state(screen, edx, state);
}

} // namespace

bool loading() {
    return on;
}

bool main_thread() {
    // (The first to ask is the game's: menus' textures, before any map.)
    if (thread == 0) {
        thread = GetCurrentThreadId();
    }
    return thread == GetCurrentThreadId();
}

void install(HMODULE module) {
    uint8_t *game = reinterpret_cast<uint8_t *>(module);
    if (is(game + SET_STATE, SET_STATE_STARTS, sizeof SET_STATE_STARTS)) {
        set_state = reinterpret_cast<set_state_t>(detour(game + SET_STATE, sizeof SET_STATE_STARTS, reinterpret_cast<void *>(on_set_state)));
    }
    if (!set_state) {
        log("loading: Game.dll's loading screen (+0x%x) isn't what's expected: nothing changed", SET_STATE);
        return;
    }
    const Config &c = config();
    auto put = [](bool wanted, const char *what, auto f) { log("loading: %s: %s", what, !wanted ? "the game's (ujapi.ini)" : f() ? "ours" : "the game's (not 1.26a's bytes)"); };
    put(c.loading_strings, "strings", [&] { return strings(game); });
    // (With check=1 it's put in even when it isn't wanted: to count the
    // game's own answers the same way.)
    put(c.loading_fields || c.loading_check, "fields", [&] { return fields(game); });
    put(c.loading_silence, "silence", [&] { return silence(game); });
    put(c.loading_normals, "normals", [&] { return normals(game); });
    if (c.renderer == Renderer::NATIVE) {
        log("loading: pictures: the game's (they need renderer=d3d11 or vulkan)");
    } else {
        put(c.loading_pictures, "pictures", [&] { return pictures(module); });
    }
}

} // namespace load
} // namespace ujapi
