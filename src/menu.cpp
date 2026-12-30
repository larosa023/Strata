// Strata - themed popup menus (see menu.h)
#include "menu.h"
#include "config.h"
#include "gfx.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

float UiAnimScale();   // window.cpp: Settings > Layout > Animations (0 when off, or when Windows' animation effects are off)

using namespace gfx;

namespace {
struct MItem {
    UINT id = 0;
    std::wstring text, accel;
    wchar_t mnemonic = 0;
    bool sep = false, disabled = false, checked = false, radio = false, isDefault = false, caption = false;
    bool tile = false;          // a square button in a row (MenuTile)
    bool ownerDraw = false;     // a shell item with no text that draws itself
    HMENU sub = nullptr;
    UINT pos = 0;               // position in the HMENU
    wchar_t glyph = 0;
    HBITMAP hbmp = nullptr;     // a shell item's icon (or HBMMENU_CALLBACK)
    ULONG_PTR data = 0;         // a shell item's own item data
    float odW = 0, odH = 0;     // an owner-drawn item's measured size (DIPs)
    float x = 0, w = 0, y = 0, h = 0;
    bool Selectable() const { return !sep && !caption && !disabled; }
};

struct MWin {
    HWND hwnd = nullptr;
    HMENU menu = nullptr;
    std::vector<MItem> items;
    int hot = -1;
    int parentItem = -1;        // item in the parent menu that opened this one
    bool foreign = false;       // the Windows shell's menu (see MenuHost)
    float w = 0, h = 0, leftCol = 36;
    std::vector<ID2D1Bitmap*> bmps;   // shell icons, per item, made on first paint
    std::vector<char> bmpTried;
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* br = nullptr;
    Canvas cv;
    // motion: rows unfold one after another when the menu opens, and the highlight glides between rows
    DWORD openedAt = 0;
    int lastHot = -1;
    DWORD glideAt = 0;
    float glideFromY = 0, glideFromH = 0, shownY = 0, shownH = 0;
};

struct MState {
    std::vector<MWin*> stack;   // root first, then open submenus
    HWND owner = nullptr;
    Theme th;
    UINT dpi = 96;
    float scale = 1;
    bool backdrop = false;
    IDWriteTextFormat *fText = nullptr, *fBold = nullptr, *fAccel = nullptr, *fIcon = nullptr, *fCaption = nullptr;
    IDWriteTextFormat *fTile = nullptr, *fTileIcon = nullptr;
    const MenuHost* host = nullptr;
    UINT result = 0;
    bool done = false;
    DWORD openedAt = 0;
    POINT openPt{};
};

MState* g_ms = nullptr;
const wchar_t* kMenuClass = L"StrataMenu";
constexpr UINT_PTR kSubTimer = 1;
constexpr UINT_PTR kAnimTimer = 2;
static float MEase(float t) { t = std::clamp(t, 0.0f, 1.0f); float u = 1 - t; return 1 - u * u * u; }
constexpr float kItemH = 32, kSepH = 9, kPad = 5, kTileH = 54, kTileMinW = 54;
constexpr ULONG_PTR kTileFlag = 0x10000;

D2D1_RECT_F RF(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }
}  // namespace

void MenuIcon(HMENU menu, UINT id, wchar_t glyph) {
    MENUITEMINFOW mi{sizeof(mi)};
    mi.fMask = MIIM_DATA;
    mi.dwItemData = glyph;
    SetMenuItemInfoW(menu, id, FALSE, &mi);
}

void MenuTile(HMENU menu, UINT id, wchar_t glyph) {
    MENUITEMINFOW mi{sizeof(mi)};
    mi.fMask = MIIM_DATA;
    mi.dwItemData = kTileFlag | glyph;
    SetMenuItemInfoW(menu, id, FALSE, &mi);
}

static bool Handler(UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_ms || !g_ms->host || !g_ms->host->handler) return false;
    LRESULT r = 0;
    return g_ms->host->handler(msg, wp, lp, &r);
}

static bool IsForeignMenu(HMENU m) {
    if (!g_ms || !g_ms->host) return false;
    for (HMENU f : g_ms->host->foreign) if (f == m) return true;
    return false;
}

// a shell icon worth drawing (not one of the HBMMENU_ system glyphs, which Strata doesn't use)
static bool ShellIcon(const MItem& it) { return it.hbmp == HBMMENU_CALLBACK || (ULONG_PTR)it.hbmp > (ULONG_PTR)HBMMENU_POPUP_MINIMIZE; }

