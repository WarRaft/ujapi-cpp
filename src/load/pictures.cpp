// The textures' JPEG pictures decoded on other cores while the game goes on.
// Only with our renderer (renderer=d3d11 or vulkan).
//
// The game's way. A .blp is mostly JPEG: one for each of the texture's
// levels (mips), decoded by Intel's ijl15.dll on the one thread that loads
// the map. A map's loading reads thousands.
//
// A texture is filled by one function of the game's (Blp_Level, +0x4df3a0),
// called with what it is to do:
//   0  read every level of the file: ijlRead for each, into a buffer;
//   1  give the address of one level's pixels. The caller then locks that
//      level of the Direct3D texture, copies them there and unlocks it;
//   2  free the buffer.
//
// Ours.
//   0  ijlRead (Game.dll's import of it is ours) decodes nothing: the
//      JPEG's bytes are copied, for later (Picture);
//   1  the Lock that follows (picture_for, called by our Direct3D 8) tells
//      where the pixels should be in the end, and the level remembers its
//      picture. What the game copies there now is rubbish: nobody reads it.
//      (With 16-bit textures it makes the pixels smaller as it copies: so
//      do the threads);
//   2  the copying is over, so the pictures go to the threads.
// Whoever wants a level's pixels (its copy for the graphics card as it's
// first drawn; another Lock) waits for that level's picture alone. Most are
// ready long before.
//
// The decoder is our own (jpeg.cpp), the same as ijl15.dll to the byte: that
// one can't be used by two threads at once. A JPEG of a kind BLP files don't
// have, or a broken one, isn't put off: ijl15.dll's, at once.
//
// Why only with our renderer: with the system's Direct3D 8 a level can't be
// written after its Unlock (and a texture may be used by one thread only).
// To have this there, the buffer of step 0 must be ours, and steps 1 and 2
// done later, from the game's thread, before the texture is first drawn
// (IDirect3DDevice8::SetTexture).
#include "pictures.h"
#include "jpeg.h"
#include "load.h"

