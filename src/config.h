// Strata - settings, pins, tags, saved searches and session state
#pragma once
#include "common.h"

struct Pin {
    std::wstring path;
    std::wstring name;       // display name (empty = folder name)
    uint32_t color = 0;      // 0xRRGGBB color tag, 0 = none
};

struct TagDef {
    std::wstring id;         // stable id ("urgent", "t1699999")
    std::wstring name;       // display name
    uint32_t color = 0;      // 0xRRGGBB
};

struct SavedSearch {
    std::wstring name;
    std::wstring root;       // "" = everywhere
    std::wstring query;
};

struct SessionTab {
    std::wstring left, right;
    int activePane = 0;
    bool locked = false;      // a locked tab stays on its folder (navigating opens a new tab)
    uint32_t color = 0;       // tab color (0 = none)
    std::vector<std::wstring> panes;   // every pane slot's folder (split screen keeps up to 4); empty = only left/right
};

// A user-defined command on the right-click menu and the Tools menu (Settings > Actions)
struct CustomAction {
    std::wstring name;       // "Open in VS Code"
    std::wstring program;    // "code" or a full path to an .exe, .bat, .cmd or .ps1
    std::wstring args;       // may use {path} {paths} {folder} {name}
    bool admin = false;      // run as administrator
};

// Column ids, in default display order
enum ColumnId { ColName = 0, ColSize, ColModified, ColType, ColCount };

struct Config {
    std::vector<Pin> pins;
    std::vector<TagDef> tags;
    std::vector<SavedSearch> savedSearches;

    // ---- Appearance (keys shared with Foyer so theme files work in both)
    std::wstring theme = L"dark";          // dark, light, midnight, glass, ember, ocean, system, custom
    bool useWindowsAccent = true;
    uint32_t accentColor = 0x4CC2FF;       // 0xRRGGBB when not using the Windows accent
    std::wstring backdrop = L"mica";       // solid, mica, acrylic
    float opacity = 0.86f;                 // tint strength over the backdrop (0.4 - 1.0)
    float cornerRadius = 6.0f;             // 0 - 16
    bool accentGlow = false;               // Foyer key; unused by Strata
    std::wstring customTheme;              // name of the imported theme when theme == custom
    std::vector<std::pair<std::wstring, uint32_t>> customColors;   // color overrides from a theme file
    std::wstring fontFamily;               // "" = Segoe UI Variable / Segoe UI
    float fontSize = 13.0f;                // 11 - 16
    std::wstring density = L"comfortable"; // compact, comfortable
    std::wstring iconSize = L"medium";     // small, medium, large (list icons)
    std::wstring animation = L"smooth";    // none, fast, smooth
    bool respectHighContrast = true;

    // ---- Layout
    std::wstring layout = L"dual";         // dual, single
    float paneRatio = 0.5f;
    std::wstring split;                    // split screen arrangement (see window.cpp SplitParse); "" = two side by side
    bool showSidebar = true;
    bool showPreview = false;
    bool showStatusBar = true;
    bool showCommandBar = true;           // New / Cut / Copy / Paste / Rename / Delete / Sort / View bar under the toolbar
    bool showNavButtons = true;            // back / forward / up / refresh
    bool showViewSwitch = true;
    bool sidebarRecent = true;
    bool sidebarTags = true;
    bool sidebarSaved = true;
    float sidebarWidth = 230;
    float photoSize = 150;                 // photo view tile size (DIPs)
    float previewWidth = 320;

    // ---- Browsing
    bool showHidden = false;
    bool hoverPreview = true;             // rest the mouse on a file for a moment: a small preview card
    bool showExtensions = true;
    bool foldersFirst = true;
    bool rememberFolderViews = true;
    float columnWidth[ColCount] = {360, 96, 150, 150};
    bool columnVisible[ColCount] = {true, true, true, true};
    int sortColumn = ColName;
    bool sortDescending = false;
    std::vector<std::wstring> recentFolders;
    std::vector<std::wstring> sidebarOrder;       // section ids: pinned, drives, tags, saved, recent (dragged into place)
    std::vector<std::wstring> sidebarCollapsed;   // collapsed section ids
    std::vector<std::wstring> driveOrder;         // drive roots in the order the user dragged them (others follow)

