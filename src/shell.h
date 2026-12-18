// Strata - Windows shell integration: icons, context menus, file operations, clipboard
#pragma once
#include "common.h"
#include <d2d1.h>
#include <functional>

// ---- icons (system image list -> Direct2D bitmaps, cached per render target)
void IconsInit(bool large);                      // large = 32px source images (high DPI)
ID2D1Bitmap* IconBitmap(ID2D1RenderTarget* rt, int index);
void IconsDiscard();                             // render target lost / DPI changed

// ---- file operations (run on a worker thread using the Windows copy engine)
enum class OpKind { Copy, Move, Recycle, Delete };
struct OpResult {
    OpKind kind;
    bool ok = false;
    bool aborted = false;
    HRESULT hr = S_OK;
    std::wstring dest;
    std::vector<std::wstring> sources;
};
void FileOpAsync(HWND owner, OpKind kind, const std::vector<std::wstring>& sources, const std::wstring& destFolder);
bool RenameItem(HWND owner, const std::wstring& path, const std::wstring& newName, std::wstring* error);
std::wstring UniqueName(const std::wstring& folder, const std::wstring& base, const std::wstring& ext);

// ---- clipboard (interoperates with File Explorer)
bool ClipboardSetFiles(HWND owner, const std::vector<std::wstring>& paths, bool cut);
bool ClipboardGetFiles(std::vector<std::wstring>& paths, bool& cut);
bool ClipboardHasFiles();
void ClipboardSetText(HWND owner, const std::wstring& text);

// ---- launching
// Opens a file with its default program. If the item is a shortcut to a folder, returns false and sets *folderTarget.
bool OpenItem(HWND owner, const std::wstring& path, std::wstring* folderTarget);
void OpenTerminal(const std::wstring& folder);
bool CreateShortcutIn(const std::wstring& target, const std::wstring& folder);
void ShowProperties(HWND owner, const std::vector<std::wstring>& paths);
// Put items deleted to the Recycle Bin back where they were. Returns how many were restored.
size_t RestoreFromRecycleBin(HWND owner, const std::vector<std::wstring>& originalPaths);
// Shell-backed operations for items the copy engine can't handle (e.g. inside zip files)
void ShellCopyOut(HWND owner, const std::vector<std::wstring>& sources, const std::wstring& destFolder);
// Copy one item out of an archive into a temp folder (blocking). Returns the extracted path.
bool ExtractToTemp(HWND owner, const std::wstring& path, std::wstring& out);
// The labels (without '&') of the Windows menu entries Strata has seen, for Settings > Context menu
void ContextMenuSeen(std::vector<std::wstring>& out);

// ---- context menu
// The right-click menu on files: the caller builds Strata's own part (ids kMenuExtraBase + id, icons with MenuIcon /
// MenuTile) and marks where the Windows entries go with the two slot ids below. The menu is shown themed; the
// Windows entries Strata already offers (Open, Cut, Copy, Rename, Delete, Properties, Copy as path, …) and
// exact repeats are left out, and the rest goes under "More options". Shift+right-click keeps every Windows
// entry, extended ones too. Returns the chosen Strata id (>0), 0 if nothing / a shell command ran, or -1 if the
// shell verb was intercepted via `onVerb`. Destroys `menu`.
constexpr UINT kMenuExtraBase = 0x7000;
constexpr UINT kMenuSlotOpenWith = kMenuExtraBase + 0xFF0;   // becomes Windows' "Open with" submenu, if there is one
constexpr UINT kMenuSlotMore = kMenuExtraBase + 0xFF1;       // becomes "More options", if anything is left
int ShowItemContextMenu(HWND owner, POINT screenPt, const std::wstring& folder, const std::vector<std::wstring>& paths,
                        HMENU menu, const std::function<bool(const std::wstring& verb)>& onVerb);
// Lets submenus such as "Send to" and "Open with" draw while a shell menu is open.
bool ShellMenuHandleMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);
