// A BLP's JPEG as ijl15.dll (Intel's JPEG library 1.5, the game's) decodes
// it.
//
// Why not ijl15.dll itself, on threads: it can't be used by two at once.
// Each with a structure of its own, a part of the pictures came out rubbish,
// and the game crashed once in a few loadings.
//
// The kind of JPEG a BLP has: baseline, 8 bits, four channels as they are
// (B, G, R, A: no conversion of colours), none of them of a smaller size,
// one scan. What makes a decoder's bytes its own is only the last step, the
// inverse cosine transform: this one is ijl15.dll's (+0x27900), in the same
// integers with the same roundings, and the products before it held to 16
// bits, as there. (From wc3-run's blp-rs, src/blp/ijl.rs, checked there
// against the library on every texture of the game; here by check=1.)
#include "jpeg.h"

#include <algorithm>
#include <cstring>

namespace ujapi {
namespace load {
namespace {

// The place in a block of the n-th coefficient of the file.
const uint8_t ZIGZAG[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                            35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// A Huffman table: codes of up to 9 bits at once, the longer by length.
struct Huffman {
    bool there = false;
    uint16_t quick[512]; // the length << 8 | the value; 0: longer
    int32_t last[17];    // the last code of a length, -1: none
    int32_t offset[17];
    uint8_t values[256];
    int count;

    bool make(const uint8_t *counts, const uint8_t *from, int n) {
        std::memset(quick, 0, sizeof quick);
        std::memcpy(values, from, n);
        count = n;
        int code = 0, k = 0;
        for (int l = 1; l <= 16; l++) {
            offset[l] = k - code;
            last[l] = -1;
            for (int i = 0; i < counts[l - 1]; i++, k++, code++) {
                if (code >= 1 << l) {
                    return false;
                }
                if (l <= 9) {
                    for (int j = 0; j < 1 << (9 - l); j++) {
                        quick[code << (9 - l) | j] = static_cast<uint16_t>(l << 8 | values[k]);
                    }
                }
                last[l] = code;
            }
            code <<= 1;
        }
        return there = true;
    }
};

// The scan's bits; at a marker, zeros.
struct Bits {
    const uint8_t *at, *end;
    uint32_t bits = 0; // the next one highest
    int n = 0;

    // At least 16 there after.
    void fill() {
        while (n <= 24) {
            uint32_t b = 0;
            if (at < end) {
                b = *at;
                if (b != 0xFF) {
                    at++;
                } else if (at + 1 < end && at[1] == 0) {
                    at += 2;
                } else {
                    b = 0;
                }
            }
            bits |= b << (24 - n);
            n += 8;
        }
    }
    void drop(int k) {
        bits <<= k;
        n -= k;
    }
    // -1: no such code.
    int decode(const Huffman &t) {
        fill();
        if (uint16_t q = t.quick[bits >> 23]) {
            drop(q >> 8);
            return q & 0xFF;
        }
        for (int l = 10; l <= 16; l++) {
            int32_t code = static_cast<int32_t>(bits >> (32 - l));
            if (code <= t.last[l]) {
                int i = code + t.offset[l];
                drop(l);
                return i >= 0 && i < t.count ? t.values[i] : -1;
            }
        }
        return -1;
    }
    // s bits as a coefficient, 0 to 15 of them.
    int32_t value(int s) {
        if (s == 0) {
            return 0;
        }
        fill();
        int32_t v = static_cast<int32_t>(bits >> (32 - s));
        drop(s);
        return v < 1 << (s - 1) ? v - (1 << s) + 1 : v;
    }
    // On to after the next restart marker.
    bool restart() {
        bits = 0, n = 0;
        while (at + 1 < end && !(at[0] == 0xFF && at[1] >= 0xD0 && at[1] <= 0xD7)) {
            at++;
        }
        at += 2;
        return at <= end;
    }
};

// 32-bit arithmetic that wraps, as the library's does.
struct Int {
    uint32_t v = 0;
    Int() = default;
    Int(int32_t x) : v(static_cast<uint32_t>(x)) {}
    Int operator+(Int o) const { return static_cast<int32_t>(v + o.v); }
    Int operator-(Int o) const { return static_cast<int32_t>(v - o.v); }
    Int operator*(int32_t k) const { return static_cast<int32_t>(v * static_cast<uint32_t>(k)); }
    Int up(int k) const { return static_cast<int32_t>(v << k); }
    Int down(int k) const { return static_cast<int32_t>(v) >> k; }
    int32_t value() const { return static_cast<int32_t>(v); }
};

// Eight values of a row or a column: the transform before its last rounding.
void eight(const Int *x, Int *o) {
    Int a = x[1] * 0x7D8A + x[7] * 0x18F9;
    Int b = x[1] * 0x18F9 - x[7] * 0x7D8A;
    Int c = x[5] * 0x471D + x[3] * 0x6A6E;
    Int d = x[5] * 0x6A6E - x[3] * 0x471D;
    Int e = (a + c + 0x800).down(12) * 0x16A1;
    Int f = (b + d + 0x800).down(12) * 0x16A1;
    Int even1 = x[2] * 0xA73D + x[6] * 0x4546;
    Int even2 = x[2] * 0x4546 - x[6] * 0xA73D;
    Int sum = (x[0] + x[4]).up(15), less = (x[0] - x[4]).up(15);
    Int p = sum + even1, n = sum - even1, q = less + even2, z = less - even2;
    Int u = (a - c) + (b - d), v = (a - c) - (b - d);
    o[0] = e + p, o[7] = p - e;
    o[1] = u + q, o[6] = q - u;
    o[2] = v + z, o[5] = z - v;
    o[3] = f + n, o[4] = n - f;
}

// A block's samples: to `out`, every 4th byte, `row` bytes from line to line.
void transform(const int16_t *block, uint8_t *out, size_t row, uint32_t w, uint32_t h) {
    Int t[64];
    for (int r = 0; r < 8; r++) {
        const int16_t *b = block + 8 * r;
        const Int x[8] = {b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]};
        eight(x, t + 8 * r);
        for (int i = 0; i < 8; i++) {
            t[8 * r + i] = (t[8 * r + i] + 0x800).down(12);
        }
    }
    for (uint32_t c = 0; c < w; c++) {
        const Int x[8] = {t[c], t[8 + c], t[16 + c], t[24 + c], t[32 + c], t[40 + c], t[48 + c], t[56 + c]};
        Int o[8];
        eight(x, o);
        for (uint32_t y = 0; y < h; y++) {
            int32_t v = (o[y] + 0x100000).down(21).value() + 0x80;
            out[y * row + 4 * c] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
}

struct Jpeg {
    const uint8_t *at, *end;
    uint32_t w, h;
    int16_t quant[4][64] = {};
    Huffman dc[4] = {}, ac[4] = {};
    // The channels, as the scan has them: which bytes they are, their tables.
    struct {
        int id, quant, byte, dc, ac;
    } channels[4] = {};
    bool framed = false;
    uint32_t restart = 0;

    // Its headers up to the scan's bits; false: not of the kind.
    bool headers() {
        if (end - at < 2 || at[0] != 0xFF || at[1] != 0xD8) {
            return false;
        }
        at += 2;
        for (;;) {
            if (end - at < 4 || at[0] != 0xFF) {
                return false;
            }
            while (end - at >= 4 && at[1] == 0xFF) {
                at++;
            }
            int marker = at[1];
            const uint8_t *p = at + 4, *next = at + 2 + (at[2] << 8 | at[3]);
            if (next < p || next > end) {
                return false;
            }
            at = next;
            if (marker == 0xDB) {
                while (p < next) {
                    int wide = p[0] >> 4, t = p[0] & 15;
                    p++;
                    if (t > 3 || next - p < (wide ? 128 : 64)) {
                        return false;
                    }
                    for (int i = 0; i < 64; i++, p += wide ? 2 : 1) {
                        quant[t][ZIGZAG[i]] = static_cast<int16_t>(wide ? p[0] << 8 | p[1] : p[0]);
                    }
                }
            } else if (marker == 0xC4) {
                while (p < next) {
                    if (next - p < 17) {
                        return false;
                    }
                    int kind = p[0] >> 4, t = p[0] & 15, n = 0;
                    for (int i = 1; i <= 16; i++) {
                        n += p[i];
                    }
                    if (kind > 1 || t > 3 || n > 256 || next - p < 17 + n || !(kind ? ac : dc)[t].make(p + 1, p + 17, n)) {
                        return false;
                    }
                    p += 17 + n;
                }
            } else if (marker == 0xDD) {
                if (next - p < 2) {
                    return false;
                }
                restart = p[0] << 8 | p[1];
            } else if (marker == 0xC0 || marker == 0xC1) {
                if (framed || next - p < 18 || p[0] != 8 || p[5] != 4 || (static_cast<uint32_t>(p[1]) << 8 | p[2]) != h || (static_cast<uint32_t>(p[3]) << 8 | p[4]) != w) {
                    return false;
                }
                for (int i = 0; i < 4; i++) {
                    const uint8_t *c = p + 6 + 3 * i;
                    if (c[1] != 0x11 || c[2] > 3) {
                        return false;
                    }
                    channels[i].id = c[0], channels[i].quant = c[2], channels[i].byte = i;
                }
                framed = true;
            } else if (marker == 0xDA) {
                if (!framed || next - p < 12 || p[0] != 4 || p[9] != 0 || p[10] != 63 || p[11] != 0) {
                    return false;
                }
                for (int i = 0; i < 4; i++) {
                    channels[i].dc = p[2 + 2 * i] >> 4, channels[i].ac = p[2 + 2 * i] & 15;
                    // (In the frame's order, all of them have.)
                    if (p[1 + 2 * i] != channels[i].id || channels[i].dc > 3 || channels[i].ac > 3 || !dc[channels[i].dc].there || !ac[channels[i].ac].there) {
                        return false;
                    }
                }
                return true;
            } else if (!((marker >= 0xE0 && marker <= 0xEF) || marker == 0xFE)) {
                return false;
            }
        }
    }

    // After the scan's bits the file's end, and nothing between: one with
    // none ijl15.dll refuses.
    bool ends() const {
        for (const uint8_t *p = at; p + 1 < end; p++) {
            if (p[0] == 0xFF && p[1] != 0 && !(p[1] >= 0xD0 && p[1] <= 0xD7) && p[1] != 0xFF) {
                return p[1] == 0xD9;
            }
        }
        return false;
    }

    bool scan(uint8_t *out) {
        Bits bits = {at, end};
        int32_t before[4] = {};
        const uint32_t across = (w + 7) / 8, down = (h + 7) / 8;
        for (uint32_t m = 0; m < across * down; m++) {
            if (restart && m && m % restart == 0) {
                if (!bits.restart()) {
                    return false;
                }
                std::memset(before, 0, sizeof before);
            }
            const uint32_t x = m % across * 8, y = m / across * 8;
            for (int c = 0; c < 4; c++) {
                const int16_t *q = quant[channels[c].quant];
                int16_t block[64] = {};
                int s = bits.decode(dc[channels[c].dc]);
                if (s < 0 || s > 11) {
                    return false;
                }
                before[c] += bits.value(s);
                block[0] = static_cast<int16_t>(static_cast<int16_t>(before[c]) * q[0]);
                const Huffman &t = ac[channels[c].ac];
                for (int k = 1; k < 64; k++) {
                    int rs = bits.decode(t);
                    if (rs < 0) {
                        return false;
                    }
                    if ((rs & 15) == 0) {
                        if (rs != 0xF0) {
                            break;
                        }
                        k += 15;
                        continue;
                    }
                    k += rs >> 4;
                    if (k > 63) {
                        return false;
                    }
                    int z = ZIGZAG[k];
                    block[z] = static_cast<int16_t>(static_cast<int16_t>(bits.value(rs & 15)) * q[z]);
                }
                transform(block, out + (static_cast<size_t>(y) * w + x) * 4 + channels[c].byte, static_cast<size_t>(w) * 4, std::min(w - x, 8u), std::min(h - y, 8u));
            }
        }
        return true;
    }
};

} // namespace

bool jpeg_ours(const uint8_t *data, size_t size, uint32_t w, uint32_t h) {
    Jpeg j = {data, data + size, w, h};
    return w && h && j.headers() && j.ends();
}

bool jpeg_decode(const uint8_t *data, size_t size, uint32_t w, uint32_t h, uint8_t *out) {
    Jpeg j = {data, data + size, w, h};
    return j.headers() && j.scan(out);
}

} // namespace load
} // namespace ujapi