static void ReadItems(MWin& w) {
    int n = GetMenuItemCount(w.menu);
    std::vector<MItem> items;
    for (int i = 0; i < n; ++i) {
        wchar_t buf[512] = {};
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING | MIIM_DATA | (w.foreign ? MIIM_BITMAP | MIIM_CHECKMARKS : 0);
        mi.dwTypeData = buf;
        mi.cch = 511;
        if (!GetMenuItemInfoW(w.menu, i, TRUE, &mi)) continue;
        MItem it;
        it.id = mi.wID;
        it.sep = (mi.fType & MFT_SEPARATOR) != 0;
        it.disabled = (mi.fState & (MFS_DISABLED | MFS_GRAYED)) != 0;
        it.checked = (mi.fState & MFS_CHECKED) != 0;
        it.radio = (mi.fType & MFT_RADIOCHECK) != 0;
        it.isDefault = (mi.fState & MFS_DEFAULT) != 0;
        it.sub = mi.hSubMenu;
        it.pos = (UINT)i;
        if (w.foreign) {
            // the shell's item data is its own; its icon is a bitmap
            it.data = mi.dwItemData;
            it.hbmp = mi.hbmpItem ? mi.hbmpItem : mi.hbmpUnchecked;
        } else {
            ULONG_PTR d = mi.dwItemData;
            wchar_t g = (wchar_t)(d & 0xFFFF);
            if ((d >> 16) <= 1 && g >= 0xE000 && g <= 0xF8FF) { it.glyph = g; it.tile = (d & kTileFlag) != 0; }
        }
        if (!it.sep) {
            std::wstring raw = buf;
            size_t tab = raw.find(L'\t');
            if (tab != std::wstring::npos) { it.accel = raw.substr(tab + 1); raw.resize(tab); }
            for (size_t k = 0; k < raw.size(); ++k) {
                if (raw[k] == L'&') {
                    if (k + 1 < raw.size() && raw[k + 1] == L'&') { it.text += L'&'; ++k; }
                    else if (k + 1 < raw.size() && !it.mnemonic) it.mnemonic = (wchar_t)towlower(raw[k + 1]);
                } else {
                    it.text += raw[k];
                }
            }
            // a greyed item with no command is a section caption ("Theme", "Files changed in …")
            it.caption = !w.foreign && it.disabled && it.id == 0 && !it.sub;
            if (w.foreign && it.text.empty()) {
                if (!(mi.fType & MFT_OWNERDRAW)) continue;   // a bare bitmap entry: nothing to show
                // an entry that draws itself: ask how big it is
                it.ownerDraw = true;
                MEASUREITEMSTRUCT ms{ODT_MENU, 0, it.id, 0, 0, it.data};
                Handler(WM_MEASUREITEM, 0, (LPARAM)&ms);
                it.odW = ms.itemWidth / g_ms->scale;
                it.odH = ms.itemHeight / g_ms->scale;
                if (it.odW < 8 || it.odH < 8) continue;
            }
        }
        // no doubled, leading or trailing separators
        if (it.sep && (items.empty() || items.back().sep)) continue;
        items.push_back(it);
    }
    while (!items.empty() && items.back().sep) items.pop_back();
    w.items = std::move(items);
}

static void Layout(MWin& w) {
    MState& s = *g_ms;
    bool icons = false, checks = false, subs = false;
    float textW = 0, accelW = 0, odW = 0;
    int tilesInRow = 0, maxTiles = 0;
    for (auto& it : w.items) {
        tilesInRow = it.tile ? tilesInRow + 1 : 0;
        maxTiles = std::max(maxTiles, tilesInRow);
        if (it.sep || it.tile) continue;
        if (it.ownerDraw) { odW = std::max(odW, it.odW); continue; }
        icons |= it.glyph != 0 || ShellIcon(it);
        checks |= it.checked;
        subs |= it.sub != nullptr;
        textW = std::max(textW, MeasureWidth(it.text, it.isDefault ? s.fBold : it.caption ? s.fCaption : s.fText));
        if (!it.accel.empty()) accelW = std::max(accelW, MeasureWidth(it.accel, s.fAccel));
    }
    // keep an icon/check column whenever any item could use it, so text lines up
    for (int i = 0, n = GetMenuItemCount(w.menu); i < n; ++i) {
        UINT st = GetMenuState(w.menu, i, MF_BYPOSITION);
        if (st != (UINT)-1 && (st & MF_CHECKED)) checks = true;
    }
    w.leftCol = (icons || checks) ? 38.0f : 16.0f;
    w.w = w.leftCol + textW + (accelW > 0 ? 36 + accelW : 0) + (subs ? 30 : 0) + 18;
    w.w = std::max({w.w, odW + 10, maxTiles * kTileMinW + 12.0f});
    w.w = std::clamp(w.w, 200.0f, 560.0f);
    float y = kPad;
    for (size_t i = 0; i < w.items.size();) {
        if (w.items[i].tile) {
            // a row of tiles shares the width
            size_t j = i;
            while (j < w.items.size() && w.items[j].tile) ++j;
            float tw = (w.w - 12) / (float)(j - i);
            for (size_t k = i; k < j; ++k) {
                MItem& t = w.items[k];
                t.x = 6 + (k - i) * tw;
                t.w = tw;
                t.y = y;
                t.h = kTileH;
            }
            y += kTileH;
            i = j;
            continue;
        }
        MItem& it = w.items[i++];
        it.x = 0;
        it.w = w.w;
        it.y = y;
        it.h = it.sep ? kSepH : it.caption ? 28.0f : it.ownerDraw ? std::max(kItemH, it.odH) : kItemH;
        y += it.h;
    }
    w.h = y + kPad;
    w.bmps.assign(w.items.size(), nullptr);
    w.bmpTried.assign(w.items.size(), 0);
}

