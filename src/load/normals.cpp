// The normals of the ground and the cliffs made one over the seams between
// pieces, without comparing every vertex with every other.
//
// The game's way (+0x75c550). A map's ground is built of pieces; where two
// meet, the vertices at one place have normals of their own, and the light
// would show the seam. So for each vertex of a piece it goes through all the
// vertices of that piece and of the one beside it, takes those within 2
// units, adds their normals up, makes the sum 1 long and gives it to all of
// them. n vertices: n * n comparisons.
//
// Ours. The vertices are sorted into square cells first (32 units, by x and
// y), and each is compared only with those in the cells about it.
//
// The same to the bit, which takes two things:
// - the order: a later sum already has the earlier ones' results in it, so
//   the vertices are taken, and added up, in the game's order;
// - the rounding: the game computes with the x87 at 53 bits (it asks
//   Direct3D for D3DCREATE_FPU_PRESERVE) and stores floats, so here too:
//   double between, float where the game stores one.
// (And it's only the light: the simulation doesn't read these.)
#include "load.h"

#include "../hook/config.h"
#include "../hook/patch.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace ujapi {
namespace load {
namespace {

struct Vec {
    float x, y, z;
};

// A list of vertices of a piece, as Game.dll has it.
struct List {
    uint32_t unknown0;
    int32_t next; // 0 or below: none
    uint8_t unknown8[0x38];
    uint32_t count; // +0x40
    Vec *places;    // +0x44
    uint8_t unknown48[0xC];
    Vec *normals; // +0x54
};
static_assert(sizeof(void *) != 4 || (offsetof(List, count) == 0x40 && offsetof(List, places) == 0x44 && offsetof(List, normals) == 0x54), "List");

struct Piece {
    uint8_t unknown0[0x1C];
    int32_t lists; // +0x1c, the first
};

// stdcall(a piece, the one beside it, a list for its own use).
//   sub esp, 0x3c / mov eax, [esp+0x40]
const uint32_t COMPUTE = 0x75c550;
const uint8_t COMPUTE_STARTS[] = {0x83, 0xEC, 0x3C, 0x8B, 0x44, 0x24, 0x40};
using compute_t = void(__stdcall *)(Piece *, Piece *, void *);
compute_t original;

const float NEAR_SQUARED = 4.0f;
const float CELL = 32.0f;
// How far to look for others: a little more than the 2 they must be within.
const float REACH = 2.5f;

struct Vertex {
    Vec place;
    Vec *normal;
};

void vertices(const Piece *piece, std::vector<Vertex> &out) {
    for (int32_t at = piece->lists; at > 0;) {
        const List *l = reinterpret_cast<const List *>(static_cast<uintptr_t>(at));
        for (uint32_t i = 0; i < l->count; i++) {
            out.push_back({l->places[i], &l->normals[i]});
        }
        at = l->next;
    }
}

// (A float kept as the game keeps it: stored, its extra bits gone.)
float stored(double v) {
    volatile float f = static_cast<float>(v);
    return f;
}

bool near_enough(const Vec &a, const Vec &b) {
    double x = stored(static_cast<double>(a.x) - b.x);
    double y = stored(static_cast<double>(a.y) - b.y);
    double z = stored(static_cast<double>(a.z) - b.z);
    return stored(x * x + y * y + z * z) <= NEAR_SQUARED;
}

int cell(float v) {
    return static_cast<int>(std::floor(v / CELL));
}

uint64_t key(int x, int y) {
    return static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32 | static_cast<uint32_t>(y);
}

// False, nothing changed: a place that isn't a sound number (the original
// then does whatever it does with it).
bool compute(const Piece *piece, const Piece *beside) {
    std::vector<Vertex> all;
    vertices(piece, all);
    const size_t own = all.size();
    vertices(beside, all);
    for (const Vertex &v : all) {
        for (float c : {v.place.x, v.place.y, v.place.z}) {
            if (!(std::fabs(c) <= 1e7f)) {
                return false;
            }
        }
    }
    std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
    for (uint32_t i = 0; i < all.size(); i++) {
        cells[key(cell(all[i].place.x), cell(all[i].place.y))].push_back(i);
    }
    std::vector<uint32_t> same;
    for (uint32_t i = 0; i < own; i++) {
        const Vec p = all[i].place;
        same.clear();
        for (int x = cell(p.x - REACH); x <= cell(p.x + REACH); x++) {
            for (int y = cell(p.y - REACH); y <= cell(p.y + REACH); y++) {
                auto c = cells.find(key(x, y));
                if (c == cells.end()) {
                    continue;
                }
                for (uint32_t j : c->second) {
                    if (j != i && near_enough(p, all[j].place)) {
                        same.push_back(j);
                    }
                }
            }
        }
        if (same.empty()) {
            continue;
        }
        // The game's order: this vertex, then the others as they come.
        std::sort(same.begin(), same.end());
        same.insert(same.begin(), i);
        Vec sum = {0, 0, 0};
        for (uint32_t j : same) {
            const Vec n = *all[j].normal;
            sum.x = stored(static_cast<double>(n.x) + sum.x);
            sum.y = stored(static_cast<double>(n.y) + sum.y);
            sum.z = stored(static_cast<double>(n.z) + sum.z);
        }
        double x = sum.x, y = sum.y, z = sum.z;
        float length = stored(std::sqrt(static_cast<double>(stored(x * x + y * y + z * z))));
        double by = stored(1.0 / length);
        const Vec n = {stored(by * x), stored(by * y), stored(by * z)};
        for (uint32_t j : same) {
            *all[j].normal = n;
        }
    }
    return true;
}

uint32_t checked, differ;

// check=1: ours, then the game's from the same start; the game's stays.
void compared(Piece *piece, Piece *beside, void *scratch) {
    std::vector<Vertex> all;
    vertices(piece, all);
    vertices(beside, all);
    std::vector<Vec> before, ours;
    for (const Vertex &v : all) {
        before.push_back(*v.normal);
    }
    bool done = compute(piece, beside);
    for (size_t i = 0; i < all.size(); i++) {
        ours.push_back(*all[i].normal);
    }
    for (size_t i = 0; i < all.size(); i++) {
        *all[i].normal = before[i];
    }
    original(piece, beside, scratch);
    for (size_t i = 0; done && i < all.size(); i++) {
        checked++;
        differ += std::memcmp(all[i].normal, &ours[i], sizeof(Vec)) != 0;
    }
}

void __stdcall on_compute(Piece *piece, Piece *beside, void *scratch) {
    if (config().loading_check) {
        compared(piece, beside, scratch);
    } else if (!compute(piece, beside)) {
        original(piece, beside, scratch);
    }
}

} // namespace

bool normals(uint8_t *game) {
    if (!is(game + COMPUTE, COMPUTE_STARTS, sizeof COMPUTE_STARTS)) {
        return false;
    }
    original = reinterpret_cast<compute_t>(detour(game + COMPUTE, sizeof COMPUTE_STARTS, reinterpret_cast<void *>(on_compute)));
    return original != nullptr;
}

void normals_said() {
    log("loading: check: normals: %u compared, %u differ", checked, differ);
    checked = differ = 0;
}

} // namespace load
} // namespace ujapi
