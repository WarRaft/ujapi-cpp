#include "sysfont.h"
#include "patch.h"

#include <windows.h>

#include <d2d1.h>
#include <dwrite_2.h>

#include <string>

namespace ujapi {
namespace {

template <class T> void release(T *&p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// The system's own fonts for text and its fallback, before the rest: what
// the system would show a character in.
const wchar_t *const FIRST[] = {L"Segoe UI",      L"Arial",       L"Segoe UI Symbol", L"Microsoft YaHei", L"Yu Gothic",
                                L"Meiryo",        L"Malgun Gothic", L"Nirmala UI",    L"Ebrima",          L"Segoe UI Emoji"};

struct Face {
    std::wstring family;
    IDWriteFont *font;
    bool color;
};

struct System {
    IDWriteFactory *dwrite = nullptr;
    ID2D1Factory *d2d = nullptr;
    // In the order they're tried.
    std::vector<Face> faces;
    bool ready = false;
};

System &system() {
    static System s;
    static bool tried = false;
    if (tried) {
        return s;
    }
    tried = true;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&s.dwrite))) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &s.d2d))) {
        log("glyphs: no DirectWrite or Direct2D");
        return s;
    }
    IDWriteFontCollection *fonts = nullptr;
    if (FAILED(s.dwrite->GetSystemFontCollection(&fonts, FALSE))) {
        return s;
    }
    std::vector<Face> first, rest;
    for (UINT32 i = 0; i < fonts->GetFontFamilyCount(); i++) {
        IDWriteFontFamily *family = nullptr;
        IDWriteLocalizedStrings *names = nullptr;
        IDWriteFont *font = nullptr;
        if (SUCCEEDED(fonts->GetFontFamily(i, &family)) && SUCCEEDED(family->GetFamilyNames(&names)) &&
            SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font))) {
            UINT32 at = 0;
            BOOL exists = FALSE;
            names->FindLocaleName(L"en-us", &at, &exists);
            UINT32 len = 0;
            names->GetStringLength(exists ? at : 0, &len);
            std::wstring name(len + 1, L'\0');
            names->GetString(exists ? at : 0, &name[0], len + 1);
            name.resize(len);
            bool color = false;
            IDWriteFontFace *face = nullptr;
            IDWriteFontFace2 *face2 = nullptr;
            if (SUCCEEDED(font->CreateFontFace(&face)) && SUCCEEDED(face->QueryInterface(__uuidof(IDWriteFontFace2), reinterpret_cast<void **>(&face2)))) {
                color = face2->IsColorFont();
            }
            release(face2);
            release(face);
            Face f{name, font, color};
            font = nullptr;
            bool known = false;
            for (const wchar_t *n : FIRST) {
                known |= _wcsicmp(n, name.c_str()) == 0;
            }
            (known ? first : rest).push_back(f);
        }
        release(font);
        release(names);
        release(family);
    }
    release(fonts);
    for (const wchar_t *n : FIRST) {
        for (Face &f : first) {
            if (_wcsicmp(n, f.family.c_str()) == 0) {
                s.faces.push_back(f);
            }
        }
    }
    s.faces.insert(s.faces.end(), rest.begin(), rest.end());
    s.ready = true;
    log("glyphs: the system's fonts: %u families", static_cast<unsigned>(s.faces.size()));
    return s;
}