static D2D1_COLOR_F MenuBg() {
    const Theme& t = g_ms->th;
    D2D1_COLOR_F c = t.dark ? Mix(t.bg, t.surface, 0.75f) : Mix(t.bg, Rgb(0xFFFFFF), 0.6f);
    c.a = g_ms->backdrop ? (t.dark ? 0.80f : 0.84f) : 1.0f;
    return c;
}

static void DrawCheck(Canvas& cv, float cx, float cy, D2D1_COLOR_F c, bool radio) {
    if (radio) { cv.Circle(cx, cy, 3.5f, c); return; }
    cv.br->SetColor(c);
    cv.rt->DrawLine(D2D1::Point2F(cx - 5, cy + 0.5f), D2D1::Point2F(cx - 1.5f, cy + 4), cv.br, 1.7f);
    cv.rt->DrawLine(D2D1::Point2F(cx - 1.5f, cy + 4), D2D1::Point2F(cx + 5.5f, cy - 4), cv.br, 1.7f);
}

static void DrawChevron(Canvas& cv, float cx, float cy, D2D1_COLOR_F c) {
    cv.br->SetColor(c);
    cv.rt->DrawLine(D2D1::Point2F(cx - 2, cy - 4.5f), D2D1::Point2F(cx + 2.5f, cy), cv.br, 1.4f);
    cv.rt->DrawLine(D2D1::Point2F(cx + 2.5f, cy), D2D1::Point2F(cx - 2, cy + 4.5f), cv.br, 1.4f);
}

// ---- the shell's icons and self-drawn entries, turned into Direct2D bitmaps
// `clearBlack`: pixels with no alpha and no colour are see-through (GDI drew into a cleared bitmap)
static ID2D1Bitmap* FromPixels(ID2D1RenderTarget* rt, std::vector<uint32_t>& px, int w, int h, bool mayHaveAlpha, bool clearBlack) {
    bool alpha = false;
    if (mayHaveAlpha) for (uint32_t p : px) if (p >> 24) { alpha = true; break; }
    if (!alpha) {
        for (uint32_t& p : px) p = (clearBlack && (p & 0xFFFFFF) == 0) ? 0 : (p | 0xFF000000);
    } else {
        // menu bitmaps are normally premultiplied already; premultiply the ones that aren't
        bool straight = false;
        for (uint32_t p : px) {
            uint32_t a = p >> 24;
            if (((p >> 16) & 0xFF) > a || ((p >> 8) & 0xFF) > a || (p & 0xFF) > a) { straight = true; break; }
        }
        if (straight)
            for (uint32_t& p : px) {
                uint32_t a = p >> 24;
                p = (a << 24) | ((((p >> 16) & 0xFF) * a / 255) << 16) | ((((p >> 8) & 0xFF) * a / 255) << 8) | ((p & 0xFF) * a / 255);
            }
    }
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1Bitmap* b = nullptr;
    if (FAILED(rt->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4, props, &b))) return nullptr;
    return b;
}

