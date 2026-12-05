# ujapi-cpp

A launcher for Warcraft III 1.26a on Windows that changes the game from
inside: `ujapi.exe` starts the game's `war3.exe` with `ujapi.dll` loaded
into it, and the DLL hooks the game's functions.

- **Done:** paths in any language (maps and folders with Cyrillic names),
  chat in any language.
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
| UTF-8 ↔ UTF-16 | `src/hook/text.cpp` |
| Hooking the IAT, patching code, the log | `src/hook/patch.cpp` |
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
gets both changes, paths and chat. Changes are made through each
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

Wanted for later: a character that the game's font
(`Fonts\FRIZQT__.TTF`, 277 characters) has no glyph for is not drawn:
Ё, €, CJK, emoji. That is a separate task, drawing glyphs from the
game's other fonts and the system's, as in wc3-run (`game/glyphs.rs`).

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
- `ujapi`: the map loads; the chat message `Привет, мир! ä` is sent and
  shown as typed. Ё, €, 中 and 😀 are missing from the screen because the
  font has no glyphs for them (see above).
- Not checked yet: the map list in the menu (names from `FindFirstFileA`).
