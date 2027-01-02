// Strata - main window: title bar with tabs, toolbar, breadcrumb, sidebar, file list, status bar
#include "window.h"
#include "config.h"
#include "gfx.h"
#include "fs.h"
#include "shell.h"
#include "textinput.h"
#include "search.h"
#include "tags.h"
#include "queue.h"
#include "sizes.h"
#include "dragdrop.h"
#include "autoupdate.h"
#include "preview.h"
#include "settings.h"
#include "system.h"
#include "index.h"
#include "query.h"
#include "batch.h"
#include "dialogs.h"
#include "menu.h"
#include "visits.h"
#include "storage.h"
#include "imagetools.h"
#include "versions.h"
#include "treemap.h"
#include "compare.h"
#include "dupes.h"
#include "actions.h"
#include <mmsystem.h>
#include <unordered_map>
#include <climits>
#include <list>
#include <uxtheme.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <dbt.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <ctime>

using namespace gfx;

// ============================================================ state
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct ColGeom { int col; float left, right; };
}  // namespace
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
enum ViewMode { ViewList = 0, ViewGrid = 1, ViewSpace = 2, ViewPhotos = 3 };
}  // namespace

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Pane {
    int id = 0;                              // pane id (unique across tabs)
    std::wstring path;                       // "" = This PC
    std::vector<std::wstring> back, fwd;
    std::vector<Item> items;
    std::vector<std::wstring> types;
    std::vector<int> view;                   // indices into items, filtered + sorted
    std::vector<uint8_t> sel;                // per item
    int focus = -1;                          // view position
    int anchor = -1;
    float scroll = 0, scrollTarget = 0;
    bool loading = false, loaded = false;
    bool sizesStale = false;                 // folder sizes changed while this pane was off screen (it sorts by them)
    DWORD error = 0;
    double ms = 0;
    DWORD loadedAt = 0;
    TextInput filter;
    uint64_t gen = 0;
    // restore after a reload / navigation
    std::set<std::wstring> restoreSel;
    std::wstring restoreFocus;
    bool restoreScroll = false;
    std::wstring selectAfterLoad;            // select (and optionally rename) this name once listed
    bool renameAfterLoad = false;
    // search (This PC: every drive; a folder: it and its subfolders)
    bool searchActive = false, searchRunning = false, searchEverything = false, searchCapped = false, searchIndex = false;
    std::wstring searchQuery;
    uint64_t searchTotal = 0;
    size_t searchScanned = 0;
    std::wstring tagFilter;                  // showing every item with this tag (virtual view)
    std::wstring archive;                    // set when browsing inside an archive (read-only)
    int viewMode = ViewList;
    int sortColumn = ColName;
    bool sortDescending = false;
    uint64_t maxSize = 0;                    // biggest item (for size bars)
    // focus filter (Ctrl+Shift+F): show only PDFs / images / changed this week … (kept while browsing)
    std::wstring focusFilter, focusLabel;
    // version stacks: Plans_rev1/rev2/rev3 shown as one row (per item: >1 head with N versions, -1 hidden/child, 0 none)
    std::vector<int> stackCount;
    std::unordered_map<int, std::vector<int>> stackMembers;   // head item -> versions (newest first, head included)
    std::unordered_map<int, std::wstring> stackKeys;          // head item -> group key
    std::set<std::wstring> openStacks;                        // expanded groups
    std::wstring changedLabel;               // "What changed" results: "since my last visit" …
    // compare (dual pane): each item's Item::cmp says how it differs from the other pane
    bool comparing = false;
    // duplicate finder results (shown like search results; Item::group is the duplicate set)
    bool dupes = false;
    std::wstring dupesPhase;
    uint64_t dupesHashed = 0, dupesHashTotal = 0, dupesWasted = 0;
    size_t dupesGroups = 0;
    bool spaceSticky = false;                // Space view follows you into subfolders
    std::vector<D2D1_RECT_F> spaceRects;     // Space view tiles, per view position
    DWORD shownAt = 0;                       // when a newly opened folder appeared (fade-in, rows slide in one after another)
    DWORD loadStart = 0;                     // when the current listing was asked for (a slow folder shows placeholder rows)
    int stackAnimHead = -1;                  // version stack just opened: its older versions slide out from under it
    DWORD stackAnimAt = 0;
    // geometry from the last paint (DIPs)
    D2D1_RECT_F rcPane{}, rcList{}, rcHeader{};
    std::vector<ColGeom> cols;
    float rowRight = 1e9f;
    int gridCols = 1;
    float tileW = 120, tileH = 140;
    // photo view: rows of square tiles under month headings (the view is in date-taken order, newest first)
    struct PhotoRow { int first = 0, count = 0; bool header = false; std::wstring label; float y = 0, h = 0; };
    std::vector<PhotoRow> photoRows;
    std::vector<int> photoRowOf;             // view position -> its row
    std::vector<uint64_t> photoDate;         // per item: when it was taken (or last changed), FILETIME
    uint64_t photoKey = 0;                   // what the rows were laid out for
    float photoH = 0;                        // height of all rows
};
}  // namespace

constexpr int kMaxPanes = 4;                 // split screen: up to four folder panes in one window
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Tab {
    int id = 0;
    Pane pane[kMaxPanes];                    // slots 0..n-1 are on screen (n = panes in the split layout)
    int active = 0;                          // which pane has focus
    bool locked = false;                     // stays on its folders: navigating opens a new tab
    uint32_t color = 0;                      // tab color (0 = none)
    DWORD born = 0;                          // for the open animation
    bool compare = false;                    // compare the two panes' folders
    uint64_t cmpGen = 0;
};
}  // namespace

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
enum class Focus { List, Search, Path, Rename, Jump, Palette };
}  // namespace

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
enum ZoneKind {
    ZNone, ZTab, ZTabClose, ZNewTab, ZCapMin, ZCapMax, ZCapClose, ZBack, ZFwd, ZUp, ZRefresh, ZPathBox, ZCrumb, ZCrumbArrow,
    ZCrumbOverflow, ZSearch, ZSearchClear, ZMenu, ZSideThisPC, ZSidePin, ZSideDrive, ZSideSplitter, ZHeader, ZHeaderDiv,
    ZList, ZScrollbar, ZPaneSplitter, ZPreviewSplitter, ZViewSwitch, ZUpdatePill, ZQueueStatus, ZQueueJobPause, ZQueueJobCancel,
    ZQueueClear, ZQueueClose, ZPreviewButton, ZSideTag, ZSideSaved, ZSideRecent, ZSideSection, ZPreviewToggle,
    ZCmd, ZSideEject, ZStack, ZFocusChip, ZFocusClear, ZJumpItem, ZQlPrev, ZQlNext, ZQlClose, ZQlOpen, ZOverlay, ZToast, ZToastAction, ZToastClose,
    ZPaneSplitterH, ZPaneCaption, ZPaneClose, ZPalItem, ZTourNext, ZTourBack, ZTourSkip, ZSideNet, ZPhotoSize
};
}  // namespace
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Zone { ZoneKind kind; int idx; D2D1_RECT_F rc; int pane = -1; };
}  // namespace

static HWND g_hwnd;
static UINT g_dpi = 96;
static float g_scale = 1.0f;
static Theme g_theme;
static ID2D1HwndRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_br;
static Canvas g_cv;
static IDWriteTextFormat *g_fUi, *g_fUiSemi, *g_fSmall, *g_fSmallRight, *g_fRight, *g_fHeader, *g_fIcon, *g_fIconSmall,
    *g_fIconBig, *g_fInput, *g_fTitle, *g_fSection, *g_fEmpty, *g_fCenter;

static std::vector<Tab> g_tabs;
static int g_active = 0;
static int g_nextTabId = 1;
static uint64_t g_nextGen = 1;
static std::vector<SessionTab> g_closedTabs;
static std::vector<DriveInfo> g_drives;
static std::vector<NetPlace> g_net;        // network drives and locations (sidebar)
static std::set<std::wstring> g_netConnecting;   // mapped drives being connected again
static std::map<std::wstring, bool> g_netOpenInNewTab;
static void OpenNetPlace(int idx, bool newTab);
static std::map<std::wstring, std::wstring> g_driveNames;   // "C:\" -> "Local Disk (C:)"

static std::vector<Zone> g_zones;
static ZoneKind g_hotKind = ZNone;
static int g_hotIdx = -1;
static int g_hotRow = -1;
static bool g_tracking = false;
static Focus g_focus = Focus::List;
static TextInput g_pathInput;
static TextInput g_renameInput;
static int g_renameItem = -1;                // item index in the active tab
static bool g_caretTimer = false;

// mouse drags
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
enum class Drag { None, SidePress, Tab, Splitter, Column, Scrollbar, Marquee, InputSelect, ListPress, PaneSplit, PreviewSplit };
}  // namespace
static Drag g_drag = Drag::None;
static int g_dragIdx = -1;
static float g_dragStartX = 0, g_dragStartY = 0, g_dragOrig = 0;
static bool g_dragMoved = false;
static D2D1_POINT_2F g_marqueeA{}, g_marqueeB{};   // content coordinates (y includes scroll)
static std::vector<uint8_t> g_marqueeBase;
static TextInput* g_dragInput = nullptr;
static D2D1_RECT_F g_dragInputBox{};
static int g_pressRow = -1;
static ZoneKind g_pressKind = ZNone;   // zone a button press started on
static int g_dragPrevTabId = 0;        // the tab that was in front before a tab press (shown while splitting)
// dragging a tab onto the panes: drop it on an edge to split there, in the middle to open it in that pane
namespace {
struct SplitDrop {
    bool on = false;
    int slot = -1;                     // pane under the cursor
    int edge = -1;                     // 0 left, 1 right, 2 top, 3 bottom, 4 middle (open here)
    D2D1_RECT_F hl{};                  // highlighted area
};
}  // namespace
static SplitDrop g_splitDrop;

// type-ahead
static std::wstring g_typeBuf;
static DWORD g_typeTime = 0;

// transient status message
static std::wstring g_statusMsg;

// sidebar scroll
static float g_sideScroll = 0, g_sideContentH = 0;

// layout rects (DIPs), recomputed each paint
static D2D1_RECT_F g_rcSidebar, g_rcPathBox, g_rcSearchBox, g_rcRenameBox;
// the active pane's geometry
#define g_rcList (T().rcList)
#define g_rcHeader (T().rcHeader)
#define g_cols (T().cols)
#define g_rowRight (T().rowRight)
static float g_W = 0, g_H = 0;

// timers
constexpr UINT_PTR TIMER_SCROLL = 1, TIMER_CARET = 2, TIMER_REFRESH = 3, TIMER_STATUS = 4, TIMER_DRIVES = 5,
                   TIMER_MARQUEE = 6, TIMER_SEARCH = 7, TIMER_REFRESH1 = 8,
                   TIMER_PREVIEW = 11, TIMER_QUEUECLOSE = 13;

// metrics (DIPs)
constexpr float kTitleH = 40, kToolH = 48, kStatusH = 28, kHeaderH = 32, kCapW = 46, kSplitW = 6, kResize = 6, kCmdH = 42;
static float CmdBarH() { return g_config.showCommandBar ? kCmdH : 0.0f; }
static float ChromeTop() { return kTitleH + kToolH + CmdBarH(); }   // where the sidebar and panes start
static float RowH() {
    float base = g_config.density == L"compact" ? 26.0f : 32.0f;
    return base + std::max(0.0f, (g_config.fontSize - 13.0f) * 2.0f);
}

static Tab& TB() { return g_tabs[g_active]; }
static Pane& T() { return g_tabs[g_active].pane[g_tabs[g_active].active]; }

// ============================================================ split screen layout
// The window can show up to four folder panes: side by side, stacked, or mixed (a 2 x 2 grid, one big pane
// with two stacked beside it …). The layout is window-wide, like dual pane always was: every tab fills the
// same panes with its own folders. It's a two-level split: "groups" run along the main direction (columns,
// or rows when `rows` is set) and each group holds one or two panes split the other way. Slots 0..n-1 of
// every tab are the panes on screen; slots 0 and 1 are the two that Compare looks at.
namespace {
struct SplitGroup {
    float size = 1;                  // share of the main direction
    std::vector<int> slots;          // pane slots in this group
    std::vector<float> sizes;        // their shares of the group
};
struct SplitLayout {
    bool rows = false;               // groups are stacked rows (otherwise side-by-side columns)
    std::vector<SplitGroup> groups;
};
}  // namespace
static SplitLayout g_split;

static int SplitCount(const SplitLayout& L) {
    int n = 0;
    for (auto& g : L.groups) n += (int)g.slots.size();
    return n;
}
static SplitLayout SplitMake(bool rows, std::initializer_list<std::initializer_list<int>> groups) {
    SplitLayout L;
    L.rows = rows;
    for (auto& g : groups) {
        SplitGroup sg;
        sg.size = 1.0f / groups.size();
        for (int s : g) { sg.slots.push_back(s); sg.sizes.push_back(1.0f / g.size()); }
        L.groups.push_back(sg);
    }
    return L;
}
// Tidy up: no empty groups, shares that add up to 1, and a lone group of several panes turned the other way
static void SplitNormalize(SplitLayout& L) {
    L.groups.erase(std::remove_if(L.groups.begin(), L.groups.end(), [](const SplitGroup& g) { return g.slots.empty(); }), L.groups.end());
    if (L.groups.size() == 1 && L.groups[0].slots.size() > 1) {
        SplitGroup one = L.groups[0];
        L.rows = !L.rows;
        L.groups.clear();
        for (size_t i = 0; i < one.slots.size(); ++i) L.groups.push_back({one.sizes[i], {one.slots[i]}, {1.0f}});
    }
    float total = 0;
    for (auto& g : L.groups) total += std::max(0.02f, g.size);
    for (auto& g : L.groups) {
        g.size = std::max(0.02f, g.size) / total;
        g.sizes.resize(g.slots.size(), 1.0f);
        float t2 = 0;
        for (float& f : g.sizes) t2 += std::max(0.02f, f);
        for (float& f : g.sizes) f = std::max(0.02f, f) / t2;
    }
}
// "c;0.5:0,1;0.5:1,1" = columns; a group is "share:slot,share/slot,share"
static std::wstring SplitFormat(const SplitLayout& L) {
    std::wstring s = L.rows ? L"r" : L"c";
    wchar_t buf[32];
    for (auto& g : L.groups) {
        swprintf(buf, 32, L";%.4g:", g.size);
        s += buf;
        for (size_t i = 0; i < g.slots.size(); ++i) {
            swprintf(buf, 32, L"%ls%d,%.4g", i ? L"/" : L"", g.slots[i], g.sizes[i]);
            s += buf;
        }
    }
    return s;
}
static bool SplitParse(const std::wstring& s, SplitLayout& out) {
    if (s.size() < 2 || (s[0] != L'c' && s[0] != L'r')) return false;
    SplitLayout L;
    L.rows = s[0] == L'r';
    std::vector<int> seen;
    size_t a = 2;
    while (a <= s.size()) {
        size_t b = s.find(L';', a);
        if (b == std::wstring::npos) b = s.size();
        std::wstring part = s.substr(a, b - a);
        size_t colon = part.find(L':');
        if (colon == std::wstring::npos) return false;
        SplitGroup g;
        g.size = (float)_wtof(part.substr(0, colon).c_str());
        std::wstring rest = part.substr(colon + 1);
        size_t c = 0;
        while (c <= rest.size()) {
            size_t d = rest.find(L'/', c);
            if (d == std::wstring::npos) d = rest.size();
            std::wstring pane = rest.substr(c, d - c);
            size_t comma = pane.find(L',');
            if (comma == std::wstring::npos) return false;
            int slot = _wtoi(pane.substr(0, comma).c_str());
            if (slot < 0 || slot >= kMaxPanes || std::find(seen.begin(), seen.end(), slot) != seen.end()) return false;
            seen.push_back(slot);
            g.slots.push_back(slot);
            g.sizes.push_back((float)_wtof(pane.substr(comma + 1).c_str()));
            c = d + 1;
        }
        if (g.slots.empty()) return false;
        L.groups.push_back(g);
        a = b + 1;
    }
    // slots must be exactly 0..n-1
    std::sort(seen.begin(), seen.end());
    for (int i = 0; i < (int)seen.size(); ++i) if (seen[i] != i) return false;
    if (seen.size() < 2) return false;
    SplitNormalize(L);
    out = L;
    return true;
}
static SplitLayout SplitDefault() {
    SplitLayout L = SplitMake(false, {{0}, {1}});
    L.groups[0].size = std::clamp(g_config.paneRatio, 0.2f, 0.8f);
    L.groups[1].size = 1 - L.groups[0].size;
    return L;
}
static void SplitLoad() { if (!SplitParse(g_config.split, g_split)) g_split = SplitDefault(); }
static void SplitStore() { g_config.split = SplitFormat(g_split); }
// More than one pane on screen
static bool DualMode() { return g_config.layout == L"dual" && SplitCount(g_split) > 1; }
static int PaneCount() { return DualMode() ? SplitCount(g_split) : 1; }
// The pane slots on screen, in reading order (left to right, then top to bottom)
static std::vector<int> VisibleSlots() {
    if (g_tabs.empty()) return {0};
    if (!DualMode()) return {TB().active};
    std::vector<std::pair<std::pair<int, int>, int>> keyed;   // ((row, column), slot)
    if (!g_split.rows) {
        // columns: a pane's row is 0 (top) or 1 (bottom half of its column)
        for (int c = 0; c < (int)g_split.groups.size(); ++c)
            for (int r = 0; r < (int)g_split.groups[c].slots.size(); ++r) keyed.push_back({{r, c}, g_split.groups[c].slots[r]});
    } else {
        for (int r = 0; r < (int)g_split.groups.size(); ++r)
            for (int c = 0; c < (int)g_split.groups[r].slots.size(); ++c) keyed.push_back({{r, c}, g_split.groups[r].slots[c]});
    }
    std::sort(keyed.begin(), keyed.end());
    std::vector<int> out;
    for (auto& k : keyed) out.push_back(k.second);
    return out;
}
static bool SlotVisible(int slot) {
    for (int s : VisibleSlots()) if (s == slot) return true;
    return false;
}
// The next / previous pane on screen from the active one
static int NeighborSlot(int dir) {
    auto v = VisibleSlots();
    int a = TB().active;
    auto it = std::find(v.begin(), v.end(), a);
    int i = it == v.end() ? 0 : (int)(it - v.begin());
    return v[((i + dir) % (int)v.size() + (int)v.size()) % (int)v.size()];
}
// F5 / F6 / "other pane": the next pane on screen
static Pane& OtherPane() { return TB().pane[NeighborSlot(1)]; }
// The This PC page lists drives (unless it's showing search results)
static bool DriveView(const Pane& t) { return t.path.empty() && !t.searchActive; }
// A pane that shows a real folder (not This PC, search results, a tag or the inside of an archive)
static bool PlainFolder(const Pane& t) {
    return !t.path.empty() && !t.searchActive && t.tagFilter.empty() && t.archive.empty() && ArchiveOf(t.path).empty();
}
// Both panes show folders that can be compared
static bool CompareReady(const Tab& tb) {
    const Pane& a = tb.pane[0];
    const Pane& b = tb.pane[1];
    return PlainFolder(a) && PlainFolder(b) && a.loaded && b.loaded && !a.error && !b.error && _wcsicmp(a.path.c_str(), b.path.c_str()) != 0;
}
static float Px2Dip(int v) { return v / g_scale; }
static void Redraw() { if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE); }

// ============================================================ animation
// Small eased transitions (panels, tabs, the active pane, overlays, newly opened folders).
// Settings > Layout > Animations: none / fast / smooth; Windows' "Animation effects" off turns them off too.
constexpr UINT_PTR TIMER_TRIM = 43;   // 3 s after the last frame: give back the text kept between frames
static bool g_drivesStale = false;   // the drive list's minute refresh was skipped while hidden
constexpr UINT_PTR TIMER_ANIM = 14;
static DWORD g_animUntil = 0;
static float AnimScale() {
    if (g_config.animation == L"none") return 0;
    static DWORD checked = 0;
    static BOOL sys = TRUE;
    if (!checked || GetTickCount() - checked > 5000) { SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &sys, 0); checked = GetTickCount(); }
    if (!sys) return 0;
    return g_config.animation == L"fast" ? 0.6f : 1.0f;
}
static float Ease(float t) { t = std::clamp(t, 0.0f, 1.0f); float u = 1 - t; return 1 - u * u * u; }
// Ease out with a small overshoot, like a spring settling (the hub's springy panes and dialogs)
static float EaseSpring(float t) { t = std::clamp(t, 0.0f, 1.0f); const float c1 = 1.05f, c3 = c1 + 1; float u = t - 1; return 1 + c3 * u * u * u + c1 * u * u; }
float UiAnimScale() { return AnimScale(); }   // the themed menus use the same setting
static void AnimKick(float ms) {
    if (ms <= 0 || !g_hwnd) return;
    DWORD until = GetTickCount() + (DWORD)ms + 20;
    if ((int)(until - g_animUntil) > 0) {
        g_animUntil = until;
        SetTimer(g_hwnd, TIMER_ANIM, 10, nullptr);
    }
}
namespace {
struct Anim {
    float from = 0, to = 0, dur = 0;
    DWORD start = 0;
    bool init = false;
    bool spring = false;                     // settle with a small overshoot
    float Value() const {
        if (dur <= 0) return to;
        float k = (GetTickCount() - start) / dur;
        return k >= 1 ? to : from + (to - from) * (spring ? EaseSpring(k) : Ease(k));
    }
    bool Moving() const { return dur > 0 && (GetTickCount() - start) < dur; }
    void Target(float v, float ms) {
        if (!init) { from = to = v; init = true; dur = 0; return; }
        if (v == to) return;
        from = Value();
        to = v;
        start = GetTickCount();
        dur = ms * AnimScale();
        AnimKick(dur);
    }
    void Jump(float v) { from = to = v; dur = 0; init = true; }
};
}  // namespace
// 0..1 progress of something that began at t0 and lasts ms (1 when animations are off or t0 is 0)
static float Since(DWORD t0, float ms) {
    float d = ms * AnimScale();
    if (!t0 || d <= 0) return 1;
    float el = (float)(GetTickCount() - t0);
    if (el >= d) return 1;
    AnimKick(d - el);
    return Ease(el / d);
}
// 0..1 progress of item `i` in a list that appears one item after another, `stepMs` apart (1 when animations are off)
static float Stagger(DWORD t0, int i, float stepMs, float ms) {
    float sc = AnimScale();
    if (!t0 || sc <= 0) return 1;
    float d = ms * sc;
    float el = (float)(int)(GetTickCount() - t0) - i * stepMs * sc;
    if (el >= d) return 1;
    AnimKick(d - el);
    return el <= 0 ? 0 : Ease(el / d);
}
static Anim g_aSidebar, g_aPreview, g_aTab;

// ============================================================ overlay state
// Quick look (Space): a big preview you flip through with the arrow keys
namespace {
struct QuickLook { bool open = false; DWORD openedAt = 0; };
struct JumpState {   // Jump to folder (Ctrl+G)
    bool open = false;
    DWORD openedAt = 0;
    TextInput input;
    std::vector<JumpHit> hits;
    int sel = 0;
};
struct Toast { int id = 0; std::wstring title, body, folder; bool problem = false; DWORD born = 0; };
}  // namespace
static QuickLook g_ql;
static JumpState g_jump;
// command palette (Ctrl+Shift+P) and the first-run tour (their code is in the overlays section)
namespace {
struct PalCmd {
    std::wstring name, keys, also;   // also: other words it's found by ("zip" finds "Make a zip")
    std::wstring note;               // tab search: where the tab is (folder path · window), drawn on the right
    wchar_t glyph = 0;
    bool on = true;
    std::function<void()> run;
};
struct PalHit { int cmd; int score; std::vector<std::pair<size_t, size_t>> hl; };
struct PaletteState {
    bool open = false;
    DWORD openedAt = 0;
    TextInput input;
    std::vector<PalCmd> cmds;
    std::vector<PalHit> hits;
    int sel = 0, top = 0;
    Anim selY;
    bool tabs = false;               // Ctrl+Shift+A: the list is every open tab, in every Strata window
};
}  // namespace
static PaletteState g_pal;
constexpr int kPalRows = 9;
namespace {
struct TourState {
    bool open = false;
    int step = 0;
    DWORD openedAt = 0, stepAt = 0;
    Anim hole[4];
};
}  // namespace
static TourState g_tour;
static IDWriteTextFormat *g_fTourBody = nullptr, *g_fTourTitle = nullptr;
constexpr UINT_PTR TIMER_TOUR = 42;
static std::vector<Toast> g_toasts;
static int g_toastNext = 1;
static std::wstring g_trayToastFolder;
static size_t g_overlayZoneStart = (size_t)-1;   // zones from here on belong to an open overlay
constexpr UINT_PTR TIMER_TOAST = 15;
// Slow double-click (click an already-selected item's name, wait) renames it, like File Explorer
constexpr UINT_PTR TIMER_CLICKRENAME = 16;
// Hover preview: rest the mouse on a row and a small card with a preview and details pops up
constexpr UINT_PTR TIMER_HOVERPV = 44;
namespace {
struct HoverPv { int pane = -1, row = -1; bool shown = false; DWORD shownAt = 0; POINT at{}; };
}  // namespace
static HoverPv g_hpv;
static void HoverPvHide() {
    KillTimer(g_hwnd, TIMER_HOVERPV);
    bool was = g_hpv.shown;
    g_hpv = HoverPv{};
    if (was) InvalidateRect(g_hwnd, nullptr, FALSE);
}
constexpr UINT_PTR TIMER_REFRESH2 = 17, TIMER_REFRESH3 = 18;   // (reload the third / fourth pane after a change on disk)
static UINT_PTR RefreshTimer(int slot) {
    static const UINT_PTR ids[kMaxPanes] = {TIMER_REFRESH, TIMER_REFRESH1, TIMER_REFRESH2, TIMER_REFRESH3};
    return ids[slot & 3];
}
static int g_clickRenameRow = -1;
static bool g_pressCanRename = false;
static DWORD g_activatedAt = 0;
constexpr DWORD kToastLife = 7000;

// forward declarations (features defined further down)
static void TogglePreview();
static void PaletteOpen();
static void PaletteClose();
static bool PaletteKey(UINT vk);
static void PaletteRun(int i);
static void PaletteWheel(int delta);
static void PaintPalette();
static bool TourKey(UINT vk);
static void TourGo(int step);
static void TourClose();
static void PaintTour();
static void ApplyTheme();
static void DustStart(Pane& t, const std::vector<std::wstring>& paths);
static void DustCancel(const std::vector<std::wstring>& paths);
static void ToggleDual();
static void ToggleGrid();
static void TogglePhotos();
static void PhotoZoom(int dir);
static void QuickPreview();
static void UpdatePillClicked();
static void PreviewButton(int idx);
static void RunSavedSearch(int idx, bool newTab);
static void SaveCurrentSearch();
static void OpenSettings(int page);
static void PreviewScroll(int delta);
static void PreviewRefresh(bool force);
static void OnUpdateStatus();
static float SidebarW();
static float PreviewW();
static bool g_manualUpdateCheck = false;

static DWORD g_statusAt = 0;   // when the status message changed (it slides up into place)
static void SetStatus(const std::wstring& msg) {
    if (msg != g_statusMsg) g_statusAt = GetTickCount();
    g_statusMsg = msg;
    SetTimer(g_hwnd, TIMER_STATUS, 5000, nullptr);
    Redraw();
}

static std::wstring ErrorText(DWORD err) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0,
                   (LPWSTR)&buf, 0, nullptr);
    std::wstring s = buf ? buf : L"Unknown error";
    LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}

static std::wstring WithCommas(uint64_t n) {
    std::wstring s = std::to_wstring(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert(i, L",");
    return s;
}

// ============================================================ device resources
static void ReleaseFormats() {
    IDWriteTextFormat** all[] = {&g_fUi, &g_fUiSemi, &g_fSmall, &g_fSmallRight, &g_fRight, &g_fHeader, &g_fIcon, &g_fIconSmall,
                                 &g_fIconBig, &g_fInput, &g_fTitle, &g_fSection, &g_fEmpty, &g_fCenter};
    for (auto p : all) SafeRelease(*p);
}

// Windows "Text size" (Settings > Accessibility) scales Strata's text too
static float TextScale() {
    DWORD v = 100, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) v = 100;
    return std::clamp(v / 100.0f, 1.0f, 2.25f);
}

static void CreateFormats() {
    ReleaseFormats();
    static std::wstring family;
    family = g_config.fontFamily.empty() ? UiFont() : g_config.fontFamily;
    const wchar_t* ui = family.c_str();
    float k = g_config.fontSize / 13.0f * TextScale();
    g_fUi = Format(ui, 13 * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fUiSemi = Format(ui, 13 * k, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fSmall = Format(ui, 11.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fSmallRight = Format(ui, 11.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, true);
    g_fRight = Format(ui, 12.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, true);
    g_fHeader = Format(ui, 12 * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fIcon = Format(IconFont(), 14, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    g_fIconSmall = Format(IconFont(), 10, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    g_fIconBig = Format(IconFont(), 36, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    g_fInput = Format(ui, 13 * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    g_fTitle = Format(DisplayFont(), 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, false);
    g_fSection = Format(ui, 11, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fEmpty = Format(DisplayFont(), 15, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    g_fCenter = Format(ui, 12.5f * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    if (g_fSection) g_fSection->SetIncrementalTabStop(40);
}

static void ThumbsDiscard();
static void PreviewBitmapsDiscard();
static std::vector<ID2D1Layer*> g_layers;   // one per nesting level
static int g_layerDepth = 0;
static void PushFade(const D2D1_RECT_F& r, float opacity) {
    if (g_layerDepth >= (int)g_layers.size()) {
        ID2D1Layer* l = nullptr;
        g_rt->CreateLayer(&l);
        g_layers.push_back(l);
    }
    ID2D1Layer* l = g_layers[g_layerDepth++];
    g_rt->PushLayer(D2D1::LayerParameters(r, nullptr, D2D1_ANTIALIAS_MODE_ALIASED, D2D1::IdentityMatrix(), std::clamp(opacity, 0.0f, 1.0f)), l);
}
static void PopFade() { g_rt->PopLayer(); --g_layerDepth; }
static void DiscardDevice() {
    for (auto* l : g_layers) if (l) l->Release();
    g_layers.clear();
    g_layerDepth = 0;
    IconsDiscard();
    ThumbsDiscard();
    PreviewBitmapsDiscard();
    SafeRelease(g_br);
    SafeRelease(g_rt);
    g_cv.rt = nullptr;
    g_cv.br = nullptr;
}

static bool EnsureDevice() {
    if (g_rt) return true;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    HRESULT hr = d2d->CreateHwndRenderTarget(
        props, D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom)),
                                                D2D1_PRESENT_OPTIONS_IMMEDIATELY),
        &g_rt);
    if (FAILED(hr)) { Log(L"CreateHwndRenderTarget failed 0x%08lx", hr); return false; }
    g_rt->SetDpi((float)g_dpi, (float)g_dpi);
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &g_br);
    g_cv.rt = g_rt;
    g_cv.br = g_br;
    return true;
}

static void ApplyTheme() {
    g_theme = BuildTheme(g_config);
    ApplyWindowTheme(g_hwnd, g_theme, false);
    if (!g_theme.backdrop) {
        MARGINS m{0, 0, 1, 0};   // keeps the DWM shadow with our custom frame
        DwmExtendFrameIntoClientArea(g_hwnd, &m);
    }
    ApplyMenuTheme(g_theme.dark);
    // Our title bar is custom-drawn; stop Windows painting its own caption, icon and min/max/close
    // buttons into the extended (Mica/acrylic) frame, which showed through as "ghost" buttons.
    WTA_OPTIONS wta{WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON | WTNCA_NOSYSMENU, WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON | WTNCA_NOSYSMENU};
    SetWindowThemeAttribute(g_hwnd, WTA_NONCLIENT, &wta, sizeof(wta));
    Redraw();
}

// ============================================================ view model
static bool ItemHidden(const Item& it) {
    return !g_config.showHidden && (it.attrs & FILE_ATTRIBUTE_HIDDEN) && it.path.empty();
}

static std::wstring DisplayName(const Item& it) {
    if (g_config.showExtensions || it.isDir() || !it.path.empty()) return it.name;
    size_t dot = it.name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return it.name;
    return it.name.substr(0, dot);
}

static std::wstring ItemPath(const Pane& t, const Item& it) {
    if (!it.path.empty()) return it.path;
    return PathJoin(t.path, it.name);
}

static bool MatchesFilter(const std::wstring& nameLower, const std::wstring& filterLower) {
    if (filterLower.empty()) return true;
    if (filterLower.find_first_of(L"*?") != std::wstring::npos) return PathMatchSpecW(nameLower.c_str(), filterLower.c_str()) != FALSE;
    return nameLower.find(filterLower) != std::wstring::npos;
}

// photo view: dates and groups (the layout itself is further down)
static std::unordered_map<std::wstring, uint64_t> g_photoDates;   // lowercase path -> when it was taken (0 = the file doesn't say)
static std::set<std::wstring> g_photoAsked;                       // asked for and not back yet
static uint64_t g_photoGen = 1;                                   // bumped when dates arrive (layouts redo their groups)
static bool IsPhotoItem(const Item& it) { return !it.isDir() && (IsImageFile(it.name) || IsVideoFile(it.name)); }
static int PhotoRank(const Item& it) { return it.isDir() ? 0 : IsPhotoItem(it) ? 1 : 2; }   // folders, photos and videos, other files

static void BuildView(Pane& t) {
    // remember selection by item index -> keep it (items don't change here)
    std::wstring focusName = (t.focus >= 0 && t.focus < (int)t.view.size()) ? t.items[t.view[t.focus]].name : L"";
    t.view.clear();
    std::wstring f = ToLower(t.filter.text);
    while (!f.empty() && f.back() == L' ') f.pop_back();
    bool focusOn = !t.focusFilter.empty() && !DriveView(t);
    SearchQuery fq = focusOn ? ParseQuery(t.focusFilter) : SearchQuery{};
    bool onlyDiffs = t.comparing && g_config.compareOnlyDiffs && DualMode();
    for (int i = 0; i < (int)t.items.size(); ++i) {
        const Item& it = t.items[i];
        if (ItemHidden(it)) continue;
        if (onlyDiffs && it.cmp == CmpSame) continue;
        if (!t.searchActive && !f.empty() && !MatchesFilter(ToLower(it.name), f)) continue;
        if (focusOn) {
            if (!fq.Match(ToLower(it.name), it.isDir(), it.size, it.modified)) continue;
            if (!fq.tag.empty()) {
                const TagDef* d = TagDefById(TagOf(ItemPath(t, it)));
                if (!d || (_wcsicmp(d->name.c_str(), fq.tag.c_str()) != 0 && _wcsicmp(d->id.c_str(), fq.tag.c_str()) != 0)) continue;
            }
        }
        t.view.push_back(i);
    }
    int col = t.sortColumn;
    bool desc = t.sortDescending;
    bool thisPC = DriveView(t);
    bool search = t.searchActive || !t.tagFilter.empty();
    auto& items = t.items;
    auto& types = t.types;
    // sizes used for sorting and the size bars: folders use their calculated size when known
    std::vector<uint64_t> eff(items.size(), 0);
    uint64_t maxSize = 0;
    for (int i : t.view) {
        const Item& it = items[i];
        uint64_t v = it.size;
        if (it.isDir() && it.path.empty()) {
            FolderSize fs;
            if (SizesGet(PathJoin(t.path, it.name), fs) && fs.done) v = fs.bytes;
        }
        eff[i] = v;
        if (!thisPC) maxSize = std::max(maxSize, v);
    }
    t.maxSize = maxSize;
    bool space = t.viewMode == ViewSpace;
    // photo view: newest first by when each was taken (the file's own date, else when it last changed)
    bool photos = t.viewMode == ViewPhotos && !thisPC && !t.dupes;
    if (photos) {
        t.photoDate.assign(items.size(), 0);
        std::vector<std::wstring> ask;
        for (int i : t.view) {
            const Item& it = items[i];
            uint64_t d = ((uint64_t)it.modified.dwHighDateTime << 32) | it.modified.dwLowDateTime;
            if (IsPhotoItem(it)) {
                std::wstring full = ItemPath(t, it), key = ToLower(full);
                auto f = g_photoDates.find(key);
                if (f != g_photoDates.end()) { if (f->second) d = f->second; }
                else if (t.archive.empty() && g_photoAsked.insert(key).second) ask.push_back(full);
            }
            t.photoDate[i] = d;
        }
        if (!ask.empty()) PhotoDatesRequest(g_hwnd, ask);
    }
    t.photoKey = 0;
    std::stable_sort(t.view.begin(), t.view.end(), [&](int ia, int ib) {
        const Item& a = items[ia];
        const Item& b = items[ib];
        if (photos) {
            int ra = PhotoRank(a), rb = PhotoRank(b);
            if (ra != rb) return ra < rb;
            if (ra == 1 && t.photoDate[ia] != t.photoDate[ib]) return t.photoDate[ia] > t.photoDate[ib];
            return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
        }
        if (t.dupes) {   // duplicate sets stay together (biggest savings first), newest copy first inside each
            if (a.group != b.group) return a.group < b.group;
            int c = CompareFileTime(&a.modified, &b.modified);
            if (c) return c > 0;
            return StrCmpLogicalW(a.path.c_str(), b.path.c_str()) < 0;
        }
        if (space) {   // Space view: biggest first
            uint64_t sa = thisPC ? a.total : eff[ia], sb = thisPC ? b.total : eff[ib];
            if (sa != sb) return sa > sb;
            return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
        }
        if (thisPC) {
            int c = 0;
            if (col == ColSize) c = a.total < b.total ? -1 : a.total > b.total ? 1 : 0;
            if (!c) c = _wcsicmp(a.path.c_str(), b.path.c_str());
            return desc ? c > 0 : c < 0;
        }
        if (g_config.foldersFirst && a.isDir() != b.isDir()) return a.isDir();
        int c = 0;
        switch (col) {
            case ColSize: c = eff[ia] < eff[ib] ? -1 : eff[ia] > eff[ib] ? 1 : 0; break;
            case ColModified: c = CompareFileTime(&a.modified, &b.modified); break;
            case ColType:
                c = search ? StrCmpLogicalW(a.path.c_str(), b.path.c_str()) : StrCmpLogicalW(types[a.type].c_str(), types[b.type].c_str());
                break;
            default: break;
        }
        if (!c) c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
        return desc ? c > 0 : c < 0;
    });
    // version stacks: keep the newest version of each group, the rest appear under it when expanded
    t.stackCount.assign(t.items.size(), 0);
    t.stackMembers.clear();
    t.stackKeys.clear();
    if (g_config.stackVersions && !thisPC && !space && !photos && !search && t.archive.empty() && !t.comparing) {
        std::unordered_map<std::wstring, std::vector<int>> groups;
        std::vector<VersionKey> keys(items.size());
        for (int i : t.view) {
            if (items[i].isDir()) continue;
            keys[i] = ParseVersion(items[i].name, false);
            groups[keys[i].key].push_back(i);
        }
        for (auto& g : groups) {
            if (g.second.size() < 2) continue;
            bool anyMarker = false;
            for (int i : g.second) anyMarker |= keys[i].marker;
            if (!anyMarker) continue;
            std::vector<int> m = g.second;
            std::stable_sort(m.begin(), m.end(), [&](int a, int b) {
                bool da = keys[a].rank >= 19000000, db = keys[b].rank >= 19000000;   // a date vs a revision number: newest file wins
                if (da == db && keys[a].rank != keys[b].rank) return keys[a].rank > keys[b].rank;
                return CompareFileTime(&items[a].modified, &items[b].modified) > 0;
            });
            t.stackCount[m[0]] = (int)m.size();
            for (size_t k = 1; k < m.size(); ++k) t.stackCount[m[k]] = -1;
            t.stackMembers[m[0]] = m;
            t.stackKeys[m[0]] = g.first;
        }
        if (!t.stackMembers.empty()) {
            std::vector<int> v2;
            v2.reserve(t.view.size());
            for (int i : t.view) {
                if (t.stackCount[i] < 0) continue;
                v2.push_back(i);
                if (t.stackCount[i] > 1 && t.openStacks.count(t.stackKeys[i]))
                    for (size_t k = 1; k < t.stackMembers[i].size(); ++k) v2.push_back(t.stackMembers[i][k]);
            }
            t.view.swap(v2);
        }
    }
    if (t.sel.size() != t.items.size()) t.sel.assign(t.items.size(), 0);
    // deselect items that are no longer visible
    std::vector<uint8_t> visible(t.items.size(), 0);
    for (int i : t.view) visible[i] = 1;
    for (size_t i = 0; i < t.sel.size(); ++i) if (!visible[i]) t.sel[i] = 0;
    t.focus = -1;
    if (!focusName.empty())
        for (int v = 0; v < (int)t.view.size(); ++v) if (t.items[t.view[v]].name == focusName) { t.focus = v; break; }
    if (t.anchor >= (int)t.view.size()) t.anchor = -1;
}

// Does the order of this pane's rows depend on folder sizes?
static bool OrderUsesSizes(const Pane& t) {
    return !t.dupes && (t.viewMode == ViewSpace || t.sortColumn == ColSize);
}
// Folder sizes came in: rescale the size bars (the biggest item here) without sorting again
static void RefreshSizeBars(Pane& t) {
    uint64_t maxSize = 0;
    for (int i : t.view) {
        const Item& it = t.items[i];
        uint64_t v = it.size;
        if (it.isDir() && it.path.empty()) {
            FolderSize fs;
            if (SizesGet(PathJoin(t.path, it.name), fs) && fs.done) v = fs.bytes;
        }
        maxSize = std::max(maxSize, v);
    }
    t.maxSize = maxSize;
}

static float ListViewH(const Pane& t) { return std::max(0.0f, t.rcList.bottom - t.rcList.top); }
static float ListViewH() { return ListViewH(T()); }

// ---- photo view layout
static float PhotoGap() { return 4; }
static float PhotoTileWant() { return std::clamp(g_config.photoSize, 72.0f, 360.0f); }
static std::wstring MonthLabel(uint64_t ft) {
    FILETIME f{(DWORD)(ft & 0xFFFFFFFF), (DWORD)(ft >> 32)}, lf;
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&f, &lf);
    FileTimeToSystemTime(&lf, &st);
    wchar_t b[64] = L"";
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"MMMM yyyy", b, 64, nullptr)) return L"";
    return b;
}
static int MonthKey(uint64_t ft) {
    FILETIME f{(DWORD)(ft & 0xFFFFFFFF), (DWORD)(ft >> 32)}, lf;
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&f, &lf);
    FileTimeToSystemTime(&lf, &st);
    return st.wYear * 100 + st.wMonth;
}
// Lays the photo view out for the pane's current width: a heading row for each month (and for
// "Folders" and "Other files"), then rows of square tiles. Cheap to call: it only redoes the work
// when the width, the tile size, the view or the dates changed.
static void PhotoLayout(const Pane& tc) {
    Pane& t = const_cast<Pane&>(tc);
    float avail = std::max(100.0f, t.rcList.right - t.rcList.left - 16 - 10);
    float gap = PhotoGap(), want = PhotoTileWant();
    int cols = std::max(1, (int)((avail + gap) / (want + gap)));
    float tile = std::floor((avail - (cols - 1) * gap) / cols);
    uint64_t key = ((uint64_t)t.view.size() * 1000003ULL) ^ ((uint64_t)cols << 40) ^ ((uint64_t)tile << 20) ^ (g_photoGen * 7919ULL) ^ 1;
    if (key == t.photoKey && t.photoRowOf.size() == t.view.size()) return;
    t.photoKey = key;
    t.gridCols = cols;
    t.tileW = tile + gap;
    t.tileH = tile + gap;
    t.photoRows.clear();
    t.photoRowOf.assign(t.view.size(), 0);
    float y = 4;
    int groupRow = -1, groupKey = INT_MIN;
    for (int v = 0; v < (int)t.view.size(); ++v) {
        int idx = t.view[v];
        const Item& it = t.items[idx];
        int rank = PhotoRank(it);
        uint64_t d = idx < (int)t.photoDate.size() ? t.photoDate[idx] : 0;
        int gk = rank == 1 ? MonthKey(d) : rank == 0 ? -1 : INT_MAX;
        if (gk != groupKey) {
            groupKey = gk;
            Pane::PhotoRow h;
            h.header = true;
            h.first = v;
            h.label = rank == 0 ? L"Folders" : rank == 2 ? L"Other files" : MonthLabel(d);
            h.y = y;
            h.h = 38;
            y += h.h;
            t.photoRows.push_back(h);
            groupRow = (int)t.photoRows.size() - 1;
        }
        Pane::PhotoRow& last = t.photoRows.back();
        if (last.header || last.count >= cols) {
            Pane::PhotoRow r;
            r.first = v;
            r.y = y;
            r.h = tile + gap;
            y += r.h;
            t.photoRows.push_back(r);
        }
        ++t.photoRows.back().count;
        ++t.photoRows[groupRow].count;   // a heading's count is how many items its group has
        t.photoRowOf[v] = (int)t.photoRows.size() - 1;
    }
    t.photoH = y + 8;
}
// The row at content height yy, or -1
static int PhotoRowAt(const Pane& t, float yy) {
    const auto& rows = t.photoRows;
    int lo = 0, hi = (int)rows.size() - 1, found = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (rows[mid].y <= yy) { found = mid; lo = mid + 1; } else hi = mid - 1;
    }
    if (found >= 0 && yy < rows[found].y + rows[found].h) return found;
    return -1;
}

// grid view lays items out in rows of tiles
static float ItemRowH(const Pane& t) { return t.viewMode == ViewGrid || t.viewMode == ViewPhotos ? t.tileH : RowH(); }
static int RowsOf(const Pane& t) {
    if (t.viewMode != ViewGrid) return (int)t.view.size();
    int c = std::max(1, t.gridCols);
    return ((int)t.view.size() + c - 1) / c;
}
static float ContentH(const Pane& t) {
    if (t.viewMode == ViewSpace) return 0.0f;
    if (t.viewMode == ViewPhotos) { PhotoLayout(t); return t.photoH; }
    return RowsOf(t) * ItemRowH(t) + 8;
}
static float MaxScroll(const Pane& t) { return std::max(0.0f, ContentH(t) - ListViewH(t)); }

static void ClampScroll(Pane& t) {
    float m = MaxScroll(t);
    t.scrollTarget = std::clamp(t.scrollTarget, 0.0f, m);
    t.scroll = std::clamp(t.scroll, 0.0f, m);
}

static void EnsureVisible(Pane& t, int v) {
    if (v < 0 || t.viewMode == ViewSpace) return;
    float rh = ItemRowH(t), y = (t.viewMode == ViewGrid ? v / std::max(1, t.gridCols) : v) * rh, h = ListViewH(t);
    if (t.viewMode == ViewPhotos) {
        PhotoLayout(t);
        if (v >= (int)t.photoRowOf.size()) return;
        int r = t.photoRowOf[v];
        y = t.photoRows[r].y;
        rh = t.photoRows[r].h;
        if (r > 0 && t.photoRows[r - 1].header) { y = t.photoRows[r - 1].y; rh += t.photoRows[r - 1].h; }   // show its heading too
    }
    if (y < t.scrollTarget) t.scrollTarget = y;
    else if (y + rh > t.scrollTarget + h) t.scrollTarget = y + rh - h + 4;
    ClampScroll(t);
    t.scroll = t.scrollTarget;
}

static std::vector<std::wstring> SelectedPaths(const Pane& t) {
    std::vector<std::wstring> out;
    for (int v : t.view) if (t.sel[v]) out.push_back(ItemPath(t, t.items[v]));
    return out;
}

static int SelectedCount(const Pane& t) {
    int n = 0;
    for (int v : t.view) n += t.sel[v] ? 1 : 0;
    return n;
}

static void SelectOnly(Pane& t, int v) {
    std::fill(t.sel.begin(), t.sel.end(), 0);
    if (v >= 0 && v < (int)t.view.size()) t.sel[t.view[v]] = 1;
    t.focus = v;
    t.anchor = v;
}

static void SelectRange(Pane& t, int a, int b, bool add) {
    if (!add) std::fill(t.sel.begin(), t.sel.end(), 0);
    if (a > b) std::swap(a, b);
    for (int v = std::max(0, a); v <= b && v < (int)t.view.size(); ++v) t.sel[t.view[v]] = 1;
}

// ============================================================ navigation
static void WatchActive() {
    if (g_tabs.empty()) { for (int i = 0; i < kMaxPanes; ++i) WatchFolder(g_hwnd, i, L""); return; }
    Tab& tb = TB();
    // watch the panes on screen (only the active one in single-pane mode)
    for (int i = 0; i < kMaxPanes; ++i) {
        const Pane& p = tb.pane[i];
        bool visible = SlotVisible(i);
        WatchFolder(g_hwnd, i, visible && !p.searchActive && p.tagFilter.empty() ? p.path : L"");
    }
}

static void StartSearch(Pane& t, const std::wstring& query);
static void SearchInsideFiles();

// Each folder can remember its own sort order and list/grid view
static void ApplyFolderView(Pane& t) {
    FolderView v;
    if (g_config.rememberFolderViews && !t.path.empty() && FolderViewGet(t.path, v)) {
        t.sortColumn = v.sortColumn;
        t.sortDescending = v.sortDescending;
        t.viewMode = v.viewMode == ViewSpace ? ViewList : v.viewMode;
    } else {
        t.sortColumn = g_config.sortColumn;
        t.sortDescending = g_config.sortDescending;
        t.viewMode = ViewList;
    }
    if (t.spaceSticky) t.viewMode = ViewSpace;
}

static void SaveFolderView(const Pane& t) {
    if (!g_config.rememberFolderViews || t.path.empty() || t.searchActive || !t.tagFilter.empty() || t.viewMode == ViewSpace) return;
    FolderViewSet(t.path, {t.sortColumn, t.sortDescending, t.viewMode});
}

static void ShowTag(Pane& t, const std::wstring& tagId);
static void StartDupes(Pane& t);

static void Load(Pane& t, bool keepState) {
    if (t.searchActive) { if (t.dupes) StartDupes(t); else StartSearch(t, t.searchQuery); return; }
    if (!t.tagFilter.empty()) { ShowTag(t, t.tagFilter); return; }
    t.gen = g_nextGen++;
    t.loading = true;
    t.loadStart = GetTickCount();
    if (keepState) {
        // (restoreSel may already hold names to select, e.g. items just pasted)
        for (int v : t.view) if (t.sel[v]) t.restoreSel.insert(t.items[v].name);
        t.restoreFocus = (t.focus >= 0 && t.focus < (int)t.view.size()) ? t.items[t.view[t.focus]].name : L"";
        t.restoreScroll = true;
    } else {
        t.restoreSel.clear();
        t.restoreFocus.clear();
        t.restoreScroll = false;
    }
    ListFolderAsync(g_hwnd, t.id, t.gen, t.path);
}

static int AddTab(const std::wstring& left, bool activate, int insertAt, const std::wstring* right, int activePane,
                  const std::vector<std::wstring>* all);
// Recent folders + visit history (for Jump to folder and "since my last visit")
static void NoteFolderOpened(const std::wstring& p) {
    if (p.empty()) return;
    auto& rec = g_config.recentFolders;
    rec.erase(std::remove_if(rec.begin(), rec.end(), [&](const std::wstring& r) { return _wcsicmp(r.c_str(), p.c_str()) == 0; }), rec.end());
    rec.insert(rec.begin(), p);
    if (rec.size() > 12) rec.resize(12);
    if (ArchiveOf(p).empty()) VisitRecord(p);
}
static int TabIndexOf(const Pane& p) {
    for (int i = 0; i < (int)g_tabs.size(); ++i)
        for (auto& pn : g_tabs[i].pane) if (&pn == &p) return i;
    return -1;
}
// A locked tab stays on its folder: going somewhere else opens a new tab next to it instead.
static bool LockedRedirect(Pane& t, const std::wstring& path) {
    int ti = TabIndexOf(t);
    if (ti < 0 || !g_tabs[ti].locked) return false;
    std::wstring p = NormalizeFolder(path);
    if (_wcsicmp(p.c_str(), t.path.c_str()) == 0) return false;
    AddTab(p, true, ti + 1, nullptr, 0, nullptr);
    SetStatus(L"This tab is locked, so the folder opened in a new tab");
    return true;
}

static void Navigate(Pane& t, const std::wstring& path, bool addHistory = true, const std::wstring& selectName = L"") {
    if (LockedRedirect(t, path)) return;
    std::wstring p = NormalizeFolder(path);
    if (addHistory && _wcsicmp(p.c_str(), t.path.c_str()) != 0) {
        t.back.push_back(t.path);
        if (t.back.size() > 100) t.back.erase(t.back.begin());
        t.fwd.clear();
    }
    t.path = p;
    t.items.clear();
    t.types.clear();
    t.view.clear();
    t.sel.clear();
    t.focus = t.anchor = -1;
    t.scroll = t.scrollTarget = 0;
    t.error = 0;
    t.loaded = false;
    t.filter.SetText(L"");
    t.searchActive = t.searchRunning = false;
    t.dupes = false;
    t.searchQuery.clear();
    t.tagFilter.clear();
    t.changedLabel.clear();
    t.openStacks.clear();
    if (&t == &T()) KillTimer(g_hwnd, TIMER_SEARCH);
    t.selectAfterLoad = selectName;
    t.renameAfterLoad = false;
    ApplyFolderView(t);
    NoteFolderOpened(p);
    Load(t, false);
    WatchActive();
    if (&t == &T() && (g_focus == Focus::Search || g_focus == Focus::Path || g_focus == Focus::Rename)) g_focus = Focus::List;
    Redraw();
}

// Show every file and folder carrying a tag (a "smart" view)
static void ShowTag(Pane& t, const std::wstring& tagId) {
    if (!t.path.empty() || !t.tagFilter.empty() || t.searchActive) {
        t.back.push_back(t.path);
        t.fwd.clear();
    }
    t.tagFilter = tagId;
    t.searchActive = t.searchRunning = false;
    t.dupes = false;
    t.filter.SetText(L"");
    t.gen = g_nextGen++;
    t.items.clear();
    t.types.clear();
    std::map<std::wstring, int> typeIdx;
    for (auto& path : TagsFind(tagId)) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) continue;
        Item it;
        it.name = PathLeaf(path);
        it.path = path;
        it.attrs = fa.dwFileAttributes;
        it.modified = fa.ftLastWriteTime;
        it.size = it.isDir() ? 0 : ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        std::wstring tn;
        TypeAndIcon(it.name, it.isDir(), tn, it.icon);
        auto ti = typeIdx.find(tn);
        if (ti == typeIdx.end()) { ti = typeIdx.emplace(tn, (int)t.types.size()).first; t.types.push_back(tn); }
        it.type = ti->second;
        t.items.push_back(std::move(it));
    }
    t.sel.assign(t.items.size(), 0);
    t.focus = t.anchor = -1;
    t.scroll = t.scrollTarget = 0;
    t.loaded = true;
    t.loading = false;
    t.error = 0;
    BuildView(t);
    if (!t.view.empty()) t.focus = 0;
    WatchActive();
    Redraw();
}

static void StartSearch(Pane& t, const std::wstring& query) {
    std::wstring q = query;
    while (!q.empty() && q.back() == L' ') q.pop_back();
    while (!q.empty() && q.front() == L' ') q.erase(q.begin());
    if (q.empty()) return;
    t.gen = g_nextGen++;
    t.searchActive = t.searchRunning = true;
    t.dupes = false;
    t.searchEverything = t.searchCapped = false;
    t.searchQuery = q;
    t.searchTotal = 0;
    t.searchScanned = 0;
    t.items.clear();
    t.types.clear();
    t.view.clear();
    t.sel.clear();
    t.focus = t.anchor = -1;
    t.scroll = t.scrollTarget = 0;
    t.error = 0;
    t.loading = false;
    t.loaded = true;
    std::vector<std::wstring> roots;
    if (!t.path.empty()) roots.push_back(t.path);
    SearchAsync(g_hwnd, t.id, t.gen, roots, q);
    Redraw();
}

static void EndSearch(Pane& t) {
    KillTimer(g_hwnd, TIMER_SEARCH);
    if (!t.searchActive) return;
    t.searchActive = t.searchRunning = false;
    t.dupes = false;
    t.searchQuery.clear();
    if (!t.changedLabel.empty()) { t.changedLabel.clear(); ApplyFolderView(t); }
    t.items.clear();
    t.view.clear();
    t.sel.clear();
    t.loaded = false;
    Load(t, false);
}

// When going back/up to a parent, select the folder we came from.
static std::wstring ChildMarker(const std::wstring& parent, const std::wstring& child) {
    if (child.empty() || _wcsicmp(PathParent(child).c_str(), parent.c_str()) != 0) return L"";
    return parent.empty() ? L"\x01" + child : PathLeaf(child);
}

static void GoBack(Pane& t) {
    if (t.back.empty()) return;
    if (LockedRedirect(t, t.back.back())) return;
    std::wstring from = t.path;
    std::wstring to = t.back.back();
    t.back.pop_back();
    t.fwd.push_back(from);
    Navigate(t, to, false, ChildMarker(NormalizeFolder(to), from));
}

static void GoForward(Pane& t) {
    if (t.fwd.empty()) return;
    if (LockedRedirect(t, t.fwd.back())) return;
    std::wstring to = t.fwd.back();
    t.fwd.pop_back();
    t.back.push_back(t.path);
    Navigate(t, to, false);
}

static void GoUp(Pane& t) {
    if (t.path.empty()) return;
    std::wstring child = t.path;
    std::wstring parent = PathParent(child);
    Navigate(t, parent, true, ChildMarker(parent, child));
}

static void ApplyFolderView(Pane& t);

// Panes of a tab that are on screen but haven't listed their folder yet (panes load when first shown)
static void LoadShownPanes(Tab& tb) {
    for (int i = 0; i < kMaxPanes; ++i) {
        Pane& p = tb.pane[i];
        bool shown = DualMode() ? i < SplitCount(g_split) : i == tb.active;
        if (shown && !p.loaded && !p.loading) { ApplyFolderView(p); Load(p, false); }
    }
}

// A tab holds up to four panes (as many as the split layout shows). `right` defaults to `left`;
// `all` (when given) has every slot's folder.
static int AddTab(const std::wstring& left, bool activate, int insertAt = -1, const std::wstring* right = nullptr, int activePane = 0,
                  const std::vector<std::wstring>* all = nullptr) {
    Tab t;
    t.id = g_nextTabId++;
    for (int i = 0; i < kMaxPanes; ++i) {
        t.pane[i].id = g_nextTabId++;
        std::wstring p = i == 0 ? left : i == 1 && right ? *right : left;
        if (all && i < (int)all->size()) p = (*all)[i];
        t.pane[i].path = NormalizeFolder(p);
    }
    t.active = std::clamp(activePane, 0, kMaxPanes - 1);
    if (t.active >= SplitCount(g_split)) {   // keep the focused folder on screen
        std::swap(t.pane[t.active], t.pane[0]);
        t.active = 0;
    }
    t.born = GetTickCount();
    if (insertAt < 0 || insertAt > (int)g_tabs.size()) insertAt = (int)g_tabs.size();
    g_tabs.insert(g_tabs.begin() + insertAt, std::move(t));
    if (activate) g_active = insertAt;
    else if (insertAt <= g_active && g_tabs.size() > 1) ++g_active;
    LoadShownPanes(g_tabs[insertAt]);
    if (activate) NoteFolderOpened(g_tabs[insertAt].pane[g_tabs[insertAt].active].path);
    if (activate) {
        WatchActive();
        g_focus = Focus::List;
    }
    Redraw();
    return insertAt;
}

static void ActivateTab(int i) {
    if (i < 0 || i >= (int)g_tabs.size()) return;
    if (g_focus == Focus::Rename || g_focus == Focus::Path) g_focus = Focus::List;
    g_active = i;
    for (int k = 0; k < kMaxPanes; ++k) {
        Pane& p = TB().pane[k];
        if (SlotVisible(k) && p.loaded && !p.loading && !p.searchActive && GetTickCount() - p.loadedAt > 1500) Load(p, true);
    }
    LoadShownPanes(TB());
    WatchActive();
    if (g_focus == Focus::Search && T().filter.text.empty()) g_focus = Focus::List;
    Redraw();
}

static void SetActivePane(int i) {
    Tab& tb = TB();
    if (i == tb.active || i < 0 || i >= kMaxPanes || !SlotVisible(i)) return;
    if (g_focus == Focus::Rename || g_focus == Focus::Path) g_focus = Focus::List;
    if (g_focus == Focus::Search) g_focus = Focus::List;
    tb.active = i;
    Redraw();
}

// ---- changing the split layout
static void ComputeCompare(Tab& tb);

// After the layout changed: each tab's focused pane must be on screen, newly shown panes list their
// folders, the watchers follow and Compare pairs up the (new) first two panes.
static void SplitChanged() {
    int n = SplitCount(g_split);
    for (auto& tb : g_tabs) {
        if (tb.active >= n) { std::swap(tb.pane[tb.active], tb.pane[0]); tb.active = 0; }
        bool comparing = tb.compare;
        for (auto& p : tb.pane) comparing |= p.comparing;
        if (comparing) ComputeCompare(tb);
    }
    if (!g_tabs.empty()) LoadShownPanes(TB());
    SplitStore();
    ConfigSave();
    WatchActive();
    Redraw();
}

// Turn a pane slot into a fresh view of `path` (keeping `from`'s back / forward history when given)
static void ResetPane(Pane& p, const std::wstring& path, const Pane* from = nullptr) {
    Pane fresh;
    fresh.id = g_nextTabId++;
    fresh.path = NormalizeFolder(path);
    if (from) { fresh.back = from->back; fresh.fwd = from->fwd; }
    fresh.shownAt = GetTickCount();
    p = std::move(fresh);
    ApplyFolderView(p);
    Load(p, false);
}

// Split pane `at` (dir 0 left, 1 right, 2 above, 3 below): returns the new pane's slot, or -1 when the
// window already shows four panes. The new slot is the old pane count, so slots stay 0..n-1.
static int SplitInsert(int at, int dir) {
    if (g_tabs.empty()) return -1;
    if (!DualMode()) {
        // one pane on screen: start a new split from it (the focused folder becomes slot 0)
        Tab& tb = TB();
        if (tb.active != 0) { std::swap(tb.pane[tb.active], tb.pane[0]); tb.active = 0; }
        at = 0;
        g_split = SplitMake(dir >= 2, {{0}});
    }
    int n = SplitCount(g_split);
    if (n >= kMaxPanes) return -1;
    bool vertical = dir >= 2, before = dir == 0 || dir == 2;
    bool along = vertical == g_split.rows;   // a new column next to a column / a new row next to a row
    for (size_t gi = 0; gi < g_split.groups.size(); ++gi) {
        SplitGroup& g = g_split.groups[gi];
        auto it = std::find(g.slots.begin(), g.slots.end(), at);
        if (it == g.slots.end()) continue;
        if (along && g.slots.size() == 1) {
            float half = g.size / 2;
            g.size = half;
            SplitGroup ng;
            ng.size = half;
            ng.slots = {n};
            ng.sizes = {1.0f};
            g_split.groups.insert(g_split.groups.begin() + gi + (before ? 0 : 1), ng);
        } else if (along) {
            // the pane shares its column with others: split it the other way inside a new layer isn't
            // possible in a two-level layout, so the new pane takes a whole column / row next to it
            float third = g.size / 3;
            g.size -= third;
            SplitGroup ng;
            ng.size = third;
            ng.slots = {n};
            ng.sizes = {1.0f};
            g_split.groups.insert(g_split.groups.begin() + gi + (before ? 0 : 1), ng);
        } else {
            size_t pi = it - g.slots.begin();
            float half = g.sizes[pi] / 2;
            g.sizes[pi] = half;
            size_t ins = pi + (before ? 0 : 1);
            g.slots.insert(g.slots.begin() + ins, n);
            g.sizes.insert(g.sizes.begin() + ins, half);
        }
        break;
    }
    SplitNormalize(g_split);
    g_config.layout = L"dual";
    return n;
}

// Split the focused pane: the new pane opens the same folder and takes the focus
static void SplitActive(int dir) {
    if (g_tabs.empty()) return;
    if (DualMode() && SplitCount(g_split) >= kMaxPanes) { SetStatus(L"Four panes is the most: close one first (Ctrl+Shift+W)"); return; }
    Tab& tb = TB();
    if (dir < 0) {
        // right when the pane is wider than it is tall, otherwise below
        const D2D1_RECT_F& r = tb.pane[tb.active].rcPane;
        dir = (r.right - r.left) >= (r.bottom - r.top) * 1.2f || r.right <= r.left ? 1 : 3;
    }
    std::wstring folder = tb.pane[tb.active].path;
    int src = tb.active;
    int slot = SplitInsert(tb.active, dir);
    if (slot < 0) return;
    if (src != tb.active) src = tb.active;   // (moved to slot 0 when starting from one pane)
    ResetPane(tb.pane[slot], folder, &tb.pane[src]);
    tb.active = slot;
    SplitChanged();
}

// Close pane `k` (its folder stays remembered off screen); one pane left turns the split off
static void SplitClose(int k) {
    int n = SplitCount(g_split);
    if (!DualMode() || n < 2 || k < 0 || k >= n) return;
    auto order = VisibleSlots();
    auto pos = std::find(order.begin(), order.end(), k);
    int heir = pos == order.begin() ? order[1] : *(pos - 1);
    for (auto& g : g_split.groups) {
        auto it = std::find(g.slots.begin(), g.slots.end(), k);
        if (it == g.slots.end()) continue;
        size_t i = it - g.slots.begin();
        g.slots.erase(it);
        g.sizes.erase(g.sizes.begin() + i);
    }
    for (auto& g : g_split.groups) for (int& sl : g.slots) if (sl > k) --sl;
    int heirNew = heir > k ? heir - 1 : heir;
    for (auto& tb : g_tabs) {
        int a = tb.active;
        for (int j = k; j < n - 1; ++j) std::swap(tb.pane[j], tb.pane[j + 1]);   // the closed pane goes off screen
        tb.active = a == k ? heirNew : a > k ? a - 1 : a;
    }
    SplitNormalize(g_split);
    if (SplitCount(g_split) < 2) {
        g_config.layout = L"single";
        g_split = SplitDefault();          // Ctrl+\ brings back two side by side
        for (auto& tb : g_tabs) tb.compare = false;
    }
    SplitChanged();
}

// Choose a whole arrangement (View > Split screen). New panes open the focused folder.
static void SplitApply(const SplitLayout& L) {
    if (g_tabs.empty()) return;
    Tab& tb = TB();
    int before = DualMode() ? SplitCount(g_split) : 1;
    if (!DualMode() && tb.active != 0) { std::swap(tb.pane[tb.active], tb.pane[0]); tb.active = 0; }
    std::wstring folder = T().path;
    g_split = L;
    SplitNormalize(g_split);
    g_config.layout = L"dual";
    int n = SplitCount(g_split);
    for (int i = std::max(before, 2); i < n; ++i)   // panes never shown yet open the focused folder
        if (!tb.pane[i].loaded && !tb.pane[i].loading) ResetPane(tb.pane[i], folder);
    SplitChanged();
}

static void SetSplitOn(bool on) {
    if (on == DualMode()) return;
    g_config.layout = on ? L"dual" : L"single";
    if (!on) for (auto& tb : g_tabs) tb.compare = false;
    SplitChanged();
}
static void EnsureSplit() { SetSplitOn(true); }

static SessionTab TabState(const Tab& t) {
    SessionTab st{t.pane[0].path, t.pane[1].path, t.active, t.locked, t.color};
    for (auto& p : t.pane) st.panes.push_back(p.path);
    return st;
}

static void CloseTab(int i) {
    if (i < 0 || i >= (int)g_tabs.size()) return;
    if (g_tabs[i].locked) { SetStatus(L"This tab is locked: right-click it → Unlock tab to close it"); return; }
    g_closedTabs.push_back(TabState(g_tabs[i]));
    if (g_closedTabs.size() > 25) g_closedTabs.erase(g_closedTabs.begin());
    if (g_tabs.size() == 1) { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); return; }
    g_tabs.erase(g_tabs.begin() + i);
    if (g_active > i || g_active >= (int)g_tabs.size()) g_active = std::max(0, g_active - 1);
    ActivateTab(g_active);
}

static void ReopenClosedTab() {
    if (g_closedTabs.empty()) return;
    SessionTab st = g_closedTabs.back();
    g_closedTabs.pop_back();
    int at = AddTab(st.left, true, g_active + 1, &st.right, st.activePane, &st.panes);
    g_tabs[at].color = st.color;
}

static std::wstring PaneTitle(const Pane& t);

// ============================================================ tearing tabs off into their own window
// Drag a tab off the tab bar and let go: it opens in a new Strata window there. Drop it on another
// Strata window and it moves into that window instead. (Each window is its own Strata process; only
// the first one keeps the saved session, the tray icon and the updater.)
static bool g_secondary = false;              // this window was made by dragging a tab out
static NewWindowArgs g_newWin;
void MainSetNewWindow(const NewWindowArgs& a) { g_newWin = a; g_secondary = true; }

static bool g_tabTearing = false;
static HWND g_tabGhost = nullptr;
static std::wstring g_ghostTitle, g_ghostHint;
constexpr ULONG_PTR kCopyDataTabMove = 0x5355;   // 'SU': left \x1f right \x1f pane \x1f color \x1f locked

static COLORREF RefOf(D2D1_COLOR_F c) { return RGB((int)(c.r * 255), (int)(c.g * 255), (int)(c.b * 255)); }

static LRESULT CALLBACK GhostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        D2D1_COLOR_F bg = Mix(g_theme.bg, g_theme.surfaceStrong, 0.6f);
        HBRUSH b = CreateSolidBrush(RefOf(bg));
        FillRect(dc, &rc, b);
        DeleteObject(b);
        RECT bar{0, 0, (LONG)(4 * g_scale), rc.bottom};
        HBRUSH ab = CreateSolidBrush(RefOf(g_theme.accent));
        FillRect(dc, &bar, ab);
        DeleteObject(ab);
        std::wstring fam = g_config.fontFamily.empty() ? UiFont() : g_config.fontFamily;
        HFONT big = CreateFontW(-(int)(14 * g_scale), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, fam.c_str());
        HFONT small = CreateFontW(-(int)(12 * g_scale), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, fam.c_str());
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RefOf(g_theme.text));
        HGDIOBJ old = SelectObject(dc, big);
        RECT tr{(LONG)(16 * g_scale), (LONG)(8 * g_scale), rc.right - (LONG)(12 * g_scale), (LONG)(30 * g_scale)};
        DrawTextW(dc, g_ghostTitle.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, small);
        SetTextColor(dc, RefOf(g_theme.subtext));
        RECT hr{tr.left, (LONG)(30 * g_scale), tr.right, rc.bottom - (LONG)(6 * g_scale)};
        DrawTextW(dc, g_ghostHint.c_str(), -1, &hr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, old);
        DeleteObject(big);
        DeleteObject(small);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND OtherStrataWindowAt(POINT pt) {
    HWND w = WindowFromPoint(pt);
    if (w) w = GetAncestor(w, GA_ROOT);
    if (!w || w == g_hwnd || w == g_tabGhost) return nullptr;
    wchar_t cls[64] = {};
    GetClassNameW(w, cls, 64);
    return wcscmp(cls, STRATA_WNDCLASS) == 0 ? w : nullptr;
}

static void TabGhostUpdate(POINT pt) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = GhostProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"StrataTabGhost";
        RegisterClassExW(&wc);
        registered = true;
    }
    int w = (int)(280 * g_scale), h = (int)(52 * g_scale);
    std::wstring hint = OtherStrataWindowAt(pt) ? L"Release to move it to this window" : L"Release to open in a new window";
    if (!g_tabGhost) {
        g_tabGhost = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, L"StrataTabGhost", L"",
                                     WS_POPUP, 0, 0, w, h, g_hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        SetLayeredWindowAttributes(g_tabGhost, 0, 235, LWA_ALPHA);
        int corner = 2;
        DwmSetWindowAttribute(g_tabGhost, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
    }
    if (hint != g_ghostHint) { g_ghostHint = hint; InvalidateRect(g_tabGhost, nullptr, FALSE); }
    SetWindowPos(g_tabGhost, HWND_TOPMOST, pt.x - (int)(40 * g_scale), pt.y - (int)(18 * g_scale), w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void TabGhostHide() {
    if (g_tabGhost) { DestroyWindow(g_tabGhost); g_tabGhost = nullptr; }
    g_ghostHint.clear();
}

static std::wstring QuoteArg(const std::wstring& a) {
    // CommandLineToArgvW rules: backslashes before a quote are doubled
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++bs; continue; }
        if (c == L'"') { out.append(bs * 2 + 1, L'\\'); bs = 0; out += c; continue; }
        out.append(bs, L'\\');
        bs = 0;
        out += c;
    }
    out.append(bs * 2, L'\\');
    return out + L"\"";
}

static void ActivateTab(int i);

// Takes tab i out of this window: into the Strata window under the cursor, or a brand-new one.
// Opens a new Strata window (its own process) showing `left` (and `right` in a second pane when split).
// `at`: where the cursor is (the window appears under it); null: a little down-right of this window.
static bool OpenNewWindow(const std::wstring& left, const std::wstring& right, uint32_t color, bool locked, const POINT* at) {
    WINDOWPLACEMENT wp{sizeof(wp)};
    GetWindowPlacement(g_hwnd, &wp);
    RECT cur;
    GetWindowRect(g_hwnd, &cur);
    bool big = IsZoomed(g_hwnd) || IsIconic(g_hwnd);
    int w = big ? wp.rcNormalPosition.right - wp.rcNormalPosition.left : cur.right - cur.left;
    int h = big ? wp.rcNormalPosition.bottom - wp.rcNormalPosition.top : cur.bottom - cur.top;
    POINT anchor{cur.left + (int)(40 * g_scale), cur.top + (int)(40 * g_scale)};
    if (big) anchor = POINT{wp.rcNormalPosition.left + (int)(40 * g_scale), wp.rcNormalPosition.top + (int)(40 * g_scale)};
    if (at) anchor = *at;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    w = std::min(w, (int)(wa.right - wa.left));
    h = std::min(h, (int)(wa.bottom - wa.top));
    if (w < (int)(720 * g_scale) || h < (int)(440 * g_scale)) { w = (wa.right - wa.left) * 7 / 10; h = (wa.bottom - wa.top) * 7 / 10; }
    int x = at ? anchor.x - (int)(140 * g_scale) : anchor.x, y = at ? anchor.y - (int)(20 * g_scale) : anchor.y;
    x = std::clamp(x, (int)wa.left, std::max((int)wa.left, (int)wa.right - w));
    y = std::clamp(y, (int)wa.top, std::max((int)wa.top, (int)wa.bottom - h));
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = QuoteArg(exe) + L" --new-window --rect=" + std::to_wstring(x) + L"," + std::to_wstring(y) + L"," + std::to_wstring(w) + L"," +
                       std::to_wstring(h) + L" " + QuoteArg(L"--left=" + left) + L" " + QuoteArg(L"--right=" + right) + L" --pane=0" +
                       L" --color=" + std::to_wstring(color) + (locked ? L" --locked" : L"");
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        Log(L"Couldn't open a new window: %lu", GetLastError());
        SetStatus(L"Couldn't open a new window");
        return false;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static std::wstring KnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

// The folder Strata opens to (Settings > General > Start page). "" = This PC. A picked folder that
// isn't there any more (deleted, drive unplugged) falls back to This PC and sets *missing.
static std::wstring StartPagePath(bool* missing = nullptr) {
    const std::wstring& s = g_config.startPage;
    if (s == L"home") return KnownFolderPath(FOLDERID_Profile);
    if (s == L"downloads") return KnownFolderPath(FOLDERID_Downloads);
    if (s == L"folder" && !g_config.startFolder.empty()) {
        if (IsDirectory(g_config.startFolder)) return g_config.startFolder;
        if (missing) *missing = true;
    }
    return L"";
}
// The second pane beside the start page: your home folder beside This PC, This PC beside anything else
static std::wstring StartPageSecond(const std::wstring& first) { return first.empty() ? KnownFolderPath(FOLDERID_Profile) : L""; }

// A new tab (Ctrl+T, the + button, the menu): the folder you're in, or the start page when
// Settings > General > "New tabs and windows open" is set to Start page
static void NewTab() {
    if (g_config.newTabStartPage) {
        std::wstring first = StartPagePath(), second = StartPageSecond(first);
        AddTab(first, true, g_active + 1, &second, 0);
    } else {
        AddTab(T().path, true, g_active + 1);
    }
}

// A new window (Ctrl+N): the folders you're in, like File Explorer, or the start page (same setting)
static void NewWindow() {
    if (g_config.newTabStartPage) {
        std::wstring first = StartPagePath();
        OpenNewWindow(first, StartPageSecond(first), 0, false, nullptr);
    } else {
        Tab& tb = TB();
        OpenNewWindow(T().path, tb.pane[tb.active == 0 ? 1 : 0].path, 0, false, nullptr);
    }
}

// Moves tab i into a new window of its own (right-click a tab > Move to new window)
static void MoveTabToNewWindow(int i) {
    if (i < 0 || i >= (int)g_tabs.size()) return;
    Tab& tab = g_tabs[i];
    int nextSlot = tab.active + 1 < SplitCount(g_split) ? tab.active + 1 : (tab.active == 0 ? 1 : 0);
    if (!OpenNewWindow(tab.pane[tab.active].path, tab.pane[nextSlot].path, tab.color, tab.locked, nullptr)) return;
    if (g_tabs.size() < 2) { PostMessageW(g_hwnd, WM_CLOSE, 1, 0); return; }
    g_tabs.erase(g_tabs.begin() + i);
    if (g_active > i || g_active >= (int)g_tabs.size()) g_active = std::max(0, g_active - 1);
    ActivateTab(g_active);
}

static void TearOffTab(int i) {
    if (i < 0 || i >= (int)g_tabs.size()) return;
    bool last = g_tabs.size() < 2;
    Tab& tab = g_tabs[i];
    // the new window gets the focused folder and the one in the next pane (its own split layout decides the rest)
    int nextSlot = tab.active + 1 < SplitCount(g_split) ? tab.active + 1 : (tab.active == 0 ? 1 : 0);
    std::wstring left = tab.pane[tab.active].path, right = tab.pane[nextSlot].path;
    POINT pt;
    GetCursorPos(&pt);
    bool moved = false;
    if (HWND other = OtherStrataWindowAt(pt)) {
        std::wstring payload = left + L"\x1f" + right + L"\x1f" + L"0" + L"\x1f" + std::to_wstring(tab.color) + L"\x1f" +
                               (tab.locked ? L"1" : L"0");
        COPYDATASTRUCT cds{kCopyDataTabMove, (DWORD)((payload.size() + 1) * sizeof(wchar_t)), (PVOID)payload.c_str()};
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        AllowSetForegroundWindow(pid);
        DWORD_PTR r = 0;
        moved = SendMessageTimeoutW(other, WM_COPYDATA, (WPARAM)g_hwnd, (LPARAM)&cds, SMTO_ABORTIFHUNG, 3000, &r) && r;
    }
    if (last) {
        // this window's only tab went into another window: nothing left here
        if (moved) PostMessageW(g_hwnd, WM_CLOSE, 1, 0);
        return;
    }
    if (!moved && !OpenNewWindow(left, right, tab.color, tab.locked, &pt)) return;
    // gone from here (not to "reopen closed tab")
    g_tabs.erase(g_tabs.begin() + i);
    if (g_active > i || g_active >= (int)g_tabs.size()) g_active = std::max(0, g_active - 1);
    ActivateTab(g_active);
}

constexpr ULONG_PTR kCopyDataTabList = 0x5356;     // "send me your tabs" (payload: the asking window's handle)
constexpr ULONG_PTR kCopyDataTabListReply = 0x5357;   // the answer: title \x1f paths \x1f index, one tab per \x1e
constexpr ULONG_PTR kCopyDataTabActivate = 0x5358;    // "show your tab N"
namespace {
struct RemoteTab { HWND window; int index; std::wstring title, paths; int windowNo; };
}  // namespace
static std::vector<RemoteTab> g_remoteTabs;
static int g_remoteWindowNo = 0;

static std::wstring PaneTitle(const Pane& t);
static std::wstring TabTitle(const Tab& tb);
static std::wstring TabPaths(const Tab& tb) {
    std::wstring s;
    for (int p = 0; p < SplitCount(g_split); ++p) {
        const std::wstring& path = tb.pane[p].path;
        if (!s.empty()) s += L"   \x00B7   ";
        s += path.empty() ? std::wstring(L"This PC") : path;
    }
    return s;
}
static std::wstring TabListPayload() {
    std::wstring out;
    for (int i = 0; i < (int)g_tabs.size(); ++i) {
        if (!out.empty()) out += L'\x1e';
        out += TabTitle(g_tabs[i]) + L'\x1f' + TabPaths(g_tabs[i]) + L'\x1f' + std::to_wstring(i);
    }
    return out;
}
static void AskOtherWindowsForTabs() {
    g_remoteTabs.clear();
    g_remoteWindowNo = 1;
    EnumWindows([](HWND w, LPARAM) -> BOOL {
        if (w == g_hwnd || !IsWindowVisible(w)) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(w, cls, 64);
        if (wcscmp(cls, STRATA_WNDCLASS) != 0) return TRUE;
        ++g_remoteWindowNo;
        std::wstring me = std::to_wstring((unsigned long long)(uintptr_t)g_hwnd) + L"|" + std::to_wstring(g_remoteWindowNo);
        COPYDATASTRUCT cds{kCopyDataTabList, (DWORD)((me.size() + 1) * sizeof(wchar_t)), (PVOID)me.c_str()};
        DWORD_PTR r = 0;
        // (its answer arrives as a WM_COPYDATA while this call waits)
        SendMessageTimeoutW(w, WM_COPYDATA, (WPARAM)g_hwnd, (LPARAM)&cds, SMTO_ABORTIFHUNG, 1500, &r);
        return TRUE;
    }, 0);
}

static void PaletteOpenTabs();

static std::wstring PaneTitle(const Pane& t) {
    if (!t.changedLabel.empty() && t.searchActive) return L"Changed " + t.changedLabel;
    if (t.dupes && t.searchActive) return L"Duplicates in " + (t.path.size() == 3 ? t.path : PathLeaf(t.path));
    if (!t.tagFilter.empty()) {
        if (const TagDef* d = TagDefById(t.tagFilter)) return L"Tag: " + d->name;
    }
    if (t.path.empty()) return L"This PC";
    if (t.path.size() == 3 && t.path[1] == L':') {
        auto it = g_driveNames.find(t.path);
        if (it != g_driveNames.end()) return it->second;
    }
    return PathLeaf(t.path);
}

static std::wstring TabTitle(const Tab& tb) {
    std::wstring s;
    for (int p = 0; p < SplitCount(g_split); ++p) {
        if (!s.empty()) s += L"  \x00B7  ";
        s += PaneTitle(tb.pane[p]);
    }
    return s.empty() ? PaneTitle(tb.pane[tb.active]) : s;
}

// ============================================================ opening + commands
static void OpenFolderInNewTab(const std::wstring& path, bool activate) { AddTab(path, activate, g_active + 1); }

static void OpenView(Pane& t, int v, bool newTab) {
    if (v < 0 || v >= (int)t.view.size()) return;
    const Item& it = t.items[t.view[v]];
    std::wstring path = ItemPath(t, it);
    if (it.isDir()) {
        if (newTab) OpenFolderInNewTab(path, false);
        else Navigate(t, path);
        return;
    }
    // archives open like folders (Strata falls back to the default app if Windows can't read that format)
    if (IsArchiveFile(path) && GetKeyState(VK_SHIFT) >= 0) {
        if (newTab) OpenFolderInNewTab(path, false);
        else Navigate(t, path);
        return;
    }
    // a file inside an archive: extract it to a temp folder first
    if (!ArchiveOf(t.path).empty()) {
        std::wstring tmp;
        if (ExtractToTemp(g_hwnd, path, tmp)) OpenItem(g_hwnd, tmp, nullptr);
        else SetStatus(L"Couldn't extract " + it.name);
        return;
    }
    std::wstring target;
    if (!OpenItem(g_hwnd, path, &target)) {
        if (newTab) OpenFolderInNewTab(target, false);
        else Navigate(t, target);
    }
}

static void OpenSelection(Pane& t, bool newTab) {
    std::vector<int> picks;
    for (int v = 0; v < (int)t.view.size(); ++v) if (t.sel[t.view[v]]) picks.push_back(v);
    if (picks.empty() && t.focus >= 0) picks.push_back(t.focus);
    if (picks.empty()) return;
    if (picks.size() > 15 && !ConfirmDialog(g_hwnd, L"Open " + std::to_wstring(picks.size()) + L" items?",
                                            L"Each file opens in its own program.", L"Open all"))
        return;
    // Folders: the first navigates (or all open as tabs with Ctrl); files open with their programs
    bool navigated = false;
    std::vector<std::wstring> folders;
    for (int v : picks) {
        const Item& it = t.items[t.view[v]];
        if (it.isDir()) folders.push_back(ItemPath(t, it));
        else OpenView(t, v, newTab);
    }
    for (auto& f : folders) {
        if (!newTab && !navigated) { Navigate(t, f); navigated = true; }
        else OpenFolderInNewTab(f, false);
    }
}

static void CopyPathsToClipboard(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::wstring s;
    for (size_t i = 0; i < paths.size(); ++i) {
        if (i) s += L"\r\n";
        s += paths.size() > 1 ? (L"\"" + paths[i] + L"\"") : paths[i];
    }
    ClipboardSetText(g_hwnd, s);
    SetStatus(paths.size() == 1 ? L"Copied path" : L"Copied " + std::to_wstring(paths.size()) + L" paths");
}

// ---- undo (Ctrl+Z)
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct UndoRec {
    enum Kind { Rename, Move, Copy, Create, Recycle } kind;
    std::vector<std::pair<std::wstring, std::wstring>> pairs;   // Rename / Move: (from, to)
    std::vector<std::wstring> paths;                             // Copy / Create: created items; Recycle: original paths
    std::vector<std::wstring> replaced;                          // Copy (folder compare): older files that went to the Recycle Bin
};
}  // namespace
static std::vector<UndoRec> g_undo;
static bool g_undoSkipNextRecycle = false;   // the Recycle Bin delete that an undo performs is not itself undoable

static void PushUndo(UndoRec r) {
    g_undo.push_back(std::move(r));
    if (g_undo.size() > 50) g_undo.erase(g_undo.begin());
}

static void ReloadPanesFor(const std::vector<std::wstring>& paths) {
    // reload any visible pane showing one of these folders (or their parents)
    std::set<std::wstring> folders;
    for (auto& p : paths) { folders.insert(ToLower(p)); folders.insert(ToLower(PathParent(p))); }
    for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) {
        if (pn.searchActive || !pn.tagFilter.empty()) continue;
        if (folders.count(ToLower(pn.path)) && pn.loaded) Load(pn, true);
    }
}

static GitResult g_folderGit;                    // Git status of the active pane's folder
static bool g_installWhenReady = false;
static bool g_queueOpen = false;
static DWORD g_queueOpenedAt = 0;
static bool g_queueTouched = false;

static void StartTransfer(JobKind kind, const std::vector<std::wstring>& files, const std::wstring& dest) {
    if (files.empty() || dest.empty()) return;
    if (!ArchiveOf(dest).empty()) { SetStatus(L"Archives are read-only in Strata — extract first, then add files with 7-Zip or Explorer"); return; }
    // items inside an archive are copied out by the Windows shell
    bool fromArchive = false;
    for (auto& f : files) { std::wstring a = ArchiveOf(f); if (!a.empty() && _wcsicmp(a.c_str(), f.c_str()) != 0) fromArchive = true; }
    if (fromArchive) {
        if (kind == JobKind::Move) { SetStatus(L"Items can't be moved out of an archive — copying instead"); }
        ShellCopyOut(g_hwnd, files, dest);
        return;
    }
    QueueAdd(kind, files, dest, g_config.verifyCopies);
    g_queueOpen = true;
    g_queueOpenedAt = GetTickCount();
    g_queueTouched = false;
    Redraw();
}

static void DoCopyCut(bool cut) {
    Pane& t = T();
    if (DriveView(t)) return;
    auto paths = SelectedPaths(t);
    if (paths.empty()) return;
    if (ClipboardSetFiles(g_hwnd, paths, cut))
        SetStatus((cut ? L"Cut " : L"Copied ") + std::to_wstring(paths.size()) + (paths.size() == 1 ? L" item" : L" items"));
}

static void DoPaste(const std::wstring& destFolder) {
    if (destFolder.empty()) return;
    std::vector<std::wstring> files;
    bool cut = false;
    if (!ClipboardGetFiles(files, cut)) { SetStatus(L"Nothing to paste"); return; }
    if (cut) {
        // moving into the folder the items are already in does nothing
        bool same = true;
        for (auto& f : files) if (_wcsicmp(PathParent(f).c_str(), destFolder.c_str()) != 0) same = false;
        if (same) return;
    }
    StartTransfer(cut ? JobKind::Move : JobKind::Copy, files, destFolder);
    if (cut) { OpenClipboard(g_hwnd); EmptyClipboard(); CloseClipboard(); }
}

// Where a pane sits on screen, in words ("top right", "left" …), for menus
static std::vector<std::pair<int, D2D1_RECT_F>> PaneRects();
static D2D1_RECT_F PanesArea();
static std::wstring PanePlace(int slot) {
    D2D1_RECT_F a = PanesArea(), r{};
    bool found = false;
    for (auto& [sl, rc] : PaneRects()) if (sl == slot) { r = rc; found = true; }
    if (!found || a.right <= a.left || a.bottom <= a.top) return L"other";
    float cx = ((r.left + r.right) / 2 - a.left) / (a.right - a.left), cy = ((r.top + r.bottom) / 2 - a.top) / (a.bottom - a.top);
    bool fullW = r.right - r.left > (a.right - a.left) * 0.9f, fullH = r.bottom - r.top > (a.bottom - a.top) * 0.9f;
    std::wstring v = fullH ? L"" : cy < 0.4f ? L"top" : cy > 0.6f ? L"bottom" : L"middle";
    std::wstring h = fullW ? L"" : cx < 0.4f ? L"left" : cx > 0.6f ? L"right" : L"middle";
    if (v == L"middle" && h == L"middle") return L"middle";
    if (v.empty()) return h;
    if (h.empty()) return v;
    return v + L" " + h;
}

// F5 / F6: copy or move the selection to the folder in another pane (the next one on screen)
static void TransferToPane(JobKind kind, int slot) {
    Pane& t = T();
    if (slot < 0 || slot >= kMaxPanes) return;
    Pane& o = TB().pane[slot];
    if (DriveView(t)) return;
    if (!DualMode()) { SetStatus(L"F5 / F6 copy and move between panes: split the window first (Ctrl+\\)"); return; }
    if (o.path.empty() || o.searchActive || !o.tagFilter.empty()) { SetStatus(L"Open a folder in the other pane first"); return; }
    auto paths = SelectedPaths(t);
    if (paths.empty() && t.focus >= 0 && t.focus < (int)t.view.size()) paths.push_back(ItemPath(t, t.items[t.view[t.focus]]));
    if (paths.empty()) return;
    StartTransfer(kind, paths, o.path);
}
static void TransferToOtherPane(JobKind kind) { TransferToPane(kind, NeighborSlot(1)); }

// ---- View > Split screen
static bool SplitSameShape(const SplitLayout& a, const SplitLayout& b) {
    if (a.rows != b.rows || a.groups.size() != b.groups.size()) return false;
    for (size_t i = 0; i < a.groups.size(); ++i) if (a.groups[i].slots.size() != b.groups[i].slots.size()) return false;
    return true;
}
static SplitLayout SplitPreset(int i) {
    switch (i) {
        case 1: return SplitMake(false, {{0}, {1}});            // two side by side
        case 2: return SplitMake(true, {{0}, {1}});             // two stacked
        case 3: return SplitMake(false, {{0}, {1}, {2}});       // three side by side
        case 4: return SplitMake(false, {{0}, {1, 2}});         // one big + two stacked
        case 5: return SplitMake(false, {{0, 2}, {1, 3}});      // 2 x 2
        default: return SplitMake(false, {{0}, {1}, {2}, {3}}); // four side by side
    }
}
constexpr UINT kSplitMenuBase = 500;   // menu ids 500..519 belong to the split screen menu
static HMENU SplitMenu() {
    HMENU m = CreatePopupMenu();
    static const wchar_t* kNames[] = {L"One pane", L"Two side by side", L"Two stacked", L"Three side by side", L"One big, two stacked",
                                      L"Four (2 \x00D7 2)", L"Four side by side"};
    for (int i = 0; i < 7; ++i) {
        bool on = i == 0 ? !DualMode() : DualMode() && SplitSameShape(g_split, SplitPreset(i));
        std::wstring label = kNames[i];
        if (i == 0) label += L"\tCtrl+\\";
        AppendMenuW(m, MF_STRING | (on ? MF_CHECKED : 0), kSplitMenuBase + i, label.c_str());
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    bool full = DualMode() && SplitCount(g_split) >= kMaxPanes;
    AppendMenuW(m, MF_STRING | (full ? MF_GRAYED : 0), kSplitMenuBase + 10, L"Split this pane to the right\tCtrl+Shift+\\");
    AppendMenuW(m, MF_STRING | (full ? MF_GRAYED : 0), kSplitMenuBase + 11, L"Split this pane down");
    AppendMenuW(m, MF_STRING | (DualMode() ? 0 : MF_GRAYED), kSplitMenuBase + 12, L"Close this pane\tCtrl+Shift+W");
    AppendMenuW(m, MF_STRING | (DualMode() ? 0 : MF_GRAYED), kSplitMenuBase + 13, L"Make panes the same size");
    return m;
}
static bool SplitMenuCommand(UINT c) {
    if (c < kSplitMenuBase || c >= kSplitMenuBase + 20) return false;
    int i = (int)(c - kSplitMenuBase);
    if (i == 0) SetSplitOn(false);
    else if (i >= 1 && i <= 6) SplitApply(SplitPreset(i));
    else if (i == 10) SplitActive(1);
    else if (i == 11) SplitActive(3);
    else if (i == 12) SplitClose(TB().active);
    else if (i == 13) {
        for (auto& g : g_split.groups) { g.size = 1; for (float& f : g.sizes) f = 1; }
        SplitNormalize(g_split);
        SplitChanged();
    }
    return true;
}
static void SplitMenuAt(POINT pt) {
    HMENU m = SplitMenu();
    UINT c = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    SplitMenuCommand(c);
    Redraw();
}

static void DoDelete(bool permanent) {
    Pane& t = T();
    if (DriveView(t) || !t.archive.empty()) return;
    auto paths = SelectedPaths(t);
    if (paths.empty()) return;
    if (permanent || g_config.confirmDelete) {
        std::wstring what = paths.size() == 1 ? L"\"" + PathLeaf(paths[0]) + L"\"" : std::to_wstring(paths.size()) + L" items";
        bool ok = permanent ? ConfirmDialog(g_hwnd, L"Permanently delete " + what + L"?", L"This skips the Recycle Bin and can't be undone.", L"Delete", true)
                            : ConfirmDialog(g_hwnd, L"Move " + what + L" to the Recycle Bin?", L"Ctrl+Z puts it back.", L"Move to Recycle Bin",
                                            false, DlgSpec::Question);
        if (!ok) return;
    }
    DustStart(t, paths);
    FileOpAsync(g_hwnd, permanent ? OpKind::Delete : OpKind::Recycle, paths, L"");
}

static void Undo() {
    if (g_undo.empty()) { SetStatus(L"Nothing to undo"); return; }
    UndoRec r = std::move(g_undo.back());
    g_undo.pop_back();
    std::vector<std::wstring> touched;
    switch (r.kind) {
        case UndoRec::Rename: {
            if (r.pairs.size() > 1) {
                std::vector<std::pair<std::wstring, std::wstring>> back;
                for (auto& p : r.pairs) back.push_back({p.second, p.first});
                std::wstring err;
                auto done = BatchRenameApply(back, &err);
                for (auto& d : done) { TagsPathMoved(d.first, d.second); touched.push_back(d.second); }
                SetStatus(L"Undid rename of " + std::to_wstring(done.size()) + L" items");
                break;
            }
            for (auto& p : r.pairs) {
                std::wstring err;
                if (RenameItem(g_hwnd, p.second, PathLeaf(p.first), &err)) { TagsPathMoved(p.second, p.first); touched.push_back(p.first); }
                else { SetStatus(L"Couldn't undo the rename" + (err.empty() ? L"" : L": " + err)); return; }
            }
            SetStatus(L"Undid rename");
            break;
        }
        case UndoRec::Move: {
            std::vector<std::pair<std::wstring, std::wstring>> back;
            for (auto& p : r.pairs) back.push_back({p.second, p.first});
            QueueAddPairs(JobKind::Move, back, L"Undoing move of " + std::to_wstring(back.size()) + (back.size() == 1 ? L" item" : L" items"));
            SetStatus(L"Undoing move…");
            break;
        }
        case UndoRec::Copy:
        case UndoRec::Create: {
            size_t restored = 0;
            if (!r.replaced.empty()) {
                // folder compare replaced older files: remove the newer copies and bring the old ones back
                std::vector<std::wstring> back;
                for (auto& p : r.replaced) if (DeleteFileW(p.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) back.push_back(p);
                restored = RestoreFromRecycleBin(g_hwnd, back);
                touched = r.replaced;
            }
            if (!r.paths.empty()) {
                FileOpAsync(g_hwnd, OpKind::Recycle, r.paths, L"");
                g_undoSkipNextRecycle = true;
            }
            if (r.kind == UndoRec::Create) SetStatus(L"Undid new item");
            else if (!r.replaced.empty())
                SetStatus(L"Undid copy (" + std::to_wstring(restored) + L" older " + (restored == 1 ? L"file" : L"files") + L" put back" +
                          (r.paths.empty() ? L")" : L", the new copies went to the Recycle Bin)"));
            else SetStatus(L"Undid copy (the copies went to the Recycle Bin)");
            break;
        }
        case UndoRec::Recycle: {
            size_t n = RestoreFromRecycleBin(g_hwnd, r.paths);
            SetStatus(n ? L"Restored " + std::to_wstring(n) + (n == 1 ? L" item" : L" items") + L" from the Recycle Bin"
                        : L"Couldn't find those items in the Recycle Bin");
            touched = r.paths;
            break;
        }
    }
    ReloadPanesFor(touched);
}

static void SetFocusTo(Focus f);

static void BatchRename() {
    Pane& t = T();
    auto paths = SelectedPaths(t);
    auto plan = BatchRenameDialog(g_hwnd, paths);
    if (plan.empty()) return;
    std::wstring err;
    auto done = BatchRenameApply(plan, &err);
    if (!done.empty()) {
        PushUndo({UndoRec::Rename, done, {}});
        for (auto& d : done) TagsPathMoved(d.first, d.second);
        t.restoreSel.clear();
        for (auto& d : done) t.restoreSel.insert(PathLeaf(d.second));
    }
    SetStatus(!err.empty() ? err : L"Renamed " + std::to_wstring(done.size()) + L" items   ·   Ctrl+Z to undo");
    if (t.searchActive || !t.tagFilter.empty()) {
        for (auto& it : t.items)
            for (auto& d : done) if (_wcsicmp(it.path.c_str(), d.first.c_str()) == 0) { it.path = d.second; it.name = PathLeaf(d.second); }
        BuildView(t);
    } else {
        Load(t, true);
    }
}

static void BeginRename() {
    Pane& t = T();
    if (DriveView(t) || !t.archive.empty() || t.focus < 0 || t.focus >= (int)t.view.size()) return;
    if (SelectedCount(t) > 1) { BatchRename(); return; }
    int item = t.view[t.focus];
    if (!t.sel[item]) SelectOnly(t, t.focus);
    EnsureVisible(t, t.focus);
    g_renameItem = item;
    const Item& it = t.items[item];
    g_renameInput.SetText(it.name);
    size_t dot = it.name.find_last_of(L'.');
    if (!it.isDir() && dot != std::wstring::npos && dot > 0) g_renameInput.Select(0, dot);
    else g_renameInput.SelectAll();
    SetFocusTo(Focus::Rename);
}

static void CommitRename(bool commit) {
    if (g_focus != Focus::Rename) return;
    g_focus = Focus::List;
    Pane& t = T();
    if (commit && g_renameItem >= 0 && g_renameItem < (int)t.items.size()) {
        const Item& it = t.items[g_renameItem];
        std::wstring newName = g_renameInput.text;
        while (!newName.empty() && (newName.back() == L' ' || newName.back() == L'.')) newName.pop_back();
        while (!newName.empty() && newName.front() == L' ') newName.erase(newName.begin());
        if (!newName.empty() && newName != it.name) {
            std::wstring err;
            std::wstring oldPath = ItemPath(t, it);
            std::wstring newPath = PathJoin(PathParent(oldPath), newName);
            if (RenameItem(g_hwnd, oldPath, newName, &err)) {
                PushUndo({UndoRec::Rename, {{oldPath, newPath}}, {}});
                TagsPathMoved(oldPath, newPath);
                t.items[g_renameItem].name = newName;
                if (!t.items[g_renameItem].path.empty()) t.items[g_renameItem].path = newPath;
                t.restoreSel = {newName};
                t.restoreFocus = newName;
                BuildView(t);
                for (int v = 0; v < (int)t.view.size(); ++v) if (t.items[t.view[v]].name == newName) { SelectOnly(t, v); EnsureVisible(t, v); }
            } else if (!err.empty()) {
                SetStatus(err);
            }
        }
    }
    g_renameItem = -1;
    Redraw();
}

static void NewFolder() {
    Pane& t = T();
    if (t.path.empty() || t.searchActive || !t.tagFilter.empty() || !t.archive.empty()) return;
    std::wstring name = UniqueName(t.path, L"New folder", L"");
    if (!CreateDirectoryW(PathJoin(t.path, name).c_str(), nullptr)) {
        SetStatus(L"Couldn't create a folder here: " + ErrorText(GetLastError()));
        return;
    }
    PushUndo({UndoRec::Create, {}, {PathJoin(t.path, name)}});
    t.selectAfterLoad = name;
    t.renameAfterLoad = true;
    Load(t, false);
}

static void NewTextFile() {
    Pane& t = T();
    if (t.path.empty() || t.searchActive || !t.tagFilter.empty() || !t.archive.empty()) return;
    std::wstring name = UniqueName(t.path, L"New text document", L".txt");
    HANDLE h = CreateFileW(PathJoin(t.path, name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { SetStatus(L"Couldn't create a file here: " + ErrorText(GetLastError())); return; }
    CloseHandle(h);
    PushUndo({UndoRec::Create, {}, {PathJoin(t.path, name)}});
    t.selectAfterLoad = name;
    t.renameAfterLoad = true;
    Load(t, false);
}

static bool IsPinned(const std::wstring& path) {
    for (auto& p : g_config.pins) if (_wcsicmp(p.path.c_str(), path.c_str()) == 0) return true;
    return false;
}

static void TogglePin(const std::wstring& path) {
    if (path.empty()) return;
    for (size_t i = 0; i < g_config.pins.size(); ++i) {
        if (_wcsicmp(g_config.pins[i].path.c_str(), path.c_str()) == 0) {
            g_config.pins.erase(g_config.pins.begin() + i);
            ConfigSave();
            SetStatus(L"Unpinned " + PathLeaf(path));
            return;
        }
    }
    g_config.pins.push_back({NormalizeFolder(path), L"", 0});
    ConfigSave();
    SetStatus(L"Pinned " + PathLeaf(path) + L" to the sidebar");
}

static void NavigateTyped(const std::wstring& input) {
    std::wstring s = input;
    while (!s.empty() && (s.front() == L' ' || s.front() == L'"')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'"')) s.pop_back();
    Pane& t = T();
    if (s.empty() || _wcsicmp(s.c_str(), L"This PC") == 0) { Navigate(t, L""); return; }
    wchar_t exp[4096];
    ExpandEnvironmentStringsW(s.c_str(), exp, (DWORD)std::size(exp));
    std::wstring p = exp;
    if (p == L"~") {
        PWSTR prof = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &prof))) p = prof;
        CoTaskMemFree(prof);
    }
    // relative to the current folder
    if (!t.path.empty() && p.find(L':') == std::wstring::npos && p.rfind(L"\\\\", 0) != 0) {
        std::wstring rel = PathJoin(t.path, p);
        wchar_t full[4096];
        if (GetFullPathNameW(rel.c_str(), (DWORD)std::size(full), full, nullptr) && GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES) p = full;
    }
    DWORD a = GetFileAttributesW(p.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) { Navigate(t, p); return; }
    if (a != INVALID_FILE_ATTRIBUTES) { Navigate(t, PathParent(p), true, PathLeaf(p)); return; }
    // Like Explorer, a bare command name runs it (e.g. "cmd", "notepad")
    if (p.find(L'\\') == std::wstring::npos) {
        if ((INT_PTR)ShellExecuteW(g_hwnd, nullptr, p.c_str(), nullptr, t.path.empty() ? nullptr : t.path.c_str(), SW_SHOWNORMAL) > 32) return;
    }
    SetStatus(L"Can't find \"" + s + L"\"");
}

// ============================================================ painting helpers
static D2D1_RECT_F R(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }
static bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static void AddZone(ZoneKind k, int idx, const D2D1_RECT_F& r, int pane = -1) {
    g_zones.push_back({k, idx, r, pane});
}
static bool Hot(ZoneKind k, int idx = -1) { return g_hotKind == k && (idx < 0 || g_hotIdx == idx); }

static D2D1_COLOR_F ChromeColor() { return Alpha(g_theme.bottomBg, g_theme.backdrop ? g_theme.opacity * 0.85f : 1.0f); }
static D2D1_COLOR_F MainColor() { return Alpha(g_theme.bg, g_theme.backdrop ? g_theme.opacity : 1.0f); }
static D2D1_COLOR_F SidebarColor() { return Alpha(Mix(g_theme.bg, g_theme.bottomBg, 0.55f), g_theme.backdrop ? g_theme.opacity * 0.92f : 1.0f); }

static void DrawIconButton(ZoneKind k, const D2D1_RECT_F& r, wchar_t glyph, bool enabled, IDWriteTextFormat* f = nullptr) {
    AddZone(k, -1, r);
    if (enabled && Hot(k)) g_cv.FillRound(r, 6, g_theme.hover);
    g_cv.Glyph(glyph, f ? f : g_fIcon, r, enabled ? g_theme.text : Alpha(g_theme.subtext, 0.45f));
}

static void DrawLogo(float x, float cy, float s) {
    // three stacked layers: Strata's mark
    float w = s, h = s * 0.2f, gap = s * 0.1f;
    float top = cy - (h * 3 + gap * 2) / 2;
    g_cv.FillRound(R(x + w * 0.18f, top, x + w, top + h), h / 2, Alpha(g_theme.accent, 0.55f));
    g_cv.FillRound(R(x + w * 0.08f, top + h + gap, x + w * 0.92f, top + 2 * h + gap), h / 2, Alpha(g_theme.accent, 0.8f));
    g_cv.FillRound(R(x, top + 2 * (h + gap), x + w * 0.82f, top + 3 * h + 2 * gap), h / 2, g_theme.accent);
}

static void DrawItemIcon(int index, float x, float cy, float size, float opacity = 1.0f) {
    ID2D1Bitmap* bmp = IconBitmap(g_rt, index);
    D2D1_RECT_F r = R(x, cy - size / 2, x + size, cy + size / 2);
    if (bmp) g_rt->DrawBitmap(bmp, r, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    else g_cv.Glyph(0xE8B7, g_fIcon, r, Alpha(g_theme.accent, opacity));
}

// ============================================================ title bar + tabs
static std::wstring UpdatePillText() {
    updater::Status st = updater::Get();
    switch (st.state) {
        case updater::State::Available: return L"Update to " + st.release.version;
        case updater::State::Downloading: return L"Downloading " + std::to_wstring(st.percent) + L"%";
        case updater::State::Verifying: return L"Verifying…";
        case updater::State::Ready: return L"Restart to update";
        case updater::State::Installing: return L"Updating…";
        default: return L"";
    }
}
static float UpdatePillW() {
    std::wstring t = UpdatePillText();
    return t.empty() ? 0.0f : MeasureWidth(t, g_fCenter) + 32;
}

static float TabsLeft() { return 12 + 18 + 10 + MeasureWidth(L"Strata", g_fTitle) + 14; }

static void TabGeometry(float& left, float& tabW) {
    left = TabsLeft();
    float right = g_W - 3 * kCapW - 44 - UpdatePillW();
    float avail = std::max(60.0f, right - left);
    tabW = std::clamp(avail / std::max<size_t>(1, g_tabs.size()), 56.0f, DualMode() ? 280.0f : 220.0f);   // (split tabs name every pane)
}

// A tab's title in split screen: each pane's folder in screen order, split by a thin bar; the pane you're in is brightest
static void PaintTabSplitLabel(const Tab& tab, const D2D1_RECT_F& r, bool act, D2D1_COLOR_F textC) {
    const float kSep = 11;
    auto slots = VisibleSlots();
    size_t n = slots.size();
    std::vector<std::wstring> names(n);
    std::vector<float> w(n);
    for (size_t j = 0; j < n; ++j) {
        names[j] = PaneTitle(tab.pane[slots[j]]);
        w[j] = MeasureWidth(names[j], act && slots[j] == tab.active ? g_fUiSemi : g_fUi) + 2;
    }
    // too long for the tab: short names keep their width, long ones share what's left (each ends in …)
    float room = std::max(0.0f, r.right - r.left - kSep * (n - 1));
    float total = 0;
    for (float x : w) total += x;
    if (total > room) {
        std::vector<bool> fixed(n, false);
        for (bool changed = true; changed;) {
            changed = false;
            float left = room;
            size_t open = 0;
            for (size_t j = 0; j < n; ++j) if (fixed[j]) left -= w[j]; else ++open;
            if (!open) break;
            float share = std::max(0.0f, left / open);
            for (size_t j = 0; j < n; ++j)
                if (!fixed[j] && w[j] <= share) { fixed[j] = true; changed = true; }
            if (!changed) for (size_t j = 0; j < n; ++j) if (!fixed[j]) w[j] = share;
        }
    }
    float x = r.left, cy = (r.top + r.bottom) / 2;
    for (size_t j = 0; j < n; ++j) {
        if (j > 0) {
            g_cv.Fill(R(x + 5, cy - 6, x + 6, cy + 6), Alpha(g_theme.subtext, 0.6f));
            x += kSep;
        }
        bool here = slots[j] == tab.active;
        D2D1_COLOR_F base = act ? g_theme.text : textC;
        g_cv.Text(names[j], act && here ? g_fUiSemi : g_fUi, R(x, r.top, std::min(x + w[j], r.right), r.bottom), here ? base : Alpha(base, 0.6f));
        x += w[j];
    }
}

static void PaintTitleBar() {
    bool activeWnd = GetForegroundWindow() == g_hwnd;
    D2D1_COLOR_F textC = activeWnd ? g_theme.text : g_theme.subtext;
    g_cv.Fill(R(0, 0, g_W, kTitleH), ChromeColor());
    DrawLogo(14, kTitleH / 2, 18);
    g_cv.Text(L"Strata", g_fTitle, R(14 + 18 + 10, 0, 200, kTitleH), textC);

    float left, tabW;
    TabGeometry(left, tabW);
    float top = 6, bottom = kTitleH;
    int folderIcon = FolderIconIndex();
    // the active tab's background slides to the newly chosen tab
    if (g_drag == Drag::Tab) g_aTab.Jump((float)g_active);
    else g_aTab.Target((float)g_active, 190);
    {
        float ax = left + g_aTab.Value() * tabW;
        bool dragging = g_drag == Drag::Tab && g_dragMoved;
        if (!dragging) g_cv.FillRound(R(ax + 2, top, ax + tabW - 2, bottom + 8), 8, MainColor());
    }
    for (int i = 0; i < (int)g_tabs.size(); ++i) {
        float x = left + i * tabW;
        if (g_drag == Drag::Tab && g_dragMoved && i == g_dragIdx) continue;   // drawn last, under the cursor
        D2D1_RECT_F r = R(x + 2, top, x + tabW - 2, bottom);
        bool act = i == g_active;
        const Tab& tab = g_tabs[i];
        float appear = Since(tab.born, 200);
        if (appear < 1) PushFade(R(r.left, r.top, r.right, r.bottom + 8), appear);
        if (tab.color) {
            // colored tabs: a tint and a bar along the top
            g_cv.FillRound(R(r.left, r.top + (act ? 0 : 2), r.right, r.bottom - (act ? -8 : 4)), act ? 8 : 7, Alpha(Rgb(tab.color), act ? 0.14f : 0.10f));
            g_cv.FillRound(R(r.left + 8, r.top + 1, r.right - 8, r.top + 4), 1.5f, Rgb(tab.color));
        }
        if (act) {
            // (background drawn above so it can slide)
        } else if (Hot(ZTab, i) || Hot(ZTabClose, i)) {
            g_cv.FillRound(R(r.left, r.top + 2, r.right, r.bottom - 4), 7, g_theme.hover);
        } else if (i + 1 != g_active && i + 1 < (int)g_tabs.size()) {
            g_cv.Fill(R(x + tabW - 0.5f, top + 10, x + tabW + 0.5f, bottom - 10), g_theme.divider);
        }
        AddZone(ZTab, i, r);
        const Pane& t = g_tabs[i].pane[g_tabs[i].active];
        float cy = (r.top + r.bottom) / 2 - (act ? 0 : 1);
        bool showClose = !tab.locked && (act || Hot(ZTab, i) || Hot(ZTabClose, i));
        float textRight = r.right - (showClose ? 30 : tab.locked ? 26 : 10);
        if (DualMode()) {
            // split screen: a two-pane mark, then every pane's folder ("Downloads | GTA pics"), the one you're in brightest
            D2D1_COLOR_F ic = tab.color ? Rgb(tab.color) : act ? g_theme.accent : g_theme.subtext;
            g_cv.StrokeRound(R(r.left + 10, cy - 6, r.left + 17, cy + 6), 1.5f, ic, 1.2f);
            g_cv.StrokeRound(R(r.left + 19, cy - 6, r.left + 26, cy + 6), 1.5f, ic, 1.2f);
            PaintTabSplitLabel(tab, R(r.left + 32, r.top, textRight, r.bottom - (act ? 0 : 2)), act, textC);
        } else {
            if (t.path.empty()) g_cv.Glyph(0xE7F8, g_fIcon, R(r.left + 8, cy - 8, r.left + 26, cy + 8), tab.color ? Rgb(tab.color) : g_theme.accent);
            else DrawItemIcon(folderIcon, r.left + 10, cy, 16);
            g_cv.Text(PaneTitle(t), act ? g_fUiSemi : g_fUi, R(r.left + 32, r.top, textRight, r.bottom - (act ? 0 : 2)), act ? g_theme.text : textC);
        }
        if (tab.locked) {
            // a small padlock where the close button would be
            float lx = r.right - 18, ly = cy;
            D2D1_COLOR_F lc = Alpha(tab.color ? Rgb(tab.color) : g_theme.subtext, 0.95f);
            g_cv.FillRound(R(lx - 5, ly - 1, lx + 5, ly + 6), 1.5f, lc);
            g_cv.br->SetColor(lc);
            g_rt->DrawRoundedRectangle(D2D1::RoundedRect(R(lx - 3, ly - 6, lx + 3, ly + 2), 3, 3), g_cv.br, 1.4f);
        } else if (showClose && tabW > 80) {
            D2D1_RECT_F cr = R(r.right - 28, cy - 11, r.right - 6, cy + 11);
            AddZone(ZTabClose, i, cr);
            if (Hot(ZTabClose, i)) g_cv.FillRound(cr, 5, g_theme.hover);
            g_cv.Glyph(0xE711, g_fIconSmall, cr, g_theme.subtext);
        }
        if (appear < 1) PopFade();
    }
    if (g_drag == Drag::Tab && g_dragMoved && !g_tabTearing && g_dragIdx >= 0 && g_dragIdx < (int)g_tabs.size()) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(g_hwnd, &pt);
        float x = std::clamp(Px2Dip(pt.x) - g_dragOrig, left, left + (g_tabs.size() - 1) * tabW);
        D2D1_RECT_F r = R(x + 2, top, x + tabW - 2, bottom);
        g_cv.FillRound(R(r.left, r.top, r.right, r.bottom + 8), 8, Mix(g_theme.bg, g_theme.surfaceStrong, 0.5f));
        const Pane& t = g_tabs[g_dragIdx].pane[g_tabs[g_dragIdx].active];
        float cy = (r.top + r.bottom) / 2;
        if (t.path.empty()) g_cv.Glyph(0xE7F8, g_fIcon, R(r.left + 8, cy - 8, r.left + 26, cy + 8), g_theme.accent);
        else DrawItemIcon(folderIcon, r.left + 10, cy, 16);
        g_cv.Text(PaneTitle(t), g_fUiSemi, R(r.left + 32, r.top, r.right - 10, r.bottom), g_theme.text);
    }
    // new tab
    float nx = left + g_tabs.size() * tabW + 4;
    nx = std::min(nx, g_W - 3 * kCapW - 40 - UpdatePillW());
    DrawIconButton(ZNewTab, R(nx, 8, nx + 30, kTitleH - 4), 0xE710, true);

    // "update available" pill, left of the window buttons
    if (UpdatePillW() > 0) {
        std::wstring label = UpdatePillText();
        float w = UpdatePillW() - 8;
        D2D1_RECT_F r = R(g_W - 3 * kCapW - w - 8, 8, g_W - 3 * kCapW - 8, kTitleH - 8);
        AddZone(ZUpdatePill, -1, r);
        g_cv.FillRound(r, (r.bottom - r.top) / 2, Hot(ZUpdatePill) ? g_theme.accent : Alpha(g_theme.accent, 0.85f));
        g_cv.Text(label, g_fCenter, r, g_theme.onAccent);
    }

    // caption buttons
    bool maxed = IsZoomed(g_hwnd) != FALSE;
    struct Cap { ZoneKind k; wchar_t g; } caps[] = {{ZCapMin, 0xE921}, {ZCapMax, maxed ? (wchar_t)0xE923 : (wchar_t)0xE922}, {ZCapClose, 0xE8BB}};
    for (int i = 0; i < 3; ++i) {
        D2D1_RECT_F r = R(g_W - (3 - i) * kCapW, 0, g_W - (2 - i) * kCapW, kTitleH - 4);
        AddZone(caps[i].k, -1, r);
        bool hot = Hot(caps[i].k);
        if (hot) g_cv.Fill(r, caps[i].k == ZCapClose ? Rgb(0xC42B1C) : g_theme.hover);
        g_cv.Glyph(caps[i].g, g_fIconSmall, r, hot && caps[i].k == ZCapClose ? Rgb(0xFFFFFF) : textC);
    }
}

// ============================================================ toolbar + breadcrumb
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Crumb { std::wstring label, path; D2D1_RECT_F rc, arrow; };
}  // namespace
static std::vector<Crumb> g_crumbs;
static std::vector<std::wstring> g_hiddenCrumbs;   // ancestors elided from the bar

static void BuildCrumbs(float boxLeft, float boxRight) {
    g_crumbs.clear();
    g_hiddenCrumbs.clear();
    const Pane& t = T();
    std::vector<std::wstring> full;
    std::vector<std::wstring> parts = SplitPath(t.path, &full);
    std::vector<Crumb> all;
    all.push_back({L"This PC", L"", {}, {}});
    for (size_t i = 0; i < parts.size(); ++i) {
        std::wstring label = parts[i];
        if (i == 0) {
            auto it = g_driveNames.find(full[0]);
            if (it != g_driveNames.end()) label = it->second;
        }
        all.push_back({label, full[i], {}, {}});
    }
    const float pad = 8, arrowW = 18;
    std::vector<float> widths;
    for (size_t i = 0; i < all.size(); ++i)   // the current folder is drawn semibold
        widths.push_back(std::min(240.0f, MeasureWidth(all[i].label, i + 1 == all.size() ? g_fUiSemi : g_fUi) + pad * 2 + 2));
    widths[0] = 30;   // This PC is shown as an icon
    float avail = boxRight - boxLeft - 34;   // leave room for typing area
    size_t first = 0;
    auto total = [&](size_t from) {
        float w = from > 0 ? 28 : 0;
        for (size_t i = from; i < all.size(); ++i) w += widths[i] + arrowW;
        return w;
    };
    while (first + 1 < all.size() && total(first) > avail) ++first;
    for (size_t i = 1; i < first; ++i) g_hiddenCrumbs.push_back(all[i].path);
    if (first > 0) g_hiddenCrumbs.insert(g_hiddenCrumbs.begin(), L"\x01");   // marker for This PC
    float x = boxLeft + 2;
    if (first > 0) {
        Crumb ov{L"…", L"", R(x, 0, x + 28, 0), {}};
        g_crumbs.push_back(ov);   // overflow marker, index 0 when present
        x += 28;
    }
    for (size_t i = first; i < all.size(); ++i) {
        Crumb c = all[i];
        c.rc = R(x, 0, x + widths[i], 0);
        x += widths[i];
        c.arrow = R(x, 0, x + arrowW, 0);
        x += arrowW;
        g_crumbs.push_back(c);
    }
}

static void PaintToolbar() {
    float top = kTitleH, bottom = kTitleH + kToolH;
    g_cv.Fill(R(0, top, g_W, bottom), MainColor());
    Pane& t = T();
    float cy = (top + bottom) / 2, bh = 32;
    float x = 10;
    if (g_config.showNavButtons) {
        DrawIconButton(ZBack, R(x, cy - bh / 2, x + 34, cy + bh / 2), 0xE72B, !t.back.empty()); x += 36;
        DrawIconButton(ZFwd, R(x, cy - bh / 2, x + 34, cy + bh / 2), 0xE72A, !t.fwd.empty()); x += 36;
        DrawIconButton(ZUp, R(x, cy - bh / 2, x + 34, cy + bh / 2), 0xE74A, !t.path.empty()); x += 36;
        DrawIconButton(ZRefresh, R(x, cy - bh / 2, x + 34, cy + bh / 2), 0xE72C, true); x += 42;
    }

    float menuW = 34;
    float searchW = std::clamp(g_W * 0.22f, 170.0f, 320.0f);
    float right = g_W - 10;
    D2D1_RECT_F menu = R(right - menuW, cy - bh / 2, right, cy + bh / 2);
    DrawIconButton(ZMenu, menu, 0xE712, true);
    right -= menuW + 4;
    // preview panel toggle
    {
        D2D1_RECT_F pr = R(right - 34, cy - bh / 2, right, cy + bh / 2);
        AddZone(ZPreviewToggle, -1, pr);
        if (g_config.showPreview) g_cv.FillRound(pr, 6, Alpha(g_theme.accent, 0.18f));
        else if (Hot(ZPreviewToggle)) g_cv.FillRound(pr, 6, g_theme.hover);
        // drawn icon: a page with a panel on the right
        float cx = (pr.left + pr.right) / 2;
        D2D1_RECT_F ic = R(cx - 8, cy - 6.5f, cx + 8, cy + 6.5f);
        D2D1_COLOR_F c = g_config.showPreview ? g_theme.accent : g_theme.text;
        g_cv.StrokeRound(ic, 2, c, 1.2f);
        g_cv.Fill(R(cx + 2, cy - 6, cx + 3.2f, cy + 6), c);
        right -= 34 + 6;
    }
    // view switch: dual pane / single pane / grid
    if (g_config.showViewSwitch) {
        float w = 30;
        D2D1_RECT_F seg = R(right - 5 * w - 4, cy - 15, right, cy + 15);
        g_cv.FillRound(seg, 7, g_theme.surface);
        for (int i = 0; i < 5; ++i) {
            D2D1_RECT_F r = R(seg.left + 2 + i * w, seg.top + 2, seg.left + 2 + (i + 1) * w, seg.bottom - 2);
            AddZone(ZViewSwitch, i, r);
            bool on = (i == 0 && DualMode() && t.viewMode == ViewList) || (i == 1 && !DualMode() && t.viewMode == ViewList) ||
                      (i == 2 && t.viewMode == ViewGrid) || (i == 3 && t.viewMode == ViewSpace) || (i == 4 && t.viewMode == ViewPhotos);
            if (on) g_cv.FillRound(r, 5, Alpha(g_theme.accent, 0.22f));
            else if (Hot(ZViewSwitch, i)) g_cv.FillRound(r, 5, g_theme.hover);
            D2D1_COLOR_F c = on ? g_theme.accent : g_theme.subtext;
            float cx = (r.left + r.right) / 2, ccy = (r.top + r.bottom) / 2;
            if (i == 0) {
                g_cv.StrokeRound(R(cx - 8, ccy - 6, cx - 1, ccy + 6), 1.5f, c, 1.2f);
                g_cv.StrokeRound(R(cx + 1, ccy - 6, cx + 8, ccy + 6), 1.5f, c, 1.2f);
            } else if (i == 1) {
                g_cv.StrokeRound(R(cx - 8, ccy - 6, cx + 8, ccy + 6), 1.5f, c, 1.2f);
                for (int k = 0; k < 3; ++k) g_cv.Fill(R(cx - 5, ccy - 3 + k * 3, cx + 5, ccy - 2 + k * 3), c);
            } else if (i == 2) {
                for (int a = 0; a < 2; ++a)
                    for (int b = 0; b < 2; ++b) g_cv.StrokeRound(R(cx - 7 + a * 8, ccy - 7 + b * 8, cx - 1 + a * 8, ccy - 1 + b * 8), 1.2f, c, 1.2f);
            } else if (i == 4) {
                // photos: a picture with a mountain and the sun
                g_cv.StrokeRound(R(cx - 8, ccy - 6, cx + 8, ccy + 6), 1.5f, c, 1.2f);
                ID2D1PathGeometry* mt = nullptr;
                if (SUCCEEDED(d2d->CreatePathGeometry(&mt))) {
                    ID2D1GeometrySink* sk = nullptr;
                    if (SUCCEEDED(mt->Open(&sk))) {
                        sk->BeginFigure(D2D1::Point2F(cx - 6.5f, ccy + 4.5f), D2D1_FIGURE_BEGIN_FILLED);
                        sk->AddLine(D2D1::Point2F(cx - 2, ccy - 1));
                        sk->AddLine(D2D1::Point2F(cx + 1, ccy + 2));
                        sk->AddLine(D2D1::Point2F(cx + 3, ccy));
                        sk->AddLine(D2D1::Point2F(cx + 6.5f, ccy + 4.5f));
                        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
                        sk->Close();
                        sk->Release();
                        g_cv.br->SetColor(c);
                        g_rt->FillGeometry(mt, g_cv.br);
                    }
                    mt->Release();
                }
                g_cv.Circle(cx + 3.5f, ccy - 3, 1.5f, c);
            } else {
                // treemap: one big block and a few smaller ones
                g_cv.FillRound(R(cx - 8, ccy - 6, cx, ccy + 6), 1.2f, Alpha(c, 0.85f));
                g_cv.FillRound(R(cx + 1, ccy - 6, cx + 8, ccy - 0.5f), 1.2f, Alpha(c, 0.6f));
                g_cv.FillRound(R(cx + 1, ccy + 0.5f, cx + 4, ccy + 6), 1.0f, Alpha(c, 0.45f));
                g_cv.FillRound(R(cx + 5, ccy + 0.5f, cx + 8, ccy + 6), 1.0f, Alpha(c, 0.35f));
            }
        }
        right = seg.left - 8;
    }
    g_rcSearchBox = R(right - searchW, cy - 16, right, cy + 16);
    right -= searchW + 8;
    g_rcPathBox = R(x, cy - 16, right, cy + 16);

    // path box
    float rad = std::min(8.0f, g_theme.radius + 2);
    bool pathFocus = g_focus == Focus::Path;
    g_cv.FillRound(g_rcPathBox, rad, pathFocus ? g_theme.surfaceStrong : g_theme.surface);
    if (pathFocus) g_cv.StrokeRound(g_rcPathBox, rad, Alpha(g_theme.accent, 0.9f), 1.2f);
    else if (Hot(ZPathBox) || Hot(ZCrumb) || Hot(ZCrumbArrow) || Hot(ZCrumbOverflow)) g_cv.StrokeRound(g_rcPathBox, rad, g_theme.divider, 1);
    AddZone(ZPathBox, -1, g_rcPathBox);
    if (pathFocus) {
        D2D1_RECT_F tb = R(g_rcPathBox.left + 12, g_rcPathBox.top, g_rcPathBox.right - 10, g_rcPathBox.bottom);
        g_pathInput.Draw(g_cv, g_fInput, tb, g_theme.text, Alpha(g_theme.accent, 0.35f), g_theme.text, true);
    } else {
        BuildCrumbs(g_rcPathBox.left, g_rcPathBox.right);
        D2D1_RECT_F clip = R(g_rcPathBox.left + 1, g_rcPathBox.top, g_rcPathBox.right - 1, g_rcPathBox.bottom);
        g_rt->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        float ct = g_rcPathBox.top + 3, cb = g_rcPathBox.bottom - 3;
        for (int i = 0; i < (int)g_crumbs.size(); ++i) {
            Crumb& c = g_crumbs[i];
            c.rc.top = c.arrow.top = ct;
            c.rc.bottom = c.arrow.bottom = cb;
            bool overflow = c.label == L"…" && c.path.empty() && !g_hiddenCrumbs.empty() && i == 0;
            if (overflow) {
                AddZone(ZCrumbOverflow, i, c.rc);
                if (Hot(ZCrumbOverflow, i)) g_cv.FillRound(c.rc, 5, g_theme.hover);
                g_cv.Glyph(0xE76B, g_fIconSmall, c.rc, g_theme.subtext);
                continue;
            }
            AddZone(ZCrumb, i, c.rc);
            if (Hot(ZCrumb, i)) g_cv.FillRound(c.rc, 5, g_theme.hover);
            bool last = i + 1 == (int)g_crumbs.size();
            if (c.label == L"This PC" && c.path.empty()) g_cv.Glyph(0xE7F8, g_fIcon, c.rc, last ? g_theme.text : g_theme.subtext);
            else g_cv.Text(c.label, last ? g_fUiSemi : g_fUi, R(c.rc.left + 8, c.rc.top, c.rc.right - 6, c.rc.bottom), last ? g_theme.text : g_theme.subtext);
            AddZone(ZCrumbArrow, i, c.arrow);
            if (Hot(ZCrumbArrow, i)) g_cv.FillRound(c.arrow, 5, g_theme.hover);
            g_cv.Glyph(0xE974, g_fIconSmall, c.arrow, Alpha(g_theme.subtext, 0.85f));
        }
        g_rt->PopAxisAlignedClip();
        // Git badge for repositories
        if (g_folderGit.isRepo && _wcsicmp(g_folderGit.folder.c_str(), t.path.c_str()) == 0 && !g_crumbs.empty()) {
            std::wstring txt = g_folderGit.branch;
            if (g_folderGit.changed > 0 || g_folderGit.untracked > 0) txt += L"  \x2022 " + std::to_wstring(g_folderGit.changed + g_folderGit.untracked);
            float tw = MeasureWidth(txt, g_fSmall) + 34;
            float lastRight = g_crumbs.back().arrow.right;
            if (g_rcPathBox.right - tw - 6 > lastRight) {
                D2D1_RECT_F b = R(g_rcPathBox.right - tw - 6, g_rcPathBox.top + 6, g_rcPathBox.right - 6, g_rcPathBox.bottom - 6);
                bool dirty = g_folderGit.changed > 0 || g_folderGit.untracked > 0;
                D2D1_COLOR_F c = dirty ? Rgb(0xF5A524) : Rgb(0x30A46C);
                g_cv.FillRound(b, (b.bottom - b.top) / 2, Alpha(c, 0.16f));
                g_cv.Glyph(0xE8D0, g_fIconSmall, R(b.left + 6, b.top, b.left + 22, b.bottom), c);
                g_cv.Text(txt, g_fSmall, R(b.left + 24, b.top, b.right - 6, b.bottom), g_theme.text);
            }
        }
    }

    // search box
    bool sFocus = g_focus == Focus::Search;
    g_cv.FillRound(g_rcSearchBox, rad, sFocus ? g_theme.surfaceStrong : g_theme.surface);
    if (sFocus) g_cv.StrokeRound(g_rcSearchBox, rad, Alpha(g_theme.accent, 0.9f), 1.2f);
    else if (Hot(ZSearch)) g_cv.StrokeRound(g_rcSearchBox, rad, g_theme.divider, 1);
    AddZone(ZSearch, -1, g_rcSearchBox);
    g_cv.Glyph(0xE721, g_fIconSmall, R(g_rcSearchBox.left + 8, g_rcSearchBox.top, g_rcSearchBox.left + 28, g_rcSearchBox.bottom),
               sFocus ? g_theme.accent : g_theme.subtext);
    D2D1_RECT_F stb = R(g_rcSearchBox.left + 32, g_rcSearchBox.top, g_rcSearchBox.right - 30, g_rcSearchBox.bottom);
    if (t.filter.text.empty() && !sFocus) {
        g_cv.Text(!t.changedLabel.empty() && t.searchActive ? std::wstring(L"Changed " + t.changedLabel + L" — Esc to go back")
                  : t.dupes && t.searchActive ? std::wstring(PaneTitle(t) + L" — Esc to go back")
                  : t.path.empty() ? std::wstring(L"Search all drives") : L"Search " + PaneTitle(t), g_fUi, stb, Alpha(g_theme.subtext, 0.8f));
        g_cv.Text(L"Ctrl+K", g_fSmallRight, R(stb.left, stb.top, g_rcSearchBox.right - 10, stb.bottom), Alpha(g_theme.subtext, 0.55f));
    } else {
        t.filter.Draw(g_cv, g_fInput, stb, g_theme.text, Alpha(g_theme.accent, 0.35f), g_theme.text, sFocus);
        if (!t.filter.text.empty()) {
            D2D1_RECT_F cr = R(g_rcSearchBox.right - 28, g_rcSearchBox.top + 5, g_rcSearchBox.right - 6, g_rcSearchBox.bottom - 5);
            AddZone(ZSearchClear, -1, cr);
            if (Hot(ZSearchClear)) g_cv.FillRound(cr, 5, g_theme.hover);
            g_cv.Glyph(0xE711, g_fIconSmall, cr, g_theme.subtext);
        }
    }
}

// ============================================================ sidebar
// Sections: 0 pinned, 1 drives, 2 tags, 3 recent, 4 saved searches, 5 network. Order and collapsed state are saved in config.
constexpr int kSideSections = 6;
static const wchar_t* kSideId[kSideSections] = {L"pinned", L"drives", L"tags", L"recent", L"saved", L"network"};
static const wchar_t* kSideLabel[kSideSections] = {L"PINNED", L"DRIVES", L"TAGS", L"RECENT", L"SAVED SEARCHES", L"NETWORK"};
static std::vector<int> SidebarOrder() {
    std::vector<int> order;
    for (auto& id : g_config.sidebarOrder)
        for (int i = 0; i < kSideSections; ++i)
            if (id == kSideId[i] && std::find(order.begin(), order.end(), i) == order.end()) order.push_back(i);
    // a section new since the order was saved goes where it would be by default (network right after drives)
    for (int i : {0, 1, 5, 2, 4, 3}) {
        if (std::find(order.begin(), order.end(), i) != order.end()) continue;
        auto drives = std::find(order.begin(), order.end(), 1);
        if (i == 5 && drives != order.end()) order.insert(drives + 1, i);
        else order.push_back(i);
    }
    return order;
}
static void SetSidebarOrder(const std::vector<int>& order) {
    g_config.sidebarOrder.clear();
    for (int i : order) g_config.sidebarOrder.push_back(kSideId[i]);
    ConfigSave();
}
static bool SideCollapsed(int i) {
    for (auto& id : g_config.sidebarCollapsed) if (id == kSideId[i]) return true;
    return false;
}
static void ToggleSidebarSection(int i) {
    if (i < 0 || i >= kSideSections) return;
    auto& v = g_config.sidebarCollapsed;
    auto it = std::find(v.begin(), v.end(), std::wstring(kSideId[i]));
    if (it != v.end()) v.erase(it); else v.push_back(kSideId[i]);
    ConfigSave();
}
// Drives follow the order the user dragged them into; new drives go at the end in letter order.
static void SortDrives(std::vector<DriveInfo>& drives) {
    auto rank = [&](const DriveInfo& d) {
        for (size_t i = 0; i < g_config.driveOrder.size(); ++i)
            if (_wcsicmp(g_config.driveOrder[i].c_str(), d.root.c_str()) == 0) return (int)i;
        return 1000 + (int)towupper(d.root.empty() ? L'Z' : d.root[0]);
    };
    std::stable_sort(drives.begin(), drives.end(), [&](const DriveInfo& a, const DriveInfo& b) { return rank(a) < rank(b); });
}
// Sidebar drag-to-reorder: what is being dragged and where it would land
struct SideDrag { ZoneKind kind = ZNone; int from = -1; int to = -1; float lineY = -1; };
static SideDrag g_sideDrag;
static int SideItemCount(ZoneKind k) {
    switch (k) {
        case ZSidePin: return (int)g_config.pins.size();
        case ZSideDrive: return (int)g_drives.size();
        case ZSideTag: return (int)g_config.tags.size();
        case ZSideSaved: return (int)g_config.savedSearches.size();
        case ZSideSection: return kSideSections;
        default: return 0;
    }
}
static bool SideReorderable(ZoneKind k) { return k == ZSidePin || k == ZSideDrive || k == ZSideTag || k == ZSideSaved || k == ZSideSection; }
template <class V> static void MoveElem(V& v, int from, int to) {
    if (from < 0 || from >= (int)v.size() || to < 0 || to > (int)v.size()) return;
    auto e = std::move(v[from]);
    v.erase(v.begin() + from);
    if (to > from) --to;
    v.insert(v.begin() + to, std::move(e));
}
// Moves item `from` so it lands before position `to` (0..count) of the same list.
static void SideMove(ZoneKind k, int from, int to) {
    if (from == to || from + 1 == to) return;
    switch (k) {
        case ZSidePin: MoveElem(g_config.pins, from, to); break;
        case ZSideTag: MoveElem(g_config.tags, from, to); break;
        case ZSideSaved: MoveElem(g_config.savedSearches, from, to); break;
        case ZSideDrive: {
            MoveElem(g_drives, from, to);
            g_config.driveOrder.clear();
            for (auto& d : g_drives) g_config.driveOrder.push_back(d.root);
            break;
        }
        case ZSideSection: {   // from/to are positions in the displayed order
            auto order = SidebarOrder();
            MoveElem(order, from, to);
            SetSidebarOrder(order);
            Redraw();
            return;
        }
        default: return;
    }
    ConfigSave();
    Redraw();
}

// ============================================================ command bar (New, Cut, Copy, Paste, Rename, Delete, Sort, View …)
enum CmdId { CmdNew, CmdCut, CmdCopy, CmdPaste, CmdRename, CmdDelete, CmdSort, CmdView, CmdFilter, CmdChanged, CmdTools, CmdUndo, CmdSelectAll, CmdProps, CmdCount };
static std::wstring g_cmdTip;
static D2D1_RECT_F g_cmdTipAt{};


static void PaintCommandBar() {
    float top = kTitleH + kToolH, bottom = top + kCmdH;
    g_cv.Fill(R(0, top, g_W, bottom), MainColor());
    g_cv.Fill(R(0, bottom - 0.5f, g_W, bottom + 0.5f), g_theme.divider);
    g_cmdTip.clear();
    Pane& t = T();
    bool folder = !t.path.empty() && !DriveView(t) && t.archive.empty();
    bool writable = folder && !t.searchActive && t.tagFilter.empty();
    size_t nsel = SelectedCount(t);
    bool anySel = nsel > 0 && !DriveView(t);
    struct B { CmdId id; wchar_t glyph; const wchar_t* label; bool enabled; bool menu; bool accent; };
    std::vector<B> left = {
        {CmdNew, 0xE710, L"New", writable, true, true},
        {CmdCut, 0xE8C6, L"Cut", anySel && t.archive.empty(), false, false},
        {CmdCopy, 0xE8C8, L"Copy", anySel, false, false},
        {CmdPaste, 0xE77F, L"Paste", writable && ClipboardHasFiles(), false, false},
        {CmdRename, 0xE8AC, L"Rename", anySel && t.archive.empty(), false, false},
        {CmdDelete, 0xE74D, L"Delete", anySel && t.archive.empty(), false, false},
        {CmdSort, 0xE8CB, L"Sort", !t.view.empty() && t.viewMode != ViewSpace, true, false},
        {CmdView, 0xE8A9, L"View", true, true, false},
        {CmdFilter, 0xE71C, L"Filter", !DriveView(t), true, false},
        {CmdChanged, 0xE81C, L"Changed", true, true, false},
        {CmdTools, 0xE90F, L"Tools", true, true, TB().compare || (t.dupes && t.searchActive)},
    };
    std::vector<B> right = {
        {CmdUndo, 0xE7A7, L"Undo", !g_undo.empty(), false, false},
        {CmdSelectAll, 0xE8B3, L"Select all", !t.view.empty() && !DriveView(t), false, false},
        {CmdProps, 0xE946, L"Properties", folder || anySel, false, false},
    };
    // separators after these
    auto sepAfter = [](CmdId id) { return id == CmdNew || id == CmdDelete || id == CmdView; };
    auto width = [&](const B& b, bool labels) {
        float w = labels ? 12 + 16 + 7 + MeasureWidth(b.label, g_fUi) + 12 : 36;
        if (b.menu) w += labels ? 14 : 10;
        return w;
    };
    float avail = g_W - 20;
    float need = 0;
    for (auto& b : left) need += width(b, true) + 2 + (sepAfter(b.id) ? 13 : 0);
    for (auto& b : right) need += width(b, true) + 2;
    bool labels = need + 40 < avail;
    // with less room, the right-hand group keeps icons only first
    bool rightLabels = labels;
    if (!labels) {
        float n2 = 0;
        for (auto& b : left) n2 += width(b, true) + 2 + (sepAfter(b.id) ? 13 : 0);
        for (auto& b : right) n2 += width(b, false) + 2;
        labels = n2 + 40 < avail;
    }
    float cy = (top + bottom) / 2, bh = 32;
    auto draw = [&](const B& b, float x, bool lab) {
        float w = width(b, lab);
        D2D1_RECT_F r = R(x, cy - bh / 2, x + w, cy + bh / 2);
        AddZone(ZCmd, b.id, r);
        bool hot = b.enabled && Hot(ZCmd, b.id);
        D2D1_COLOR_F ink = b.enabled ? g_theme.text : Alpha(g_theme.subtext, 0.45f);
        if (hot) g_cv.FillRound(r, 6, g_theme.hover);
        if (b.accent && b.enabled && !hot) g_cv.FillRound(r, 6, Alpha(g_theme.accent, 0.14f));
        float gx = lab ? r.left + 10 : (b.menu ? r.left + 4 : r.left + 8);
        D2D1_COLOR_F gc = b.accent && b.enabled ? g_theme.accent : b.id == CmdDelete && b.enabled ? Mix(ink, Rgb(0xE5484D), 0.35f) : ink;
        g_cv.Glyph(b.glyph, g_fIcon, R(gx, r.top, gx + 20, r.bottom), gc);
        if (lab) g_cv.Text(b.label, g_fUi, R(gx + 24, r.top, r.right - (b.menu ? 18 : 6), r.bottom), ink);
        if (b.menu) g_cv.Glyph(0xE70D, g_fIconSmall, R(r.right - (lab ? 20 : 14), r.top + 1, r.right - (lab ? 6 : 2), r.bottom), Alpha(ink, 0.8f));
        if (!lab && hot) { g_cmdTip = b.label; g_cmdTipAt = r; }
        return w;
    };
    float x = 10;
    for (auto& b : left) {
        x += draw(b, x, labels) + 2;
        if (sepAfter(b.id)) { g_cv.Fill(R(x + 5, cy - 10, x + 6, cy + 10), g_theme.divider); x += 13; }
    }
    float rw = 0;
    for (auto& b : right) rw += width(b, rightLabels) + 2;
    float rx = std::max(x + 8, g_W - 10 - rw);
    for (auto& b : right) rx += draw(b, rx, rightLabels) + 2;
    // selection summary in the gap ("3 selected")
    if (nsel > 0 && rx - rw - x > 120 && labels) {
        float gapL = x + 8, gapR = g_W - 10 - rw - 8;
        if (gapR - gapL > 90)
            g_cv.Text(WithCommas(nsel) + (nsel == 1 ? L" selected" : L" selected"), g_fSmallRight, R(gapL, top, gapR, bottom), Alpha(g_theme.subtext, 0.8f));
    }
}

static void PaintCommandTip() {
    if (g_cmdTip.empty()) return;
    float w = MeasureWidth(g_cmdTip, g_fSmall) + 16;
    float cx = (g_cmdTipAt.left + g_cmdTipAt.right) / 2;
    D2D1_RECT_F r = R(std::max(4.0f, cx - w / 2), g_cmdTipAt.bottom + 6, 0, g_cmdTipAt.bottom + 28);
    r.right = r.left + w;
    D2D1_COLOR_F bg = g_theme.surfaceStrong;
    bg.a = 1;
    g_cv.FillRound(r, 5, bg);
    g_cv.StrokeRound(r, 5, g_theme.divider, 1);
    g_cv.Text(g_cmdTip, g_fSmall, R(r.left + 8, r.top, r.right - 4, r.bottom), g_theme.text);
}

static POINT CmdMenuPoint(CmdId id) {
    for (auto& z : g_zones)
        if (z.kind == ZCmd && z.idx == id) {
            POINT pt{(LONG)(z.rc.left * g_scale), (LONG)((z.rc.bottom + 2) * g_scale)};
            ClientToScreen(g_hwnd, &pt);
            return pt;
        }
    POINT pt{0, 0};
    GetCursorPos(&pt);
    return pt;
}

static void ToggleGrid();
static void ToggleSpace();
static void ChangedMenu(POINT pt);
static void FocusFilterMenu(POINT pt);
static void BeginRename();

static void SetSort(Pane& t, int col, bool desc) {
    t.sortColumn = col;
    t.sortDescending = desc;
    g_config.sortColumn = col;
    g_config.sortDescending = desc;
    ConfigSave();
    SaveFolderView(t);
    BuildView(t);
    Redraw();
}

static void ToolsMenu(POINT pt);

static void CommandClicked(int id) {
    Pane& t = T();
    switch (id) {
        case CmdTools: ToolsMenu(CmdMenuPoint(CmdTools)); break;
        case CmdNew: {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING, 1, L"Folder\tCtrl+Shift+N");
            AppendMenuW(m, MF_STRING, 2, L"Text document");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING, 3, L"New tab\tCtrl+T");
            MenuIcon(m, 1, 0xE8F4);
            MenuIcon(m, 2, 0xE8A5);
            MenuIcon(m, 3, 0xE710);
            POINT pt = CmdMenuPoint(CmdNew);
            UINT c = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
            DestroyMenu(m);
            if (c == 1) NewFolder();
            else if (c == 2) NewTextFile();
            else if (c == 3) AddTab(t.path, true, g_active + 1, nullptr, 0);
            break;
        }
        case CmdCut: DoCopyCut(true); break;
        case CmdCopy: DoCopyCut(false); break;
        case CmdPaste: DoPaste(t.path); break;
        case CmdRename: SetFocusTo(Focus::List); BeginRename(); break;
        case CmdDelete: DoDelete(GetKeyState(VK_SHIFT) < 0); break;
        case CmdSort: {
            HMENU m = CreatePopupMenu();
            const wchar_t* names[] = {L"Name", L"Size", L"Date modified", L"Type"};
            for (int c = 0; c < ColCount; ++c) AppendMenuW(m, MF_STRING | (t.sortColumn == c ? MF_CHECKED : 0), 1 + c, names[c]);
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING | (!t.sortDescending ? MF_CHECKED : 0), 10, L"Ascending");
            AppendMenuW(m, MF_STRING | (t.sortDescending ? MF_CHECKED : 0), 11, L"Descending");
            POINT pt = CmdMenuPoint(CmdSort);
            UINT c = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
            DestroyMenu(m);
            if (c >= 1 && c <= (UINT)ColCount) SetSort(t, (int)c - 1, t.sortColumn == (int)c - 1 ? t.sortDescending : (c - 1 == ColModified || c - 1 == ColSize));
            else if (c == 10 || c == 11) SetSort(t, t.sortColumn, c == 11);
            break;
        }
        case CmdView: {
            HMENU m = CreatePopupMenu();
            AppendMenuW(m, MF_STRING | (t.viewMode == ViewList ? MF_CHECKED : 0), 1, L"Details");
            AppendMenuW(m, MF_STRING | (t.viewMode == ViewGrid ? MF_CHECKED : 0), 2, L"Large icons (grid)\tCtrl+Shift+G");
            AppendMenuW(m, MF_STRING | (t.viewMode == ViewPhotos ? MF_CHECKED : 0), 12, L"Photos\tCtrl+Shift+I");
            AppendMenuW(m, MF_STRING | (t.viewMode == ViewSpace ? MF_CHECKED : 0), 3, L"What's using space\tCtrl+Shift+S");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            HMENU split = SplitMenu();
            AppendMenuW(m, MF_POPUP | (DualMode() ? MF_CHECKED : 0), (UINT_PTR)split, L"Split screen");
            AppendMenuW(m, MF_STRING | (g_config.showPreview ? MF_CHECKED : 0), 5, L"Preview panel\tCtrl+P");
            AppendMenuW(m, MF_STRING | (g_config.showSidebar ? MF_CHECKED : 0), 6, L"Sidebar\tCtrl+B");
            AppendMenuW(m, MF_STRING | (g_config.showStatusBar ? MF_CHECKED : 0), 7, L"Status bar");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING | (g_config.showHidden ? MF_CHECKED : 0), 8, L"Hidden items\tCtrl+H");
            AppendMenuW(m, MF_STRING | (g_config.showExtensions ? MF_CHECKED : 0), 9, L"File name extensions");
            AppendMenuW(m, MF_STRING | (g_config.stackVersions ? MF_CHECKED : 0), 10, L"Stack file versions");
            AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(m, MF_STRING | (g_config.showCommandBar ? MF_CHECKED : 0), 11, L"Command bar");
            POINT pt = CmdMenuPoint(CmdView);
            UINT c = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
            DestroyMenu(m);
            auto rebuildAll = [] { for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) BuildView(pn); };
            if (SplitMenuCommand(c)) break;
            switch (c) {
                case 1:
                    if (t.viewMode == ViewSpace) ToggleSpace();
                    else if (t.viewMode == ViewGrid) ToggleGrid();
                    else if (t.viewMode == ViewPhotos) TogglePhotos();
                    break;
                case 12: if (t.viewMode == ViewSpace) ToggleSpace(); if (t.viewMode != ViewPhotos) TogglePhotos(); break;
                case 2: if (t.viewMode == ViewSpace) ToggleSpace(); if (t.viewMode != ViewGrid) ToggleGrid(); break;
                case 3: if (t.viewMode != ViewSpace) ToggleSpace(); break;
                case 4: ToggleDual(); break;
                case 5: TogglePreview(); break;
                case 6: g_config.showSidebar = !g_config.showSidebar; ConfigSave(); break;
                case 7: g_config.showStatusBar = !g_config.showStatusBar; ConfigSave(); break;
                case 8: g_config.showHidden = !g_config.showHidden; ConfigSave(); rebuildAll(); break;
                case 9: g_config.showExtensions = !g_config.showExtensions; ConfigSave(); break;
                case 10: g_config.stackVersions = !g_config.stackVersions; ConfigSave(); rebuildAll(); break;
                case 11: g_config.showCommandBar = !g_config.showCommandBar; ConfigSave();
                         SetStatus(g_config.showCommandBar ? L"" : L"Command bar hidden — bring it back from ⋯ → View, or Settings → Layout"); break;
            }
            break;
        }
        case CmdFilter: FocusFilterMenu(CmdMenuPoint(CmdFilter)); break;
        case CmdChanged: ChangedMenu(CmdMenuPoint(CmdChanged)); break;
        case CmdUndo: Undo(); break;
        case CmdSelectAll: for (int v : t.view) t.sel[v] = 1; break;
        case CmdProps: {
            auto paths = SelectedPaths(t);
            if (paths.empty() && !t.path.empty()) paths.push_back(t.path);
            if (!paths.empty()) ShowProperties(g_hwnd, paths);
            break;
        }
    }
    Redraw();
}

// ---- drives: safely removing them, and their health (storage.cpp does the asking)
static std::map<std::wstring, DriveExtra> g_driveExtra;   // by root ("G:\\")
static DWORD g_storageAskedAt = 0;
static std::set<std::wstring> g_ejecting;
static const DriveExtra* ExtraOf(const std::wstring& root) {
    auto it = g_driveExtra.find(root);
    return it == g_driveExtra.end() ? nullptr : &it->second;
}
static std::wstring DriveHealthLine(const DriveInfo& d, const DriveExtra& x) {
    std::wstring s = x.model.empty() ? DriveDisplayName(d) : x.model;
    if (!x.bus.empty()) s += L"  \x00B7  " + x.bus;
    if (x.health == 0) s += L"  \x00B7  Healthy";
    else if (x.health == 1) s += L"  \x00B7  Warning: " + x.healthWhy;
    else if (x.health == 2) s += L"  \x00B7  Failing: " + x.healthWhy;
    if (x.tempC >= 0) s += L"  \x00B7  " + std::to_wstring(x.tempC) + L"\x00B0" L"C";
    if (x.wornPct >= 0) s += L"  \x00B7  " + std::to_wstring(x.wornPct) + L"% worn";
    return s;
}
static void EjectDrive(const std::wstring& root);
static void PreviewReleaseForEject();   // preview section: closes the Windows preview handler (it can hold a file open)

static void PaintSidebar() {
    float top = ChromeTop(), bottom = g_H - (g_config.showStatusBar ? kStatusH : 0);
    float vis = SidebarW(), w = g_config.sidebarWidth;   // (vis < w while it slides in or out)
    g_rcSidebar = R(0, top, vis, bottom);
    g_cv.Fill(g_rcSidebar, SidebarColor());
    AddZone(ZSideSplitter, -1, R(vis - kSplitW / 2, top, vis + kSplitW / 2, bottom));
    if (g_drag == Drag::Splitter || Hot(ZSideSplitter)) g_cv.Fill(R(vis - 1, top, vis + 1, bottom), Alpha(g_theme.accent, 0.6f));
    else g_cv.Fill(R(vis - 0.5f, top, vis + 0.5f, bottom), g_theme.divider);

    g_rt->PushAxisAlignedClip(R(0, top, std::max(0.0f, vis - 1), bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    D2D1_MATRIX_3X2_F oldTransform;
    g_rt->GetTransform(&oldTransform);
    if (vis < w) g_rt->SetTransform(D2D1::Matrix3x2F::Translation(vis - w, 0) * oldTransform);
    float y = top + 8 - g_sideScroll;
    const Pane& t = T();
    auto rowBg = [&](const D2D1_RECT_F& r, bool current, bool hot) {
        if (current) {
            g_cv.FillRound(r, 6, Alpha(g_theme.accent, 0.16f));
            g_cv.FillRound(R(r.left, r.top + 8, r.left + 3, r.bottom - 8), 1.5f, g_theme.accent);
        } else if (hot) {
            g_cv.FillRound(r, 6, g_theme.hover);
        }
    };
    // This PC
    {
        D2D1_RECT_F r = R(8, y, w - 8, y + 32);
        AddZone(ZSideThisPC, -1, r);
        rowBg(r, t.path.empty(), Hot(ZSideThisPC));
        g_cv.Glyph(0xE7F8, g_fIcon, R(r.left + 8, r.top, r.left + 30, r.bottom), g_theme.accent);
        g_cv.Text(L"This PC", g_fUi, R(r.left + 38, r.top, r.right - 8, r.bottom), g_theme.text);
        y += 36;
    }
    // Section headers carry their display position in the zone's pane field (used for dragging sections)
    int sectionPos = 0;
    auto section = [&](int idx) {
        D2D1_RECT_F r = R(8, y, w - 8, y + 26);
        AddZone(ZSideSection, idx, r);
        bool dragging = g_sideDrag.kind == ZSideSection && g_sideDrag.from == sectionPos;
        if (dragging) g_cv.FillRound(r, 6, Alpha(g_theme.accent, 0.12f));
        g_cv.Text(kSideLabel[idx], g_fSection, R(20, y, w - 30, y + 26), Hot(ZSideSection, idx) || dragging ? g_theme.text : g_theme.subtext);
        g_cv.Glyph(SideCollapsed(idx) ? 0xE76C : 0xE70D, g_fIconSmall, R(w - 30, y, w - 12, y + 26), Alpha(g_theme.subtext, Hot(ZSideSection, idx) ? 1.0f : 0.5f));
        y += 26;
        return !SideCollapsed(idx);
    };
    auto dragDim = [&](ZoneKind k, int i) { return g_sideDrag.kind == k && g_sideDrag.from == i; };
    int folderIcon = FolderIconIndex();
    bool first = true;
    for (int sec : SidebarOrder()) {
        bool shown = sec == 0 || sec == 1 || (sec == 5 && !g_net.empty()) || (sec == 2 && g_config.sidebarTags && !g_config.tags.empty()) ||
                     (sec == 4 && g_config.sidebarSaved && !g_config.savedSearches.empty()) ||
                     (sec == 3 && g_config.sidebarRecent && !g_config.recentFolders.empty());
        if (!shown) { ++sectionPos; continue; }
        if (!first) y += 6;
        first = false;
        bool open = section(sec);
        ++sectionPos;
        if (!open) continue;
        if (sec == 0) {
            if (g_config.pins.empty()) {
                g_cv.Text(L"Right-click a folder → Pin", g_fSmall, R(20, y, w - 8, y + 26), Alpha(g_theme.subtext, 0.7f));
                y += 28;
            }
            for (int i = 0; i < (int)g_config.pins.size(); ++i) {
                const Pin& p = g_config.pins[i];
                D2D1_RECT_F r = R(8, y, w - 8, y + 32);
                AddZone(ZSidePin, i, r);
                bool cur = !t.path.empty() && _wcsicmp(t.path.c_str(), p.path.c_str()) == 0;
                rowBg(r, cur || dragDim(ZSidePin, i), Hot(ZSidePin, i));
                DrawItemIcon(folderIcon, r.left + 10, (r.top + r.bottom) / 2, 16);
                float textRight = r.right - (p.color ? 22 : 8);
                std::wstring name = p.name.empty() ? PathLeaf(p.path) : p.name;
                g_cv.Text(name, g_fUi, R(r.left + 38, r.top, textRight, r.bottom), g_theme.text);
                if (p.color) g_cv.Circle(r.right - 12, (r.top + r.bottom) / 2, 4, Rgb(p.color));
                y += 34;
            }
        } else if (sec == 1) {
            for (int i = 0; i < (int)g_drives.size(); ++i) {
                const DriveInfo& d = g_drives[i];
                if (d.type == DRIVE_REMOTE && !g_net.empty()) continue;   // listed under Network
                D2D1_RECT_F r = R(8, y, w - 8, y + 50);
                AddZone(ZSideDrive, i, r);
                bool cur = !t.path.empty() && t.path.size() >= 3 && _wcsnicmp(t.path.c_str(), d.root.c_str(), 3) == 0;
                rowBg(r, (cur && t.path.size() == 3) || dragDim(ZSideDrive, i), Hot(ZSideDrive, i));
                DrawItemIcon(d.icon, r.left + 10, r.top + 17, 16);
                const DriveExtra* ex = ExtraOf(d.root);
                float nameRight = r.right - 8;
                if (ex && ex->health >= 1) {
                    // a warning dot on the drive icon (yellow: warning, red: failing)
                    D2D1_COLOR_F dc = ex->health >= 2 ? Rgb(0xE5484D) : Rgb(0xF5A524);
                    g_cv.Circle(r.left + 25, r.top + 10, 4.5f, SidebarColor());
                    g_cv.Circle(r.left + 25, r.top + 10, 3.5f, dc);
                }
                if (ex && ex->ejectable && d.ready) {
                    // eject: a triangle over a bar
                    D2D1_RECT_F eb = R(r.right - 28, r.top + 4, r.right - 4, r.top + 28);
                    AddZone(ZSideEject, i, eb);
                    bool hotE = Hot(ZSideEject, i), busy = g_ejecting.count(d.root) != 0;
                    if (hotE) g_cv.FillRound(eb, 5, g_theme.hover);
                    D2D1_COLOR_F ec = busy ? g_theme.accent : Alpha(g_theme.text, hotE ? 0.95f : 0.55f);
                    float cx = (eb.left + eb.right) / 2, cy = (eb.top + eb.bottom) / 2;
                    ID2D1PathGeometry* tri = nullptr;
                    if (SUCCEEDED(d2d->CreatePathGeometry(&tri))) {
                        ID2D1GeometrySink* sk = nullptr;
                        if (SUCCEEDED(tri->Open(&sk))) {
                            sk->BeginFigure(D2D1::Point2F(cx, cy - 5), D2D1_FIGURE_BEGIN_FILLED);
                            sk->AddLine(D2D1::Point2F(cx + 5.5f, cy + 1));
                            sk->AddLine(D2D1::Point2F(cx - 5.5f, cy + 1));
                            sk->EndFigure(D2D1_FIGURE_END_CLOSED);
                            sk->Close();
                            sk->Release();
                            g_cv.br->SetColor(ec);
                            g_rt->FillGeometry(tri, g_cv.br);
                        }
                        tri->Release();
                    }
                    g_cv.FillRound(R(cx - 5.5f, cy + 3, cx + 5.5f, cy + 5), 0.8f, ec);
                    nameRight = eb.left - 4;
                    if (hotE) { g_cmdTip = busy ? L"Ejecting\x2026" : L"Eject " + DriveDisplayName(d); g_cmdTipAt = eb; }
                }
                if (ex && Hot(ZSideDrive, i) && (!ex->model.empty() || ex->health >= 0)) { g_cmdTip = DriveHealthLine(d, *ex); g_cmdTipAt = r; }
                g_cv.Text(DriveDisplayName(d), g_fUi, R(r.left + 38, r.top + 4, nameRight, r.top + 28), g_theme.text);
                if (d.ready && d.total) {
                    float used = 1.0f - (float)((double)d.freeBytes / (double)d.total);
                    D2D1_RECT_F bar = R(r.left + 38, r.top + 30, r.right - 10, r.top + 34);
                    g_cv.FillRound(bar, 2, g_theme.surfaceStrong);
                    D2D1_COLOR_F c = used > 0.9f ? Rgb(0xE5484D) : used > 0.8f ? Rgb(0xF5A524) : g_theme.accent;
                    g_cv.FillRound(R(bar.left, bar.top, bar.left + (bar.right - bar.left) * std::clamp(used, 0.02f, 1.0f), bar.bottom), 2, c);
                    g_cv.Text(FormatSize(d.freeBytes) + L" free of " + FormatSize(d.total), g_fSmall, R(r.left + 38, r.top + 34, r.right - 8, r.bottom - 1),
                              g_theme.subtext);
                } else {
                    g_cv.Text(L"Not ready", g_fSmall, R(r.left + 38, r.top + 30, r.right - 8, r.bottom - 4), g_theme.subtext);
                }
                y += 52;
            }
        } else if (sec == 5) {
            for (int i = 0; i < (int)g_net.size(); ++i) {
                const NetPlace& np = g_net[i];
                D2D1_RECT_F r = R(8, y, w - 8, y + 46);
                AddZone(ZSideNet, i, r);
                bool cur = !t.path.empty() && t.path.size() >= np.path.size() && _wcsnicmp(t.path.c_str(), np.path.c_str(), np.path.size()) == 0;
                rowBg(r, cur && NormalizeFolder(t.path).size() <= NormalizeFolder(np.path).size(), Hot(ZSideNet, i));
                // a network drive: a box with a cable under it
                float ix = r.left + 18, iy = r.top + 15;
                D2D1_COLOR_F ic = Alpha(g_theme.text, np.state == 1 ? 0.8f : 0.45f);
                g_cv.StrokeRound(R(ix - 8, iy - 6, ix + 8, iy + 3), 2, ic, 1.3f);
                g_cv.Fill(R(ix - 0.6f, iy + 3, ix + 0.6f, iy + 7), ic);
                g_cv.Fill(R(ix - 6, iy + 7, ix + 6, iy + 8.2f), ic);
                g_cv.Circle(ix + 4.5f, iy - 1.5f, 1.2f, ic);
                bool connecting = g_netConnecting.count(ToLower(np.path)) != 0;
                D2D1_COLOR_F dot = connecting ? g_theme.accent : np.state == 1 ? Rgb(0x30A46C) : np.state == 2 ? Rgb(0xE5484D) : g_theme.subtext;
                g_cv.Text(np.name, g_fUi, R(r.left + 38, r.top + 4, r.right - 8, r.top + 26), np.state == 1 ? g_theme.text : Alpha(g_theme.text, 0.7f));
                g_cv.Circle(r.left + 42, r.top + 34, 3.5f, dot);
                std::wstring sub = connecting ? L"Connecting\x2026" : np.state == 0 ? L"Checking\x2026" : np.state == 2 ? (np.disconnected ? L"Not connected" : L"Offline")
                                 : np.total ? FormatSize(np.freeBytes) + L" free of " + FormatSize(np.total) : std::wstring(L"Online");
                g_cv.Text(sub, g_fSmall, R(r.left + 50, r.top + 25, r.right - 8, r.bottom - 2), g_theme.subtext);
                if (Hot(ZSideNet, i) && !np.remote.empty()) {
                    g_cmdTip = np.remote + (np.state == 2 ? (np.disconnected ? L" \x2014 click to connect" : L" \x2014 can't be reached right now") : L"");
                    g_cmdTipAt = r;
                }
                y += 48;
            }
        } else if (sec == 2) {
            for (int i = 0; i < (int)g_config.tags.size(); ++i) {
                const TagDef& tg = g_config.tags[i];
                D2D1_RECT_F r = R(8, y, w - 8, y + 30);
                AddZone(ZSideTag, i, r);
                rowBg(r, t.tagFilter == tg.id || dragDim(ZSideTag, i), Hot(ZSideTag, i));
                g_cv.Circle(r.left + 18, (r.top + r.bottom) / 2, 5, Rgb(tg.color));
                g_cv.Text(tg.name, g_fUi, R(r.left + 38, r.top, r.right - 8, r.bottom), g_theme.text);
                y += 32;
            }
        } else if (sec == 4) {
            for (int i = 0; i < (int)g_config.savedSearches.size(); ++i) {
                const SavedSearch& ss = g_config.savedSearches[i];
                D2D1_RECT_F r = R(8, y, w - 8, y + 30);
                AddZone(ZSideSaved, i, r);
                bool cur = t.searchActive && t.searchQuery == ss.query && _wcsicmp(t.path.c_str(), ss.root.c_str()) == 0;
                rowBg(r, cur || dragDim(ZSideSaved, i), Hot(ZSideSaved, i));
                g_cv.Glyph(0xE721, g_fIcon, R(r.left + 8, r.top, r.left + 30, r.bottom), g_theme.accent);
                g_cv.Text(ss.name, g_fUi, R(r.left + 38, r.top, r.right - 8, r.bottom), g_theme.text);
                y += 32;
            }
        } else if (sec == 3) {
            for (int i = 0; i < (int)g_config.recentFolders.size() && i < 10; ++i) {
                const std::wstring& rp = g_config.recentFolders[i];
                D2D1_RECT_F r = R(8, y, w - 8, y + 30);
                AddZone(ZSideRecent, i, r);
                rowBg(r, false, Hot(ZSideRecent, i));
                // a drive root shows as "Data3 (F:)" rather than "F:"
                auto dn = rp.size() <= 3 ? g_driveNames.find(rp.size() == 2 ? rp + L"\\" : rp) : g_driveNames.end();
                bool isDrive = dn != g_driveNames.end();
                if (isDrive) {
                    int icon = -1;
                    for (auto& d : g_drives) if (_wcsicmp(d.root.c_str(), dn->first.c_str()) == 0) icon = d.icon;
                    DrawItemIcon(icon >= 0 ? icon : folderIcon, r.left + 10, (r.top + r.bottom) / 2, 16, 0.85f);
                } else {
                    DrawItemIcon(folderIcon, r.left + 10, (r.top + r.bottom) / 2, 16, 0.85f);
                }
                g_cv.Text(isDrive ? dn->second : PathLeaf(rp), g_fUi, R(r.left + 38, r.top, r.right - 8, r.bottom), g_theme.text);
                y += 32;
            }
        }
    }
    // insertion line while dragging
    if (g_sideDrag.kind != ZNone && g_sideDrag.lineY >= 0)
        g_cv.FillRound(R(12, g_sideDrag.lineY - 1.5f, w - 12, g_sideDrag.lineY + 1.5f), 1.5f, g_theme.accent);
    g_sideContentH = y + g_sideScroll - top + 8;
    g_rt->SetTransform(oldTransform);
    g_rt->PopAxisAlignedClip();
}

// ============================================================ file list
static const wchar_t* kColLabel[ColCount] = {L"Name", L"Size", L"Modified", L"Type"};

static void ComputeColumns(Pane& t, float left) {
    t.cols.clear();
    bool thisPC = DriveView(t);
    float avail = std::max(200.0f, t.rcList.right - left - 18);
    float w[ColCount];
    bool vis[ColCount];
    for (int c = 0; c < ColCount; ++c) {
        vis[c] = g_config.columnVisible[c] || c == ColName;
        w[c] = g_config.columnWidth[c];
        if (thisPC && c == ColModified) w[c] = std::max(w[c], 200.0f);
        if ((t.searchActive || !t.tagFilter.empty()) && c == ColType) w[c] = std::max(w[c], 260.0f);   // Location
    }
    // Fit narrow panes (dual-pane mode): shrink Name first, then drop Type, then Modified
    auto total = [&] { float s = 0; for (int c = 0; c < ColCount; ++c) if (vis[c]) s += w[c]; return s; };
    if (total() > avail) w[ColName] = std::max(150.0f, w[ColName] - (total() - avail));
    if (total() > avail && vis[ColType]) vis[ColType] = false;
    if (total() > avail) w[ColName] = std::max(150.0f, w[ColName] - (total() - avail));
    if (total() > avail && vis[ColModified]) w[ColModified] = std::max(110.0f, w[ColModified] - (total() - avail));
    if (total() > avail && vis[ColModified]) vis[ColModified] = false;
    if (total() > avail) w[ColName] = std::max(120.0f, w[ColName] - (total() - avail));
    // Wide panes: give the spare room to Name
    if (total() < avail && w[ColName] < g_config.columnWidth[ColName]) w[ColName] = std::min(g_config.columnWidth[ColName], w[ColName] + (avail - total()));
    float x = left;
    for (int c = 0; c < ColCount; ++c) {
        if (!vis[c]) continue;
        t.cols.push_back({c, x, x + w[c]});
        x += w[c];
    }
}

// Item (view index) under a point in a pane, or -1. x < 0 ignores the horizontal position (list view).
static int ItemAt(const Pane& t, float x, float y) {
    if (y < t.rcList.top || y >= t.rcList.bottom) return -1;
    if (t.viewMode == ViewSpace) {
        if (x < 0) return -1;
        for (int v = 0; v < (int)t.spaceRects.size() && v < (int)t.view.size(); ++v) {
            const D2D1_RECT_F& r = t.spaceRects[v];
            if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return v;
        }
        return -1;
    }
    if (t.viewMode == ViewPhotos) {
        if (x < 0) return -1;
        PhotoLayout(t);
        int r = PhotoRowAt(t, y - t.rcList.top + t.scroll);
        if (r < 0 || t.photoRows[r].header) return -1;
        int col = (int)std::floor((x - t.rcList.left - 8) / t.tileW);
        if (col < 0 || col >= t.photoRows[r].count) return -1;
        return t.photoRows[r].first + col;
    }
    if (t.viewMode == ViewGrid) {
        if (x < 0) return -1;
        int col = (int)std::floor((x - t.rcList.left - 8) / t.tileW);
        if (col < 0 || col >= t.gridCols) return -1;
        int row = (int)std::floor((y - t.rcList.top - 4 + t.scroll) / t.tileH);
        int v = row * t.gridCols + col;
        return v >= 0 && v < (int)t.view.size() ? v : -1;
    }
    if (x >= 0 && x > t.rowRight) return -1;
    int v = (int)std::floor((y - t.rcList.top + t.scroll) / RowH());
    return v >= 0 && v < (int)t.view.size() ? v : -1;
}
static int RowAt(float y, float x = -1) { return ItemAt(T(), x, y); }

static D2D1_RECT_F ScrollTrack(const Pane& t) { return R(t.rcList.right - 12, t.rcList.top + 2, t.rcList.right - 2, t.rcList.bottom - 2); }
static D2D1_RECT_F ScrollTrack() { return ScrollTrack(T()); }

static bool ScrollThumb(const Pane& t, D2D1_RECT_F& thumb) {
    float content = ContentH(t), h = ListViewH(t);
    if (content <= h + 1) return false;
    D2D1_RECT_F tr = ScrollTrack(t);
    float th = std::max(32.0f, (tr.bottom - tr.top) * h / content);
    float maxS = MaxScroll(t);
    float pos = maxS > 0 ? t.scroll / maxS : 0;
    float y = tr.top + (tr.bottom - tr.top - th) * pos;
    thumb = R(tr.left, y, tr.right, y + th);
    return true;
}
static bool ScrollThumb(D2D1_RECT_F& thumb) { return ScrollThumb(T(), thumb); }

static int g_hotPane = -1;
static std::wstring g_dropFolder;                 // drag-and-drop target being hovered
static bool HotP(ZoneKind k, int idx, int pane) { return g_hotKind == k && g_hotIdx == idx && g_hotPane == pane; }

static std::wstring PanePathOf(const Pane& t, const Item& it) { return ItemPath(t, it); }

static uint64_t DirSize(const Pane& t, const Item& it, bool& known) {
    FolderSize fs;
    known = SizesGet(PanePathOf(t, it), fs) && fs.done;
    return known ? fs.bytes : 0;
}

static void EmptyState(Pane& t) {
    float cx = (t.rcList.left + t.rcList.right) / 2, cy = t.rcList.top + std::min(160.0f, ListViewH(t) * 0.35f);
    std::wstring title, sub;
    wchar_t glyph = 0xE8B7;
    if (t.dupes && t.searchActive) {
        glyph = 0xE8C8;
        std::wstring where = t.path.size() == 3 ? t.path : PathLeaf(t.path);
        if (t.searchRunning) {
            title = L"Looking for duplicates\x2026";
            sub = (t.dupesPhase.empty() ? std::wstring(L"Looking at files") : t.dupesPhase) + L" in " + where;
            if (t.dupesHashTotal) sub += L" (" + FormatSize(t.dupesHashed) + L" of " + FormatSize(t.dupesHashTotal) + L")";
            else if (t.searchScanned) sub += L" (" + WithCommas(t.searchScanned) + L" files so far)";
        } else {
            title = L"No duplicates";
            sub = L"Every file in " + where + L" and its subfolders is one of a kind";
        }
    } else if (t.searchActive && t.searchRunning) {
        glyph = 0xE721;
        bool inside = !ParseQuery(t.searchQuery).content.empty();
        title = inside ? L"Reading documents\x2026" : L"Searching…";
        sub = t.path.empty() ? (inside ? L"Reading documents on every drive" : L"Looking through every drive")
                             : (inside ? L"Reading the documents in " : L"Looking through ") + PaneTitle(t) + L" and its subfolders";
        if (t.searchScanned) sub += L" (" + WithCommas(t.searchScanned) + (inside ? L" files read so far)" : L" folders so far)");
    } else if (t.searchActive) {
        glyph = 0xE721;
        title = L"No results";
        sub = L"Nothing found for \"" + t.searchQuery + L"\"";
        SearchQuery sq = ParseQuery(t.searchQuery);
        if (!sq.content.empty())
            sub = L"No document here has \"" + sq.content + L"\" in it. Strata reads PDFs, Word, Excel, PowerPoint, OpenDocument and text files "
                  L"(scanned PDFs have no text to find).";
    } else if (!t.tagFilter.empty()) {
        glyph = 0xE8EC;
        title = L"Nothing tagged yet";
        sub = L"Right-click a file or folder → Tag";
    } else if (t.loading && !t.loaded) {
        // a folder that's slow to list (a network drive, a huge folder): placeholder rows with a soft shimmer
        // running across them (from the animation hub: Skeleton shimmer)
        DWORD el = GetTickCount() - t.loadStart;
        if (t.loadStart && el > 180 && t.viewMode == ViewList) {
            float rh = RowH(), left = t.rcList.left + 18, maxW = std::min(t.rcList.right - left - 24, 520.0f);
            int rows = std::min(10, (int)(ListViewH(t) / rh));
            float sc = std::max(0.25f, AnimScale());
            float phase = AnimScale() > 0 ? std::fmod(el / (1400.0f * sc), 1.0f) : -1;
            float fadeIn = std::min(1.0f, (el - 180) / 200.0f);
            for (int i = 0; i < rows; ++i) {
                float y = t.rcList.top + i * rh + rh / 2;
                float w = maxW * (0.45f + 0.35f * ((i * 37) % 10) / 10.0f);
                float a = fadeIn * (1 - i * 0.07f);
                g_cv.FillRound(R(left, y - 7, left + 16, y + 7), 4, Alpha(g_theme.text, 0.07f * a));
                g_cv.FillRound(R(left + 26, y - 5, left + 26 + w, y + 5), 5, Alpha(g_theme.text, 0.07f * a));
                if (phase >= 0) {
                    // the bright band: a soft spot moving left to right, a little later on each row
                    float bx = left - 80 + (maxW + 200) * std::fmod(phase + i * 0.04f, 1.0f);
                    for (int b = 0; b < 6; ++b) {
                        float bw = 14 - b * 2.0f, x0 = std::max(left + 26, bx - bw * 3), x1 = std::min(left + 26 + w, bx + bw * 3);
                        if (x1 > x0) g_cv.FillRound(R(x0, y - 5, x1, y + 5), 5, Alpha(g_theme.accent, 0.035f * a));
                    }
                }
            }
            AnimKick(60);
            return;
        }
        if (el <= 180) { AnimKick((float)(200 - el)); return; }
        title = L"Loading…";
    } else if (t.error) {
        glyph = 0xE783;
        title = L"Can't open this folder";
        sub = ErrorText(t.error);
    } else if (!t.filter.text.empty()) {
        glyph = 0xE721;
        title = L"No matches";
        sub = L"Nothing in this folder matches \"" + t.filter.text + L"\" — press Enter to search subfolders";
    } else if (t.loaded) {
        title = L"This folder is empty";
        sub = L"Paste or drop files here, or right-click for New";
    }
    if (title.empty()) return;
    if (!(t.loading && !t.loaded)) g_cv.Glyph(glyph, g_fIconBig, R(cx - 40, cy - 30, cx + 40, cy + 30), Alpha(g_theme.subtext, 0.55f));
    g_cv.Text(title, g_fEmpty, R(t.rcList.left + 20, cy + 34, t.rcList.right - 20, cy + 60), g_theme.text);
    if (!sub.empty()) g_cv.Text(sub, g_fCenter, R(t.rcList.left + 20, cy + 60, t.rcList.right - 20, cy + 82), g_theme.subtext);
}

static void DrawTagDot(const std::wstring& path, float x, float cy) {
    uint32_t c = TagColor(TagOf(path));
    if (c) g_cv.Circle(x, cy, 3.5f, Rgb(c));
}

static ID2D1Bitmap* ThumbFor(const std::wstring& path, int px);   // grid thumbnails (thumbs section)

static void PaintGrid(Pane& t, int paneIdx, bool active) {
    float avail = t.rcList.right - t.rcList.left - 16 - 10;
    float base = g_config.iconSize == L"small" ? 104 : g_config.iconSize == L"large" ? 176 : 136;
    t.gridCols = std::max(1, (int)(avail / base));
    t.tileW = avail / t.gridCols;
    t.tileH = t.tileW + 30;
    ClampScroll(t);
    bool focusList = active && (g_focus == Focus::List || g_focus == Focus::Rename);
    int firstRow = std::max(0, (int)std::floor((t.scroll - 4) / t.tileH));
    int lastRow = (int)std::ceil((t.scroll + ListViewH(t)) / t.tileH);
    g_rcRenameBox = active ? R(0, 0, 0, 0) : g_rcRenameBox;
    for (int row = firstRow; row <= lastRow; ++row) {
        for (int c = 0; c < t.gridCols; ++c) {
            int v = row * t.gridCols + c;
            if (v >= (int)t.view.size()) break;
            int idx = t.view[v];
            const Item& it = t.items[idx];
            float x = t.rcList.left + 8 + c * t.tileW, y = t.rcList.top + 4 + row * t.tileH - t.scroll;
            D2D1_RECT_F tile = R(x + 3, y + 3, x + t.tileW - 3, y + t.tileH - 3);
            bool sel = t.sel[idx] != 0;
            std::wstring full = ItemPath(t, it);
            if (sel) g_cv.FillRound(tile, 8, Alpha(g_theme.accent, focusList ? 0.24f : 0.13f));
            else if (g_hotRow == v && g_hotPane == paneIdx && g_drag == Drag::None) g_cv.FillRound(tile, 8, g_theme.hover);
            if (!g_dropFolder.empty() && it.isDir() && _wcsicmp(full.c_str(), g_dropFolder.c_str()) == 0)
                g_cv.StrokeRound(tile, 8, g_theme.accent, 2);
            else if (v == t.focus && focusList && !sel) g_cv.StrokeRound(tile, 8, Alpha(g_theme.accent, 0.45f), 1);
            float imgSz = t.tileW - 30;
            D2D1_RECT_F img = R(x + (t.tileW - imgSz) / 2, y + 10, x + (t.tileW + imgSz) / 2, y + 10 + imgSz);
            ID2D1Bitmap* bmp = DriveView(t) ? nullptr : ThumbFor(full, (int)(imgSz * g_scale));
            if (bmp) {
                D2D1_SIZE_F bs = bmp->GetSize();
                float k = std::min((img.right - img.left) / std::max(1.0f, bs.width), (img.bottom - img.top) / std::max(1.0f, bs.height));
                k = std::min(k, 1.0f * g_scale);   // don't upscale small thumbnails too much
                float w = bs.width * k, h = bs.height * k;
                float cx = (img.left + img.right) / 2, cy = (img.top + img.bottom) / 2;
                g_rt->DrawBitmap(bmp, R(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else {
                float isz = std::min(48.0f, imgSz * 0.5f);
                DrawItemIcon(it.icon, (img.left + img.right) / 2 - isz / 2, (img.top + img.bottom) / 2, isz);
            }
            DrawTagDot(full, tile.left + 10, tile.top + 10);
            D2D1_RECT_F nr = R(x + 6, img.bottom + 2, x + t.tileW - 6, y + t.tileH - 4);
            if (active && g_focus == Focus::Rename && idx == g_renameItem) {
                g_rcRenameBox = R(nr.left, nr.top + 2, nr.right, nr.bottom - 2);
                g_cv.FillRound(g_rcRenameBox, 4, g_theme.surfaceStrong);
                g_cv.StrokeRound(g_rcRenameBox, 4, g_theme.accent, 1.2f);
                g_renameInput.Draw(g_cv, g_fInput, R(g_rcRenameBox.left + 4, g_rcRenameBox.top, g_rcRenameBox.right - 4, g_rcRenameBox.bottom),
                                   g_theme.text, Alpha(g_theme.accent, 0.4f), g_theme.text, true);
            } else {
                g_cv.Text(DisplayName(it), g_fCenter, nr, (it.attrs & FILE_ATTRIBUTE_HIDDEN) ? Alpha(g_theme.text, 0.55f) : g_theme.text);
            }
        }
    }
}

// ---- Photo view: square tiles, newest first, under a heading for each month
static size_t g_photoReading = 0;   // dates still being read (shown in the heading)

static std::wstring DayText(uint64_t ft) {
    FILETIME f{(DWORD)(ft & 0xFFFFFFFF), (DWORD)(ft >> 32)}, lf;
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&f, &lf);
    FileTimeToSystemTime(&lf, &st);
    wchar_t d[64] = L"", tm[32] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, &st, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, tm, 32);
    return std::wstring(d) + L", " + tm;
}

static void PaintPhotos(Pane& t, int paneIdx, bool active) {
    PhotoLayout(t);
    ClampScroll(t);
    bool focusList = active && (g_focus == Focus::List || g_focus == Focus::Rename);
    float left = t.rcList.left + 8, gap = PhotoGap(), tile = t.tileW - gap;
    float top = t.rcList.top, viewH = ListViewH(t);
    if (active) g_rcRenameBox = R(0, 0, 0, 0);
    int first = std::max(0, PhotoRowAt(t, t.scroll));
    if (first == 0 && !t.photoRows.empty() && t.photoRows[0].y > t.scroll) first = 0;
    for (int ri = first; ri < (int)t.photoRows.size(); ++ri) {
        const Pane::PhotoRow& row = t.photoRows[ri];
        float y = top + row.y - t.scroll;
        if (y > top + viewH) break;
        if (y + row.h < top) continue;
        if (row.header) {
            float w = MeasureWidth(row.label, g_fUiSemi);
            g_cv.Text(row.label, g_fUiSemi, R(left + 2, y + 10, left + 2 + w + 4, y + row.h - 4), g_theme.text);
            int idx0 = t.view[row.first];
            const wchar_t* what = PhotoRank(t.items[idx0]) == 0 ? (row.count == 1 ? L" folder" : L" folders")
                                : PhotoRank(t.items[idx0]) == 1 ? (row.count == 1 ? L" item" : L" items") : (row.count == 1 ? L" file" : L" files");
            g_cv.Text(WithCommas(row.count) + what, g_fSmall, R(left + 12 + w, y + 12, t.rcList.right - 16, y + row.h - 4), g_theme.subtext);
            continue;
        }
        for (int k = 0; k < row.count; ++k) {
            int v = row.first + k;
            int idx = t.view[v];
            const Item& it = t.items[idx];
            float x = left + k * (tile + gap);
            D2D1_RECT_F r = R(x, y, x + tile, y + tile);
            std::wstring full = ItemPath(t, it);
            bool sel = t.sel[idx] != 0, hot = g_hotRow == v && g_hotPane == paneIdx && g_drag == Drag::None;
            bool media = IsPhotoItem(it);
            ID2D1Bitmap* bmp = media ? ThumbFor(full, std::min(640, (int)(tile * g_scale * 1.35f))) : nullptr;
            if (bmp) {
                // fill the square: crop the middle of the picture
                D2D1_SIZE_F bs = bmp->GetSize();
                float k2 = std::max(tile / std::max(1.0f, bs.width), tile / std::max(1.0f, bs.height));
                float sw = tile / k2, sh = tile / k2;
                D2D1_RECT_F src = R((bs.width - sw) / 2, (bs.height - sh) / 2, (bs.width + sw) / 2, (bs.height + sh) / 2);
                g_rt->DrawBitmap(bmp, r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
                if (IsVideoFile(it.name)) {   // a play mark on videos
                    float cx = r.right - 16, cy = r.bottom - 16;
                    g_cv.Circle(cx, cy, 10, D2D1::ColorF(0, 0, 0, 0.55f));
                    g_cv.Glyph(0xE768, g_fIconSmall, R(cx - 8, cy - 8, cx + 9, cy + 8), D2D1::ColorF(1, 1, 1, 0.95f));
                }
            } else {
                g_cv.Fill(r, g_theme.surface);
                float isz = std::min(48.0f, tile * 0.4f);
                DrawItemIcon(it.icon, (r.left + r.right) / 2 - isz / 2, (r.top + r.bottom) / 2 - (media ? 0 : 8), isz, media ? 0.5f : 1.0f);
                if (!media)
                    g_cv.Text(DisplayName(it), g_fCenter, R(r.left + 6, r.bottom - 30, r.right - 6, r.bottom - 6),
                              (it.attrs & FILE_ATTRIBUTE_HIDDEN) ? Alpha(g_theme.text, 0.55f) : g_theme.text);
            }
            if (!g_dropFolder.empty() && it.isDir() && _wcsicmp(full.c_str(), g_dropFolder.c_str()) == 0) g_cv.StrokeRound(r, 2, g_theme.accent, 2.5f);
            if (hot && !sel) g_cv.Fill(r, Alpha(g_theme.text, 0.08f));
            if (sel) {
                g_cv.Fill(r, Alpha(g_theme.accent, focusList ? 0.22f : 0.12f));
                g_cv.StrokeRound(R(r.left + 1.5f, r.top + 1.5f, r.right - 1.5f, r.bottom - 1.5f), 2, g_theme.accent, 3);
                g_cv.Circle(r.left + 14, r.top + 14, 9, g_theme.accent);
                g_cv.Glyph(0xE73E, g_fIconSmall, R(r.left + 6, r.top + 6, r.left + 23, r.top + 22), D2D1::ColorF(1, 1, 1, 1));
            } else if (v == t.focus && focusList) {
                g_cv.StrokeRound(R(r.left + 1, r.top + 1, r.right - 1, r.bottom - 1), 2, Alpha(g_theme.accent, 0.6f), 1.5f);
            }
            DrawTagDot(full, r.right - 10, r.top + 10);
            if (active && g_focus == Focus::Rename && idx == g_renameItem) {
                g_rcRenameBox = R(r.left + 4, r.bottom - 30, r.right - 4, r.bottom - 6);
                g_cv.FillRound(g_rcRenameBox, 4, g_theme.surfaceStrong);
                g_cv.StrokeRound(g_rcRenameBox, 4, g_theme.accent, 1.2f);
                g_renameInput.Draw(g_cv, g_fInput, R(g_rcRenameBox.left + 4, g_rcRenameBox.top, g_rcRenameBox.right - 4, g_rcRenameBox.bottom),
                                   g_theme.text, Alpha(g_theme.accent, 0.4f), g_theme.text, true);
            } else if (hot && media) {
                // the name and when it was taken, on a dark strip along the bottom
                D2D1_RECT_F strip = R(r.left, r.bottom - std::min(44.0f, tile * 0.36f), r.right, r.bottom);
                g_cv.Fill(strip, D2D1::ColorF(0, 0, 0, 0.55f));
                uint64_t d = idx < (int)t.photoDate.size() ? t.photoDate[idx] : 0;
                g_cv.Text(DisplayName(it), g_fSmall, R(strip.left + 8, strip.top + 3, strip.right - 6, strip.top + 20), D2D1::ColorF(1, 1, 1, 0.95f));
                if (d && tile >= 110) g_cv.Text(DayText(d), g_fSmall, R(strip.left + 8, strip.top + 19, strip.right - 6, strip.bottom - 2), D2D1::ColorF(1, 1, 1, 0.75f));
            }
        }
    }
}

static void TogglePhotos() {
    Pane& t = T();
    if (t.viewMode == ViewSpace) t.spaceSticky = false;
    t.viewMode = t.viewMode == ViewPhotos ? ViewList : ViewPhotos;
    BuildView(t);
    SaveFolderView(t);
    if (t.viewMode == ViewPhotos) {
        PhotoLayout(t);
        size_t media = 0, groups = 0;
        for (int i : t.view) media += IsPhotoItem(t.items[i]);
        for (auto& r : t.photoRows) groups += r.header;
        Log(L"Photo view on: %u items, %u photos and videos, %u groups, %d across", (unsigned)t.view.size(), (unsigned)media, (unsigned)groups, t.gridCols);
        SetStatus(media ? L"Photo view: newest first, by when each was taken" : L"Photo view: no photos or videos here");
    }
    t.scroll = t.scrollTarget = 0;
    EnsureVisible(t, t.focus);
    Redraw();
}

static void PhotoZoom(int dir) {   // bigger (+1) or smaller (-1) tiles
    g_config.photoSize = std::clamp(g_config.photoSize * (dir > 0 ? 1.2f : 1.0f / 1.2f), 72.0f, 360.0f);
    ConfigSave();
    Pane& t = T();
    EnsureVisible(t, t.focus);
    Redraw();
}

static void OnPhotoDates(PhotoDates* pd) {
    for (auto& d : pd->dates) {
        std::wstring k = ToLower(d.first);
        g_photoDates[k] = d.second;
        g_photoAsked.erase(k);
    }
    g_photoReading = pd->done ? 0 : g_photoAsked.size();
    if (g_photoDates.size() > 200000) g_photoDates.clear();   // (a lot of folders of photos looked at: start over)
    delete pd;
    ++g_photoGen;
    for (auto& tb : g_tabs)
        for (auto& pn : tb.pane)
            if (pn.viewMode == ViewPhotos && pn.loaded) BuildView(pn);
    Redraw();
}

// ---- Space view: a treemap of what's taking space here
static uint32_t SpaceColor(const Item& it) {
    if (it.isDir()) return 0;   // the accent color
    std::wstring e;
    size_t dot = it.name.find_last_of(L'.');
    if (dot != std::wstring::npos) e = ToLower(it.name.substr(dot + 1));
    auto in = [&](std::initializer_list<const wchar_t*> l) { for (auto x : l) if (e == x) return true; return false; };
    if (in({L"jpg", L"jpeg", L"png", L"gif", L"bmp", L"tif", L"tiff", L"webp", L"heic", L"raw", L"cr2", L"nef", L"arw", L"psd", L"svg"})) return 0x30A46C;
    if (in({L"mp4", L"mov", L"avi", L"mkv", L"wmv", L"m4v", L"webm", L"mts"})) return 0xE5484D;
    if (in({L"mp3", L"wav", L"flac", L"m4a", L"aac", L"ogg", L"wma"})) return 0xD6409F;
    if (in({L"pdf", L"doc", L"docx", L"xls", L"xlsx", L"xlsm", L"xlsb", L"csv", L"ppt", L"pptx", L"txt", L"rtf", L"md", L"one", L"msg", L"eml"})) return 0xF5A524;
    if (in({L"dwg", L"dxf", L"dwf", L"dwfx", L"rvt", L"rfa", L"skp", L"ifc", L"nwd", L"nwc", L"nwf", L"pln", L"3dm"})) return 0x12A594;
    if (in({L"zip", L"7z", L"rar", L"tar", L"gz", L"iso", L"cab", L"bak"})) return 0x8E4EC6;
    if (in({L"exe", L"dll", L"msi", L"sys", L"vhd", L"vhdx", L"vmdk"})) return 0x8B8D98;
    return 0x6E7582;
}

static void PaintSpace(Pane& t, int paneIdx, bool active) {
    bool thisPC = DriveView(t);
    D2D1_RECT_F area = R(t.rcList.left + 8, t.rcList.top + 8, t.rcList.right - 8, t.rcList.bottom - 8);
    t.spaceRects.assign(t.view.size(), R(0, 0, 0, 0));
    size_t n = std::min<size_t>(t.view.size(), 500);
    std::vector<double> raw(n, 0);
    std::vector<uint8_t> unknown(n, 0);
    double known = 0;
    for (size_t v = 0; v < n; ++v) {
        const Item& it = t.items[t.view[v]];
        if (thisPC) { raw[v] = (double)it.total; known += raw[v]; continue; }
        if (it.isDir()) {
            bool ok = false;
            uint64_t b = DirSize(t, it, ok);
            if (!ok) { unknown[v] = 1; continue; }
            raw[v] = (double)b;
        } else {
            raw[v] = (double)it.size;
        }
        known += raw[v];
    }
    double rest = 0;
    for (size_t v = n; v < t.view.size(); ++v) rest += (double)t.items[t.view[v]].size;
    double placeholder = std::max(known * 0.006, 1.0);
    std::vector<double> sizes(n);
    for (size_t v = 0; v < n; ++v) sizes[v] = unknown[v] ? placeholder : raw[v];
    std::vector<int> order(n);
    for (size_t v = 0; v < n; ++v) order[v] = (int)v;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return sizes[a] > sizes[b]; });
    std::vector<double> sorted;
    for (int v : order) sorted.push_back(sizes[v]);
    if (rest > 0) sorted.push_back(rest);
    auto rects = Squarify(sorted, area);
    for (size_t k = 0; k < order.size(); ++k) t.spaceRects[order[k]] = rects[k];
    bool focusList = active && g_focus == Focus::List;
    for (size_t v = 0; v < n; ++v) {
        D2D1_RECT_F r = t.spaceRects[v];
        D2D1_RECT_F tile = R(r.left + 1.5f, r.top + 1.5f, r.right - 1.5f, r.bottom - 1.5f);
        float w = tile.right - tile.left, h = tile.bottom - tile.top;
        if (w < 1.5f || h < 1.5f) continue;
        int idx = t.view[v];
        const Item& it = t.items[idx];
        uint32_t rgb = SpaceColor(it);
        D2D1_COLOR_F c = rgb ? Rgb(rgb) : g_theme.accent;
        bool hot = g_hotRow == (int)v && g_hotPane == paneIdx && g_drag == Drag::None;
        bool sel = t.sel[idx] != 0;
        float rad = std::min(5.0f, std::min(w, h) / 4);
        g_cv.FillRound(tile, rad, Alpha(c, unknown[v] ? 0.10f : hot ? 0.46f : g_theme.dark ? 0.30f : 0.36f));
        if (thisPC && it.total) {
            // drives: the used part fills from the bottom
            float used = 1.0f - (float)((double)it.freeBytes / (double)it.total);
            g_cv.FillRound(R(tile.left, tile.bottom - h * std::clamp(used, 0.0f, 1.0f), tile.right, tile.bottom), rad, Alpha(c, 0.35f));
        }
        if (sel) g_cv.StrokeRound(tile, rad, focusList ? g_theme.accent : Alpha(g_theme.accent, 0.6f), 2);
        else g_cv.StrokeRound(tile, rad, Alpha(c, unknown[v] ? 0.35f : 0.6f), 1);
        if (w > 54 && h > 30) {
            float ty = tile.top + 6;
            bool big = w > 90 && h > 66;
            if (big) {
                DrawItemIcon(it.icon, tile.left + 8, ty + 9, 18);
                ty += 22;
            }
            std::wstring name = DisplayName(it);
            if (thisPC) { auto dn = g_driveNames.find(it.path); if (dn != g_driveNames.end()) name = dn->second; }
            g_cv.Text(name, big ? g_fUiSemi : g_fSmall, R(tile.left + 8, ty, tile.right - 6, ty + 20), g_theme.text);
            std::wstring sub = thisPC ? FormatSize(it.freeBytes) + L" free of " + FormatSize(it.total)
                                      : unknown[v] ? L"calculating…" : FormatSize((uint64_t)raw[v]);
            if (!thisPC && !unknown[v] && known > 0 && raw[v] / known >= 0.01)
                sub += L"  ·  " + std::to_wstring((int)std::lround(raw[v] * 100 / known)) + L"%";
            if (h > (big ? 70 : 44)) g_cv.Text(sub, g_fSmall, R(tile.left + 8, ty + (big ? 20 : 16), tile.right - 6, ty + (big ? 38 : 32)), g_theme.subtext);
        }
    }
    if (rest > 0 && rects.size() > order.size()) {
        D2D1_RECT_F r = rects.back();
        D2D1_RECT_F tile = R(r.left + 1.5f, r.top + 1.5f, r.right - 1.5f, r.bottom - 1.5f);
        g_cv.FillRound(tile, 4, Alpha(g_theme.text, 0.06f));
        if (tile.right - tile.left > 60 && tile.bottom - tile.top > 30)
            g_cv.Text(std::to_wstring(t.view.size() - n) + L" smaller items", g_fSmall, R(tile.left + 8, tile.top + 6, tile.right - 6, tile.top + 22), g_theme.subtext);
    }
}

static std::wstring SpaceHeaderText(const Pane& t) {
    bool thisPC = DriveView(t);
    uint64_t total = 0;
    size_t pending = 0;
    for (int v : t.view) {
        const Item& it = t.items[v];
        if (thisPC) { total += it.total - std::min(it.total, it.freeBytes); continue; }
        bool ok = true;
        total += it.isDir() ? DirSize(t, it, ok) : it.size;
        if (!ok) ++pending;
    }
    std::wstring s = (thisPC ? L"Used on all drives: " : L"Space used here: ") + FormatSize(total);
    if (pending) s += L"   ·   measuring " + std::to_wstring(pending) + (pending == 1 ? L" folder…" : L" folders…");
    else if (!thisPC) s += L"   ·   double-click a folder to look inside, Backspace to go up";
    return s;
}

// ---- deleted rows dust away (from the animation hub: Dust away). The row is hidden at once and a copy of its
// icon and name drifts off to the right, coming apart into specks, while the folder reloads underneath.
namespace {
struct DustGhost { int paneId; D2D1_RECT_F row; std::wstring name; int icon; DWORD born; int seed; };
}  // namespace
static std::vector<DustGhost> g_dust;
static std::set<std::wstring> g_dusting;    // lowercase paths whose rows are hidden while they go
static DWORD g_dustAt = 0;

static void DustStart(Pane& t, const std::vector<std::wstring>& paths) {
    if (AnimScale() <= 0 || t.viewMode != ViewList || t.rcList.bottom <= t.rcList.top) return;
    std::set<std::wstring> want;
    for (auto& p : paths) want.insert(ToLower(p));
    float rh = RowH();
    int first = std::max(0, (int)std::floor(t.scroll / rh));
    int last = std::min((int)t.view.size() - 1, (int)std::ceil((t.scroll + ListViewH(t)) / rh));
    DWORD now = GetTickCount();
    int n = 0;
    for (int v = first; v <= last && n < 40; ++v) {
        const Item& it = t.items[t.view[v]];
        std::wstring full = ToLower(ItemPath(t, it));
        if (!want.count(full)) continue;
        float y = t.rcList.top + v * rh - t.scroll;
        float left = t.cols.empty() ? t.rcList.left + 12 : t.cols.front().left;
        g_dust.push_back({t.id, R(left, y, std::min(t.rowRight, left + 420), y + rh), DisplayName(it), it.icon, now + (DWORD)(n * 25), v * 7919 + 13});
        ++n;
    }
    for (auto& p : want) g_dusting.insert(p);
    g_dustAt = now;
    AnimKick(450 + n * 25);
}
static void DustCancel(const std::vector<std::wstring>& paths) {
    for (auto& p : paths) g_dusting.erase(ToLower(p));
}
static void PaintDust(Pane& t) {
    if (g_dust.empty()) {
        if (!g_dusting.empty() && GetTickCount() - g_dustAt > 3000) g_dusting.clear();   // the folder has reloaded by now
        return;
    }
    float sc = std::max(0.3f, AnimScale());
    for (auto& g : g_dust) {
        if (g.paneId != t.id) continue;
        int el = (int)(GetTickCount() - g.born);
        if (el < 0) el = 0;
        float k = std::min(1.0f, el / (420.0f * sc));
        float e = Ease(k);
        float cy = (g.row.top + g.row.bottom) / 2;
        float dx = e * 28;
        D2D1_RECT_F r = R(g.row.left + dx, g.row.top, g.row.right + dx, g.row.bottom);
        PushFade(R(t.rcList.left, g.row.top - 20, t.rcList.right, g.row.bottom + 20), 1 - e);
        g_cv.FillRound(R(r.left - 6, r.top + 1, r.right, r.bottom - 1), 6, Alpha(Rgb(0xE5484D), 0.10f * (1 - k)));
        DrawItemIcon(g.icon, r.left + 8, cy, 16);
        float nameW = std::min(MeasureWidth(g.name, g_fUi), r.right - r.left - 40);
        g_cv.Text(g.name, g_fUi, R(r.left + 34, r.top, r.left + 34 + nameW + 4, r.bottom), g_theme.text);
        PopFade();
        // specks breaking off the end of the name, drifting up and right
        uint32_t h = (uint32_t)g.seed * 2654435761u;
        for (int i = 0; i < 10; ++i) {
            h ^= h << 13; h ^= h >> 17; h ^= h << 5;
            float rx = (h % 1000) / 1000.0f, ry = ((h >> 10) % 1000) / 1000.0f;
            float start = rx * 0.35f;
            float p = std::clamp((k - start) / (1 - start), 0.0f, 1.0f);
            if (p <= 0 || p >= 1) continue;
            float px = g.row.left + 34 + nameW * (0.4f + 0.6f * rx) + p * (30 + 50 * ry);
            float py = cy + (ry - 0.5f) * 10 - p * (10 + 22 * rx);
            g_cv.Circle(px, py, 1.2f + 1.3f * (1 - p), Alpha(g_theme.subtext, 0.75f * (1 - p)));
        }
    }
    DWORD now = GetTickCount();
    g_dust.erase(std::remove_if(g_dust.begin(), g_dust.end(), [&](const DustGhost& g) { return (int)(now - g.born) > (int)(440 * sc); }), g_dust.end());
    if (!g_dust.empty()) AnimKick(40);
}

static void PaintPane(Pane& t, int paneIdx, const D2D1_RECT_F& area, bool active) {
    if (t.sizesStale) { t.sizesStale = false; if (t.loaded) BuildView(t); }   // sorted by size: sizes came in while off screen
    float left = area.left, top = area.top, bottom = area.bottom, right = area.right;
    t.rcPane = area;
    g_cv.Fill(area, MainColor());
    t.rcHeader = R(left, top, right, top + kHeaderH);
    t.rcList = R(left, top + kHeaderH, right, bottom);
    ClampScroll(t);
    ComputeColumns(t, left + 12);
    bool thisPC = DriveView(t);
    bool dual = DualMode();
    bool listFocus = active && (g_focus == Focus::List || g_focus == Focus::Rename);
    bool locationCol = t.searchActive || !t.tagFilter.empty();

    // header (in grid view it shows the sort choice; the columns themselves are hidden)
    g_rt->PushAxisAlignedClip(t.rcHeader, D2D1_ANTIALIAS_MODE_ALIASED);
    if (t.viewMode == ViewSpace) {
        g_cv.Text(SpaceHeaderText(t), g_fHeader, R(left + 14, top, right - 12, top + kHeaderH), g_theme.subtext);
    } else if (t.viewMode == ViewPhotos) {
        std::wstring h = L"Photos, newest first";
        if (g_photoReading) h += L"  \x00B7  reading dates\x2026";
        g_cv.Text(h, g_fHeader, R(left + 14, top, right - 90, top + kHeaderH), g_theme.subtext);
        // smaller / bigger tiles (also Ctrl + mouse wheel)
        for (int i = 0; i < 2; ++i) {
            D2D1_RECT_F r = R(right - 76 + i * 34, top + 5, right - 46 + i * 34, top + kHeaderH - 5);
            AddZone(ZPhotoSize, i, r, paneIdx);
            if (HotP(ZPhotoSize, i, paneIdx)) g_cv.FillRound(r, 5, g_theme.hover);
            g_cv.Glyph(i == 0 ? 0xE71F : 0xE8A3, g_fIconSmall, r, g_theme.subtext);
            if (HotP(ZPhotoSize, i, paneIdx)) { g_cmdTip = i == 0 ? L"Smaller photos (Ctrl + mouse wheel)" : L"Bigger photos (Ctrl + mouse wheel)"; g_cmdTipAt = r; }
        }
    } else if (t.viewMode == ViewGrid) {
        float x = left + 12;
        for (int c = 0; c < ColCount; ++c) {
            const wchar_t* label = kColLabel[c];
            if (c == ColType && locationCol) label = L"Location";
            float w = MeasureWidth(label, g_fHeader) + 30;
            D2D1_RECT_F r = R(x, top + 4, x + w, top + kHeaderH - 4);
            AddZone(ZHeader, c, r, paneIdx);
            bool sorted = t.sortColumn == c;
            if (sorted) g_cv.FillRound(r, 5, Alpha(g_theme.accent, 0.14f));
            else if (HotP(ZHeader, c, paneIdx)) g_cv.FillRound(r, 5, g_theme.hover);
            g_cv.Text(label, g_fHeader, R(r.left + 10, r.top, r.right - 16, r.bottom), sorted ? g_theme.text : g_theme.subtext);
            if (sorted) g_cv.Glyph(t.sortDescending ? 0xE96E : 0xE96D, g_fIconSmall, R(r.right - 18, r.top, r.right - 4, r.bottom), g_theme.accent);
            x += w + 4;
        }
    } else {
        for (auto& c : t.cols) {
            D2D1_RECT_F r = R(c.left, top, c.right, top + kHeaderH);
            AddZone(ZHeader, c.col, r, paneIdx);
            if (HotP(ZHeader, c.col, paneIdx)) g_cv.FillRound(R(r.left, r.top + 4, r.right, r.bottom - 4), 5, g_theme.hover);
            bool sorted = t.sortColumn == c.col;
            bool rightAlign = c.col == ColSize;
            const wchar_t* label = kColLabel[c.col];
            if (thisPC && c.col == ColModified) label = L"Space";
            if (locationCol && c.col == ColType) label = L"Location";
            float tw = MeasureWidth(label, g_fHeader);
            D2D1_RECT_F tr = rightAlign ? R(r.right - 12 - tw, r.top, r.right - 12, r.bottom) : R(r.left + 10, r.top, r.right - 18, r.bottom);
            g_cv.Text(label, g_fHeader, tr, sorted ? g_theme.text : g_theme.subtext);
            if (sorted) {
                float ax = rightAlign ? tr.left - 16 : std::min(tr.left + tw + 4, r.right - 16);
                g_cv.Glyph(t.sortDescending ? 0xE96E : 0xE96D, g_fIconSmall, R(ax, r.top, ax + 14, r.bottom), g_theme.accent);
            }
            D2D1_RECT_F div = R(c.right - 4, top + 6, c.right + 4, top + kHeaderH - 6);
            AddZone(ZHeaderDiv, c.col, div, paneIdx);
            g_cv.Fill(R(c.right - 0.5f, top + 9, c.right + 0.5f, top + kHeaderH - 9),
                      HotP(ZHeaderDiv, c.col, paneIdx) || (g_drag == Drag::Column && g_dragIdx == c.col) ? g_theme.accent : g_theme.divider);
        }
    }
    // focus filter chip ("Only PDFs  ✕") on the right of the header
    if (!t.focusFilter.empty()) {
        std::wstring label = t.focusLabel.empty() ? t.focusFilter : t.focusLabel;
        float tw = MeasureWidth(label, g_fSmall);
        D2D1_RECT_F chip = R(right - 20 - tw - 46, top + 5, right - 10, top + kHeaderH - 5);
        g_cv.Fill(R(chip.left - 14, top + 2, right, top + kHeaderH - 1), Alpha(g_theme.bg, 1.0f));
        g_cv.FillRound(chip, (chip.bottom - chip.top) / 2, Mix(MainColor(), g_theme.accent, 0.22f));
        AddZone(ZFocusChip, 0, chip, paneIdx);
        if (HotP(ZFocusChip, 0, paneIdx)) g_cv.StrokeRound(chip, (chip.bottom - chip.top) / 2, Alpha(g_theme.accent, 0.7f), 1);
        // funnel
        float fx = chip.left + 13, fy = (chip.top + chip.bottom) / 2;
        g_cv.br->SetColor(g_theme.accent);
        g_rt->DrawLine(D2D1::Point2F(fx - 5, fy - 4), D2D1::Point2F(fx + 5, fy - 4), g_cv.br, 1.4f);
        g_rt->DrawLine(D2D1::Point2F(fx - 5, fy - 4), D2D1::Point2F(fx - 1, fy + 1), g_cv.br, 1.4f);
        g_rt->DrawLine(D2D1::Point2F(fx + 5, fy - 4), D2D1::Point2F(fx + 1, fy + 1), g_cv.br, 1.4f);
        g_rt->DrawLine(D2D1::Point2F(fx - 1, fy + 1), D2D1::Point2F(fx - 1, fy + 5), g_cv.br, 1.4f);
        g_rt->DrawLine(D2D1::Point2F(fx + 1, fy + 1), D2D1::Point2F(fx + 1, fy + 4), g_cv.br, 1.4f);
        g_cv.Text(label, g_fSmall, R(chip.left + 24, chip.top, chip.right - 24, chip.bottom), g_theme.text);
        D2D1_RECT_F x = R(chip.right - 22, chip.top + 2, chip.right - 4, chip.bottom - 2);
        AddZone(ZFocusClear, 0, x, paneIdx);
        if (HotP(ZFocusClear, 0, paneIdx)) g_cv.FillRound(x, (x.bottom - x.top) / 2, g_theme.hover);
        g_cv.Glyph(0xE711, g_fIconSmall, x, g_theme.subtext);
    }
    g_rt->PopAxisAlignedClip();
    g_cv.Fill(R(left, t.rcHeader.bottom - 0.5f, right, t.rcHeader.bottom + 0.5f), g_theme.divider);
    AddZone(ZList, -1, t.rcList, paneIdx);

    g_rt->PushAxisAlignedClip(t.rcList, D2D1_ANTIALIAS_MODE_ALIASED);
    // drop target: the folder shown in this pane
    if (!g_dropFolder.empty() && !t.path.empty() && _wcsicmp(g_dropFolder.c_str(), t.path.c_str()) == 0)
        g_cv.StrokeRound(R(t.rcList.left + 2, t.rcList.top + 2, t.rcList.right - 2, t.rcList.bottom - 2), 8, g_theme.accent, 2);
    float appear = Since(t.shownAt, 180);
    if (appear < 1) PushFade(t.rcList, 0.15f + 0.85f * appear);
    if (t.view.empty()) EmptyState(t);

    if (t.viewMode == ViewSpace) {
        if (!t.view.empty()) PaintSpace(t, paneIdx, active);
    } else if (t.viewMode == ViewPhotos) {
        PaintPhotos(t, paneIdx, active);
    } else if (t.viewMode == ViewGrid) {
        PaintGrid(t, paneIdx, active);
    } else {
        // rows (virtualized: only the visible range is drawn)
        float rh = RowH();
        int first = std::max(0, (int)std::floor(t.scroll / rh));
        int last = std::min((int)t.view.size() - 1, (int)std::ceil((t.scroll + ListViewH(t)) / rh));
        float rowRight = t.cols.empty() ? t.rcList.right - 14 : t.cols.back().right + 6;
        rowRight = std::min(t.rcList.right - 14, std::max(rowRight, t.rcList.left + 300));
        t.rowRight = rowRight;
        if (active) g_rcRenameBox = R(0, 0, 0, 0);
        float iconSz = g_config.iconSize == L"large" ? 24.0f : g_config.iconSize == L"small" ? 14.0f : 16.0f;
        // rows of a version stack that just opened slide out from under its newest version (hub: Version stack)
        const std::vector<int>* stackKids = nullptr;
        int stackHeadV = -1;
        if (t.stackAnimHead >= 0 && t.stackAnimAt) {
            auto sm = t.stackMembers.find(t.stackAnimHead);
            if (sm != t.stackMembers.end()) stackKids = &sm->second;
            for (int v = 0; v < (int)t.view.size(); ++v) if (t.view[v] == t.stackAnimHead) { stackHeadV = v; break; }
            if (Since(t.stackAnimAt, 260) >= 1) t.stackAnimAt = 0;
        }
        for (int v = first; v <= last; ++v) {
            int idx = t.view[v];
            const Item& it = t.items[idx];
            std::wstring full = ItemPath(t, it);
            if (!g_dusting.empty() && g_dusting.count(ToLower(full))) continue;   // being deleted: its ghost dusts away instead
            float y = t.rcList.top + v * rh - t.scroll;
            // a newly opened folder: rows slide in one after another (hub: Staggered list)
            float slide = 0, rowFade = 1;
            if (t.shownAt) {
                float k = Stagger(t.shownAt, std::min(v - first, 15), 16, 210);
                slide = (1 - k) * -16;
            }
            if (stackKids && stackHeadV >= 0 && v > stackHeadV && t.stackAnimAt &&
                std::find(stackKids->begin(), stackKids->end(), idx) != stackKids->end()) {
                float k = Stagger(t.stackAnimAt, v - stackHeadV - 1, 30, 230);
                y -= (1 - k) * (v - stackHeadV) * rh;
                rowFade = k;
            }
            bool moved = slide != 0 || rowFade < 1;
            D2D1_MATRIX_3X2_F rowTransform;
            if (moved) {
                g_rt->GetTransform(&rowTransform);
                g_rt->SetTransform(D2D1::Matrix3x2F::Translation(slide, 0) * rowTransform);
                if (rowFade < 1) PushFade(R(t.rcList.left, y, t.rcList.right, y + rh), rowFade);
            }
            D2D1_RECT_F row = R(t.rcList.left + 6, y + 1, rowRight, y + rh - 1);
            bool sel = t.sel[idx] != 0;
            if (t.dupes && it.group % 2 == 0) g_cv.Fill(R(t.rcList.left, y, t.rcList.right, y + rh), Alpha(g_theme.text, 0.035f));   // alternate sets
            if (t.dupes && v > 0 && t.items[t.view[v - 1]].group != it.group)
                g_cv.Fill(R(t.rcList.left + 10, y - 0.5f, rowRight, y + 0.5f), g_theme.divider);
            if (sel) g_cv.FillRound(row, 6, Alpha(g_theme.accent, listFocus ? 0.24f : 0.11f));
            else if (g_hotRow == v && g_hotPane == paneIdx && g_drag == Drag::None) g_cv.FillRound(row, 6, g_theme.hover);
            if (!g_dropFolder.empty() && it.isDir() && _wcsicmp(full.c_str(), g_dropFolder.c_str()) == 0)
                g_cv.StrokeRound(row, 6, g_theme.accent, 2);
            else if (v == t.focus && listFocus && !sel) g_cv.StrokeRound(row, 6, Alpha(g_theme.accent, 0.45f), 1);
            float ry = y + rh / 2;
            float fade = (it.attrs & FILE_ATTRIBUTE_HIDDEN) ? 0.55f : 1.0f;
            bool cmpOn = t.comparing && DualMode();
            if (cmpOn && it.cmp == CmpSame) fade *= 0.5f;   // the same on both sides: quieter
            D2D1_COLOR_F tc = Alpha(g_theme.text, fade), sc = Alpha(g_theme.subtext, fade);
            for (auto& c : t.cols) {
                D2D1_RECT_F cell = R(c.left + 10, y, c.right - 10, y + rh);
                switch (c.col) {
                    case ColName: {
                        int sc = idx < (int)t.stackCount.size() ? t.stackCount[idx] : 0;
                        float indent = sc < 0 ? 22.0f : 0.0f;
                        if (sc < 0) {
                            // older version under its newest: a little tree connector
                            float lx = c.left + 16;
                            g_cv.Fill(R(lx, y, lx + 1, ry), g_theme.divider);
                            g_cv.Fill(R(lx, ry - 0.5f, lx + 10, ry + 0.5f), g_theme.divider);
                        }
                        DrawTagDot(full, c.left + 2 + indent, ry);
                        DrawItemIcon(it.icon, c.left + 8 + indent + (16 - iconSz) / 2, ry, iconSz, sc < 0 ? fade * 0.8f : fade);
                        D2D1_RECT_F nr = R(c.left + 34 + indent, y, c.right - 8, y + rh);
                        if (sc > 1) {
                            // "3 versions ▾" after the name ("×3" when the column is narrow)
                            float nameW = MeasureWidth(DisplayName(it), g_fUi);
                            std::wstring pill = std::to_wstring(sc) + L" versions";
                            float pw = MeasureWidth(pill, g_fSmall) + 30;
                            if (nameW + 10 + pw > nr.right - nr.left) { pill = L"\x00D7" + std::to_wstring(sc); pw = MeasureWidth(pill, g_fSmall) + 28; }
                            float px = std::min(nr.left + nameW + 10, nr.right - pw);
                            if (px > nr.left + 30) {
                                D2D1_RECT_F pr = R(px, ry - 10, px + pw, ry + 10);
                                nr.right = px - 4;
                                bool open = t.openStacks.count(t.stackKeys[idx]) != 0;
                                AddZone(ZStack, idx, pr, paneIdx);
                                bool hotPill = HotP(ZStack, idx, paneIdx);
                                g_cv.FillRound(pr, 10, Alpha(g_theme.accent, hotPill ? 0.30f : open ? 0.24f : 0.16f));
                                g_cv.Text(pill, g_fSmall, R(pr.left + 9, pr.top, pr.right - 18, pr.bottom), g_theme.text);
                                g_cv.Glyph(open ? 0xE70E : 0xE70D, g_fIconSmall, R(pr.right - 19, pr.top, pr.right - 5, pr.bottom), g_theme.accent);
                            }
                        }
                        if (cmpOn && it.cmp > CmpSame) {
                            // compare: "only here" / "newer" / "older" / "different" after the name
                            std::wstring pill;
                            D2D1_COLOR_F pc = g_theme.subtext;
                            switch (it.cmp) {
                                case CmpOnlyHere: pill = L"only here"; pc = Rgb(0x30A46C); break;
                                case CmpNewer: pill = L"newer"; pc = g_theme.accent; break;
                                case CmpOlder: pill = L"older"; pc = g_theme.subtext; break;
                                case CmpChanged: pill = L"different"; pc = Rgb(0xF5A524); break;
                                case CmpFolderDiff: pill = L"contents differ"; pc = Rgb(0xF5A524); break;
                                default: pill = L"checking\x2026"; pc = Alpha(g_theme.subtext, 0.7f); break;
                            }
                            float nameW = MeasureWidth(DisplayName(it), g_fUi);
                            float pw = MeasureWidth(pill, g_fSmall) + 18;
                            float px = std::min(nr.left + nameW + 10, nr.right - pw);
                            if (px > nr.left + 30) {
                                D2D1_RECT_F pr = R(px, ry - 10, px + pw, ry + 10);
                                nr.right = std::min(nr.right, px - 4);
                                g_cv.FillRound(pr, 10, Alpha(pc, 0.16f));
                                g_cv.Text(pill, g_fSmall, R(pr.left + 9, pr.top, pr.right - 4, pr.bottom), Mix(g_theme.text, pc, 0.55f));
                            }
                        }
                        if (active && g_focus == Focus::Rename && idx == g_renameItem) {
                            g_rcRenameBox = R(nr.left - 4, y + 3, std::max(nr.right, nr.left + 220), y + rh - 3);
                            g_cv.FillRound(g_rcRenameBox, 4, g_theme.surfaceStrong);
                            g_cv.StrokeRound(g_rcRenameBox, 4, g_theme.accent, 1.2f);
                            g_renameInput.Draw(g_cv, g_fInput, R(g_rcRenameBox.left + 4, g_rcRenameBox.top, g_rcRenameBox.right - 4, g_rcRenameBox.bottom),
                                               g_theme.text, Alpha(g_theme.accent, 0.4f), g_theme.text, true);
                        } else {
                            g_cv.Text(DisplayName(it), g_fUi, nr, sc < 0 ? Alpha(tc, 0.8f) : tc);
                        }
                        break;
                    }
                    case ColSize: {
                        if (thisPC) { g_cv.Text(it.total ? FormatSize(it.total) : L"", g_fRight, cell, sc); break; }
                        bool known = true;
                        uint64_t sz = it.isDir() ? DirSize(t, it, known) : it.size;
                        if (!known) {
                            if (it.isDir() && SizesAllowed(full)) g_cv.Text(L"…", g_fRight, cell, Alpha(sc, 0.6f));
                            break;
                        }
                        g_cv.Text(FormatSize(sz), g_fRight, R(cell.left, y, cell.right, y + rh - (t.maxSize ? 3 : 0)), sc);
                        if (t.maxSize && sz) {
                            // small size bar relative to the biggest item here
                            float frac = (float)((double)sz / (double)t.maxSize);
                            float bw = std::min(48.0f, cell.right - cell.left);
                            D2D1_RECT_F bar = R(cell.right - bw, y + rh - 6, cell.right, y + rh - 4);
                            g_cv.FillRound(bar, 1, Alpha(g_theme.text, 0.08f));
                            g_cv.FillRound(R(bar.right - bw * std::clamp(frac, 0.03f, 1.0f), bar.top, bar.right, bar.bottom), 1,
                                           Alpha(g_theme.accent, 0.75f));
                        }
                        break;
                    }
                    case ColModified:
                        if (thisPC) {
                            if (it.total) {
                                float used = 1.0f - (float)((double)it.freeBytes / (double)it.total);
                                D2D1_RECT_F bar = R(cell.left, ry - 2, cell.left + 90, ry + 2);
                                g_cv.FillRound(bar, 2, g_theme.surfaceStrong);
                                D2D1_COLOR_F bc = used > 0.9f ? Rgb(0xE5484D) : used > 0.8f ? Rgb(0xF5A524) : g_theme.accent;
                                g_cv.FillRound(R(bar.left, bar.top, bar.left + 90 * std::clamp(used, 0.02f, 1.0f), bar.bottom), 2, bc);
                                g_cv.Text(FormatSize(it.freeBytes) + L" free", g_fSmall, R(cell.left + 100, y, cell.right, y + rh), sc);
                            }
                        } else {
                            g_cv.Text(FormatDate(it.modified), g_fUi, cell, sc);
                        }
                        break;
                    case ColType:
                        if (locationCol && !it.hit.empty()) g_cv.Text(it.hit, g_fUi, cell, sc);   // search inside files: where it matched
                        else if (locationCol) g_cv.Text(PathParent(it.path), g_fUi, cell, sc);
                        else g_cv.Text(t.types[it.type], g_fUi, cell, sc);
                        break;
                }
            }
            if (moved) {
                if (rowFade < 1) PopFade();
                g_rt->SetTransform(rowTransform);
            }
        }
    }
    if (appear < 1) PopFade();
    PaintDust(t);
    // marquee
    if (active && g_drag == Drag::Marquee && g_dragMoved) {
        D2D1_RECT_F m = R(std::min(g_marqueeA.x, g_marqueeB.x), std::min(g_marqueeA.y, g_marqueeB.y) - t.scroll + t.rcList.top,
                          std::max(g_marqueeA.x, g_marqueeB.x), std::max(g_marqueeA.y, g_marqueeB.y) - t.scroll + t.rcList.top);
        g_cv.Fill(m, Alpha(g_theme.accent, 0.15f));
        g_cv.StrokeRound(m, 0, Alpha(g_theme.accent, 0.7f), 1);
    }
    // overlay scrollbar
    D2D1_RECT_F thumb;
    if (ScrollThumb(t, thumb)) {
        AddZone(ZScrollbar, -1, ScrollTrack(t), paneIdx);
        bool hot = HotP(ZScrollbar, -1, paneIdx) || (active && g_drag == Drag::Scrollbar);
        if (!hot) thumb.left += 4;
        g_cv.FillRound(thumb, (thumb.right - thumb.left) / 2, Alpha(g_theme.text, hot ? 0.38f : 0.22f));
    }
    g_rt->PopAxisAlignedClip();
    // dim the inactive pane slightly so the active one stands out
    if (dual && !active) g_cv.Fill(area, Alpha(g_theme.bg, 0.12f));
}

static void PaintPreview(const D2D1_RECT_F& area);    // preview panel section
static void PaintToasts();                             // overlays section
static void PaintOverlays();
static void PaintHoverPreview();
static bool JumpKey(UINT vk);
static void JumpRefresh();
static void JumpClose();
static void QuickLookShow(bool on);
static void QuickLookStep(int d);
static void PlayChime(bool problem);
static void ToggleSpace();
static void JumpOpen();
static POINT MenuPointBelowSearch();
static void ChangedMenu(POINT pt);
static void FocusFilterMenu(POINT pt);
static void ShowToast(const std::wstring& title, const std::wstring& body, const std::wstring& folder, bool problem);
static void PaintQueuePanel();                         // transfer queue section

static float SidebarW() {
    g_aSidebar.Target(g_config.showSidebar ? 1.0f : 0.0f, 170);
    float k = g_aSidebar.Value();
    return k < 0.002f ? 0.0f : g_config.sidebarWidth * k;
}
static float StatusH() { return g_config.showStatusBar ? kStatusH : 0.0f; }
static float PreviewW() {
    g_aPreview.Target(g_config.showPreview ? 1.0f : 0.0f, 170);
    float k = g_aPreview.Value();
    return k < 0.002f ? 0.0f : std::min(g_config.previewWidth, g_W * 0.45f) * k;
}

// Where the panes go (between the sidebar, the preview, the command bar and the status bar)
static D2D1_RECT_F PanesArea() { return R(SidebarW(), ChromeTop(), g_W - PreviewW(), g_H - StatusH()); }

constexpr float kPaneGap = 6;   // the divider between two panes
namespace {
struct SplitDiv { int idx; bool vertical; D2D1_RECT_F rc; };   // idx: i = between groups i, i+1; 100+g*10+j inside group g
struct SplitGeom {
    std::vector<std::pair<int, D2D1_RECT_F>> panes;   // (slot, rect)
    std::vector<SplitDiv> divs;
    float majorLen = 0;
    std::vector<float> minorLen;
};
}  // namespace
static SplitGeom SplitGeometry(const D2D1_RECT_F& a) {
    SplitGeom g;
    bool cols = !g_split.rows;
    float M0 = cols ? a.left : a.top, M1 = cols ? a.right : a.bottom;
    float m0 = cols ? a.top : a.left, m1 = cols ? a.bottom : a.right;
    int G = (int)g_split.groups.size();
    g.majorLen = std::max(0.0f, (M1 - M0) - kPaneGap * (G - 1));
    float pos = M0;
    for (int gi = 0; gi < G; ++gi) {
        const SplitGroup& grp = g_split.groups[gi];
        float g0 = pos, g1 = gi == G - 1 ? M1 : std::floor(pos + g.majorLen * grp.size);
        int n = (int)grp.slots.size();
        float len = std::max(0.0f, (m1 - m0) - kPaneGap * (n - 1));
        g.minorLen.push_back(len);
        float p2 = m0;
        for (int j = 0; j < n; ++j) {
            float n0 = p2, n1 = j == n - 1 ? m1 : std::floor(p2 + len * grp.sizes[j]);
            g.panes.push_back({grp.slots[j], cols ? R(g0, n0, g1, n1) : R(n0, g0, n1, g1)});
            if (j < n - 1) g.divs.push_back({100 + gi * 10 + j, !cols, cols ? R(g0, n1, g1, n1 + kPaneGap) : R(n1, g0, n1 + kPaneGap, g1)});
            p2 = n1 + kPaneGap;
        }
        if (gi < G - 1) g.divs.push_back({gi, cols, cols ? R(g1, m0, g1 + kPaneGap, m1) : R(m0, g1, m1, g1 + kPaneGap)});
        pos = g1 + kPaneGap;
    }
    return g;
}
// The rect of each pane on screen
static std::vector<std::pair<int, D2D1_RECT_F>> PaneRects() {
    D2D1_RECT_F a = PanesArea();
    if (!DualMode()) return {{TB().active, a}};
    return SplitGeometry(a).panes;
}

static float PaneCaptionH() { return PaneCount() >= 2 ? 30.0f : 0.0f; }

// The folder a pane's folder sits in, as a short hint beside its name ("C:\Users\Anthony"); "" when there's nothing useful to add
static std::wstring PaneParentHint(const Pane& t) {
    if (t.path.size() <= 3 || t.searchActive || !t.tagFilter.empty()) return L"";
    size_t cut = t.path.find_last_of(L"\\/");
    if (cut == std::wstring::npos || cut == 0) return L"";
    std::wstring parent = t.path.substr(0, cut);
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';
    return parent;
}

// In split screen each pane gets a slim header: its folder's name, where that folder is, and a button to close the pane.
// The pane you're working in is tinted, with the accent bar along its top edge.
static void PaintPaneCaption(int slot, const D2D1_RECT_F& r, bool active) {
    const Pane& t = TB().pane[slot];
    bool hotCap = Hot(ZPaneCaption, slot), hotClose = Hot(ZPaneClose, slot);
    g_cv.Fill(r, SidebarColor());
    if (active) g_cv.Fill(r, Alpha(g_theme.accent, 0.12f));
    else if (hotCap || hotClose) g_cv.Fill(r, g_theme.hover);
    g_cv.Fill(R(r.left, r.bottom - 1, r.right, r.bottom), g_theme.divider);
    AddZone(ZPaneCaption, slot, r, slot);
    float cy = (r.top + r.bottom) / 2;
    if (t.path.empty()) g_cv.Glyph(0xE7F8, g_fIconSmall, R(r.left + 8, cy - 8, r.left + 26, cy + 8), g_theme.accent);
    else DrawItemIcon(FolderIconIndex(), r.left + 10, cy, 16, active ? 1.0f : 0.75f);
    D2D1_RECT_F cr = R(r.right - 30, cy - 11, r.right - 6, cy + 11);
    float textL = r.left + 34, textR = cr.left - 6;
    std::wstring name = PaneTitle(t);
    IDWriteTextFormat* nf = active ? g_fUiSemi : g_fUi;
    float nameW = std::min(MeasureWidth(name, nf) + 2, std::max(0.0f, textR - textL));
    g_cv.Text(name, nf, R(textL, r.top, textL + nameW, r.bottom), active ? g_theme.text : g_theme.subtext);
    std::wstring hint = PaneParentHint(t);
    float hx = textL + nameW + 10;
    if (!hint.empty() && textR - hx > 40)
        g_cv.Text(hint, g_fSmall, R(hx, r.top, textR, r.bottom - 1), Alpha(g_theme.subtext, active ? 0.75f : 0.55f));
    // close: always shown so it's easy to find; brightens under the mouse
    AddZone(ZPaneClose, slot, cr, slot);
    if (hotClose) g_cv.FillRound(cr, 5, Alpha(g_theme.text, 0.12f));
    g_cv.Glyph(0xE711, g_fIconSmall, cr, hotClose ? g_theme.text : Alpha(g_theme.subtext, active || hotCap ? 0.95f : 0.7f));
}

static Anim g_aBar[3];        // the active pane's accent bar: its left, top and right edges
static int g_barSlot = -1;
static int g_barPanes = 0;

// ---- panes grow in when you split and close up when one closes (from the animation hub: Multiview shuffle).
// Each pane's rect eases to its new place with a small spring; keyed by pane id, since closing a pane shifts slots.
namespace {
struct PaneAnim { Anim r[4]; };
}  // namespace
static std::map<int, PaneAnim> g_paneAnim;
static std::wstring g_paneAnimKey;
static D2D1_RECT_F g_paneAnimArea{};
static int g_paneAnimTab = -1, g_paneAnimActive = -1;

static bool RectSame(const D2D1_RECT_F& a, const D2D1_RECT_F& b) {
    return std::fabs(a.left - b.left) < 0.5f && std::fabs(a.top - b.top) < 0.5f && std::fabs(a.right - b.right) < 0.5f && std::fabs(a.bottom - b.bottom) < 0.5f;
}
// A new pane starts squeezed flat on the side away from the pane it split from, then opens out
static D2D1_RECT_F PaneSeed(const D2D1_RECT_F& rc, const D2D1_RECT_F& from) {
    float dx = (rc.left + rc.right) / 2 - (from.left + from.right) / 2, dy = (rc.top + rc.bottom) / 2 - (from.top + from.bottom) / 2;
    if (std::fabs(dx) >= std::fabs(dy)) return dx >= 0 ? R(rc.right, rc.top, rc.right, rc.bottom) : R(rc.left, rc.top, rc.left, rc.bottom);
    return dy >= 0 ? R(rc.left, rc.bottom, rc.right, rc.bottom) : R(rc.left, rc.top, rc.right, rc.top);
}
// Replaces each rect with where it is drawn right now; true while any pane is still moving
static bool PaneLayoutAnimate(std::vector<std::pair<int, D2D1_RECT_F>>& rects, const D2D1_RECT_F& area) {
    Tab& tb = TB();
    std::wstring key = DualMode() ? SplitFormat(g_split) : L"one";
    for (auto& pr : rects) key += L"|" + std::to_wstring(tb.pane[pr.first].id);
    bool instant = AnimScale() <= 0 || g_drag == Drag::PaneSplit || tb.id != g_paneAnimTab || !RectSame(area, g_paneAnimArea) || g_paneAnim.empty();
    bool changed = key != g_paneAnimKey;
    D2D1_RECT_F prev = area;
    auto pa = g_paneAnim.find(g_paneAnimActive);
    if (pa != g_paneAnim.end()) prev = R(pa->second.r[0].Value(), pa->second.r[1].Value(), pa->second.r[2].Value(), pa->second.r[3].Value());
    std::map<int, PaneAnim> next;
    for (auto& [slot, rc] : rects) {
        int id = tb.pane[slot].id;
        auto it = g_paneAnim.find(id);
        PaneAnim a = it != g_paneAnim.end() ? it->second : PaneAnim{};
        float v[4] = {rc.left, rc.top, rc.right, rc.bottom};
        if (instant || (!changed && it != g_paneAnim.end() && !a.r[0].Moving() && !a.r[1].Moving() && !a.r[2].Moving() && !a.r[3].Moving())) {
            for (int k = 0; k < 4; ++k) a.r[k].Jump(v[k]);
        } else if (changed) {
            if (it == g_paneAnim.end()) {
                D2D1_RECT_F sd = PaneSeed(rc, prev);
                a.r[0].Jump(sd.left); a.r[1].Jump(sd.top); a.r[2].Jump(sd.right); a.r[3].Jump(sd.bottom);
            }
            for (int k = 0; k < 4; ++k) { a.r[k].spring = true; a.r[k].Target(v[k], 300); }
        }
        next[id] = a;
    }
    g_paneAnim.swap(next);
    g_paneAnimKey = key;
    g_paneAnimArea = area;
    g_paneAnimTab = tb.id;
    g_paneAnimActive = tb.pane[tb.active].id;
    bool moving = false;
    for (auto& [slot, rc] : rects) {
        const PaneAnim& a = g_paneAnim[tb.pane[slot].id];
        D2D1_RECT_F now = R(a.r[0].Value(), a.r[1].Value(), a.r[2].Value(), a.r[3].Value());
        if (!RectSame(now, rc)) moving = true;
        rc = now;
    }
    return moving;
}

static void PaintPanes() {
    D2D1_RECT_F area = PanesArea();
    float right = area.right, top = area.top, bottom = area.bottom;
    Tab& tb = TB();
    for (int i = 0; i < kMaxPanes; ++i)
        if (!SlotVisible(i)) tb.pane[i].rcPane = tb.pane[i].rcList = tb.pane[i].rcHeader = R(0, 0, 0, 0);
    SplitGeom geo;
    if (DualMode()) geo = SplitGeometry(area);
    else geo.panes = {{tb.active, area}};
    auto rects = geo.panes;
    bool moving = PaneLayoutAnimate(rects, area);
    if (moving) {
        // while panes slide, the gaps between them show the window behind
        g_cv.Fill(area, SidebarColor());
        g_rt->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
    }
    float cap = PaneCaptionH();
    for (auto& [slot, rc] : rects) {
        bool act = tb.active == slot;
        if (rc.right - rc.left < 48 || rc.bottom - rc.top < 60) {   // still opening (or nearly closed): just its surface
            Pane& p = tb.pane[slot];
            p.rcPane = rc;
            p.rcList = p.rcHeader = R(0, 0, 0, 0);
            g_cv.Fill(rc, MainColor());
            continue;
        }
        D2D1_RECT_F body = rc;
        if (cap > 0) {
            PaintPaneCaption(slot, R(rc.left, rc.top, rc.right, rc.top + cap), act);
            body.top += cap;
        }
        PaintPane(tb.pane[slot], slot, body, act);
    }
    if (moving) g_rt->PopAxisAlignedClip();
    if (DualMode()) {
        bool dragging = g_drag == Drag::PaneSplit;
        if (!moving) for (auto& d : geo.divs) {
            ZoneKind k = d.vertical ? ZPaneSplitter : ZPaneSplitterH;
            g_cv.Fill(d.rc, SidebarColor());
            AddZone(k, d.idx, d.rc);
            bool hot = Hot(k, d.idx) || (dragging && g_dragIdx == d.idx);
            D2D1_COLOR_F c = hot ? Alpha(g_theme.accent, 0.7f) : g_theme.divider;
            float cx = (d.rc.left + d.rc.right) / 2, cy = (d.rc.top + d.rc.bottom) / 2;
            if (d.vertical) g_cv.Fill(R(cx - 0.5f, d.rc.top, cx + 0.5f, d.rc.bottom), c);
            else g_cv.Fill(R(d.rc.left, cy - 0.5f, d.rc.right, cy + 0.5f), c);
        }
        // the active pane's accent bar along its top edge slides over when you switch panes
        D2D1_RECT_F ar{};
        for (auto& [slot, rc] : rects) if (slot == tb.active) ar = rc;
        int n = SplitCount(g_split);
        bool settled = g_aBar[0].Value() == g_aBar[0].to && g_aBar[1].Value() == g_aBar[1].to && g_aBar[2].Value() == g_aBar[2].to;
        if (!moving && g_barPanes == n && g_barSlot >= 0 && g_barSlot != tb.active) {
            g_aBar[0].Target(ar.left, 180);
            g_aBar[1].Target(ar.top, 180);
            g_aBar[2].Target(ar.right, 180);
        } else if (moving || g_barPanes != n || g_barSlot < 0 || settled) {   // (resizing, dragging a divider, panes moving: follow at once)
            g_aBar[0].Jump(ar.left);
            g_aBar[1].Jump(ar.top);
            g_aBar[2].Jump(ar.right);
        }
        g_barSlot = tb.active;
        g_barPanes = n;
        float bt = g_aBar[1].Value();
        g_cv.Fill(R(g_aBar[0].Value(), bt, g_aBar[2].Value(), bt + 2), g_theme.accent);
    }
    // a tab being dragged onto the panes: show where it will go
    if (g_splitDrop.on && g_splitDrop.slot >= 0) {
        D2D1_RECT_F h = g_splitDrop.hl;
        g_cv.FillRound(h, 6, Alpha(g_theme.accent, 0.16f));
        g_cv.br->SetColor(Alpha(g_theme.accent, 0.85f));
        g_rt->DrawRoundedRectangle(D2D1::RoundedRect(R(h.left + 1, h.top + 1, h.right - 1, h.bottom - 1), 6, 6), g_cv.br, 1.5f);
        static const wchar_t* kLabel[] = {L"Split left", L"Split right", L"Split up", L"Split down", L"Open here"};
        std::wstring label = kLabel[std::clamp(g_splitDrop.edge, 0, 4)];
        float w = MeasureWidth(label, g_fUiSemi) + 28;
        float cx = (h.left + h.right) / 2, cy = (h.top + h.bottom) / 2;
        D2D1_RECT_F pill = R(cx - w / 2, cy - 16, cx + w / 2, cy + 16);
        g_cv.FillRound(pill, 16, g_theme.accent);
        g_cv.Text(label, g_fCenter, pill, g_theme.onAccent);
    }
    if (PreviewW() > 0) {
        if (g_ql.open) g_cv.Fill(R(right, top, g_W, bottom), SidebarColor());
        else PaintPreview(R(right, top, g_W, bottom));
    }
}

// ---- resizing panes (dragging a divider) and dropping tabs onto them
static SplitLayout g_splitDragOrig;   // the layout when a divider drag began

// Move divider `idx` by `delta` DIPs from where the drag began (or give its two panes the same size)
static void PaneSplitSet(int idx, float delta, bool equalize) {
    SplitLayout& L = g_split;
    const SplitLayout& O = equalize ? g_split : g_splitDragOrig;
    if (!SplitSameShape(L, O)) return;
    SplitGeom geo = SplitGeometry(PanesArea());
    float *a, *b, oa, ob, len;
    if (idx < 100) {
        if (idx < 0 || idx + 1 >= (int)L.groups.size()) return;
        a = &L.groups[idx].size;
        b = &L.groups[idx + 1].size;
        oa = O.groups[idx].size;
        ob = O.groups[idx + 1].size;
        len = geo.majorLen;
    } else {
        int gi = (idx - 100) / 10, j = (idx - 100) % 10;
        if (gi >= (int)L.groups.size() || j + 1 >= (int)L.groups[gi].sizes.size() || gi >= (int)geo.minorLen.size()) return;
        a = &L.groups[gi].sizes[j];
        b = &L.groups[gi].sizes[j + 1];
        oa = O.groups[gi].sizes[j];
        ob = O.groups[gi].sizes[j + 1];
        len = geo.minorLen[gi];
    }
    if (len < 60) return;
    float sum = oa + ob;
    if (equalize) {
        *a = *b = sum / 2;
    } else {
        float mn = std::min(sum * 0.45f, 140.0f / len);   // a pane keeps at least ~140 DIPs
        *a = std::clamp(oa + delta / len, mn, sum - mn);
        *b = sum - *a;
    }
    if (!L.rows && L.groups.size() == 2) g_config.paneRatio = std::clamp(L.groups[0].size, 0.2f, 0.8f);   // (the old two-pane setting)
    if (equalize) { SplitStore(); ConfigSave(); Redraw(); }
}

static int TabIndexById(int id) {
    for (int i = 0; i < (int)g_tabs.size(); ++i) if (g_tabs[i].id == id) return i;
    return -1;
}

// The tab is back over the tab bar (or the drag was called off): show it again
static void TabSplitDropCancel() {
    if (!g_splitDrop.on) return;
    g_splitDrop = SplitDrop{};
    if (g_dragIdx >= 0 && g_dragIdx < (int)g_tabs.size() && g_active != g_dragIdx) ActivateTab(g_dragIdx);
}

// A tab dragged over the panes: the panes show the tab you were on, and the half of a pane the tab
// would take lights up (the middle of a pane: open it there instead). Returns false when not over the panes.
static bool TabSplitDropUpdate(float x, float y) {
    D2D1_RECT_F a = PanesArea();
    bool inside = g_dragIdx >= 0 && g_dragIdx < (int)g_tabs.size() && x >= a.left && x < a.right && y >= a.top && y < a.bottom;
    if (!inside) { TabSplitDropCancel(); return false; }
    if (!g_splitDrop.on) {
        int target = TabIndexById(g_dragPrevTabId);
        if (target < 0 || target == g_dragIdx) target = g_tabs.size() < 2 ? g_dragIdx : g_dragIdx > 0 ? g_dragIdx - 1 : g_dragIdx + 1;
        g_splitDrop.on = true;
        if (target != g_active) ActivateTab(target);
    }
    bool same = g_active == g_dragIdx;
    for (auto& [slot, rc] : PaneRects()) {
        if (x < rc.left || x >= rc.right || y < rc.top || y >= rc.bottom) continue;
        float w = std::max(1.0f, rc.right - rc.left), h = std::max(1.0f, rc.bottom - rc.top);
        float fx = (x - rc.left) / w, fy = (y - rc.top) / h;
        float d[4] = {fx, 1 - fx, fy, 1 - fy};
        int e = (int)(std::min_element(d, d + 4) - d);
        int edge = d[e] < 0.3f ? e : 4;
        if (DualMode() && SplitCount(g_split) >= kMaxPanes) edge = 4;   // no room for another pane
        g_splitDrop.slot = slot;
        g_splitDrop.edge = edge;
        if (same && edge == 4) { g_splitDrop.slot = -1; break; }   // (dropping a tab onto itself does nothing)
        float mx = (rc.left + rc.right) / 2, my = (rc.top + rc.bottom) / 2;
        switch (edge) {
            case 0: g_splitDrop.hl = R(rc.left + 4, rc.top + 4, mx - 2, rc.bottom - 4); break;
            case 1: g_splitDrop.hl = R(mx + 2, rc.top + 4, rc.right - 4, rc.bottom - 4); break;
            case 2: g_splitDrop.hl = R(rc.left + 4, rc.top + 4, rc.right - 4, my - 2); break;
            case 3: g_splitDrop.hl = R(rc.left + 4, my + 2, rc.right - 4, rc.bottom - 4); break;
            default: g_splitDrop.hl = R(rc.left + 8, rc.top + 8, rc.right - 8, rc.bottom - 8); break;
        }
        break;
    }
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    return true;
}

// Let go over the panes: the dragged tab's folder becomes a new pane there (or opens in that pane), and the
// tab itself goes away since its folder now lives in the split. Dragging the only tab splits it in two.
static void TabSplitDrop() {
    SplitDrop d = g_splitDrop;
    g_splitDrop = SplitDrop{};
    int src = g_dragIdx, dst = g_active;
    if (src < 0 || src >= (int)g_tabs.size()) return;
    if (d.slot < 0 || d.edge < 0) { if (g_active != src) ActivateTab(src); return; }
    bool same = src == dst;
    int slot = d.slot;
    if (d.edge <= 3) {
        slot = SplitInsert(d.slot, d.edge);   // (in the tab in front, which is the drop target)
        if (slot < 0) { ActivateTab(src); return; }
    }
    Tab& to = g_tabs[dst];
    std::wstring title;
    if (same) {
        ResetPane(to.pane[slot], to.pane[to.active].path, &to.pane[to.active]);
        title = PaneTitle(to.pane[slot]);
    } else {
        Tab& from = g_tabs[src];
        to.pane[slot] = std::move(from.pane[from.active]);
        to.pane[slot].shownAt = GetTickCount();
        title = PaneTitle(to.pane[slot]);
        if (from.compare) CompareCancel(from.id);
        g_tabs.erase(g_tabs.begin() + src);
        if (dst > src) --dst;
    }
    g_active = dst;
    g_tabs[dst].active = slot;
    g_dragIdx = -1;
    SplitChanged();
    SetStatus(d.edge <= 3 ? title + L" opened in a new pane   ·   Ctrl+Shift+W closes a pane   ·   drag a divider to resize"
                          : title + L" opened in this pane");
}

// ============================================================ status bar
// ---- transfers: progress bars glide to each new value instead of jumping, and a file hops between two
// folders while a copy or move runs (from the animation hub: File hop)
static std::map<int, Anim> g_aJobFrac;
static float SmoothProgress(int jobId, float frac) {
    Anim& a = g_aJobFrac[jobId];
    if (!a.init || frac < a.to) a.Jump(frac);
    else a.Target(frac, 420);
    if (g_aJobFrac.size() > 64) g_aJobFrac.clear();
    return a.Value();
}
constexpr UINT_PTR TIMER_HOP = 41;
static void PaintFileHop(float x, float cy, JobKind kind) {
    DWORD now = GetTickCount();
    float sc = std::max(0.5f, AnimScale());
    float period = 1100 * sc;
    D2D1_COLOR_F fc = Alpha(g_theme.subtext, 0.75f);
    // two folders: a tab on top, a body below
    auto folder = [&](float fx) {
        g_cv.FillRound(R(fx, cy - 5, fx + 5, cy - 2), 1, fc);
        g_cv.FillRound(R(fx, cy - 3, fx + 11, cy + 5), 1.5f, fc);
    };
    folder(x);
    folder(x + 24);
    for (int i = 0; i < 2; ++i) {
        float p = std::fmod((now % 100000) / period + i * 0.5f, 1.0f);
        float px = x + 3 + 20 * p, py = cy - 3 - std::sin(p * 3.14159f) * 9;
        float a = p < 0.12f ? p / 0.12f : p > 0.88f ? (1 - p) / 0.12f : 1;
        D2D1_MATRIX_3X2_F old;
        g_rt->GetTransform(&old);
        g_rt->SetTransform(D2D1::Matrix3x2F::Rotation(p * 180, D2D1::Point2F(px + 2.5f, py + 3)) * old);
        g_cv.FillRound(R(px, py, px + 5, py + 6), 1, Alpha(kind == JobKind::Move ? Mix(g_theme.accent, g_theme.text, 0.25f) : g_theme.accent, a));
        g_rt->SetTransform(old);
    }
    // keep it moving at a light ~30 frames a second (not the full animation rate) while the copy runs
    if (g_hwnd) SetTimer(g_hwnd, TIMER_HOP, 33, nullptr);
}

static void PaintStatus() {
    float top = g_H - kStatusH;
    D2D1_RECT_F r = R(0, top, g_W, g_H);
    g_cv.Fill(r, ChromeColor());
    g_cv.Fill(R(0, top, g_W, top + 0.5f), g_theme.divider);
    Pane& t = T();
    std::wstring left;
    if (!g_statusMsg.empty()) {
        left = g_statusMsg;
    } else {
        size_t total = t.view.size();
        left = WithCommas(total) + (t.searchActive ? (total == 1 ? L" result" : L" results") : (total == 1 ? L" item" : L" items"));
        if (t.dupes && t.searchActive) {
            if (t.searchRunning) left = (t.dupesPhase.empty() ? std::wstring(L"Looking at files") : t.dupesPhase) + L"\x2026   ·   " +
                                        WithCommas(t.searchScanned) + L" files";
            else left = WithCommas(total) + L" files in " + WithCommas(t.dupesGroups) + (t.dupesGroups == 1 ? L" set" : L" sets") +
                        L"   ·   " + FormatSize(t.dupesWasted) + L" could be freed   ·   Tools \x25BE selects the extra copies";
            if (t.searchCapped) left += L"   ·   first " + WithCommas(kDupesMaxResults) + L" shown";
        } else if (t.searchActive) {
            if (t.searchRunning) {
                bool inside = !ParseQuery(t.searchQuery).content.empty();
                left += (inside ? L"   ·   reading documents" : L"   ·   searching") +
                        (t.searchScanned ? L" (" + WithCommas(t.searchScanned) + (inside ? L" files)" : L" folders)") : std::wstring()) + L"…";
            }
            else if (t.searchCapped && t.searchEverything && t.searchTotal) left += L"   ·   first " + WithCommas(total) + L" of " + WithCommas(t.searchTotal);
            else if (t.searchCapped) left += L"   ·   stopped at " + WithCommas(kSearchMaxResults) + L" — be more specific";
            if (t.searchEverything) left += L"   ·   via Everything";
            else if (t.searchIndex) left += L"   ·   from Strata's index";
            else if (!t.searchRunning && t.path.empty()) left += L"   ·   tip: install Everything for instant whole-PC search";
        } else if (!t.filter.text.empty() && !t.path.empty()) {
            left += L" match   ·   Enter searches subfolders";
        }
        int n = 0;
        uint64_t bytes = 0;
        bool anyDir = false;
        for (int v : t.view) if (t.sel[v]) { ++n; bytes += t.items[v].isDir() ? 0 : t.items[v].size; anyDir |= t.items[v].isDir(); }
        if (n) {
            left += L"   ·   " + WithCommas(n) + L" selected";
            if (bytes || !anyDir) left += L"  (" + FormatSize(bytes) + L")";
        }
        if (!t.archive.empty()) left += L"   ·   inside " + PathLeaf(t.archive) + L" (read-only)";
        if (t.comparing && DualMode()) {
            size_t only = 0, newer = 0, older = 0, diff = 0, checking = 0;
            for (auto& it : t.items)
                switch (it.cmp) {
                    case CmpOnlyHere: ++only; break;
                    case CmpNewer: ++newer; break;
                    case CmpOlder: ++older; break;
                    case CmpChanged: case CmpFolderDiff: ++diff; break;
                    case CmpChecking: ++checking; break;
                    default: break;
                }
            std::wstring c;
            auto add = [&](size_t n, const wchar_t* what) { if (n) c += (c.empty() ? L"" : L", ") + WithCommas(n) + what; };
            add(only, L" only here");
            add(newer, L" newer");
            add(older, L" older");
            add(diff, L" different");
            add(checking, L" checking");
            left += L"   ·   " + (c.empty() ? std::wstring(CompareReady(TB()) ? L"same as the other side" : L"open a folder on each side to compare") : c);
        }
        size_t hiddenCount = 0;
        if (!g_config.showHidden) for (auto& it : t.items) if (ItemHidden(it)) ++hiddenCount;
        if (hiddenCount) left += L"   ·   " + WithCommas(hiddenCount) + L" hidden (Ctrl+H)";
        if (!t.focusFilter.empty() && !DriveView(t)) {
            size_t outside = t.items.size() >= t.view.size() + hiddenCount ? t.items.size() - t.view.size() - hiddenCount : 0;
            left += L"   ·   focus: " + (t.focusLabel.empty() ? t.focusFilter : t.focusLabel) + L" (" + WithCommas(outside) + L" not shown, Esc)";
        }
    }
    if (!g_statusMsg.empty()) {
        // a new message slides up into place; "Copied …" gets a check mark that draws itself (hub: Copy to check)
        float k = Since(g_statusAt, 220);
        float dy = (1 - k) * 8, x = 14;
        PushFade(R(0, top, g_W * 0.6f, g_H), 0.2f + 0.8f * k);
        if (g_statusMsg.rfind(L"Copied", 0) == 0) {
            float c = Since(g_statusAt, 360);
            float cx = x + 7, cy = (top + g_H) / 2 + dy;
            float pop = 1 + 0.25f * std::sin(std::min(1.0f, c * 1.6f) * 3.14159f);
            g_cv.Circle(cx, cy, 7.5f * pop, Alpha(Rgb(0x30A46C), 0.22f));
            D2D1_POINT_2F p0 = D2D1::Point2F(cx - 3.5f, cy + 0.2f), p1 = D2D1::Point2F(cx - 1, cy + 2.8f), p2 = D2D1::Point2F(cx + 3.8f, cy - 2.6f);
            float a1 = std::clamp(c * 2.2f, 0.0f, 1.0f), a2 = std::clamp(c * 2.2f - 1, 0.0f, 1.0f);
            g_cv.br->SetColor(Rgb(0x30A46C));
            g_rt->DrawLine(p0, D2D1::Point2F(p0.x + (p1.x - p0.x) * a1, p0.y + (p1.y - p0.y) * a1), g_cv.br, 1.6f);
            if (a2 > 0) g_rt->DrawLine(p1, D2D1::Point2F(p1.x + (p2.x - p1.x) * a2, p1.y + (p2.y - p1.y) * a2), g_cv.br, 1.6f);
            x += 22;
        }
        g_cv.Text(left, g_fSmall, R(x, top + dy, g_W * 0.6f, g_H + dy), g_theme.text);
        PopFade();
    } else {
        g_cv.Text(left, g_fSmall, R(14, top, g_W * 0.6f, g_H), g_theme.subtext);
    }
    // right side: transfer queue status when there is any, otherwise keyboard hints
    auto jobs = QueueSnapshot();
    const JobInfo* cur = nullptr;
    size_t pending = 0;
    for (auto& j : jobs) {
        if (j.state == JobState::Running || j.state == JobState::Paused || j.state == JobState::Scanning) { if (!cur) cur = &j; }
        if (j.state == JobState::Queued) ++pending;
    }
    if (cur || !jobs.empty()) {
        std::wstring q;
        float frac = -1;
        if (cur) {
            q = cur->state == JobState::Scanning ? L"Preparing transfer…" : cur->state == JobState::Paused ? L"Paused" :
                std::wstring(cur->kind == JobKind::Copy ? L"Copying " : cur->kind == JobKind::Move ? L"Moving " :
                             cur->kind == JobKind::Zip ? L"Zipping " : L"Extracting ") + WithCommas(cur->doneFiles) + L" of " + WithCommas(cur->totalFiles);
            if (cur->state == JobState::Running && cur->bytesPerSec > 0)
                q += L"   ·   " + FormatSize((uint64_t)cur->bytesPerSec) + L"/s" + (cur->etaSec >= 0 ? L"   ·   " + FormatDuration(cur->etaSec) + L" left" : L"");
            if (pending) q += L"   ·   +" + std::to_wstring(pending) + L" queued";
            if (cur->totalBytes) frac = (float)((double)cur->doneBytes / (double)cur->totalBytes);
        } else {
            q = L"Transfers done";
        }
        bool hop = cur && cur->state == JobState::Running && AnimScale() > 0;
        float tw = MeasureWidth(q, g_fSmall) + 24 + (frac >= 0 ? 70 : 0) + (hop ? 40 : 0);
        D2D1_RECT_F zr = R(g_W - 14 - tw, top + 3, g_W - 8, g_H - 3);
        AddZone(ZQueueStatus, -1, zr);
        if (Hot(ZQueueStatus) || g_queueOpen) g_cv.FillRound(zr, 5, g_theme.hover);
        float x0 = zr.left + 8;
        if (hop) {
            // a little file hopping from one folder to the other while a transfer runs (hub: File hop)
            PaintFileHop(x0, (top + g_H) / 2 + 1, cur->kind);
            x0 += 40;
        }
        if (frac >= 0) {
            frac = SmoothProgress(cur->id, frac);
            D2D1_RECT_F bar = R(x0, (top + g_H) / 2 - 2, x0 + 60, (top + g_H) / 2 + 2);
            g_cv.FillRound(bar, 2, g_theme.surfaceStrong);
            g_cv.FillRound(R(bar.left, bar.top, bar.left + 60 * std::clamp(frac, 0.02f, 1.0f), bar.bottom), 2, g_theme.accent);
            x0 += 70;
        }
        g_cv.Text(q, g_fSmall, R(x0, top, zr.right - 6, g_H), g_theme.text);
        return;
    }
    std::wstring hints = DualMode() ? L"Tab switch pane   ·   F5 copy   ·   F6 move   ·   Space quick look   ·   Ctrl+Shift+P all actions"
                                    : L"Space quick look   ·   Ctrl+G jump to folder   ·   Ctrl+K search   ·   Ctrl+Shift+P all actions";
    g_cv.Text(hints, g_fSmallRight, R(g_W * 0.4f, top, g_W - 14, g_H), Alpha(g_theme.subtext, 0.75f));
}

// ============================================================ transfer queue panel
static void PaintQueuePanel() {
    static bool shown = false;
    if (!g_queueOpen) { shown = false; return; }
    auto jobs = QueueSnapshot();
    if (jobs.empty()) { g_queueOpen = false; shown = false; return; }
    if (!shown) { g_queueOpenedAt = GetTickCount(); shown = true; }
    size_t show = std::min<size_t>(jobs.size(), 6);
    float w = std::min(460.0f, g_W - 40), rowH = 64, headH = 40, footH = 36;
    float h = headH + show * rowH + footH;
    // the card rises out of the status bar when it opens (hub: Drawer push)
    float rise = Since(g_queueOpenedAt, 230);
    float right = g_W - 12, bottom = g_H - StatusH() - 10 + (1 - rise) * 18;
    D2D1_RECT_F card = R(right - w, bottom - h, right, bottom);
    PushFade(R(card.left - 10, card.top - 10, card.right + 10, card.bottom + 10), rise);
    // shadow + card
    g_cv.FillRound(R(card.left - 1, card.top + 2, card.right + 1, card.bottom + 4), 12, Rgb(0x000000, 0.25f));
    g_cv.FillRound(card, 10, g_theme.surface);
    g_cv.StrokeRound(card, 10, g_theme.divider, 1);
    AddZone(ZNone, -1, card);   // swallow clicks on the card background
    g_cv.Text(L"Transfers", g_fUiSemi, R(card.left + 16, card.top, card.right - 50, card.top + headH), g_theme.text);
    D2D1_RECT_F close = R(card.right - 38, card.top + 6, card.right - 10, card.top + headH - 6);
    AddZone(ZQueueClose, -1, close);
    if (Hot(ZQueueClose)) g_cv.FillRound(close, 5, g_theme.hover);
    g_cv.Glyph(0xE711, g_fIconSmall, close, g_theme.subtext);
    float y = card.top + headH;
    for (size_t k = 0; k < show; ++k) {
        const JobInfo& j = jobs[jobs.size() - show + k];   // newest at the bottom
        D2D1_RECT_F row = R(card.left + 10, y, card.right - 10, y + rowH);
        g_cv.Fill(R(row.left + 6, row.top, row.right - 6, row.top + 0.5f), g_theme.divider);
        bool active = j.state == JobState::Running || j.state == JobState::Paused || j.state == JobState::Scanning || j.state == JobState::Queued;
        g_cv.Text(j.title, g_fUi, R(row.left + 6, row.top + 6, row.right - 80, row.top + 28), g_theme.text);
        std::wstring sub;
        switch (j.state) {
            case JobState::Queued: sub = L"Waiting"; break;
            case JobState::Scanning: sub = L"Counting files…"; break;
            case JobState::Paused: sub = L"Paused — " + FormatSize(j.doneBytes) + L" of " + FormatSize(j.totalBytes); break;
            case JobState::Running:
                sub = FormatSize(j.doneBytes) + L" of " + FormatSize(j.totalBytes);
                if (j.bytesPerSec > 0) sub += L"  ·  " + FormatSize((uint64_t)j.bytesPerSec) + L"/s";
                if (j.etaSec >= 0) sub += L"  ·  " + FormatDuration(j.etaSec) + L" left";
                if (j.verify) sub += L"  ·  verifying";
                break;
            case JobState::Done: sub = j.errors ? L"Done with " + std::to_wstring(j.errors) + L" problem(s)" : L"Done — " + FormatSize(j.totalBytes); break;
            case JobState::Failed: sub = L"Failed" + (j.lastError.empty() ? L"" : L" — " + j.lastError.substr(0, j.lastError.find(L'\n'))); break;
            case JobState::Cancelled: sub = L"Cancelled"; break;
        }
        if (!j.current.empty() && j.state == JobState::Running) sub += L"  ·  " + j.current;
        g_cv.Text(sub, g_fSmall, R(row.left + 6, row.top + 26, row.right - 80, row.top + 44), g_theme.subtext);
        float frac = j.totalBytes ? (float)((double)j.doneBytes / (double)j.totalBytes) : (j.state == JobState::Done ? 1.0f : 0.0f);
        frac = SmoothProgress(j.id, frac);
        D2D1_RECT_F bar = R(row.left + 6, row.top + 48, row.right - 80, row.top + 52);
        g_cv.FillRound(bar, 2, g_theme.surfaceStrong);
        D2D1_COLOR_F bc = j.state == JobState::Failed || j.errors ? Rgb(0xF5A524) : j.state == JobState::Cancelled ? g_theme.subtext : g_theme.accent;
        g_cv.FillRound(R(bar.left, bar.top, bar.left + (bar.right - bar.left) * std::clamp(frac, 0.0f, 1.0f), bar.bottom), 2, bc);
        if (active) {
            D2D1_RECT_F pb = R(row.right - 72, row.top + 16, row.right - 40, row.top + 44);
            D2D1_RECT_F cb = R(row.right - 36, row.top + 16, row.right - 4, row.top + 44);
            AddZone(ZQueueJobPause, j.id, pb);
            AddZone(ZQueueJobCancel, j.id, cb);
            if (Hot(ZQueueJobPause, j.id)) g_cv.FillRound(pb, 5, g_theme.hover);
            if (Hot(ZQueueJobCancel, j.id)) g_cv.FillRound(cb, 5, g_theme.hover);
            g_cv.Glyph(j.state == JobState::Paused ? 0xE768 : 0xE769, g_fIcon, pb, g_theme.text);
            g_cv.Glyph(0xE711, g_fIcon, cb, g_theme.text);
        }
        y += rowH;
    }
    D2D1_RECT_F clear = R(card.left + 12, card.bottom - footH + 4, card.left + 140, card.bottom - 6);
    AddZone(ZQueueClear, -1, clear);
    if (Hot(ZQueueClear)) g_cv.FillRound(clear, 5, g_theme.hover);
    g_cv.Text(L"Clear finished", g_fSmall, R(clear.left + 8, clear.top, clear.right, clear.bottom), g_theme.accent);
    PopFade();
}

static void Paint() {
    if (!EnsureDevice()) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_W = Px2Dip(rc.right);
    g_H = Px2Dip(rc.bottom);
    if (!g_tabs.empty() && (g_config.showPreview || g_ql.open)) PreviewRefresh(false);   // follows the selection
    g_zones.clear();
    g_overlayZoneStart = (size_t)-1;
    g_rt->BeginDraw();
    g_rt->Clear(g_theme.backdrop ? D2D1::ColorF(0, 0, 0, 0) : g_theme.bottomBg);
    if (!g_tabs.empty()) {
        g_cmdTip.clear();
        PaintToolbar();
        if (g_config.showCommandBar) PaintCommandBar();
        if (SidebarW() > 0) PaintSidebar();
        else g_rcSidebar = R(0, 0, 0, 0);
        PaintPanes();
        if (g_config.showStatusBar) PaintStatus();
        PaintQueuePanel();
        PaintTitleBar();   // last, so the dragged tab floats over everything
        PaintCommandTip();
        PaintHoverPreview();
        PaintToasts();
        PaintOverlays();
    }
    HRESULT hr = g_rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) { DiscardDevice(); Redraw(); }
    SetTimer(g_hwnd, TIMER_TRIM, 3000, nullptr);   // restarts with every frame
}

// ============================================================ hit testing
static Zone HitZoneTop(float x, float y) {
    // prefer the most specific zone (later zones are drawn on top, but tabs/close and dividers need priority)
    Zone best{ZNone, -1, {}};
    size_t from = g_overlayZoneStart < g_zones.size() ? g_overlayZoneStart : 0;   // an open overlay covers everything else
    for (size_t zi = from; zi < g_zones.size(); ++zi) {
        const Zone& z = g_zones[zi];
        if (!In(z.rc, x, y)) continue;
        if (z.kind == ZTabClose || z.kind == ZHeaderDiv || z.kind == ZSideSplitter || z.kind == ZScrollbar || z.kind == ZSearchClear) return z;
        best = z;
    }
    return best;
}

// ============================================================ menus
static void PinColorMenu(int pinIdx, POINT pt) {
    struct C { const wchar_t* name; uint32_t rgb; } colors[] = {
        {L"No color", 0}, {L"Red", 0xE5484D}, {L"Orange", 0xF5A524}, {L"Yellow", 0xF2D13A}, {L"Green", 0x30A46C},
        {L"Blue", 0x3E8EF7}, {L"Purple", 0x8E4EC6}, {L"Pink", 0xE93D82}};
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < (int)std::size(colors); ++i)
        AppendMenuW(m, MF_STRING | (g_config.pins[pinIdx].color == colors[i].rgb ? MF_CHECKED : 0), 100 + i, colors[i].name);
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 100 && cmd < 100 + std::size(colors)) {
        g_config.pins[pinIdx].color = colors[cmd - 100].rgb;
        ConfigSave();
        Redraw();
    }
}

static void SidebarMenu(ZoneKind k, int idx, POINT pt) {
    if (k == ZSideSection) {
        auto order = SidebarOrder();
        int pos = (int)(std::find(order.begin(), order.end(), idx) - order.begin());
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, SideCollapsed(idx) ? L"Expand" : L"Collapse");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (pos == 0 ? MF_GRAYED : 0), 2, L"Move section up");
        AppendMenuW(m, MF_STRING | (pos + 1 >= (int)order.size() ? MF_GRAYED : 0), 3, L"Move section down");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 4, L"Reset sidebar order");
        AppendMenuW(m, MF_GRAYED, 0, L"Tip: drag headers and items to rearrange");
        UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
        DestroyMenu(m);
        if (cmd == 1) ToggleSidebarSection(idx);
        if (cmd == 2) SideMove(ZSideSection, pos, pos - 1);
        if (cmd == 3) SideMove(ZSideSection, pos, pos + 2);
        if (cmd == 4) {
            g_config.sidebarOrder.clear();
            g_config.driveOrder.clear();
            SortDrives(g_drives);
            ConfigSave();
        }
        Redraw();
        return;
    }
    int count = SideItemCount(k);
    auto addMoves = [&](HMENU m) {
        AppendMenuW(m, MF_STRING | (idx == 0 ? MF_GRAYED : 0), 30, L"Move up");
        AppendMenuW(m, MF_STRING | (idx + 1 >= count ? MF_GRAYED : 0), 31, L"Move down");
    };
    auto doMoves = [&](UINT cmd) {
        if (cmd == 30) SideMove(k, idx, idx - 1);
        if (cmd == 31) SideMove(k, idx, idx + 2);
    };
    if (k == ZSideTag || k == ZSideSaved) {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, L"Open");
        AppendMenuW(m, MF_STRING, 2, L"Open in new tab");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        addMoves(m);
        AppendMenuW(m, MF_STRING, 3, k == ZSideTag ? L"Edit tags in Settings…" : L"Remove saved search");
        UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
        DestroyMenu(m);
        doMoves(cmd);
        if (cmd == 1) { if (k == ZSideTag) ShowTag(T(), g_config.tags[idx].id); else RunSavedSearch(idx, false); }
        if (cmd == 2) {
            AddTab(L"", true, g_active + 1);
            if (k == ZSideTag) ShowTag(T(), g_config.tags[idx].id); else RunSavedSearch(idx, false);
        }
        if (cmd == 3) {
            if (k == ZSideTag) OpenSettings(PageTags);
            else { g_config.savedSearches.erase(g_config.savedSearches.begin() + idx); ConfigSave(); }
        }
        Redraw();
        return;
    }
    std::wstring path;
    if (k == ZSidePin) path = g_config.pins[idx].path;
    else if (k == ZSideDrive) path = g_drives[idx].root;
    else if (k == ZSideRecent) path = g_config.recentFolders[idx];
    else if (k == ZSideNet) path = g_net[idx].path;
    else return;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Open");
    AppendMenuW(m, MF_STRING, 2, L"Open in new tab");
    AppendMenuW(m, MF_STRING, 6, L"Open in new window");
    AppendMenuW(m, MF_STRING, 3, L"Open terminal here");
    AppendMenuW(m, MF_STRING, 4, L"Copy path");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    if (k == ZSidePin) {
        AppendMenuW(m, MF_STRING, 10, L"Color tag…");
        AppendMenuW(m, MF_STRING | (idx == 0 ? MF_GRAYED : 0), 11, L"Move up");
        AppendMenuW(m, MF_STRING | (idx + 1 == (int)g_config.pins.size() ? MF_GRAYED : 0), 12, L"Move down");
        AppendMenuW(m, MF_STRING, 13, L"Unpin");
    } else if (k == ZSideNet) {
        if (g_net[idx].disconnected) AppendMenuW(m, MF_STRING, 41, L"Connect");
        AppendMenuW(m, MF_STRING, 40, L"Check again");
        AppendMenuW(m, MF_STRING, 14, L"Pin to sidebar");
    } else if (k == ZSideRecent) {
        AppendMenuW(m, MF_STRING, 14, L"Pin to sidebar");
        AppendMenuW(m, MF_STRING, 15, L"Remove from recent");
        AppendMenuW(m, MF_STRING, 16, L"Clear recent folders");
    } else {
        addMoves(m);
        AppendMenuW(m, MF_STRING, 21, L"Show what's using space");
        if (const DriveExtra* ex = ExtraOf(path)) {
            if (ex->ejectable) AppendMenuW(m, MF_STRING, 22, L"Eject");
            AppendMenuW(m, MF_STRING, 23, L"Drive health\x2026");
        }
        AppendMenuW(m, MF_STRING, 20, L"Properties");
    }
    AppendMenuW(m, MF_STRING | (DualMode() ? 0 : MF_GRAYED), 5, L"Open in other pane");
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    switch (cmd) {
        case 1: if (k == ZSideNet) OpenNetPlace(idx, false); else Navigate(T(), path); break;
        case 2: if (k == ZSideNet) OpenNetPlace(idx, true); else OpenFolderInNewTab(path, true); break;
        case 6: OpenNewWindow(path, L"", 0, false, nullptr); break;
        case 40: for (auto& np : g_net) if (np.path == path) np.state = 0; ListNetworkAsync(g_hwnd); ListDrivesAsync(g_hwnd); break;
        case 41: OpenNetPlace(idx, false); break;
        case 22: EjectDrive(path); break;
        case 23:
            if (const DriveExtra* ex = ExtraOf(path)) {
                std::wstring name = path.substr(0, 2);
                for (auto& dr : g_drives) if (dr.root == path) name = DriveDisplayName(dr);
                std::wstring body;
                if (!ex->model.empty()) body += ex->model + (ex->bus.empty() ? L"" : L"  (" + ex->bus + L")") + L"\n\n";
                body += ex->health == 0 ? L"Health: good" : ex->health == 1 ? L"Health: warning \x2014 " + ex->healthWhy :
                        ex->health == 2 ? L"Health: failing \x2014 " + ex->healthWhy + L". Back up what's on it soon." :
                        std::wstring(L"Health: this drive doesn't report it");
                if (ex->tempC >= 0) body += L"\nTemperature: " + std::to_wstring(ex->tempC) + L"\x00B0" L"C";
                if (ex->wornPct >= 0) body += L"\nLife used: " + std::to_wstring(ex->wornPct) + L"%";
                if (ex->powerOnHours) body += L"\nPowered on for: " + WithCommas(ex->powerOnHours) + L" hours";
                NoticeDialog(g_hwnd, name, body, ex->health >= 1);
            }
            break;
        case 3: OpenTerminalHere(g_hwnd, path, false); break;
        case 4: CopyPathsToClipboard({path}); break;
        case 10: PinColorMenu(idx, pt); break;
        case 30: case 31: doMoves(cmd); break;
        case 11: std::swap(g_config.pins[idx], g_config.pins[idx - 1]); ConfigSave(); break;
        case 12: std::swap(g_config.pins[idx], g_config.pins[idx + 1]); ConfigSave(); break;
        case 13: g_config.pins.erase(g_config.pins.begin() + idx); ConfigSave(); break;
        case 14: TogglePin(path); break;
        case 15: g_config.recentFolders.erase(g_config.recentFolders.begin() + idx); ConfigSave(); break;
        case 16: g_config.recentFolders.clear(); ConfigSave(); break;
        case 5: Navigate(OtherPane(), path); break;
        case 20: ShowProperties(g_hwnd, {path}); break;
        case 21: Navigate(T(), path); T().spaceSticky = true; T().viewMode = ViewSpace; break;
    }
    Redraw();
}

static void TabMenu(int idx, POINT pt) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"New tab\tCtrl+T");
    AppendMenuW(m, MF_STRING, 2, L"Duplicate tab");
    AppendMenuW(m, MF_STRING, 8, L"Move to new window");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 3, L"Close tab\tCtrl+W");
    AppendMenuW(m, MF_STRING | (g_tabs.size() > 1 ? 0 : MF_GRAYED), 4, L"Close other tabs");
    AppendMenuW(m, MF_STRING | (idx + 1 < (int)g_tabs.size() ? 0 : MF_GRAYED), 5, L"Close tabs to the right");
    AppendMenuW(m, MF_STRING | (g_closedTabs.empty() ? MF_GRAYED : 0), 6, L"Reopen closed tab\tCtrl+Shift+T");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_tabs[idx].locked ? MF_CHECKED : 0), 7, L"Lock tab to this folder");
    HMENU colors = CreatePopupMenu();
    static const struct { const wchar_t* name; uint32_t rgb; } kTabColors[] = {
        {L"None", 0}, {L"Red", 0xE5484D}, {L"Orange", 0xF76B15}, {L"Yellow", 0xF5C518}, {L"Green", 0x30A46C},
        {L"Teal", 0x12A594}, {L"Blue", 0x3E8EED}, {L"Purple", 0x8E4EC6}, {L"Pink", 0xD6409F}};
    for (int c = 0; c < (int)std::size(kTabColors); ++c)
        AppendMenuW(colors, MF_STRING | (g_tabs[idx].color == kTabColors[c].rgb ? MF_CHECKED : 0), 20 + c, kTabColors[c].name);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)colors, L"Tab color");
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 20 && cmd < 20 + std::size(kTabColors)) { g_tabs[idx].color = kTabColors[cmd - 20].rgb; Redraw(); return; }
    switch (cmd) {
        case 8: MoveTabToNewWindow(idx); return;
        case 7:
            g_tabs[idx].locked = !g_tabs[idx].locked;
            SetStatus(g_tabs[idx].locked ? L"Tab locked: folders you open from here appear in new tabs" : L"Tab unlocked");
            break;
        case 1: AddTab(g_tabs[idx].pane[g_tabs[idx].active].path, true, idx + 1); break;
        case 2: {
            SessionTab st = TabState(g_tabs[idx]);
            int at = AddTab(st.left, true, idx + 1, &st.right, st.activePane, &st.panes);
            for (int p = 0; p < kMaxPanes; ++p) { g_tabs[at].pane[p].back = g_tabs[idx].pane[p].back; g_tabs[at].pane[p].fwd = g_tabs[idx].pane[p].fwd; }
            break;
        }
        case 3: CloseTab(idx); break;
        case 4: {
            // locked tabs stay
            int keepId = g_tabs[idx].id;
            for (int i = (int)g_tabs.size() - 1; i >= 0; --i)
                if (g_tabs[i].id != keepId && !g_tabs[i].locked) { g_closedTabs.push_back(TabState(g_tabs[i])); g_tabs.erase(g_tabs.begin() + i); }
            for (int i = 0; i < (int)g_tabs.size(); ++i) if (g_tabs[i].id == keepId) g_active = i;
            ActivateTab(g_active);
            break;
        }
        case 5:
            for (int i = (int)g_tabs.size() - 1; i > idx; --i) {
                if (g_tabs[i].locked) continue;
                g_closedTabs.push_back(TabState(g_tabs[i]));
                g_tabs.erase(g_tabs.begin() + i);
            }
            if (g_active > idx) g_active = idx;
            ActivateTab(g_active);
            break;
        case 6: ReopenClosedTab(); break;
    }
}

static void AppMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    HMENU view = CreatePopupMenu(), look = CreatePopupMenu();
    // View ▸
    AppendMenuW(view, MF_POPUP | (DualMode() ? MF_CHECKED : 0), (UINT_PTR)SplitMenu(), L"Split screen");
    AppendMenuW(view, MF_STRING | (T().viewMode == ViewGrid ? MF_CHECKED : 0), 31, L"Grid view\tCtrl+Shift+G");
    AppendMenuW(view, MF_STRING | (T().viewMode == ViewPhotos ? MF_CHECKED : 0), 37, L"Photo view\tCtrl+Shift+I");
    AppendMenuW(view, MF_STRING | (T().viewMode == ViewSpace ? MF_CHECKED : 0), 34, L"Space view\tCtrl+Shift+S");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING | (g_config.showPreview ? MF_CHECKED : 0), 32, L"Preview panel\tCtrl+P");
    AppendMenuW(view, MF_STRING | (g_config.showSidebar ? MF_CHECKED : 0), 33, L"Sidebar\tCtrl+B");
    AppendMenuW(view, MF_STRING | (g_config.showCommandBar ? MF_CHECKED : 0), 36, L"Command bar");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING | (g_config.showHidden ? MF_CHECKED : 0), 10, L"Hidden items\tCtrl+H");
    AppendMenuW(view, MF_STRING | (g_config.showExtensions ? MF_CHECKED : 0), 11, L"File extensions");
    AppendMenuW(view, MF_STRING | (g_config.foldersFirst ? MF_CHECKED : 0), 12, L"Folders first");
    AppendMenuW(view, MF_STRING | (g_config.stackVersions ? MF_CHECKED : 0), 35, L"Stack file versions");
    // Appearance ▸ (theme, background, row height)
    AppendMenuW(look, MF_STRING | MF_GRAYED, 0, L"Theme");
    for (int i = 0; i < kThemePresetCount; ++i)
        AppendMenuW(look, MF_STRING | (g_config.theme == kThemePresets[i].id ? MF_CHECKED : 0), 100 + i, kThemePresets[i].name);
    const wchar_t* backs[] = {L"solid", L"mica", L"acrylic"};
    const wchar_t* backNames[] = {L"Solid", L"Mica", L"Acrylic (blur)"};
    AppendMenuW(look, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(look, MF_STRING | MF_GRAYED, 0, L"Background");
    for (int i = 0; i < 3; ++i)
        AppendMenuW(look, MF_STRING | (g_config.backdrop == backs[i] ? MF_CHECKED : 0) | (i && !SystemBackdropSupported() ? MF_GRAYED : 0),
                    200 + i, backNames[i]);
    AppendMenuW(look, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(look, MF_STRING | MF_GRAYED, 0, L"Row height");
    AppendMenuW(look, MF_STRING | (g_config.density == L"compact" ? MF_CHECKED : 0), 300, L"Compact");
    AppendMenuW(look, MF_STRING | (g_config.density == L"comfortable" ? MF_CHECKED : 0), 301, L"Comfortable");
    AppendMenuW(look, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(look, MF_STRING, 23, L"More in Settings…");

    AppendMenuW(m, MF_STRING, 1, L"New tab\tCtrl+T");
    AppendMenuW(m, MF_STRING | (g_closedTabs.empty() ? MF_GRAYED : 0), 2, L"Reopen closed tab\tCtrl+Shift+T");
    AppendMenuW(m, MF_STRING | (g_undo.empty() ? MF_GRAYED : 0), 3, L"Undo\tCtrl+Z");
    AppendMenuW(m, MF_STRING | (QueueSnapshot().empty() ? MF_GRAYED : 0), 4, L"Transfers\tCtrl+J");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 40, L"Jump to folder…\tCtrl+G");
    AppendMenuW(m, MF_STRING, 41, L"What changed…\tCtrl+Shift+H");
    AppendMenuW(m, MF_STRING | (T().focusFilter.empty() ? 0 : MF_CHECKED), 42, L"Focus filter…\tCtrl+Shift+F");
    AppendMenuW(m, MF_STRING, 43, L"Tools (compare, duplicates, zips)…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)view, L"View");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)look, L"Appearance");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU help = CreatePopupMenu();
    AppendMenuW(help, MF_STRING, 44, L"Command palette\tCtrl+Shift+P");
    AppendMenuW(help, MF_STRING, 45, L"Take the tour");
    AppendMenuW(help, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(help, MF_STRING, 24, L"Check for updates");
    AppendMenuW(help, MF_STRING, 22, L"About Strata");
    MenuIcon(help, 44, 0xE756);
    MenuIcon(help, 45, 0xE897);
    AppendMenuW(m, MF_STRING, 44, L"Command palette\tCtrl+Shift+P");
    AppendMenuW(m, MF_STRING, 23, L"Settings\tCtrl+,");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)help, L"Help");
    MenuIcon(m, 1, 0xE710);    // add
    MenuIcon(m, 2, 0xE777);    // restore
    MenuIcon(m, 3, 0xE7A7);    // undo
    MenuIcon(m, 4, 0xE896);    // download
    MenuIcon(m, 40, 0xE838);   // folder open
    MenuIcon(m, 41, 0xE81C);   // history
    MenuIcon(m, 42, 0xE71C);   // filter
    MenuIcon(m, 43, 0xE90F);   // repair
    MenuIcon(m, 23, 0xE713);   // settings
    MenuIcon(m, 44, 0xE756);   // command palette
    MenuIcon(help, 24, 0xE895);   // sync
    MenuIcon(help, 22, 0xE946);   // info
    {
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_DATA;
        mi.dwItemData = 0xE8A9;   // view (submenus are set by position)
        SetMenuItemInfoW(m, 10, TRUE, &mi);
        mi.dwItemData = 0xE790;   // color
        SetMenuItemInfoW(m, 11, TRUE, &mi);
        mi.dwItemData = 0xE897;   // help
        SetMenuItemInfoW(m, 15, TRUE, &mi);
    }
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_RIGHTALIGN, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 100 && cmd < 100 + (UINT)kThemePresetCount) { g_config.theme = kThemePresets[cmd - 100].id; ConfigSave(); ApplyTheme(); return; }
    if (cmd >= 200 && cmd < 203) { g_config.backdrop = backs[cmd - 200]; ConfigSave(); ApplyTheme(); return; }
    if (SplitMenuCommand(cmd)) { Redraw(); return; }
    switch (cmd) {
        case 1: NewTab(); break;
        case 2: ReopenClosedTab(); break;
        case 10: g_config.showHidden = !g_config.showHidden; ConfigSave(); for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) BuildView(t); break;
        case 11: g_config.showExtensions = !g_config.showExtensions; ConfigSave(); break;
        case 12: g_config.foldersFirst = !g_config.foldersFirst; ConfigSave(); for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) BuildView(t); break;
        case 20: g_config.restoreSession = !g_config.restoreSession; ConfigSave(); break;
        case 21: Navigate(T(), DataDir()); break;
        case 22: OpenSettings(PageAbout); break;
        case 23: OpenSettings(-1); break;
        case 24: AutoUpdateCheckNow(); g_manualUpdateCheck = true; SetStatus(L"Checking for updates…"); break;
        case 3: Undo(); break;
        case 4: g_queueOpen = true; g_queueTouched = true; break;
        case 30: ToggleDual(); break;
        case 31: ToggleGrid(); break;
        case 37: TogglePhotos(); break;
        case 34: ToggleSpace(); break;
        case 36: g_config.showCommandBar = !g_config.showCommandBar; ConfigSave(); break;
        case 35: g_config.stackVersions = !g_config.stackVersions; ConfigSave(); for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) BuildView(pn); break;
        case 40: JumpOpen(); break;
        case 44: PaletteOpen(); break;
        case 45: MainStartTour(); break;
        case 41: ChangedMenu(MenuPointBelowSearch()); break;
        case 42: FocusFilterMenu(MenuPointBelowSearch()); break;
        case 43: ToolsMenu(MenuPointBelowSearch()); break;
        case 32: TogglePreview(); break;
        case 33: g_config.showSidebar = !g_config.showSidebar; ConfigSave(); break;
        case 300: g_config.density = L"compact"; ConfigSave(); break;
        case 301: g_config.density = L"comfortable"; ConfigSave(); break;
    }
    Redraw();
}

static void HeaderMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    for (int c = 1; c < ColCount; ++c)
        AppendMenuW(m, MF_STRING | (g_config.columnVisible[c] ? MF_CHECKED : 0), 1 + c, kColLabel[c]);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 50, L"Reset column widths");
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 2 && cmd < 1 + ColCount) g_config.columnVisible[cmd - 1] = !g_config.columnVisible[cmd - 1];
    if (cmd == 50) { Config d; for (int c = 0; c < ColCount; ++c) g_config.columnWidth[c] = d.columnWidth[c]; }
    if (cmd) { ConfigSave(); Redraw(); }
}

static void CrumbMenu(int crumbIdx, POINT pt) {
    // children of the crumb's folder; the next crumb in the path is checked
    const Crumb& c = g_crumbs[crumbIdx];
    std::vector<std::wstring> paths, labels;
    if (c.path.empty()) {
        for (auto& d : g_drives) { paths.push_back(d.root); labels.push_back(DriveDisplayName(d)); }
    } else {
        for (auto& name : ListSubfolders(c.path, 400, g_config.showHidden)) { paths.push_back(PathJoin(c.path, name)); labels.push_back(name); }
    }
    std::wstring next = crumbIdx + 1 < (int)g_crumbs.size() ? g_crumbs[crumbIdx + 1].path : L"";
    HMENU m = CreatePopupMenu();
    if (paths.empty()) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No subfolders");
    for (size_t i = 0; i < paths.size(); ++i) {
        std::wstring label = labels[i];
        for (size_t k = 0; k < label.size(); ++k) if (label[k] == L'&') { label.insert(k, L"&"); ++k; }
        AppendMenuW(m, MF_STRING | (!next.empty() && _wcsicmp(next.c_str(), paths[i].c_str()) == 0 ? MF_CHECKED : 0) |
                           ((i > 0 && i % 30 == 0) ? MF_MENUBARBREAK : 0), 1 + i, label.c_str());
    }
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 1 && cmd <= paths.size()) {
        if (GetKeyState(VK_CONTROL) < 0) OpenFolderInNewTab(paths[cmd - 1], true);
        else Navigate(T(), paths[cmd - 1]);
    }
}

static void OverflowMenu(POINT pt) {
    HMENU m = CreatePopupMenu();
    for (size_t i = 0; i < g_hiddenCrumbs.size(); ++i) {
        std::wstring p = g_hiddenCrumbs[i];
        std::wstring label = p == L"\x01" ? L"This PC" : (p.size() == 3 && g_driveNames.count(p) ? g_driveNames[p] : PathLeaf(p));
        AppendMenuW(m, MF_STRING, 1 + i, label.c_str());
    }
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 1 && cmd <= g_hiddenCrumbs.size()) {
        std::wstring p = g_hiddenCrumbs[cmd - 1];
        Navigate(T(), p == L"\x01" ? L"" : p);
    }
}

// ============================================================ compare folders, zips, duplicates, terminal + actions
// ---- Compare (dual pane, Ctrl+Shift+D): mark what is only on one side, newer, older or different
static void ComputeCompare(Tab& tb) {
    for (int i = 0; i < kMaxPanes; ++i) {
        Pane& p = tb.pane[i];
        p.comparing = tb.compare && i < 2;   // compare looks at the first two panes
        for (auto& it : p.items) it.cmp = CmpNone;
    }
    if (!tb.compare || !CompareReady(tb)) {
        CompareCancel(tb.id);
        for (auto& p : tb.pane) BuildView(p);
        return;
    }
    Pane& a = tb.pane[0];
    Pane& b = tb.pane[1];
    std::unordered_map<std::wstring, int> inB;
    for (int i = 0; i < (int)b.items.size(); ++i) inB[ToLower(b.items[i].name)] = i;
    std::vector<std::wstring> folders, files;
    std::vector<uint8_t> matched(b.items.size(), 0);
    bool contents = g_config.compareContents;
    for (auto& x : a.items) {
        auto f = inB.find(ToLower(x.name));
        if (f == inB.end()) { x.cmp = CmpOnlyHere; continue; }
        Item& y = b.items[f->second];
        matched[f->second] = 1;
        if (x.isDir() && y.isDir()) { x.cmp = y.cmp = CmpChecking; folders.push_back(x.name); continue; }
        if (x.isDir() != y.isDir()) { x.cmp = y.cmp = CmpChanged; continue; }
        if (contents && x.size == y.size) { x.cmp = y.cmp = CmpChecking; files.push_back(x.name); continue; }
        if (x.size == y.size && CompareSameTime(x.modified, y.modified)) { x.cmp = y.cmp = CmpSame; continue; }
        if (CompareSameTime(x.modified, y.modified)) { x.cmp = y.cmp = CmpChanged; continue; }
        bool aNewer = CompareFileTime(&x.modified, &y.modified) > 0;
        x.cmp = aNewer ? CmpNewer : CmpOlder;
        y.cmp = aNewer ? CmpOlder : CmpNewer;
    }
    for (size_t i = 0; i < b.items.size(); ++i) if (!matched[i]) b.items[i].cmp = CmpOnlyHere;
    tb.cmpGen = g_nextGen++;
    if (!folders.empty() || !files.empty()) CompareCheckAsync(g_hwnd, tb.id, tb.cmpGen, a.path, b.path, folders, files, contents);
    else CompareCancel(tb.id);
    for (auto& p : tb.pane) BuildView(p);
}

static void OnCompare(CompareCheck* c) {
    for (auto& tb : g_tabs) {
        if (tb.id != c->tab || tb.cmpGen != c->gen || !tb.compare) continue;
        Item* x = nullptr;
        Item* y = nullptr;
        for (auto& it : tb.pane[0].items) if (_wcsicmp(it.name.c_str(), c->name.c_str()) == 0) { x = &it; break; }
        for (auto& it : tb.pane[1].items) if (_wcsicmp(it.name.c_str(), c->name.c_str()) == 0) { y = &it; break; }
        if (!x || !y) break;
        if (c->same) x->cmp = y->cmp = CmpSame;
        else if (c->folder) x->cmp = y->cmp = CmpFolderDiff;
        else if (CompareSameTime(x->modified, y->modified)) x->cmp = y->cmp = CmpChanged;
        else {
            bool aNewer = CompareFileTime(&x->modified, &y->modified) > 0;
            x->cmp = aNewer ? CmpNewer : CmpOlder;
            y->cmp = aNewer ? CmpOlder : CmpNewer;
        }
        if (g_config.compareOnlyDiffs && c->same) for (auto& p : tb.pane) BuildView(p);
        break;
    }
    delete c;
    Redraw();
}

static void ToggleCompare() {
    Tab& tb = TB();
    if (!tb.compare) {
        if (!DualMode()) { SetStatus(L"Compare works on two panes: split the window first (Ctrl+\\)"); return; }
        if (!PlainFolder(tb.pane[0]) || !PlainFolder(tb.pane[1])) { SetStatus(L"Open a folder on each side first, then compare them"); return; }
        if (_wcsicmp(tb.pane[0].path.c_str(), tb.pane[1].path.c_str()) == 0) { SetStatus(L"Both panes show the same folder: open another one on one side"); return; }
    }
    tb.compare = !tb.compare;
    ComputeCompare(tb);
    SetStatus(tb.compare ? L"Comparing the two folders   ·   Tools \x25BE copies the differences across   ·   Ctrl+Shift+D stops"
                         : L"Stopped comparing");
}

static void SetCompareOption(bool contents, bool value) {
    (contents ? g_config.compareContents : g_config.compareOnlyDiffs) = value;
    ConfigSave();
    for (auto& tb : g_tabs) if (tb.compare) ComputeCompare(tb);
    Redraw();
}

// Copy what is only here and what is newer here to the other side (the active pane is the source)
static void CopyDifferences() {
    Tab& tb = TB();
    if (!tb.compare || !CompareReady(tb)) { SetStatus(L"Compare the two folders first (Ctrl+Shift+D)"); return; }
    int ai = tb.active < 2 ? tb.active : 0;   // compare pairs the first two panes; the focused one of them is the source
    Pane& a = tb.pane[ai];
    Pane& o = tb.pane[1 - ai];
    bool anySel = SelectedCount(a) > 0;
    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    size_t added = 0, updated = 0, skipped = 0;
    uint64_t bytes = 0;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    for (int i = 0; i < (int)a.items.size(); ++i) {
        const Item& it = a.items[i];
        if (anySel && !a.sel[i]) continue;
        std::wstring from = PathJoin(a.path, it.name), to = PathJoin(o.path, it.name);
        switch (it.cmp) {
            case CmpOnlyHere:
                pairs.push_back({from, to});
                ++added;
                if (!it.isDir()) bytes += it.size;
                else { FolderSize fs; if (SizesGet(from, fs)) bytes += fs.bytes; }
                break;
            case CmpNewer:
                pairs.push_back({from, to});
                ++updated;
                bytes += it.size;
                break;
            case CmpChanged: ++skipped; break;
            case CmpFolderDiff:
            case CmpChecking:
                if (it.isDir()) SyncPlan(from, to, pairs, added, updated, skipped, bytes);
                break;   // a file whose contents are still being compared waits for the answer
                break;
            default: break;
        }
    }
    SetCursor(old);
    if (pairs.empty()) {
        SetStatus(skipped ? L"Nothing newer to copy (" + WithCommas(skipped) + L" different with the same date are left alone)"
                          : L"Nothing to copy: " + PaneTitle(o) + L" already has everything that's here");
        return;
    }
    std::wstring what;
    if (added) what = WithCommas(added) + L" new";
    if (updated) what += (what.empty() ? L"" : L" and ") + WithCommas(updated) + L" newer";
    std::wstring body = FormatSize(bytes) + L" from " + PaneTitle(a) + (anySel ? L" (only what's selected)." : L".");
    if (updated) body += L"\nThe older copies in " + PaneTitle(o) + L" go to the Recycle Bin first, so Ctrl+Z puts everything back. "
                         L"On drives without a Recycle Bin, Strata asks before replacing.";
    if (skipped) body += L"\n" + WithCommas(skipped) + (skipped == 1 ? L" item has" : L" items have") +
                         L" the same date on both sides but different contents, so " + (skipped == 1 ? L"it stays" : L"they stay") + L" as it is.";
    if (!ConfirmDialog(g_hwnd, L"Copy " + what + (added + updated == 1 ? L" item" : L" items") + L" to " + PaneTitle(o) + L"?", body, L"Copy",
                       false, DlgSpec::Question))
        return;
    QueueAddSync(pairs, o.path, L"Copying differences to " + PaneTitle(o));
    g_queueOpen = true;
    g_queueOpenedAt = GetTickCount();
    g_queueTouched = false;
    Redraw();
}

static void SelectDifferences() {
    Pane& t = T();
    if (!TB().compare) { SetStatus(L"Compare the two folders first (Ctrl+Shift+D)"); return; }
    std::fill(t.sel.begin(), t.sel.end(), 0);
    int n = 0;
    for (int v = 0; v < (int)t.view.size(); ++v)
        if (t.items[t.view[v]].cmp > CmpSame) { t.sel[t.view[v]] = 1; if (!n) t.focus = v; ++n; }
    SetStatus(n ? L"Selected " + WithCommas(n) + L" different " + (n == 1 ? L"item" : L"items") : L"Nothing here differs from the other side");
}

// ---- Zips: Add to zip (Ctrl+Shift+A) and Extract all (Ctrl+Shift+X)
static std::vector<std::wstring> SelectionOrFocus(const Pane& t) {
    auto paths = SelectedPaths(t);
    if (paths.empty() && t.focus >= 0 && t.focus < (int)t.view.size()) paths.push_back(ItemPath(t, t.items[t.view[t.focus]]));
    return paths;
}

// ---- batch image tools (imagetools.cpp does the work on a thread)
static bool g_imgRunning = false;
// preset: 0 email 1280 JPG, 1 1920, 2 2560, 3 half, 4 to JPG, 5 to PNG, 6 custom
static void ResizeImages(int preset) {
    Pane& t = T();
    if (!PlainFolder(t)) { SetStatus(L"Open the folder that holds the images first"); return; }
    if (g_imgRunning) { SetStatus(L"Images are still being made \x2014 wait for those to finish"); return; }
    ImageJob job;
    for (auto& p : SelectionOrFocus(t)) if (!IsDirectory(p) && IsImageFile(p)) job.files.push_back(p);
    if (job.files.empty()) { SetStatus(L"Select some images first"); return; }
    std::wstring sub = L"Resized";
    switch (preset) {
        case 0: job.maxSide = 1280; job.format = 1; job.quality = 0.8f; sub = L"For email"; break;
        case 1: job.maxSide = 1920; break;
        case 2: job.maxSide = 2560; break;
        case 3: job.percent = 50; break;
        case 4: job.format = 1; job.quality = 0.92f; sub = L"JPG"; break;
        case 5: job.format = 2; sub = L"PNG"; break;
        case 6: {
            std::wstring v = L"1600";
            if (!TextDialog(g_hwnd, L"Custom size", L"The longest side, in pixels (like 1600), or a percentage (like 40%). Smaller images are left their size.", v, L"Resize")) return;
            while (!v.empty() && v.back() == L' ') v.pop_back();
            bool pct = !v.empty() && v.back() == L'%';
            if (pct) v.pop_back();
            int n = _wtoi(v.c_str());
            if (n <= 0 || (pct && n > 400) || (!pct && n > 30000)) { SetStatus(L"That size doesn't look right: try something like 1600 or 40%"); return; }
            if (pct) job.percent = n; else job.maxSide = n;
            break;
        }
    }
    job.outDir = PathJoin(t.path, sub);
    g_imgRunning = true;
    SetStatus(L"Making " + WithCommas(job.files.size()) + (job.files.size() == 1 ? L" image\x2026" : L" images\x2026"));
    ImageJobStart(g_hwnd, std::move(job));
}

static void OnImages(ImageProgress* p) {
    if (!p->finished) {
        SetStatus(L"Making images: " + std::to_wstring(p->done) + L" of " + std::to_wstring(p->total) + L"  \x00B7  " + p->current);
    } else {
        g_imgRunning = false;
        SetStatus(L"");
        int ok = p->done - p->failed;
        std::wstring where = PathLeaf(p->outDir);
        if (ok > 0) {
            std::wstring body = WithCommas(ok) + (ok == 1 ? L" image" : L" images") + L" in \"" + where + L"\"";
            if (p->bytesIn > p->bytesOut && p->bytesIn) body += L"  \x00B7  " + FormatSize(p->bytesIn) + L" \x2192 " + FormatSize(p->bytesOut);
            if (p->failed) body += L"  \x00B7  " + std::to_wstring(p->failed) + L" couldn't be read";
            ShowToast(L"Images ready", body, p->outDir, false);
        }
        if (p->failed && (ok == 0 || p->failed == 1))
            NoticeDialog(g_hwnd, ok == 0 ? L"Couldn't make the images" : L"One image was skipped", p->lastError, true);
        for (auto& tb : g_tabs) for (auto& pn : tb.pane) if (_wcsicmp(pn.path.c_str(), p->outDir.c_str()) == 0 || _wcsicmp(PathParent(p->outDir).c_str(), pn.path.c_str()) == 0) Load(pn, true);
    }
    delete p;
    Redraw();
}

static void MakeZip() {
    Pane& t = T();
    if (!PlainFolder(t)) { SetStatus(L"Open the folder that holds the files, then make the zip there"); return; }
    auto paths = SelectionOrFocus(t);
    if (paths.empty()) { SetStatus(L"Select the files and folders to put in the zip"); return; }
    std::wstring base = PathLeaf(t.path);
    if (paths.size() == 1) {
        base = PathLeaf(paths[0]);
        size_t dot = base.find_last_of(L'.');
        if (!IsDirectory(paths[0]) && dot != std::wstring::npos && dot > 0) base = base.substr(0, dot);
    }
    if (base.size() == 3 && base[1] == L':') base = L"Archive";
    while (!base.empty() && (base.back() == L'\\' || base.back() == L':')) base.pop_back();
    std::wstring name = UniqueName(t.path, base, L".zip");
    std::wstring what = paths.size() == 1 ? L"\"" + PathLeaf(paths[0]) + L"\"" : WithCommas(paths.size()) + L" items";
    if (!TextDialog(g_hwnd, L"Add to zip", L"Puts " + what + L" in a new zip in " + PaneTitle(t) + L".", name, L"Make zip")) return;
    while (!name.empty() && name.back() == L' ') name.pop_back();
    if (name.empty()) return;
    if (name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) { SetStatus(L"A file name can't contain \\ / : * ? \" < > |"); return; }
    if (name.size() < 4 || _wcsicmp(name.c_str() + name.size() - 4, L".zip") != 0) name += L".zip";
    std::wstring zip = PathJoin(t.path, name);
    for (auto& p : paths)
        if (_wcsicmp(p.c_str(), zip.c_str()) == 0) { SetStatus(L"The zip can't contain itself: pick another name"); return; }
    if (GetFileAttributesW(zip.c_str()) != INVALID_FILE_ATTRIBUTES &&
        !ConfirmDialog(g_hwnd, L"\"" + name + L"\" already exists", L"Strata will make a new zip next to it with a number added, and leave the old one as it is.",
                       L"Make zip", false, DlgSpec::Question))
        return;
    QueueAddZip(paths, zip);
    g_queueOpen = true;
    g_queueOpenedAt = GetTickCount();
    g_queueTouched = false;
    Redraw();
}

static void ExtractAll(bool toOtherPane) {
    Pane& t = T();
    if (!ArchiveOf(t.path).empty()) { SetStatus(L"Go back out of the archive, then use Extract all on the archive file"); return; }
    std::wstring dest;
    if (toOtherPane) {
        Pane& o = OtherPane();
        if (!DualMode() || !PlainFolder(o)) { SetStatus(L"Open a folder in the other pane first"); return; }
        dest = o.path;
    }
    std::vector<std::wstring> arcs;
    for (auto& p : SelectionOrFocus(t)) if (!IsDirectory(p) && IsArchiveFile(p)) arcs.push_back(p);
    if (arcs.empty()) { SetStatus(L"Select a .zip, .7z, .rar or .tar file to extract"); return; }
    for (auto& a : arcs) QueueAddExtract(a, dest.empty() ? PathParent(a) : dest);
    g_queueOpen = true;
    g_queueOpenedAt = GetTickCount();
    g_queueTouched = false;
    Redraw();
}

// ---- Duplicates (Ctrl+Shift+U): every set of identical files under this folder
static void StartDupes(Pane& t) {
    if (t.path.empty() || !ArchiveOf(t.path).empty() || !t.tagFilter.empty()) {
        SetStatus(L"Open a folder or drive first: Find duplicates looks through it and its subfolders");
        return;
    }
    KillTimer(g_hwnd, TIMER_SEARCH);
    t.gen = g_nextGen++;
    t.searchActive = t.searchRunning = true;
    t.searchEverything = t.searchCapped = t.searchIndex = false;
    t.searchQuery.clear();
    t.changedLabel.clear();
    t.dupes = true;
    t.dupesPhase.clear();
    t.dupesHashed = t.dupesHashTotal = t.dupesWasted = 0;
    t.dupesGroups = 0;
    t.searchTotal = 0;
    t.searchScanned = 0;
    t.filter.SetText(L"");
    t.items.clear();
    t.types.clear();
    t.view.clear();
    t.sel.clear();
    t.focus = t.anchor = -1;
    t.scroll = t.scrollTarget = 0;
    t.error = 0;
    t.loading = false;
    t.loaded = true;
    if (t.viewMode == ViewSpace) t.viewMode = ViewList;
    DupesAsync(g_hwnd, t.id, t.gen, t.path);
    WatchActive();
    Redraw();
}

static void OnDupes(DupesBatch* b) {
    for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) {
        if (t.id != b->tab || t.gen != b->gen || !t.dupes || !t.searchActive) continue;
        t.dupesPhase = b->phase;
        t.searchScanned = b->scanned;
        t.dupesHashed = b->hashedBytes;
        t.dupesHashTotal = b->hashTotal;
        if (b->done) {
            t.items = std::move(b->items);
            t.types = std::move(b->typeNames);
            t.sel.assign(t.items.size(), 0);
            t.searchRunning = false;
            t.searchCapped = b->capped;
            t.dupesGroups = b->groups;
            t.dupesWasted = b->wasted;
            BuildView(t);
            if (t.focus < 0 && !t.view.empty()) t.focus = 0;
            ClampScroll(t);
            if (&t == &T() && !t.items.empty())
                SetStatus(L"Found " + WithCommas(b->groups) + (b->groups == 1 ? L" set" : L" sets") + L" of duplicates   ·   " +
                          FormatSize(b->wasted) + L" could be freed");
        }
        break;
    }
    delete b;
    Redraw();
}

// After deletes: sets that are down to one file are no longer duplicates
static void DupesPrune(Pane& t) {
    std::map<uint32_t, std::vector<int>> sets;
    for (int i = 0; i < (int)t.items.size(); ++i) sets[t.items[i].group].push_back(i);
    std::vector<Item> keep;
    uint64_t wasted = 0;
    size_t groups = 0;
    for (auto& s : sets) {
        if (s.second.size() < 2) continue;
        ++groups;
        wasted += t.items[s.second[0]].size * (s.second.size() - 1);
        for (int i : s.second) keep.push_back(std::move(t.items[i]));
    }
    t.items = std::move(keep);
    t.dupesGroups = groups;
    t.dupesWasted = wasted;
}

// Select every copy but one in each set (the newest or the oldest stays)
static void SelectExtraCopies(bool keepNewest) {
    Pane& t = T();
    if (!t.dupes || t.searchRunning) { SetStatus(L"Find duplicates first (Ctrl+Shift+U)"); return; }
    std::map<uint32_t, int> keep;
    for (int v : t.view) {
        auto k = keep.find(t.items[v].group);
        if (k == keep.end()) { keep[t.items[v].group] = v; continue; }
        int c = CompareFileTime(&t.items[v].modified, &t.items[k->second].modified);
        if (keepNewest ? c > 0 : c < 0) k->second = v;
    }
    std::fill(t.sel.begin(), t.sel.end(), 0);
    size_t n = 0;
    uint64_t bytes = 0;
    for (int v : t.view)
        if (keep[t.items[v].group] != v) { t.sel[v] = 1; ++n; bytes += t.items[v].size; }
    SetStatus(n ? L"Selected " + WithCommas(n) + L" extra " + (n == 1 ? L"copy" : L"copies") + L" (" + FormatSize(bytes) +
                  L")   ·   Delete sends them to the Recycle Bin"
                : L"No extra copies to select");
}

// ---- Terminal (Ctrl+`) and the user's own actions (Ctrl+Alt+1…9)
static std::wstring ActionFolder(const Pane& t) {
    if (PlainFolder(t)) return t.path;
    if (t.focus >= 0 && t.focus < (int)t.view.size()) {
        const Item& it = t.items[t.view[t.focus]];
        if (!it.path.empty()) return it.isDir() && t.archive.empty() ? it.path : PathParent(it.path);
    }
    return t.archive.empty() && ArchiveOf(t.path).empty() ? t.path : L"";
}

static void TerminalHere(bool admin) {
    std::wstring folder = ActionFolder(T());
    if (folder.empty()) { SetStatus(L"Open a folder first, then the terminal starts there"); return; }
    OpenTerminalHere(g_hwnd, folder, admin);
}

static void RunAction(int i) {
    if (i < 0 || i >= (int)g_config.actions.size()) { SetStatus(L"No action " + std::to_wstring(i + 1) + L" yet: add one in Settings \x25B8 Actions"); return; }
    Pane& t = T();
    std::wstring folder = ActionFolder(t);
    std::vector<std::wstring> paths;
    if (t.archive.empty() && ArchiveOf(t.path).empty()) paths = SelectionOrFocus(t);
    if (DriveView(t)) paths.clear();
    if (folder.empty() && paths.empty()) { SetStatus(L"Open a folder or select something first"); return; }
    std::wstring err;
    const CustomAction& a = g_config.actions[i];
    if (RunCustomAction(g_hwnd, a, folder, paths, &err)) SetStatus(L"Started " + a.name);
    else SetStatus(L"Couldn't start " + a.name + (err.empty() ? L"" : L": " + err));
}

// The Tools menu on the command bar
static void ToolsMenu(POINT pt) {
    Pane& t = T();
    Tab& tb = TB();
    bool dupes = t.dupes && t.searchActive && !t.searchRunning;
    bool anyArchive = false;
    for (auto& p : SelectionOrFocus(t)) anyArchive |= !IsDirectory(p) && IsArchiveFile(p);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (tb.compare ? MF_CHECKED : 0) | (DualMode() || tb.compare ? 0 : MF_GRAYED), 1,
                PaneCount() > 2 ? L"Compare the first two panes\tCtrl+Shift+D" : L"Compare the two panes\tCtrl+Shift+D");
    AppendMenuW(m, MF_STRING | (tb.compare ? 0 : MF_GRAYED), 2, L"Copy new and newer to the other side");
    AppendMenuW(m, MF_STRING | (tb.compare ? 0 : MF_GRAYED), 3, L"Select differences");
    AppendMenuW(m, MF_STRING | (g_config.compareOnlyDiffs ? MF_CHECKED : 0), 4, L"Show only differences");
    AppendMenuW(m, MF_STRING | (g_config.compareContents ? MF_CHECKED : 0), 5, L"Compare contents too (slower)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (t.path.empty() || !ArchiveOf(t.path).empty() || !t.tagFilter.empty() ? MF_GRAYED : 0), 10,
                (L"Find duplicates in " + (t.path.empty() ? std::wstring(L"this folder") : t.path.size() == 3 ? t.path : PathLeaf(t.path)) +
                 L"\tCtrl+Shift+U").c_str());
    AppendMenuW(m, MF_STRING | (dupes ? 0 : MF_GRAYED), 11, L"Select extra copies (keep the newest)");
    AppendMenuW(m, MF_STRING | (dupes ? 0 : MF_GRAYED), 12, L"Select extra copies (keep the oldest)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (PlainFolder(t) && SelectedCount(t) + (t.focus >= 0 ? 1 : 0) > 0 ? 0 : MF_GRAYED), 20, L"Add to zip\tCtrl+Shift+A");
    AppendMenuW(m, MF_STRING | (anyArchive && ArchiveOf(t.path).empty() ? 0 : MF_GRAYED), 21, L"Extract all\tCtrl+Shift+X");
    if (DualMode()) AppendMenuW(m, MF_STRING | (anyArchive && ArchiveOf(t.path).empty() && PlainFolder(OtherPane()) ? 0 : MF_GRAYED), 22, L"Extract to other pane");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    bool folder = !ActionFolder(t).empty();
    AppendMenuW(m, MF_STRING | (folder ? 0 : MF_GRAYED), 30, L"Open terminal here\tCtrl+`");
    AppendMenuW(m, MF_STRING | (folder ? 0 : MF_GRAYED), 31, L"Open terminal here as administrator");
    for (int i = 0; i < (int)g_config.actions.size() && i < 50; ++i) {
        if (i == 0) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        std::wstring label = g_config.actions[i].name.empty() ? L"Action " + std::to_wstring(i + 1) : g_config.actions[i].name;
        if (i < 9) label += L"\tCtrl+Alt+" + std::to_wstring(i + 1);
        AppendMenuW(m, MF_STRING, 100 + i, label.c_str());
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 40, g_config.actions.empty() ? L"Add your own actions\x2026" : L"Edit actions\x2026");
    MenuIcon(m, 1, 0xE8AB);
    MenuIcon(m, 2, 0xE8C8);
    MenuIcon(m, 10, 0xE721);
    MenuIcon(m, 20, 0xF012);
    MenuIcon(m, 21, 0xE8B7);
    MenuIcon(m, 30, 0xE756);
    MenuIcon(m, 31, 0xE7EF);
    MenuIcon(m, 40, 0xE713);
    UINT c = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    switch (c) {
        case 1: ToggleCompare(); break;
        case 2: CopyDifferences(); break;
        case 3: SelectDifferences(); break;
        case 4: SetCompareOption(false, !g_config.compareOnlyDiffs); break;
        case 5: SetCompareOption(true, !g_config.compareContents); break;
        case 10: StartDupes(t); break;
        case 11: SelectExtraCopies(true); break;
        case 12: SelectExtraCopies(false); break;
        case 20: MakeZip(); break;
        case 21: ExtractAll(false); break;
        case 22: ExtractAll(true); break;
        case 30: TerminalHere(false); break;
        case 31: TerminalHere(true); break;
        case 40: OpenSettings(PageTools); break;
        default: if (c >= 100 && c < 150) RunAction((int)c - 100); break;
    }
    Redraw();
}

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
enum ItemCmd { IC_OpenLocation = 20, IC_OtherPane = 21, IC_CalcSize = 22, IC_SaveSearch = 23, IC_CopyToOther = 24, IC_MoveToOther = 25,
               IC_Extract = 26, IC_TagNone = 40, IC_TagFirst = 41, IC_OpenTab = 1, IC_Pin, IC_CopyPath, IC_Terminal, IC_NewFolder, IC_NewText, IC_Paste, IC_Refresh, IC_Props,
               IC_SelectAll, IC_OpenWith, IC_Space = 27, IC_Changed = 28, IC_FocusMenu = 29, IC_TerminalAdmin = 30, IC_Zip = 31,
               IC_ExtractOther = 32, IC_Dupes = 33, IC_Compare = 34, IC_CopyDiffs = 35, IC_CopyToSlot = 200, IC_MoveToSlot = 210,
               IC_Open = 180, IC_Cut, IC_Copy, IC_Rename, IC_Delete, IC_ItemProps,
               IC_NewWindow = 36, IC_SearchInside = 37, IC_ImgEmail = 60, IC_Img1920, IC_Img2560, IC_ImgHalf, IC_ImgJpg, IC_ImgPng, IC_ImgCustom,
               IC_ActionFirst = 300 };
}  // namespace

// Menu building blocks for the right-click menus
static void MenuAdd(HMENU m, UINT cmd, const std::wstring& label, wchar_t glyph, bool enabled = true, bool checked = false) {
    AppendMenuW(m, MF_STRING | (enabled ? 0 : MF_GRAYED) | (checked ? MF_CHECKED : 0), cmd, label.c_str());
    if (glyph) MenuIcon(m, cmd, glyph);
}

// Adds a group of related entries as a submenu, or the entry itself when the group has only one (none: nothing).
// `flatten` false keeps even a one-entry group as a submenu (e.g. Tag, whose one entry would read oddly alone).
static void MenuGroup(HMENU parent, HMENU sub, const wchar_t* label, wchar_t glyph, bool flatten = true) {
    int real = 0;
    for (int i = 0, n = GetMenuItemCount(sub); i < n; ++i)
        if (!(GetMenuState(sub, i, MF_BYPOSITION) & MF_SEPARATOR)) ++real;
    if (real == 0) { DestroyMenu(sub); return; }
    if (real == 1 && flatten) {
        for (int i = 0, n = GetMenuItemCount(sub); i < n; ++i) {
            if (GetMenuState(sub, i, MF_BYPOSITION) & MF_SEPARATOR) continue;
            wchar_t buf[512] = {};
            MENUITEMINFOW mi{sizeof(mi)};
            mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING | MIIM_DATA | MIIM_SUBMENU;
            mi.dwTypeData = buf;
            mi.cch = 511;
            if (GetMenuItemInfoW(sub, i, TRUE, &mi)) {
                RemoveMenu(sub, i, MF_BYPOSITION);
                mi.cch = (UINT)wcslen(buf);
                InsertMenuItemW(parent, (UINT)GetMenuItemCount(parent), TRUE, &mi);
            }
            break;
        }
        DestroyMenu(sub);
        return;
    }
    AppendMenuW(parent, MF_POPUP, (UINT_PTR)sub, label);
    MENUITEMINFOW mi{sizeof(mi)};
    mi.fMask = MIIM_DATA;
    mi.dwItemData = glyph;
    SetMenuItemInfoW(parent, (UINT)GetMenuItemCount(parent) - 1, TRUE, &mi);
}

static void ListContextMenu(POINT screenPt, bool onItem) {
    Pane& t = T();
    std::vector<std::wstring> paths = onItem ? SelectedPaths(t) : std::vector<std::wstring>{};
    bool openLocation = false;
    if (onItem && !paths.empty() && t.searchActive) {
        // Search results can come from many folders; the Windows menu works on items that share a folder
        std::wstring parent = PathParent(paths[0]);
        if (t.focus >= 0 && t.focus < (int)t.view.size()) parent = PathParent(t.items[t.view[t.focus]].path);
        std::vector<std::wstring> same;
        for (auto& p : paths) if (_wcsicmp(PathParent(p).c_str(), parent.c_str()) == 0) same.push_back(p);
        if (same.size() != paths.size()) SetStatus(L"The menu applies to the selected items in " + PathLeaf(parent));
        paths = same;
        openLocation = true;
    }
    if (onItem && !paths.empty()) {
        bool singleDir = false;
        bool inArchive = !ArchiveOf(t.path).empty();
        bool plain = !inArchive && !DriveView(t);
        if (paths.size() == 1 && t.focus >= 0 && t.focus < (int)t.view.size()) singleDir = t.items[t.view[t.focus]].isDir();
        auto X = [](int id) { return kMenuExtraBase + (UINT)id; };
        HMENU m = CreatePopupMenu();
        // the everyday four, as a row of buttons
        AppendMenuW(m, MF_STRING | (plain ? 0 : MF_GRAYED), X(IC_Cut), L"Cu&t");
        AppendMenuW(m, MF_STRING | (DriveView(t) ? MF_GRAYED : 0), X(IC_Copy), L"&Copy");
        AppendMenuW(m, MF_STRING | (plain ? 0 : MF_GRAYED), X(IC_Rename), L"Rena&me");
        AppendMenuW(m, MF_STRING | (plain ? 0 : MF_GRAYED), X(IC_Delete), L"&Delete");
        MenuTile(m, X(IC_Cut), 0xE8C6);
        MenuTile(m, X(IC_Copy), 0xE8C8);
        MenuTile(m, X(IC_Rename), 0xE8AC);
        MenuTile(m, X(IC_Delete), 0xE74D);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        MenuAdd(m, X(IC_Open), L"&Open\tEnter", 0xE8E5);
        SetMenuDefaultItem(m, X(IC_Open), FALSE);
        if (openLocation) MenuAdd(m, X(IC_OpenLocation), L"Open file &location", 0xE838);   // search results
        if (singleDir) {
            MenuAdd(m, X(IC_OpenTab), L"Open in new ta&b\tCtrl+Enter", 0xE8A7);
            MenuAdd(m, X(IC_NewWindow), L"Open in new &window", 0xE737);
            if (DualMode()) MenuAdd(m, X(IC_OtherPane), L"Open in other pane", 0xE8A0);
        }
        AppendMenuW(m, MF_STRING, kMenuSlotOpenWith, L"Open with");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        MenuAdd(m, X(IC_CopyPath), paths.size() > 1 ? L"Copy &paths\tCtrl+Shift+C" : L"Copy &path\tCtrl+Shift+C", 0xE71B);
        if (singleDir && !inArchive) MenuAdd(m, X(IC_Pin), IsPinned(paths[0]) ? L"Unpin from sidebar" : L"P&in to sidebar", 0xE718);
        if (!inArchive) {
            HMENU tagMenu = CreatePopupMenu();
            std::wstring cur = TagOf(paths[0]);
            for (int i = 0; i < (int)g_config.tags.size(); ++i)
                AppendMenuW(tagMenu, MF_STRING | (cur == g_config.tags[i].id ? MF_CHECKED : 0), X(IC_TagFirst + i), g_config.tags[i].name.c_str());
            AppendMenuW(tagMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(tagMenu, MF_STRING | (cur.empty() ? MF_GRAYED : 0), X(IC_TagNone), L"No tag");
            MenuGroup(m, tagMenu, L"T&ag", 0xE8EC, false);
        }
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        // Strata's tools, a submenu each (a group with one entry shows that entry instead)
        HMENU sendMenu = CreatePopupMenu();
        if (PaneCount() >= 3) {
            // three or four panes: name each one it can go to
            int next = NeighborSlot(1);
            for (int pass = 0; pass < 2; ++pass)
                for (int sl : VisibleSlots()) {
                    const Pane& o = TB().pane[sl];
                    if (sl == TB().active || o.path.empty() || o.searchActive || !o.tagFilter.empty()) continue;
                    if (pass == 1 && inArchive) continue;
                    std::wstring label = (pass == 0 ? L"Copy to the " : L"Move to the ") + PanePlace(sl) + L" pane (" + PaneTitle(o) + L")";
                    if (sl == next) label += pass == 0 ? L"\tF5" : L"\tF6";
                    MenuAdd(sendMenu, X((pass == 0 ? IC_CopyToSlot : IC_MoveToSlot) + sl), label, 0);
                }
        } else if (DualMode() && !OtherPane().path.empty() && !OtherPane().searchActive && OtherPane().tagFilter.empty()) {
            MenuAdd(sendMenu, X(IC_CopyToOther), L"Copy to other pane\tF5", 0xE8C8);
            if (!inArchive) MenuAdd(sendMenu, X(IC_MoveToOther), L"Move to other pane\tF6", 0xE8DE);
        }
        if (TB().compare && t.comparing) MenuAdd(sendMenu, X(IC_CopyDiffs), L"Copy new and newer to the other side", 0xE8AB);
        MenuGroup(m, sendMenu, L"Copy or move to pane", 0xE8C8);
        HMENU zipMenu = CreatePopupMenu();
        bool anyArchive = false;
        for (auto& p : paths) anyArchive |= !IsDirectory(p) && IsArchiveFile(p);
        if (anyArchive && !inArchive) {
            MenuAdd(zipMenu, X(IC_Extract), L"Extract all\tCtrl+Shift+X", 0xE8B7);
            if (DualMode() && PlainFolder(OtherPane())) MenuAdd(zipMenu, X(IC_ExtractOther), L"Extract to other pane", 0xE8B7);
        }
        if (!inArchive && PlainFolder(t)) MenuAdd(zipMenu, X(IC_Zip), L"Add to &zip\tCtrl+Shift+A", 0xF012);
        MenuGroup(m, zipMenu, L"&Zip", 0xF012);
        int imgCount = 0;
        if (!inArchive) for (auto& p : paths) imgCount += !IsDirectory(p) && IsImageFile(p);
        if (imgCount) {
            HMENU img = CreatePopupMenu();
            MenuAdd(img, X(IC_ImgEmail), L"Shrink for email (1280 px JPG)", 0xE715);
            MenuAdd(img, X(IC_Img1920), L"Resize to 1920 px", 0xE740);
            MenuAdd(img, X(IC_Img2560), L"Resize to 2560 px", 0xE740);
            MenuAdd(img, X(IC_ImgHalf), L"Half size", 0xE740);
            AppendMenuW(img, MF_SEPARATOR, 0, nullptr);
            MenuAdd(img, X(IC_ImgJpg), L"Convert to JPG (HEIC, PNG, WebP\x2026)", 0xE8AB);
            MenuAdd(img, X(IC_ImgPng), L"Convert to PNG", 0xE8AB);
            AppendMenuW(img, MF_SEPARATOR, 0, nullptr);
            MenuAdd(img, X(IC_ImgCustom), L"Custom size\x2026", 0xE70F);
            std::wstring imgLabel = imgCount == 1 ? L"&Image" : L"&Images (" + std::to_wstring(imgCount) + L")";
            MenuGroup(m, img, imgLabel.c_str(), 0xEB9F, false);
        }
        HMENU analyze = CreatePopupMenu();
        if (singleDir && !inArchive) {
            if (SizesAllowed(paths[0])) MenuAdd(analyze, X(IC_CalcSize), L"Calculate size", 0xE9F9);
            if (SizesAllowed(paths[0])) MenuAdd(analyze, X(IC_Space), L"Show what's using space", 0xEB05);
            MenuAdd(analyze, X(IC_Changed), L"What changed inside\x2026", 0xE81C);
            MenuAdd(analyze, X(IC_Dupes), L"Find duplicates inside", 0xE721);
            MenuAdd(analyze, X(IC_SearchInside), L"Search inside files here\x2026", 0xE8A1);
        }
        MenuGroup(m, analyze, L"A&nalyze", 0xEB05);
        HMENU term = CreatePopupMenu();
        if (singleDir && !inArchive) {
            MenuAdd(term, X(IC_Terminal), L"Open terminal here\tCtrl+`", 0xE756);
            MenuAdd(term, X(IC_TerminalAdmin), L"Open terminal here as administrator", 0xE7EF);
        }
        if (plain && !g_config.actions.empty()) {
            if (GetMenuItemCount(term)) AppendMenuW(term, MF_SEPARATOR, 0, nullptr);
            for (int i = 0; i < (int)g_config.actions.size() && i < 50; ++i)
                MenuAdd(term, X(IC_ActionFirst + i), (g_config.actions[i].name.empty() ? L"Action " + std::to_wstring(i + 1) : g_config.actions[i].name) +
                                                        (i < 9 ? L"\tCtrl+Alt+" + std::to_wstring(i + 1) : L""), 0xE768);
        }
        MenuGroup(m, term, singleDir && !inArchive ? (!plain || g_config.actions.empty() ? L"T&erminal" : L"T&erminal and actions") : L"Your actions", 0xE756);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, kMenuSlotMore, L"More options");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        MenuAdd(m, X(IC_ItemProps), L"Propertie&s\tAlt+Enter", 0xE946, !inArchive);
        int result = ShowItemContextMenu(g_hwnd, screenPt, t.path, paths, m, [&](const std::wstring& verb) {
            if (verb == L"rename") { BeginRename(); return true; }
            if ((verb == L"open" || verb == L"explore" || verb == L"opennewwindow" || verb == L"opennewprocess") && paths.size() == 1 &&
                IsDirectory(paths[0])) {
                if (verb == L"open" || verb == L"explore") Navigate(T(), paths[0]);
                else OpenFolderInNewTab(paths[0], true);
                return true;
            }
            if (verb == L"pintohome") { TogglePin(paths[0]); return true; }
            if (verb == L"delete") { DoDelete(GetKeyState(VK_SHIFT) < 0); return true; }   // goes through Strata so it can be undone
            return false;
        });
        switch (result) {
            case IC_Open: OpenSelection(T(), false); break;
            case IC_Cut: DoCopyCut(true); break;
            case IC_Copy: DoCopyCut(false); break;
            case IC_Rename: BeginRename(); break;
            case IC_Delete: DoDelete(GetKeyState(VK_SHIFT) < 0); break;
            case IC_ItemProps: ShowProperties(g_hwnd, paths); break;
            case IC_OpenLocation: Navigate(T(), PathParent(paths[0]), true, PathLeaf(paths[0])); break;
            case IC_OpenTab: OpenFolderInNewTab(paths[0], true); break;
            case IC_NewWindow: OpenNewWindow(paths[0], L"", 0, false, nullptr); break;
            case IC_Pin: TogglePin(paths[0]); break;
            case IC_Terminal: OpenTerminalHere(g_hwnd, paths[0], false); break;
            case IC_CopyPath: CopyPathsToClipboard(paths); break;
            case IC_OtherPane: Navigate(OtherPane(), paths[0]); WatchActive(); break;
            case IC_CalcSize: SizesRequest({paths[0]}, true); SetStatus(L"Calculating the size of " + PathLeaf(paths[0]) + L"…"); break;
            case IC_Space: Navigate(T(), paths[0]); T().spaceSticky = true; T().viewMode = ViewSpace; break;
            case IC_Changed: Navigate(T(), paths[0]); ChangedMenu(screenPt); break;
            case IC_CopyToOther: TransferToOtherPane(JobKind::Copy); break;
            case IC_MoveToOther: TransferToOtherPane(JobKind::Move); break;
            case IC_Extract: ExtractAll(false); break;
            case IC_ExtractOther: ExtractAll(true); break;
            case IC_Zip: MakeZip(); break;
            case IC_SearchInside: Navigate(T(), paths[0]); SearchInsideFiles(); break;
            case IC_ImgEmail: case IC_Img1920: case IC_Img2560: case IC_ImgHalf: case IC_ImgJpg: case IC_ImgPng: case IC_ImgCustom:
                ResizeImages(result - IC_ImgEmail);
                break;
            case IC_CopyDiffs: CopyDifferences(); break;
            case IC_TerminalAdmin: OpenTerminalHere(g_hwnd, paths[0], true); break;
            case IC_Dupes: Navigate(T(), paths[0]); StartDupes(T()); break;
            default:
                if (result >= IC_ActionFirst && result < IC_ActionFirst + (int)g_config.actions.size()) { RunAction(result - IC_ActionFirst); break; }
                if (result >= IC_CopyToSlot && result < IC_CopyToSlot + kMaxPanes) { TransferToPane(JobKind::Copy, result - IC_CopyToSlot); break; }
                if (result >= IC_MoveToSlot && result < IC_MoveToSlot + kMaxPanes) { TransferToPane(JobKind::Move, result - IC_MoveToSlot); break; }
                if (result == IC_TagNone) { for (auto& p2 : paths) TagSet(p2, L""); }
                else if (result >= IC_TagFirst && result < IC_TagFirst + (int)g_config.tags.size()) {
                    for (auto& p2 : paths) TagSet(p2, g_config.tags[result - IC_TagFirst].id);
                    SetStatus(L"Tagged " + std::to_wstring(paths.size()) + (paths.size() == 1 ? L" item " : L" items ") + g_config.tags[result - IC_TagFirst].name);
                }
                break;
        }
        Redraw();
        return;
    }
    // background menu
    bool real = !t.path.empty() && ArchiveOf(t.path).empty() && t.tagFilter.empty();
    HMENU m = CreatePopupMenu();
    HMENU newMenu = CreatePopupMenu();
    AppendMenuW(newMenu, MF_STRING, IC_NewFolder, L"Folder\tCtrl+Shift+N");
    AppendMenuW(newMenu, MF_STRING, IC_NewText, L"Text document");
    MenuIcon(newMenu, IC_NewFolder, 0xE8F4);
    MenuIcon(newMenu, IC_NewText, 0xE8A5);
    AppendMenuW(m, MF_POPUP | (real ? 0 : MF_GRAYED), (UINT_PTR)newMenu, L"&New");
    {
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_DATA;
        mi.dwItemData = 0xE710;
        SetMenuItemInfoW(m, 0, TRUE, &mi);   // New ▸
    }
    MenuAdd(m, IC_Paste, L"&Paste\tCtrl+V", 0xE77F, real && ClipboardHasFiles());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    MenuAdd(m, IC_Refresh, L"&Refresh\tF5", 0xE72C);
    MenuAdd(m, IC_SelectAll, L"Select &all\tCtrl+A", 0xE8B3, !t.view.empty());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // Strata's tools, a submenu each (a group with one entry shows that entry instead)
    HMENU analyze = CreatePopupMenu();
    MenuAdd(analyze, IC_Changed, L"What changed here\x2026\tCtrl+Shift+H", 0xE81C, t.tagFilter.empty());
    MenuAdd(analyze, IC_Space, L"Show what's using space\tCtrl+Shift+S", 0xEB05, true, t.viewMode == ViewSpace);
    MenuAdd(analyze, IC_Dupes, L"Find duplicates here\tCtrl+Shift+U", 0xE721, real);
    if (real && SizesAllowed(t.path)) MenuAdd(analyze, IC_CalcSize, L"Recalculate folder sizes", 0xE9F9);
    MenuGroup(m, analyze, L"A&nalyze", 0xEB05);
    HMENU compare = CreatePopupMenu();
    if (DualMode()) MenuAdd(compare, IC_Compare, PaneCount() > 2 ? L"Compare the first two panes\tCtrl+Shift+D" : L"Compare the two panes\tCtrl+Shift+D",
                            0xE8AB, true, TB().compare);
    if (TB().compare && t.comparing) MenuAdd(compare, IC_CopyDiffs, L"Copy new and newer to the other side", 0xE8C8);
    MenuGroup(m, compare, L"&Compare", 0xE8AB);
    HMENU term = CreatePopupMenu();
    MenuAdd(term, IC_Terminal, L"Open terminal here\tCtrl+`", 0xE756, real);
    MenuAdd(term, IC_TerminalAdmin, L"Open terminal here as administrator", 0xE7EF, real);
    if (real && !g_config.actions.empty()) {
        AppendMenuW(term, MF_SEPARATOR, 0, nullptr);
        for (int i = 0; i < (int)g_config.actions.size() && i < 50; ++i)
            MenuAdd(term, IC_ActionFirst + i, (g_config.actions[i].name.empty() ? L"Action " + std::to_wstring(i + 1) : g_config.actions[i].name) +
                                                  (i < 9 ? L"\tCtrl+Alt+" + std::to_wstring(i + 1) : L""), 0xE768);
    }
    MenuGroup(m, term, real && !g_config.actions.empty() ? L"T&erminal and actions" : L"T&erminal", 0xE756);
    MenuAdd(m, IC_FocusMenu, L"&Focus filter\x2026\tCtrl+Shift+F", 0xE71C, true, !t.focusFilter.empty());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    MenuAdd(m, IC_CopyPath, L"Copy folder pa&th", 0xE71B, real);
    MenuAdd(m, IC_Pin, real && IsPinned(t.path) ? L"Unpin from sidebar" : L"P&in to sidebar", 0xE718, real);
    if (t.searchActive) MenuAdd(m, IC_SaveSearch, L"Save search to sidebar\x2026", 0xE734);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    MenuAdd(m, IC_Props, L"Pr&operties", 0xE946, real);
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, g_hwnd);
    DestroyMenu(m);
    switch (cmd) {
        case IC_NewFolder: NewFolder(); break;
        case IC_NewText: NewTextFile(); break;
        case IC_Paste: DoPaste(t.path); break;
        case IC_Refresh: Load(t, true); break;
        case IC_SelectAll: for (int v : t.view) t.sel[v] = 1; break;
        case IC_Terminal: OpenTerminalHere(g_hwnd, t.path, false); break;
        case IC_TerminalAdmin: OpenTerminalHere(g_hwnd, t.path, true); break;
        case IC_Compare: ToggleCompare(); break;
        case IC_CopyDiffs: CopyDifferences(); break;
        case IC_Dupes: StartDupes(t); break;
        case IC_CopyPath: CopyPathsToClipboard({t.path}); break;
        case IC_Pin: TogglePin(t.path); break;
        case IC_Props: ShowProperties(g_hwnd, {t.path}); break;
        case IC_SaveSearch: SaveCurrentSearch(); break;
        case IC_Changed: ChangedMenu(screenPt); break;
        case IC_Space: ToggleSpace(); break;
        case IC_FocusMenu: FocusFilterMenu(screenPt); break;
        default:
            if (cmd >= IC_ActionFirst && cmd < IC_ActionFirst + (UINT)g_config.actions.size()) RunAction((int)cmd - IC_ActionFirst);
            break;
        case IC_CalcSize: {
            std::vector<std::wstring> dirs;
            for (int v : t.view) if (t.items[v].isDir()) dirs.push_back(ItemPath(t, t.items[v]));
            SizesRequest(dirs, true);
            break;
        }
    }
    Redraw();
}

// ============================================================ focus + caret
static void SetFocusTo(Focus f) {
    if (g_focus == Focus::Rename && f != Focus::Rename) CommitRename(true);
    g_focus = f;
    bool caret = f != Focus::List;
    if (caret && !g_caretTimer) { SetTimer(g_hwnd, TIMER_CARET, GetCaretBlinkTime(), nullptr); g_caretTimer = true; }
    if (!caret && g_caretTimer) { KillTimer(g_hwnd, TIMER_CARET); g_caretTimer = false; }
    g_pathInput.caretOn = T().filter.caretOn = g_renameInput.caretOn = g_jump.input.caretOn = g_pal.input.caretOn = true;
    Redraw();
}

static void BeginPathEdit() {
    g_pathInput.SetText(T().path.empty() ? L"This PC" : T().path);
    g_pathInput.SelectAll();
    SetFocusTo(Focus::Path);
}

static void FocusSearch() {
    T().filter.SelectAll();
    SetFocusTo(Focus::Search);
}

// Puts content:"" in the search box with the caret between the quotes: type the words to look for inside files
static void SearchInsideFiles() {
    Pane& t = T();
    t.filter.SetText(L"content:\"\"");
    t.filter.caret = t.filter.anchor = 9;
    SetFocusTo(Focus::Search);
    SetStatus(L"Type words to find inside PDFs, Word, Excel, PowerPoint and text files");
    Redraw();
}

static void OnFilterChanged() {
    Pane& t = T();
    bool empty = t.filter.text.find_first_not_of(L' ') == std::wstring::npos;
    bool inside = !empty && !ParseQuery(t.filter.text).content.empty();
    if (t.path.empty() || t.searchActive || inside) {
        // This PC searches every drive; an active subfolder search follows the text too, and so does content:
        if (empty) EndSearch(t);
        else SetTimer(g_hwnd, TIMER_SEARCH, inside ? 600 : t.path.empty() ? 250 : 350, nullptr);
        Redraw();
        return;
    }
    BuildView(t);
    t.scroll = t.scrollTarget = 0;
    if (!t.view.empty() && !t.filter.text.empty()) { t.focus = 0; }
    Redraw();
}

// ============================================================ keyboard
static void MoveFocus(Pane& t, int to, bool shift, bool ctrl) {
    if (t.view.empty()) return;
    to = std::clamp(to, 0, (int)t.view.size() - 1);
    if (shift) {
        if (t.anchor < 0) t.anchor = t.focus < 0 ? to : t.focus;
        SelectRange(t, t.anchor, to, ctrl);
        t.focus = to;
    } else if (ctrl) {
        t.focus = to;
    } else {
        SelectOnly(t, to);
    }
    EnsureVisible(t, to);
    Redraw();
}

static void TypeAhead(wchar_t ch) {
    Pane& t = T();
    DWORD now = GetTickCount();
    if (now - g_typeTime > 900) g_typeBuf.clear();
    g_typeTime = now;
    if (ch == L' ' && g_typeBuf.empty()) return;   // Space is reserved for quick preview
    std::wstring prev = g_typeBuf;
    g_typeBuf += (wchar_t)towlower(ch);
    bool repeat = g_typeBuf.size() > 1 && g_typeBuf.find_first_not_of(g_typeBuf[0]) == std::wstring::npos;
    std::wstring needle = repeat ? g_typeBuf.substr(0, 1) : g_typeBuf;
    int n = (int)t.view.size();
    if (!n) return;
    int start = t.focus < 0 ? 0 : (repeat || g_typeBuf.size() == 1 ? t.focus + 1 : t.focus);
    for (int k = 0; k < n; ++k) {
        int v = (start + k) % n;
        std::wstring nm = ToLower(DisplayName(t.items[t.view[v]]));
        if (nm.compare(0, needle.size(), needle) == 0) { MoveFocus(t, v, false, false); return; }
    }
    if (!prev.empty() && !repeat) g_typeBuf = prev;   // no match: keep the old prefix
}

// ---- version stacks
static void StackSet(Pane& t, int item, bool open) {
    if (item < 0 || item >= (int)t.stackCount.size()) return;
    int head = item;
    if (t.stackCount[item] < 0)
        for (auto& kv : t.stackMembers)
            if (std::find(kv.second.begin(), kv.second.end(), item) != kv.second.end()) head = kv.first;
    if (head < 0 || head >= (int)t.stackCount.size() || t.stackCount[head] < 2) return;
    std::wstring key = t.stackKeys[head];
    bool isOpen = t.openStacks.count(key) != 0;
    if (open == isOpen) return;
    if (open) t.openStacks.insert(key); else t.openStacks.erase(key);
    t.stackAnimHead = open ? head : -1;
    t.stackAnimAt = open ? GetTickCount() : 0;
    BuildView(t);
    for (int v = 0; v < (int)t.view.size(); ++v) if (t.view[v] == head) { t.focus = v; if (!open) SelectOnly(t, v); }
    Redraw();
}

// ---- Space view
static void ToggleSpace() {
    Pane& t = T();
    bool on = t.viewMode != ViewSpace;
    t.spaceSticky = on;
    if (on) t.viewMode = ViewSpace;
    else ApplyFolderView(t);
    if (on && !DriveView(t)) {
        if (!t.path.empty() && !SizesAllowed(t.path)) SetStatus(L"Folder sizes are off for this drive (Settings → File operations)");
        std::vector<std::wstring> dirs;
        for (int v : t.view) if (t.items[v].isDir()) dirs.push_back(ItemPath(t, t.items[v]));
        SizesRequest(dirs, false);
    }
    t.scroll = t.scrollTarget = 0;
    t.shownAt = GetTickCount();
    BuildView(t);
    Redraw();
}

// ---- focus filter (Ctrl+Shift+F)
static void SetFocusFilter(Pane& t, const std::wstring& query, const std::wstring& label) {
    t.focusFilter = query;
    t.focusLabel = label;
    BuildView(t);
    t.scroll = t.scrollTarget = 0;
    if (t.focus < 0 && !t.view.empty()) t.focus = 0;
    if (!query.empty()) SetStatus(L"Showing " + std::to_wstring(t.view.size()) + L" matching items   ·   Esc or ✕ shows everything again");
    Redraw();
}

static POINT MenuPointBelowSearch() {
    POINT pt{(LONG)(g_rcSearchBox.left * g_scale), (LONG)(g_rcSearchBox.bottom * g_scale) + 4};
    ClientToScreen(g_hwnd, &pt);
    return pt;
}

static void FocusFilterMenu(POINT pt) {
    Pane& t = T();
    struct P { const wchar_t* label; const wchar_t* query; };
    static const P presets[] = {
        {L"Only PDFs", L"type:pdf"},
        {L"Only drawings (DWG, DXF, RVT…)", L"type:dwg,dxf,dwf,dwfx,rvt,rfa,skp,ifc,nwd,nwc"},
        {L"Only Office documents", L"type:doc,docx,xls,xlsx,xlsm,xlsb,csv,ppt,pptx"},
        {L"Only images", L"type:jpg,jpeg,png,gif,bmp,tif,tiff,webp,heic,raw,cr2,nef"},
        {L"Only videos", L"type:mp4,mov,avi,mkv,wmv,m4v,webm"},
        {L"Only archives", L"type:zip,7z,rar,tar,gz,iso"},
        {L"Only folders", L"folder:"},
        {L"Only files", L"file:"},
        {nullptr, nullptr},
        {L"Changed today", L"modified:today"},
        {L"Changed this week", L"modified:7d"},
        {L"Changed this month", L"modified:30d"},
        {L"Bigger than 100 MB", L"size:>100mb"},
    };
    HMENU m = CreatePopupMenu();
    int n = (int)std::size(presets);
    for (int i = 0; i < n; ++i) {
        if (!presets[i].label) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); continue; }
        AppendMenuW(m, MF_STRING | (t.focusFilter == presets[i].query ? MF_CHECKED : 0), 1 + i, presets[i].label);
    }
    // same kind as the selected file
    std::wstring ext;
    if (t.focus >= 0 && t.focus < (int)t.view.size() && !t.items[t.view[t.focus]].isDir()) {
        const std::wstring& nm = t.items[t.view[t.focus]].name;
        size_t dot = nm.find_last_of(L'.');
        if (dot != std::wstring::npos && dot + 1 < nm.size()) ext = ToLower(nm.substr(dot + 1));
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    if (!ext.empty()) AppendMenuW(m, MF_STRING, 100, (L"Only ." + ext + L" files, like the selection").c_str());
    HMENU tags = CreatePopupMenu();
    for (int i = 0; i < (int)g_config.tags.size(); ++i) AppendMenuW(tags, MF_STRING, 200 + i, g_config.tags[i].name.c_str());
    AppendMenuW(m, MF_POPUP | (g_config.tags.empty() ? MF_GRAYED : 0), (UINT_PTR)tags, L"Only tagged");
    AppendMenuW(m, MF_STRING, 101, L"Custom filter…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (t.focusFilter.empty() ? MF_GRAYED : 0), 102, L"Show everything\tEsc");
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    if (cmd >= 1 && cmd <= (UINT)n) SetFocusFilter(t, presets[cmd - 1].query, presets[cmd - 1].label);
    else if (cmd == 100) SetFocusFilter(t, L"type:" + ext, L"Only ." + ext);
    else if (cmd >= 200 && cmd < 200 + g_config.tags.size()) SetFocusFilter(t, L"tag:" + g_config.tags[cmd - 200].id, L"Tagged " + g_config.tags[cmd - 200].name);
    else if (cmd == 101) {
        std::wstring q = t.focusFilter;
        if (TextDialog(g_hwnd, L"Custom filter", L"Show only what matches, for example  type:pdf  modified:7d  size:>50mb  *plan*  folder:", q, L"Filter"))
            SetFocusFilter(t, q, q);
    } else if (cmd == 102) SetFocusFilter(t, L"", L"");
}

// ---- What changed (Ctrl+Shift+H): every file in this folder and below that changed since …
static std::wstring FriendlyTime(uint64_t unixSecs) {
    FILETIME ft;
    ULARGE_INTEGER u;
    u.QuadPart = unixSecs * 10000000ULL + 116444736000000000ULL;
    ft.dwLowDateTime = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    return FormatDate(ft);
}

static void ShowChangedSince(Pane& t, uint64_t unixSince, const std::wstring& label) {
    t.changedLabel = label;
    t.sortColumn = ColModified;
    t.sortDescending = true;
    t.filter.SetText(L"");
    StartSearch(t, L"file: since:" + std::to_wstring(unixSince));
    t.changedLabel = label;
    SetStatus(L"Files changed " + label + L"   ·   Esc goes back to the folder");
}

static void ChangedMenu(POINT pt) {
    Pane& t = T();
    uint64_t now = (uint64_t)time(nullptr), prev = 0;
    bool havePrev = !t.path.empty() && VisitPrevious(t.path, prev);
    HMENU m = CreatePopupMenu();
    std::wstring where = t.path.empty() ? L"on every drive" : L"in " + PaneTitle(t);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, (L"Files changed " + where).c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (havePrev ? 0 : MF_GRAYED), 1,
                havePrev ? (L"Since my last visit (" + FriendlyTime(prev) + L")").c_str() : L"Since my last visit (no earlier visit yet)");
    AppendMenuW(m, MF_STRING, 2, L"Today");
    AppendMenuW(m, MF_STRING, 3, L"Last 7 days");
    AppendMenuW(m, MF_STRING, 4, L"Last 30 days");
    AppendMenuW(m, MF_STRING, 5, L"Since a date…");
    UINT cmd = ThemedMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, g_hwnd);
    DestroyMenu(m);
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    auto midnight = [&] {
        SYSTEMTIME st = lt;
        st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
        FILETIME lf, uf;
        SystemTimeToFileTime(&st, &lf);
        LocalFileTimeToFileTime(&lf, &uf);
        ULARGE_INTEGER u{{uf.dwLowDateTime, uf.dwHighDateTime}};
        return (u.QuadPart - 116444736000000000ULL) / 10000000ULL;
    };
    switch (cmd) {
        case 1: ShowChangedSince(t, prev, L"since your last visit"); break;
        case 2: ShowChangedSince(t, midnight(), L"today"); break;
        case 3: ShowChangedSince(t, now - 7 * 86400, L"in the last 7 days"); break;
        case 4: ShowChangedSince(t, now - 30 * 86400, L"in the last 30 days"); break;
        case 5: {
            wchar_t buf[32];
            swprintf_s(buf, L"%04d-%02d-%02d", lt.wYear, lt.wMonth, lt.wDay > 1 ? lt.wDay - 1 : 1);
            std::wstring d = buf;
            if (!TextDialog(g_hwnd, L"Changed since", L"Show files changed since this date (YYYY-MM-DD):", d, L"Show")) break;
            int y = 0, mo = 0, da = 0;
            if (swscanf_s(d.c_str(), L"%d-%d-%d", &y, &mo, &da) != 3 || y < 1980 || mo < 1 || mo > 12 || da < 1 || da > 31) {
                NoticeDialog(g_hwnd, L"That date isn't valid", L"Use the form 2026-03-01.", true);
                break;
            }
            SYSTEMTIME st{};
            st.wYear = (WORD)y; st.wMonth = (WORD)mo; st.wDay = (WORD)da;
            FILETIME lf, uf;
            SystemTimeToFileTime(&st, &lf);
            LocalFileTimeToFileTime(&lf, &uf);
            ULARGE_INTEGER u{{uf.dwLowDateTime, uf.dwHighDateTime}};
            ShowChangedSince(t, (u.QuadPart - 116444736000000000ULL) / 10000000ULL, L"since " + d);
            break;
        }
    }
}

// ---- Jump to folder (Ctrl+G)
static void JumpRefresh() {
    std::vector<std::wstring> pins, extra;
    for (auto& p : g_config.pins) pins.push_back(p.path);
    for (auto& d : g_drives) extra.push_back(d.root);
    for (auto& r : g_config.recentFolders) extra.push_back(r);
    g_jump.hits = JumpQuery(g_jump.input.text, pins, extra, 9);
    g_jump.sel = 0;
    Redraw();
}
static void JumpOpen() {
    if (g_ql.open) QuickLookShow(false);
    g_jump.open = true;
    g_jump.openedAt = GetTickCount();
    g_jump.input.SetText(L"");
    JumpRefresh();
    SetFocusTo(Focus::Jump);
}
static void JumpClose() {
    if (!g_jump.open) return;
    g_jump.open = false;
    SetFocusTo(Focus::List);
}
static void JumpGo(int i, int mode) {   // mode 0: here, 1: new tab, 2: other pane
    std::wstring text = g_jump.input.text;
    if (i < 0 || i >= (int)g_jump.hits.size()) {
        JumpClose();
        if (!text.empty()) NavigateTyped(text);   // nothing matched: maybe it's a path
        return;
    }
    std::wstring path = g_jump.hits[i].path;
    JumpClose();
    if (mode == 1) OpenFolderInNewTab(path, true);
    else if (mode == 2) { EnsureSplit(); SetActivePane(NeighborSlot(1)); Navigate(T(), path); }
    else Navigate(T(), path);
}
static bool JumpKey(UINT vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int n = (int)g_jump.hits.size();
    switch (vk) {
        case VK_ESCAPE: JumpClose(); return true;
        case VK_RETURN: JumpGo(g_jump.sel, ctrl ? 1 : shift ? 2 : 0); return true;
        case VK_DOWN: if (n) g_jump.sel = (g_jump.sel + 1) % n; Redraw(); return true;
        case VK_UP: if (n) g_jump.sel = (g_jump.sel - 1 + n) % n; Redraw(); return true;
        case VK_TAB: if (n) g_jump.sel = (g_jump.sel + (shift ? n - 1 : 1)) % n; Redraw(); return true;
        default: break;
    }
    if (ctrl && vk == 'G') { JumpClose(); return true; }
    bool handled = false;
    bool changed = g_jump.input.OnKey(g_hwnd, vk, handled);
    if (changed) JumpRefresh();
    else Redraw();
    return true;
}

static bool GlobalShortcut(UINT vk, bool ctrl, bool shift, bool alt) {
    Pane& t = T();
    if (ctrl && !alt) {
        switch (vk) {
            case 'T': if (shift) ReopenClosedTab(); else NewTab(); return true;
            case 'W': if (shift && DualMode()) { SplitClose(TB().active); return true; } CloseTab(g_active); return true;
            case VK_F4: CloseTab(g_active); return true;
            case VK_TAB: ActivateTab((g_active + (shift ? -1 : 1) + (int)g_tabs.size()) % (int)g_tabs.size()); return true;
            case VK_PRIOR: ActivateTab((g_active - 1 + (int)g_tabs.size()) % (int)g_tabs.size()); return true;
            case VK_NEXT: ActivateTab((g_active + 1) % (int)g_tabs.size()); return true;
            case 'L': BeginPathEdit(); return true;
            case 'F': if (shift) { FocusFilterMenu(MenuPointBelowSearch()); return true; } FocusSearch(); return true;
            case 'K': if (shift) { SearchInsideFiles(); return true; } FocusSearch(); return true;
            case 'E': FocusSearch(); return true;
            case 'R': Load(t, true); return true;
            case 'H': if (shift) { ChangedMenu(MenuPointBelowSearch()); return true; }
                      g_config.showHidden = !g_config.showHidden; ConfigSave(); for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) BuildView(pn);
                      SetStatus(g_config.showHidden ? L"Showing hidden items" : L"Hiding hidden items"); return true;
            case 'Z': if (!shift) { Undo(); return true; } break;
            case 'G': if (shift) ToggleGrid(); else JumpOpen(); return true;
            case 'I': if (shift) { TogglePhotos(); return true; } break;   // Ctrl+Shift+I: photo view
            case 'S': if (shift) { ToggleSpace(); return true; } break;
            case 'P': if (shift) PaletteOpen(); else TogglePreview(); return true;   // Ctrl+Shift+P: command palette
            case 'B': g_config.showSidebar = !g_config.showSidebar; ConfigSave(); Redraw(); return true;
            case VK_OEM_5: if (shift) SplitActive(-1); else ToggleDual(); return true;   // Ctrl+backslash (Ctrl+Shift+\\ splits the pane)
            case VK_OEM_COMMA: OpenSettings(-1); return true;  // Ctrl+,
            case 'J': g_queueOpen = !g_queueOpen; g_queueTouched = true; Redraw(); return true;
            case 'D': if (shift) { ToggleCompare(); return true; } break;
            case 'U': if (shift) { StartDupes(t); return true; } break;
            case 'A': if (shift) { MakeZip(); return true; } break;
            case 'O': if (shift) { PaletteOpenTabs(); return true; } break;   // find a tab, in any Strata window
            case 'X': if (shift) { ExtractAll(false); return true; } break;
            case VK_OEM_3: TerminalHere(shift); return true;   // Ctrl+` (Ctrl+Shift+` as administrator)
            default: break;
        }
        if (vk >= '1' && vk <= '9') {
            int i = vk == '9' ? (int)g_tabs.size() - 1 : (int)(vk - '1');
            if (i < (int)g_tabs.size()) ActivateTab(i);
            return true;
        }
    }
    if (alt && !ctrl) {
        switch (vk) {
            case VK_LEFT: GoBack(t); return true;
            case VK_RIGHT: GoForward(t); return true;
            case VK_UP: GoUp(t); return true;
            case 'D': BeginPathEdit(); return true;
            default: break;
        }
    }
    if (vk == VK_BROWSER_BACK) { GoBack(t); return true; }
    if (vk == VK_BROWSER_FORWARD) { GoForward(t); return true; }
    if (vk == VK_F5 && !ctrl && !alt && (!DualMode() || g_focus != Focus::List)) { Load(t, true); return true; }
    return false;
}

static bool OnInputKey(UINT vk) {
    TextInput* in = g_focus == Focus::Search ? &T().filter : g_focus == Focus::Path ? &g_pathInput : &g_renameInput;
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (g_focus == Focus::Jump) return JumpKey(vk);
    if (g_focus == Focus::Palette) return PaletteKey(vk);
    if (vk == VK_ESCAPE) {
        if (g_focus == Focus::Search) {
            if (!T().filter.text.empty()) { T().filter.SetText(L""); OnFilterChanged(); }
            SetFocusTo(Focus::List);
        } else if (g_focus == Focus::Path) {
            SetFocusTo(Focus::List);
        } else {
            CommitRename(false);
        }
        return true;
    }
    if (vk == VK_RETURN) {
        if (g_focus == Focus::Path) { std::wstring s = g_pathInput.text; SetFocusTo(Focus::List); NavigateTyped(s); }
        else if (g_focus == Focus::Rename) CommitRename(true);
        else {
            Pane& t = T();
            bool hasText = t.filter.text.find_first_not_of(L' ') != std::wstring::npos;
            bool pending = KillTimer(g_hwnd, TIMER_SEARCH) != FALSE;
            if (hasText && !ctrl && (pending || (!t.searchActive && !t.path.empty()))) {
                StartSearch(t, t.filter.text);   // search now (in a folder: include subfolders)
                return true;
            }
            SetFocusTo(Focus::List);
            if (!t.view.empty()) { if (t.focus < 0) t.focus = 0; SelectOnly(t, t.focus); if (ctrl) OpenSelection(t, false); }
        }
        return true;
    }
    if (g_focus == Focus::Search && (vk == VK_DOWN || vk == VK_TAB)) {
        Pane& t = T();
        SetFocusTo(Focus::List);
        if (!t.view.empty()) MoveFocus(t, std::max(0, t.focus), false, false);
        return true;
    }
    if (g_focus == Focus::Rename && vk == VK_TAB) { CommitRename(true); return true; }
    bool handled = false;
    bool changed = in->OnKey(g_hwnd, vk, handled);
    if (changed && g_focus == Focus::Search) OnFilterChanged();
    if (handled) { Redraw(); return true; }
    return false;
}

static void OnKeyDown(UINT vk) {
    HoverPvHide();
    if (g_tour.open) { TourKey(vk); return; }
    if (g_tabTearing && vk == VK_ESCAPE) { g_tabTearing = false; TabGhostHide(); g_drag = Drag::None; ReleaseCapture(); Redraw(); return; }
    KillTimer(g_hwnd, TIMER_CLICKRENAME);
    g_clickRenameRow = -1;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
    if (g_focus != Focus::List) {
        if (OnInputKey(vk)) return;
        if (g_focus == Focus::Rename) return;   // keep keys inside the rename box
        GlobalShortcut(vk, ctrl, shift, alt);
        return;
    }
    if (g_ql.open) {
        switch (vk) {
            case VK_SPACE: case VK_ESCAPE: QuickLookShow(false); return;
            case VK_LEFT: case VK_UP: case VK_PRIOR: QuickLookStep(-1); return;
            case VK_RIGHT: case VK_DOWN: case VK_NEXT: QuickLookStep(1); return;
            case VK_HOME: QuickLookStep(-1000000); return;
            case VK_END: QuickLookStep(1000000); return;
            case VK_RETURN: QuickLookShow(false); OpenSelection(T(), ctrl); return;
            default:
                if (!ctrl && !alt) return;   // other keys stay with the preview
                QuickLookShow(false);
                break;
        }
    }
    if (GlobalShortcut(vk, ctrl, shift, alt)) return;
    Pane& t = T();
    if (t.viewMode == ViewPhotos && !t.view.empty() && (vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_PRIOR || vk == VK_NEXT)) {
        PhotoLayout(t);
        int cur = std::clamp(t.focus < 0 ? 0 : t.focus, 0, (int)t.view.size() - 1), to = cur;
        if (t.focus < 0) to = 0;
        else if (vk == VK_LEFT) to = cur - 1;
        else if (vk == VK_RIGHT) to = cur + 1;
        else {
            int r = t.photoRowOf[cur], col = cur - t.photoRows[r].first;
            float targetY = vk == VK_PRIOR ? t.photoRows[r].y - ListViewH(t) + t.tileH : vk == VK_NEXT ? t.photoRows[r].y + ListViewH(t) - t.tileH : 0;
            int dir = (vk == VK_UP || vk == VK_PRIOR) ? -1 : 1, nr = r;
            for (int k = r + dir; k >= 0 && k < (int)t.photoRows.size(); k += dir) {
                if (t.photoRows[k].header) continue;
                nr = k;
                if (vk == VK_UP || vk == VK_DOWN) break;
                if (dir < 0 ? t.photoRows[k].y <= targetY : t.photoRows[k].y >= targetY) break;
            }
            if (nr != r) to = t.photoRows[nr].first + std::min(col, t.photoRows[nr].count - 1);
            else if (dir > 0) to = (int)t.view.size() - 1;
            else to = 0;
        }
        MoveFocus(t, to, shift, ctrl);
        return;
    }
    bool grid = t.viewMode == ViewGrid;
    int step = grid ? std::max(1, t.gridCols) : 1;
    int page = std::max(1, (int)(ListViewH() / ItemRowH(t)) - 1) * step;
    int cur = t.focus < 0 ? -1 : t.focus;
    switch (vk) {
        case VK_DOWN: MoveFocus(t, cur < 0 ? 0 : std::min(cur + step, (int)t.view.size() - 1), shift, ctrl); return;
        case VK_UP: MoveFocus(t, cur < 0 ? 0 : (cur - step < 0 ? cur : cur - step), shift, ctrl); return;
        case VK_RIGHT:
            if (grid) MoveFocus(t, cur + 1, shift, ctrl);
            else if (cur >= 0 && t.viewMode == ViewList) StackSet(t, t.view[cur], true);   // expand versions
            return;
        case VK_LEFT:
            if (grid) MoveFocus(t, cur < 0 ? 0 : cur - 1, shift, ctrl);
            else if (cur >= 0 && t.viewMode == ViewList) StackSet(t, t.view[cur], false);  // collapse versions
            return;
        case VK_NEXT: MoveFocus(t, cur + page, shift, ctrl); return;
        case VK_PRIOR: MoveFocus(t, cur - page, shift, ctrl); return;
        case VK_TAB:
            // Tab / Shift+Tab move to the next / previous pane (split screen)
            if (DualMode() && !ctrl && !alt) { SetActivePane(NeighborSlot(shift ? -1 : 1)); }
            return;
        case VK_F5: TransferToOtherPane(JobKind::Copy); return;
        case VK_F6: TransferToOtherPane(JobKind::Move); return;
        case VK_HOME: MoveFocus(t, 0, shift, ctrl); return;
        case VK_END: MoveFocus(t, (int)t.view.size() - 1, shift, ctrl); return;
        case VK_SPACE:
            if (ctrl && t.focus >= 0) { t.sel[t.view[t.focus]] ^= 1; Redraw(); return; }
            if (g_typeBuf.empty() || GetTickCount() - g_typeTime > 900) QuickPreview();   // Space = quick preview
            return;
        case VK_RETURN: if (alt) ShowProperties(g_hwnd, SelectedPaths(t)); else OpenSelection(t, ctrl); return;
        case VK_BACK: GoUp(t); return;
        case VK_F2: BeginRename(); return;
        case VK_DELETE: DoDelete(shift); return;
        case VK_ESCAPE:
            if (!t.filter.text.empty()) { t.filter.SetText(L""); OnFilterChanged(); }
            else if (t.searchActive) { EndSearch(t); }   // leave search / "What changed" results
            else if (SelectedCount(t) > 1) { std::fill(t.sel.begin(), t.sel.end(), 0); Redraw(); }
            else if (!t.focusFilter.empty()) { SetFocusFilter(t, L"", L""); }
            else { std::fill(t.sel.begin(), t.sel.end(), 0); Redraw(); }
            return;
        case VK_APPS: {
            POINT pt{0, 0};
            if (t.focus >= 0 && !grid) {
                float y = g_rcList.top + (t.focus + 1) * RowH() - t.scroll;
                pt = {(LONG)((g_rcList.left + 60) * g_scale), (LONG)(y * g_scale)};
            } else {
                pt = {(LONG)((g_rcList.left + 60) * g_scale), (LONG)((g_rcList.top + 20) * g_scale)};
            }
            ClientToScreen(g_hwnd, &pt);
            ListContextMenu(pt, SelectedCount(t) > 0);
            return;
        }
        default: break;
    }
    if (ctrl && !alt) {
        switch (vk) {
            case 'A': for (int v : t.view) t.sel[v] = 1; Redraw(); return;
            case 'C': if (shift) CopyPathsToClipboard(SelectedPaths(t)); else DoCopyCut(false); return;
            case 'X': DoCopyCut(true); return;
            case 'V': DoPaste(t.path); return;
            case 'N':
                if (shift) NewFolder();
                else NewWindow();   // like File Explorer (or the start page, Settings > General)
                return;
            default: break;
        }
    }
    if (ctrl && alt && !shift && vk >= '1' && vk <= '9') { RunAction((int)(vk - '1')); return; }   // the user's own actions
    if (shift && vk == VK_F10) { OnKeyDown(VK_APPS); return; }
}

// ============================================================ mouse
static Pane& PaneAt(int i) { return TB().pane[i < 0 ? TB().active : i]; }

static void UpdateHover(float x, float y) {
    Zone z = HitZoneTop(x, y);
    int row = (z.kind == ZList && z.pane >= 0) ? ItemAt(PaneAt(z.pane), x, y) : -1;
    if (row != g_hpv.row || z.pane != g_hpv.pane) {
        HoverPvHide();
        if (row >= 0 && g_config.hoverPreview && g_drag == Drag::None) {
            g_hpv.row = row;
            g_hpv.pane = z.pane;
            SetTimer(g_hwnd, TIMER_HOVERPV, 900, nullptr);
        }
    }
    if (row >= 0 && !g_hpv.shown) { g_hpv.at.x = (LONG)x; g_hpv.at.y = (LONG)y; }   // (once shown, the card stays put)
    if (z.kind != g_hotKind || z.idx != g_hotIdx || row != g_hotRow || z.pane != g_hotPane) {
        g_hotKind = z.kind;
        g_hotIdx = z.idx;
        g_hotRow = row;
        g_hotPane = z.pane;
        Redraw();
    }
}

static void SetCursorFor(ZoneKind k) {
    LPCWSTR c = IDC_ARROW;
    if (k == ZSideSplitter || k == ZHeaderDiv || k == ZPaneSplitter || k == ZPreviewSplitter) c = IDC_SIZEWE;
    else if (k == ZPaneSplitterH) c = IDC_SIZENS;
    else if (k == ZSearch || (k == ZPathBox && g_focus == Focus::Path)) c = IDC_IBEAM;
    SetCursor(LoadCursorW(nullptr, c));
}

static void ApplyMarquee() {
    Pane& t = T();
    float y0 = std::min(g_marqueeA.y, g_marqueeB.y), y1 = std::max(g_marqueeA.y, g_marqueeB.y);
    t.sel = g_marqueeBase;
    if (t.sel.size() != t.items.size()) t.sel.assign(t.items.size(), 0);
    if (t.viewMode == ViewPhotos) {
        PhotoLayout(t);
        float x0 = std::min(g_marqueeA.x, g_marqueeB.x), x1 = std::max(g_marqueeA.x, g_marqueeB.x);
        int c0 = std::max(0, (int)std::floor((x0 - t.rcList.left - 8) / t.tileW)), c1 = (int)std::floor((x1 - t.rcList.left - 8) / t.tileW);
        for (auto& r : t.photoRows) {
            if (r.header || r.y + r.h < y0 || r.y > y1) continue;
            for (int c = c0; c <= c1 && c < r.count; ++c) { t.sel[t.view[r.first + c]] = 1; t.focus = r.first + c; }
        }
        return;
    }
    if (t.viewMode == ViewGrid) {
        float x0 = std::min(g_marqueeA.x, g_marqueeB.x), x1 = std::max(g_marqueeA.x, g_marqueeB.x);
        int r0 = (int)std::floor((y0 - 4) / t.tileH), r1 = (int)std::floor((y1 - 4) / t.tileH);
        int c0 = (int)std::floor((x0 - t.rcList.left - 8) / t.tileW), c1 = (int)std::floor((x1 - t.rcList.left - 8) / t.tileW);
        c0 = std::max(0, c0);
        c1 = std::min(t.gridCols - 1, c1);
        for (int r = std::max(0, r0); r <= r1; ++r)
            for (int c = c0; c <= c1; ++c) {
                int v = r * t.gridCols + c;
                if (v >= 0 && v < (int)t.view.size()) { t.sel[t.view[v]] = 1; t.focus = v; }
            }
        return;
    }
    float rh = RowH();
    int a = (int)std::floor(y0 / rh), b = (int)std::floor(y1 / rh);
    for (int v = std::max(0, a); v <= b && v < (int)t.view.size(); ++v) t.sel[t.view[v]] = 1;
    if (b >= 0 && b < (int)t.view.size()) t.focus = b;
}

static bool g_pressWasSelected = false;

static void OnLButtonDown(float x, float y, bool dbl) {
    HoverPvHide();
    KillTimer(g_hwnd, TIMER_CLICKRENAME);
    g_clickRenameRow = -1;
    g_pressCanRename = false;
    SetCapture(g_hwnd);
    g_drag = Drag::None;
    g_dragMoved = false;
    g_dragStartX = x;
    g_dragStartY = y;
    Zone z = HitZoneTop(x, y);
    g_pressKind = z.kind;
    // clicking in the other pane makes it the active one
    if (z.pane >= 0 && z.pane != TB().active) SetActivePane(z.pane);
    Pane& t = T();
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;

    // clicking anywhere outside an active text box ends editing
    if (g_focus == Focus::Rename && !In(g_rcRenameBox, x, y)) CommitRename(true);
    if (g_focus == Focus::Path && z.kind != ZPathBox && z.kind != ZCrumb && z.kind != ZCrumbArrow) SetFocusTo(Focus::List);
    if (g_focus == Focus::Search && z.kind != ZSearch && z.kind != ZSearchClear) SetFocusTo(Focus::List);
    if (g_jump.open && z.kind != ZJumpItem && !(z.kind == ZNone && g_overlayZoneStart != (size_t)-1)) { JumpClose(); return; }
    if (g_tour.open && z.kind != ZTourNext && z.kind != ZTourBack && z.kind != ZTourSkip) return;   // the tour waits for its own buttons
    if (g_pal.open && !g_tour.open && z.kind != ZPalItem && !(z.kind == ZNone && g_overlayZoneStart != (size_t)-1)) { PaletteClose(); return; }

    switch (z.kind) {
        case ZTab:
            g_dragPrevTabId = g_tabs[g_active].id;
            g_splitDrop = SplitDrop{};
            ActivateTab(z.idx);
            g_drag = Drag::Tab;
            g_dragIdx = z.idx;
            {
                float left, tabW;
                TabGeometry(left, tabW);
                g_dragOrig = x - (left + z.idx * tabW);
            }
            return;
        case ZTabClose: case ZNewTab: case ZCapMin: case ZCapMax: case ZCapClose: case ZBack: case ZFwd: case ZUp: case ZRefresh:
        case ZMenu: case ZSearchClear: case ZCrumb: case ZCrumbArrow: case ZCrumbOverflow: case ZSideThisPC: case ZSidePin: case ZSideDrive:
        case ZViewSwitch: case ZUpdatePill: case ZQueueStatus: case ZQueueJobPause: case ZQueueJobCancel: case ZQueueClear: case ZQueueClose:
        case ZPreviewButton: case ZSideTag: case ZSideSaved: case ZSideRecent: case ZSideSection: case ZPreviewToggle: case ZSideNet:
        case ZCmd: case ZSideEject: case ZStack: case ZFocusChip: case ZFocusClear: case ZJumpItem: case ZQlPrev: case ZQlNext: case ZQlClose: case ZQlOpen:
        case ZOverlay: case ZToast: case ZToastAction: case ZToastClose: case ZPalItem: case ZTourNext: case ZTourBack: case ZTourSkip: case ZPhotoSize:
            g_drag = SideReorderable(z.kind) ? Drag::SidePress : Drag::None;
            g_sideDrag = SideDrag{};
            g_dragIdx = z.idx;
            if (z.kind == ZQueueJobPause || z.kind == ZQueueJobCancel || z.kind == ZQueueClear) g_queueTouched = true;
            return;   // acted on in button-up
        case ZPaneSplitter: case ZPaneSplitterH:
            if (dbl) {   // double-click a divider: the two panes beside it get the same size
                PaneSplitSet(z.idx, 0, true);
                g_drag = Drag::None;
                return;
            }
            g_drag = Drag::PaneSplit;
            g_dragIdx = z.idx;
            g_splitDragOrig = g_split;
            return;
        case ZPaneCaption:
            return;   // (the press made it the active pane)
        case ZPaneClose:
            g_drag = Drag::None;
            g_dragIdx = z.idx;
            return;   // closed in button-up
        case ZPreviewSplitter:
            g_drag = Drag::PreviewSplit;
            g_dragOrig = g_config.previewWidth;
            return;
        case ZPathBox:
            if (g_focus != Focus::Path) { BeginPathEdit(); return; }
            g_drag = Drag::InputSelect;
            g_dragInput = &g_pathInput;
            g_dragInputBox = R(g_rcPathBox.left + 12, g_rcPathBox.top, g_rcPathBox.right - 10, g_rcPathBox.bottom);
            break;
        case ZSearch:
            if (g_focus != Focus::Search) SetFocusTo(Focus::Search);
            g_drag = Drag::InputSelect;
            g_dragInput = &t.filter;
            g_dragInputBox = R(g_rcSearchBox.left + 32, g_rcSearchBox.top, g_rcSearchBox.right - 30, g_rcSearchBox.bottom);
            break;
        case ZSideSplitter:
            g_drag = Drag::Splitter;
            g_dragOrig = g_config.sidebarWidth;
            return;
        case ZHeaderDiv:
            g_drag = Drag::Column;
            g_dragIdx = z.idx;
            g_dragOrig = g_config.columnWidth[z.idx];
            for (auto& c : t.cols) if (c.col == z.idx) g_dragOrig = c.right - c.left;   // start from what's on screen
            return;
        case ZHeader:
            g_dragIdx = z.idx;
            return;   // sort on button-up
        case ZScrollbar: {
            D2D1_RECT_F thumb;
            if (!ScrollThumb(thumb)) return;
            if (!In(thumb, x, y)) {
                // page toward the click
                t.scrollTarget += (y < thumb.top ? -1 : 1) * ListViewH() * 0.9f;
                ClampScroll(t);
                SetTimer(g_hwnd, TIMER_SCROLL, 8, nullptr);
                return;
            }
            g_drag = Drag::Scrollbar;
            g_dragOrig = t.scroll;
            return;
        }
        case ZList: {
            if (g_focus != Focus::List && g_focus != Focus::Rename) SetFocusTo(Focus::List);
            if (g_focus == Focus::Rename) return;
            int v = RowAt(y, x);
            if (v >= 0) {
                int idx = t.view[v];
                if (dbl && !ctrl && !shift) { SelectOnly(t, v); OpenView(t, v, false); ReleaseCapture(); return; }
                if (shift) {
                    if (t.anchor < 0) t.anchor = t.focus < 0 ? v : t.focus;
                    SelectRange(t, t.anchor, v, ctrl);
                    t.focus = v;
                } else if (ctrl) {
                    t.sel[idx] ^= 1;
                    t.focus = t.anchor = v;
                } else {
                    // plain click: select now (or on button-up for an already-selected row, so a drag keeps the selection)
                    g_pressWasSelected = t.sel[idx] != 0;
                    // clicking the name of the one selected item (not the click that brought Strata forward) can rename it
                    if (g_pressWasSelected && SelectedCount(t) == 1 && t.focus == v && !dbl && !DriveView(t) && t.archive.empty() &&
                        GetTickCount() - g_activatedAt > 500) {
                        bool onName = true;
                        if (t.viewMode == ViewList) {
                            onName = false;
                            for (auto& c : t.cols)
                                if (c.col == ColName) {
                                    float textW = MeasureWidth(DisplayName(t.items[idx]), g_fUi);
                                    onName = x >= c.left + 30 && x <= std::min(c.right, c.left + 34 + textW + 10);
                                }
                        } else if (t.viewMode == ViewSpace) {
                            onName = false;
                        }
                        g_pressCanRename = onName;
                    }
                    if (!g_pressWasSelected) SelectOnly(t, v);
                    t.focus = v;
                    g_pressRow = v;
                    g_drag = Drag::ListPress;
                }
            } else if (t.viewMode == ViewSpace) {
                if (!ctrl && !shift) std::fill(t.sel.begin(), t.sel.end(), 0);
            } else {
                // empty area: start a marquee
                g_drag = Drag::Marquee;
                if (!ctrl && !shift) std::fill(t.sel.begin(), t.sel.end(), 0);
                g_marqueeBase = t.sel;
                g_marqueeA = g_marqueeB = D2D1::Point2F(x, y - g_rcList.top + t.scroll);
            }
            Redraw();
            return;
        }
        default:
            return;
    }
    if (g_drag == Drag::InputSelect && g_dragInput) {
        size_t pos = g_dragInput->HitTest(g_fInput, g_dragInputBox, x);
        if (dbl) g_dragInput->SelectAll();
        else if (shift) g_dragInput->caret = pos;
        else g_dragInput->Select(pos, pos);
        g_dragInput->caretOn = true;
        Redraw();
    }
}

static void OnMouseMove(float x, float y) {
    if (!g_tracking) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, g_hwnd, 0};
        TrackMouseEvent(&tme);
        g_tracking = true;
    }
    if (std::fabs(x - g_dragStartX) > 4 || std::fabs(y - g_dragStartY) > 4) g_dragMoved = true;
    Pane& t = T();
    switch (g_drag) {
        case Drag::SidePress: {
            if (!g_dragMoved) return;
            ZoneKind k = g_pressKind;
            auto order = SidebarOrder();
            auto posOf = [&](int idx) { return k == ZSideSection ? (int)(std::find(order.begin(), order.end(), idx) - order.begin()) : idx; };
            g_sideDrag.kind = k;
            g_sideDrag.from = posOf(g_dragIdx);
            // insertion point: before the first item (of the same kind) whose middle is below the cursor
            int to = -1;
            float lineY = -1, lastBottom = -1;
            int lastPos = -1;
            for (auto& zz : g_zones) {
                if (zz.kind != k) continue;
                int pos = posOf(zz.idx);
                if (to < 0 && y < (zz.rc.top + zz.rc.bottom) / 2) { to = pos; lineY = zz.rc.top - 1; }
                if (pos > lastPos) { lastPos = pos; lastBottom = zz.rc.bottom + 1; }
            }
            if (to < 0) { to = lastPos + 1; lineY = lastBottom; }
            if (k == ZSideSection) {   // sections land after the whole (possibly expanded) section above
                if (to > 0 && to <= (int)order.size()) {
                    float headerY = -1;
                    for (auto& zz : g_zones) if (zz.kind == ZSideSection && posOf(zz.idx) == to) headerY = zz.rc.top - 3;
                    if (headerY >= 0) lineY = headerY;
                    else lineY = g_sideContentH + ChromeTop() - g_sideScroll;
                }
                if (to >= (int)order.size()) to = (int)order.size();
            }
            bool noop = to == g_sideDrag.from || to == g_sideDrag.from + 1;
            g_sideDrag.to = to;
            g_sideDrag.lineY = noop ? -1 : lineY;
            SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
            Redraw();
            return;
        }
        case Drag::Tab: {
            if (!g_dragMoved) return;
            // over the panes: split there (or open it in that pane)
            if (TabSplitDropUpdate(x, y)) {
                if (g_tabTearing) { g_tabTearing = false; TabGhostHide(); }
                Redraw();
                return;
            }
            // pulled well off the tab bar (and not the only tab): it's becoming its own window
            bool off = y < -24 || y > kTitleH + 44 || x < -24 || x > g_W + 24;
            POINT sp;
            GetCursorPos(&sp);
            // a lone tab can't make a new window, but a torn-off window's last tab can go back into another Strata window
            if (g_tabs.size() < 2) off = off && g_secondary && OtherStrataWindowAt(sp) != nullptr;
            if (off) {
                if (!g_tabTearing && g_dragIdx >= 0 && g_dragIdx < (int)g_tabs.size())
                    g_ghostTitle = PaneTitle(g_tabs[g_dragIdx].pane[g_tabs[g_dragIdx].active]);
                g_tabTearing = true;
                TabGhostUpdate(sp);
                Redraw();
                return;
            }
            if (g_tabTearing) { g_tabTearing = false; TabGhostHide(); }
            float left, tabW;
            TabGeometry(left, tabW);
            int target = std::clamp((int)std::floor((x - left) / tabW), 0, (int)g_tabs.size() - 1);
            if (target != g_dragIdx) {
                Tab moving = std::move(g_tabs[g_dragIdx]);
                g_tabs.erase(g_tabs.begin() + g_dragIdx);
                g_tabs.insert(g_tabs.begin() + target, std::move(moving));
                g_dragIdx = target;
                g_active = target;
            }
            Redraw();
            return;
        }
        case Drag::Splitter:
            g_config.sidebarWidth = std::clamp(g_dragOrig + (x - g_dragStartX), 150.0f, std::min(480.0f, g_W * 0.5f));
            Redraw();
            return;
        case Drag::PaneSplit: {
            bool horizontalBar = g_dragIdx >= 100 ? !g_split.rows : g_split.rows;
            PaneSplitSet(g_dragIdx, horizontalBar ? y - g_dragStartY : x - g_dragStartX, false);
            Redraw();
            return;
        }
        case Drag::PreviewSplit:
            g_config.previewWidth = std::clamp(g_dragOrig - (x - g_dragStartX), 220.0f, std::min(700.0f, g_W * 0.45f));
            Redraw();
            return;
        case Drag::ListPress:
            if (g_dragMoved && !DriveView(t)) {
                // drag the selection out (to the other pane, a tab, the sidebar, or another app)
                auto paths = SelectedPaths(t);
                g_drag = Drag::None;
                if (GetCapture() == g_hwnd) ReleaseCapture();
                if (!paths.empty()) {
                    DWORD effect = DragFiles(g_hwnd, paths);
                    if (effect & DROPEFFECT_MOVE) ReloadPanesFor(paths);
                }
                g_pressRow = -1;
                Redraw();
            }
            return;
        case Drag::Column:
            g_config.columnWidth[g_dragIdx] = std::clamp(g_dragOrig + (x - g_dragStartX), 56.0f, 1600.0f);
            Redraw();
            return;
        case Drag::Scrollbar: {
            D2D1_RECT_F tr = ScrollTrack(), thumb;
            if (!ScrollThumb(thumb)) return;
            float range = (tr.bottom - tr.top) - (thumb.bottom - thumb.top);
            if (range <= 0) return;
            t.scroll = t.scrollTarget = g_dragOrig + (y - g_dragStartY) / range * MaxScroll(t);
            ClampScroll(t);
            Redraw();
            return;
        }
        case Drag::Marquee:
            g_marqueeB = D2D1::Point2F(std::clamp(x, g_rcList.left, g_rcList.right), y - g_rcList.top + t.scroll);
            if (g_dragMoved) {
                ApplyMarquee();
                if (y < g_rcList.top + 10 || y > g_rcList.bottom - 10) SetTimer(g_hwnd, TIMER_MARQUEE, 30, nullptr);
                Redraw();
            }
            return;
        case Drag::InputSelect:
            if (g_dragInput) { g_dragInput->caret = g_dragInput->HitTest(g_fInput, g_dragInputBox, x); Redraw(); }
            return;
        default:
            break;
    }
    UpdateHover(x, y);
    SetCursorFor(g_hotKind);
}

static void OnLButtonUp(float x, float y) {
    Drag was = g_drag;
    g_drag = Drag::None;
    KillTimer(g_hwnd, TIMER_MARQUEE);
    if (GetCapture() == g_hwnd) ReleaseCapture();
    Pane& t = T();
    if (was == Drag::PaneSplit) { SplitStore(); ConfigSave(); Redraw(); return; }
    if (was == Drag::Splitter || was == Drag::Column || was == Drag::PreviewSplit) { ConfigSave(); Redraw(); return; }
    if (was == Drag::Tab && g_splitDrop.on) { TabSplitDrop(); Redraw(); return; }
    if (was == Drag::Tab && g_tabTearing) {
        g_tabTearing = false;
        TabGhostHide();
        TearOffTab(g_dragIdx);
        Redraw();
        return;
    }
    if (was == Drag::Scrollbar || was == Drag::Marquee || was == Drag::InputSelect || was == Drag::Tab) { Redraw(); return; }
    if (was == Drag::SidePress && g_sideDrag.kind != ZNone) {
        SideDrag sd = g_sideDrag;
        g_sideDrag = SideDrag{};
        g_pressKind = ZNone;
        if (sd.to >= 0) SideMove(sd.kind, sd.from, sd.to);
        Redraw();
        return;
    }
    if (was == Drag::ListPress) {
        if (!g_dragMoved && g_pressCanRename && g_pressRow >= 0) {
            // wait out the double-click time: a second click opens instead
            g_clickRenameRow = g_pressRow;
            SetTimer(g_hwnd, TIMER_CLICKRENAME, GetDoubleClickTime() + 80, nullptr);
        }
        g_pressCanRename = false;
        if (!g_dragMoved && g_pressWasSelected && g_pressRow >= 0 && g_pressRow < (int)t.view.size()) SelectOnly(t, g_pressRow);
        g_pressRow = -1;
        Redraw();
        return;
    }
    Zone z = HitZoneTop(x, y);
    if (z.kind != g_pressKind || z.idx != g_dragIdx) return;   // released somewhere else
    g_pressKind = ZNone;
    POINT pt{(LONG)(x * g_scale), (LONG)(y * g_scale)};
    ClientToScreen(g_hwnd, &pt);
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    switch (z.kind) {
        case ZTabClose: CloseTab(z.idx); break;
        case ZPaneClose: SplitClose(z.idx); break;
        case ZNewTab: NewTab(); break;
        case ZCapMin: ShowWindow(g_hwnd, SW_MINIMIZE); break;
        case ZCapMax: ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE); break;
        case ZCapClose: PostMessageW(g_hwnd, WM_CLOSE, 0, 0); break;
        case ZBack: GoBack(t); break;
        case ZFwd: GoForward(t); break;
        case ZUp: GoUp(t); break;
        case ZRefresh: Load(t, true); break;
        case ZMenu: {
            POINT p{(LONG)(g_W * g_scale - 10 * g_scale), (LONG)((kTitleH + kToolH - 6) * g_scale)};
            ClientToScreen(g_hwnd, &p);
            AppMenu(p);
            break;
        }
        case ZSearchClear: t.filter.SetText(L""); OnFilterChanged(); SetFocusTo(Focus::Search); break;
        case ZCrumb: {
            const Crumb& c = g_crumbs[z.idx];
            if (ctrl) OpenFolderInNewTab(c.path, true);
            else if (_wcsicmp(c.path.c_str(), t.path.c_str()) != 0) Navigate(t, c.path);
            break;
        }
        case ZCrumbArrow: {
            POINT p{(LONG)(g_crumbs[z.idx].arrow.left * g_scale), (LONG)(g_rcPathBox.bottom * g_scale + 4)};
            ClientToScreen(g_hwnd, &p);
            CrumbMenu(z.idx, p);
            break;
        }
        case ZCrumbOverflow: {
            POINT p{(LONG)(g_crumbs[z.idx].rc.left * g_scale), (LONG)(g_rcPathBox.bottom * g_scale + 4)};
            ClientToScreen(g_hwnd, &p);
            OverflowMenu(p);
            break;
        }
        case ZSideThisPC: if (ctrl) OpenFolderInNewTab(L"", true); else Navigate(t, L""); break;
        case ZSidePin: if (ctrl) OpenFolderInNewTab(g_config.pins[z.idx].path, true); else Navigate(t, g_config.pins[z.idx].path); break;
        case ZSideDrive: if (ctrl) OpenFolderInNewTab(g_drives[z.idx].root, true); else Navigate(t, g_drives[z.idx].root); break;
        case ZSideNet: if (z.idx >= 0 && z.idx < (int)g_net.size()) OpenNetPlace(z.idx, ctrl); break;
        case ZHeader: {
            if (t.sortColumn == z.idx) t.sortDescending = !t.sortDescending;
            else { t.sortColumn = z.idx; t.sortDescending = z.idx == ColModified || z.idx == ColSize; }
            // new default for folders without their own view, and remembered for this folder
            g_config.sortColumn = t.sortColumn;
            g_config.sortDescending = t.sortDescending;
            ConfigSave();
            SaveFolderView(t);
            BuildView(t);
            break;
        }
        case ZViewSwitch:
            if (z.idx == 3) { ToggleSpace(); break; }
            if (z.idx == 4) { TogglePhotos(); ConfigSave(); WatchActive(); break; }
            if (t.viewMode == ViewSpace) { t.spaceSticky = false; t.viewMode = ViewList; }
            if (z.idx == 0 || z.idx == 1) {
                if (t.viewMode == ViewGrid || t.viewMode == ViewPhotos) { t.viewMode = ViewList; SaveFolderView(t); }
                BuildView(t);
                SetSplitOn(z.idx == 0);
                break;
            }
            else { t.viewMode = t.viewMode == ViewGrid ? ViewList : ViewGrid; SaveFolderView(t); EnsureVisible(t, t.focus); }
            BuildView(t);
            ConfigSave();
            WatchActive();
            break;
        case ZPreviewToggle: TogglePreview(); break;
        case ZPhotoSize: PhotoZoom(z.idx ? 1 : -1); break;
        case ZCmd: CommandClicked(z.idx); break;
        case ZSideEject: if (z.idx >= 0 && z.idx < (int)g_drives.size()) EjectDrive(g_drives[z.idx].root); break;
        case ZStack: if (z.pane >= 0) { Pane& sp = PaneAt(z.pane); StackSet(sp, z.idx, !(sp.stackKeys.count(z.idx) && sp.openStacks.count(sp.stackKeys[z.idx]))); } break;
        case ZFocusChip: if (z.pane >= 0) FocusFilterMenu(pt); break;
        case ZFocusClear: if (z.pane >= 0) SetFocusFilter(PaneAt(z.pane), L"", L""); break;
        case ZJumpItem: JumpGo(z.idx, ctrl ? 1 : 0); break;
        case ZQlPrev: QuickLookStep(-1); break;
        case ZQlNext: QuickLookStep(1); break;
        case ZQlClose: case ZOverlay:
            if (z.kind == ZOverlay && z.idx == 2) break;               // (the tour's dimmed background)
            if (z.kind == ZOverlay && z.idx == 3) { PaletteClose(); break; }
            if (g_ql.open) QuickLookShow(false); else JumpClose();
            break;
        case ZPalItem: PaletteRun(z.idx); break;
        case ZTourNext: TourGo(g_tour.step + 1); break;
        case ZTourBack: TourGo(g_tour.step - 1); break;
        case ZTourSkip: TourClose(); break;
        case ZQlOpen: QuickLookShow(false); OpenSelection(T(), false); break;
        case ZToastAction: {
            for (auto& to : g_toasts) if (to.id == z.idx) { std::wstring f = to.folder; g_toasts.erase(std::find_if(g_toasts.begin(), g_toasts.end(), [&](const Toast& x) { return x.id == z.idx; })); Navigate(T(), f); break; }
            break;
        }
        case ZToastClose: g_toasts.erase(std::remove_if(g_toasts.begin(), g_toasts.end(), [&](const Toast& x) { return x.id == z.idx; }), g_toasts.end()); break;
        case ZUpdatePill: UpdatePillClicked(); break;
        case ZQueueStatus: g_queueOpen = !g_queueOpen; g_queueTouched = true; break;
        case ZQueueClose: g_queueOpen = false; break;
        case ZQueueClear: QueueClearFinished(); break;
        case ZQueueJobPause: {
            for (auto& j : QueueSnapshot()) if (j.id == z.idx) QueuePause(j.id, j.state != JobState::Paused);
            break;
        }
        case ZQueueJobCancel: QueueCancel(z.idx); break;
        case ZPreviewButton: PreviewButton(z.idx); break;
        case ZSideTag: ShowTag(t, g_config.tags[z.idx].id); break;
        case ZSideSaved: RunSavedSearch(z.idx, ctrl); break;
        case ZSideRecent: if (ctrl) OpenFolderInNewTab(g_config.recentFolders[z.idx], true); else Navigate(t, g_config.recentFolders[z.idx]); break;
        case ZSideSection: ToggleSidebarSection(z.idx); break;
        default: break;
    }
    Redraw();
}

static void OnMiddleClick(float x, float y) {
    if (g_tour.open || g_pal.open) return;
    Zone z = HitZoneTop(x, y);
    if (z.pane >= 0 && z.pane != TB().active) SetActivePane(z.pane);
    Pane& t = T();
    switch (z.kind) {
        case ZTab: case ZTabClose: CloseTab(z.idx); break;
        case ZPaneCaption: case ZPaneClose: SplitClose(z.idx); break;
        case ZSidePin: OpenFolderInNewTab(g_config.pins[z.idx].path, false); break;
        case ZSideDrive: OpenFolderInNewTab(g_drives[z.idx].root, false); break;
        case ZSideThisPC: OpenFolderInNewTab(L"", false); break;
        case ZCrumb: OpenFolderInNewTab(g_crumbs[z.idx].path, false); break;
        case ZSideRecent: OpenFolderInNewTab(g_config.recentFolders[z.idx], false); break;
        case ZSideNet: if (z.idx >= 0 && z.idx < (int)g_net.size()) OpenNetPlace(z.idx, true); break;
        case ZList: {
            int v = RowAt(y, x);
            if (v >= 0 && t.items[t.view[v]].isDir()) OpenView(t, v, true);
            break;
        }
        default: break;
    }
    Redraw();
}

static void OnRightClick(float x, float y) {
    HoverPvHide();
    if (g_tour.open || g_pal.open) return;
    Zone z = HitZoneTop(x, y);
    POINT pt{(LONG)(x * g_scale), (LONG)(y * g_scale)};
    ClientToScreen(g_hwnd, &pt);
    if (z.pane >= 0 && z.pane != TB().active) SetActivePane(z.pane);
    Pane& t = T();
    switch (z.kind) {
        case ZTab: case ZTabClose: TabMenu(z.idx, pt); break;
        case ZPaneCaption: case ZPaneClose: case ZPaneSplitter: case ZPaneSplitterH: SplitMenuAt(pt); break;
        case ZSidePin: case ZSideDrive: case ZSideTag: case ZSideSaved: case ZSideRecent: case ZSideSection: case ZSideNet: SidebarMenu(z.kind, z.idx, pt); break;
        case ZHeader: case ZHeaderDiv: HeaderMenu(pt); break;
        case ZList: {
            if (g_focus != Focus::List) SetFocusTo(Focus::List);
            int v = RowAt(y, x);
            if (v >= 0) {
                if (!t.sel[t.view[v]]) SelectOnly(t, v);
                else t.focus = v;
                Redraw();
                ListContextMenu(pt, true);
            } else {
                std::fill(t.sel.begin(), t.sel.end(), 0);
                Redraw();
                ListContextMenu(pt, false);
            }
            break;
        }
        default: break;
    }
}

static void OnWheel(float x, float y, int delta) {
    HoverPvHide();
    if (g_tour.open) return;
    if (g_pal.open) { PaletteWheel(delta); return; }
    if (g_ql.open) { QuickLookStep(delta > 0 ? -1 : 1); return; }
    if (g_jump.open) { int n = (int)g_jump.hits.size(); if (n) { g_jump.sel = std::clamp(g_jump.sel + (delta > 0 ? -1 : 1), 0, n - 1); Redraw(); } return; }
    Pane& t = T();
    if (In(g_rcSidebar, x, y)) {
        float maxS = std::max(0.0f, g_sideContentH - (g_rcSidebar.bottom - g_rcSidebar.top));
        g_sideScroll = std::clamp(g_sideScroll - delta / 120.0f * 48, 0.0f, maxS);
        Redraw();
        return;
    }
    if (PreviewW() > 0 && x >= g_W - PreviewW() && y >= ChromeTop()) {
        PreviewScroll(delta);
        return;
    }
    if (y >= ChromeTop()) {
        // scroll the pane under the mouse (it doesn't have to be the active one)
        Pane* target = &t;
        for (auto& pn : TB().pane) if (In(pn.rcPane, x, y)) target = &pn;
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (lines == WHEEL_PAGESCROLL || lines == 0) lines = 3;
        if (target->viewMode == ViewPhotos && (GetKeyState(VK_CONTROL) & 0x8000)) { PhotoZoom(delta > 0 ? 1 : -1); return; }   // Ctrl + wheel: tile size
        float step = target->viewMode == ViewGrid || target->viewMode == ViewPhotos ? target->tileH : RowH() * lines;
        target->scrollTarget -= delta / 120.0f * step;
        ClampScroll(*target);
        SetTimer(g_hwnd, TIMER_SCROLL, 8, nullptr);
    } else if (In(R(0, 0, g_W, kTitleH), x, y) && g_tabs.size() > 1) {
        ActivateTab((g_active + (delta > 0 ? -1 : 1) + (int)g_tabs.size()) % (int)g_tabs.size());
    }
}

// ============================================================ async results
static void OnListing(Listing* L) {
    for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) {
        if (t.id != L->tab || t.gen != L->gen) continue;
        t.items = std::move(L->items);
        t.types = std::move(L->types);
        t.error = L->error;
        t.ms = L->ms;
        t.loading = false;
        t.loaded = true;
        t.loadedAt = GetTickCount();
        t.sel.assign(t.items.size(), 0);
        t.view.clear();
        t.focus = -1;
        BuildView(t);
        // restore selection / focus by name
        if (!t.restoreSel.empty() || !t.restoreFocus.empty()) {
            for (int v = 0; v < (int)t.view.size(); ++v) {
                const std::wstring& nm = t.items[t.view[v]].name;
                if (t.restoreSel.count(nm)) t.sel[t.view[v]] = 1;
                if (nm == t.restoreFocus) t.focus = v;
            }
            t.restoreSel.clear();
            t.restoreFocus.clear();
        }
        if (!t.selectAfterLoad.empty()) {
            bool byPath = t.selectAfterLoad[0] == L'\x01';
            std::wstring want = byPath ? t.selectAfterLoad.substr(1) : t.selectAfterLoad;
            for (int v = 0; v < (int)t.view.size(); ++v) {
                const Item& it = t.items[t.view[v]];
                bool match = byPath ? _wcsicmp(it.path.c_str(), want.c_str()) == 0 : _wcsicmp(it.name.c_str(), want.c_str()) == 0;
                if (match) {
                    SelectOnly(t, v);
                    EnsureVisible(t, v);
                    break;
                }
            }
            bool rename = t.renameAfterLoad;
            t.selectAfterLoad.clear();
            t.renameAfterLoad = false;
            if (rename && &t == &T() && t.focus >= 0) BeginRename();
        }
        if (!t.restoreScroll) { t.scroll = t.scrollTarget = std::min(t.scrollTarget, MaxScroll(t)); t.shownAt = GetTickCount(); }
        t.restoreScroll = false;
        if (t.focus < 0 && !t.view.empty()) t.focus = 0;
        ClampScroll(t);
        if (t.error) Log(L"Can't list %ls: %lu", t.path.c_str(), t.error);
        t.archive = L->archive;
        if (t.error == ERROR_NOT_SUPPORTED && IsArchiveFile(t.path)) {
            // Windows can't browse this archive format: open it with its app instead
            std::wstring arc = t.path;
            GoBack(t);
            OpenItem(g_hwnd, arc, nullptr);
            break;
        }
        // folder sizes for the subfolders shown here (visible ones first)
        if (t.archive.empty() && SizesAllowed(t.path)) {
            std::vector<std::wstring> dirs;
            int first = std::max(0, (int)(t.scroll / RowH()));
            for (int pass = 0; pass < 2; ++pass)
                for (int v = 0; v < (int)t.view.size() && dirs.size() < 3000; ++v) {
                    bool visible = v >= first && v < first + 60;
                    if ((pass == 0) != visible) continue;
                    const Item& it = t.items[t.view[v]];
                    if (it.isDir()) dirs.push_back(PathJoin(t.path, it.name));
                }
            if (&t == &T()) SizesCancelPending();
            SizesRequest(dirs);
        }
        if (tb_.compare) ComputeCompare(tb_);
        if (&t == &T()) {
            if (t.path.empty() || !g_folderGit.folder.empty()) g_folderGit = GitResult();
            if (!t.path.empty() && t.archive.empty()) GitInfoAsync(g_hwnd, 0, t.path);
        }
        break;
    }
    delete L;
    Redraw();
}

static void OnSearch(SearchBatch* b) {
    for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) {
        if (t.id != b->tab || t.gen != b->gen || !t.searchActive) continue;
        std::map<std::wstring, int> idx;
        for (int i = 0; i < (int)t.types.size(); ++i) idx[t.types[i]] = i;
        std::vector<int> remap(b->typeNames.size());
        for (size_t i = 0; i < b->typeNames.size(); ++i) {
            auto it = idx.find(b->typeNames[i]);
            if (it == idx.end()) { remap[i] = (int)t.types.size(); t.types.push_back(b->typeNames[i]); }
            else remap[i] = it->second;
        }
        SearchQuery q = ParseQuery(t.searchQuery);
        std::wstring tagId;
        if (!q.tag.empty())
            for (auto& tg : g_config.tags) if (_wcsicmp(tg.name.c_str(), q.tag.c_str()) == 0 || tg.id == q.tag) tagId = tg.id;
        for (auto& it : b->items) {
            if (!q.tag.empty() && (tagId.empty() || TagOf(it.path) != tagId)) continue;   // tag: filter
            it.type = remap[it.type];
            t.items.push_back(std::move(it));
        }
        t.sel.resize(t.items.size(), 0);
        if (b->done) t.searchRunning = false;
        t.searchEverything = b->everything;
        t.searchIndex = b->fromIndex;
        t.searchCapped = b->capped;
        t.searchTotal = b->total;
        t.searchScanned = b->scannedFolders;
        BuildView(t);
        if (t.focus < 0 && !t.view.empty()) t.focus = 0;
        ClampScroll(t);
        break;
    }
    delete b;
    Redraw();
}

static void OnIcons(IconBatch* b) {
    for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) {
        if (t.id != b->tab || t.gen != b->gen) continue;
        for (auto& p : b->icons) if (p.first < (int)t.items.size()) t.items[p.first].icon = p.second;
        break;
    }
    delete b;
    Redraw();
}

static void OnDrives(std::vector<DriveInfo>* d) {
    SortDrives(*d);
    bool changed = d->size() != g_drives.size();
    for (size_t i = 0; !changed && i < d->size(); ++i) changed = (*d)[i].root != g_drives[i].root || (*d)[i].ready != g_drives[i].ready;
    g_drives = std::move(*d);
    delete d;
    g_driveNames.clear();
    for (auto& dr : g_drives) g_driveNames[dr.root] = DriveDisplayName(dr);
    if (changed) for (auto& tb_ : g_tabs) for (auto& t : tb_.pane) if (t.path.empty() && t.loaded) Load(t, true);
    if (changed || !g_storageAskedAt || GetTickCount() - g_storageAskedAt > 3 * 60 * 1000) {
        std::vector<std::wstring> roots;
        for (auto& dr : g_drives) if (dr.ready) roots.push_back(dr.root);
        g_storageAskedAt = GetTickCount();
        StorageQueryAsync(g_hwnd, roots);
    }
    Redraw();
}

static void OnNetwork(std::vector<NetPlace>* v) {
    static std::wstring said;   // log the list when it changes
    std::wstring now;
    for (auto& np : *v) now += np.path + L"=" + std::to_wstring(np.state) + L";";
    g_net = std::move(*v);
    delete v;
    if (now != said) {
        said = now;
        Log(L"Network: %u drives and locations", (unsigned)g_net.size());
        for (auto& np : g_net)
            Log(L"Network place: %ls (%ls) %ls", np.name.c_str(), np.remote.c_str(), np.state == 1 ? L"online" : np.disconnected ? L"not connected" : L"offline");
    }
    Redraw();
}

// Opens a network drive or location; a mapped drive that isn't connected is connected first
static void OpenNetPlace(int idx, bool newTab) {
    NetPlace np = g_net[idx];
    if (np.disconnected) {
        std::wstring key = ToLower(np.path);
        if (g_netConnecting.count(key)) return;
        g_netConnecting.insert(key);
        g_netOpenInNewTab[key] = newTab;
        SetStatus(L"Connecting " + np.name + L"\x2026");
        NetReconnectAsync(g_hwnd, np.path, np.remote);
        Redraw();
        return;
    }
    if (newTab) OpenFolderInNewTab(np.path, true);
    else Navigate(T(), np.path);
}

static void OnNetReconnect(NetReconnect* r) {
    std::wstring key = ToLower(r->root);
    g_netConnecting.erase(key);
    bool newTab = g_netOpenInNewTab[key];
    g_netOpenInNewTab.erase(key);
    std::wstring name = r->root.substr(0, 2);
    for (auto& np : g_net) if (ToLower(np.path) == key) name = np.name;
    SetStatus(L"");
    if (r->error == NO_ERROR) {
        for (auto& np : g_net) if (ToLower(np.path) == key) { np.disconnected = false; np.state = 1; }
        if (newTab) OpenFolderInNewTab(r->root, true); else Navigate(T(), r->root);
    } else if (r->error != ERROR_CANCELLED) {
        wchar_t msg[512] = L"";
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, r->error, 0, msg, 512, nullptr);
        NoticeDialog(g_hwnd, L"Couldn't connect " + name, std::wstring(msg) + L"\nCheck that it's turned on and on the same network, then try again.", true);
    }
    delete r;
    ListNetworkAsync(g_hwnd);
    ListDrivesAsync(g_hwnd);
    Redraw();
}

static void OnStorage(std::vector<DriveExtra>* v) {
    for (auto& x : *v) {
        const DriveExtra* old = ExtraOf(x.root);
        // say so once when a drive starts reporting trouble
        if (x.health >= 1 && (!old || old->health < x.health))
            for (auto& dr : g_drives)
                if (dr.root == x.root) ShowToast(x.health >= 2 ? L"A drive may be failing" : L"A drive reports a warning", DriveDisplayName(dr) + L": " + x.healthWhy, L"", true);
        g_driveExtra[x.root] = x;
    }
    delete v;
    Redraw();
}

// Safely remove a drive: first let go of it here (panes showing it go to This PC), then ask Windows
static void EjectDrive(const std::wstring& root) {
    if (g_ejecting.count(root)) return;
    if (QueueBusy()) { NoticeDialog(g_hwnd, L"Wait for the transfer to finish", L"A copy or move is still running. Eject the drive once it's done.", true); return; }
    for (auto& tb : g_tabs)
        for (auto& p : tb.pane)
            if (p.path.size() >= 3 && _wcsnicmp(p.path.c_str(), root.c_str(), 3) == 0) {
                bool locked = tb.locked;
                tb.locked = false;   // (a locked tab still has to let go of the drive)
                Navigate(p, L"");
                tb.locked = locked;
            }
    SizesCancelPending();
    PreviewReleaseForEject();
    WatchActive();
    g_ejecting.insert(root);
    std::wstring name = root.substr(0, 2);
    for (auto& dr : g_drives) if (dr.root == root) name = DriveDisplayName(dr);
    SetStatus(L"Ejecting " + name + L"\x2026");
    EjectDriveAsync(g_hwnd, root);
    Redraw();
}

static void OnEjected(EjectResult* r) {
    g_ejecting.erase(r->root);
    std::wstring name = r->root.substr(0, 2);
    for (auto& dr : g_drives) if (dr.root == r->root) name = DriveDisplayName(dr);
    if (r->ok) {
        SetStatus(L"");
        ShowToast(L"Safe to remove " + name, L"You can unplug the drive now.", L"", false);
        ListDrivesAsync(g_hwnd);
    } else {
        SetStatus(L"");
        NoticeDialog(g_hwnd, L"Couldn't eject " + name, r->message, true);
    }
    delete r;
    Redraw();
}

static void OnOpDone(OpResult* r) {
    if (!r->ok && (r->kind == OpKind::Recycle || r->kind == OpKind::Delete)) DustCancel(r->sources);   // nothing went: show the rows again
    if (!r->ok && !r->aborted && r->hr != HRESULT_FROM_WIN32(ERROR_CANCELLED) && r->hr != E_ABORT && r->hr != (HRESULT)0x80270000L /*COPYENGINE_E_USER_CANCELLED*/)
        SetStatus(L"The operation didn't complete (" + ErrorText(HRESULT_CODE(r->hr)) + L")");
    else if (r->ok) {
        const wchar_t* what = r->kind == OpKind::Copy ? L"Copied " : r->kind == OpKind::Move ? L"Moved " :
                              r->kind == OpKind::Recycle ? L"Moved to Recycle Bin: " : L"Deleted ";
        if (!(r->kind == OpKind::Recycle && g_undoSkipNextRecycle))
            SetStatus(what + std::to_wstring(r->sources.size()) + (r->sources.size() == 1 ? L" item" : L" items") +
                      (r->kind == OpKind::Recycle ? L"   ·   Ctrl+Z to undo" : L""));
        if (r->kind == OpKind::Recycle) {
            if (!g_undoSkipNextRecycle) PushUndo({UndoRec::Recycle, {}, r->sources});
            for (auto& src : r->sources) { TagSet(src, L""); SizesInvalidate(PathParent(src)); }
        }
        if (r->kind == OpKind::Delete) for (auto& src : r->sources) { TagSet(src, L""); SizesInvalidate(PathParent(src)); }
    }
    if (r->kind == OpKind::Recycle) g_undoSkipNextRecycle = false;
    // search results and tag views: drop what's gone instead of reloading
    for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) {
        if ((pn.searchActive || !pn.tagFilter.empty()) && r->ok && r->kind != OpKind::Copy) {
            std::set<std::wstring> gone;
            for (auto& src : r->sources) gone.insert(ToLower(src));
            std::vector<Item> keep;
            for (auto& it : pn.items) if (!gone.count(ToLower(it.path))) keep.push_back(std::move(it));
            pn.items = std::move(keep);
            if (pn.dupes) DupesPrune(pn);
            pn.sel.assign(pn.items.size(), 0);
            BuildView(pn);
        }
    }
    ReloadPanesFor(r->sources);
    if (!r->dest.empty()) ReloadPanesFor({PathJoin(r->dest, L"x")});
    delete r;
    ListDrivesAsync(g_hwnd);   // free space changed
}

static void OnJobDone(JobResult* r) {
    if (r->kind == JobKind::Move && !r->moved.empty()) {
        PushUndo({UndoRec::Move, r->moved, {}});
        for (auto& m : r->moved) { TagsPathMoved(m.first, m.second); SizesInvalidate(PathParent(m.first)); }
    }
    if (r->kind != JobKind::Move && (!r->created.empty() || !r->replaced.empty())) PushUndo({UndoRec::Copy, {}, r->created, r->replaced});
    SizesInvalidate(r->dest);
    std::wstring msg;
    bool packing = r->kind == JobKind::Zip || r->kind == JobKind::Extract;
    if (r->cancelled) msg = r->kind == JobKind::Zip ? L"Zip cancelled" : r->kind == JobKind::Extract ? L"Extract cancelled" : L"Transfer cancelled";
    else if (r->errors) msg = L"Finished with " + std::to_wstring(r->errors) + (r->errors == 1 ? L" problem" : L" problems") +
                              (r->skipped ? L" (" + std::to_wstring(r->skipped) + L" skipped)" : L"");
    else if (packing && !r->created.empty())
        msg = (r->kind == JobKind::Zip ? L"Made " : L"Extracted to ") + PathLeaf(r->created[0]) + L"   ·   Ctrl+Z to undo";
    else if (!r->replaced.empty())
        msg = L"Copied " + std::to_wstring(r->created.size()) + L" new and " + std::to_wstring(r->replaced.size()) + L" newer   ·   Ctrl+Z to undo";
    else msg = std::wstring(r->kind == JobKind::Copy ? L"Copied " : L"Moved ") +
               std::to_wstring(r->kind == JobKind::Copy ? r->created.size() : r->moved.size()) + L" item" +
               ((r->kind == JobKind::Copy ? r->created.size() : r->moved.size()) == 1 ? L"" : L"s") + L"   ·   Ctrl+Z to undo";
    SetStatus(msg);
    // long transfers: a soft chime and a toast (a Windows notification when Strata isn't in front)
    DWORD longMs = 10000;
    if (const char* env = getenv("STRATA_NOTIFY_AFTER")) longMs = (DWORD)(atoi(env) * 1000);
    if (!r->cancelled && r->ms >= longMs) {
        bool problem = r->errors > 0;
        std::wstring title = problem ? L"Transfer finished with problems" : r->kind == JobKind::Copy ? L"Copy finished" :
                             r->kind == JobKind::Zip ? L"Zip finished" : r->kind == JobKind::Extract ? L"Extract finished" : L"Move finished";
        std::wstring body = WithCommas(r->files) + (r->files == 1 ? L" file" : L" files") + L"  ·  " + FormatSize(r->bytes) + L"  ·  " +
                            FormatDuration(r->ms / 1000.0) + L"  →  " + PathLeaf(r->dest);
        if (problem) body = std::to_wstring(r->errors) + (r->errors == 1 ? L" problem" : L" problems") + L"  ·  " + body;
        if (g_config.soundOnFinish) PlayChime(problem);
        if (g_config.notifyOnFinish) {
            ShowToast(title, body, r->dest, problem);
            if (GetForegroundWindow() != g_hwnd || IsIconic(g_hwnd) || !IsWindowVisible(g_hwnd)) {
                g_trayToastFolder = r->dest;
                TrayNotify(g_hwnd, title, body);
            }
        }
    }
    // select what arrived in the destination pane
    for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) {
        if (_wcsicmp(pn.path.c_str(), r->dest.c_str()) != 0) continue;
        for (auto& c : r->created) pn.restoreSel.insert(PathLeaf(c));
        for (auto& m : r->moved) pn.restoreSel.insert(PathLeaf(m.second));
    }
    std::vector<std::wstring> touched;
    for (auto& m : r->moved) { touched.push_back(m.first); touched.push_back(m.second); }
    for (auto& c : r->created) touched.push_back(c);
    for (auto& c : r->replaced) touched.push_back(c);
    touched.push_back(PathJoin(r->dest, L"x"));
    ReloadPanesFor(touched);
    delete r;
    ListDrivesAsync(g_hwnd);
    // close the queue panel by itself once everything is finished, unless the user is looking at it
    if (!QueueBusy() && !g_queueTouched) SetTimer(g_hwnd, TIMER_QUEUECLOSE, 4000, nullptr);
    Redraw();
}

// The copy engine asks about conflicts and errors through a dialog
static void OnQueueAsk(QueueAsk* a) {
    DlgSpec d;
    if (a->kind == QueueAsk::Conflict) {
        d.heading = L"\"" + PathLeaf(a->dst) + L"\" already exists in " + PathLeaf(PathParent(a->dst));
        WIN32_FILE_ATTRIBUTE_DATA fs{}, fd{};
        GetFileAttributesExW(a->src.c_str(), GetFileExInfoStandard, &fs);
        GetFileAttributesExW(a->dst.c_str(), GetFileExInfoStandard, &fd);
        auto sz = [](const WIN32_FILE_ATTRIBUTE_DATA& f) { return FormatSize(((uint64_t)f.nFileSizeHigh << 32) | f.nFileSizeLow); };
        int newer = CompareFileTime(&fs.ftLastWriteTime, &fd.ftLastWriteTime);
        d.body = L"Incoming:   " + sz(fs) + L",  modified " + FormatDate(fs.ftLastWriteTime) + (newer > 0 ? L"   (newer)" : L"") + L"\n" +
                 L"Existing:    " + sz(fd) + L",  modified " + FormatDate(fd.ftLastWriteTime) + (newer < 0 ? L"   (newer)" : L"");
        d.icon = DlgSpec::Question;
        d.buttons = {{100, L"Replace", true}, {101, L"Skip"}, {102, L"Keep both"}, {103, L"Cancel transfer"}};
        d.cancelId = 103;
        d.checkbox = L"Do this for all conflicts";
        d.width = 520;
    } else if (a->kind == QueueAsk::Error) {
        d.heading = L"There was a problem";
        d.body = a->message;
        d.icon = DlgSpec::Warning;
        d.buttons = {{100, L"Try again", true}, {101, L"Skip"}, {102, L"Cancel transfer"}};
        d.cancelId = 102;
        d.checkbox = L"Skip all errors in this transfer";
    } else {
        d.heading = L"Not enough free space";
        d.body = a->message;
        d.icon = DlgSpec::Warning;
        d.buttons = {{100, L"Try anyway"}, {101, L"Cancel transfer", true}};
        d.cancelId = 101;
    }
    DlgResult r = ShowDialog(g_hwnd, d);
    a->answer = r.id - 100;
    a->applyToAll = r.checked;
}

// ============================================================ thumbnails (grid view)
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct ThumbEntry { ID2D1Bitmap* bmp = nullptr; int px = 0; bool pending = false; bool failed = false; DWORD used = 0; };
}  // namespace
static std::unordered_map<std::wstring, ThumbEntry> g_thumbs;   // lowercase path

static void ThumbsDiscard() {
    for (auto& kv : g_thumbs) SafeRelease(kv.second.bmp);
    g_thumbs.clear();
}

static ID2D1Bitmap* MakeBitmap(const PixelImage& img) {
    if (!g_rt || !img.w || !img.h) return nullptr;
    ID2D1Bitmap* b = nullptr;
    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                                       (float)g_dpi, (float)g_dpi);
    g_rt->CreateBitmap(D2D1::SizeU(img.w, img.h), img.pixels.data(), img.w * 4, bp, &b);
    return b;
}

static ID2D1Bitmap* ThumbFor(const std::wstring& path, int px) {
    std::wstring key = ToLower(path);
    ThumbEntry& e = g_thumbs[key];
    e.used = GetTickCount();
    if (e.bmp && e.px >= px * 3 / 4) return e.bmp;
    if (!e.pending && !(e.failed && e.px >= px)) {
        e.pending = true;
        ThumbRequest(g_hwnd, path, std::max(64, px));
    }
    return e.bmp;
}

static void OnThumb(ThumbResult* r) {
    ThumbEntry& e = g_thumbs[ToLower(r->path)];
    e.pending = false;
    e.px = r->px;
    if (r->ok) {
        SafeRelease(e.bmp);
        e.bmp = MakeBitmap(r->img);
    } else {
        e.failed = true;
    }
    delete r;
    // keep the cache bounded: drop the least recently drawn thumbnails
    if (g_thumbs.size() > 600) {
        std::vector<std::pair<DWORD, std::wstring>> ages;
        for (auto& kv : g_thumbs) if (!kv.second.pending) ages.push_back({kv.second.used, kv.first});
        std::sort(ages.begin(), ages.end());
        for (size_t i = 0; i < ages.size() / 3; ++i) { SafeRelease(g_thumbs[ages[i].second].bmp); g_thumbs.erase(ages[i].second); }
    }
    Redraw();
}

// ============================================================ preview panel
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct PreviewState {
    uint64_t gen = 0;
    std::wstring path;           // what's being previewed
    bool isDir = false;
    bool loading = false;
    PreviewResult* res = nullptr;
    ID2D1Bitmap* bmp = nullptr;
    GitResult git;
    bool gitLoaded = false;
    float scroll = 0;
    bool handlerShown = false;
    D2D1_RECT_F contentRc{};
    bool quick = false;          // opened with Space
    bool reloadBitmap = false;
};
}  // namespace
static PreviewState g_pv;
static uint64_t g_pvGen = 1;
static IDWriteTextFormat* g_fMono = nullptr;

static void PreviewClear() {
    PreviewHandlerClose();
    g_pv.handlerShown = false;
    SafeRelease(g_pv.bmp);
    delete g_pv.res;
    g_pv.res = nullptr;
    g_pv.path.clear();
    g_pv.scroll = 0;
}

// What the preview shows: the focused item, or the current folder when nothing is selected
static void PreviewTarget(std::wstring& path, bool& isDir) {
    path.clear();
    isDir = false;
    if (g_tabs.empty()) return;
    Pane& t = T();
    if (t.focus >= 0 && t.focus < (int)t.view.size() && (SelectedCount(t) > 0)) {
        const Item& it = t.items[t.view[t.focus]];
        path = ItemPath(t, it);
        isDir = it.isDir();
        if (DriveView(t)) { path = it.path; isDir = true; }
    } else if (!t.path.empty() && !t.searchActive && t.tagFilter.empty()) {
        path = t.path;
        isDir = true;
    }
}

static void PreviewRefresh(bool force = false) {
    if ((!g_config.showPreview && !g_ql.open) || g_tabs.empty()) { if (!g_pv.path.empty()) PreviewClear(); return; }
    std::wstring path;
    bool isDir;
    PreviewTarget(path, isDir);
    if (!force && _wcsicmp(path.c_str(), g_pv.path.c_str()) == 0) return;
    PreviewClear();
    g_pv.path = path;
    g_pv.isDir = isDir;
    if (path.empty()) { Redraw(); return; }
    g_pv.gen = ++g_pvGen;
    g_pv.loading = true;
    g_pv.gitLoaded = false;
    if (!ArchiveOf(path).empty() && !IsArchiveFile(path)) { g_pv.loading = false; Redraw(); return; }   // inside an archive: details only
    float want = g_ql.open ? std::min(2200.0f, std::max(g_W, g_H)) : std::max(400.0f, PreviewW()) * 1.5f;
    PreviewLoadAsync(g_hwnd, g_pv.gen, path, isDir, (int)(want * g_scale));
    if (isDir) {
        GitInfoAsync(g_hwnd, g_pv.gen, path);
        // sizes of the subfolders for "what's taking space"
        if (SizesAllowed(path)) {
            std::vector<std::wstring> subs;
            for (auto& n : ListSubfolders(path, 300, true)) subs.push_back(PathJoin(path, n));
            subs.insert(subs.begin(), path);
            SizesRequest(subs);
        }
    }
    Redraw();
}

static void OnPreview(PreviewResult* r) {
    if (r->gen != g_pv.gen) { delete r; return; }
    g_pv.loading = false;
    delete g_pv.res;
    g_pv.res = r;
    SafeRelease(g_pv.bmp);
    if (r->kind == PreviewResult::Image || r->kind == PreviewResult::Thumb) g_pv.bmp = MakeBitmap(r->img);
    if (r->kind == PreviewResult::Handler) SetTimer(g_hwnd, TIMER_PREVIEW, 200, nullptr);   // host the Windows previewer
    Redraw();
}

static void OnGit(GitResult* r) {
    if (r->gen == g_pv.gen) { g_pv.git = *r; g_pv.gitLoaded = true; }
    // the breadcrumb badge for the active folder
    if (!g_tabs.empty() && _wcsicmp(r->folder.c_str(), T().path.c_str()) == 0) { g_folderGit = *r; }
    delete r;
    Redraw();
}

static void ShowHandlerNow() {
    if (!g_pv.res || g_pv.res->kind != PreviewResult::Handler || g_pv.handlerShown) return;
    D2D1_RECT_F c = g_pv.contentRc;
    if (c.right - c.left < 50 || c.bottom - c.top < 50) return;
    RECT rc{(LONG)(c.left * g_scale), (LONG)(c.top * g_scale), (LONG)(c.right * g_scale), (LONG)(c.bottom * g_scale)};
    auto toRef = [](D2D1_COLOR_F f) { return RGB((int)(f.r * 255), (int)(f.g * 255), (int)(f.b * 255)); };
    g_pv.handlerShown = PreviewHandlerShow(g_hwnd, g_pv.path, g_pv.res->handlerClsid, rc, toRef(g_theme.surface), toRef(g_theme.text));
    if (!g_pv.handlerShown) {
        // fall back to a thumbnail
        g_pv.res->kind = PreviewResult::None;
    }
    Redraw();
}

static void PreviewBitmapsDiscard() {
    // device lost: rebuild the preview bitmap from the pixels we kept
    SafeRelease(g_pv.bmp);
    if (g_pv.res && (g_pv.res->kind == PreviewResult::Image || g_pv.res->kind == PreviewResult::Thumb)) g_pv.reloadBitmap = true;
}

static void TogglePreview() {
    g_config.showPreview = !g_config.showPreview;
    g_pv.quick = false;
    ConfigSave();
    PreviewRefresh(true);
    Redraw();
}

static void PreviewReleaseForEject() {
    PreviewHandlerClose();
    g_pv.handlerShown = false;
}

static void QuickLookShow(bool on) {
    if (on == g_ql.open) return;
    Pane& t = T();
    if (on) {
        if (t.view.empty()) return;
        if (t.focus < 0) t.focus = 0;
        if (SelectedCount(t) == 0) SelectOnly(t, t.focus);
    }
    g_ql.open = on;
    g_ql.openedAt = on ? GetTickCount() : 0;
    PreviewHandlerClose();
    g_pv.handlerShown = false;
    PreviewRefresh(true);
    Redraw();
}

static void QuickPreview() { QuickLookShow(!g_ql.open); }   // Space

static void QuickLookStep(int d) {
    Pane& t = T();
    if (t.view.empty()) return;
    int to = std::clamp((t.focus < 0 ? 0 : t.focus) + d, 0, (int)t.view.size() - 1);
    if (to == t.focus && SelectedCount(t) == 1) return;
    PreviewHandlerClose();
    g_pv.handlerShown = false;
    MoveFocus(t, to, false, false);
    PreviewRefresh(true);
    Redraw();
}

static void PreviewScroll(int delta) {
    g_pv.scroll = std::max(0.0f, g_pv.scroll - delta / 120.0f * 60);
    Redraw();
}

static void PreviewButton(int idx) {
    if (g_pv.path.empty()) return;
    if (idx == 0) {
        if (g_pv.isDir) Navigate(T(), g_pv.path);
        else { std::wstring target; if (!OpenItem(g_hwnd, g_pv.path, &target)) Navigate(T(), target); }
    } else if (idx == 1) {
        std::wstring folder = g_pv.isDir ? g_pv.path : PathParent(g_pv.path);
        EnsureSplit();
        Navigate(OtherPane(), folder, true, g_pv.isDir ? L"" : PathLeaf(g_pv.path));
        WatchActive();
    } else if (idx == 2) {
        SizesRequest({g_pv.path}, true);
    }
    Redraw();
}

static void PaintPreview(const D2D1_RECT_F& area) {
    g_cv.Fill(area, SidebarColor());
    D2D1_RECT_F split = R(area.left - 3, area.top, area.left + 3, area.bottom);
    AddZone(ZPreviewSplitter, -1, split);
    g_cv.Fill(R(area.left - 0.5f, area.top, area.left + 0.5f, area.bottom),
              Hot(ZPreviewSplitter) || g_drag == Drag::PreviewSplit ? Alpha(g_theme.accent, 0.7f) : g_theme.divider);
    float pad = 16, x0 = area.left + pad, x1 = area.right - pad;
    float y = area.top + pad - g_pv.scroll;
    g_rt->PushAxisAlignedClip(R(area.left + 1, area.top, area.right, area.bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    if (g_pv.path.empty()) {
        g_cv.Text(L"Select a file to preview it", g_fCenter, R(x0, area.top + 60, x1, area.top + 90), g_theme.subtext);
        g_rt->PopAxisAlignedClip();
        if (PreviewHandlerActive()) PreviewHandlerClose();
        return;
    }
    const PreviewResult* r = g_pv.res;
    if (g_pv.reloadBitmap && r) { g_pv.reloadBitmap = false; g_pv.bmp = MakeBitmap(r->img); }
    // ---- visual
    float visH = std::min((x1 - x0) * 0.85f, (area.bottom - area.top) * 0.55f);
    D2D1_RECT_F vis = R(x0, y, x1, y + visH);
    bool handler = r && r->kind == PreviewResult::Handler;
    if (handler) {
        vis.bottom = y + (area.bottom - area.top) * 0.62f;
        g_cv.FillRound(vis, 8, g_theme.surface);
        g_pv.contentRc = vis;
        if (g_pv.handlerShown) {
            RECT rc{(LONG)(vis.left * g_scale), (LONG)(vis.top * g_scale), (LONG)(vis.right * g_scale), (LONG)(vis.bottom * g_scale)};
            PreviewHandlerMove(rc);
        } else {
            g_cv.Text(L"Loading preview…", g_fCenter, vis, g_theme.subtext);
        }
        y = vis.bottom + 14;
    } else if (g_pv.bmp) {
        D2D1_SIZE_F bs = g_pv.bmp->GetSize();
        float k = std::min((vis.right - vis.left) / bs.width, (vis.bottom - vis.top) / bs.height);
        k = std::min(k, 1.0f);
        float w = bs.width * k, h = bs.height * k;
        float cx = (vis.left + vis.right) / 2;
        D2D1_RECT_F img = R(cx - w / 2, vis.top, cx + w / 2, vis.top + h);
        g_rt->DrawBitmap(g_pv.bmp, img, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        y = img.bottom + 14;
    } else if (r && r->kind == PreviewResult::Text) {
        // code / text: first part of the file in a monospace box
        float boxH = std::max(160.0f, (area.bottom - area.top) * 0.6f);
        D2D1_RECT_F box = R(x0, y, x1, y + boxH);
        g_cv.FillRound(box, 8, g_theme.surface);
        if (!g_fMono) g_fMono = Format(MonoFont(), 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false, true);
        g_rt->PushAxisAlignedClip(R(box.left + 2, box.top + 2, box.right - 2, box.bottom - 2), D2D1_ANTIALIAS_MODE_ALIASED);
        std::wstring shown = r->text.substr(0, 12000);
        g_cv.br->SetColor(g_theme.text);
        if (g_fMono) {
            IDWriteTextLayout* lay = nullptr;
            dw->CreateTextLayout(shown.c_str(), (UINT32)shown.size(), g_fMono, box.right - box.left - 20, 100000, &lay);
            if (lay) {
                lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                g_rt->DrawTextLayout(D2D1::Point2F(box.left + 10, box.top + 8), lay, g_cv.br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                lay->Release();
            }
        }
        g_rt->PopAxisAlignedClip();
        y = box.bottom + 14;
    } else {
        // big icon
        float isz = 96;
        int icon = -1;
        Pane& t = T();
        if (t.focus >= 0 && t.focus < (int)t.view.size()) icon = t.items[t.view[t.focus]].icon;
        if (g_pv.isDir && _wcsicmp(g_pv.path.c_str(), t.path.c_str()) == 0) icon = FolderIconIndex();
        ID2D1Bitmap* tb = ThumbFor(g_pv.path, (int)(isz * g_scale));
        float cx = (x0 + x1) / 2;
        D2D1_RECT_F ir = R(cx - isz / 2, y + 10, cx + isz / 2, y + 10 + isz);
        if (tb) g_rt->DrawBitmap(tb, ir, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        else DrawItemIcon(icon, ir.left, (ir.top + ir.bottom) / 2, isz);
        if (g_pv.loading) g_cv.Text(L"Loading…", g_fCenter, R(x0, ir.bottom + 4, x1, ir.bottom + 24), g_theme.subtext);
        y = ir.bottom + 30;
    }
    // ---- name + details
    g_cv.Text(PathLeaf(g_pv.path), g_fEmpty, R(x0, y, x1, y + 26), g_theme.text);
    y += 32;
    auto row = [&](const std::wstring& k, const std::wstring& v) {
        if (v.empty()) return;
        g_cv.Text(k, g_fSmall, R(x0, y, x0 + 92, y + 22), g_theme.subtext);
        g_cv.Text(v, g_fSmall, R(x0 + 96, y, x1, y + 22), g_theme.text);
        y += 22;
    };
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    bool haveAttrs = GetFileAttributesExW(g_pv.path.c_str(), GetFileExInfoStandard, &fa) != FALSE;
    FolderSize fs;
    bool sized = g_pv.isDir && SizesGet(g_pv.path, fs) && fs.done;
    if (g_pv.isDir) {
        if (sized) row(L"Size", FormatSize(fs.bytes) + L"  (" + WithCommas(fs.files) + L" files, " + WithCommas(fs.folders) + L" folders)");
        else if (SizesAllowed(g_pv.path)) row(L"Size", L"Calculating…");
        if (r && r->kind == PreviewResult::Folder) row(L"Contains", WithCommas(r->files) + L" files, " + WithCommas(r->folders) + L" folders");
    } else if (haveAttrs) {
        row(L"Size", FormatSize(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) + L"  (" +
                         WithCommas(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) + L" bytes)");
    }
    if (r && r->imgW) row(L"Dimensions", std::to_wstring(r->imgW) + L" × " + std::to_wstring(r->imgH));
    if (haveAttrs) {
        row(L"Modified", FormatDate(fa.ftLastWriteTime));
        row(L"Created", FormatDate(fa.ftCreationTime));
    }
    std::wstring tg = TagOf(g_pv.path);
    if (const TagDef* td = TagDefById(tg)) row(L"Tag", td->name);
    row(L"Location", PathParent(g_pv.path).empty() ? g_pv.path : PathParent(g_pv.path));
    if (r && r->kind == PreviewResult::Text && r->truncated) row(L"Preview", L"First part of the file");
    // ---- git
    if (g_pv.isDir && g_pv.gitLoaded && g_pv.git.isRepo) {
        y += 8;
        g_cv.Text(L"GIT", g_fSection, R(x0, y, x1, y + 22), g_theme.subtext);
        y += 24;
        row(L"Branch", g_pv.git.branch);
        if (g_pv.git.changed < 0) row(L"Status", L"Install Git to see changes");
        else if (g_pv.git.changed == 0 && g_pv.git.untracked == 0) row(L"Status", L"Clean");
        else row(L"Status", std::to_wstring(g_pv.git.changed) + L" changed" + (g_pv.git.untracked ? L", " + std::to_wstring(g_pv.git.untracked) + L" untracked" : L""));
        if (g_pv.git.ahead || g_pv.git.behind) row(L"Remote", std::to_wstring(g_pv.git.ahead) + L" ahead, " + std::to_wstring(g_pv.git.behind) + L" behind");
        if (_wcsicmp(g_pv.git.root.c_str(), g_pv.path.c_str()) != 0) row(L"Repo", g_pv.git.root);
    }
    // ---- what's taking space
    if (g_pv.isDir && SizesAllowed(g_pv.path)) {
        std::vector<std::pair<uint64_t, std::wstring>> subs;
        bool pending = false;
        for (auto& n : ListSubfolders(g_pv.path, 300, true)) {
            FolderSize s2;
            if (SizesGet(PathJoin(g_pv.path, n), s2) && s2.done) subs.push_back({s2.bytes, n});
            else pending = true;
        }
        std::sort(subs.begin(), subs.end(), [](auto& a, auto& b) { return a.first > b.first; });
        if (!subs.empty() || pending) {
            y += 8;
            g_cv.Text(L"WHAT'S TAKING SPACE", g_fSection, R(x0, y, x1, y + 22), g_theme.subtext);
            y += 26;
            uint64_t top = subs.empty() ? 1 : std::max<uint64_t>(1, subs[0].first);
            for (size_t i = 0; i < subs.size() && i < 8; ++i) {
                g_cv.Text(subs[i].second, g_fSmall, R(x0, y, x1 - 70, y + 18), g_theme.text);
                g_cv.Text(FormatSize(subs[i].first), g_fSmallRight, R(x1 - 80, y, x1, y + 18), g_theme.subtext);
                D2D1_RECT_F bar = R(x0, y + 19, x1, y + 23);
                g_cv.FillRound(bar, 2, g_theme.surfaceStrong);
                g_cv.FillRound(R(bar.left, bar.top, bar.left + (bar.right - bar.left) * std::max(0.01f, (float)((double)subs[i].first / top)), bar.bottom), 2,
                               g_theme.accent);
                y += 30;
            }
            if (pending) { g_cv.Text(L"Measuring…", g_fSmall, R(x0, y, x1, y + 18), g_theme.subtext); y += 22; }
        }
    }
    // ---- buttons
    y += 12;
    const wchar_t* labels[] = {L"Open", L"Open in other pane"};
    float bx = x0;
    for (int i = 0; i < 2; ++i) {
        float w = MeasureWidth(labels[i], g_fCenter) + 28;
        D2D1_RECT_F b = R(bx, y, bx + w, y + 32);
        AddZone(ZPreviewButton, i, b);
        bool hot = Hot(ZPreviewButton, i);
        if (i == 0) g_cv.FillRound(b, 16, hot ? Mix(g_theme.accent, D2D1::ColorF(1, 1, 1, 1), 0.12f) : g_theme.accent);
        else { g_cv.FillRound(b, 16, hot ? g_theme.surfaceStrong : g_theme.surface); g_cv.StrokeRound(b, 16, g_theme.divider); }
        g_cv.Text(labels[i], g_fCenter, b, i == 0 ? g_theme.onAccent : g_theme.text);
        bx += w + 8;
    }
    y += 44;
    g_rt->PopAxisAlignedClip();
    float contentH = y + g_pv.scroll - area.top;
    float maxS = std::max(0.0f, contentH - (area.bottom - area.top));
    if (g_pv.scroll > maxS) g_pv.scroll = maxS;
}

// ============================================================ overlays: quick look, jump to folder, toasts
static void TextHighlighted(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F base, D2D1_COLOR_F hi,
                            const std::vector<std::pair<size_t, size_t>>& ranges) {
    if (s.empty() || !f) return;
    IDWriteTextLayout* lay = nullptr;
    dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, std::max(1.0f, r.right - r.left), std::max(1.0f, r.bottom - r.top), &lay);
    if (!lay) return;
    ID2D1SolidColorBrush* hb = nullptr;
    g_rt->CreateSolidColorBrush(hi, &hb);
    for (auto& rg : ranges) {
        if (rg.first >= s.size()) continue;
        DWRITE_TEXT_RANGE tr{(UINT32)rg.first, (UINT32)std::min(rg.second, s.size() - rg.first)};
        if (hb) lay->SetDrawingEffect(hb, tr);
        lay->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, tr);
    }
    g_cv.br->SetColor(base);
    g_rt->DrawTextLayout(D2D1::Point2F(r.left, r.top), lay, g_cv.br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    SafeRelease(hb);
    lay->Release();
}

static D2D1_COLOR_F CardColor() {
    D2D1_COLOR_F c = Mix(g_theme.bg, g_theme.surface, g_theme.dark ? 0.55f : 0.0f);
    c.a = 1;
    return c;
}

static void CardShadow(const D2D1_RECT_F& r, float rad, float a) {
    for (int i = 1; i <= 4; ++i) {
        float g = i * 3.0f;
        g_cv.FillRound(R(r.left - g * 0.6f, r.top - g * 0.2f + i, r.right + g * 0.6f, r.bottom + g), rad + g, Rgb(0x000000, 0.06f * a));
    }
}

static void PaintQuickContent(const D2D1_RECT_F& box) {
    const PreviewResult* r = g_pv.res;
    if (g_pv.reloadBitmap && r) { g_pv.reloadBitmap = false; g_pv.bmp = MakeBitmap(r->img); }
    bool handler = r && r->kind == PreviewResult::Handler;
    if (handler) {
        g_cv.FillRound(box, 8, g_theme.surface);
        g_pv.contentRc = box;
        if (g_pv.handlerShown) {
            RECT rc{(LONG)(box.left * g_scale), (LONG)(box.top * g_scale), (LONG)(box.right * g_scale), (LONG)(box.bottom * g_scale)};
            PreviewHandlerMove(rc);
        } else {
            g_cv.Text(L"Loading preview…", g_fCenter, R(box.left, (box.top + box.bottom) / 2 - 10, box.right, (box.top + box.bottom) / 2 + 10), g_theme.subtext);
        }
        return;
    }
    if (g_pv.bmp) {
        D2D1_SIZE_F bs = g_pv.bmp->GetSize();
        float k = std::min((box.right - box.left) / bs.width, (box.bottom - box.top) / bs.height);
        k = std::min(k, 2.0f);
        float w = bs.width * k, h = bs.height * k;
        float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
        g_rt->DrawBitmap(g_pv.bmp, R(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    if (r && r->kind == PreviewResult::Text) {
        g_cv.FillRound(box, 8, g_theme.surface);
        static IDWriteTextFormat* mono = nullptr;
        if (!mono) mono = Format(MonoFont(), 13, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false, true);
        g_rt->PushAxisAlignedClip(R(box.left + 2, box.top + 2, box.right - 2, box.bottom - 2), D2D1_ANTIALIAS_MODE_ALIASED);
        std::wstring shown = r->text.substr(0, 20000);
        IDWriteTextLayout* lay = nullptr;
        if (mono) dw->CreateTextLayout(shown.c_str(), (UINT32)shown.size(), mono, box.right - box.left - 28, 100000, &lay);
        if (lay) {
            lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            g_cv.br->SetColor(g_theme.text);
            g_rt->DrawTextLayout(D2D1::Point2F(box.left + 14, box.top + 12), lay, g_cv.br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            lay->Release();
        }
        g_rt->PopAxisAlignedClip();
        return;
    }
    // no visual preview: a big icon or thumbnail and a hint
    float isz = std::min(160.0f, (box.bottom - box.top) * 0.4f);
    float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2 - 20;
    int icon = -1;
    Pane& t = T();
    if (t.focus >= 0 && t.focus < (int)t.view.size()) icon = t.items[t.view[t.focus]].icon;
    ID2D1Bitmap* tb = g_pv.isDir ? nullptr : ThumbFor(g_pv.path, (int)(isz * g_scale));
    D2D1_RECT_F ir = R(cx - isz / 2, cy - isz / 2, cx + isz / 2, cy + isz / 2);
    if (tb) {
        D2D1_SIZE_F bs = tb->GetSize();
        float k = std::min(isz / bs.width, isz / bs.height);
        g_rt->DrawBitmap(tb, R(cx - bs.width * k / 2, cy - bs.height * k / 2, cx + bs.width * k / 2, cy + bs.height * k / 2), 1.0f,
                         D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
        DrawItemIcon(icon, ir.left, cy, isz);
    }
    std::wstring hint = g_pv.loading ? L"Loading…" : g_pv.isDir ? L"Enter opens this folder" : L"No preview for this kind of file — Enter opens it";
    g_cv.Text(hint, g_fCenter, R(box.left, ir.bottom + 16, box.right, ir.bottom + 40), g_theme.subtext);
}

static void PaintQuickLook() {
    float a = Since(g_ql.openedAt, 170);
    D2D1_RECT_F all = R(0, 0, g_W, g_H);
    g_cv.Fill(all, Rgb(0x000000, 0.50f * a));
    AddZone(ZOverlay, 0, all);
    float m = std::min(72.0f, g_W * 0.06f);
    D2D1_RECT_F card = R(m, kTitleH + 14, g_W - m, g_H - 16);
    if (card.right - card.left < 300 || card.bottom - card.top < 200) card = R(10, 10, g_W - 10, g_H - 10);
    float lift = (1 - a) * 14;
    card.top += lift;
    card.bottom += lift;
    PushFade(R(0, 0, g_W, g_H), a);
    CardShadow(card, 14, 1);
    g_cv.FillRound(card, 14, CardColor());
    AddZone(ZNone, -1, card);
    Pane& t = T();
    // header: name, position, open + close
    std::wstring name = g_pv.path.empty() ? L"" : PathLeaf(g_pv.path);
    std::wstring pos = t.focus >= 0 ? std::to_wstring(t.focus + 1) + L" of " + WithCommas(t.view.size()) : L"";
    D2D1_RECT_F close = R(card.right - 46, card.top + 10, card.right - 12, card.top + 42);
    D2D1_RECT_F open = R(close.left - 84, card.top + 12, close.left - 8, card.top + 40);
    g_cv.Text(name, g_fEmpty, R(card.left + 20, card.top + 10, open.left - 110, card.top + 42), g_theme.text);
    g_cv.Text(pos, g_fSmallRight, R(open.left - 110, card.top + 10, open.left - 12, card.top + 42), g_theme.subtext);
    AddZone(ZQlOpen, 0, open);
    g_cv.FillRound(open, 14, Hot(ZQlOpen) ? Mix(g_theme.accent, Rgb(0xFFFFFF), 0.12f) : g_theme.accent);
    g_cv.Text(L"Open", g_fCenter, open, g_theme.onAccent);
    AddZone(ZQlClose, 0, close);
    if (Hot(ZQlClose)) g_cv.FillRound(close, 6, g_theme.hover);
    g_cv.Glyph(0xE711, g_fIcon, close, g_theme.subtext);
    // content
    D2D1_RECT_F box = R(card.left + 20, card.top + 54, card.right - 20, card.bottom - 46);
    g_rt->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_ALIASED);
    if (!g_pv.path.empty()) PaintQuickContent(box);
    g_rt->PopAxisAlignedClip();
    // footer: details in one line
    std::wstring det;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!g_pv.path.empty() && GetFileAttributesExW(g_pv.path.c_str(), GetFileExInfoStandard, &fa)) {
        if (!g_pv.isDir) det = FormatSize(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
        if (g_pv.res && g_pv.res->imgW) det += (det.empty() ? L"" : L"   ·   ") + std::to_wstring(g_pv.res->imgW) + L" × " + std::to_wstring(g_pv.res->imgH);
        det += (det.empty() ? L"" : L"   ·   ") + std::wstring(L"Modified ") + FormatDate(fa.ftLastWriteTime);
        det += L"   ·   " + PathParent(g_pv.path);
    }
    g_cv.Text(det, g_fSmall, R(card.left + 20, card.bottom - 40, card.right - 260, card.bottom - 12), g_theme.subtext);
    g_cv.Text(L"← → flip   ·   Enter open   ·   Esc close", g_fSmallRight, R(card.right - 330, card.bottom - 40, card.right - 20, card.bottom - 12),
              Alpha(g_theme.subtext, 0.75f));
    // flip buttons on the card edges
    float cy = (box.top + box.bottom) / 2;
    for (int k = 0; k < 2; ++k) {
        bool prev = k == 0;
        bool enabled = prev ? t.focus > 0 : t.focus + 1 < (int)t.view.size();
        if (!enabled) continue;
        float cx = prev ? card.left - m / 2 : card.right + m / 2;
        if (m < 40) cx = prev ? card.left + 30 : card.right - 30;
        D2D1_RECT_F b = R(cx - 20, cy - 20, cx + 20, cy + 20);
        ZoneKind zk = prev ? ZQlPrev : ZQlNext;
        AddZone(zk, 0, b);
        g_cv.Circle(cx, cy, 20, Hot(zk) ? Alpha(g_theme.text, 0.30f) : Alpha(CardColor(), 0.92f));
        g_cv.Glyph(prev ? 0xE76B : 0xE76C, g_fIcon, b, g_theme.text);
    }
    PopFade();
}

static void PaintJump() {
    float a = Since(g_jump.openedAt, 150);
    D2D1_RECT_F all = R(0, 0, g_W, g_H);
    g_cv.Fill(all, Rgb(0x000000, 0.30f * a));
    AddZone(ZOverlay, 1, all);
    float w = std::min(680.0f, g_W - 40);
    float x = (g_W - w) / 2, top = kTitleH + 22 - (1 - a) * 10;
    float rowH = 50, inputH = 54, footH = 34;
    int rows = std::max(1, (int)g_jump.hits.size());
    D2D1_RECT_F card = R(x, top, x + w, top + inputH + rows * rowH + footH + 8);
    PushFade(all, a);
    CardShadow(card, 12, 1);
    g_cv.FillRound(card, 12, CardColor());
    g_cv.StrokeRound(card, 12, g_theme.divider, 1);
    AddZone(ZNone, -1, card);
    // input
    g_cv.Glyph(0xE8DA, g_fIcon, R(card.left + 14, card.top, card.left + 40, card.top + inputH), g_theme.accent);
    D2D1_RECT_F ib = R(card.left + 48, card.top + 8, card.right - 16, card.top + inputH - 8);
    if (g_jump.input.text.empty())
        g_cv.Text(L"Jump to a folder — type part of its name, e.g. \"smi bid\"", g_fUi, ib, Alpha(g_theme.subtext, 0.8f));
    g_jump.input.Draw(g_cv, g_fInput, ib, g_theme.text, Alpha(g_theme.accent, 0.35f), g_theme.text, g_focus == Focus::Jump);
    g_cv.Fill(R(card.left + 12, card.top + inputH, card.right - 12, card.top + inputH + 0.5f), g_theme.divider);
    float y = card.top + inputH + 4;
    int folderIcon = FolderIconIndex();
    if (g_jump.hits.empty()) {
        std::wstring msg = g_jump.input.text.empty() ? L"Folders you open show up here, most used first"
                                                     : L"No folder you've visited matches — Enter tries it as a path";
        g_cv.Text(msg, g_fUi, R(card.left + 24, y, card.right - 16, y + rowH), g_theme.subtext);
    }
    for (int i = 0; i < (int)g_jump.hits.size(); ++i) {
        const JumpHit& h = g_jump.hits[i];
        D2D1_RECT_F row = R(card.left + 6, y, card.right - 6, y + rowH - 2);
        AddZone(ZJumpItem, i, row);
        bool sel = i == g_jump.sel;
        if (sel) {
            g_cv.FillRound(row, 8, Alpha(g_theme.accent, 0.16f));
            g_cv.FillRound(R(row.left, row.top + 12, row.left + 3, row.bottom - 12), 1.5f, g_theme.accent);
        } else if (Hot(ZJumpItem, i)) {
            g_cv.FillRound(row, 8, g_theme.hover);
        }
        bool root = h.path.size() <= 3;
        int icon = folderIcon;
        if (root) for (auto& d : g_drives) if (_wcsicmp(d.root.c_str(), h.path.c_str()) == 0) icon = d.icon;
        DrawItemIcon(icon, row.left + 14, (row.top + row.bottom) / 2, 20);
        std::wstring leaf = root ? (g_driveNames.count(h.path) ? g_driveNames[h.path] : h.path) : PathLeaf(h.path);
        std::wstring parent = root ? h.path : PathParent(h.path);
        auto hl = JumpHighlights(h.path, g_jump.input.text);
        size_t leafStart = root ? std::wstring::npos : h.path.size() - leaf.size();
        std::vector<std::pair<size_t, size_t>> hlLeaf, hlParent;
        for (auto& rg : hl) {
            if (leafStart != std::wstring::npos && rg.first >= leafStart) hlLeaf.push_back({rg.first - leafStart, rg.second});
            else if (rg.first < parent.size()) hlParent.push_back(rg);
        }
        float tx = row.left + 46, tr = row.right - (h.pinned ? 70 : 16);
        TextHighlighted(leaf, g_fUiSemi, R(tx, row.top + 5, tr, row.top + 26), g_theme.text, g_theme.accent, hlLeaf);
        TextHighlighted(parent, g_fSmall, R(tx, row.top + 26, tr, row.bottom - 2), g_theme.subtext, g_theme.accent, hlParent);
        if (h.pinned) g_cv.Text(L"pinned", g_fSmallRight, R(row.right - 70, row.top, row.right - 14, row.bottom), Alpha(g_theme.subtext, 0.7f));
        y += rowH;
    }
    g_cv.Text(L"↑↓ choose   ·   Enter open   ·   Ctrl+Enter new tab   ·   Shift+Enter other pane   ·   Esc close", g_fSmall,
              R(card.left + 20, card.bottom - footH, card.right - 16, card.bottom - 6), Alpha(g_theme.subtext, 0.75f));
    PopFade();
}

static void PaintToasts() {
    if (g_toasts.empty()) return;
    DWORD now = GetTickCount();
    float w = std::min(380.0f, g_W - 40), h = 82;
    float right = g_W - 14 - (g_queueOpen ? std::min(460.0f, g_W - 40) + 12 : 0);
    float bottom = g_H - StatusH() - 12;
    for (int i = (int)g_toasts.size() - 1; i >= 0; --i) {
        Toast& to = g_toasts[i];
        float in = Since(to.born, 240);
        DWORD age = now - to.born;
        float out = age > kToastLife - 300 ? std::max(0.0f, (kToastLife - age) / 300.0f) : 1.0f;
        float a = std::min(in, out);
        float slide = (1 - in) * 40;
        D2D1_RECT_F card = R(right - w + slide, bottom - h, right + slide, bottom);
        PushFade(R(card.left - 20, card.top - 20, card.right + 20, card.bottom + 20), a);
        CardShadow(card, 10, 0.8f);
        g_cv.FillRound(card, 10, CardColor());
        g_cv.StrokeRound(card, 10, g_theme.divider, 1);
        AddZone(ZToast, to.id, card);
        D2D1_COLOR_F c = to.problem ? Rgb(0xF5A524) : Rgb(0x30A46C);
        g_cv.Circle(card.left + 26, card.top + 26, 13, Alpha(c, 0.2f));
        // check mark or "!"
        g_cv.br->SetColor(c);
        if (to.problem) {
            g_rt->DrawLine(D2D1::Point2F(card.left + 26, card.top + 19), D2D1::Point2F(card.left + 26, card.top + 28), g_cv.br, 2.0f);
            g_cv.Circle(card.left + 26, card.top + 32.5f, 1.4f, c);
        } else {
            g_rt->DrawLine(D2D1::Point2F(card.left + 20, card.top + 26.5f), D2D1::Point2F(card.left + 24.5f, card.top + 31), g_cv.br, 2.0f);
            g_rt->DrawLine(D2D1::Point2F(card.left + 24.5f, card.top + 31), D2D1::Point2F(card.left + 32.5f, card.top + 21.5f), g_cv.br, 2.0f);
        }
        g_cv.Text(to.title, g_fUiSemi, R(card.left + 50, card.top + 10, card.right - 40, card.top + 32), g_theme.text);
        g_cv.Text(to.body, g_fSmall, R(card.left + 50, card.top + 32, card.right - 14, card.top + 50), g_theme.subtext);
        D2D1_RECT_F act = R(card.left + 50, card.bottom - 30, card.left + 50 + MeasureWidth(L"Open folder", g_fSmall) + 22, card.bottom - 8);
        AddZone(ZToastAction, to.id, act);
        g_cv.FillRound(act, 11, Hot(ZToastAction, to.id) ? Alpha(g_theme.accent, 0.3f) : Alpha(g_theme.accent, 0.16f));
        g_cv.Text(L"Open folder", g_fSmall, R(act.left + 11, act.top, act.right - 6, act.bottom), g_theme.text);
        D2D1_RECT_F x = R(card.right - 32, card.top + 8, card.right - 8, card.top + 32);
        AddZone(ZToastClose, to.id, x);
        if (Hot(ZToastClose, to.id)) g_cv.FillRound(x, 5, g_theme.hover);
        g_cv.Glyph(0xE711, g_fIconSmall, x, g_theme.subtext);
        PopFade();
        bottom -= h + 10;
    }
}

static bool OverlayOpen() { return g_ql.open || g_jump.open || g_pal.open || g_tour.open; }

static void PaintHoverPreview() {
    if (!g_hpv.shown || g_hpv.pane < 0 || g_hpv.pane >= SplitCount(g_split) || OverlayOpen()) return;
    Pane& t = PaneAt(g_hpv.pane);
    if (g_hpv.row < 0 || g_hpv.row >= (int)t.view.size() || DriveView(t)) return;
    const Item& it = t.items[t.view[g_hpv.row]];
    std::wstring path = ItemPath(t, it);
    float a = Since(g_hpv.shownAt, 140);
    float w = 272;
    ID2D1Bitmap* thumb = it.isDir() || !t.archive.empty() ? nullptr : ThumbFor(path, (int)(256 * g_scale));
    float thumbH = 0, tw = 0;
    if (thumb) {
        D2D1_SIZE_F bs = thumb->GetSize();
        float k = std::min((w - 20) / bs.width, 176.0f / bs.height);
        tw = bs.width * k;
        thumbH = bs.height * k;
    }
    std::wstring details;
    if (it.isDir()) {
        bool ok = false;
        uint64_t b = DirSize(t, it, ok);
        details = ok ? L"Folder  \x00B7  " + FormatSize(b) : L"Folder";
    } else {
        details = FormatSize(it.size) + L"  \x00B7  " + (it.type >= 0 && it.type < (int)t.types.size() ? t.types[it.type] : L"File");
    }
    std::wstring when = L"Modified " + FormatDate(it.modified);
    float h = 12 + (thumb ? thumbH + 10 : 0) + 22 + 18 + 18 + 10;
    float x = (float)g_hpv.at.x + 16, y = (float)g_hpv.at.y + 20;
    if (x + w > g_W - 8) x = std::max(8.0f, (float)g_hpv.at.x - w - 12);
    if (y + h > g_H - 8) y = std::max(kTitleH + 4.0f, (float)g_hpv.at.y - h - 10);
    D2D1_RECT_F card = R(x, y + (1 - a) * 6, x + w, y + h + (1 - a) * 6);
    PushFade(R(card.left - 24, card.top - 24, card.right + 24, card.bottom + 30), a);
    CardShadow(card, 10, 0.8f);
    g_cv.FillRound(card, 10, CardColor());
    g_cv.StrokeRound(card, 10, g_theme.divider, 1);
    float cy = card.top + 12;
    if (thumb) {
        float cx = (card.left + card.right) / 2;
        g_rt->DrawBitmap(thumb, R(cx - tw / 2, cy, cx + tw / 2, cy + thumbH), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        cy += thumbH + 10;
    }
    g_cv.Text(DisplayName(it), g_fUiSemi, R(card.left + 12, cy, card.right - 12, cy + 22), g_theme.text);
    cy += 22;
    g_cv.Text(details, g_fSmall, R(card.left + 12, cy, card.right - 12, cy + 18), g_theme.subtext);
    cy += 18;
    g_cv.Text(when, g_fSmall, R(card.left + 12, cy, card.right - 12, cy + 18), g_theme.subtext);
    PopFade();
}

static void PaintOverlays() {
    if (g_ql.open) { g_overlayZoneStart = g_zones.size(); PaintQuickLook(); }
    else if (g_jump.open) { g_overlayZoneStart = g_zones.size(); PaintJump(); }
    else if (g_pal.open) { g_overlayZoneStart = g_zones.size(); PaintPalette(); }
    if (g_tour.open) { g_overlayZoneStart = g_zones.size(); PaintTour(); }
}

// ---- toasts + the "transfer finished" chime
static void ShowToast(const std::wstring& title, const std::wstring& body, const std::wstring& folder, bool problem) {
    Toast t;
    t.id = g_toastNext++;
    t.title = title;
    t.body = body;
    t.folder = folder;
    t.problem = problem;
    t.born = GetTickCount();
    g_toasts.push_back(t);
    if (g_toasts.size() > 3) g_toasts.erase(g_toasts.begin());
    SetTimer(g_hwnd, TIMER_TOAST, 250, nullptr);
    AnimKick(260);
    Redraw();
}

static void ExpireToasts() {
    DWORD now = GetTickCount();
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(g_hwnd, &pt);
    bool hovering = g_hotKind == ZToast || g_hotKind == ZToastAction || g_hotKind == ZToastClose;
    for (auto& t : g_toasts) if (hovering && now - t.born > kToastLife - 1500) t.born = now - (kToastLife - 1500);   // hovering keeps them
    g_toasts.erase(std::remove_if(g_toasts.begin(), g_toasts.end(), [&](const Toast& t) { return now - t.born >= kToastLife; }), g_toasts.end());
    if (g_toasts.empty()) KillTimer(g_hwnd, TIMER_TOAST);
    Redraw();
}

// A soft two-note chime, made in memory (no sound files to ship)
static void PlayChime(bool problem) {
    static std::vector<uint8_t> wav[2];
    std::vector<uint8_t>& buf = wav[problem ? 1 : 0];
    if (buf.empty()) {
        const int rate = 44100;
        const double len = 1.1;
        int n = (int)(rate * len);
        std::vector<int16_t> pcm(n, 0);
        struct Note { double f, start; };
        Note ok[] = {{880.0, 0.0}, {1318.5, 0.12}};
        Note bad[] = {{659.3, 0.0}, {523.3, 0.16}};
        Note* notes = problem ? bad : ok;
        for (int k = 0; k < 2; ++k) {
            for (int i = 0; i < n; ++i) {
                double t = i / (double)rate - notes[k].start;
                if (t < 0) continue;
                double env = std::min(1.0, t / 0.006) * std::exp(-t / 0.22);
                double v = std::sin(2 * 3.14159265358979 * notes[k].f * t) + 0.18 * std::sin(2 * 3.14159265358979 * notes[k].f * 2 * t);
                int s = pcm[i] + (int)(v * env * 0.20 * 32767);
                pcm[i] = (int16_t)std::clamp(s, -32767, 32767);
            }
        }
        uint32_t dataBytes = (uint32_t)(pcm.size() * 2);
        auto put32 = [&](uint32_t v) { for (int b = 0; b < 4; ++b) buf.push_back((uint8_t)(v >> (8 * b))); };
        auto put16 = [&](uint16_t v) { buf.push_back((uint8_t)v); buf.push_back((uint8_t)(v >> 8)); };
        auto tag = [&](const char* s4) { for (int b = 0; b < 4; ++b) buf.push_back((uint8_t)s4[b]); };
        tag("RIFF"); put32(36 + dataBytes); tag("WAVE");
        tag("fmt "); put32(16); put16(1); put16(1); put32(rate); put32(rate * 2); put16(2); put16(16);
        tag("data"); put32(dataBytes);
        const uint8_t* p = reinterpret_cast<const uint8_t*>(pcm.data());
        buf.insert(buf.end(), p, p + dataBytes);
    }
    PlaySoundW(reinterpret_cast<LPCWSTR>(buf.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ============================================================ toggles, updates, saved searches
static void ToggleDual() {
    bool on = !DualMode();
    if (!on)   // comparing needs both panes
        for (auto& tb : g_tabs) if (tb.compare) { tb.compare = false; ComputeCompare(tb); }
    SetSplitOn(on);
    SetStatus(on ? L"Split screen   ·   Tab moves between panes   ·   Ctrl+Shift+\\ splits again   ·   View \x25B8 Split screen for more layouts"
                 : L"One pane   ·   Ctrl+\\ brings the split back");
}

static void ToggleGrid() {
    Pane& t = T();
    t.viewMode = t.viewMode == ViewGrid ? ViewList : ViewGrid;
    SaveFolderView(t);
    EnsureVisible(t, t.focus);
    Redraw();
}

static void OpenSettings(int page) { SettingsOpen(page); }

static void RunSavedSearch(int idx, bool newTab) {
    if (idx < 0 || idx >= (int)g_config.savedSearches.size()) return;
    SavedSearch ss = g_config.savedSearches[idx];
    if (newTab) AddTab(ss.root, true, g_active + 1);
    Pane& t = T();
    if (_wcsicmp(t.path.c_str(), ss.root.c_str()) != 0) Navigate(t, ss.root);
    t.filter.SetText(ss.query);
    StartSearch(t, ss.query);
}

static void SaveCurrentSearch() {
    Pane& t = T();
    if (!t.searchActive) return;
    std::wstring name = t.searchQuery;
    if (!PromptText(g_hwnd, L"Save search", L"Name for this saved search (it appears in the sidebar):", name) || name.empty()) return;
    g_config.savedSearches.push_back({name, t.path, t.searchQuery});
    ConfigSave();
    SetStatus(L"Saved \"" + name + L"\" to the sidebar");
}

static void OnUpdateStatus() {
    updater::Status st = updater::Get();
    if (g_manualUpdateCheck) {
        if (st.state == updater::State::UpToDate) { SetStatus(L"Strata " STRATA_VERSION L" is up to date"); g_manualUpdateCheck = false; }
        else if (st.state == updater::State::Error) { SetStatus(L"Update check failed: " + st.message); g_manualUpdateCheck = false; }
        else if (st.state == updater::State::Available) g_manualUpdateCheck = false;
    }
    if (st.state == updater::State::Ready && g_installWhenReady) { g_installWhenReady = false; AutoUpdateInstallNow(true); }
    SettingsOnUpdateStatus();
    Redraw();
}

static std::wstring PlainNotes(const std::wstring& md) {
    std::wstring out;
    size_t i = 0;
    while (i < md.size()) {
        size_t nl = md.find(L'\n', i);
        std::wstring line = md.substr(i, nl == std::wstring::npos ? std::wstring::npos : nl - i);
        i = nl == std::wstring::npos ? md.size() : nl + 1;
        while (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t k = 0;
        while (k < line.size() && line[k] == L'#') ++k;
        if (k) line = line.substr(std::min(line.size(), k + 1));
        if (line.size() > 1 && (line[0] == L'-' || line[0] == L'*') && line[1] == L' ') line = L"\x2022 " + line.substr(2);
        std::wstring clean;
        for (wchar_t c : line) if (c != L'*' && c != L'`') clean += c;
        out += clean + L"\n";
    }
    return out;
}

static void UpdatePillClicked() {
    updater::Status st = updater::Get();
    if (st.state == updater::State::Ready) {
        if (QueueBusy()) { SetStatus(L"The update installs as soon as your file transfers finish"); }
        AutoUpdateInstallNow(true);
        return;
    }
    if (st.state != updater::State::Available) return;
    // changelog + one-click update
    std::wstring notes = PlainNotes(st.release.notes);
    if (notes.size() > 1800) notes = notes.substr(0, 1800) + L"…";
    DlgSpec d;
    d.heading = L"Strata " + st.release.version + L" is available";
    d.body = L"You have " STRATA_VERSION L". Updating downloads and verifies the new version, then restarts Strata — your tabs come back.\n\n" + notes;
    d.icon = DlgSpec::Update;
    d.buttons = {{102, L"View on GitHub"}, {101, L"Later"}, {100, L"Update now", true}};
    d.cancelId = 101;
    d.width = 520;
    int b = ShowDialog(g_hwnd, d).id;
    if (b == 100) {
        if (QueueBusy()) SetStatus(L"The update will install when your file transfers finish");
        g_installWhenReady = true;
        AutoUpdateDownloadNow();
    } else if (b == 102) {
        ShellExecuteW(nullptr, L"open", st.release.page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

// ============================================================ window chrome
// ============================================================ command palette (Ctrl+Shift+P)
// One box that runs any of Strata's actions by typing part of its name. Each row shows the action's
// shortcut, so it doubles as a list of keys. It opens with a small spring and the highlight glides
// (from the animation hub: Command search + Spring dialog).

static void PaletteBuild() {
    auto& v = g_pal.cmds;
    v.clear();
    auto add = [&](const wchar_t* name, const wchar_t* keys, const wchar_t* also, wchar_t glyph, std::function<void()> run, bool on = true) {
        PalCmd c;
        c.name = name; c.keys = keys ? keys : L""; c.also = also ? also : L""; c.glyph = glyph; c.on = on; c.run = std::move(run);
        v.push_back(std::move(c));
    };
    Pane& t = T();
    bool folder = !DriveView(t) && t.archive.empty();
    bool sel = SelectedCount(t) > 0;
    bool dual = DualMode();
    // tabs and going places
    add(L"New tab", L"Ctrl+T", L"open tab", 0xE710, [] { NewTab(); });
    add(L"Reopen closed tab", L"Ctrl+Shift+T", L"undo close restore", 0xE777, [] { ReopenClosedTab(); }, !g_closedTabs.empty());
    add(L"Close tab", L"Ctrl+W", nullptr, 0xE711, [] { CloseTab(g_active); });
    add(L"Next tab", L"Ctrl+Tab", L"switch", 0xE76C, [] { ActivateTab((g_active + 1) % (int)g_tabs.size()); }, g_tabs.size() > 1);
    add(L"Previous tab", L"Ctrl+Shift+Tab", L"switch", 0xE76B, [] { ActivateTab((g_active - 1 + (int)g_tabs.size()) % (int)g_tabs.size()); }, g_tabs.size() > 1);
    add(L"Jump to a folder", L"Ctrl+G", L"go open recent goto", 0xE838, [] { JumpOpen(); });
    for (auto& dr : g_drives)
        if (const DriveExtra* ex = ExtraOf(dr.root))
            if (ex->ejectable && dr.ready) {
                std::wstring root = dr.root, nm = L"Eject " + DriveDisplayName(dr);
                PalCmd c;
                c.name = nm; c.also = L"safely remove unplug usb drive"; c.glyph = 0xE88E;
                c.run = [root] { EjectDrive(root); };
                v.push_back(std::move(c));
            }
    add(L"Find a tab", L"Ctrl+Shift+O", L"search tabs switch windows list", 0xE71E, [] { PaletteOpenTabs(); });
    add(L"New window", L"Ctrl+N", L"open window another", 0xE737, [] { NewWindow(); });
    add(L"Move this tab to a new window", nullptr, L"tear off detach window", 0xE737, [] { MoveTabToNewWindow(g_active); });
    add(L"Search", L"Ctrl+K", L"find files", 0xE721, [] { FocusSearch(); });
    add(L"Search inside files", L"Ctrl+Shift+K", L"content text words pdf word excel powerpoint document find in files grep", 0xE8A1, [] { SearchInsideFiles(); });
    add(L"Shrink images for email", nullptr, L"resize photos compress smaller jpg heic convert", 0xEB9F, [] { ResizeImages(0); });
    add(L"Convert images to JPG", nullptr, L"heic webp png photos change format", 0xEB9F, [] { ResizeImages(4); });
    add(L"Resize images\x2026", nullptr, L"scale photos pixels custom size", 0xEB9F, [] { ResizeImages(6); });
    add(L"Type a path", L"Ctrl+L", L"address bar location go to", 0xE8AC, [] { BeginPathEdit(); });
    add(L"Go back", L"Alt+Left", L"previous folder history", 0xE72B, [] { GoBack(T()); }, !t.back.empty());
    add(L"Go forward", L"Alt+Right", L"history", 0xE72A, [] { GoForward(T()); }, !t.fwd.empty());
    add(L"Go up to the parent folder", L"Alt+Up", L"parent", 0xE74A, [] { GoUp(T()); }, !t.path.empty());
    add(L"Go to This PC", nullptr, L"drives computer home", 0xE7F8, [] { Navigate(T(), L""); });
    add(L"Refresh", L"Ctrl+R", L"reload", 0xE72C, [] { Load(T(), true); });
    // split screen
    add(dual ? L"Turn split screen off" : L"Turn split screen on", L"Ctrl+\\", L"dual pane two panes side by side", 0xE89F, [] { ToggleDual(); });
    add(L"Split this pane", L"Ctrl+Shift+\\", L"split screen new pane", 0xE89F, [] { SplitActive(-1); }, !dual || SplitCount(g_split) < kMaxPanes);
    add(L"Close this pane", L"Ctrl+Shift+W", L"split screen", 0xE711, [] { SplitClose(TB().active); }, dual);
    add(L"Next pane", L"Tab", L"split screen switch", 0xE8AB, [] { SetActivePane(NeighborSlot(1)); }, dual);
    static const wchar_t* kLayouts[] = {nullptr, L"Split screen: two side by side", L"Split screen: two stacked", L"Split screen: three side by side",
                                        L"Split screen: one big, two stacked", L"Split screen: four (2 \x00D7 2)", L"Split screen: four side by side"};
    for (int i = 1; i <= 6; ++i) add(kLayouts[i], nullptr, L"layout panes", 0xE80A, [i] { SplitApply(SplitPreset(i)); });
    add(L"Copy to the other pane", L"F5", L"split screen", 0xE8C8, [] { TransferToOtherPane(JobKind::Copy); }, dual && sel);
    add(L"Move to the other pane", L"F6", L"split screen", 0xE8DE, [] { TransferToOtherPane(JobKind::Move); }, dual && sel);
    // files
    add(L"New folder", L"Ctrl+Shift+N", L"create make directory", 0xE8F4, [] { NewFolder(); }, folder);
    add(L"New text file", nullptr, L"create make txt", 0xE8A5, [] { NewTextFile(); }, folder);
    add(L"Cut", L"Ctrl+X", nullptr, 0xE8C6, [] { DoCopyCut(true); }, sel && folder);
    add(L"Copy", L"Ctrl+C", nullptr, 0xE8C8, [] { DoCopyCut(false); }, sel);
    add(L"Paste", L"Ctrl+V", nullptr, 0xE77F, [] { DoPaste(T().path); }, folder);
    add(L"Rename", L"F2", L"batch rename", 0xE8AC, [] { BeginRename(); }, sel && folder);
    add(L"Delete (to the Recycle Bin)", L"Del", L"remove trash", 0xE74D, [] { DoDelete(false); }, sel && folder);
    add(L"Delete for good", L"Shift+Del", L"permanently remove", 0xE74D, [] { DoDelete(true); }, sel && folder);
    add(L"Undo", L"Ctrl+Z", nullptr, 0xE7A7, [] { Undo(); }, !g_undo.empty());
    add(L"Select all", L"Ctrl+A", nullptr, 0xE8B3, [] { Pane& p = T(); for (int i : p.view) p.sel[i] = 1; });
    add(L"Copy path", L"Ctrl+Shift+C", L"clipboard location", 0xE8C8, [] { Pane& p = T(); auto ps = SelectedPaths(p); if (ps.empty() && !p.path.empty()) ps = {p.path}; CopyPathsToClipboard(ps); });
    add(L"Properties", L"Alt+Enter", L"details info", 0xE946, [] { Pane& p = T(); auto ps = SelectedPaths(p); if (ps.empty() && !p.path.empty()) ps = {p.path}; if (!ps.empty()) ShowProperties(g_hwnd, ps); });
    add(L"Quick look", L"Space", L"preview peek", 0xE7B3, [] { QuickPreview(); }, sel || T().focus >= 0);
    add(IsPinned(t.path) ? L"Unpin this folder" : L"Pin this folder to the sidebar", nullptr, L"favorite bookmark", 0xE718, [] { TogglePin(T().path); }, !t.path.empty() && t.archive.empty());
    // view
    add(L"Preview panel", L"Ctrl+P", L"show hide", 0xE8A1, [] { TogglePreview(); });
    add(L"Sidebar", L"Ctrl+B", L"show hide", 0xE700, [] { g_config.showSidebar = !g_config.showSidebar; ConfigSave(); });
    add(L"Grid view", L"Ctrl+Shift+G", L"thumbnails icons tiles", 0xE80A, [] { ToggleGrid(); });
    add(L"Photo view", L"Ctrl+Shift+I", L"photos pictures images gallery thumbnails months date taken", 0xEB9F, [] { TogglePhotos(); });
    add(L"Space view (what's taking up room)", L"Ctrl+Shift+S", L"treemap size disk", 0xE9F9, [] { ToggleSpace(); });
    add(g_config.showHidden ? L"Hide hidden items" : L"Show hidden items", L"Ctrl+H", nullptr, 0xE7B3, [] {
        g_config.showHidden = !g_config.showHidden; ConfigSave(); for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) BuildView(pn); });
    add(g_config.showExtensions ? L"Hide file extensions" : L"Show file extensions", nullptr, nullptr, 0xE8A5, [] { g_config.showExtensions = !g_config.showExtensions; ConfigSave(); });
    add(L"Command bar", nullptr, L"toolbar show hide", 0xE8FD, [] { g_config.showCommandBar = !g_config.showCommandBar; ConfigSave(); });
    add(L"What changed", L"Ctrl+Shift+H", L"recent new modified since", 0xE81C, [] { ChangedMenu(MenuPointBelowSearch()); });
    add(L"Focus filter (only PDFs, images \x2026)", L"Ctrl+Shift+F", L"filter type", 0xE71C, [] { FocusFilterMenu(MenuPointBelowSearch()); });
    // tools
    add(L"Compare the two panes", L"Ctrl+Shift+D", L"diff folders", 0xE8F1, [] { ToggleCompare(); }, dual);
    add(L"Find duplicates", L"Ctrl+Shift+U", L"same files copies", 0xE8C8, [] { StartDupes(T()); }, !T().path.empty());
    add(L"Make a zip", L"Ctrl+Shift+A", L"compress archive", 0xE7B8, [] { MakeZip(); }, folder);
    add(L"Extract all", L"Ctrl+Shift+X", L"unzip archive", 0xE7B8, [] { ExtractAll(false); });
    add(L"Open a terminal here", L"Ctrl+`", L"command prompt powershell console", 0xE756, [] { TerminalHere(false); });
    add(L"Open a terminal here as administrator", L"Ctrl+Shift+`", L"admin elevated", 0xE756, [] { TerminalHere(true); });
    for (int i = 0; i < (int)g_config.actions.size(); ++i) {
        std::wstring keys = i < 9 ? L"Ctrl+Alt+" + std::to_wstring(i + 1) : L"";
        PalCmd c;
        c.name = g_config.actions[i].name; c.keys = keys; c.also = L"action custom"; c.glyph = 0xE945;
        c.run = [i] { RunAction(i); };
        v.push_back(std::move(c));
    }
    add(L"Transfers", L"Ctrl+J", L"copy queue progress", 0xE896, [] { g_queueOpen = true; g_queueTouched = true; }, !QueueSnapshot().empty());
    // Strata
    add(L"Settings", L"Ctrl+,", L"options preferences", 0xE713, [] { OpenSettings(-1); });
    for (int i = 0; i < kThemePresetCount; ++i) {
        std::wstring nm = std::wstring(L"Theme: ") + kThemePresets[i].name;
        PalCmd c;
        c.name = nm; c.also = L"appearance look color dark light"; c.glyph = 0xE790;
        c.run = [i] { g_config.theme = kThemePresets[i].id; ConfigSave(); ApplyTheme(); };
        v.push_back(std::move(c));
    }
    add(L"Animations: on", nullptr, L"motion smooth", 0xE945, [] { g_config.animation = L"smooth"; ConfigSave(); }, g_config.animation != L"smooth");
    add(L"Animations: off", nullptr, L"motion none reduce", 0xE945, [] { g_config.animation = L"none"; ConfigSave(); }, g_config.animation != L"none");
    add(L"Take the tour", nullptr, L"help welcome intro guide", 0xE897, [] { MainStartTour(); });
    add(L"Check for updates", nullptr, L"update upgrade version", 0xE895, [] { AutoUpdateCheckNow(); g_manualUpdateCheck = true; SetStatus(L"Checking for updates\x2026"); });
    add(L"About Strata", nullptr, L"version help", 0xE946, [] { OpenSettings(PageAbout); });
}

// How well `q` matches a command: every word has to be found in its name (as a run of letters, or as letters in
// order) or in its other words. -1 when it doesn't match. `hl` gets the matched parts of the name.
static int PalScore(const PalCmd& c, const std::wstring& q, std::vector<std::pair<size_t, size_t>>& hl) {
    std::wstring name = ToLower(c.name), also = ToLower(c.also), keys = ToLower(c.keys);
    int score = 0;
    size_t i = 0;
    while (i < q.size()) {
        while (i < q.size() && q[i] == L' ') ++i;
        size_t j = q.find(L' ', i);
        if (j == std::wstring::npos) j = q.size();
        if (j <= i) break;
        std::wstring w = q.substr(i, j - i);
        i = j;
        size_t at = std::wstring::npos;
        for (size_t p = name.find(w); p != std::wstring::npos; p = name.find(w, p + 1))
            if (p == 0 || !iswalnum(name[p - 1])) { at = p; break; }
        if (at != std::wstring::npos) { score += at == 0 ? 40 : 30; hl.push_back({at, w.size()}); continue; }
        at = name.find(w);
        if (at != std::wstring::npos) { score += 18; hl.push_back({at, w.size()}); continue; }
        if (also.find(w) != std::wstring::npos) { score += 12; continue; }
        if (keys == w || (w.size() > 2 && keys.find(w) != std::wstring::npos)) { score += 10; continue; }
        // letters in order ("nf" finds "New folder"), starting at a word
        std::vector<std::pair<size_t, size_t>> part;
        size_t p = 0, k = 0;
        while (k < w.size() && p < name.size()) {
            if (name[p] == w[k]) { part.push_back({p, 1}); ++k; }
            ++p;
        }
        if (k < w.size() || part.empty() || (part[0].first != 0 && iswalnum(name[part[0].first - 1]))) return -1;
        score += 6;
        hl.insert(hl.end(), part.begin(), part.end());
    }
    if (!c.on) score -= 25;            // what can't run here goes lower
    return score - (int)c.name.size() / 12;
}

static void PaletteRefresh() {
    std::wstring q = ToLower(g_pal.input.text);
    g_pal.hits.clear();
    for (int i = 0; i < (int)g_pal.cmds.size(); ++i) {
        PalHit h{i, 0, {}};
        if (!q.empty() && q.find_first_not_of(L' ') != std::wstring::npos) {
            h.score = PalScore(g_pal.cmds[i], q, h.hl);
            if (h.score < 0) continue;
        } else if (!g_pal.cmds[i].on) {
            h.score = -1;   // (with nothing typed: everything, in order, what can't run here last)
        }
        g_pal.hits.push_back(std::move(h));
    }
    std::stable_sort(g_pal.hits.begin(), g_pal.hits.end(), [](const PalHit& a, const PalHit& b) { return a.score > b.score; });
    g_pal.sel = 0;
    g_pal.top = 0;
    g_pal.selY.Jump(0);
    Redraw();
}

static void PaletteOpenTabs() {
    if (g_tabs.empty()) return;
    if (g_ql.open) QuickLookShow(false);
    if (g_jump.open) JumpClose();
    if (g_focus == Focus::Rename) CommitRename(true);
    auto& v = g_pal.cmds;
    v.clear();
    AskOtherWindowsForTabs();
    int folderGlyph = 0xE8B7;
    for (int i = 0; i < (int)g_tabs.size(); ++i) {
        PalCmd c;
        c.name = TabTitle(g_tabs[i]);
        c.also = TabPaths(g_tabs[i]);
        c.note = std::wstring(i == g_active ? L"current tab" : L"this window");
        c.glyph = (wchar_t)folderGlyph;
        c.run = [i] { if (i < (int)g_tabs.size()) ActivateTab(i); };
        v.push_back(std::move(c));
    }
    for (auto& rt : g_remoteTabs) {
        PalCmd c;
        c.name = rt.title;
        c.also = rt.paths;
        c.note = L"window " + std::to_wstring(rt.windowNo);
        c.glyph = 0xE737;   // another window
        HWND w = rt.window;
        int idx = rt.index;
        c.run = [w, idx] {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            AllowSetForegroundWindow(pid);
            std::wstring n = std::to_wstring(idx);
            COPYDATASTRUCT cds{kCopyDataTabActivate, (DWORD)((n.size() + 1) * sizeof(wchar_t)), (PVOID)n.c_str()};
            DWORD_PTR r = 0;
            SendMessageTimeoutW(w, WM_COPYDATA, (WPARAM)g_hwnd, (LPARAM)&cds, SMTO_ABORTIFHUNG, 2000, &r);
        };
        v.push_back(std::move(c));
    }
    g_pal.tabs = true;
    g_pal.open = true;
    g_pal.openedAt = GetTickCount();
    g_pal.input.SetText(L"");
    PaletteRefresh();
    SetFocusTo(Focus::Palette);
}

static void PaletteOpen() {
    if (g_tabs.empty()) return;
    g_pal.tabs = false;
    if (g_ql.open) QuickLookShow(false);
    if (g_jump.open) JumpClose();
    if (g_focus == Focus::Rename) CommitRename(true);
    PaletteBuild();
    g_pal.open = true;
    g_pal.openedAt = GetTickCount();
    g_pal.input.SetText(L"");
    PaletteRefresh();
    SetFocusTo(Focus::Palette);
}
static void PaletteClose() {
    if (!g_pal.open) return;
    g_pal.open = false;
    SetFocusTo(Focus::List);
}
static void PaletteRun(int i) {
    if (i < 0 || i >= (int)g_pal.hits.size()) return;
    PalCmd c = g_pal.cmds[g_pal.hits[i].cmd];
    PaletteClose();
    if (!c.on) { SetStatus(c.name + L" isn't available here"); return; }
    if (c.run) c.run();
    Redraw();
}
static void PaletteSelect(int i) {
    int n = (int)g_pal.hits.size();
    if (!n) return;
    g_pal.sel = std::clamp(i, 0, n - 1);
    int oldTop = g_pal.top;
    if (g_pal.sel < g_pal.top) g_pal.top = g_pal.sel;
    if (g_pal.sel >= g_pal.top + kPalRows) g_pal.top = g_pal.sel - kPalRows + 1;
    if (g_pal.top != oldTop) g_pal.selY.Jump((float)(g_pal.sel - g_pal.top));
    else g_pal.selY.Target((float)(g_pal.sel - g_pal.top), 110);
    Redraw();
}
static bool PaletteKey(UINT vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    int n = (int)g_pal.hits.size();
    switch (vk) {
        case VK_ESCAPE: PaletteClose(); return true;
        case VK_RETURN: PaletteRun(g_pal.sel); return true;
        case VK_DOWN: if (n) PaletteSelect(g_pal.sel + 1 < n ? g_pal.sel + 1 : 0); return true;
        case VK_UP: if (n) PaletteSelect(g_pal.sel > 0 ? g_pal.sel - 1 : n - 1); return true;
        case VK_TAB: if (n) PaletteSelect(shift ? (g_pal.sel > 0 ? g_pal.sel - 1 : n - 1) : (g_pal.sel + 1 < n ? g_pal.sel + 1 : 0)); return true;
        case VK_NEXT: PaletteSelect(g_pal.sel + kPalRows); return true;
        case VK_PRIOR: PaletteSelect(g_pal.sel - kPalRows); return true;
        default: break;
    }
    if (ctrl && shift && vk == 'P') { PaletteClose(); return true; }
    if (ctrl && shift && vk == 'O') { PaletteClose(); return true; }
    bool handled = false;
    bool changed = g_pal.input.OnKey(g_hwnd, vk, handled);
    if (changed) PaletteRefresh();
    else Redraw();
    return true;
}
static void PaletteWheel(int delta) {
    int n = (int)g_pal.hits.size();
    if (!n) return;
    int maxTop = std::max(0, n - kPalRows);
    g_pal.top = std::clamp(g_pal.top + (delta > 0 ? -3 : 3), 0, maxTop);
    g_pal.sel = std::clamp(g_pal.sel, g_pal.top, std::min(n - 1, g_pal.top + kPalRows - 1));
    g_pal.selY.Jump((float)(g_pal.sel - g_pal.top));
    Redraw();
}

// A shortcut drawn as little keys: "Ctrl" "Shift" "P"; returns the width used (drawn right-aligned at `right`)
static float DrawKeys(const std::wstring& keys, float right, float cy, float alpha) {
    if (keys.empty()) return 0;
    std::vector<std::wstring> parts;
    size_t i = 0;
    while (i <= keys.size()) {
        size_t j = keys.find(L'+', i + 1);   // (a key can itself be "+")
        if (j == std::wstring::npos) j = keys.size();
        parts.push_back(keys.substr(i, j - i));
        i = j + 1;
    }
    float x = right;
    for (int k = (int)parts.size() - 1; k >= 0; --k) {
        float w = std::max(20.0f, MeasureWidth(parts[k], g_fSmall) + 12);
        D2D1_RECT_F r = R(x - w, cy - 10, x, cy + 10);
        g_cv.FillRound(r, 4, Alpha(g_theme.text, 0.07f * alpha));
        g_cv.StrokeRound(r, 4, Alpha(g_theme.divider, alpha), 1);
        g_cv.Text(parts[k], g_fSmall, R(r.left + 6, r.top, r.right, r.bottom), Alpha(g_theme.subtext, alpha));
        x -= w + 4;
    }
    return right - x;
}

static void PaintPalette() {
    float a = Since(g_pal.openedAt, 150);
    // the card springs in from a little below (hub: Spring dialog)
    float sc = AnimScale(), spring = 1;
    if (sc > 0) {
        float k = (GetTickCount() - g_pal.openedAt) / (340.0f * sc);
        if (k < 1) { spring = EaseSpring(k); AnimKick((1 - k) * 340 * sc); }
    }
    D2D1_RECT_F all = R(0, 0, g_W, g_H);
    g_cv.Fill(all, Rgb(0x000000, 0.30f * a));
    AddZone(ZOverlay, 3, all);
    float w = std::min(640.0f, g_W - 40);
    float x = (g_W - w) / 2, top = kTitleH + 22;
    float rowH = 40, inputH = 54, footH = 34;
    int n = (int)g_pal.hits.size();
    int rows = std::max(1, std::min(n, kPalRows));
    D2D1_RECT_F card = R(x, top, x + w, top + inputH + rows * rowH + footH + 10);
    D2D1_MATRIX_3X2_F old;
    g_rt->GetTransform(&old);
    float s = 0.94f + 0.06f * spring;
    g_rt->SetTransform(D2D1::Matrix3x2F::Scale(s, s, D2D1::Point2F(g_W / 2, top)) * D2D1::Matrix3x2F::Translation(0, (1 - spring) * 26) * old);
    PushFade(all, a);
    CardShadow(card, 12, 1);
    g_cv.FillRound(card, 12, CardColor());
    g_cv.StrokeRound(card, 12, g_theme.divider, 1);
    AddZone(ZNone, -1, card);
    g_cv.Glyph(0xE756, g_fIcon, R(card.left + 14, card.top, card.left + 40, card.top + inputH), g_theme.accent);
    D2D1_RECT_F ib = R(card.left + 48, card.top + 8, card.right - 16, card.top + inputH - 8);
    if (g_pal.input.text.empty())
        g_cv.Text(g_pal.tabs ? L"Find a tab \x2014 type part of a folder name or path" : L"Type what you want to do \x2014 \"split\", \"zip\", \"hidden\", \"theme\" \x2026",
                  g_fUi, ib, Alpha(g_theme.subtext, 0.8f));
    g_pal.input.Draw(g_cv, g_fInput, ib, g_theme.text, Alpha(g_theme.accent, 0.35f), g_theme.text, g_focus == Focus::Palette);
    g_cv.Fill(R(card.left + 12, card.top + inputH, card.right - 12, card.top + inputH + 0.5f), g_theme.divider);
    float y0 = card.top + inputH + 5;
    if (!n) g_cv.Text(L"Nothing matches \x2014 try another word", g_fUi, R(card.left + 24, y0, card.right - 16, y0 + rowH), g_theme.subtext);
    if (n) {
        float hy = y0 + g_pal.selY.Value() * rowH;
        D2D1_RECT_F hr = R(card.left + 6, hy, card.right - 6, hy + rowH - 2);
        g_cv.FillRound(hr, 8, Alpha(g_theme.accent, 0.16f));
        g_cv.FillRound(R(hr.left, hr.top + 11, hr.left + 3, hr.bottom - 11), 1.5f, g_theme.accent);
    }
    for (int r = 0; r < kPalRows && g_pal.top + r < n; ++r) {
        int i = g_pal.top + r;
        const PalHit& h = g_pal.hits[i];
        const PalCmd& c = g_pal.cmds[h.cmd];
        float y = y0 + r * rowH;
        D2D1_RECT_F row = R(card.left + 6, y, card.right - 6, y + rowH - 2);
        AddZone(ZPalItem, i, row);
        if (i != g_pal.sel && Hot(ZPalItem, i)) g_cv.FillRound(row, 8, g_theme.hover);
        float al = c.on ? 1.0f : 0.45f;
        float cy = (row.top + row.bottom) / 2;
        if (c.glyph) g_cv.Glyph(c.glyph, g_fIcon, R(row.left + 8, row.top, row.left + 36, row.bottom), Alpha(i == g_pal.sel ? g_theme.accent : g_theme.subtext, al));
        float kw = DrawKeys(c.keys, row.right - 12, cy, al);
        if (!c.note.empty()) {
            // tab search: the tab's folders, then which window it's in
            float nw = std::min(MeasureWidth(c.note, g_fSmall) + 4, 120.0f);
            g_cv.Text(c.note, g_fSmallRight, R(row.right - 12 - nw, row.top, row.right - 12, row.bottom), Alpha(i == g_pal.sel ? g_theme.accent : g_theme.subtext, 0.9f));
            float nameW = std::min(MeasureWidth(c.name, g_fUi) + 14, (row.right - row.left) * 0.45f);
            g_cv.Text(c.also, g_fSmall, R(row.left + 44 + nameW, row.top, row.right - 24 - nw, row.bottom), Alpha(g_theme.subtext, 0.75f));
            kw = (row.right - row.left) - 44 - nameW + 8;
        }
        TextHighlighted(c.name, g_fUi, R(row.left + 44, row.top + 10, row.right - 20 - kw, row.bottom), Alpha(g_theme.text, al), g_theme.accent, h.hl);
    }
    if (n > kPalRows) {
        // a slim scroll mark on the right
        float listH = kPalRows * rowH, th = std::max(20.0f, listH * kPalRows / n);
        float ty = y0 + (listH - th) * g_pal.top / std::max(1, n - kPalRows);
        g_cv.FillRound(R(card.right - 5, ty, card.right - 2, ty + th), 1.5f, Alpha(g_theme.text, 0.2f));
    }
    std::wstring foot = g_pal.tabs ? L"\x2191\x2193 choose   \x00B7   Enter go to the tab   \x00B7   Esc close" : L"\x2191\x2193 choose   \x00B7   Enter run   \x00B7   Esc close";
    g_cv.Text(foot, g_fSmall, R(card.left + 20, card.bottom - footH, card.right - 16, card.bottom - 6), Alpha(g_theme.subtext, 0.75f));
    g_cv.Text(std::to_wstring(n) + (g_pal.tabs ? (n == 1 ? L" tab" : L" tabs") : (n == 1 ? L" action" : L" actions")), g_fSmallRight, R(card.left + 20, card.bottom - footH, card.right - 18, card.bottom - 6),
              Alpha(g_theme.subtext, 0.6f));
    PopFade();
    g_rt->SetTransform(old);
}

// ============================================================ first-run tour
// A short walk around Strata the first time it opens: a spotlight glides from part to part with a card next to
// it (from the animation hub: First-run tour). Skippable; Help > Take the tour (or the command palette) shows it again.

struct TourStep { const wchar_t* title; const wchar_t* body; };
static const TourStep kTour[] = {
    {L"Welcome to Strata",
     L"A fast, keyboard-first way around your files. Here's a 30-second look at the parts worth knowing. "
     L"Use the arrow keys or the buttons, and Esc to skip."},
    {L"Split screen",
     L"Ctrl+\\ splits the window into two folders, and Ctrl+Shift+\\ splits again, up to four. Drag a tab onto the edge of a pane to "
     L"open it there. Tab moves between panes, F5 copies to the other pane and F6 moves. Each pane's \x00D7 closes it."},
    {L"Search",
     L"Ctrl+K searches this folder and everything in it as you type. In This PC it looks through every drive. "
     L"Ctrl+G jumps straight to any folder you've opened before."},
    {L"Pins and tags",
     L"Pin folders you use a lot to the sidebar. Right-click any file or folder and choose Tag to give it a color; "
     L"click a tag in the sidebar to see everything with it, wherever it lives."},
    {L"Every action, one box",
     L"Ctrl+Shift+P opens the command palette: type what you want to do and press Enter. It shows each action's shortcut too. "
     L"Space previews a file, F2 renames, and Ctrl+Z undoes. You can see this tour again from the \x22EF menu > Help."},
};
constexpr int kTourSteps = (int)(sizeof(kTour) / sizeof(kTour[0]));

static D2D1_RECT_F Inflate(const D2D1_RECT_F& r, float d) { return R(r.left - d, r.top - d, r.right + d, r.bottom + d); }
static D2D1_RECT_F TourTarget(int step) {
    D2D1_RECT_F panes = PanesArea();
    switch (step) {
        case 1: return Inflate(R(panes.left, panes.top, panes.right, panes.bottom), -4);
        case 2: if (g_rcSearchBox.right > g_rcSearchBox.left) return Inflate(g_rcSearchBox, 5); return R(g_W - 340, kTitleH, g_W - 12, kTitleH + kToolH);
        case 3: if (g_rcSidebar.right > g_rcSidebar.left + 40) return Inflate(g_rcSidebar, -3); return Inflate(panes, -4);
        case 4: if (g_config.showStatusBar) return R(6, g_H - kStatusH - 2, g_W - 6, g_H - 2); break;
        default: break;
    }
    float cx = g_W / 2, cy = g_H * 0.42f;
    return R(cx - 1, cy - 1, cx + 1, cy + 1);   // the welcome: no spotlight, just the card
}
static void TourGo(int step) {
    if (step < 0) step = 0;
    if (step >= kTourSteps) { g_tour.open = false; SetStatus(L"That's the tour. Ctrl+Shift+P finds any action"); Redraw(); return; }
    g_tour.step = step;
    g_tour.stepAt = GetTickCount();
    D2D1_RECT_F t = TourTarget(step);
    float v[4] = {t.left, t.top, t.right, t.bottom};
    for (int k = 0; k < 4; ++k) { g_tour.hole[k].spring = false; g_tour.hole[k].Target(v[k], 420); }
    Redraw();
}
static void TourClose() {
    if (!g_tour.open) return;
    g_tour.open = false;
    Redraw();
}
void MainStartTour() {
    if (!g_hwnd || g_tabs.empty()) return;
    if (IsIconic(g_hwnd) || !IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
    if (g_pal.open) PaletteClose();
    if (g_jump.open) JumpClose();
    if (g_ql.open) QuickLookShow(false);
    if (!g_fTourBody) {
        float k = g_config.fontSize / 13.0f * TextScale();
        const wchar_t* ui = g_config.fontFamily.empty() ? UiFont() : g_config.fontFamily.c_str();
        g_fTourBody = Format(ui, 13 * k, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, false, true);
        g_fTourTitle = Format(DisplayFont(), 17, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, true);
    }
    g_tour.open = true;
    g_tour.openedAt = GetTickCount();
    for (auto& h : g_tour.hole) h.init = false;
    TourGo(0);
    if (!g_config.tourDone) { g_config.tourDone = true; ConfigSave(); }
}
static bool TourKey(UINT vk) {
    switch (vk) {
        case VK_ESCAPE: TourClose(); return true;
        case VK_RIGHT: case VK_RETURN: case VK_SPACE: case VK_NEXT: TourGo(g_tour.step + 1); return true;
        case VK_LEFT: case VK_PRIOR: case VK_BACK: if (g_tour.step > 0) TourGo(g_tour.step - 1); return true;
        default: return true;   // other keys wait until the tour is closed
    }
}
static void PaintTour() {
    float a = Since(g_tour.openedAt, 200);
    D2D1_RECT_F all = R(0, 0, g_W, g_H);
    // follow the window if it's resized
    D2D1_RECT_F want = TourTarget(g_tour.step);
    if (std::fabs(g_tour.hole[0].to - want.left) > 0.5f || std::fabs(g_tour.hole[3].to - want.bottom) > 0.5f) {
        float v[4] = {want.left, want.top, want.right, want.bottom};
        bool moving = g_tour.hole[0].Moving();
        for (int k = 0; k < 4; ++k) { if (moving) g_tour.hole[k].Target(v[k], 200); else g_tour.hole[k].Jump(v[k]); }
    }
    D2D1_RECT_F hole = R(g_tour.hole[0].Value(), g_tour.hole[1].Value(), g_tour.hole[2].Value(), g_tour.hole[3].Value());
    bool spot = hole.right - hole.left > 6;
    float rad = std::min(12.0f, (hole.right - hole.left) / 2);
    // dim everything but the spotlight
    ID2D1RectangleGeometry* full = nullptr;
    ID2D1RoundedRectangleGeometry* hg = nullptr;
    ID2D1PathGeometry* dim = nullptr;
    d2d->CreateRectangleGeometry(all, &full);
    d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(hole, rad, rad), &hg);
    if (full && hg && SUCCEEDED(d2d->CreatePathGeometry(&dim))) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(dim->Open(&sink))) {
            full->CombineWithGeometry(hg, D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink);
            sink->Close();
            sink->Release();
        }
        g_cv.br->SetColor(Rgb(0x000000, 0.58f * a));
        g_rt->FillGeometry(dim, g_cv.br);
    } else {
        g_cv.Fill(all, Rgb(0x000000, 0.58f * a));
    }
    SafeRelease(dim);
    SafeRelease(hg);
    SafeRelease(full);
    if (spot) {
        g_cv.br->SetColor(Alpha(Rgb(0xFFFFFF), 0.85f * a));
        g_rt->DrawRoundedRectangle(D2D1::RoundedRect(hole, rad, rad), g_cv.br, 2.0f);
    }
    AddZone(ZOverlay, 2, all);
    // the card: next to the spotlight where there's room, else in the middle
    const TourStep& st = kTour[g_tour.step];
    float cw = std::min(400.0f, g_W - 40);
    float bodyH = g_fTourBody ? MeasureHeight(st.body, g_fTourBody, cw - 44) : 60;
    float ch = 44 + 30 + bodyH + 20 + 40 + 18;
    D2D1_RECT_F target = want;
    float cx, cy;
    bool tiny = target.right - target.left < 10;
    if (tiny) { cx = (g_W - cw) / 2; cy = (g_H - ch) / 2; }
    else if (target.bottom + 14 + ch < g_H - 8 && target.bottom - target.top < g_H * 0.5f) { cx = std::clamp(target.left, 16.0f, g_W - cw - 16); cy = target.bottom + 14; }
    else if (target.right + 14 + cw < g_W - 8) { cx = target.right + 14; cy = std::clamp(target.top + 10, 16.0f, g_H - ch - 16); }
    else if (target.top - 14 - ch > 8 && target.bottom - target.top < g_H * 0.5f) { cx = std::clamp(target.left, 16.0f, g_W - cw - 16); cy = target.top - 14 - ch; }
    else { cx = (g_W - cw) / 2; cy = std::clamp(target.top + (target.bottom - target.top - ch) / 2, 16.0f, g_H - ch - 16); }
    float in = Since(g_tour.stepAt, 260);
    cy += (1 - in) * 10;
    D2D1_RECT_F card = R(cx, cy, cx + cw, cy + ch);
    PushFade(all, a * (0.3f + 0.7f * in));
    CardShadow(card, 14, 1);
    g_cv.FillRound(card, 14, CardColor());
    g_cv.StrokeRound(card, 14, g_theme.divider, 1);
    AddZone(ZNone, -1, card);
    float x = card.left + 22, y = card.top + 18;
    g_cv.Text(L"Step " + std::to_wstring(g_tour.step + 1) + L" of " + std::to_wstring(kTourSteps), g_fSmall, R(x, y, card.right - 60, y + 18), g_theme.accent);
    D2D1_RECT_F skip = R(card.right - 92, card.top + 12, card.right - 12, card.top + 36);
    AddZone(ZTourSkip, 0, skip);
    if (Hot(ZTourSkip)) g_cv.FillRound(skip, 6, g_theme.hover);
    g_cv.Text(L"Skip tour", g_fSmallRight, R(skip.left, skip.top, skip.right - 8, skip.bottom), g_theme.subtext);
    y += 24;
    g_cv.Text(st.title, g_fTourTitle ? g_fTourTitle : g_fUiSemi, R(x, y, card.right - 22, y + 28), g_theme.text);
    y += 32;
    if (g_fTourBody) g_cv.Text(st.body, g_fTourBody, R(x, y, card.right - 22, y + bodyH + 4), g_theme.subtext);
    y += bodyH + 20;
    // step dots
    for (int i = 0; i < kTourSteps; ++i) {
        float dx = x + i * 14 + 4, dy = card.bottom - 36;
        if (i == g_tour.step) g_cv.FillRound(R(dx - 4, dy - 3, dx + 8, dy + 3), 3, g_theme.accent);
        else g_cv.Circle(dx, dy, 3, Alpha(g_theme.subtext, 0.4f));
    }
    bool last = g_tour.step == kTourSteps - 1;
    std::wstring nextLabel = g_tour.step == 0 ? L"Show me" : last ? L"Done" : L"Next";
    float nw = MeasureWidth(nextLabel, g_fUiSemi) + 36;
    D2D1_RECT_F next = R(card.right - 22 - nw, card.bottom - 52, card.right - 22, card.bottom - 20);
    AddZone(ZTourNext, 0, next);
    g_cv.FillRound(next, 8, Hot(ZTourNext) ? Mix(g_theme.accent, g_theme.text, 0.12f) : g_theme.accent);
    g_cv.Text(nextLabel, g_fCenter, next, g_theme.onAccent);
    if (g_tour.step > 0) {
        float bw = MeasureWidth(L"Back", g_fUi) + 30;
        D2D1_RECT_F back = R(next.left - 8 - bw, next.top, next.left - 8, next.bottom);
        AddZone(ZTourBack, 0, back);
        g_cv.FillRound(back, 8, Hot(ZTourBack) ? g_theme.hover : Alpha(g_theme.text, 0.06f));
        g_cv.Text(L"Back", g_fCenter, back, g_theme.text);
    }
    PopFade();
}

static int FrameThickness() {
    return GetSystemMetricsForDpi(SM_CXFRAME, g_dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, g_dpi);
}

static LRESULT HitTestNC(HWND hwnd, LPARAM lp) {
    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(hwnd, &pt);
    RECT rc;
    GetClientRect(hwnd, &rc);
    bool maxed = IsZoomed(hwnd) != FALSE;
    int b = (int)(kResize * g_scale);
    if (!maxed) {
        bool l = pt.x < b, r = pt.x >= rc.right - b, t = pt.y < b, bo = pt.y >= rc.bottom - b;
        if (t && l) return HTTOPLEFT;
        if (t && r) return HTTOPRIGHT;
        if (bo && l) return HTBOTTOMLEFT;
        if (bo && r) return HTBOTTOMRIGHT;
        if (t) return HTTOP;
        if (bo) return HTBOTTOM;
        if (l) return HTLEFT;
        if (r) return HTRIGHT;
    }
    float x = Px2Dip(pt.x), y = Px2Dip(pt.y);
    if (y < kTitleH) {
        if (x >= g_W - 2 * kCapW && x < g_W - kCapW && y < kTitleH - 4) return HTMAXBUTTON;   // Windows 11 snap layouts
        Zone z = HitZoneTop(x, y);
        if (z.kind == ZNone) return HTCAPTION;
        return HTCLIENT;
    }
    return HTCLIENT;
}

static void SaveSession() {
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (GetWindowPlacement(g_hwnd, &wp)) {
        g_config.windowRect = wp.rcNormalPosition;
        g_config.maximized = wp.showCmd == SW_SHOWMAXIMIZED;
    }
    g_config.session.clear();
    for (auto& tb : g_tabs) {
        SessionTab st = TabState(tb);
        // search results / tag views come back as the folder they were in
        g_config.session.push_back(st);
    }
    g_config.sessionActive = g_active;
    ConfigSave();
}

// Everything that must happen before the updater swaps the exe and restarts Strata
static void ReleaseForUpdate() {
    if (g_focus == Focus::Rename) CommitRename(true);
    SaveSession();
    VisitsSave(true);
    SettingsClose();
    PreviewHandlerClose();
    TrayRemove();
    QueueShutdown();
    ReleaseInstanceMutex();
}

void AppSettingsChanged() {
    CreateFormats();
    ApplyTheme();
    IndexApplySettings();
    for (auto& tb_ : g_tabs) for (auto& pn : tb_.pane) if (pn.loaded) BuildView(pn);
    // the layout card may have turned the split on or off
    if (DualMode())
        for (auto& tb_ : g_tabs) if (tb_.active >= PaneCount()) { std::swap(tb_.pane[tb_.active], tb_.pane[0]); tb_.active = 0; }
    if (!DualMode()) for (auto& tb_ : g_tabs) if (tb_.compare) { tb_.compare = false; ComputeCompare(tb_); }
    if (!g_tabs.empty()) LoadShownPanes(TB());
    WatchActive();
    if (g_config.keepInTray || StartWithWindowsEnabled()) TrayAdd(g_hwnd); else TrayRemove();
    PreviewRefresh(true);
    Redraw();
}

HWND AppWindow() { return g_hwnd; }

static void ShowMainWindow() {
    if (!IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, g_config.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
}

void TrayOnMessage(HWND owner, LPARAM lp) {
    UINT ev = LOWORD(lp);
    if (ev == NIN_BALLOONUSERCLICK) {
        TrayRemoveIfTemporary();
        ShowMainWindow();
        if (!g_trayToastFolder.empty() && !g_tabs.empty()) Navigate(T(), g_trayToastFolder);
        return;
    }
    if (ev == NIN_BALLOONTIMEOUT || ev == NIN_BALLOONHIDE) { TrayRemoveIfTemporary(); return; }
    if (ev == WM_LBUTTONUP || ev == NIN_SELECT || ev == NIN_KEYSELECT) { ShowMainWindow(); return; }
    if (ev != WM_CONTEXTMENU && ev != WM_RBUTTONUP) return;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Open Strata");
    AppendMenuW(m, MF_STRING, 2, L"New tab");
    HMENU pins = CreatePopupMenu();
    for (int i = 0; i < (int)g_config.pins.size() && i < 30; ++i) {
        std::wstring n = g_config.pins[i].name.empty() ? PathLeaf(g_config.pins[i].path) : g_config.pins[i].name;
        AppendMenuW(pins, MF_STRING, 100 + i, n.c_str());
    }
    AppendMenuW(m, MF_POPUP | (g_config.pins.empty() ? MF_GRAYED : 0), (UINT_PTR)pins, L"Pinned folders");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 3, L"Settings");
    AppendMenuW(m, MF_STRING, 4, L"Quit Strata");
    SetMenuDefaultItem(m, 1, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(owner);
    UINT cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, owner, nullptr);
    DestroyMenu(m);
    if (cmd == 1) ShowMainWindow();
    else if (cmd == 2) { ShowMainWindow(); std::wstring first = StartPagePath(), second = StartPageSecond(first); AddTab(first, true, g_active + 1, &second, 0); }
    else if (cmd == 3) SettingsOpen(-1);
    else if (cmd == 4) PostMessageW(g_hwnd, WM_CLOSE, 1, 0);
    else if (cmd >= 100 && cmd < 100 + g_config.pins.size()) { ShowMainWindow(); AddTab(g_config.pins[cmd - 100].path, true, g_active + 1); }
}

// ============================================================ window procedure
// Strata's window has no WS_SYSMENU: with it, DWM draws its own min/max/close buttons into the
// Mica/acrylic frame, where they show through our title bar as faint "ghost" buttons. So the
// system menu (Alt+Space, right-click the title bar) is shown by hand.
static void ShowSystemMenu(HWND hwnd, int x, int y) {
    HMENU m = GetSystemMenu(hwnd, FALSE);
    HMENU own = nullptr;
    if (!m || GetMenuItemCount(m) <= 0) {   // some systems give no system menu without WS_SYSMENU: build one
        own = m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, SC_RESTORE, L"&Restore");
        AppendMenuW(m, MF_STRING, SC_MOVE, L"&Move");
        AppendMenuW(m, MF_STRING, SC_SIZE, L"&Size");
        AppendMenuW(m, MF_STRING, SC_MINIMIZE, L"Mi&nimize");
        AppendMenuW(m, MF_STRING, SC_MAXIMIZE, L"Ma&ximize");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, SC_CLOSE, L"&Close\tAlt+F4");
    }
    bool zoomed = IsZoomed(hwnd);
    EnableMenuItem(m, SC_RESTORE, MF_BYCOMMAND | (zoomed ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, SC_MOVE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(m, SC_SIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(m, SC_MINIMIZE, MF_BYCOMMAND | MF_ENABLED);
    EnableMenuItem(m, SC_MAXIMIZE, MF_BYCOMMAND | (zoomed ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(m, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    SetMenuDefaultItem(m, SC_CLOSE, FALSE);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, hwnd, nullptr);
    if (own) DestroyMenu(own);
    if (cmd) PostMessageW(hwnd, WM_SYSCOMMAND, (WPARAM)cmd, 0);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT menuResult = 0;
    if (ShellMenuHandleMessage(msg, wp, lp, &menuResult)) return menuResult;
    switch (msg) {
        case WM_NCCALCSIZE:
            if (wp) {
                auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
                if (IsZoomed(hwnd)) {
                    int f = FrameThickness();
                    p->rgrc[0].left += f;
                    p->rgrc[0].top += f;
                    p->rgrc[0].right -= f;
                    p->rgrc[0].bottom -= f;
                    // leave a pixel for an auto-hide taskbar
                    APPBARDATA abd{sizeof(abd)};
                    if (SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) p->rgrc[0].bottom -= 1;
                }
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            LRESULT hit = HitTestNC(hwnd, lp);
            if (hit == HTMAXBUTTON && g_hotKind != ZCapMax) { g_hotKind = ZCapMax; g_hotIdx = -1; Redraw(); }
            else if (hit != HTMAXBUTTON && g_hotKind == ZCapMax) { g_hotKind = ZNone; Redraw(); }
            return hit;
        }
        case WM_NCMOUSEMOVE:
            if (wp == HTMAXBUTTON) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd, 0};
                TrackMouseEvent(&tme);
            }
            break;
        case WM_NCMOUSELEAVE:
            if (g_hotKind == ZCapMax) { g_hotKind = ZNone; Redraw(); }
            break;
        case WM_NCLBUTTONDOWN:
            if (wp == HTMAXBUTTON) return 0;
            break;
        case WM_NCLBUTTONUP:
            if (wp == HTMAXBUTTON) { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return 0; }
            break;
        case WM_NCACTIVATE:
            Redraw();
            return DefWindowProcW(hwnd, msg, wp, -1);
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) {
                g_activatedAt = GetTickCount();
                if (g_drivesStale) { g_drivesStale = false; ListDrivesAsync(hwnd); ListNetworkAsync(hwnd); }   // skipped while hidden
            }
            else { KillTimer(hwnd, TIMER_CLICKRENAME); g_clickRenameRow = -1; }
            Redraw();
            break;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize = {(LONG)(720 * g_scale), (LONG)(440 * g_scale)};
            return 0;
        }
        case WM_SIZE:
            if (g_rt) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                g_rt->Resize(D2D1::SizeU(std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom)));
            }
            Redraw();
            return 0;
        case WM_DPICHANGED: {
            g_dpi = HIWORD(wp);
            g_scale = g_dpi / 96.0f;
            IconsInit(g_dpi >= 120);
            if (g_rt) g_rt->SetDpi((float)g_dpi, (float)g_dpi);
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            Redraw();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            Paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) { SetCursorFor(g_hotKind); return TRUE; }
            break;
        case WM_MOUSEMOVE: OnMouseMove(Px2Dip(GET_X_LPARAM(lp)), Px2Dip(GET_Y_LPARAM(lp))); return 0;
        case WM_MOUSELEAVE:
            g_tracking = false;
            HoverPvHide();
            if (g_drag == Drag::None && (g_hotKind != ZNone || g_hotRow >= 0)) { g_hotKind = ZNone; g_hotIdx = -1; g_hotRow = -1; Redraw(); }
            return 0;
        case WM_LBUTTONDOWN: OnLButtonDown(Px2Dip(GET_X_LPARAM(lp)), Px2Dip(GET_Y_LPARAM(lp)), false); return 0;
        case WM_LBUTTONDBLCLK: {
            float x = Px2Dip(GET_X_LPARAM(lp)), y = Px2Dip(GET_Y_LPARAM(lp));
            if (y < kTitleH && HitZoneTop(x, y).kind == ZNone) { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return 0; }
            OnLButtonDown(x, y, true);
            return 0;
        }
        case WM_LBUTTONUP: OnLButtonUp(Px2Dip(GET_X_LPARAM(lp)), Px2Dip(GET_Y_LPARAM(lp))); return 0;
        case WM_MBUTTONUP: OnMiddleClick(Px2Dip(GET_X_LPARAM(lp)), Px2Dip(GET_Y_LPARAM(lp))); return 0;
        case WM_RBUTTONUP: OnRightClick(Px2Dip(GET_X_LPARAM(lp)), Px2Dip(GET_Y_LPARAM(lp))); return 0;
        case WM_XBUTTONUP:
            if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) GoBack(T());
            else GoForward(T());
            return TRUE;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            OnWheel(Px2Dip(pt.x), Px2Dip(pt.y), GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        }
        case WM_CAPTURECHANGED:
            if ((HWND)lp != hwnd && g_drag != Drag::None) {
                if (g_drag == Drag::Splitter || g_drag == Drag::Column) ConfigSave();
                if (g_drag == Drag::PaneSplit) { SplitStore(); ConfigSave(); }
                if (g_drag == Drag::Tab) TabSplitDropCancel();
                g_drag = Drag::None;
                Redraw();
            }
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (msg == WM_SYSKEYDOWN && wp == VK_F4) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }   // no WS_SYSMENU, so do Alt+F4 ourselves
            if (wp == VK_ESCAPE && g_drag == Drag::Tab) {   // Esc calls off a tab drag (split / new window)
                g_drag = Drag::None;
                TabSplitDropCancel();
                if (g_tabTearing) { g_tabTearing = false; TabGhostHide(); }
                if (GetCapture() == hwnd) ReleaseCapture();
                Redraw();
                return 0;
            }
            if (msg == WM_SYSKEYDOWN && wp == VK_SPACE) {   // Alt+Space system menu (also no WS_SYSMENU)
                RECT wr;
                GetWindowRect(hwnd, &wr);
                ShowSystemMenu(hwnd, wr.left + (int)(8 * g_scale), wr.top + (int)(kTitleH * g_scale));
                return 0;
            }
            bool handledSys = msg == WM_SYSKEYDOWN && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_UP || wp == 'D' || wp == VK_RETURN);
            if (msg == WM_SYSKEYDOWN && !handledSys && wp != VK_F10) break;
            OnKeyDown((UINT)wp);
            return 0;
        }
        case WM_SYSCHAR:
            return 0;   // (Alt+Space is handled in WM_SYSKEYDOWN)
        case WM_NCRBUTTONUP:
            if (wp == HTCAPTION) { ShowSystemMenu(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); return 0; }
            break;
        case WM_CHAR: {
            wchar_t ch = (wchar_t)wp;
            if (g_focus == Focus::List) {
                if (ch >= 0x20 && GetKeyState(VK_CONTROL) >= 0) TypeAhead(ch);
                return 0;
            }
            if (g_tour.open) return 0;
            if (g_focus == Focus::Jump) {
                if (g_jump.input.OnChar(ch)) JumpRefresh();
                return 0;
            }
            if (g_focus == Focus::Palette) {
                if (g_pal.input.OnChar(ch)) PaletteRefresh();
                return 0;
            }
            TextInput* in = g_focus == Focus::Search ? &T().filter : g_focus == Focus::Path ? &g_pathInput : &g_renameInput;
            if (in->OnChar(ch)) {
                if (g_focus == Focus::Search) OnFilterChanged();
                Redraw();
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == TIMER_UPDATE_CHECK) { AutoUpdateOnTimer(); return 0; }
            if (wp == TIMER_TOAST) { ExpireToasts(); return 0; }
            if (wp == TIMER_HOVERPV) {
                KillTimer(hwnd, TIMER_HOVERPV);
                // only list view (grid already shows pictures), only when nothing else is going on
                if (g_hpv.row >= 0 && g_hpv.pane >= 0 && g_hpv.pane < SplitCount(g_split) && PaneAt(g_hpv.pane).viewMode == ViewList &&
                    g_drag == Drag::None && !OverlayOpen() && g_focus != Focus::Rename && GetForegroundWindow() == hwnd &&
                    GetKeyState(VK_LBUTTON) >= 0 && GetKeyState(VK_RBUTTON) >= 0) {
                    g_hpv.shown = true;
                    g_hpv.shownAt = GetTickCount();
                    Redraw();
                }
                return 0;
            }
            if (wp == TIMER_CLICKRENAME) {
                KillTimer(hwnd, TIMER_CLICKRENAME);
                Pane& t = T();
                if (g_clickRenameRow >= 0 && g_clickRenameRow == t.focus && SelectedCount(t) == 1 && g_focus == Focus::List &&
                    g_drag == Drag::None && !g_ql.open && !g_jump.open && !g_pal.open && !g_tour.open && GetForegroundWindow() == hwnd)
                    BeginRename();
                g_clickRenameRow = -1;
                return 0;
            }
            if (wp == TIMER_TOUR) { KillTimer(hwnd, TIMER_TOUR); if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) MainStartTour(); return 0; }
            if (wp == TIMER_HOP) {   // (PaintFileHop sets it again while a transfer is still running)
                KillTimer(hwnd, TIMER_HOP);
                if (QueueBusy()) Redraw();
                return 0;
            }
            if (wp == TIMER_ANIM) {
                if ((int)(GetTickCount() - g_animUntil) >= 0) KillTimer(hwnd, TIMER_ANIM);
                Redraw();
                return 0;
            }
            if (wp == TIMER_HEALTHY) { KillTimer(hwnd, TIMER_HEALTHY); AutoUpdateOnStarted(); return 0; }
            if (wp == TIMER_TRIM) {   // nothing has been drawn for a few seconds
                KillTimer(hwnd, TIMER_TRIM);
                gfx::TextCacheClear();
                HeapCompact(GetProcessHeap(), 0);
                return 0;
            }
            switch (wp) {
                case TIMER_PREVIEW: KillTimer(hwnd, TIMER_PREVIEW); ShowHandlerNow(); return 0;
                case TIMER_QUEUECLOSE:
                    KillTimer(hwnd, TIMER_QUEUECLOSE);
                    if (!QueueBusy() && !g_queueTouched) { g_queueOpen = false; QueueClearFinished(); Redraw(); }
                    return 0;
                case TIMER_SCROLL: {
                    bool moving = false;
                    float k = g_config.animation == L"none" ? 1.0f : g_config.animation == L"fast" ? 0.5f : 0.32f;
                    for (auto& pn : TB().pane) {
                        float d = pn.scrollTarget - pn.scroll;
                        if (std::fabs(d) < 0.5f) pn.scroll = pn.scrollTarget;
                        else { pn.scroll += d * k; moving = true; }
                    }
                    if (!moving) KillTimer(hwnd, TIMER_SCROLL);
                    if (g_hwnd) {
                        POINT pt;
                        GetCursorPos(&pt);
                        ScreenToClient(hwnd, &pt);
                        UpdateHover(Px2Dip(pt.x), Px2Dip(pt.y));
                    }
                    Redraw();
                    return 0;
                }
                case TIMER_CARET: {
                    if (g_focus == Focus::List) { KillTimer(hwnd, TIMER_CARET); g_caretTimer = false; return 0; }
                    TextInput* in = g_focus == Focus::Jump ? &g_jump.input : g_focus == Focus::Palette ? &g_pal.input : g_focus == Focus::Search ? &T().filter :
                                    g_focus == Focus::Path ? &g_pathInput : &g_renameInput;
                    in->caretOn = !in->caretOn;
                    Redraw();
                    return 0;
                }
                case TIMER_REFRESH:
                case TIMER_REFRESH1:
                case TIMER_REFRESH2:
                case TIMER_REFRESH3: {
                    KillTimer(hwnd, wp);
                    if (g_tabs.empty()) return 0;
                    int slot = 0;
                    for (int k = 0; k < kMaxPanes; ++k) if (RefreshTimer(k) == wp) slot = k;
                    if (!SlotVisible(slot)) return 0;
                    Pane& p = TB().pane[slot];
                    if (!(g_focus == Focus::Rename && &p == &T()) && !p.searchActive && p.tagFilter.empty()) Load(p, true);
                    return 0;
                }
                case TIMER_SEARCH:
                    KillTimer(hwnd, TIMER_SEARCH);
                    if (!g_tabs.empty()) StartSearch(T(), T().filter.text);
                    return 0;
                case TIMER_STATUS:
                    KillTimer(hwnd, TIMER_STATUS);
                    g_statusMsg.clear();
                    Redraw();
                    return 0;
                case TIMER_DRIVES:
                    // free space on the drives; nobody sees it while Strata is minimized or in the tray
                    // (drives plugged in or removed still arrive as WM_DEVICECHANGE)
                    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) g_drivesStale = true;
                    else { ListDrivesAsync(hwnd); ListNetworkAsync(hwnd); }
                    return 0;
                case TIMER_MARQUEE: {
                    if (g_drag != Drag::Marquee) { KillTimer(hwnd, TIMER_MARQUEE); return 0; }
                    POINT pt;
                    GetCursorPos(&pt);
                    ScreenToClient(hwnd, &pt);
                    float y = Px2Dip(pt.y);
                    Pane& t = T();
                    float step = 0;
                    if (y < g_rcList.top + 10) step = -(g_rcList.top + 10 - y) * 0.6f - 4;
                    else if (y > g_rcList.bottom - 10) step = (y - g_rcList.bottom + 10) * 0.6f + 4;
                    if (step == 0) { KillTimer(hwnd, TIMER_MARQUEE); return 0; }
                    t.scroll = t.scrollTarget = t.scroll + step;
                    ClampScroll(t);
                    g_marqueeB.y = std::clamp(y, g_rcList.top, g_rcList.bottom) - g_rcList.top + t.scroll;
                    ApplyMarquee();
                    Redraw();
                    return 0;
                }
            }
            break;
        case WM_STRATA_LISTING: OnListing(reinterpret_cast<Listing*>(lp)); return 0;
        case WM_STRATA_ICONS: OnIcons(reinterpret_cast<IconBatch*>(lp)); return 0;
        case WM_STRATA_STORAGE: OnStorage(reinterpret_cast<std::vector<DriveExtra>*>(lp)); return 0;
        case WM_STRATA_EJECT: OnEjected(reinterpret_cast<EjectResult*>(lp)); return 0;
        case WM_STRATA_IMAGES: OnImages(reinterpret_cast<ImageProgress*>(lp)); return 0;
        case WM_STRATA_DRIVES: OnDrives(reinterpret_cast<std::vector<DriveInfo>*>(lp)); return 0;
        case WM_STRATA_PHOTODATES: OnPhotoDates(reinterpret_cast<PhotoDates*>(lp)); return 0;
        case WM_STRATA_NETWORK: OnNetwork(reinterpret_cast<std::vector<NetPlace>*>(lp)); return 0;
        case WM_STRATA_NETRECONNECT: OnNetReconnect(reinterpret_cast<NetReconnect*>(lp)); return 0;
        case WM_STRATA_OPDONE: OnOpDone(reinterpret_cast<OpResult*>(lp)); return 0;
        case WM_STRATA_JOBDONE: OnJobDone(reinterpret_cast<JobResult*>(lp)); return 0;
        case WM_STRATA_QUEUEASK: OnQueueAsk(reinterpret_cast<QueueAsk*>(lp)); return 0;
        case WM_STRATA_QUEUE: Redraw(); return 0;
        case WM_STRATA_SIZES:
            // New folder sizes only change the order of panes sorted by size (or the Space view); other
            // panes just need their size bars rescaled. Panes off screen catch up when they are drawn.
            for (int ti = 0; ti < (int)g_tabs.size(); ++ti)
                for (int k = 0; k < kMaxPanes; ++k) {
                    Pane& pn = g_tabs[ti].pane[k];
                    if (!pn.loaded || DriveView(pn)) continue;
                    if (!OrderUsesSizes(pn)) { RefreshSizeBars(pn); continue; }
                    if (ti == g_active && SlotVisible(k)) { BuildView(pn); pn.sizesStale = false; }
                    else pn.sizesStale = true;
                }
            Redraw();
            return 0;
        case WM_STRATA_UPDATE: AutoUpdateOnStatus(); OnUpdateStatus(); return 0;
        case WM_STRATA_THUMB: OnThumb(reinterpret_cast<ThumbResult*>(lp)); return 0;
        case WM_STRATA_PREVIEW: OnPreview(reinterpret_cast<PreviewResult*>(lp)); return 0;
        case WM_STRATA_GIT: OnGit(reinterpret_cast<GitResult*>(lp)); return 0;
        case WM_STRATA_INDEX: SettingsOnUpdateStatus(); return 0;
        case WM_STRATA_TRAY: TrayOnMessage(hwnd, lp); return 0;
        case WM_STRATA_SEARCH: OnSearch(reinterpret_cast<SearchBatch*>(lp)); return 0;
        case WM_STRATA_COMPARE: OnCompare(reinterpret_cast<CompareCheck*>(lp)); return 0;
        case WM_STRATA_DUPES: OnDupes(reinterpret_cast<DupesBatch*>(lp)); return 0;
        case WM_STRATA_DIRCHANGED:
            if ((uint64_t)wp == WatchGeneration((int)lp)) SetTimer(hwnd, RefreshTimer((int)lp), 350, nullptr);
            return 0;
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) ListDrivesAsync(hwnd);
            return TRUE;
        case WM_SETTINGCHANGE:
            FormatDateReset();   // the date format may have changed
            if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) ApplyTheme();
            break;
        case WM_TIMECHANGE:
            FormatDateReset();
            Redraw();
            break;
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            ApplyTheme();
            break;
        case WM_COPYDATA: {
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (SearchHandleCopyData(hwnd, cds)) return TRUE;
            if (cds && cds->dwData == kCopyDataTabList) {
                // another Strata window wants our tabs for its tab search: answer with a message of our own
                std::wstring who(reinterpret_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!who.empty() && who.back() == 0) who.pop_back();
                size_t bar = who.find(L'|');
                HWND asker = (HWND)(uintptr_t)_wcstoui64(who.substr(0, bar).c_str(), nullptr, 10);
                std::wstring payload = (bar == std::wstring::npos ? L"0" : who.substr(bar + 1)) + L'\x1d' + TabListPayload();
                COPYDATASTRUCT reply{kCopyDataTabListReply, (DWORD)((payload.size() + 1) * sizeof(wchar_t)), (PVOID)payload.c_str()};
                DWORD_PTR r = 0;
                if (IsWindow(asker)) SendMessageTimeoutW(asker, WM_COPYDATA, (WPARAM)hwnd, (LPARAM)&reply, SMTO_ABORTIFHUNG, 1000, &r);
                return TRUE;
            }
            if (cds && cds->dwData == kCopyDataTabListReply) {
                std::wstring all(reinterpret_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!all.empty() && all.back() == 0) all.pop_back();
                size_t gs = all.find(L'\x1d');
                int windowNo = _wtoi(all.substr(0, gs).c_str());
                std::wstring list = gs == std::wstring::npos ? L"" : all.substr(gs + 1);
                size_t a = 0;
                while (a < list.size()) {
                    size_t b = list.find(L'\x1e', a);
                    if (b == std::wstring::npos) b = list.size();
                    std::wstring rec = list.substr(a, b - a);
                    size_t f1 = rec.find(L'\x1f'), f2 = f1 == std::wstring::npos ? f1 : rec.find(L'\x1f', f1 + 1);
                    if (f2 != std::wstring::npos)
                        g_remoteTabs.push_back({(HWND)wp, _wtoi(rec.substr(f2 + 1).c_str()), rec.substr(0, f1), rec.substr(f1 + 1, f2 - f1 - 1), windowNo});
                    a = b + 1;
                }
                return TRUE;
            }
            if (cds && cds->dwData == kCopyDataTabActivate) {
                std::wstring n(reinterpret_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                int i = _wtoi(n.c_str());
                if (i >= 0 && i < (int)g_tabs.size()) ActivateTab(i);
                ShowMainWindow();
                Redraw();
                return TRUE;
            }
            if (cds && cds->dwData == kCopyDataTabMove) {
                std::wstring all(reinterpret_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!all.empty() && all.back() == 0) all.pop_back();
                std::vector<std::wstring> f;
                size_t a = 0;
                for (size_t b; (b = all.find(L'\x1f', a)) != std::wstring::npos; a = b + 1) f.push_back(all.substr(a, b - a));
                f.push_back(all.substr(a));
                if (f.size() < 5) return FALSE;
                int at = AddTab(f[0], true, (int)g_tabs.size(), &f[1], std::clamp(_wtoi(f[2].c_str()), 0, kMaxPanes - 1));
                g_tabs[at].color = (uint32_t)wcstoul(f[3].c_str(), nullptr, 10);
                g_tabs[at].locked = f[4] == L"1";
                ShowMainWindow();
                Redraw();
                return TRUE;
            }
            if (cds && cds->dwData == 0x5354 /*'ST'*/) {
                std::wstring path(reinterpret_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!path.empty() && path.back() == 0) path.pop_back();
                ShowMainWindow();
                if (!path.empty()) MainOpenPath(path, true);
            }
            return TRUE;
        }
        case WM_CLOSE:
            if (g_focus == Focus::Rename) CommitRename(true);
            if (!g_secondary) SaveSession();
            if (wp != 1 && g_config.keepInTray && !g_secondary) {
                // stay ready in the tray for instant opening
                ShowWindow(hwnd, SW_HIDE);
                PreviewHandlerClose();
                g_pv.handlerShown = false;
                SettingsClose();
                return 0;
            }
            if (QueueBusy() && !ConfirmDialog(hwnd, L"A file transfer is still running", L"Quitting cancels it. Files already copied stay where they are.",
                                              L"Quit and cancel", true)) return 0;
            QueueShutdown();
            SettingsClose();
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            VisitsSave(true);
            WatchFolder(hwnd, 0, L"");
            WatchFolder(hwnd, 1, L"");
            PreviewClear();
            TrayRemove();
            DragDropRevoke(hwnd);
            DiscardDevice();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================ public
void MainOpenPath(const std::wstring& raw, bool newTab) {
    std::wstring p = NormalizeFolder(raw);
    if (!p.empty() && !IsDirectory(p)) {
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring parent = PathParent(p);
            int i = newTab ? AddTab(parent, true, (int)g_tabs.size()) : g_active;
            Pane& pn = g_tabs[i].pane[g_tabs[i].active];
            if (!newTab) Navigate(pn, parent);
            pn.selectAfterLoad = PathLeaf(p);
            return;
        }
        p.clear();
    }
    if (newTab) AddTab(p, true, (int)g_tabs.size());
    else Navigate(T(), p);
}

HWND MainCreate(HINSTANCE inst, const std::vector<std::wstring>& openPaths, bool startHidden, const wchar_t* cmdLine) {
    if (!gfx::Init()) { Log(L"Direct2D init failed"); return nullptr; }
    TagsLoad();
    CreateFormats();
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = STRATA_WNDCLASS;
    RegisterClassExW(&wc);

    // initial placement
    RECT r = g_secondary ? g_newWin.rect : g_config.windowRect;
    bool haveRect = r.right - r.left > 300 && r.bottom - r.top > 200;
    if (haveRect) {
        // make sure it's on a monitor
        HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
        if (!mon) haveRect = false;
    }
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = CW_USEDEFAULT, h = CW_USEDEFAULT;
    if (haveRect) { x = r.left; y = r.top; w = r.right - r.left; h = r.bottom - r.top; }
    else {
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        float s = GetDpiForSystem() / 96.0f;
        w = std::min((int)(1280 * s), (int)(mi.rcWork.right - mi.rcWork.left) - 80);
        h = std::min((int)(800 * s), (int)(mi.rcWork.bottom - mi.rcWork.top) - 80);
        x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    }
    g_hwnd = CreateWindowExW(0, STRATA_WNDCLASS, L"Strata", (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) | WS_CLIPCHILDREN, x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) { Log(L"CreateWindow failed %lu", GetLastError()); return nullptr; }
    g_dpi = GetDpiForWindow(g_hwnd);
    g_scale = g_dpi / 96.0f;
    IconsInit(g_dpi >= 120);
    ApplyTheme();
    // re-run WM_NCCALCSIZE now that the custom frame is in place
    SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    // background engines
    QueueInit(g_hwnd);
    SizesInit(g_hwnd);
    IndexInit(g_hwnd);
    if (!g_secondary) {   // only the first window updates Strata and looks after Windows integration
        AutoUpdateInit(g_hwnd, cmdLine);
        g_releaseAppForUpdate = ReleaseForUpdate;
        AutoUpdateApplySettings();
        DefaultFileManagerRepairPath();
    }

    // drag and drop into Strata: onto a folder row, a pane, a tab, a pin or a drive
    DropHandlers dh;
    dh.targetAt = [](POINT cp) -> std::wstring {
        float x = Px2Dip(cp.x), y = Px2Dip(cp.y);
        Zone z = HitZoneTop(x, y);
        switch (z.kind) {
            case ZList: {
                Pane& pn = PaneAt(z.pane);
                if (DriveView(pn) || !pn.archive.empty()) {
                    int v = ItemAt(pn, x, y);
                    return (DriveView(pn) && v >= 0) ? pn.items[pn.view[v]].path : L"";
                }
                int v = ItemAt(pn, x, y);
                if (v >= 0 && pn.items[pn.view[v]].isDir()) return ItemPath(pn, pn.items[pn.view[v]]);
                return (pn.searchActive || !pn.tagFilter.empty()) ? L"" : pn.path;
            }
            case ZTab: { const Tab& tb = g_tabs[z.idx]; return tb.pane[tb.active].path; }
            case ZSidePin: return g_config.pins[z.idx].path;
            case ZSideDrive: return g_drives[z.idx].root;
            case ZSideRecent: return g_config.recentFolders[z.idx];
            case ZSideNet: return z.idx < (int)g_net.size() && g_net[z.idx].state == 1 ? g_net[z.idx].path : std::wstring();
            case ZCrumb: return g_crumbs[z.idx].path;
            default: return L"";
        }
    };
    dh.hover = [](const std::wstring& folder) {
        if (folder != g_dropFolder) { g_dropFolder = folder; Redraw(); }
    };
    dh.drop = [](const std::vector<std::wstring>& paths, const std::wstring& folder, DWORD effect) {
        g_dropFolder.clear();
        if (effect & DROPEFFECT_LINK) {
            for (auto& p : paths) CreateShortcutIn(p, folder);
            ReloadPanesFor({PathJoin(folder, L"x")});
        } else {
            StartTransfer((effect & DROPEFFECT_MOVE) ? JobKind::Move : JobKind::Copy, paths, folder);
        }
        SetForegroundWindow(g_hwnd);
    };
    DragDropRegister(g_hwnd, dh);

    // tabs: restored session, then anything passed on the command line
    SplitLoad();
    if (g_secondary) {
        int at = AddTab(g_newWin.left, false, -1, &g_newWin.right, g_newWin.pane);
        g_tabs[at].color = g_newWin.color;
        g_tabs[at].locked = g_newWin.locked;
        g_tabs[at].born = 0;
    } else if (g_config.restoreSession)
        for (auto& st : g_config.session) {
            std::wstring l = st.left.empty() || IsDirectory(st.left) || !ArchiveOf(st.left).empty() ? st.left : L"";
            std::wstring r2 = st.right.empty() || IsDirectory(st.right) || !ArchiveOf(st.right).empty() ? st.right : L"";
            std::vector<std::wstring> all = st.panes;
            for (auto& x : all) if (!(x.empty() || IsDirectory(x) || !ArchiveOf(x).empty())) x = l;
            int at = AddTab(l, false, -1, &r2, st.activePane, all.empty() ? nullptr : &all);
            g_tabs[at].locked = st.locked;
            g_tabs[at].color = st.color;
            g_tabs[at].born = 0;
        }
    int active = g_secondary ? 0 : std::clamp(g_config.sessionActive, 0, std::max(0, (int)g_tabs.size() - 1));
    for (auto& p : openPaths) { MainOpenPath(p, true); active = (int)g_tabs.size() - 1; }
    bool startMissing = false;
    if (g_tabs.empty()) {
        // the start page (Settings > General > Start page; This PC with your home folder beside it by default)
        std::wstring first = StartPagePath(&startMissing), second = StartPageSecond(first);
        Log(L"Start page (%ls): %ls", g_config.startPage.c_str(), first.empty() ? L"This PC" : first.c_str());
        AddTab(first, false, -1, &second, 0);
    }
    g_active = std::clamp(active, 0, (int)g_tabs.size() - 1);
    WatchActive();
    ListDrivesAsync(g_hwnd);
    ListNetworkAsync(g_hwnd);
    SetTimer(g_hwnd, TIMER_DRIVES, 60 * 1000, nullptr);
    if (!g_secondary && (g_config.keepInTray || StartWithWindowsEnabled())) TrayAdd(g_hwnd);

    if (!startHidden) {
        ShowWindow(g_hwnd, g_config.maximized && !g_secondary ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
        if (g_secondary) SetForegroundWindow(g_hwnd);
        UpdateWindow(g_hwnd);
        // the first time Strata ever opens: a short tour (Help > Take the tour shows it again)
        if (g_configFirstRun && !g_config.tourDone && !g_secondary) SetTimer(g_hwnd, TIMER_TOUR, 700, nullptr);
    }
    if (!CrashGuardMessage().empty()) SetStatus(CrashGuardMessage());
    if (startMissing) SetStatus(L"Your start folder " + g_config.startFolder + L" isn't there, so Strata opened This PC");
    if (!AutoUpdateFailedVersion().empty())
        SetStatus(L"The update to " + AutoUpdateFailedVersion() + L" didn't start, so Strata " STRATA_VERSION L" was restored");
    return g_hwnd;
}
