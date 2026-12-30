// Strata - shared graphics helpers and theme presets
#include "gfx.h"
#include "config.h"
#include <dwmapi.h>
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace gfx {

ID2D1Factory* d2d = nullptr;
IDWriteFactory* dw = nullptr;
static std::wstring s_iconFont = L"Segoe MDL2 Assets";
static std::wstring s_uiFont = L"Segoe UI";
static std::wstring s_displayFont = L"Segoe UI";

static bool FontExists(IDWriteFontCollection* sys, const wchar_t* name) {
    UINT32 idx; BOOL exists = FALSE;
    return sys && SUCCEEDED(sys->FindFamilyName(name, &idx, &exists)) && exists;
}

bool Init() {
    if (d2d && dw) return true;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw));
    if (!d2d || !dw) return false;
    IDWriteFontCollection* sys = nullptr;
    dw->GetSystemFontCollection(&sys, FALSE);
    if (FontExists(sys, L"Segoe Fluent Icons")) s_iconFont = L"Segoe Fluent Icons";
    if (FontExists(sys, L"Segoe UI Variable Text")) s_uiFont = L"Segoe UI Variable Text";
    if (FontExists(sys, L"Segoe UI Variable Display")) s_displayFont = L"Segoe UI Variable Display";
#ifdef STRATA_TEST_FONT
    s_uiFont = s_displayFont = STRATA_TEST_FONT;   // test builds under Wine, which has no Segoe UI
#endif
    SafeRelease(sys);
    return true;
}

bool FontAvailable(const wchar_t* name) {
    if (!dw) return false;
    IDWriteFontCollection* sys = nullptr;
    dw->GetSystemFontCollection(&sys, FALSE);
    bool ok = FontExists(sys, name);
    SafeRelease(sys);
    return ok;
}

const wchar_t* MonoFont() {
    static std::wstring mono;
    if (mono.empty()) {
        for (const wchar_t* f : {L"Cascadia Mono", L"Consolas", L"Courier New"}) if (FontAvailable(f)) { mono = f; break; }
        if (mono.empty()) mono = s_uiFont;
    }
    return mono.c_str();
}

const wchar_t* IconFont() { return s_iconFont.c_str(); }
const wchar_t* UiFont() { return s_uiFont.c_str(); }
const wchar_t* DisplayFont() { return s_displayFont.c_str(); }

// ---------------------------------------------------------------- text layout cache
// Two generations: layouts used recently live in s_cur; when it fills up, the older generation is
// dropped and s_cur becomes it. Anything drawn every frame stays; anything not drawn for a while goes.
namespace {
struct TextKey {
    IDWriteTextFormat* f = nullptr;
    float w = 0, h = 0;
    std::wstring s;
    bool operator==(const TextKey& o) const { return f == o.f && w == o.w && h == o.h && s == o.s; }
};
struct TextKeyHash {
    size_t operator()(const TextKey& k) const {
        uint32_t a, b;
        memcpy(&a, &k.w, 4);
        memcpy(&b, &k.h, 4);
        size_t h = std::hash<std::wstring>()(k.s);
        h ^= reinterpret_cast<size_t>(k.f) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h ^= ((size_t)a * 0x100000001B3ull) ^ ((size_t)b << 21);
        return h;
    }
};
using LayoutMap = std::unordered_map<TextKey, IDWriteTextLayout*, TextKeyHash>;
LayoutMap s_cur, s_prev;
TextKey s_probe;
DWORD s_uiThread = 0;
constexpr size_t kLayoutsPerGeneration = 512;   // about two screens of text
// Text is kept only once it has been drawn twice in the same place and size: text that moves or
// resizes every frame (a pane springing open) would only fill the cache with layouts never used again.
std::unordered_set<size_t> s_seenOnce;
}  // namespace

static void ReleaseLayouts(LayoutMap& m) {
    for (auto& kv : m) if (kv.second) kv.second->Release();
    m.clear();
}

static std::unordered_map<TextKey, float, TextKeyHash> s_measured;
void TextCacheClear() {
    ReleaseLayouts(s_cur);
    ReleaseLayouts(s_prev);
    s_measured.clear();
    s_seenOnce.clear();
}

