// An object's field found by its name without asking the object about all of
// its fields each time. Of the five this gives the most.
//
// What it's about. A unit, an ability, an upgrade ... keeps a description of
// its fields: Units\UnitMetaData.slk and the like, some hundreds of rows. As
// a map's changes (war3map.w3u, .w3a ...) are taken in, two functions of
// Game.dll answer "which field is the column `Cost1`, at what level?":
//   Meta_Data    (+0x7127a0) a column of an SLK table;
//   Meta_Profile (+0x712430) a key of a text file (Units\*Func.txt ...).
//
// The game's way. An answer is kept, by a name of its own, in a table in the
// object (+0x1cc), and that is quick. But a name not kept yet is looked for
// through every field: its id, its table, its column, its levels, for which
// units it is: each a call or several that finds a row of the SLK by a hash,
// a cell, a string, and compares, formats, copies. Hundreds of fields, for
// each new pair (name, unit): tens of thousands of searches in a big map,
// each answer about the same few hundred rows.
//
// Ours. What a field is never changes, so it's asked once an object and kept
// (Index); a search only goes through what's kept. The answers, and what is
// put in the object's own table, in which order, are the game's.
//
// The answer (`out`): +4 the field's id, +8 its sort (virtual +0x34), +0xc
// the level; all 0 when there's none, and that is kept too.
#include "load.h"

#include "../hook/config.h"
#include "../hook/patch.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace ujapi {
namespace load {
namespace {

// --- Game.dll 1.26a's, from its base ---

// Meta_Data: thiscall(object; name, kind, unit, out, level).
//   mov eax, 0x1040 (then __alloca_probe)
const uint32_t DATA = 0x7127a0;
const uint8_t DATA_STARTS[] = {0xB8, 0x40, 0x10, 0x00, 0x00};
// Meta_Profile: thiscall(object; name, type, kind, unit, out, level).
//   sub esp, 0xc40
const uint32_t PROFILE = 0x712430;
const uint8_t PROFILE_STARTS[] = {0x81, 0xEC, 0x40, 0x0C, 0x00, 0x00};

// Of an object, thiscall: how many fields; a field's id by its index; which
// table a field is in (0: a text file's, 1.. the SLKs, see kind_of).
const uint32_t COUNT = 0x6f1a20;
const uint32_t INDEX_ID = 0x711720;
const uint32_t TABLE_OF = 0x6f3ab0;
// A field at a level (At): its column's name, its whole name (with the
// level's number: Cost1), its type.
const uint32_t COLUMN = 0x6f3700;
const uint32_t NAME = 0x6fa9c0;
const uint32_t TYPE = 0x6faa90;
// Whether a field is for a unit (the usual virtual +0x44).
const uint32_t IS_FOR = 0x6fede0;
// The game's layer of ids, and the two ids another goes by through it.
const uint32_t GAME_LAYER = 0x71c410;
const uint32_t LAYER_ID = 0x6fdc80;
// The object's table of answers: an entry by its name, a new one.
const uint32_t FIND = 0x706bf0;
const uint32_t NEW_ENTRY = 0x70ed80;
// Storm's, by Game.dll's jumps: SStrHashHT, SMemFree, SStrDupA; and the
// source file's name the game gives them.
const uint32_t HASH = 0x6eb630;
const uint32_t FREE = 0x6eb558;
const uint32_t DUP = 0x6eb5dc;
const uint32_t SOURCE = 0x875c68;
// 12 names (some null) that mean the object's own id.
const uint32_t ID_NAMES = 0x97b664;

// The object's list of its fields, and its table of answers.
const uint32_t FIELDS_AT = 0x190;
const uint32_t ANSWERS_AT = 0x1cc;

const uint32_t SIZE = 0x400;

uint8_t *game;
DWORD_PTR base() {
    return reinterpret_cast<DWORD_PTR>(game);
}

struct Entry {
    uint32_t hash;
    uint32_t unknown[4];
    char *name;     // +0x14
    uint32_t id;    // +0x18
    uint32_t level; // +0x1c
    uint32_t sort;  // +0x20
};

struct Answer {
    uint32_t unknown;
    uint32_t id, sort, level;
};

// A field at a level, as the game's functions take it.
struct At {
    uint32_t zero;
    uint32_t id, sort, level;
};

// A thiscall function of the game's called (see load.cpp on fastcall).
template <class R, class... A> R call(uint32_t at, void *self, A... a) {
    using f = R(__fastcall *)(void *, void *, A...);
    return reinterpret_cast<f>(base() + at)(self, nullptr, a...);
}

// A virtual one of an object's.
template <class R, class... A> R virt(void *self, uint32_t offset, A... a) {
    using f = R(__fastcall *)(void *, void *, A...);
    uint8_t *table = *static_cast<uint8_t **>(self);
    f to;
    std::memcpy(&to, table + offset, sizeof to);
    return to(self, nullptr, a...);
}

uint32_t word(const void *self, uint32_t offset) {
    uint32_t v;
    std::memcpy(&v, static_cast<const uint8_t *>(self) + offset, 4);
    return v;
}

char low(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 0x20) : c;
}

// The first n characters the same, their case aside (Storm's SStrCmpI).
bool same(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (low(a[i]) != low(b[i])) {
            return false;
        }
    }
    return true;
}

