# A map loaded faster

Five places in Game.dll 1.26a where loading a map waits or does the same work
again, and vsync. Found in wc3-run, written here in C++ so that each can be
taken into another project (UjAPI) on its own. The code is in `src/load/`;
each file begins with what the game does, what we do, and the addresses.

Seconds from the loading screen's start to "press any key" (`ujapi.log`:
`loading: 3.13 s`), a Windows 11 virtual machine on an i7-10700K, 4 cores:

| Map | The game's way | Ours |
|---|---|---|
| WorldEditTestMap, 9 MB, many strings and objects of its own | 42.9 | 4.0 |
| a dungeon, 6 MB | 6.0 | 3.2 |
| a melee map with many units of its own, 4 MB | 5.1 | 1.9 |
| the same, full screen, vsync alone put back | 3.3 | 1.9 |
| Lost Temple | 3.1 | 2.8 |

## The parts

Offsets are from Game.dll's base. "Alone": the big map's time with only that
part put back to the game's.

| `[loading]` | File | Hook | What was slow | Alone |
|---|---|---|---|---|
| `strings` | `strings.cpp` | `+0x708cc0` | the list of `war3map.wts` strings grows by 8, copied whole each time | 23.2 |
| `fields` | `fields.cpp` | `+0x7127a0`, `+0x712430` | a field looked for by its name: every field of the object asked again | 24.7 |
| `pictures` | `pictures.cpp`, `jpeg.cpp` | `+0x4df3a0`, Game.dll's import of `ijl15.dll` #4 | textures' JPEGs decoded one after another | 4.8 |
| `normals` | `normals.cpp` | `+0x75c550` | each vertex of a piece of ground compared with every other | 4.0 |
| `silence` | `silence.cpp` | `+0x331d77` | the thread sleeps while the menu's music fades | from the menu only: not measured |
| `vsync=0` | `src/d3d11/frame.cpp` | our `Present` | each step of the loading bar is a picture shown | |

`load.cpp` knows when a map is loading (`+0x58a410`, the loading screen's
state) and puts the parts in.

## Taking a part

- **strings, fields, normals, silence need nothing of ours** but
  `src/hook/patch.h`: `is` (the bytes are 1.26a's), `detour` (a jump at a
  function's start; what it returns calls the original), `write`. With
  another hooking library, replace those three. `fields.cpp` and
  `normals.cpp` also ask `config()` for `check`, `fields.cpp` `main_thread()`
  (`load.cpp`).
- **strings is the one to begin with**: one number written before the
  original is called.
- **pictures needs a renderer that owns its textures' memory.** `Level::ready`
  (`src/d3d11/d3d8.h`) is called before a level's bytes are read, written or
  freed; `picture_for` in `LockRect`. With the system's Direct3D 8 or 9 it
  can't be done so: `pictures.cpp` says what to do there.
- **vsync**: with a Direct3D 9 device, the same by
  `D3DPRESENT_INTERVAL_IMMEDIATE` while `loading()`, which needs a `Reset`;
  simpler, skip most of the `Present`s then.
- A game's `thiscall` function is written as `fastcall` with an EDX that
  isn't used: the same registers and stack.

## Rules

- **Nothing the simulation reads changes**: the same answers, the same bytes.
  A player with this and one without can play together.
- **`ijl15.dll` can't be used by two threads at once**: pictures come out
  rubbish, and the game crashes. So there's a decoder of our own.
- **The normals' rounding is the game's**: the x87 at 53 bits, a float stored
  after each step. Built by MSVC (SSE2 doubles) it's the same.
- **The first threads start with the first texture**, not in `DllMain`.
- **fields keeps what an object said until the object is another one** (its
  own table hasn't the answer we put there): one freed and made anew at the
  same address is asked anew.

## Checking

`check=1` in `[loading]`, a map loaded, `ujapi.log`:

- `normals`, `pictures`: how many were compared with the game's, how many
  differ (0 expected).
- `fields`: a number made of every question and answer. Load the map again
  with `fields=0`: it must be the same.

Done on four maps (Lost Temple among them), textures of 16 and 32 bits,
Direct3D 11 and Vulkan: 459,158 answers, 1,014,174 normals, 9,440 pictures,
none differ. Not checked: the fade by ear, Windows 7, a real graphics card.