static ID2D1Bitmap* FromHbitmap(ID2D1RenderTarget* rt, HBITMAP hb) {
    BITMAP bm{};
    if (!GetObjectW(hb, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) return nullptr;
    int w = bm.bmWidth, h = std::abs(bm.bmHeight);
    if (w > 256 || h > 256) return nullptr;
    std::vector<uint32_t> px((size_t)w * h);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(nullptr);
    int got = GetDIBits(dc, hb, 0, (UINT)h, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (!got) return nullptr;
    return FromPixels(rt, px, w, h, bm.bmBitsPixel == 32, false);
}

// Has the shell draw (WM_DRAWITEM) into a w×h bitmap. `bg`: fill first (opaque), else start see-through.
static ID2D1Bitmap* ShellDraw(ID2D1RenderTarget* rt, HMENU menu, const MItem& it, int w, int h, UINT state, const D2D1_COLOR_F* bg) {
    if (w <= 0 || h <= 0 || w > 2048 || h > 512) return nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC sdc = GetDC(nullptr);
    HDC mdc = CreateCompatibleDC(sdc);
    ReleaseDC(nullptr, sdc);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) { if (dib) DeleteObject(dib); DeleteDC(mdc); return nullptr; }
    HGDIOBJ old = SelectObject(mdc, dib);
    RECT rc{0, 0, w, h};
    auto toRef = [](const D2D1_COLOR_F& c) { return RGB((int)(c.r * 255), (int)(c.g * 255), (int)(c.b * 255)); };
    if (bg) {
        HBRUSH b = CreateSolidBrush(toRef(*bg));
        FillRect(mdc, &rc, b);
        DeleteObject(b);
        SetBkColor(mdc, toRef(*bg));
    } else {
        memset(bits, 0, (size_t)w * h * 4);
    }
    SetTextColor(mdc, toRef(g_ms->th.text));
    HGDIOBJ oldFont = SelectObject(mdc, GetStockObject(DEFAULT_GUI_FONT));
    DRAWITEMSTRUCT dis{};
    dis.CtlType = ODT_MENU;
    dis.itemID = it.id;
    dis.itemAction = ODA_DRAWENTIRE;
    dis.itemState = state;
    dis.hwndItem = (HWND)menu;
    dis.hDC = mdc;
    dis.rcItem = rc;
    dis.itemData = it.data;
    Handler(WM_DRAWITEM, 0, (LPARAM)&dis);
    GdiFlush();
    std::vector<uint32_t> px((uint32_t*)bits, (uint32_t*)bits + (size_t)w * h);
    SelectObject(mdc, oldFont);
    SelectObject(mdc, old);
    DeleteObject(dib);
    DeleteDC(mdc);
    if (bg) { for (uint32_t& p : px) p |= 0xFF000000; return FromPixels(rt, px, w, h, false, false); }
    return FromPixels(rt, px, w, h, true, true);
}

static ID2D1Bitmap* ItemIcon(MWin& w, int i) {
    if (i < 0 || i >= (int)w.bmps.size() || !w.rt) return nullptr;
    if (!w.bmpTried[i]) {
        w.bmpTried[i] = 1;
        const MItem& it = w.items[i];
        if (it.hbmp == HBMMENU_CALLBACK) {
            MEASUREITEMSTRUCT ms{ODT_MENU, 0, it.id, 0, 0, it.data};
            Handler(WM_MEASUREITEM, 0, (LPARAM)&ms);
            int sz = (int)std::lround(16 * g_ms->scale);
            w.bmps[i] = ShellDraw(w.rt, w.menu, it, sz, sz, 0, nullptr);
        } else if (ShellIcon(it)) {
            w.bmps[i] = FromHbitmap(w.rt, it.hbmp);
        }
    }
    return w.bmps[i];
}

static void FreeBitmaps(MWin& w) {
    for (auto*& b : w.bmps) SafeRelease(b);
    std::fill(w.bmpTried.begin(), w.bmpTried.end(), 0);
}

static void PaintMenu(MWin& w) {
    MState& s = *g_ms;
    if (!w.rt) {
        RECT rc;
        GetClientRect(w.hwnd, &rc);
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(w.hwnd, D2D1::SizeU(rc.right, rc.bottom)), &w.rt))) return;
        w.rt->SetDpi((float)s.dpi, (float)s.dpi);
        w.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        w.rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &w.br);
        w.cv.rt = w.rt;
        w.cv.br = w.br;
    }
    const Theme& t = s.th;
    w.rt->BeginDraw();
    w.rt->Clear(MenuBg());
    if (!s.backdrop || !SystemBackdropSupported()) w.cv.StrokeRound(RF(0.5f, 0.5f, w.w - 0.5f, w.h - 0.5f), 8, t.divider, 1);
    float sc = UiAnimScale();
    DWORD now = GetTickCount();
    bool moving = false;
    if (w.hot != w.lastHot) {
        bool plain = w.hot >= 0 && w.lastHot >= 0 && w.hot < (int)w.items.size() && w.lastHot < (int)w.items.size() &&
                     !w.items[w.hot].tile && !w.items[w.lastHot].tile && w.shownH > 0;
        if (plain) { w.glideFromY = w.shownY; w.glideFromH = w.shownH; w.glideAt = now; }
        else w.glideAt = 0;
        w.lastHot = w.hot;
    }
    auto drawItem = [&](int i) {
        const MItem& it = w.items[i];
        if (it.sep) {
            float cy = std::floor(it.y + it.h / 2) + 0.5f;
            w.cv.Fill(RF(10, cy - 0.5f, w.w - 10, cy + 0.5f), t.divider);
            return;
        }
        if (it.caption) {
            w.cv.Text(it.text, s.fCaption, RF(w.leftCol, it.y, w.w - 12, it.y + it.h), Alpha(t.subtext, 0.85f));
            return;
        }
        D2D1_RECT_F row = RF(5, it.y + 1, w.w - 5, it.y + it.h - 1);
        bool hot = i == w.hot && !it.disabled;
        bool open = false;
        for (size_t k = 1; k < s.stack.size(); ++k)
            if (s.stack[k - 1] == &w && s.stack[k]->parentItem == i) open = true;
        if (it.tile) {
            // icon over a short label, like the top row of the Windows 11 menu
            D2D1_RECT_F cell = RF(it.x + 2, it.y + 3, it.x + it.w - 2, it.y + it.h - 3);
            if (hot) {
                w.cv.FillRound(cell, 6, t.dark ? Alpha(Rgb(0xFFFFFF), 0.075f) : Alpha(Rgb(0x000000), 0.055f));
                w.cv.FillRound(RF(cell.left + 14, cell.bottom - 3, cell.right - 14, cell.bottom - 1), 1, t.accent);
            }
            D2D1_COLOR_F tink = it.disabled ? Alpha(t.subtext, 0.45f) : t.text;
            w.cv.Glyph(it.glyph, s.fTileIcon, RF(cell.left, cell.top + 4, cell.right, cell.top + 28), it.disabled ? tink : hot ? t.text : Alpha(t.text, 0.8f));
            w.cv.Text(it.text, s.fTile, RF(cell.left + 2, cell.top + 28, cell.right - 2, cell.bottom - 4), it.disabled ? tink : Alpha(t.text, 0.85f));
            return;
        }
        if (it.ownerDraw) {
            // a shell entry that draws itself: let it, then show the result in the row
            int pw = (int)std::lround((w.w - 10) * s.scale), ph = (int)std::lround(it.h * s.scale);
            D2D1_COLOR_F bg = MenuBg();
            bg.a = 1;
            UINT state = (hot ? ODS_SELECTED : 0) | (it.disabled ? ODS_DISABLED | ODS_GRAYED : 0);
            if (ID2D1Bitmap* b = ShellDraw(w.rt, w.menu, it, pw, ph, state, &bg)) {
                w.rt->DrawBitmap(b, RF(5, it.y, w.w - 5, it.y + it.h));
                b->Release();
            }
            return;
        }
        if (hot || open) {
            D2D1_RECT_F hl = row;
            if (hot && w.glideAt && sc > 0) {
                // the highlight glides over from the row it was on
                float k = (now - w.glideAt) / (110.0f * sc);
                if (k < 1) {
                    float e = MEase(k);
                    float y0 = w.glideFromY + (row.top - w.glideFromY) * e, hh = w.glideFromH + ((row.bottom - row.top) - w.glideFromH) * e;
                    hl = RF(row.left, y0, row.right, y0 + hh);
                    moving = true;
                } else {
                    w.glideAt = 0;
                }
            }
            if (hot) { w.shownY = hl.top; w.shownH = hl.bottom - hl.top; }
            w.cv.FillRound(hl, 5, t.dark ? Alpha(Rgb(0xFFFFFF), 0.075f) : Alpha(Rgb(0x000000), 0.055f));
            // a short accent pill on the left, like Windows 11 lists
            if (hot) w.cv.FillRound(RF(hl.left, hl.top + 9, hl.left + 3, hl.bottom - 9), 1.5f, t.accent);
        }
        D2D1_COLOR_F ink = it.disabled ? Alpha(t.subtext, 0.45f) : t.text;
        float cy = (row.top + row.bottom) / 2;
        float iconX = 8 + (w.leftCol - 8) / 2;
        if (it.checked) DrawCheck(w.cv, iconX + 1, cy, it.disabled ? ink : t.accent, it.radio);
        else if (ID2D1Bitmap* icon = w.foreign ? ItemIcon(w, i) : nullptr)
            w.rt->DrawBitmap(icon, RF(iconX - 8, cy - 8, iconX + 8, cy + 8), it.disabled ? 0.45f : 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        else if (it.glyph) w.cv.Glyph(it.glyph, s.fIcon, RF(iconX - 10, row.top, iconX + 10, row.bottom), it.disabled ? ink : hot ? t.text : Alpha(t.text, 0.75f));
        float right = w.w - 14 - (it.sub ? 18 : 0);
        if (!it.accel.empty()) {
            float aw = MeasureWidth(it.accel, s.fAccel);
            w.cv.Text(it.accel, s.fAccel, RF(right - aw, row.top, right, row.bottom), it.disabled ? Alpha(t.subtext, 0.35f) : Alpha(t.subtext, 0.8f));
            right -= aw + 20;
        }
        w.cv.Text(it.text, it.isDefault ? s.fBold : s.fText, RF(w.leftCol, row.top, right, row.bottom), ink);
        if (it.sub) DrawChevron(w.cv, w.w - 18, cy, it.disabled ? ink : Alpha(t.text, 0.7f));
        };
    // rows unfold one after another when the menu opens (from the animation hub: Menu unfold)
    ID2D1Layer* layer = nullptr;
    D2D1_MATRIX_3X2_F base;
    w.rt->GetTransform(&base);
    int row = 0;
    for (int i = 0; i < (int)w.items.size(); ++i) {
        float k = 1;
        if (w.openedAt && sc > 0) {
            float el = (float)(now - w.openedAt) - std::min(row, 14) * 13.0f * sc;
            k = el <= 0 ? 0 : std::min(1.0f, el / (160.0f * sc));
        }
        if (!w.items[i].sep) ++row;
        if (k >= 1) { drawItem(i); continue; }
        moving = true;
        if (k <= 0) continue;
        float e = MEase(k);
        if (!layer) w.rt->CreateLayer(&layer);
        w.rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -(1 - e) * 7) * base);
        if (layer) w.rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), e), layer);
        drawItem(i);
        if (layer) w.rt->PopLayer();
        w.rt->SetTransform(base);
    }
    SafeRelease(layer);
    if (!moving) w.openedAt = 0;
    if (moving) SetTimer(w.hwnd, kAnimTimer, 10, nullptr);
    if (w.rt->EndDraw() == D2DERR_RECREATE_TARGET) { FreeBitmaps(w); SafeRelease(w.br); SafeRelease(w.rt); InvalidateRect(w.hwnd, nullptr, FALSE); }
}