bool same(const std::string &a, const char *b) {
    return a.size() == std::strlen(b) && same(a.c_str(), b, a.size());
}

// --- The answers kept in the object, as the game keeps them ---

// An answer's name: 'D' or 'P', what was asked, its kind or type, the unit.
std::string key(char c, const std::string &name, uint32_t a, uint32_t b) {
    std::string k = std::string(1, c) + "_" + name + "_" + std::to_string(static_cast<int32_t>(a)) + "_" + std::to_string(static_cast<int32_t>(b));
    if (k.size() > SIZE - 1) {
        k.resize(SIZE - 1);
    }
    return k;
}

Entry *find(void *object, const std::string &k) {
    return call<Entry *>(FIND, static_cast<uint8_t *>(object) + ANSWERS_AT, k.c_str());
}

void keep(void *object, const std::string &k, uint32_t id, uint32_t sort, uint32_t level) {
    using hash_t = uint32_t(__stdcall *)(const char *);
    using free_t = int(__stdcall *)(void *, const char *, int, int);
    using dup_t = char *(__stdcall *)(const char *, const char *, int);
    const char *source = reinterpret_cast<const char *>(base() + SOURCE);
    uint32_t h = reinterpret_cast<hash_t>(base() + HASH)(k.c_str());
    Entry *e = call<Entry *>(NEW_ENTRY, static_cast<uint8_t *>(object) + ANSWERS_AT, h, 0u, 0u);
    e->hash = h;
    if (e->name) {
        reinterpret_cast<free_t>(base() + FREE)(e->name, source, 0xA38, 0);
    }
    e->name = reinterpret_cast<dup_t>(base() + DUP)(k.c_str(), source, 0xA39);
    e->id = id;
    e->sort = sort;
    e->level = level;
}

// --- What the fields of an object are ---

struct Field {
    uint32_t id, table, sort;
    int32_t levels;
    // Its column's name: every level's name starts with it.
    std::string column;
    // The units it's only for, those it isn't for: four characters each, one
    // after another (UnitMetaData.slk's useSpecific, notSpecific). Asked
    // only when a search has a unit: an object without such columns
    // (upgrades) can't be asked at all.
    bool units_asked = false;
    std::string only, never;
    // By level, asked when first wanted.
    struct Level {
        bool asked = false;
        uint32_t type = 0;
        std::string name;
    };
    std::vector<Level> at;

    At place(uint32_t level) const { return {0, id, sort, level}; }

    const Level &level(void *object, uint32_t n) {
        if (at.size() <= n) {
            at.resize(n + 1);
        }
        Level &l = at[n];
        if (!l.asked) {
            At p = place(n);
            char text[SIZE] = "";
            l.type = call<uint32_t>(TYPE, object, &p);
            call<void>(NAME, object, &p, text, SIZE, 0u);
            l.name = text;
            l.asked = true;
        }
        return l;
    }
};

struct Index {
    int32_t count = 0;
    uint32_t list = 0;
    // An answer put in the object's table after this was made. An object
    // freed and another made at its address: that one's table hasn't it.
    std::string witness;
    std::vector<Field> fields;
};

std::unordered_map<void *, Index> indexes;
uint32_t searches, made;

Index read(void *object, int32_t count) {
    Index x;
    x.count = count;
    x.list = word(object, FIELDS_AT);
    for (int32_t i = 0; i < count; i++) {
        Field f;
        f.id = call<uint32_t>(INDEX_ID, object, i);
        f.table = call<uint32_t>(TABLE_OF, object, f.id);
        f.sort = virt<uint32_t>(object, 0x34, f.id);
        f.levels = virt<int32_t>(object, 0x38, f.id);
        At p = f.place(0);
        char text[SIZE] = "";
        call<void>(COLUMN, object, &p, text, SIZE);
        f.column = text;
        x.fields.push_back(std::move(f));
    }
    made++;
    return x;
}