// Shown as an emoji (a picture) unasked: Unicode's Emoji_Presentation,
// near enough.
bool emoji(uint32_t c) {
    static const uint32_t ranges[][2] = {
        {0x1F000, 0x1FAFF}, {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE},
        {0x2614, 0x2615},   {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1}, {0x26AA, 0x26AB},
        {0x26BD, 0x26BE},   {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3},
        {0x26F5, 0x26F5},   {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728},
        {0x274C, 0x274C},   {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0},
        {0x27BF, 0x27BF},   {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
    };
    for (auto &r : ranges) {
        if (c >= r[0] && c <= r[1]) {
            return true;
        }
    }
    return false;
}

// `text` in `family` drawn white on nothing, `ppem` pixels to the em.
bool draw(System &s, const std::wstring &family, const std::wstring &text, uint32_t ppem, Glyph &g) {
    IDWriteTextFormat *format = nullptr;
    IDWriteTextLayout *layout = nullptr;
    ID2D1DCRenderTarget *target = nullptr;
    ID2D1SolidColorBrush *white = nullptr;
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    bool ok = false;
    float size = static_cast<float>(ppem);
    int pad = static_cast<int>(ppem) + 2;
    do {
        if (FAILED(s.dwrite->CreateTextFormat(family.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL, size, L"", &format)) ||
            FAILED(s.dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format, 4096, 4096, &layout))) {
            break;
        }
        DWRITE_TEXT_METRICS tm;
        DWRITE_LINE_METRICS lm;
        UINT32 lines = 0;
        if (FAILED(layout->GetMetrics(&tm)) || FAILED(layout->GetLineMetrics(&lm, 1, &lines))) {
            break;
        }
        int w = static_cast<int>(tm.widthIncludingTrailingWhitespace + 0.999f) + 2 * pad;
        int h = static_cast<int>(lm.height + 0.999f) + 2 * pad;
        if (w > 2048 || h > 2048) {
            break;
        }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void *bits = nullptr;
        dc = CreateCompatibleDC(nullptr);
        bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !bitmap) {
            break;
        }
        SelectObject(dc, bitmap);
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(s.d2d->CreateDCRenderTarget(&props, &target))) {
            break;
        }
        RECT r = {0, 0, w, h};
        if (FAILED(target->BindDC(dc, &r)) || FAILED(target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white))) {
            break;
        }
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        // D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT (Windows 8.1).
        target->DrawTextLayout(D2D1::Point2F(static_cast<float>(pad), static_cast<float>(pad)), layout, white,
                               static_cast<D2D1_DRAW_TEXT_OPTIONS>(4));
        if (FAILED(target->EndDraw())) {
            break;
        }
        GdiFlush();
        // The pixels drawn: their box, from the pen on the baseline.
        auto px = static_cast<const uint8_t *>(bits);
        int x0 = w, y0 = h, x1 = -1, y1 = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (px[(y * w + x) * 4 + 3]) {
                    x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
                    y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
                }
            }
        }
        if (x1 < 0) {
            break;
        }
        float baseline = pad + lm.baseline;
        g.width = x1 - x0 + 1;
        g.rows = y1 - y0 + 1;
        g.left = x0 - pad;
        g.top = static_cast<int32_t>(baseline + 0.5f) - y0;
        g.advance = static_cast<int32_t>(tm.widthIncludingTrailingWhitespace + 0.5f);
        g.color = false;
        g.rgba.assign(g.width * g.rows * 4, 0);
        for (uint32_t y = 0; y < g.rows; y++) {
            for (uint32_t x = 0; x < g.width; x++) {
                const uint8_t *p = px + ((y0 + y) * w + x0 + x) * 4; // B G R A, premultiplied
                uint8_t *q = &g.rgba[(y * g.width + x) * 4];
                uint8_t a = p[3];
                if (!a) {
                    continue;
                }
                // White text is B = G = R = A (premultiplied); anything else is
                // a color of the font's.
                if (p[0] + 2 < a || p[1] + 2 < a || p[2] + 2 < a) {
                    g.color = true;
                }
                q[0] = static_cast<uint8_t>(p[2] * 255 / a);
                q[1] = static_cast<uint8_t>(p[1] * 255 / a);
                q[2] = static_cast<uint8_t>(p[0] * 255 / a);
                q[3] = a;
            }
        }
        if (!g.color) {
            for (size_t i = 0; i < g.rgba.size(); i += 4) {
                g.rgba[i] = g.rgba[i + 1] = g.rgba[i + 2] = 255;
            }
        }
        ok = g.width <= 1024 && g.rows <= 1024;
    } while (false);
    release(white);
    release(target);
    if (bitmap) {
        DeleteObject(bitmap);
    }
    if (dc) {
        DeleteDC(dc);
    }
    release(layout);
    release(format);
    return ok;
}

} // namespace

bool system_glyph(uint32_t code, uint32_t ppem, Glyph &out) {
    System &s = system();
    if (!s.ready || ppem == 0 || ppem > 512) {
        return false;
    }
    std::wstring text;
    if (code >= 0x10000) {
        text.push_back(static_cast<wchar_t>(0xD800 + ((code - 0x10000) >> 10)));
        text.push_back(static_cast<wchar_t>(0xDC00 + ((code - 0x10000) & 0x3FF)));
    } else {
        text.push_back(static_cast<wchar_t>(code));
    }
    // An emoji: the color fonts first, then the rest in order.
    bool colored = emoji(code);
    for (int pass = colored ? 0 : 1; pass < 2; pass++) {
        for (Face &f : s.faces) {
            if (pass == 0 ? !f.color : (colored && f.color)) {
                continue;
            }
            BOOL has = FALSE;
            if (FAILED(f.font->HasCharacter(code, &has)) || !has) {
                continue;
            }
            if (draw(s, f.family, text, ppem, out)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace ujapi