#include "../hook/config.h"
#include "../hook/patch.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace ujapi {
namespace load {

struct Picture {
    std::vector<uint8_t> jpeg;
    UINT w, h;
    // Where the pixels go: the buffer (32 bits each), or the level of the
    // texture, in its format.
    uint8_t *to;
    D3DFORMAT format = D3DFMT_A8R8G8B8;
    // Decoded once, by whoever is first; the others wait in call_once.
    std::once_flag once;
    // check=1: what the game's own way put there.
    std::vector<uint8_t> theirs;
};

namespace {

// fastcall(what, width; height, level, the texture, where to put a row's
// bytes, where to put the pixels' address).
//   push ecx / sub ecx, 0 / push esi / mov esi, edx
const uint32_t LEVEL = 0x4df3a0;
const uint8_t LEVEL_STARTS[] = {0x51, 0x83, 0xE9, 0x00, 0x56, 0x8B, 0xF2};
using level_t = void(__fastcall *)(uint32_t what, uint32_t w, uint32_t h, uint32_t level, void *texture, uint32_t *row, uint8_t **pixels);
level_t original;

// ijl15.dll's #4, ijlRead(a structure, what to do).
using ijl_read_t = int(__stdcall *)(void *, int);
ijl_read_t ijl_read;
const int IJL_JBUFF_READWHOLEIMAGE = 3;
const uint32_t IJL_OTHER = 0xFF;
// The structure's words by place.
enum { USE_PROPERTIES = 0, DIB_BYTES = 1, DIB_WIDTH = 2, DIB_HEIGHT = 3, DIB_PAD = 4, DIB_CHANNELS = 5, DIB_COLOR = 6, JPG_FILE = 8, JPG_BYTES = 9, JPG_SIZE = 10, JPG_COLOR = 14 };

// The texture being filled (the game's thread's).
struct Making {
    bool reading = false;
    std::vector<std::shared_ptr<Picture>> read;
    std::shared_ptr<Picture> next;
    std::vector<std::shared_ptr<Picture>> placed;
} making;

bool ours_draws;

std::mutex lock;
std::condition_variable more;
std::deque<std::shared_ptr<Picture>> queue;
uint32_t checked, differ, waited, all;

// Bytes a pixel of the formats a level is given in; 0: not one we know.
UINT bytes_of(D3DFORMAT f) {
    switch (f) {
    case D3DFMT_A8R8G8B8:
        return 4;
    case D3DFMT_R5G6B5:
    case D3DFMT_A1R5G5B5:
    case D3DFMT_A4R4G4B4:
        return 2;
    default:
        return 0;
    }
}

// Pixels of 32 bits made 16 (the game's option of 16-bit textures), as the
// game makes them as it copies: the low bits dropped.
void narrow(const uint8_t *from, uint8_t *to, size_t n, D3DFORMAT f) {
    for (size_t i = 0; i < n; i++, from += 4, to += 2) {
        unsigned b = from[0], g = from[1], r = from[2], a = from[3], v;
        if (f == D3DFMT_R5G6B5) {
            v = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
        } else if (f == D3DFMT_A1R5G5B5) {
            v = (a >> 7) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
        } else {
            v = (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4;
        }
        to[0] = static_cast<uint8_t>(v), to[1] = static_cast<uint8_t>(v >> 8);
    }
}

void decode(Picture &p) {
    std::vector<uint8_t> wide;
    uint8_t *pixels = p.to;
    if (p.format != D3DFMT_A8R8G8B8) {
        wide.resize(p.w * p.h * 4);
        pixels = wide.data();
    }
    if (!jpeg_decode(p.jpeg.data(), p.jpeg.size(), p.w, p.h, pixels)) {
        // (Broken inside, its headers and its end sound: black. The game's
        // way is a texture "replaced with default".)
        std::memset(pixels, 0, p.w * p.h * 4);
    }
    if (p.format != D3DFMT_A8R8G8B8) {
        narrow(pixels, p.to, p.w * p.h, p.format);
    }
    if (!p.theirs.empty()) {
        std::lock_guard<std::mutex> l(lock);
        checked++;
        size_t n = 0;
        for (size_t i = 0; i < p.theirs.size(); i++) {
            n += p.to[i] != p.theirs[i];
        }
        if (n) {
            differ++;
            log("loading: check: pictures: %ux%u, %u bytes of jpeg: %u bytes differ", p.w, p.h, static_cast<unsigned>(p.jpeg.size()), static_cast<unsigned>(n));
        }
    }
    std::vector<uint8_t>().swap(p.jpeg);
    std::vector<uint8_t>().swap(p.theirs);
}

void work() {
    for (;;) {
        std::shared_ptr<Picture> p;
        {
            std::unique_lock<std::mutex> l(lock);
            more.wait(l, [] { return !queue.empty(); });
            p = std::move(queue.front());
            queue.pop_front();
        }
        std::call_once(p->once, decode, std::ref(*p));
    }
}

void send() {
    // Half the cores, 1 to 6: started with the first texture (not in
    // DllMain, where a thread can't begin), and never ended: the game ends
    // its process.
    static bool started = false;
    if (!started) {
        started = true;
        unsigned n = std::min(std::max(std::thread::hardware_concurrency() / 2, 1u), 6u);
        for (unsigned i = 0; i < n; i++) {
            std::thread(work).detach();
        }
        log("loading: pictures: %u threads", n);
    }
    {
        std::lock_guard<std::mutex> l(lock);
        for (auto &p : making.placed) {
            if (config().loading_check) {
                // (The buffer had the right pixels: what the game has made of
                // them and copied.)
                p->theirs.assign(p->to, p->to + p->w * p->h * bytes_of(p->format));
            }
            queue.push_back(std::move(p));
            all++;
        }
    }
    more.notify_all();
}

int __stdcall on_read(void *structure, int what) {
    const uint32_t *a = static_cast<const uint32_t *>(structure);
    bool later = making.reading && main_thread() && what == IJL_JBUFF_READWHOLEIMAGE && a[USE_PROPERTIES] == 0 && a[JPG_FILE] == 0 &&
                 a[DIB_CHANNELS] == 4 && a[DIB_COLOR] == IJL_OTHER && a[DIB_PAD] == 0 && a[JPG_COLOR] == IJL_OTHER;
    const uint8_t *jpeg = reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(a[JPG_BYTES]));
    if (!later || !jpeg_ours(jpeg, a[JPG_SIZE], a[DIB_WIDTH], a[DIB_HEIGHT])) {
        return ijl_read(structure, what);
    }
    auto p = std::make_shared<Picture>();
    p->jpeg.assign(jpeg, jpeg + a[JPG_SIZE]);
    p->w = a[DIB_WIDTH], p->h = a[DIB_HEIGHT];
    p->to = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(a[DIB_BYTES]));
    if (config().loading_check) {
        int r = ijl_read(structure, what);
        if (r != 0) {
            return r;
        }
    }
    making.read.push_back(std::move(p));
    return 0; // IJL_OK
}

void __fastcall on_level(uint32_t what, uint32_t w, uint32_t h, uint32_t level, void *texture, uint32_t *row, uint8_t **pixels) {
    if (!ours_draws || !main_thread()) {
        original(what, w, h, level, texture, row, pixels);
        return;
    }
    if (what == 0) {
        making = Making();
        making.reading = true;
    }
    if (making.next) {
        // Asked for, and no level locked for it: read from the buffer then.
        wait(*making.next);
        making.next = nullptr;
    }
    original(what, w, h, level, texture, row, pixels);
    if (what == 0) {
        making.reading = false;
    } else if (what == 1) {
        for (auto &p : making.read) {
            if (p->to == *pixels) {
                making.next = p;
            }
        }
    } else if (what == 2) {
        send();
        making = Making();
    }
}

} // namespace