// Taken out while it's used (the game's functions called meanwhile may come
// here again), put back after.
Index take(void *object) {
    searches++;
    int32_t count = call<int32_t>(COUNT, object);
    auto had = indexes.find(object);
    if (had != indexes.end()) {
        Index x = std::move(had->second);
        indexes.erase(had);
        if (x.count == count && x.list == word(object, FIELDS_AT) && find(object, x.witness)) {
            return x;
        }
    }
    return read(object, count);
}

void put_back(void *object, Index &&x, const std::string &k) {
    if (x.witness.empty()) {
        x.witness = k;
    }
    indexes[object] = std::move(x);
}

// --- Whether a field is for a unit ---

struct For {
    uint32_t kind, unit;
    bool asked = false;
    uint32_t by[2] = {};

    bool is(void *object, Field &f) {
        if (unit == 0) {
            return true;
        }
        if (word(*static_cast<void **>(object), 0x44) != base() + IS_FOR) {
            return virt<uint32_t>(object, 0x44, f.id, kind, unit) != 0;
        }
        if (!f.units_asked) {
            f.only = text(object, f.id, 0x17);
            f.never = text(object, f.id, 0x18);
            f.units_asked = true;
        }
        return (f.only.empty() || among(f.only)) && (f.never.empty() || !among(f.never));
    }

    // A cell of the field's row (the object's virtual +0x14).
    static std::string text(void *object, uint32_t id, uint32_t column) {
        char t[SIZE] = "";
        virt<void>(object, 0x14, id, column, t, SIZE);
        return t;
    }

    static bool has(const std::string &list, uint32_t id) {
        char four[5] = {};
        std::memcpy(four, &id, 4);
        return list.find(four) != std::string::npos;
    }

    // The unit itself, or either id it goes by (a map's own unit: the one it
    // was made from). Those are asked once a search.
    bool among(const std::string &list) {
        if (has(list, unit)) {
            return true;
        }
        if (!asked) {
            void *layer = reinterpret_cast<void *(__cdecl *)()>(base() + GAME_LAYER)();
            by[1] = ~0u;
            by[0] = call<uint32_t>(LAYER_ID, layer, unit, &by[1]);
            asked = true;
        }
        return has(list, by[0]) || has(list, by[1]);
    }
};

// --- The searches ---

// The levels a field is asked at, the last first: a field with levels at 1
// to as many as it has (or the one asked, if that's more: a map may add
// levels), one without at 0. `f(level)` true: found, no more.
template <class F> bool levels(int32_t has, uint32_t asked, F f) {
    if (has > 0 && has <= static_cast<int32_t>(asked)) {
        has = static_cast<int32_t>(asked);
    }
    if (has == 0) {
        return f(0u);
    }
    for (int32_t n = has; n > 0; n--) {
        if (f(static_cast<uint32_t>(n))) {
            return true;
        }
    }
    return false;
}

// Which kind of SLK a table is, as Meta_Data is asked for it.
uint32_t kind_of(uint32_t table) {
    static const int kinds[12] = {-1, 0, 0, 0, 0, 0, 1, 4, 5, 2, 3, 6};
    return static_cast<uint32_t>(table < 12 ? kinds[table] : -1);
}

void data(void *object, const char *asked, uint32_t kind, uint32_t unit, Answer *out, uint32_t level) {
    const std::string name = asked, k = key('D', name, kind, unit);
    if (const Entry *e = find(object, k)) {
        out->id = e->id, out->sort = e->sort, out->level = e->level;
        return;
    }
    uint32_t id = 0, sort = 0, at = 0;
    // "name", and the names that mean the id, are not fields: the object says.
    if (kind == 0 && same(name, "name")) {
        id = virt<uint32_t>(object, 0x30);
    }
    if (id == 0) {
        const char *const *ids = reinterpret_cast<const char *const *>(base() + ID_NAMES);
        for (int i = 0; i < 12; i++) {
            if (ids[i] && same(name, ids[i])) {
                id = virt<uint32_t>(object, 0x2c);
                break;
            }
        }
    }
    if (id == 0) {
        Index x = take(object);
        For who = {kind, unit};
        for (Field &f : x.fields) {
            if (f.table == 0 || kind_of(f.table) != kind || name.size() < f.column.size() || !same(name.c_str(), f.column.c_str(), f.column.size()) ||
                !who.is(object, f)) {
                continue;
            }
            bool found = levels(f.levels, level, [&](uint32_t n) {
                const std::string &full = f.level(object, n).name;
                std::string kn = key('D', full, kind, unit);
                if (!find(object, kn)) {
                    keep(object, kn, f.id, f.sort, n);
                }
                if (!same(full, name.c_str())) {
                    return false;
                }
                id = f.id, sort = f.sort, at = n;
                return true;
            });
            if (found && id != 0) {
                break;
            }
        }
        put_back(object, std::move(x), k);
    }
    keep(object, k, id, sort, at);
    out->id = id, out->sort = sort, out->level = at;
}

