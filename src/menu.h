// Strata - themed popup menus
//
// Strata's own menus (the ⋯ menu, command bar, tabs, sidebar, folder background …) are built with the
// normal AppendMenuW calls and shown with ThemedMenu() instead of TrackPopupMenuEx: same items, same
// return value, drawn in Strata's theme (rounded card, accent hover, check marks, icons, quiet shortcuts).
// The right-click menu on files is themed too: the Windows shell's own entries (7-Zip, …) sit in a submenu
// that MenuHost marks as the shell's, so they keep their icons and fill themselves in when opened.
#pragma once
#include "common.h"
#include <functional>

// Hands part of a themed menu to the Windows shell (an IContextMenu). The submenus listed in `foreign`, and
// everything under them, are the shell's: their item data isn't Strata's, their icons are the shell's
// bitmaps, and `handler` gets WM_INITMENUPOPUP / WM_MEASUREITEM / WM_DRAWITEM for them, as a window would.
struct MenuHost {
    std::vector<HMENU> foreign;
    std::function<bool(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result)> handler;
};

// Like TrackPopupMenuEx(menu, TPM_RETURNCMD | flags, x, y, owner): returns the chosen command id, or 0.
// Supports TPM_RIGHTALIGN / TPM_BOTTOMALIGN / TPM_CENTERALIGN. `avoid` (screen coords) is kept clear,
// e.g. the button the menu drops from.
UINT ThemedMenu(HMENU menu, UINT flags, int x, int y, HWND owner, const RECT* avoid = nullptr, const MenuHost* host = nullptr);

// Optional icon for an item (a Segoe Fluent/MDL2 glyph), shown in the menu's icon column.
void MenuIcon(HMENU menu, UINT id, wchar_t glyph);

// Shows the item as a square button (icon over a short label) in a row with the tiles next to it, like the
// Cut / Copy / Rename / Delete row at the top of the Windows 11 menu.
void MenuTile(HMENU menu, UINT id, wchar_t glyph);
