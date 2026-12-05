// Characters drawn whatever font has them: the text's font first, then the
// game's other fonts, then the system's (sysfont.cpp: DirectWrite, color
// emoji). The same as wc3-run's game/glyphs.rs.
//
// The game draws text with FreeType, inside Game.dll: a glyph not yet in a
// font's cache (+0x7c5aa0) is rendered (+0x7c7cc0: FT_Get_Char_Index,
// FT_Load_Glyph, FT_Render_Glyph, an 8-bit gray bitmap copied out with its
// metrics) and put on a page of the font's (+0x7c1c90: 256 by 256,
// A8R8G8B8, each pixel `alpha << 24 | 0xFFFFFF`). A character its face has
// no glyph for came out as nothing, not even a gap.
//
// So that render is wrapped. Its face failing, the game's other fonts
// (Fonts\*.ttf, .otf, .ttc in its archives, smallest first: the Latin ones
// before the CJK ones) are tried in turn, loaded as the game loads a font
// (+0x7c9210) and rendered by the game's FreeType at the same size. Them
// failing too, the system draws it: the game's render is run for a
// character the face has (a stand-in), and right after FreeType's render
// (+0x7c7d1d) the slot's bitmap and metrics are made the system's glyph's,
// so the game lays it on the baseline as its own (then they're put back).
// A glyph with colors of its own (an emoji) has them written onto its page,
// a row at a time as the game copies it (+0x7c1e06); the text's color
// tints it as it does any glyph (white: none).
#include "hook.h"
#include "patch.h"
#include "sysfont.h"
#include "text.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ujapi {
namespace {

// Game.dll 1.26a, from its base.
// Renders a glyph: fastcall(face, max rows; char, baseline, out, flags), 0
// when the face has none.
const uintptr_t RENDER = 0x7c7cc0;
const uint8_t RENDER_BYTES[] = {0x83, 0xEC, 0x0C, 0x53, 0x55};
// In it, just after FT_Render_Glyph: `mov eax, [esi+0x54]` (ESI the face,
// +0x54 its glyph slot), `cmp ebx, [eax+0x4c]`.
const uintptr_t RENDERED = 0x7c7d1d;
const uint8_t RENDERED_BYTES[] = {0x8B, 0x46, 0x54, 0x3B, 0x58, 0x4C};
// A page's filling, a glyph's row copied: `add ebp, [esp+0x24]` (EBP the
// row in the glyph's bitmap), `add esi, 0x400` (ESI the page's row); EDI
// the glyph (+0x1c its bitmap, +0x28 width, +0x3c pitch).
const uintptr_t ROW = 0x7c1e06;
const uint8_t ROW_BYTES[] = {0x03, 0x6C, 0x24, 0x24, 0x81, 0xC6, 0x00, 0x04, 0x00, 0x00};
// Loads a font file as the game does: fastcall(name, library).
const uintptr_t LOAD = 0x7c9210;
const uint8_t LOAD_BYTES[] = {0x83, 0xEC, 0x0C, 0x55, 0x8B, 0xEA};
// The fonts loaded, by name (thiscall(table; name): +0x24 the face).
const uintptr_t LOADED = 0xae71f4;
const uintptr_t LOOKUP = 0x7c8430;
// FT_Get_Char_Index: fastcall(face, char).
const uintptr_t CHAR_INDEX = 0x7c9e50;
// FT_Set_Pixel_Sizes: fastcall(face, width; height).
const uintptr_t PIXEL_SIZES = 0x7cbbf0;

// FreeType 2.0's glyph slot: the metrics (26.6), the advance, the bitmap
// (rows, width, pitch, buffer), where it is from the pen.
const uint32_t METRICS = 0x18;
const uint32_t ADVANCE = 0x40;
const uint32_t BITMAP = 0x4C;
const uint32_t BITMAP_LEFT = 0x64;
// The slot's bytes the system's glyph is put in (put back after).
const uint32_t SPAN_FROM = METRICS, SPAN_TO = BITMAP_LEFT + 8;

using render_t = uint32_t(__fastcall *)(uint32_t face, uint32_t max_rows, uint32_t code, uint32_t baseline, uint32_t out, uint32_t flags);
using load_t = uint32_t(__fastcall *)(const char *name, uint32_t library);
// thiscall(table; name): as fastcall, EDX unused.
using lookup_t = uint32_t(__fastcall *)(uint32_t table, uint32_t unused, const char *name);
using char_index_t = uint32_t(__fastcall *)(uint32_t face, uint32_t code);
using pixel_sizes_t = uint32_t(__fastcall *)(uint32_t face, uint32_t width, uint32_t height);

uint8_t *game;
render_t original;

CRITICAL_SECTION lock;

// The game's other fonts' faces, loaded when first wanted.
bool faces_made;
std::vector<uint32_t> faces;
// Characters (and sizes) no font has: not asked again.
std::set<std::pair<uint32_t, uint32_t>> none;

// The system's glyph being rendered in place of the stand-in: the face, its
// slot's bytes to write, then the bytes it had.
struct Swap {
    uint32_t face = 0;
    std::vector<uint8_t> ours, theirs;
    bool active = false, done = false;
} swap;

// Glyphs with colors, by the bitmap the game keeps of them.
struct Colored {
    uint32_t pitch, width;
    // The bitmap as the game was given it (a later glyph in the same memory
    // isn't this one).
    std::vector<uint8_t> alpha, rgba;
};
std::map<uint32_t, Colored> colors;

uint32_t read(uint32_t at) {
    uint32_t v;
    std::memcpy(&v, reinterpret_cast<void *>(static_cast<uintptr_t>(at)), 4);
    return v;
}

template <class T> T at(uintptr_t rva) {
    return reinterpret_cast<T>(game + rva);
}

// Storm.dll's, by ordinal (stdcall).
struct Storm {
    BOOL(WINAPI *open_archive)(const char *, DWORD, DWORD, HANDLE *);
    BOOL(WINAPI *close_archive)(HANDLE);
    BOOL(WINAPI *open_file)(HANDLE, const char *, DWORD, HANDLE *);
    DWORD(WINAPI *file_size)(HANDLE, DWORD *);
    BOOL(WINAPI *read_file)(HANDLE, void *, DWORD, DWORD *, LPOVERLAPPED);
    BOOL(WINAPI *close_file)(HANDLE);
};

bool storm(Storm &s) {
    HMODULE m = GetModuleHandleA("storm.dll");
    if (!m) {
        return false;
    }
    auto get = [&](int ordinal) { return reinterpret_cast<void *>(GetProcAddress(m, MAKEINTRESOURCEA(ordinal))); };
    s.open_archive = reinterpret_cast<decltype(s.open_archive)>(get(266));
    s.close_archive = reinterpret_cast<decltype(s.close_archive)>(get(252));
    s.open_file = reinterpret_cast<decltype(s.open_file)>(get(268));
    s.file_size = reinterpret_cast<decltype(s.file_size)>(get(265));
    s.read_file = reinterpret_cast<decltype(s.read_file)>(get(269));
    s.close_file = reinterpret_cast<decltype(s.close_file)>(get(253));
    return s.open_archive && s.close_archive && s.open_file && s.file_size && s.read_file && s.close_file;
}

bool font_name(const std::string &n) {
    if (n.size() < 10 || _strnicmp(n.c_str(), "Fonts\\", 6) != 0) {
        return false;
    }
    std::string ext = n.substr(n.size() - 4);
    return _stricmp(ext.c_str(), ".ttf") == 0 || _stricmp(ext.c_str(), ".otf") == 0 || _stricmp(ext.c_str(), ".ttc") == 0;
}

// The game's fonts: (size, name) from each archive of the game's folder
// (its (listfile)), the smallest first.
std::vector<std::pair<uint32_t, std::string>> font_names() {
    std::vector<std::pair<uint32_t, std::string>> names;
    Storm s;
    if (!storm(s)) {
        log("glyphs: Storm.dll's file functions not found");
        return names;
    }
    wchar_t self[32768];
    DWORD n = GetModuleFileNameW(nullptr, self, 32768);
    std::wstring folder(self, n);
    folder = folder.substr(0, folder.find_last_of(L'\\') + 1);
    std::vector<std::wstring> archives;
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((folder + L"*.mpq").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            archives.push_back(f.cFileName);
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    std::sort(archives.begin(), archives.end());
    for (const std::wstring &a : archives) {
        HANDLE mpq = nullptr;
        if (!s.open_archive(narrow((folder + a).c_str()).c_str(), 0, 0, &mpq)) {
            continue;
        }
        HANDLE list = nullptr;
        if (s.open_file(mpq, "(listfile)", 0, &list)) {
            DWORD size = s.file_size(list, nullptr);
            std::string text(size, '\0');
            DWORD got = 0;
            s.read_file(list, &text[0], size, &got, nullptr);
            text.resize(got);
            s.close_file(list);
            size_t from = 0;
            while (from < text.size()) {
                size_t end = text.find_first_of("\r\n;", from);
                std::string name = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
                from = end == std::string::npos ? text.size() : end + 1;
                if (!font_name(name)) {
                    continue;
                }
                bool known = false;
                for (auto &k : names) {
                    known |= _stricmp(k.second.c_str(), name.c_str()) == 0;
                }
                HANDLE file = nullptr;
                if (known || !s.open_file(mpq, name.c_str(), 0, &file)) {
                    continue;
                }
                names.push_back({s.file_size(file, nullptr), name});
                s.close_file(file);
            }
        }
        s.close_archive(mpq);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// The faces of the game's fonts, `face`'s library's.
const std::vector<uint32_t> &game_faces(uint32_t face) {
    if (faces_made) {
        return faces;
    }
    faces_made = true;
    uint32_t library = read(read(face + 0x60) + 4);
    std::string loaded;
    for (auto &n : font_names()) {
        at<load_t>(LOAD)(n.second.c_str(), library);
        uint32_t entry = at<lookup_t>(LOOKUP)(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(game + LOADED)), 0, n.second.c_str());
        if (entry && read(entry + 0x24)) {
            faces.push_back(read(entry + 0x24));
            loaded += " " + n.second;
        }
    }
    log("glyphs: the game's fonts:%s", loaded.c_str());
    return faces;
}

void put(std::vector<uint8_t> &b, uint32_t at, int32_t v) {
    std::memcpy(&b[at - SPAN_FROM], &v, 4);
}

// The slot's bytes from its metrics to bitmap_top for a glyph drawn by the
// system (its bitmap at `buffer`).
std::vector<uint8_t> slot_bytes(const Glyph &g, uint32_t buffer) {
    std::vector<uint8_t> b(SPAN_TO - SPAN_FROM, 0);
    int32_t w = static_cast<int32_t>(g.width), h = static_cast<int32_t>(g.rows);
    // width, height, horiBearingX, horiBearingY, horiAdvance (26.6)
    int32_t metrics[] = {w, h, g.left, g.top, g.advance};
    for (int i = 0; i < 5; i++) {
        put(b, METRICS + 4 * i, metrics[i] * 64);
    }
    put(b, ADVANCE, g.advance * 64);
    int32_t bitmap[] = {h, w, w, static_cast<int32_t>(buffer)};
    for (int i = 0; i < 4; i++) {
        put(b, BITMAP + 4 * i, bitmap[i]);
    }
    put(b, BITMAP + 0x10, 256 | 2 << 16); // num_grays, pixel_mode: grays
    put(b, BITMAP_LEFT, g.left);
    put(b, BITMAP_LEFT + 4, g.top);
    return b;
}

uint32_t render_locked(uint32_t face, uint32_t max_rows, uint32_t code, uint32_t baseline, uint32_t out, uint32_t flags) {
    uint32_t r = original(face, max_rows, code, baseline, out, flags);
    if (r != 0 || code < 0x20) {
        return r;
    }
    uint32_t size = read(face + 0x58) + 0xC;
    uint16_t x_ppem, y_ppem;
    std::memcpy(&x_ppem, reinterpret_cast<void *>(static_cast<uintptr_t>(size)), 2);
    std::memcpy(&y_ppem, reinterpret_cast<void *>(static_cast<uintptr_t>(size + 2)), 2);
    auto key = std::make_pair(code, static_cast<uint32_t>(y_ppem));
    if (none.count(key)) {
        return 0;
    }
    auto char_index = at<char_index_t>(CHAR_INDEX);
    for (uint32_t f : game_faces(face)) {
        if (f == face || char_index(f, code) == 0) {
            continue;
        }
        at<pixel_sizes_t>(PIXEL_SIZES)(f, x_ppem, y_ppem);
        r = original(f, max_rows, code, baseline, out, flags);
        if (r != 0) {
            return r;
        }
    }
    Glyph g;
    uint32_t stand_in = 0;
    for (char c : {'H', '0', 'x', '.'}) {
        if (char_index(face, static_cast<uint8_t>(c))) {
            stand_in = static_cast<uint8_t>(c);
            break;
        }
    }
    if (!stand_in || !system_glyph(code, y_ppem, g)) {
        none.insert(key);
        return 0;
    }
    std::vector<uint8_t> alpha(g.width * g.rows);
    for (size_t i = 0; i < alpha.size(); i++) {
        alpha[i] = g.rgba[i * 4 + 3];
    }
    uint8_t *buffer = static_cast<uint8_t *>(std::malloc(alpha.size()));
    std::memcpy(buffer, alpha.data(), alpha.size());
    swap.face = face;
    swap.ours = slot_bytes(g, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(buffer)));
    swap.active = true;
    swap.done = false;
    r = original(face, max_rows, stand_in, baseline, out, flags);
    if (swap.done) {
        std::memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(read(face + 0x54) + SPAN_FROM)), swap.theirs.data(), swap.theirs.size());
    }
    swap.active = swap.done = false;
    std::free(buffer);
    if (r != 0 && g.color) {
        uint32_t kept = read(out), width = read(out + 8), rows = read(out + 0xC), pitch = read(out + 0x10);
        if (kept && width == g.width && pitch == g.width) {
            auto p = reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(kept));
            colors[kept] = Colored{pitch, width, std::vector<uint8_t>(p, p + pitch * rows), std::move(g.rgba)};
        }
    }
    return r;
}

