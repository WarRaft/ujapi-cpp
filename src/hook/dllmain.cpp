// ujapi.dll: loaded into war3.exe by ujapi.exe at the game's entry point,
// before its own code runs (Storm.dll is loaded, Game.dll not yet: war3.exe
// loads it with LoadLibraryA, which is ours by then).
#include "../load/load.h"
#include "hook.h"
#include "patch.h"

#include <windows.h>

namespace ujapi {
namespace {

bool storm_done, game_done;

void change(HMODULE module, const char *name, bool game) {
    paths(module, name);
    chat(module, name, game);
}

void changed_known() {
    if (!storm_done) {
        if (HMODULE m = GetModuleHandleA("storm.dll")) {
            storm_done = true;
            change(m, "Storm.dll", false);
        }
    }
    if (!game_done) {
        if (HMODULE m = GetModuleHandleA("game.dll")) {
            game_done = true;
            change(m, "Game.dll", true);
            glyphs(m);
            renderer(m);
            load::install(m);
        }
    }
}

} // namespace

void loaded(HMODULE) {
    changed_known();
}

} // namespace ujapi

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        ujapi::log("ujapi: loaded");
        ujapi::change(GetModuleHandleA(nullptr), "war3.exe", false);
        ujapi::changed_known();
    }
    return TRUE;
}
