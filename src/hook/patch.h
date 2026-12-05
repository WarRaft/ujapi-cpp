// Changing a module: its imports (IAT) and its code.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>

namespace ujapi {

// Points `module`'s import of `dll`!`name` at `hook`; the function it called
// before, or nullptr when the module doesn't import it.
void *import(HMODULE module, const char *dll, const char *name, void *hook);

// Writes `size` bytes at `at` (code: its protection lifted while written).
bool write(void *at, const void *bytes, size_t size);

// Whether the `size` bytes at `at` are `bytes`.
bool is(const void *at, const void *bytes, size_t size);

// Executable memory for code made at run time.
uint8_t *code(size_t size);

// A `jmp` from `from` to `to` (5 bytes, E9 rel32).
void jmp(uint8_t *from, const void *to);

// The log, next to ujapi.dll (ujapi.log).
void log(const char *format, ...);

} // namespace ujapi
