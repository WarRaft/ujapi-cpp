// The map's strings (war3map.wts) read in a time that grows with their
// number, not with its square.
//
// The game's way. The strings are kept in one array, 0x144 bytes each. When
// it's full it is made only 8 entries longer: a new place, everything
// copied there. With n strings that's n/8 copies of up to n entries; 5000
// strings: 600 copies, half a gigabyte moved. And the file is read anew some
// ten times while one map loads.
//
// Ours. The array says itself how much to grow by (its last word; 0: "choose
// yourself", which is at most 8). Before the game adds to a full array we
// write there as many as it has already: it doubles, as std::vector does.
// The entries are the same, only the free room after them is larger.
#include "load.h"

#include "../hook/patch.h"

namespace ujapi {
namespace load {
namespace {

// The array, as Game.dll has it.
struct Strings {
    uint32_t room;    // entries there's memory for
    uint32_t count;   // entries there are
    uint8_t *entries; // 0x144 bytes each
    uint32_t grow_by; // rounded up to; 0: chosen, 8 at most
};

// A new entry at the end: fastcall(the array), its address.
//   push ebx / push esi / push edi / mov edi, ecx
const uint32_t NEW_ENTRY = 0x708cc0;
const uint8_t NEW_ENTRY_STARTS[] = {0x53, 0x56, 0x57, 0x8B, 0xF9};
using new_entry_t = void *(__fastcall *)(Strings *);
new_entry_t new_entry;

void *__fastcall on_new_entry(Strings *s) {
    if (s->count >= s->room && s->count >= 16) {
        uint32_t by = 16;
        while (by < s->count) {
            by *= 2;
        }
        s->grow_by = by;
    }
    return new_entry(s);
}

} // namespace

bool strings(uint8_t *game) {
    if (!is(game + NEW_ENTRY, NEW_ENTRY_STARTS, sizeof NEW_ENTRY_STARTS)) {
        return false;
    }
    new_entry = reinterpret_cast<new_entry_t>(detour(game + NEW_ENTRY, sizeof NEW_ENTRY_STARTS, reinterpret_cast<void *>(on_new_entry)));
    return new_entry != nullptr;
}

} // namespace load
} // namespace ujapi
