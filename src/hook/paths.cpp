// Paths in any language: the game's file functions (Windows' A functions,
// which read a path in the system's code page) given UTF-8 and their W
// functions called; what Windows gives back (names found, the game's own
// path, the command line) given to the game as UTF-8. Only for war3.exe,
// Storm.dll and Game.dll: other modules (Miles, drivers) keep the code page.
#include "hook.h"
#include "patch.h"
#include "text.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace ujapi {
namespace {

HANDLE WINAPI create_file(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition, DWORD flags, HANDLE templ) {
    return CreateFileW(widen(name).c_str(), access, share, sa, disposition, flags, templ);
}

// A found file's data as the game reads it: its name UTF-8; one longer than
// the A structure holds is given by its short name, or skipped without one.
bool found(const WIN32_FIND_DATAW &w, LPWIN32_FIND_DATAA a) {
    std::string name = narrow(w.cFileName);
    std::string alt = narrow(w.cAlternateFileName);
    if (name.size() >= sizeof a->cFileName) {
        if (alt.empty()) {
            return false;
        }
        name = alt;
    }
    a->dwFileAttributes = w.dwFileAttributes;
    a->ftCreationTime = w.ftCreationTime;
    a->ftLastAccessTime = w.ftLastAccessTime;
    a->ftLastWriteTime = w.ftLastWriteTime;
    a->nFileSizeHigh = w.nFileSizeHigh;
    a->nFileSizeLow = w.nFileSizeLow;
    a->dwReserved0 = w.dwReserved0;
    a->dwReserved1 = w.dwReserved1;
    copy(a->cFileName, sizeof a->cFileName, name);
    copy(a->cAlternateFileName, sizeof a->cAlternateFileName, alt);
    return true;
}

BOOL WINAPI find_next_file(HANDLE h, LPWIN32_FIND_DATAA data) {
    WIN32_FIND_DATAW w;
    while (FindNextFileW(h, &w)) {
        if (found(w, data)) {
            return TRUE;
        }
    }
    return FALSE;
}

HANDLE WINAPI find_first_file(LPCSTR name, LPWIN32_FIND_DATAA data) {
    WIN32_FIND_DATAW w;
    HANDLE h = FindFirstFileW(widen(name).c_str(), &w);
    if (h == INVALID_HANDLE_VALUE || found(w, data) || find_next_file(h, data)) {
        return h;
    }
    FindClose(h);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return INVALID_HANDLE_VALUE;
}

DWORD WINAPI get_file_attributes(LPCSTR name) {
    return GetFileAttributesW(widen(name).c_str());
}

BOOL WINAPI set_file_attributes(LPCSTR name, DWORD attributes) {
    return SetFileAttributesW(widen(name).c_str(), attributes);
}

BOOL WINAPI create_directory(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    return CreateDirectoryW(widen(name).c_str(), sa);
}

BOOL WINAPI remove_directory(LPCSTR name) {
    return RemoveDirectoryW(widen(name).c_str());
}

BOOL WINAPI delete_file(LPCSTR name) {
    return DeleteFileW(widen(name).c_str());
}

BOOL WINAPI copy_file(LPCSTR from, LPCSTR to, BOOL fail_if_exists) {
    return CopyFileW(widen(from).c_str(), widen(to).c_str(), fail_if_exists);
}

BOOL WINAPI move_file(LPCSTR from, LPCSTR to) {
    return MoveFileW(widen(from).c_str(), widen(to).c_str());
}

BOOL WINAPI set_current_directory(LPCSTR name) {
    return SetCurrentDirectoryW(widen(name).c_str());
}

BOOL WINAPI get_disk_free_space(LPCSTR root, LPDWORD spc, LPDWORD bps, LPDWORD free, LPDWORD total) {
    return GetDiskFreeSpaceW(root ? widen(root).c_str() : nullptr, spc, bps, free, total);
}

DWORD WINAPI get_module_file_name(HMODULE module, LPSTR out, DWORD size) {
    static wchar_t w[32768];
    DWORD n = GetModuleFileNameW(module, w, 32768);
    if (n == 0) {
        return 0;
    }
    std::string s = narrow(w);
    DWORD copied = static_cast<DWORD>(copy(out, size, s));
    if (copied < s.size()) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    SetLastError(ERROR_SUCCESS);
    return copied;
}

LPSTR WINAPI get_command_line() {
    static std::string line = narrow(GetCommandLineW());
    return &line[0];
}

HMODULE WINAPI load_library(LPCSTR name) {
    HMODULE m = LoadLibraryW(widen(name).c_str());
    if (m) {
        loaded(m);
    }
    return m;
}

using wfopen_t = FILE *(__cdecl *)(const wchar_t *, const wchar_t *);
wfopen_t wfopen;

FILE *__cdecl fopen_utf8(const char *name, const char *mode) {
    return wfopen(widen(name).c_str(), widen(mode).c_str());
}

struct Hook {
    const char *dll;
    const char *name;
    void *to;
};

const Hook hooks[] = {
    {"KERNEL32.dll", "CreateFileA", reinterpret_cast<void *>(create_file)},
    {"KERNEL32.dll", "FindFirstFileA", reinterpret_cast<void *>(find_first_file)},
    {"KERNEL32.dll", "FindNextFileA", reinterpret_cast<void *>(find_next_file)},
    {"KERNEL32.dll", "GetFileAttributesA", reinterpret_cast<void *>(get_file_attributes)},
    {"KERNEL32.dll", "SetFileAttributesA", reinterpret_cast<void *>(set_file_attributes)},
    {"KERNEL32.dll", "CreateDirectoryA", reinterpret_cast<void *>(create_directory)},
    {"KERNEL32.dll", "RemoveDirectoryA", reinterpret_cast<void *>(remove_directory)},
    {"KERNEL32.dll", "DeleteFileA", reinterpret_cast<void *>(delete_file)},
    {"KERNEL32.dll", "CopyFileA", reinterpret_cast<void *>(copy_file)},
    {"KERNEL32.dll", "MoveFileA", reinterpret_cast<void *>(move_file)},
    {"KERNEL32.dll", "SetCurrentDirectoryA", reinterpret_cast<void *>(set_current_directory)},
    {"KERNEL32.dll", "GetDiskFreeSpaceA", reinterpret_cast<void *>(get_disk_free_space)},
    {"KERNEL32.dll", "GetModuleFileNameA", reinterpret_cast<void *>(get_module_file_name)},
    {"KERNEL32.dll", "GetCommandLineA", reinterpret_cast<void *>(get_command_line)},
    {"KERNEL32.dll", "LoadLibraryA", reinterpret_cast<void *>(load_library)},
};

} // namespace

void paths(HMODULE module, const char *name) {
    int n = 0;
    for (const Hook &h : hooks) {
        n += import(module, h.dll, h.name, h.to) != nullptr;
    }
    // The CRT's fopen: its own _wfopen, so the FILE is the one its fread and
    // fclose take.
    if (HMODULE crt = GetModuleHandleA("MSVCR80.dll")) {
        if (!wfopen) {
            wfopen = reinterpret_cast<wfopen_t>(reinterpret_cast<void *>(GetProcAddress(crt, "_wfopen")));
        }
        if (wfopen) {
            n += import(module, "MSVCR80.dll", "fopen", reinterpret_cast<void *>(fopen_utf8)) != nullptr;
        }
    }
    log("paths: %s, %d functions", name, n);
}

} // namespace ujapi