static int Level(HWND hwnd) {
    if (!g_ms) return -1;
    for (int i = 0; i < (int)g_ms->stack.size(); ++i) if (g_ms->stack[i]->hwnd == hwnd) return i;
    return -1;
}
static bool IsOurs(HWND h) {
    if (!g_ms || !h) return false;
    for (auto* w : g_ms->stack) if (w->hwnd == h) return true;
    return false;
}

static int ItemAt(const MWin& w, float x, float y) {
    for (int i = 0; i < (int)w.items.size(); ++i) {
        const MItem& it = w.items[i];
        if (y < it.y || y >= it.y + it.h) continue;
        if (it.tile && (x < it.x || x >= it.x + it.w)) continue;
        return it.Selectable() || it.sub ? i : -1;
    }
    return -1;
}

static void Repaint(MWin* w) { if (w && w->hwnd) InvalidateRect(w->hwnd, nullptr, FALSE); }

static void FreeWin(MWin* w) {
    FreeBitmaps(*w);
    SafeRelease(w->br);
    SafeRelease(w->rt);
    DestroyWindow(w->hwnd);
    delete w;
}

static void CloseFrom(int level) {
    MState& s = *g_ms;
    while ((int)s.stack.size() > std::max(1, level)) {
        MWin* w = s.stack.back();
        s.stack.pop_back();
        FreeWin(w);
    }
    for (auto* w : s.stack) Repaint(w);
}

