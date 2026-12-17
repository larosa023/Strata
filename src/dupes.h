// Strata - find duplicate files under a folder or drive (same size, then same SHA-256)
#pragma once
#include "fs.h"

struct DupesBatch {
    int tab = 0;
    uint64_t gen = 0;
    bool done = false;                 // last message: `items` holds the result
    std::wstring phase;                // "Looking at files", "Comparing contents"
    size_t scanned = 0;                // files looked at
    uint64_t hashedBytes = 0, hashTotal = 0;
    std::vector<Item> items;           // done: every duplicate; Item::path is the full path, Item::group its set (1..n)
    std::vector<std::wstring> typeNames;
    size_t groups = 0;
    uint64_t wasted = 0;               // bytes freed by keeping one file of each set
    bool capped = false;               // stopped listing at the result limit
};

constexpr size_t kDupesMaxResults = 20000;

// Results and progress arrive as WM_STRATA_DUPES with a DupesBatch*. A newer listing or search for the same pane cancels it.
void DupesAsync(HWND notify, int tab, uint64_t gen, const std::wstring& root);