std::shared_ptr<Picture> picture_for(uint8_t *to, UINT w, UINT h, D3DFORMAT format) {
    if (!making.next || !main_thread()) {
        return nullptr;
    }
    std::shared_ptr<Picture> p = std::move(making.next);
    making.next = nullptr;
    if (bytes_of(format) == 0 || w != p->w || h != p->h) {
        // Some other way of copying: the pixels must be in the buffer now.
        wait(*p);
        return nullptr;
    }
    p->to = to;
    p->format = format;
    making.placed.push_back(p);
    return p;
}

void wait(Picture &p) {
    std::call_once(p.once, [&p] {
        decode(p);
        std::lock_guard<std::mutex> l(lock);
        waited++;
    });
}

void renderer_is_ours() {
    ours_draws = true;
}

bool pictures(HMODULE game) {
    uint8_t *at = reinterpret_cast<uint8_t *>(game) + LEVEL;
    HMODULE ijl = GetModuleHandleA("ijl15.dll");
    if (!ijl || !is(at, LEVEL_STARTS, sizeof LEVEL_STARTS)) {
        return false;
    }
    ijl_read = reinterpret_cast<ijl_read_t>(reinterpret_cast<void *>(GetProcAddress(ijl, MAKEINTRESOURCEA(4))));
    if (!ijl_read) {
        return false;
    }
    original = reinterpret_cast<level_t>(detour(at, sizeof LEVEL_STARTS, reinterpret_cast<void *>(on_level)));
    return original && import(game, "ijl15.dll", MAKEINTRESOURCEA(4), reinterpret_cast<void *>(on_read));
}

void pictures_said() {
    std::lock_guard<std::mutex> l(lock);
    log("loading: check: pictures: %u on threads, %u of them wanted before a thread took them; %u compared, %u differ", all, waited, checked, differ);
    all = waited = checked = differ = 0;
}

} // namespace load
} // namespace ujapi