static MWin* CreateMenuWin(HMENU menu, int x, int y, bool alignRight, bool alignBottom, bool center, const RECT* avoid, const RECT* parentRc,
                           bool parentForeign = false, UINT posInParent = 0) {
    MState& s = *g_ms;
    auto* w = new MWin;
    w->menu = menu;
    w->foreign = parentForeign || IsForeignMenu(menu);
    // shell submenus ("Send to", "Open with", …) fill themselves in as they open
    if (w->foreign) Handler(WM_INITMENUPOPUP, (WPARAM)menu, MAKELPARAM(posInParent, FALSE));
    ReadItems(*w);
    if (w->items.empty()) { delete w; return nullptr; }
    Layout(*w);
    int pw = (int)std::ceil(w->w * s.scale), ph = (int)std::ceil(w->h * s.scale);
    POINT anchor{x, y};
    HMONITOR mon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    RECT wa = mi.rcWork;
    int px = x, py = y;
    if (parentRc) {
        // submenu: to the right of the parent, or to the left if there's no room
        px = parentRc->right - (int)(4 * s.scale);
        if (px + pw > wa.right) px = parentRc->left - pw + (int)(4 * s.scale);
        if (py + ph > wa.bottom) py = std::max((int)wa.top, (int)wa.bottom - ph);
    } else {
        if (alignRight) px -= pw;
        else if (center) px -= pw / 2;
        if (alignBottom) py -= ph;
        if (px + pw > wa.right) px = wa.right - pw;
        if (px < wa.left) px = wa.left;
        if (py + ph > wa.bottom) {
            // flip above the point (or above the button it dropped from)
            int above = (avoid ? avoid->top : y) - ph;
            py = above >= wa.top ? above : std::max((int)wa.top, (int)wa.bottom - ph);
        }
        if (py < wa.top) py = wa.top;
    }
    w->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kMenuClass, L"", WS_POPUP, px, py, pw, ph, s.owner, nullptr,
                              GetModuleHandleW(nullptr), w);
    if (!w->hwnd) { delete w; return nullptr; }
    // rounded corners + border; acrylic behind on Windows 11
    ApplyWindowTheme(w->hwnd, s.th, true);
    if (s.backdrop) {
        int type = 3;   // DWMSBT_TRANSIENTWINDOW (acrylic)
        DwmSetWindowAttribute(w->hwnd, 38, &type, sizeof(type));
        MARGINS m{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(w->hwnd, &m);
    }
    w->openedAt = GetTickCount();
    ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
    s.stack.push_back(w);
    return w;
}

static int FirstSelectable(const MWin& w, int from, int dir) {
    int n = (int)w.items.size();
    for (int k = 0; k < n; ++k) {
        int i = ((from + dir * k) % n + n) % n;
        if (w.items[i].Selectable()) return i;
    }
    return -1;
}

static void OpenSub(int level, int item, bool keyboard) {
    MState& s = *g_ms;
    if (level < 0 || level >= (int)s.stack.size()) return;
    MWin* parent = s.stack[level];
    if (item < 0 || item >= (int)parent->items.size() || !parent->items[item].sub || parent->items[item].disabled) return;
    if ((int)s.stack.size() > level + 1 && s.stack[level + 1]->parentItem == item) {
        if (keyboard) { MWin* c = s.stack[level + 1]; c->hot = FirstSelectable(*c, 0, 1); Repaint(c); }
        return;
    }
    CloseFrom(level + 1);
    RECT prc;
    GetWindowRect(parent->hwnd, &prc);
    int y = prc.top + (int)((parent->items[item].y - kPad) * s.scale);
    MWin* c = CreateMenuWin(parent->items[item].sub, prc.right, y, false, false, false, nullptr, &prc, parent->foreign, parent->items[item].pos);
    if (!c) return;
    c->parentItem = item;
    if (keyboard) c->hot = FirstSelectable(*c, 0, 1);
    Repaint(parent);
    Repaint(c);
}