    // ---- Folder sizes
    bool folderSizes = true;
    bool folderSizesNetwork = false;

    // ---- File operations
    bool confirmDelete = false;            // Recycle Bin deletes are undoable, so no prompt by default
    bool verifyCopies = false;
    std::wstring conflictDefault = L"ask"; // ask, skip, replace, keepboth
    bool skipErrors = false;

    // ---- Tools
    std::wstring terminal = L"auto";       // auto (Windows Terminal if installed), wt, pwsh, powershell, cmd
    std::vector<CustomAction> actions;     // custom right-click actions
    bool compareContents = false;          // folder compare also checks file contents (slower)
    bool compareOnlyDiffs = false;         // folder compare hides files that are the same on both sides

    // ---- Search
    bool useEverything = true;
    bool useIndex = false;                 // Strata's own whole-PC index
    bool searchNetwork = false;

    // ---- Context menu
    std::vector<std::wstring> hiddenMenuItems;   // labels (without &) of Windows menu entries to hide
    std::vector<std::wstring> seenMenuItems;     // entries seen recently, offered in Settings

    // ---- System
    bool keepInTray = false;               // closing the window keeps Strata ready in the tray
    bool defaultFileManager = false;       // mirrors the registry state

    // ---- Updates
    bool autoCheck = true;
    bool autoInstall = false;
    std::wstring channel = L"stable";      // stable, beta
    int checkHours = 6;
    double lastCheck = 0;                  // unix seconds
    std::wstring notifiedVersion;

    // ---- Window + session
    RECT windowRect{0, 0, 0, 0};
    bool maximized = false;
    std::vector<SessionTab> session;
    int sessionActive = 0;
    bool restoreSession = true;
    std::wstring startPage = L"thispc";   // what Strata opens to (when not reopening tabs): thispc, home, downloads, folder
    std::wstring startFolder;             // the folder picked when startPage == folder
    bool newTabStartPage = false;         // new tabs and windows open the start page (off: the folder you're in)
    bool stackVersions = true;            // Plans_rev1 / rev2 / rev3 collapse into one row
    bool soundOnFinish = true;            // soft chime when a long transfer finishes
    bool notifyOnFinish = true;           // toast (and a Windows notification when Strata isn't in front)
    bool tourDone = false;                // the first-run tour has been shown
};

extern Config g_config;
void ConfigLoad();
void ConfigSave();
// Set in a window made by dragging a tab out: its saves keep the main window's session and placement.
extern bool g_configSecondaryWindow;
// True when this start found no config.json (Strata's very first run here): the first-run tour shows
extern bool g_configFirstRun;
std::wstring ConfigPath();
void ConfigDefaultTags();

// Backup/restore everything (settings, pins, tags, saved searches, folder views, tag assignments) to one file
bool ConfigBackupTo(const std::wstring& path, std::wstring* error);
bool ConfigRestoreFrom(const std::wstring& path, std::wstring* error);

// Theme files (*.theme.json) shared across the suite
bool ThemeExport(const std::wstring& path, const std::wstring& name);
bool ThemeImport(const std::wstring& path, std::wstring* error);

// Per-folder view memory
struct FolderView { int sortColumn = ColName; bool sortDescending = false; int viewMode = 0; };
bool FolderViewGet(const std::wstring& folder, FolderView& out);
void FolderViewSet(const std::wstring& folder, const FolderView& v);

bool ReadUtf8File(const std::wstring& path, std::wstring& out);
bool WriteUtf8FileAtomic(const std::wstring& path, const std::wstring& text);
uint32_t ParseHexColor(const std::wstring& s, uint32_t def);
std::wstring HexColor(uint32_t c);
