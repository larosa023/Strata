// Strata - "Open terminal here" and the user's own right-click actions (Settings > Actions)
#pragma once
#include "config.h"

// Opens the terminal chosen in Settings > Actions in `folder` (as administrator when asked).
void OpenTerminalHere(HWND owner, const std::wstring& folder, bool admin);

// Runs a custom action on the selected items (or the folder when nothing is selected).
// Placeholders in the arguments: {path} {paths} {folder} {name}. Returns false and sets *error when it couldn't start.
bool RunCustomAction(HWND owner, const CustomAction& a, const std::wstring& folder, const std::vector<std::wstring>& paths, std::wstring* error);

// Ready-made actions offered in Settings
struct ActionPreset { std::wstring name, program, args; };
std::vector<ActionPreset> ActionPresets();
