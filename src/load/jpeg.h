// A BLP's JPEG decoded as the game's ijl15.dll does it, to the byte, and on
// any thread (jpeg.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace ujapi {
namespace load {

// Whether it's of the kind BLP files have, whole (its end is there), w x h:
// jpeg_decode will do it. Anything else is ijl15.dll's.
bool jpeg_ours(const uint8_t *data, size_t size, uint32_t w, uint32_t h);

// Its pixels to `out`, w x h of 4 bytes, the four channels as stored (B, G,
// R, A). False: broken inside.
bool jpeg_decode(const uint8_t *data, size_t size, uint32_t w, uint32_t h, uint8_t *out);

} // namespace load
} // namespace ujapi