uint32_t __fastcall render(uint32_t face, uint32_t max_rows, uint32_t code, uint32_t baseline, uint32_t out, uint32_t flags) {
    EnterCriticalSection(&lock);
    uint32_t r = render_locked(face, max_rows, code, baseline, out, flags);
    LeaveCriticalSection(&lock);
    return r;
}

// After FreeType's render: the stand-in's slot made the system's glyph.
void rendered(Regs *r) {
    if (!swap.active || swap.done || swap.face != r->esi) {
        return;
    }
    auto at = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(read(r->esi + 0x54) + SPAN_FROM));
    swap.theirs.assign(at, at + (SPAN_TO - SPAN_FROM));
    std::memcpy(at, swap.ours.data(), swap.ours.size());
    swap.done = true;
}

// A glyph's row on its page: a colored glyph's colors over it.
void row(Regs *r) {
    if (colors.empty()) {
        return;
    }
    uint32_t glyph = r->edi;
    uint32_t kept = read(glyph + 0x1C);
    auto it = colors.find(kept);
    if (it == colors.end()) {
        return;
    }
    const Colored &c = it->second;
    size_t y = (r->ebp - kept) / c.pitch;
    size_t pitch = c.pitch, width = c.width;
    if (y * pitch + width > c.alpha.size() || read(glyph + 0x28) != c.width) {
        return;
    }
    auto bitmap_row = reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(r->ebp));
    if (std::memcmp(bitmap_row, &c.alpha[y * pitch], width) != 0) {
        return;
    }
    auto page = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(r->esi));
    for (size_t x = 0; x < width; x++) {
        const uint8_t *p = &c.rgba[(y * width + x) * 4];
        if (p[3]) {
            uint8_t argb[4] = {p[2], p[1], p[0], p[3]};
            std::memcpy(page + 4 * x, argb, 4);
        }
    }
}

} // namespace

void glyphs(HMODULE module) {
    game = reinterpret_cast<uint8_t *>(module);
    if (!is(game + RENDER, RENDER_BYTES, sizeof RENDER_BYTES) || !is(game + RENDERED, RENDERED_BYTES, sizeof RENDERED_BYTES) ||
        !is(game + ROW, ROW_BYTES, sizeof ROW_BYTES) || !is(game + LOAD, LOAD_BYTES, sizeof LOAD_BYTES)) {
        log("glyphs: Game.dll's text isn't 1.26a's, not changed");
        return;
    }
    InitializeCriticalSection(&lock);
    original = reinterpret_cast<render_t>(detour(game + RENDER, sizeof RENDER_BYTES, reinterpret_cast<void *>(render)));
    if (!original || !probe(game + RENDERED, sizeof RENDERED_BYTES, rendered) || !probe(game + ROW, sizeof ROW_BYTES, row)) {
        log("glyphs: not patched");
        return;
    }
    log("glyphs: Game.dll's glyph render wrapped");
}

} // namespace ujapi
