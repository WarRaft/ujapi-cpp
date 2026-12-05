// What the game is drawing, as wc3-run's game/stages.rs. The world's draw
// of a stage (Game.dll 1.26a +0x395620, thiscall: the world's frame; the
// stage, the light's and the fog's preset, in a menu; pops 16), as
// RenderEdge found it. The sky, the ground and the fog of war are drawn
// there; every other stage's models are only put in the scene's two lists
// (opaque: +0xacbbe0 the count, +0xacbbe4 the entries, 0x14 bytes each;
// translucent: +0xacbbf0, +0xacbbf4, 0x18 bytes), drawn when the scene is
// flushed (+0x50b570, twice a frame: the opaque sorted and drawn,
// +0x50b1a0, then the translucent, +0x50b3a0; both emptied). So each
// stage's entries are known by their place in the lists (what it added),
// and the flush's loops say which entry they're drawing (probes): each
// draw the device gets knows its stage.
#include "stages.h"
#include "patch.h"

#include <cstring>
#include <vector>

namespace ujapi {
namespace {

const uintptr_t DRAW_STAGE = 0x395620;
// cmp dword [esp+0x10], 0 (moved), push ebx; push esi; mov esi, ecx
const uint8_t DRAW_STAGE_BYTES[] = {0x83, 0x7C, 0x24, 0x10, 0x00, 0x53, 0x56, 0x8B, 0xF1};
// The flush's end, both lists drawn: xor eax, eax; mov [+0xacbbe0], eax.
const uintptr_t FLUSHED = 0x50b588;
const uint8_t FLUSHED_BYTES[] = {0x33, 0xC0, 0xA3, 0xE0, 0xBB, 0xAC, 0x6F};
const uintptr_t OPAQUE_COUNT = 0xacbbe0;
const uintptr_t OPAQUE_LIST = 0xacbbe4;
const uintptr_t TRANSLUCENT_COUNT = 0xacbbf0;
const uintptr_t TRANSLUCENT_LIST = 0xacbbf4;
// The opaque loop, an entry (EBP) taken: mov eax, [ebp]; mov ecx, [eax+0xc].
const uintptr_t OPAQUE_ENTRY = 0x50b242;
const uint8_t OPAQUE_ENTRY_BYTES[] = {0x8B, 0x45, 0x00, 0x8B, 0x48, 0x0C};
// The translucent loop's start (EBX its index into the sorted entries at
// +0xab8348): mov eax, [4*ebx+0x6fab8348].
const uintptr_t TRANSLUCENT_ENTRY = 0x50b404;
const uint8_t TRANSLUCENT_ENTRY_BYTES[] = {0x8B, 0x04, 0x9D, 0x48, 0x83, 0xAB, 0x6F};
const uintptr_t TRANSLUCENT_SORTED = 0xab8348;

uint8_t *game;
volatile uint32_t current = STAGE_NONE;

using draw_stage_t = uint32_t(__fastcall *)(uint32_t frame, uint32_t edx, uint32_t stage, uint32_t light, uint32_t fog, uint32_t menu);
draw_stage_t draw_stage_original;

// Each stage's entries since the last flush: the stage, its opaque and
// translucent indices (from, to).
struct Added {
    uint32_t stage, range[4];
};
std::vector<Added> added;

uint32_t read(uintptr_t rva) {
    uint32_t v;
    std::memcpy(&v, game + rva, 4);
    return v;
}

uint32_t __fastcall draw_stage(uint32_t frame, uint32_t edx, uint32_t stage, uint32_t light, uint32_t fog, uint32_t menu) {
    uint32_t o0 = read(OPAQUE_COUNT), t0 = read(TRANSLUCENT_COUNT);
    uint32_t before = current;
    current = stage;
    uint32_t r = draw_stage_original(frame, edx, stage, light, fog, menu);
    current = before;
    uint32_t o1 = read(OPAQUE_COUNT), t1 = read(TRANSLUCENT_COUNT);
    if (o1 > o0 || t1 > t0) {
        added.push_back({stage, {o0, o1, t0, t1}});
    }
    return r;
}

void flushed(Regs *) {
    added.clear();
    current = STAGE_NONE;
}

// The stage that added the entry at `entry` of a list (`list`: the
// entries' address, `size` an entry's, `k` 0 opaque, 1 translucent).
uint32_t stage_of(uint32_t entry, uintptr_t list, uint32_t size, int k) {
    uint32_t i = (entry - read(list)) / size;
    for (const Added &a : added) {
        if (i >= a.range[2 * k] && i < a.range[2 * k + 1]) {
            return a.stage;
        }
    }
    return STAGE_NONE;
}

void opaque_entry(Regs *r) {
    current = stage_of(r->ebp, OPAQUE_LIST, 0x14, 0);
}

void translucent_entry(Regs *r) {
    current = stage_of(read(TRANSLUCENT_SORTED + 4 * r->ebx), TRANSLUCENT_LIST, 0x18, 1);
}

} // namespace

uint32_t stage() {
    return current;
}

bool stages(HMODULE module) {
    game = reinterpret_cast<uint8_t *>(module);
    if (!is(game + DRAW_STAGE, DRAW_STAGE_BYTES, sizeof DRAW_STAGE_BYTES) || !is(game + FLUSHED, FLUSHED_BYTES, sizeof FLUSHED_BYTES) ||
        !is(game + OPAQUE_ENTRY, OPAQUE_ENTRY_BYTES, sizeof OPAQUE_ENTRY_BYTES) ||
        !is(game + TRANSLUCENT_ENTRY, TRANSLUCENT_ENTRY_BYTES, sizeof TRANSLUCENT_ENTRY_BYTES)) {
        log("stages: Game.dll's scene isn't 1.26a's, not changed");
        return false;
    }
    draw_stage_original = reinterpret_cast<draw_stage_t>(detour(game + DRAW_STAGE, 5, reinterpret_cast<void *>(draw_stage)));
    bool ok = draw_stage_original && probe(game + FLUSHED, sizeof FLUSHED_BYTES, flushed) &&
              probe(game + OPAQUE_ENTRY, sizeof OPAQUE_ENTRY_BYTES, opaque_entry) &&
              probe(game + TRANSLUCENT_ENTRY, sizeof TRANSLUCENT_ENTRY_BYTES, translucent_entry);
    log(ok ? "stages: hooked" : "stages: not hooked");
    return ok;
}

} // namespace ujapi
