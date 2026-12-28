// The menu's music faded several times faster.
//
// The game's way. As one session ends and another begins (from the menu to
// a map, and back) it fades what's playing before it goes on: 5 of 127 off
// the volume, Sleep(25), and so on until nothing is heard, at most 2.5 s.
// The one thread that loads the map sleeps meanwhile, 0.7 s.
//
// Ours. The same steps, 5 ms each (up to 16 where Windows' timer is coarse):
// 0.13 to 0.4 s, still a fade, with no click. The 25 is a
// variable of Game.dll's that others read too, so it isn't changed: the one
// instruction here that reads it is made to load our number.
//
// (wc3-run's mixer is its own, so there the fade goes on by itself while
// the map is already loading. With the game's Miles that would need the
// samples kept from being closed; for a tenth of a second it isn't worth it.)
#include "load.h"

#include "../hook/patch.h"

#include <cstring>

namespace ujapi {
namespace load {
namespace {

// In the fade's loop (+0x331d00): mov ecx, [Game.dll+0xa77338]; then the
// call of its Sleep(ecx).
const uint32_t SLEEP = 0x331d77;
const uint8_t LOOP_STARTS[] = {0x51, 0x56, 0xE8};
const uint32_t LOOP = 0x331d00;
const uint32_t MS = 5;

} // namespace

bool silence(uint8_t *game) {
    // The instruction's address operand is the loader's to change (a Game.dll
    // not at 0x6F000000), so it's compared with where it should point.
    uint8_t expected[6] = {0x8B, 0x0D};
    uint32_t variable = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(game + 0xa77338));
    std::memcpy(expected + 2, &variable, 4);
    if (!is(game + LOOP, LOOP_STARTS, sizeof LOOP_STARTS) || !is(game + SLEEP, expected, sizeof expected)) {
        return false;
    }
    uint8_t ours[6] = {0xB9, 0, 0, 0, 0, 0x90}; // mov ecx, MS; nop
    std::memcpy(ours + 1, &MS, 4);
    return write(game + SLEEP, ours, sizeof ours);
}

} // namespace load
} // namespace ujapi
