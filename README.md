# ujapi-cpp

A Warcraft III 1.26a launcher for Windows that changes the game from
inside, pure C++ (made for UjAPI's author): `ujapi.exe` starts `war3.exe`
with `ujapi.dll` loaded, and the DLL hooks the game. Done: paths and chat
in any language, any character drawn (the game's other fonts, then the
system's, colour emoji), the game's Direct3D 8 drawn by Direct3D 11 or
Vulkan, the sun's shadows, water reflections, ambient occlusion and
contact shadows (all wc3-run's, not RenderEdge's), a map loaded faster
(`docs/loading.md`).

## At a glance

- **Run:** `ujapi.exe <game folder> [war3.exe's arguments...]` (e.g.
  `ujapi.exe "C:\Games\Warcraft III" -window -loadfile
  "Maps\Тест\Карта.w3m"`); `ujapi.dll` beside it; waits for the game and
  returns its exit code; the DLL logs what it changed to `ujapi.log`
  beside itself. Settings: `ujapi.ini` beside the DLL (optional).
- **Build:** macOS/Linux `./build.sh` (MinGW-w64 i686,
  `i686-w64-mingw32-g++`; `brew install mingw-w64`) → `build/ujapi.exe`,
  `build/ujapi.dll`; Windows `cmake -B build -A Win32 && cmake --build
  build --config Release`. Both 32-bit; MinGW's runtime static; the C
  runtime is Windows' UCRT (built into 10 and 11; KB2999226 on 7/8.1).
- **Release:** `./release.sh` builds and publishes `ujapi.exe`,
  `ujapi.dll`, `ujapi.ini` as the next `v0.0.N`, tagged on the pushed HEAD.
- **Shaders:** Vulkan's SPIR-V is made from Direct3D 11's HLSL: after
  changing `src/d3d11/hlsl.cpp` run `tools/spirv.sh` (needs `glslang`) to
  remake the committed `src/vk/spirv.h`. Vulkan headers in
  `third_party/vulkan` (Khronos'); the loader `vulkan-1.dll` is the
  system's, taken at run time.
- **Test:** `tests/windows/run.sh` in the Windows VM (below).
- **Related:** wc3-run (`src/win/d3d8`, `gpu.rs`, `game/view.rs`,
  `game/glyphs.rs`, `fonts.rs`: the originals of everything drawn here).

## Rules

- **Only 1.26a** (Game.dll 1.26.0.6401): the launcher refuses any other
  version, the DLL checks the game's bytes before patching.
- **Changes through each module's import table** (war3.exe, Storm.dll,
  Game.dll only), and at checked bytes of Game.dll's code: other modules (Miles, drivers, Windows' DLLs) behave as
  usual.
- **The same as wc3-run:** the renderer and every effect are wc3-run's
  ported, drawn on the same Direct3D 8 base without drawing the scene
  again.
- **Nothing of the game's state changes:** the camera stays each player's;
  the x87 is set to single precision at `CreateDevice` as Direct3D 8 does,
  so the simulation computes as on any other machine; the registry keeps
  the player's settings (`unitshadows` read as 0, never written).
- **A map writes no programs:** what the game writes, moves or deletes is
  only in its folder, never a library, a program or an archive
  (`paths.cpp`, `writable`; wc3-run's `src/win/fs.rs`).
- **A setting missing or not understood is its default.**

## Status

- Not done in Direct3D 8 (logged when called; 1.26a doesn't call them in a
  game): render targets other than the back buffer, `CopyRects`,
  `UpdateTexture`, `GetFrontBuffer`, volume and cube textures, vertex and
  pixel shaders, gamma. Vulkan draws no points.
- No text shaping or direction: Arabic letters stand alone, Hebrew goes
  left to right.
- Not checked yet: Vulkan on a real GPU (speed); the menu's map list
  (names from `FindFirstFileA`); full screen.

## Reference: settings (`ujapi.ini`, the release's defaults)

`[loading]`, a map loaded faster: [docs/loading.md](docs/loading.md).

```ini
[graphics]
; native: the game's Direct3D 8; d3d11: ours (no feature level 10.0+: the
; game's); vulkan: ours on Vulkan 1.1+ (none: as d3d11).
renderer=d3d11
; With d3d11 or vulkan: our sun shadows (1) or the game's (0).
shadows=1
; How much of the sun a shadow takes, 0 to 1.
shadow_strength=0.5
; Reflections on the water (1) or none (0).
reflections=1
; Ambient occlusion (1) or none (0).
ssao=1
; With our shadows: contact shadows, and how far towards the sun they look
; (8 to 64 world units).
contact_shadows=1
contact_shadow_length=32
```

## Reference: where things are

| What | Where |
|---|---|
| The launcher: start, version check, DLL injection | `src/launcher/main.cpp` |
| The DLL's start; which modules are changed and when | `src/hook/dllmain.cpp` |
| Paths in any language | `src/hook/paths.cpp` |
| Chat in any language | `src/hook/chat.cpp` |
| Any character drawn: the game's other fonts | `src/hook/glyphs.cpp` |
| Any character drawn: the system's fonts | `src/hook/sysfont.cpp` |
| UTF-8 ↔ UTF-16 | `src/hook/text.cpp` |
| Settings (`ujapi.ini`) | `src/hook/config.cpp` |
| The renderer chosen: Game.dll's `Direct3DCreate8` | `src/hook/render.cpp` |
| Direct3D 8 on Direct3D 11: the adapter, `CreateDevice` | `src/d3d11/direct3d.cpp` |
| … the device's state (transforms, states, lights) | `src/d3d11/device.cpp` |
| … textures, surfaces, buffers; pixel formats | `src/d3d11/resources.cpp` |
| … what a draw takes from the state; what a frame draws before its picture (both renderers) | `src/d3d11/frame.cpp`, `frame.h` |
| … drawing on Direct3D 11: states, buffers, textures, clear, Present | `src/d3d11/gpu.cpp` |
| … drawing on Vulkan: the same, its memory, pipelines, swap chain | `src/vk/vk.cpp` |
| … the fixed-function pipeline as HLSL (and the shadows' part) | `src/d3d11/hlsl.cpp` |
| … that HLSL as SPIR-V for Vulkan | `tools/spirv.sh`, `tools/spirv.cpp` → `src/vk/spirv.h` |
| The sun's shadows: where the shadow map looks from | `src/d3d11/frame.cpp` |
| … the shadow map, its casters, the game's own taken out | `src/d3d11/gpu.cpp`, `src/vk/vk.cpp` |
| The game's own unit shadows off; models culled with their shadows | `src/hook/render.cpp` |
| Reflections on the water: the depth from the camera, the waves | `src/d3d11/gpu.cpp`, `src/vk/vk.cpp` |
| … their shader (`ps_water`) | `src/d3d11/hlsl.cpp` |
| Which stage of the world a draw is (the water's, the opaque ones) | `src/hook/stages.cpp` |
| Ambient occlusion and contact shadows: their passes | `src/d3d11/gpu.cpp`, `src/vk/vk.cpp` |
| … their shaders (`AO_HLSL`) and how the world's draws take them | `src/d3d11/hlsl.cpp` |
| Hooking the IAT, patching code (probes, detours), the log | `src/hook/patch.cpp` |
| The test in a Windows VM | `tests/windows/` |

## Reference: the launcher (`src/launcher/main.cpp`)

1. Checks that the folder has `war3.exe` and `Game.dll`, and that
   Game.dll's file version is 1.26.0.6401.
2. Starts `war3.exe` suspended (`CreateProcessW`, the game folder as its
   current directory, the arguments passed on as given, in UTF-16).
3. Finds the entry point (EBX of the suspended thread is the PEB; the
   image base is at PEB+8; the entry point is in the image's headers),
   puts `jmp $` (`EB FE`) there and lets the process run until its main
   thread is on it. By then Windows' loader is done: war3.exe's imports
   are loaded, Storm.dll among them; Game.dll is not loaded yet.
4. Loads `ujapi.dll` on a thread of its own (`CreateRemoteThread` +
   `LoadLibraryW`), puts the entry point's two bytes back and resumes the
   game.

## Reference: The DLL's start (`src/hook/dllmain.cpp`)

On load, the DLL changes war3.exe and Storm.dll. war3.exe loads Game.dll
with `LoadLibraryA`, which is ours by then (`paths.cpp`): Game.dll is
changed as soon as it's loaded, before any of its code runs. Each module
gets both changes, paths and chat; Game.dll also gets the glyphs. Changes are made through each
module's import table (IAT), so they apply only to these three modules.
Other modules (Miles, drivers, Windows' own DLLs) keep their usual
behavior.

## Reference: Paths in any language (`src/hook/paths.cpp`)

The game's own strings are UTF-8, but it passes paths to Windows' A
functions, which read them in the system's code page. On a system whose
code page has no Cyrillic, a map in `Maps\Тест\Карта.w3m` can't be found
or opened. Even with a code page that has Cyrillic (1251), the map list
shows the names as broken text, because the names come in 1251 and the
game draws them as UTF-8.

So in war3.exe, Storm.dll and Game.dll, these imports take UTF-8 and call
the W function: `CreateFileA`, `FindFirstFileA`, `FindNextFileA`,
`GetFileAttributesA`, `SetFileAttributesA`, `CreateDirectoryA`,
`RemoveDirectoryA`, `DeleteFileA`, `CopyFileA`, `MoveFileA`,
`SetCurrentDirectoryA`, `GetDiskFreeSpaceA`, `LoadLibraryA`, and the
CRT's `fopen` (MSVCR80's own `_wfopen`, so its `fread`/`fclose` take the
`FILE`). What Windows gives back is turned into UTF-8 for the game:
`FindFirstFileA`/`FindNextFileA` (the names found), `GetModuleFileNameA`
(the game's folder) and `GetCommandLineA` (`-loadfile` with any path).

A string that isn't valid UTF-8 came from somewhere else (the registry,
an old file) and is read in the system's code page, as Windows would have
read it (`text.cpp`). A name found that is longer than the A structure
holds (260 bytes of UTF-8) is given as its short 8.3 name, or skipped
when it has none.

The same functions guard what's written (`writable`). `PreloadGenEnd`
gives a map a file of any name and text, and Miles loads every `.mix`,
`.asi`, `.m3d` and `.flt` in the game's folder as a library: a map could
run its own code at the game's next start. So a file is made, moved or
deleted only in the game's folder, and never with an extension Windows
runs or the game loads; the refused name is in `ujapi.log`, the game gets
ERROR_ACCESS_DENIED. A `.mix` that's already there is loaded as before.

Not changed: `CreateProcessA`, `ShellExecuteA`, `GetOpenFileNameA` (the
game doesn't use them for maps), the registry.

## Reference: Chat in any language (`src/hook/chat.cpp`)

The game's window is ANSI. A typed character arrives as `WM_CHAR` with a
byte in the system's code page; a character that the code page doesn't
have arrives as `?`. Game.dll's window procedure (+0x6c6aa0) turns the
byte into a character itself: below 0x80 as is, above by `GetACP` and its
own tables for 874, 1250, 1251, 1252 and 1254 (for any other code page,
the byte as is). It then passes the character on (+0x6c6040) and makes
UTF-8 of it.

- The game's message pumps (war3.exe, Storm.dll, Game.dll) take messages
  as Unicode: `PeekMessageA` → `PeekMessageW`, `GetMessageA` →
  `GetMessageW`. A `WM_CHAR` then carries the whole character code; the
  two UTF-16 halves of a character past 0xFFFF (an emoji) are joined into
  one message. The other character messages (`WM_SYSCHAR`,
  `WM_DEADCHAR`, `WM_SYSDEADCHAR`, `WM_IME_CHAR`) are converted back to
  the code page, as the game had them.
- `DispatchMessageA` sends a `WM_CHAR` of 0x80 or more to the ANSI
  procedure unchanged, with the `whole` flag set.
- One patch in Game.dll at +0x6c6b7e (`mov esi, ebx; and esi, 0xff`,
  checked before patching) jumps to code made at run time. With `whole`
  set, it clears the flag and passes the code on as the character
  (+0x6c6bee, without the tables). Otherwise it runs the original bytes
  and goes on to the tables (+0x6c6b86), so a `WM_CHAR` from anywhere
  else is handled the game's own way.

## Reference: Any character drawn (`src/hook/glyphs.cpp`, `src/hook/sysfont.cpp`)

The same as wc3-run's `game/glyphs.rs` and `fonts.rs`. The game draws
text with FreeType, inside Game.dll. A glyph not yet in a font's cache
(+0x7c5aa0) is rendered by +0x7c7cc0 (`FT_Get_Char_Index`,
`FT_Load_Glyph`, `FT_Render_Glyph`, an 8-bit gray bitmap copied out with
its metrics) and put on a page of the font's (+0x7c1c90: 256 by 256,
A8R8G8B8). A character that the text's font (`Fonts\FRIZQT__.TTF`, 277
characters: no Ё, €, CJK, emoji) has no glyph for came out as nothing,
not even a gap.

That render (+0x7c7cc0) is wrapped (a detour). When its face has no
glyph for the character:

1. The game's other fonts are tried in turn, smallest first (the Latin
   ones before the CJK ones): `Fonts\*.ttf`, `.otf`, `.ttc` from the
   `(listfile)` of each `*.mpq` in the game folder, read through Storm.dll
   (ordinals 266, 268, 269, 265, 253, 252). Each is loaded as the game
   loads a font (+0x7c9210, then looked up at +0x7c8430 in the table at
   +0xae71f4) and rendered by the game's FreeType at the same size
   (`FT_Set_Pixel_Sizes` +0x7cbbf0). In 1.26a, NIM has Ё and €;
   DFHei and the others have CJK.
2. Then the system draws it (`sysfont.cpp`): DirectWrite finds the first
   of the system's fonts that has the character (Segoe UI, Arial, Segoe
   UI Symbol, Microsoft YaHei, Yu Gothic, Meiryo, Malgun Gothic, Nirmala
   UI, Ebrima, Segoe UI Emoji, then the rest; for an emoji, the color
   fonts first), and Direct2D draws it white with its own colors (a DIB
   section; `D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT`). The game's render
   is then run for a character the face has (`H`, a stand-in), and right
   after FreeType's render a probe at +0x7c7d1d replaces the slot's bitmap
   and metrics with the system's glyph. The game lays it on the baseline
   as its own, and the slot is put back afterwards.
3. A glyph with colors of its own (an emoji) has them written onto its
   page by a probe at +0x7c1e06, a row at a time as the game copies it.
   The text's color tints it as it does any glyph (white: none).

A character no font has is remembered (with its size) and not looked for
again. No shaping or direction: Arabic letters stand alone, Hebrew goes
left to right.

## Reference: Direct3D 8 on Direct3D 11 (`src/d3d11/`)

wc3-run's Direct3D 8 (its `src/win/d3d8`, on wgpu) in C++ on Direct3D
11: the base the effects (shadows and the rest) are drawn on, as in
wc3-run, without drawing the scene again.

- `render.cpp`: Game.dll loads `d3d8.dll` and asks it for
  `Direct3DCreate8` (`GetProcAddress`, hooked in Game.dll's imports). With
  `renderer=d3d11` it gets ours, which first makes a Direct3D 11 device
  (feature level 10.0 or later: the shaders need Shader Model 4) and finds
  `d3dcompiler_47.dll`; without either, it calls the system's
  `Direct3DCreate8` and the game draws as before.
- `direct3d.cpp`: `IDirect3D8`. The adapter's name and IDs are the real
  one's (DXGI); its modes are the display's; its caps are a
  fixed-function device's, no shaders (wc3-run's), so the game draws with
  vertex formats. `CreateDevice` sets the x87 to single precision, as
  Direct3D 8 does without `D3DCREATE_FPU_PRESERVE` (the game's simulation
  then computes as on any other player's machine).
- `device.cpp`: `IDirect3DDevice8`, its state as Direct3D 8 keeps it
  (render and texture stage states with their defaults, transforms,
  lights, material, the stream and indices). Full screen is a window
  without borders over its monitor (the display's mode is kept; the
  picture is stretched over it).
- `resources.cpp`: textures, surfaces, vertex and index buffers keep
  their bytes in our memory; `Lock` gives the game a pointer to them.
- `frame.cpp`: each draw takes what it needs from the state (as wc3-run's
  `snap`: `Draw` in `frame.h`, the states as keys) and is given to the
  renderer (`Backend`: Direct3D 11's or Vulkan's), which records it; a
  frame's draws (a batch) are drawn at `Present`: the camera's depth, the
  ambient occlusion and the sun's shadow map first (what they need:
  `plan`, the same for both), then the picture.
- `gpu.cpp`: Direct3D 11's renderer.
  - A shader per vertex format and shading, made the first time a draw
    needs it (`hlsl.cpp`, compiled by `d3dcompiler_47.dll`); the states
    (texture stages, lights, material, fog, alpha test) are constants it
    branches on.
  - Blend, depth, rasterizer and sampler states made once each, and set
    only when they change (linear filtering is anisotropic, 16 times).
  - A static vertex or index buffer is copied to the GPU at its first
    draw after a `Lock`; a dynamic one's vertices and indices, and the
    `…UP` draws', are copied into rings (32 and 8 MB); a fan becomes a
    list (Direct3D 11 has none).
  - Textures are copied at their first draw after an unlock: DXT as BC1,
    BC2, BC3 when its size is whole 4x4 blocks, the rest as BGRA8.
  - The picture is drawn into a texture of the game's back buffer size
    and stretched onto the window at `Present` (no vsync in a window).
  - A `Clear` of the whole back buffer is Direct3D 11's; of a part, a
    triangle over it.
  - What a recorded draw uses stays as it was until the batch is drawn: a
    static buffer or a texture written again in its batch gets a new GPU
    copy (the old one kept until then), a full ring a new ring.
- Direct3D 8's pixel centres are on integers, Direct3D 11's on halves:
  vertices are moved half a pixel (pretransformed ones in pixels,
  transformed ones by their clip position).

## Reference: Direct3D 8 on Vulkan (`src/vk/`)

With `renderer=vulkan`: the same Direct3D 8 (`direct3d.cpp`,
`device.cpp`, `resources.cpp`, `frame.cpp`), drawn by Vulkan (`vk.cpp`)
instead of Direct3D 11, with every effect. Where Vulkan isn't (no
`vulkan-1.dll`, no device of Vulkan 1.1 or later that draws to a window),
Direct3D 11 draws, as with `renderer=d3d11`.

- **Loading:** `vulkan-1.dll` and its functions are taken at run time.
  The device: a discrete GPU first, then an integrated one, then any;
  anisotropy, BC textures and wireframe if it has them.
  `UJAPI_VK_VALIDATE=1` turns on the validation layer (if it's installed)
  and logs what it says.
- **Shaders:** one for every vertex format (`hlsl.cpp`'s generic one: what
  the format has is in the constants), as SPIR-V (`spirv.h`); a pipeline
  per vertex format, primitive and states, made the first time a draw
  needs it. Inputs the format hasn't are read from a buffer of zeros.
- **Direct3D's picture:** y down by a viewport of negative height (Vulkan
  1.1), clockwise front faces, the depth bias and blend as Direct3D 11's.
- **Frames:** two in flight, each with its command buffer, fence and
  rings (vertices, indices, pixels on their way: 16 MB chunks; constants:
  4 MB). Textures and static buffers are copied to the GPU's memory by
  commands recorded before the batch's passes. One written again in its
  batch gets a new copy, as on Direct3D 11. What a frame used is kept
  until its fence says the GPU is done.
- **Memory:** 64 MB blocks, parts of them given out (Vulkan allows few
  allocations).
- **Passes:** the camera's depth, the ambient occlusion (two), the sun's
  shadow map, then the picture into a back buffer of the game's size,
  copied for the water. The back buffer is stretched onto the swap
  chain's image (vsync in full screen: FIFO, else mailbox or immediate).
  The swap chain is made again when the window's size changes.
- Points aren't drawn (a point's size is the shader's to say in Vulkan;
  1.26a draws none in a game).

