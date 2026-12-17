// Strata - compare two folders (dual pane): what's only on one side, newer, older or different
#pragma once
#include "fs.h"

enum CmpState : uint8_t {
    CmpNone = 0,      // not compared
    CmpSame,          // same on both sides
    CmpOnlyHere,      // missing on the other side
    CmpNewer,         // newer than the other side's copy
    CmpOlder,         // older than the other side's copy
    CmpChanged,       // different, but neither is newer (same date, different size or contents; or a file vs a folder)
    CmpFolderDiff,    // a folder on both sides whose contents differ
    CmpChecking,      // still being checked in the background
};

// One background answer: the folder (or, comparing contents, the file) `name` is the same on both sides or not.
struct CompareCheck {
    int tab = 0;
    uint64_t gen = 0;
    std::wstring name;
    bool folder = false;
    bool same = false;
};

// Same modified time, allowing for FAT / network drives that round to 2 seconds.
bool CompareSameTime(const FILETIME& a, const FILETIME& b);

// Checks folders present on both sides (deep) and, when `contents` is set, same-size files byte by byte.
// Each answer arrives as WM_STRATA_COMPARE with a CompareCheck*. A newer call for the same tab cancels this one.
void CompareCheckAsync(HWND notify, int tab, uint64_t gen, const std::wstring& left, const std::wstring& right,
                       const std::vector<std::wstring>& folders, const std::vector<std::wstring>& files, bool contents);
void CompareCancel(int tab);

// Plans "copy new and newer": walks `src` against `dst` and lists (from, to) pairs for items missing in `dst`
// and files newer in `src`. Counts what it found. Same-date files that differ are left alone (counted in `skipped`).
void SyncPlan(const std::wstring& src, const std::wstring& dst, std::vector<std::pair<std::wstring, std::wstring>>& pairs,
              size_t& added, size_t& updated, size_t& skipped, uint64_t& bytes);
