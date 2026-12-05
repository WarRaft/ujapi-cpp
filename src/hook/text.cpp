#include "text.h"

#include <windows.h>

#include <cstring>

namespace ujapi {

std::wstring widen(const char *s) {
    if (!s || !*s) {
        return {};
    }
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    if (n == 0) {
        cp = CP_ACP;
        n = MultiByteToWideChar(cp, 0, s, -1, nullptr, 0);
    }
    if (n <= 0) {
        return {};
    }
    std::wstring w(n, L'\0');
    MultiByteToWideChar(cp, 0, s, -1, &w[0], n);
    w.resize(n - 1);
    return w;
}

std::string narrow(const wchar_t *s) {
    if (!s || !*s) {
        return {};
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string a(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &a[0], n, nullptr, nullptr);
    a.resize(n - 1);
    return a;
}

size_t copy(char *out, size_t size, const std::string &s) {
    if (!out || size == 0) {
        return 0;
    }
    size_t n = s.size() < size - 1 ? s.size() : size - 1;
    // Not in the middle of a character.
    while (n > 0 && n < s.size() && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) {
        n--;
    }
    std::memcpy(out, s.data(), n);
    out[n] = '\0';
    return n;
}

} // namespace ujapi