// A layout for `s` in a w x h box (not AddRef'd: the cache owns it). nullptr = lay it out yourself.
static IDWriteTextLayout* CachedLayout(const wchar_t* s, UINT32 n, IDWriteTextFormat* f, float w, float h) {
    if (!dw || !f || w < 0 || h < 0) return nullptr;
    if (!s_uiThread) s_uiThread = GetCurrentThreadId();
    if (GetCurrentThreadId() != s_uiThread) return nullptr;   // the cache belongs to the window's thread
    s_probe.f = f;
    s_probe.w = w;
    s_probe.h = h;
    s_probe.s.assign(s, n);
    auto it = s_cur.find(s_probe);
    if (it != s_cur.end()) return it->second;
    IDWriteTextLayout* lay = nullptr;
    auto old = s_prev.find(s_probe);
    if (old != s_prev.end()) {
        lay = old->second;
        s_prev.erase(old);
    } else {
        size_t hash = TextKeyHash()(s_probe);
        if (s_seenOnce.insert(hash).second) {   // first time: draw it the plain way
            if (s_seenOnce.size() > 4096) { s_seenOnce.clear(); s_seenOnce.insert(hash); }
            return nullptr;
        }
        dw->CreateTextLayout(s, n, f, w, h, &lay);
        if (!lay) return nullptr;
    }
    if (s_cur.size() >= kLayoutsPerGeneration) {
        ReleaseLayouts(s_prev);
        s_prev.swap(s_cur);
    }
    s_cur.emplace(s_probe, lay);
    return lay;
}

void DrawTextCached(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, ID2D1Brush* br) {
    if (!f || s.empty()) return;
    IDWriteTextLayout* lay = CachedLayout(s.c_str(), (UINT32)s.size(), f, r.right - r.left, r.bottom - r.top);
    if (lay) rt->DrawTextLayout(D2D1::Point2F(r.left, r.top), lay, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    else rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

IDWriteTextFormat* Format(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                          DWRITE_TEXT_ALIGNMENT align, bool ellipsis, bool wrap) {
    TextCacheClear();   // a new format could reuse the address of one that was released
    IDWriteTextFormat* f = nullptr;
    dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &f);
    if (!f) return nullptr;
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (ellipsis) {
        IDWriteInlineObject* sign = nullptr;
        dw->CreateEllipsisTrimmingSign(f, &sign);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        f->SetTrimming(&trim, sign);
        SafeRelease(sign);
    }
    return f;
}

// Measurements are kept as numbers (not layouts): the same labels are measured on every frame

static float Measure(const std::wstring& s, IDWriteTextFormat* f, float w, float h, bool height) {
    bool cacheable = (s_uiThread == 0 || GetCurrentThreadId() == s_uiThread);
    if (cacheable) {
        if (!s_uiThread) s_uiThread = GetCurrentThreadId();
        s_probe.f = f;
        s_probe.w = w;
        s_probe.h = height ? -1.0f : -2.0f;   // which measurement
        s_probe.s = s;
        auto it = s_measured.find(s_probe);
        if (it != s_measured.end()) return it->second;
    }
    IDWriteTextLayout* lay = nullptr;
    dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, w, h, &lay);
    if (!lay) return 0;
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m);
    lay->Release();
    float v = height ? m.height : m.widthIncludingTrailingWhitespace;
    if (cacheable) {
        if (s_measured.size() > 4096) s_measured.clear();
        s_measured.emplace(s_probe, v);
    }
    return v;
}

float MeasureWidth(const std::wstring& s, IDWriteTextFormat* f) {
    if (!f || s.empty()) return 0;
    return Measure(s, f, 10000, 1000, false);
}

float MeasureHeight(const std::wstring& s, IDWriteTextFormat* f, float width) {
    if (!f || s.empty()) return 0;
    return Measure(s, f, width, 100000, true);
}

// ---------------------------------------------------------------- theme
const ThemePreset kThemePresets[] = {
    {L"system", L"Follow Windows"}, {L"dark", L"Dark"}, {L"light", L"Light"}, {L"midnight", L"Midnight"},
    {L"glass", L"Glass"}, {L"ember", L"Ember"}, {L"ocean", L"Ocean"},
};
const int kThemePresetCount = (int)(sizeof(kThemePresets) / sizeof(kThemePresets[0]));

static DWORD WindowsBuild() {
    static DWORD build = 0;
    if (!build) {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        OSVERSIONINFOW v{sizeof(v)};
        if (fn && fn(&v) == 0) build = v.dwBuildNumber;
    }
    return build;
}

