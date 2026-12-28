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

std::wstring text(const std::wstring &ini, const wchar_t *key, const wchar_t *section = L"graphics") {
    wchar_t v[256];
    GetPrivateProfileStringW(section, key, L"", v, 256, ini.c_str());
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
    auto flag = [&](const wchar_t *key, bool &out, const wchar_t *section = L"graphics") {
        std::wstring v = text(ini, key, section);
        if (v == L"0") {
            out = false;
        } else if (v == L"1") {
            out = true;
        }
    };
    auto number = [&](const wchar_t *key, double lo, double hi, float &out) {
        std::wstring v = text(ini, key);
        if (!v.empty()) {
            wchar_t *end = nullptr;
            double x = std::wcstod(v.c_str(), &end);
            if (end && *end == 0 && x >= lo && x <= hi) {
                out = static_cast<float>(x);
            }
        }
    };
    number(L"shadow_strength", 0, 1, c.shadow_strength);
    flag(L"ssao", c.ssao);
    flag(L"contact_shadows", c.contact_shadows);
    number(L"contact_shadow_length", 8, 64, c.contact_shadow_length);
    flag(L"strings", c.loading_strings, L"loading");
    flag(L"fields", c.loading_fields, L"loading");
    flag(L"pictures", c.loading_pictures, L"loading");
    flag(L"normals", c.loading_normals, L"loading");
    flag(L"silence", c.loading_silence, L"loading");
    flag(L"vsync", c.loading_vsync, L"loading");
    flag(L"check", c.loading_check, L"loading");
    log("config: renderer=%s shadows=%d shadow_strength=%.2f reflections=%d ssao=%d contact_shadows=%d contact_shadow_length=%.0f",
        name(c.renderer), c.shadows ? 1 : 0, c.shadow_strength, c.reflections ? 1 : 0, c.ssao ? 1 : 0, c.contact_shadows ? 1 : 0,
        c.contact_shadow_length);
    return c;
}

} // namespace ujapi