static void Choose(UINT id) {
    g_ms->result = id;
    g_ms->done = true;
}

static void Activate(int level, int item, bool keyboard) {
    MState& s = *g_ms;
    if (level < 0 || level >= (int)s.stack.size()) return;
    MWin* w = s.stack[level];
    if (item < 0 || item >= (int)w->items.size()) return;
    const MItem& it = w->items[item];
    if (it.disabled || it.sep || it.caption) return;
    if (it.sub) { OpenSub(level, item, keyboard); return; }
    Choose(it.id);
}

static LRESULT CALLBACK MenuProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* w = reinterpret_cast<MWin*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!w || !g_ms) return DefWindowProcW(hwnd, msg, wp, lp);
    MState& s = *g_ms;
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            PaintMenu(*w);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEMOVE: {
            int i = ItemAt(*w, GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
            if (i >= 0 && w->items[i].disabled) i = -1;
            int level = Level(hwnd);
            if (i != w->hot) {
                w->hot = i;
                Repaint(w);
                // the menus above keep their opening item highlighted
                for (int k = 0; k < level; ++k) { s.stack[k]->hot = s.stack[k + 1]->parentItem; Repaint(s.stack[k]); }
                SetTimer(hwnd, kSubTimer, 230, nullptr);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE: {
            int level = Level(hwnd);
            bool childOpen = level + 1 < (int)s.stack.size();
            if (!childOpen) { w->hot = -1; Repaint(w); }
            return 0;
        }
        case WM_TIMER:
            if (wp == kAnimTimer) { KillTimer(hwnd, kAnimTimer); InvalidateRect(hwnd, nullptr, FALSE); return 0; }
            if (wp == kSubTimer) {
                KillTimer(hwnd, kSubTimer);
                int level = Level(hwnd);
                if (level < 0) return 0;
                if (w->hot >= 0 && w->items[w->hot].sub) OpenSub(level, w->hot, false);
                else if (w->hot >= 0) CloseFrom(level + 1);   // moved to a plain item: close the submenu
            }
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: {
            int level = Level(hwnd);
            int i = ItemAt(*w, GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
            if (i >= 0 && w->items[i].sub) OpenSub(level, i, false);
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            // ignore the release of the click that opened the menu
            POINT pt;
            GetCursorPos(&pt);
            if (GetTickCount() - s.openedAt < 250 && std::abs(pt.x - s.openPt.x) < 4 && std::abs(pt.y - s.openPt.y) < 4) return 0;
            int level = Level(hwnd);
            int i = ItemAt(*w, GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
            if (i >= 0) Activate(level, i, false);
            return 0;
        }
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void HandleKey(WPARAM vk) {
    MState& s = *g_ms;
    int level = (int)s.stack.size() - 1;
    MWin* w = s.stack[level];
    // keyboard goes to the deepest menu that has a highlighted item (or the deepest one)
    switch (vk) {
        case VK_ESCAPE:
            if (level > 0) { CloseFrom(level); s.stack[level - 1]->hot = w->parentItem; Repaint(s.stack[level - 1]); }
            else { s.result = 0; s.done = true; }
            return;
        case VK_LEFT:
            // along a row of tiles first
            if (w->hot > 0 && w->items[w->hot].tile && w->items[w->hot - 1].tile) {
                int k = w->hot - 1;
                while (k > 0 && w->items[k - 1].tile && !w->items[k].Selectable()) --k;
                if (w->items[k].Selectable()) { w->hot = k; Repaint(w); }
                return;
            }
            if (level > 0) { CloseFrom(level); Repaint(s.stack[level - 1]); }
            return;
        case VK_RIGHT:
            if (w->hot >= 0 && w->items[w->hot].tile) {
                int k = w->hot + 1;
                while (k < (int)w->items.size() && w->items[k].tile && !w->items[k].Selectable()) ++k;
                if (k < (int)w->items.size() && w->items[k].tile) { w->hot = k; Repaint(w); }
                return;
            }
            if (w->hot >= 0 && w->items[w->hot].sub) OpenSub(level, w->hot, true);
            return;
        case VK_UP: {
            int from = w->hot < 0 ? (int)w->items.size() - 1 : w->hot - 1;
            // a row of tiles counts as one line
            if (w->hot >= 0 && w->items[w->hot].tile) { from = w->hot; while (from > 0 && w->items[from - 1].tile) --from; --from; }
            int i = FirstSelectable(*w, from, -1);
            if (i >= 0 && w->items[i].tile) while (i > 0 && w->items[i - 1].tile && w->items[i - 1].Selectable()) --i;
            w->hot = i;
            Repaint(w);
            return;
        }
        case VK_DOWN: {
            int from = w->hot < 0 ? 0 : w->hot + 1;
            if (w->hot >= 0 && w->items[w->hot].tile) { from = w->hot; while (from < (int)w->items.size() && w->items[from].tile) ++from; }
            w->hot = FirstSelectable(*w, from, 1);
            Repaint(w);
            return;
        }
        case VK_HOME: w->hot = FirstSelectable(*w, 0, 1); Repaint(w); return;
        case VK_END: w->hot = FirstSelectable(*w, (int)w->items.size() - 1, -1); Repaint(w); return;
        case VK_RETURN:
        case VK_SPACE:
            if (w->hot >= 0) Activate(level, w->hot, true);
            return;
        case VK_MENU:
        case VK_F10:
            s.result = 0;
            s.done = true;
            return;
    }
}

static void HandleChar(WPARAM ch) {
    MState& s = *g_ms;
    int level = (int)s.stack.size() - 1;
    MWin* w = s.stack[level];
    wchar_t c = (wchar_t)towlower((wchar_t)ch);
    for (int i = 0; i < (int)w->items.size(); ++i) {
        const MItem& it = w->items[i];
        wchar_t m = it.mnemonic ? it.mnemonic : (it.text.empty() ? 0 : (wchar_t)towlower(it.text[0]));
        if (it.Selectable() && m == c) { w->hot = i; Repaint(w); Activate(level, i, true); return; }
    }
}

UINT ThemedMenu(HMENU menu, UINT flags, int x, int y, HWND owner, const RECT* avoid, const MenuHost* host) {
    if (!menu || g_ms) return 0;   // (no menus inside menus)
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kMenuClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    MState s;
    g_ms = &s;
    s.host = host;
    s.owner = owner ? GetAncestor(owner, GA_ROOT) : nullptr;
    s.th = BuildTheme(g_config);
    s.dpi = s.owner ? GetDpiForWindow(s.owner) : GetDpiForSystem();
    s.scale = s.dpi / 96.0f;
    s.backdrop = SystemBackdropSupported() && g_config.backdrop != L"solid";
    std::wstring fam = g_config.fontFamily.empty() ? UiFont() : g_config.fontFamily;
    float k = std::max(0.85f, g_config.fontSize / 13.0f);
    s.fText = Format(fam.c_str(), 13.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    s.fBold = Format(fam.c_str(), 13.5f * k, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    s.fAccel = Format(fam.c_str(), 12 * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    s.fCaption = Format(fam.c_str(), 12 * k, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    s.fIcon = Format(IconFont(), 15, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    s.fTileIcon = Format(IconFont(), 17, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    s.fTile = Format(fam.c_str(), 11.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    for (auto* f : {s.fText, s.fBold, s.fAccel, s.fCaption, s.fIcon, s.fTileIcon, s.fTile})
        if (f) f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    s.openedAt = GetTickCount();
    GetCursorPos(&s.openPt);

    MWin* root = CreateMenuWin(menu, x, y, (flags & TPM_RIGHTALIGN) != 0, (flags & TPM_BOTTOMALIGN) != 0, (flags & TPM_CENTERALIGN) != 0, avoid, nullptr);
    if (root) {
        while (!s.done) {
            MSG msg;
            if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                // another app came to the front: close, like a normal menu
                HWND fg = GetForegroundWindow();
                if (fg != s.owner && !IsOurs(fg)) { s.result = 0; break; }
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
                continue;
            }
            if (msg.message == WM_QUIT) { PostQuitMessage((int)msg.wParam); s.result = 0; break; }
            bool ours = IsOurs(msg.hwnd);
            switch (msg.message) {
                case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
                case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK:
                case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN: case WM_NCMBUTTONDOWN:
                    if (!ours) { s.result = 0; s.done = true; continue; }   // a click elsewhere closes the menu (and is used up)
                    break;
                case WM_MOUSEMOVE: case WM_NCMOUSEMOVE: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
                case WM_LBUTTONUP: case WM_RBUTTONUP:
                    if (!ours) continue;   // the window underneath doesn't react while the menu is open
                    break;
                case WM_KEYDOWN: case WM_SYSKEYDOWN: HandleKey(msg.wParam); continue;
                case WM_CHAR: case WM_SYSCHAR: HandleChar(msg.wParam); continue;
                case WM_KEYUP: case WM_SYSKEYUP: continue;
                case WM_CANCELMODE: s.result = 0; s.done = true; continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    UINT result = s.result;
    while (!s.stack.empty()) {
        MWin* w = s.stack.back();
        s.stack.pop_back();
        FreeWin(w);
    }
    for (auto* f : {s.fText, s.fBold, s.fAccel, s.fCaption, s.fIcon, s.fTileIcon, s.fTile}) if (f) f->Release();
    g_ms = nullptr;
    // the window underneath should notice where the mouse is now
    if (s.owner) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(s.owner, &pt);
        PostMessageW(s.owner, WM_MOUSEMOVE, 0, MAKELPARAM(pt.x, pt.y));
    }
    return result;
}
