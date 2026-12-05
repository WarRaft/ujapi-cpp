// Text between the game's 8-bit strings and Windows' UTF-16.
//
// The game's own strings are UTF-8 (its fonts, chat, map names). Paths it
// gives to Windows' A functions are read as UTF-8 here; a string that isn't
// valid UTF-8 came from somewhere else (the registry, an old file) and is
// read in the system's code page, as Windows would have.
#pragma once

#include <string>

namespace ujapi {

// UTF-8 (or the system's code page, when not UTF-8) to UTF-16.
std::wstring widen(const char *s);
// UTF-16 to UTF-8.
std::string narrow(const wchar_t *s);
// Copies `s` and a NUL into `out` of `size` bytes, cut to fit; the length
// copied without the NUL.
size_t copy(char *out, size_t size, const std::string &s);

} // namespace ujapi
