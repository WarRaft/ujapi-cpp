// ujapi.exe <game folder> [war3.exe's arguments...]
//
// Starts the game's war3.exe (1.26a only) with ujapi.dll in it: the process
// made suspended, its entry point made a loop (`jmp $`) and the process let
// run to it (Windows' loader done: war3.exe's imports, Storm.dll among them,
// loaded), ujapi.dll loaded by a thread of ours (LoadLibraryW), the entry
// point given back its bytes. Waits for the game; its exit code is ours.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int fail(const wchar_t *what) {
    DWORD e = GetLastError();
    fwprintf(stderr, L"ujapi: %ls (error %lu)\n", what, e);
    return 1;
}

bool exists(const std::wstring &path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// The file version of `path` (major, minor, build, revision), 0 without one.
unsigned long long version(const std::wstring &path) {
    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) {
        return 0;
    }
    std::string data(size, '\0');
    if (!GetFileVersionInfoW(path.c_str(), 0, size, &data[0])) {
        return 0;
    }
    VS_FIXEDFILEINFO *info = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(&data[0], L"\\", reinterpret_cast<void **>(&info), &len) || !info) {
        return 0;
    }
    return static_cast<unsigned long long>(info->dwFileVersionMS) << 32 | info->dwFileVersionLS;
}

// An argument as CommandLineToArgvW reads it back.
std::wstring quote(const std::wstring &a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return a;
    }
    std::wstring q = L"\"";
    for (size_t i = 0;; i++) {
        size_t slashes = 0;
        while (i < a.size() && a[i] == L'\\') {
            i++, slashes++;
        }
        if (i == a.size()) {
            q.append(slashes * 2, L'\\');
            break;
        }
        if (a[i] == L'"') {
            q.append(slashes * 2 + 1, L'\\');
        } else {
            q.append(slashes, L'\\');
        }
        q.push_back(a[i]);
    }
    q.push_back(L'"');
    return q;
}

// The folder of this program, with its last backslash.
std::wstring own_folder() {
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(nullptr, path, 32768);
    std::wstring s(path, n);
    return s.substr(0, s.find_last_of(L'\\') + 1);
}

bool read(HANDLE p, uintptr_t at, void *to, size_t size) {
    SIZE_T n = 0;
    return ReadProcessMemory(p, reinterpret_cast<void *>(at), to, size, &n) && n == size;
}

bool write(HANDLE p, uintptr_t at, const void *from, size_t size) {
    DWORD was;
    if (!VirtualProtectEx(p, reinterpret_cast<void *>(at), size, PAGE_EXECUTE_READWRITE, &was)) {
        return false;
    }
    SIZE_T n = 0;
    bool ok = WriteProcessMemory(p, reinterpret_cast<void *>(at), from, size, &n) && n == size;
    VirtualProtectEx(p, reinterpret_cast<void *>(at), size, was, &was);
    FlushInstructionCache(p, reinterpret_cast<void *>(at), size);
    return ok;
}

// The entry point of a process made suspended: EBX its PEB, the PEB's
// ImageBaseAddress at +8, the image's headers there.
uintptr_t entry_point(HANDLE process, HANDLE thread) {
    CONTEXT c = {};
    c.ContextFlags = CONTEXT_INTEGER;
    if (!GetThreadContext(thread, &c)) {
        return 0;
    }
    uint32_t base = 0;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    if (!read(process, c.Ebx + 8, &base, 4) || !read(process, base, &dos, sizeof dos) ||
        !read(process, base + dos.e_lfanew, &nt, sizeof nt)) {
        return 0;
    }
    return base + nt.OptionalHeader.AddressOfEntryPoint;
}

// Runs the process until its main thread is at `at` (a `jmp $` there), then
// suspends it.
bool run_to(HANDLE thread, uintptr_t at) {
    ResumeThread(thread);
    for (int i = 0; i < 1000; i++) {
        Sleep(10);
        CONTEXT c = {};
        c.ContextFlags = CONTEXT_CONTROL;
        SuspendThread(thread);
        if (GetThreadContext(thread, &c) && c.Eip == at) {
            return true;
        }
        ResumeThread(thread);
    }
    SuspendThread(thread);
    return false;
}

// Loads `dll` into the process (LoadLibraryW on a thread of its own).
bool load(HANDLE process, const std::wstring &dll) {
    size_t size = (dll.size() + 1) * sizeof(wchar_t);
    void *at = VirtualAllocEx(process, nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!at || !write(process, reinterpret_cast<uintptr_t>(at), dll.c_str(), size)) {
        return false;
    }
    auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
    HANDLE t = CreateRemoteThread(process, nullptr, 0, load_library, at, 0, nullptr);
    if (!t) {
        return false;
    }
    WaitForSingleObject(t, INFINITE);
    DWORD module = 0;
    GetExitCodeThread(t, &module);
    CloseHandle(t);
    VirtualFreeEx(process, at, 0, MEM_RELEASE);
    return module != 0;
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fwprintf(stderr, L"usage: ujapi <game folder> [war3.exe's arguments...]\n");
        return 2;
    }
    std::wstring folder = argv[1];
    while (!folder.empty() && (folder.back() == L'\\' || folder.back() == L'/')) {
        folder.pop_back();
    }
    {
        wchar_t full[32768];
        DWORD n = GetFullPathNameW(folder.c_str(), 32768, full, nullptr);
        if (n == 0 || n >= 32768) {
            return fail(L"the game folder's path");
        }
        folder.assign(full, n);
    }
    std::wstring exe = folder + L"\\war3.exe";
    std::wstring game = folder + L"\\Game.dll";
    if (!exists(exe) || !exists(game)) {
        fwprintf(stderr, L"ujapi: %ls has no war3.exe and Game.dll\n", folder.c_str());
        return 1;
    }
    // 1.26a: Game.dll 1.26.0.6401.
    const unsigned long long v126a = 1ULL << 48 | 26ULL << 32 | 0ULL << 16 | 6401ULL;
    unsigned long long v = version(game);
    if (v != v126a) {
        fwprintf(stderr, L"ujapi: Game.dll is %llu.%llu.%llu.%llu, not 1.26a (1.26.0.6401)\n", v >> 48, v >> 32 & 0xFFFF,
                 v >> 16 & 0xFFFF, v & 0xFFFF);
        return 1;
    }
    std::wstring dll = own_folder() + L"ujapi.dll";
    if (!exists(dll)) {
        fwprintf(stderr, L"ujapi: no %ls\n", dll.c_str());
        return 1;
    }

    std::wstring line = quote(exe);
    for (int i = 2; i < argc; i++) {
        line += L" " + quote(argv[i]);
    }
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &line[0], nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, folder.c_str(), &si, &pi)) {
        return fail(L"war3.exe not started");
    }
    auto stop = [&](const wchar_t *what) {
        int r = fail(what);
        TerminateProcess(pi.hProcess, 1);
        return r;
    };

    uintptr_t entry = entry_point(pi.hProcess, pi.hThread);
    uint8_t was[2];
    const uint8_t loop[2] = {0xEB, 0xFE};
    if (!entry || !read(pi.hProcess, entry, was, 2) || !write(pi.hProcess, entry, loop, 2)) {
        return stop(L"war3.exe's entry point");
    }
    if (!run_to(pi.hThread, entry)) {
        return stop(L"war3.exe didn't reach its entry point");
    }
    if (!load(pi.hProcess, dll)) {
        return stop(L"ujapi.dll not loaded");
    }
    if (!write(pi.hProcess, entry, was, 2)) {
        return stop(L"war3.exe's entry point not given back");
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}
