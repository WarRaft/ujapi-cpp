# ujapi-cpp

A launcher for Warcraft III 1.26a on Windows that changes the game from
inside: `ujapi.exe` starts the game's `war3.exe` with `ujapi.dll` loaded
into it, and the DLL hooks the game's functions.

- **Done:** paths in any language (maps and folders with Cyrillic names),
  chat in any language, any character drawn (the game's other fonts, then
  the system's, color emoji too).
- **Planned:** shadows, fog.

Only 1.26a (Game.dll 1.26.0.6401): the launcher refuses any other
version, and the DLL checks the game's bytes before patching them.

## Use

```
ujapi.exe <game folder> [war3.exe's arguments...]
ujapi.exe "C:\Games\Warcraft III" -window -loadfile "Maps\Тест\Карта.w3m"
```

`ujapi.dll` must be next to `ujapi.exe`. The launcher waits for the game
to exit and returns the game's exit code. The DLL writes what it changed
to `ujapi.log`, next to itself.

Both files are 32-bit, like the game. The MinGW build links its runtime
in statically; the C runtime is Windows' UCRT, which is built into
Windows 10 and 11 (on 7 and 8.1, it's the KB2999226 update).

## Build

- macOS or Linux: `./build.sh` (MinGW-w64 i686: `i686-w64-mingw32-g++`;
  on macOS, `brew install mingw-w64`). Output: `build/ujapi.exe` and
  `build/ujapi.dll`.
- Windows: `cmake -B build -A Win32 && cmake --build build --config Release`.

## Where things are

| What | Where |
|---|---|
| The launcher: start, version check, DLL injection | `src/launcher/main.cpp` |
| The DLL's start; which modules are changed and when | `src/hook/dllmain.cpp` |
| Paths in any language | `src/hook/paths.cpp` |
| Chat in any language | `src/hook/chat.cpp` |
| Any character drawn: the game's other fonts | `src/hook/glyphs.cpp` |
| Any character drawn: the system's fonts | `src/hook/sysfont.cpp` |
| UTF-8 ↔ UTF-16 | `src/hook/text.cpp` |
| Hooking the IAT, patching code (probes, detours), the log | `src/hook/patch.cpp` |
| The test in a Windows VM | `tests/windows/` |

### The launcher (`src/launcher/main.cpp`)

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

### The DLL's start (`src/hook/dllmain.cpp`)

On load, the DLL changes war3.exe and Storm.dll. war3.exe loads Game.dll
with `LoadLibraryA`, which is ours by then (`paths.cpp`): Game.dll is
changed as soon as it's loaded, before any of its code runs. Each module
gets both changes, paths and chat; Game.dll also gets the glyphs. Changes are made through each
module's import table (IAT), so they apply only to these three modules.
Other modules (Miles, drivers, Windows' own DLLs) keep their usual
behavior.

### Paths in any language (`src/hook/paths.cpp`)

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

Not changed: `CreateProcessA`, `ShellExecuteA`, `GetOpenFileNameA` (the
game doesn't use them for maps), the registry.

### Chat in any language (`src/hook/chat.cpp`)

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

### Any character drawn (`src/hook/glyphs.cpp`, `src/hook/sysfont.cpp`)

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

## Testing

`tests/windows/run.sh [ujapi|plain]` tests in a Windows VM over SSH (host
`wc3vm`, the game in `C:\Games\WC3`, `C:\Games\shot.ps1` for screenshots).
It copies the build to `C:\Games\ujapi` and starts the game in the
desktop session (`start.ps1`, a scheduled task), with a map at
`Maps\Тест\Карта.w3m`. After the map loads, it types `text.txt` into the
chat (`type.exe`: `SendInput` with `KEYEVENTF_UNICODE`, which is how a
keyboard in any layout types). Screenshots go to `build/shot-*.png`, the
log to `build/ujapi.log`. `start.ps1 menu` starts the game to the menu.

Checked (2026-12-05, Windows 11, code page 1252, which has no Cyrillic):

- `plain`: war3.exe alone doesn't load the map; the screen stays black.
- `ujapi`: the map loads; the chat message `Привет, мир! Ёё ä € 中 😀` is
  sent and drawn as typed: Ё and € from the game's NIM, 中 from its CJK
  fonts, 😀 in color from Segoe UI Emoji.
- Not checked yet: the map list in the menu (names from `FindFirstFileA`).
