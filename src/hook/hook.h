// What ujapi.dll changes in the game, module by module.
#pragma once

#include <windows.h>

namespace ujapi {

// Paths in any language (paths.cpp).
void paths(HMODULE module, const char *name);
// Typed text in any language (chat.cpp); `game` for Game.dll's own patch.
void chat(HMODULE module, const char *name, bool game);
// Any character drawn (glyphs.cpp), Game.dll's.
void glyphs(HMODULE game);
// The renderer ujapi.ini chooses (render.cpp), Game.dll's.
void renderer(HMODULE game);
// A module loaded by the game (its LoadLibraryA): changed if it's one of
// the game's (dllmain.cpp).
void loaded(HMODULE module);

} // namespace ujapi
