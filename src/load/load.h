// A map loaded faster: five places in Game.dll 1.26a where a loading waits
// or does the same work again and again, each mended on its own (a file
// each, told there), and vsync not waited for on the way.
//
// Nothing the game computes changes: the same fields found, the same
// pictures, normals the same to the bit; so nothing here can desync a game
// between a player with it and one without. docs/loading.md has the whole
// story, what each gave, and how to take a piece into another project.
//
// Each is a key of [loading] in ujapi.ini (1 by default, 0 the game's own
// way); check=1 compares ours with the game's as it goes (slower).
#pragma once

#include <windows.h>

#include <cstdint>

namespace ujapi {
namespace load {

// Everything ujapi.ini asks for put into Game.dll (just loaded, none of
// its code run yet).
void install(HMODULE game);

// A map is being loaded: from its loading screen's start until it says
// "press any key" (or the game begins). For the renderer: no vsync.
bool loading();

// One file each. False: these bytes aren't 1.26a's, nothing changed.
bool strings(uint8_t *game);  // strings.cpp: war3map.wts
bool fields(uint8_t *game);   // fields.cpp: an object's fields by name
bool silence(uint8_t *game);  // silence.cpp: the menu's music faded
bool normals(uint8_t *game);  // normals.cpp: the ground's and cliffs' seams
bool pictures(HMODULE game);  // pictures.cpp: JPEG textures on threads

// check=1: what each found, said as a loading ends.
void fields_said();
void normals_said();
void pictures_said();

// The game's loading runs on its one main thread; what ours keep between
// calls is that thread's, with no locks. (Anything else that comes: the
// game's own way.)
bool main_thread();

} // namespace load
} // namespace ujapi
