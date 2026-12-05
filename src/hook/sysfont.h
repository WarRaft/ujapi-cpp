// The system's fonts: a character's glyph drawn by a font of the system's
// that has it, for what none of the game's fonts has (DirectWrite and
// Direct2D; a color emoji font first for an emoji).
#pragma once

#include <cstdint>
#include <vector>

namespace ujapi {

// A glyph drawn: `rgba` its pixels (straight alpha, the top row first),
// `left` and `top` where they are from the pen on the baseline (y up),
// `advance` how far the pen goes (pixels).
struct Glyph {
    uint32_t width = 0, rows = 0;
    int32_t left = 0, top = 0, advance = 0;
    // Its own colors (an emoji); else white, only its alpha meaning.
    bool color = false;
    std::vector<uint8_t> rgba;
};

// `code` drawn `ppem` pixels to the em by the system's font for it; false
// if the system has no font with it or it draws nothing.
bool system_glyph(uint32_t code, uint32_t ppem, Glyph &out);

} // namespace ujapi