bool SystemBackdropSupported() { return WindowsBuild() >= 22621; }

bool WindowsUsesLightTheme() {
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return false;
    return v != 0;
}

uint32_t WindowsAccentRgb() {
    DWORD abgr = 0, size = sizeof(abgr);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD,
                     nullptr, &abgr, &size) != ERROR_SUCCESS) return 0x4CC2FF;
    return ((abgr & 0xFF) << 16) | (abgr & 0xFF00) | ((abgr >> 16) & 0xFF);
}

static float Luminance(D2D1_COLOR_F c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

// Make the accent readable on the theme's background.
static D2D1_COLOR_F TuneAccent(D2D1_COLOR_F a, bool dark) {
    float lum = Luminance(a);
    if (dark && lum < 0.45f) return Mix(a, D2D1::ColorF(1, 1, 1, 1), (0.45f - lum) / 0.45f * 0.6f);
    if (!dark && lum > 0.55f) return Mix(a, D2D1::ColorF(0, 0, 0, 1), (lum - 0.55f) / 0.45f * 0.5f);
    return a;
}

bool HighContrastOn() {
    HIGHCONTRASTW hc{sizeof(hc)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

static D2D1_COLOR_F SysColor(int idx) {
    COLORREF c = GetSysColor(idx);
    return D2D1::ColorF(GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, 1.0f);
}

static Theme HighContrastTheme(const Config& c) {
    Theme t;
    t.bg = t.bottomBg = t.surface = SysColor(COLOR_WINDOW);
    t.surfaceStrong = SysColor(COLOR_BTNFACE);
    t.text = SysColor(COLOR_WINDOWTEXT);
    t.subtext = SysColor(COLOR_GRAYTEXT);
    t.accent = SysColor(COLOR_HIGHLIGHT);
    t.onAccent = SysColor(COLOR_HIGHLIGHTTEXT);
    t.hover = Alpha(t.accent, 0.25f);
    t.divider = Alpha(t.text, 0.5f);
    t.scrim = Alpha(t.bg, 0.8f);
    t.dark = (t.bg.r + t.bg.g + t.bg.b) < 1.5f;
    t.radius = c.cornerRadius;
    t.backdrop = 0;
    t.opacity = 1.0f;
    t.glow = false;
    return t;
}

Theme BuildThemeNamed(const Config& c, const wchar_t* themeId) {
    if (c.respectHighContrast && HighContrastOn()) return HighContrastTheme(c);
    std::wstring id = themeId;
    if (id == L"custom") {
        // An imported theme: a base preset plus color overrides
        std::wstring base = L"dark";
        for (auto& kv : c.customColors) if (kv.first.rfind(L"base:", 0) == 0) base = kv.first.substr(5);
        Theme t = BuildThemeNamed(c, base.c_str());
        for (auto& kv : c.customColors) {
            D2D1_COLOR_F col = Rgb(kv.second);
            if (kv.first == L"bg") t.bg = col;
            else if (kv.first == L"chrome" || kv.first == L"bottomBg") t.bottomBg = col;
            else if (kv.first == L"surface") t.surface = col;
            else if (kv.first == L"surfaceStrong") t.surfaceStrong = col;
            else if (kv.first == L"text") t.text = col;
            else if (kv.first == L"subtext") t.subtext = col;
            else if (kv.first == L"accent") t.accent = col;
        }
        return t;
    }
    if (id == L"system") id = WindowsUsesLightTheme() ? L"light" : L"dark";
    Theme t;
    uint32_t presetAccent = 0;
    if (id == L"light") {
        t.dark = false;
        t.bg = Rgb(0xF6F6F8); t.bottomBg = Rgb(0xECECF0); t.surface = Rgb(0xFFFFFF); t.surfaceStrong = Rgb(0xE6E6EB);
        t.hover = Rgb(0x000000, 0.055f); t.divider = Rgb(0x000000, 0.09f);
        t.text = Rgb(0x1A1A1F); t.subtext = Rgb(0x5F5F6B); t.onAccent = Rgb(0xFFFFFF); t.scrim = Rgb(0xE8E8EE, 0.55f);
    } else if (id == L"midnight") {
        t.bg = Rgb(0x000000); t.bottomBg = Rgb(0x000000); t.surface = Rgb(0x111114); t.surfaceStrong = Rgb(0x1C1C21);
        t.hover = Rgb(0xFFFFFF, 0.08f); t.divider = Rgb(0xFFFFFF, 0.07f);
        t.text = Rgb(0xF5F5F7); t.subtext = Rgb(0x9A9AA4); t.onAccent = Rgb(0x000000); t.scrim = Rgb(0x000000, 0.7f);
    } else if (id == L"ember") {
        t.bg = Rgb(0x1E1513); t.bottomBg = Rgb(0x18110F); t.surface = Rgb(0x2E211D); t.surfaceStrong = Rgb(0x3A2A25);
        t.hover = Rgb(0xFFB08A, 0.09f); t.divider = Rgb(0xFFD2BE, 0.08f);
        t.text = Rgb(0xFFF3EE); t.subtext = Rgb(0xC2A79C); t.onAccent = Rgb(0x1E1513); t.scrim = Rgb(0x120B09, 0.6f);
        presetAccent = 0xFF7A45;
    } else if (id == L"ocean") {
        t.bg = Rgb(0x0E1823); t.bottomBg = Rgb(0x0B131C); t.surface = Rgb(0x172636); t.surfaceStrong = Rgb(0x203347);
        t.hover = Rgb(0x8FD8FF, 0.09f); t.divider = Rgb(0xBFE6FF, 0.08f);
        t.text = Rgb(0xEEF7FF); t.subtext = Rgb(0x9DB4C8); t.onAccent = Rgb(0x0E1823); t.scrim = Rgb(0x060C12, 0.6f);
        presetAccent = 0x3FC8E4;
    } else {  // dark, glass
        t.bg = Rgb(0x202024); t.bottomBg = Rgb(0x1A1A1E); t.surface = Rgb(0x2C2C31); t.surfaceStrong = Rgb(0x38383E);
        t.hover = Rgb(0xFFFFFF, 0.075f); t.divider = Rgb(0xFFFFFF, 0.08f);
        t.text = Rgb(0xF3F3F5); t.subtext = Rgb(0xA4A4AE); t.onAccent = Rgb(0x101014); t.scrim = Rgb(0x000000, 0.55f);
    }

    uint32_t accentRgb = c.useWindowsAccent ? (presetAccent ? presetAccent : WindowsAccentRgb()) : c.accentColor;
    t.accent = TuneAccent(Rgb(accentRgb), t.dark);
    if (Luminance(t.accent) < 0.5f) t.onAccent = Rgb(0xFFFFFF);
    else t.onAccent = Rgb(0x101014);
    t.radius = c.cornerRadius;
    t.glow = c.accentGlow;

    std::wstring backdrop = c.backdrop;
    float opacity = c.opacity;
    if (id == L"glass") { backdrop = L"acrylic"; opacity = std::min(opacity, 0.5f); }
    if (id == L"midnight" && backdrop != L"solid") opacity = std::max(opacity, 0.85f);
    if (SystemBackdropSupported() && backdrop != L"solid") {
        t.backdrop = backdrop == L"mica" ? 2 : 3;
        t.opacity = opacity;
    } else {
        t.backdrop = 0;
        t.opacity = 1.0f;
    }
    return t;
}

Theme BuildTheme(const Config& c) { return BuildThemeNamed(c, c.theme.c_str()); }

void ApplyWindowTheme(HWND hwnd, const Theme& t, bool popup) {
    BOOL dark = t.dark;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    int corner = t.radius < 1.0f ? 1 /*DONOTROUND*/ : (t.radius <= 5.0f ? 3 /*ROUNDSMALL*/ : 2 /*ROUND*/);
    DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
    if (popup) {
        COLORREF border = t.dark ? RGB(0x3C, 0x3C, 0x44) : RGB(0xD0, 0xD0, 0xD8);
        DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof(border));
    }
    if (SystemBackdropSupported()) {
        int type = t.backdrop ? t.backdrop : 1 /*DWMSBT_NONE*/;
        DwmSetWindowAttribute(hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &type, sizeof(type));
        MARGINS m = t.backdrop ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(hwnd, &m);
    }
}

void ApplyMenuTheme(bool dark) {
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    auto setMode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    auto flush = reinterpret_cast<FlushMenuThemesFn>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
    if (setMode) setMode(dark ? 2 /*ForceDark*/ : 3 /*ForceLight*/);
    if (flush) flush();
}

} // namespace gfx