void profile(void *object, const char *asked, uint32_t type, uint32_t kind, uint32_t unit, Answer *out, uint32_t level) {
    const std::string name = asked, k = key('P', name, type, unit);
    if (const Entry *e = find(object, k)) {
        out->id = e->id, out->sort = e->sort, out->level = e->level;
        return;
    }
    uint32_t id = 0, sort = 0, at = 0;
    if (virt<uint32_t>(object, 0x24) == 6 && same(name, "Requirescount")) {
        id = 0x6D61786C; // 'maxl': an upgrade's levels
    } else {
        Index x = take(object);
        For who = {kind, unit};
        for (Field &f : x.fields) {
            if (f.table != 0 || !who.is(object, f)) {
                continue;
            }
            bool found = levels(f.levels, level, [&](uint32_t n) {
                const Field::Level &l = f.level(object, n);
                if (l.type != ~0u && l.type != type) {
                    return false;
                }
                std::string kn = key('P', l.name, type, unit);
                if (!find(object, kn)) {
                    keep(object, kn, f.id, f.sort, n);
                }
                if (!same(l.name, name.c_str())) {
                    return false;
                }
                id = f.id, sort = f.sort, at = n;
                return true;
            });
            if (found && id != 0) {
                break;
            }
        }
        put_back(object, std::move(x), k);
    }
    keep(object, k, id, sort, at);
    out->id = id, out->sort = sort, out->level = at;
}

// --- In the game ---

using data_t = void(__fastcall *)(void *, void *, const char *, uint32_t, uint32_t, Answer *, uint32_t);
using profile_t = void(__fastcall *)(void *, void *, const char *, uint32_t, uint32_t, uint32_t, Answer *, uint32_t);
data_t original_data;
profile_t original_profile;

// check=1: every question and its answer in one number. A map loaded with
// fields=1 and with fields=0 must say the same one.
uint32_t asked_n, digest = 2166136261u;

void digest_add(const void *bytes, size_t n) {
    for (size_t i = 0; i < n; i++) {
        digest = (digest ^ static_cast<const uint8_t *>(bytes)[i]) * 16777619u;
    }
}

void count(const char *name, uint32_t a, uint32_t unit, uint32_t level, const Answer *out) {
    if (config().loading_check) {
        const uint32_t w[6] = {a, unit, level, out->id, out->sort, out->level};
        digest_add(name, std::strlen(name));
        digest_add(w, sizeof w);
        asked_n++;
    }
}

void __fastcall on_data(void *object, void *edx, const char *name, uint32_t kind, uint32_t unit, Answer *out, uint32_t level) {
    if (config().loading_fields && main_thread()) {
        data(object, name, kind, unit, out, level);
    } else {
        original_data(object, edx, name, kind, unit, out, level);
    }
    count(name, kind, unit, level, out);
}

void __fastcall on_profile(void *object, void *edx, const char *name, uint32_t type, uint32_t kind, uint32_t unit, Answer *out, uint32_t level) {
    if (config().loading_fields && main_thread()) {
        profile(object, name, type, kind, unit, out, level);
    } else {
        original_profile(object, edx, name, type, kind, unit, out, level);
    }
    count(name, type, unit, level, out);
}

} // namespace

bool fields(uint8_t *module) {
    game = module;
    if (!is(game + DATA, DATA_STARTS, sizeof DATA_STARTS) || !is(game + PROFILE, PROFILE_STARTS, sizeof PROFILE_STARTS)) {
        return false;
    }
    original_data = reinterpret_cast<data_t>(detour(game + DATA, sizeof DATA_STARTS, reinterpret_cast<void *>(on_data)));
    original_profile = reinterpret_cast<profile_t>(detour(game + PROFILE, sizeof PROFILE_STARTS, reinterpret_cast<void *>(on_profile)));
    return original_data && original_profile;
}

void fields_said() {
    log("loading: check: fields: %u asked, answers %08x (compare with fields=%d); %u searches, %u objects read", asked_n, digest,
        config().loading_fields ? 0 : 1, searches, made);
    asked_n = searches = made = 0;
    digest = 2166136261u;
}

} // namespace load
} // namespace ujapi