## Reference: The sun's shadows (`src/d3d11/gpu.cpp`, `hlsl.cpp`, `src/vk/vk.cpp`, `src/hook/render.cpp`)

wc3-run's (its `gpu.rs` and `game/view.rs`), with `renderer=d3d11` or
`vulkan` and `shadows=1`.

- **The sun:** the first directional light of the first lit draw of the
  world (a perspective camera over most of the picture). The shadow map
  (4096 by 4096, 32-bit depth) looks along it at what the camera sees of
  the ground: the camera's corner rays cut at the ground's lowest and
  highest heights (the ground's bounds from its vertices), 3000 units above
  for the casters. Its texels are on a grid of their own size, so the
  shadows' edges stay still while the camera moves.
- **Casters:** the world's lit draws that write depth (units, buildings,
  trees, doodads), drawn again from the sun, both faces, biased by their
  slope; their alpha test's holes are kept (leaves).
- **Receivers:** a lit draw of the world. Its vertex lighting is computed
  with and without the sun; the shadow map, compared at 9 places (a soft
  edge), says how much of the sun's part is taken, by `shadow_strength`
  (0.5: the ground in a shadow about 60% as bright as in the sun, as the
  game's own make it).
- **The game's own shadows:** the units' round ones are its option
  `unitshadows`, read as 0 (Game.dll's, Storm.dll's and war3.exe's
  `RegQueryValueExA`) and not written (the registry keeps the player's).
  The rest (buildings', trees', the map's `.shd`) are in the fog of war's
  16x16 textures (A8R8G8B8, drawn with the identity world and vertex
  format 0x112) together with the fog: they're copied to the GPU without
  the shadows (a texel's alpha less what its blue says: a shadow's alpha
  goes with its blue, 130 to 24).
- **What the game draws:** a model is tested against the picture by its
  sphere (+0x7b7510), the sphere its current sequence's (+0x509260). Both
  are replaced: the sphere is every sequence's and the model's together (a
  model whose sequence's extents were too small popped), and a model is
  drawn while its shadow is in the picture (a capsule from it along the
  sun, as far as the shadow of something its height reaches the ground):
  trees beside the picture still shadow the ground in it. The camera is
  each player's own: nothing of the game's state changes.

## Reference: Reflections on the water (`src/d3d11/gpu.cpp`, `hlsl.cpp`, `src/vk/vk.cpp`, `src/hook/stages.cpp`)

wc3-run's, with `renderer=d3d11` or `vulkan` and `reflections=1`.

- **Which draws are the water:** the world's draw of a stage (Game.dll
  +0x395620) is hooked, and the scene's two lists of models (opaque,
  translucent: what each stage put in them) are followed as the scene
  draws them (probes in its loops, +0x50b242, +0x50b404; emptied at
  +0x50b588), so each draw knows its stage (RenderEdge found these). The
  water: the water stage's draws that are blended (their alpha over
  what's there) and write no depth.
- **What it mirrors:** the game's water is drawn as the game draws it,
  and over it what it mirrors, found on the screen: from the water along
  the reflected ray, steps growing, the first place behind what was drawn
  there. The depth is the frame's casters drawn again from the camera
  (half size) before the picture; the colours are the last frame with
  water (copied at its end: one frame late, unseen). A hit is no further
  behind what was drawn than a thing's thickness (else the ray passed
  behind it and goes on). Faded at the picture's edges and far along the
  ray.
- **Ripples:** a seamless 512-unit tile of sharp waves made once (its
  slopes, mipmapped), two layers of it moving apart bend the ray; Fresnel
  says how much is mirrored.
- The game's camera looks down at 56 degrees: the water mirrors only
  what's tall and near its edge; a low camera (cinematics) shows more.

## Reference: Ambient occlusion and contact shadows (`src/d3d11/gpu.cpp`, `hlsl.cpp`, `src/vk/vk.cpp`)

wc3-run's, with `renderer=d3d11` or `vulkan`; `ssao=1`,
`contact_shadows=1` (that one with our shadows).

- **From what:** the camera's depth of the frame's casters (half the
  picture, the reflections' too), drawn before the picture when a draw of
  the world's opaque stages (the ground, doodads, units, destructibles,
  buildings) is in the frame.
- **Ambient occlusion** (a quarter of the picture): around each place (its
  normal from its neighbours in the depth), 12 places within 96 world
  units (a spiral turned by a noise each texel) say how much of the half
  space over it they close. Blurred up to half the picture, weighted by
  the distance from the camera (edges kept). It takes the sky's light
  (all but the sun's) from the opaque stages' draws, by 3 times what's
  closed.
- **Contact shadows** (in the blur pass, its second channel): from the
  place, lifted 3 units off its surface, 8 steps towards the sun
  (`contact_shadow_length`, 32 units), begun at a noise; the first point
  behind what's drawn there (by more than two of the depth's texels, less
  than 32 units) shades it, less the further. It takes the sun's light
  (what the shadow map left) where the shadow map is too coarse: a unit's
  feet, grass, the stones' bases; by `shadow_strength`.
- Both are subtle by day (the game's sky light is weak); the world's draws
  read both in one sample.

## Reference: testing

`tests/windows/run.sh [ujapi|plain]` tests in a Windows VM over SSH (host
`wc3vm`, the game in `C:\Games\WC3`, `C:\Games\shot.ps1` for screenshots).
It copies the build to `C:\Games\ujapi` and starts the game in the
desktop session (`start.ps1`, a scheduled task), with a map at
`Maps\Тест\Карта.w3m`. After the map loads, it types `text.txt` into the
chat (`type.exe`: `SendInput` with `KEYEVENTF_UNICODE`, which is how a
keyboard in any layout types). `MAP=` picks another map (Maps\Melee's,
or a path under Maps; its extension kept). Screenshots go to `build/shot-*.png`, the
log to `build/ujapi.log`. `start.ps1 menu` starts the game to the menu.
`RENDERER=d3d11|vulkan|native` writes an `ujapi.ini` with it (without it,
none: the defaults); `WAIT=` is how long the map loads (40 seconds).

Vulkan in the VM: Parallels has no Vulkan driver, so Mesa's Dozen (Vulkan
on Direct3D 12, here on the Microsoft Basic Render Driver: slow,
software, not conformant, for testing only) is in `C:\Games\vk`
(`vulkan_dzn.dll`, `dxil.dll`, `dzn_icd.x86.json`, from Mesa's 32-bit
Windows build), registered nowhere: `VK_ICD='C:\Games\vk\dzn_icd.x86.json'`
gives the loader only it (`VK_DRIVER_FILES`, set by `start.ps1`). The
loader reads that only in the desktop session (a scheduled task), not
over SSH. On a real machine the GPU's own driver is found as usual.

Checked (2026-12-05, Windows 11, code page 1252, which has no Cyrillic):

- `plain`: war3.exe alone doesn't load the map; the screen stays black.
- `ujapi`: the map loads; the chat message `Привет, мир! Ёё ä € 中 😀` is
  sent and drawn as typed: Ё and € from the game's NIM, 中 from its CJK
  fonts, 😀 in color from Segoe UI Emoji.
- `ujapi` with `renderer=d3d11` (Parallels' Direct3D 11, feature level
  11.0): the map, the menu and its scene look as with the game's own
  Direct3D 8 (`renderer=native`), the minimap too.
- `MAP='Test\WildForestReflect.w3x' run.sh` (wc3-run's map with water at
  the start, copied to `Maps\Test`): the shore's rocks, a tree and the
  ship are mirrored in the water, the ripples bend them; with
  `reflections=0` the water is the game's.
- `ujapi` with ambient occlusion and contact shadows (the AO texture drawn
  as the world's colour, to see it): the trees, the gold mine, the town
  hall's walls occluded, the open ground not; contact shadows at the
  footmen's feet and the trees' bases.
- `ujapi` with shadows: units, the gold mine, trees and buildings cast
  the sun's shadows; the units' round shadows and the game's own tree
  shadows are gone; the registry's `unitshadows` is still 1.
- `RENDERER=vulkan VK_ICD=… WAIT=90 run.sh` (Dozen): BootyBay looks as
  with `renderer=d3d11`, the sun's shadows too; WildForestReflect's water
  mirrors the shore, the ship and the trees as on Direct3D 11.
- The same with the AO texture drawn as the world's colour (red: ambient
  occlusion, green: contact shadows), on Vulkan and on Direct3D 11: alike;
  the trees, the gold mine, the town hall's walls occluded, contact
  shadows at the footmen's feet and the trees' bases.
