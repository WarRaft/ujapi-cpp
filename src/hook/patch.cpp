#include "patch.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace ujapi {

void *import(HMODULE module, const char *dll, const char *name, void *hook) {
    auto base = reinterpret_cast<uint8_t *>(module);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
    auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0) {
        return nullptr;
    }
    HMODULE from = GetModuleHandleA(dll);
    void *real = from ? reinterpret_cast<void *>(GetProcAddress(from, name)) : nullptr;
    for (auto d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp(reinterpret_cast<char *>(base + d->Name), dll) != 0) {
            continue;
        }
        auto iat = reinterpret_cast<IMAGE_THUNK_DATA *>(base + d->FirstThunk);
        auto names = d->OriginalFirstThunk ? reinterpret_cast<IMAGE_THUNK_DATA *>(base + d->OriginalFirstThunk) : nullptr;
        for (size_t i = 0; iat[i].u1.Function; i++) {
            bool found;
            if (names) {
                found = !IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal) &&
                        std::strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names[i].u1.AddressOfData)->Name, name) == 0;
            } else {
                found = real && reinterpret_cast<void *>(iat[i].u1.Function) == real;
            }
            if (!found) {
                continue;
            }
            void *old = reinterpret_cast<void *>(iat[i].u1.Function);
            uintptr_t to = reinterpret_cast<uintptr_t>(hook);
            if (!write(&iat[i].u1.Function, &to, sizeof to)) {
                return nullptr;
            }
            return old;
        }
    }
    return nullptr;
}

bool write(void *at, const void *bytes, size_t size) {
    DWORD was;
    if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &was)) {
        return false;
    }
    std::memcpy(at, bytes, size);
    VirtualProtect(at, size, was, &was);
    FlushInstructionCache(GetCurrentProcess(), at, size);
    return true;
}

bool is(const void *at, const void *bytes, size_t size) {
    return std::memcmp(at, bytes, size) == 0;
}

uint8_t *code(size_t size) {
    return static_cast<uint8_t *>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
}

void jmp(uint8_t *from, const void *to) {
    from[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(from + 5));
    std::memcpy(from + 1, &rel, 4);
}

void log(const char *format, ...) {
    static wchar_t path[MAX_PATH];
    if (!path[0]) {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&log), &self);
        DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        while (n > 0 && path[n - 1] != L'\\') {
            n--;
        }
        wcscpy(path + n, L"ujapi.log");
    }
    char line[1024];
    va_list a;
    va_start(a, format);
    int n = vsnprintf(line, sizeof line - 2, format, a);
    va_end(a);
    if (n < 0) {
        return;
    }
    if (n > static_cast<int>(sizeof line) - 3) {
        n = sizeof line - 3;
    }
    line[n++] = '\r';
    line[n++] = '\n';
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(f, line, n, &w, nullptr);
        CloseHandle(f);
    }
}

} // namespace ujapi
