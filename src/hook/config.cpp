#include "config.h"
#include "patch.h"

#include <windows.h>

#include <cstdlib>
#include <string>

namespace ujapi {
namespace {

std::wstring ini_path() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&config),
                       &self);
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring p(path, n);
    return p.substr(0, p.find_last_of(L'\\') + 1) + L"ujapi.ini";
}

std::wstring text(const std::wstring &ini, const wchar_t *key) {
    wchar_t v[256];
    GetPrivateProfileStringW(L"graphics", key, L"", v, 256, ini.c_str());
    return v;
}

const char *name(Renderer r) {
    return r == Renderer::NATIVE ? "native" : r == Renderer::VULKAN ? "vulkan" : "d3d11";
}

} // namespace

const Config &config() {
    static Config c;
    static bool read = false;
    if (read) {
        return c;
    }
    read = true;
    std::wstring ini = ini_path();
    std::wstring r = text(ini, L"renderer");
    if (r == L"native") {
        c.renderer = Renderer::NATIVE;
    } else if (r == L"d3d11") {
        c.renderer = Renderer::D3D11;
    } else if (r == L"vulkan") {
        c.renderer = Renderer::VULKAN;
    }
    std::wstring sh = text(ini, L"shadows");
    if (sh == L"0") {
        c.shadows = false;
    } else if (sh == L"1") {
        c.shadows = true;
    }
    std::wstring rf = text(ini, L"reflections");
    if (rf == L"0") {
        c.reflections = false;
    } else if (rf == L"1") {
        c.reflections = true;
    }
    std::wstring st = text(ini, L"shadow_strength");
    if (!st.empty()) {
        wchar_t *end = nullptr;
        double v = std::wcstod(st.c_str(), &end);
        if (end && *end == 0 && v >= 0 && v <= 1) {
            c.shadow_strength = static_cast<float>(v);
        }
    }
    log("config: renderer=%s shadows=%d shadow_strength=%.2f reflections=%d", name(c.renderer), c.shadows ? 1 : 0, c.shadow_strength,
        c.reflections ? 1 : 0);
    return c;
}

} // namespace ujapi
