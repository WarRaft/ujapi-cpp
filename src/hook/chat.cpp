// Typed text in any language. The game's window is ANSI: a typed character
// comes as a byte of the system's code page (WM_CHAR), one the code page
// doesn't have as '?'. Game.dll's window procedure (+0x6c6aa0) makes it a
// character itself: below 0x80 as it is, above by GetACP and its own tables
// of 874, 1250, 1251, 1252, 1254 (any other code page: the byte as it is),
// then hands it on (+0x6c6040, 1 a character) as UTF-8.
//
// So the game's message pumps take messages as Unicode (PeekMessageW,
// GetMessageW): a WM_CHAR is the character's code, whole (two UTF-16 halves
// of one past 0xFFFF made one), and DispatchMessageA hands it to the ANSI
// procedure as it is. There one patch (+0x6c6b7e) takes a character so
// dispatched as it is, without the tables; a WM_CHAR from anywhere else
// goes the game's way. The other character messages (WM_SYSCHAR,
// WM_DEADCHAR, WM_SYSDEADCHAR, WM_IME_CHAR) are given back in the code page,
// as the game had them.
#include "hook.h"
#include "patch.h"

#include <windows.h>

#include <cstring>

namespace ujapi {
namespace {

// Game.dll 1.26a: the WM_CHAR case, `mov esi, ebx; and esi, 0xff` (EBX the
// WPARAM, 0x20 or more), then the tables from +0x6c6b86.
const uintptr_t TAKEN = 0x6c6b7e;
const uint8_t TAKEN_BYTES[] = {0x8B, 0xF3, 0x81, 0xE6, 0xFF, 0x00, 0x00, 0x00};
const uintptr_t TABLES = 0x6c6b86;
// The character made, in EAX: `movsx ecx, word ptr [esp+0x20]`, then it's
// handed on.
const uintptr_t MADE = 0x6c6bee;
const uint8_t MADE_BYTES[] = {0x0F, 0xBF, 0x4C, 0x24, 0x20};

// 1 while a WM_CHAR with a whole character is dispatched; the patch clears it.
volatile uint8_t whole;

// A first UTF-16 half waiting for its second.
WPARAM high;

// A message taken as Unicode, as the game is to have it.
void taken(MSG *m, bool removed) {
    switch (m->message) {
    case WM_CHAR:
        if (m->wParam >= 0xD800 && m->wParam < 0xDC00) {
            if (removed) {
                high = m->wParam;
                m->message = WM_NULL;
            }
        } else if (m->wParam >= 0xDC00 && m->wParam < 0xE000) {
            if (high) {
                m->wParam = 0x10000 + ((high - 0xD800) << 10) + (m->wParam - 0xDC00);
            }
            if (removed) {
                high = 0;
            }
        }
        break;
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
    case WM_IME_CHAR:
        if (m->wParam >= 0x80) {
            wchar_t w = static_cast<wchar_t>(m->wParam);
            char b[2] = {};
            int n = WideCharToMultiByte(CP_ACP, 0, &w, 1, b, 2, nullptr, nullptr);
            m->wParam = n == 2 ? (static_cast<uint8_t>(b[0]) << 8) | static_cast<uint8_t>(b[1]) : static_cast<uint8_t>(b[0]);
        }
        break;
    }
}

BOOL WINAPI peek_message(LPMSG m, HWND w, UINT from, UINT to, UINT remove) {
    if (!PeekMessageW(m, w, from, to, remove)) {
        return FALSE;
    }
    taken(m, remove & PM_REMOVE);
    return TRUE;
}

BOOL WINAPI get_message(LPMSG m, HWND w, UINT from, UINT to) {
    BOOL r = GetMessageW(m, w, from, to);
    if (r > 0) {
        taken(m, true);
    }
    return r;
}

LRESULT WINAPI dispatch_message(const MSG *m) {
    if (m->message != WM_CHAR || m->wParam < 0x80) {
        return DispatchMessageA(m);
    }
    whole = 1;
    LRESULT r = DispatchMessageA(m);
    whole = 0;
    return r;
}

// At TAKEN: a whole character (`whole`) goes to MADE as it is; any other
// takes the game's way.
void patch_taken(uint8_t *game) {
    uint8_t *taken = game + TAKEN;
    if (!is(taken, TAKEN_BYTES, sizeof TAKEN_BYTES) || !is(game + MADE, MADE_BYTES, sizeof MADE_BYTES)) {
        log("chat: Game.dll's WM_CHAR isn't 1.26a's, not changed");
        return;
    }
    uint8_t *c = code(64);
    uint8_t *p = c;
    uint32_t flag = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&whole));
    // cmp byte ptr [whole], 0
    *p++ = 0x80, *p++ = 0x3D, std::memcpy(p, &flag, 4), p += 4, *p++ = 0x00;
    // je game
    *p++ = 0x74, *p++ = 7 + 2 + 5;
    // mov byte ptr [whole], 0
    *p++ = 0xC6, *p++ = 0x05, std::memcpy(p, &flag, 4), p += 4, *p++ = 0x00;
    // mov eax, ebx
    *p++ = 0x8B, *p++ = 0xC3;
    // jmp MADE
    jmp(p, game + MADE), p += 5;
    // game: what was at TAKEN, then on to the tables
    std::memcpy(p, TAKEN_BYTES, sizeof TAKEN_BYTES), p += sizeof TAKEN_BYTES;
    jmp(p, game + TABLES);

    // jmp c (from TAKEN), the rest of what was there nops.
    uint8_t at[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(c) - reinterpret_cast<intptr_t>(taken + 5));
    std::memcpy(at + 1, &rel, 4);
    write(taken, at, sizeof at);
    log("chat: Game.dll's WM_CHAR patched");
}

} // namespace

void chat(HMODULE module, const char *name, bool game) {
    int n = 0;
    n += import(module, "USER32.dll", "PeekMessageA", reinterpret_cast<void *>(peek_message)) != nullptr;
    n += import(module, "USER32.dll", "GetMessageA", reinterpret_cast<void *>(get_message)) != nullptr;
    n += import(module, "USER32.dll", "DispatchMessageA", reinterpret_cast<void *>(dispatch_message)) != nullptr;
    log("chat: %s, %d functions", name, n);
    if (game) {
        patch_taken(reinterpret_cast<uint8_t *>(module));
    }
}

} // namespace ujapi
