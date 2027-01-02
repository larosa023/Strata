// Strata - drives: safely removing them, and how healthy they are
#pragma once
#include "common.h"

struct DriveExtra {
    std::wstring root;
    bool ejectable = false;   // a USB / removable drive that Windows can safely remove (never the system drive)
    int health = -1;          // -1 unknown, 0 healthy, 1 warning, 2 failing
    std::wstring healthWhy;   // "Spare space is running low", "Used 93% of its rated life" …
    int tempC = -1;           // current temperature, if the drive reports it
    int wornPct = -1;         // NVMe "percentage used" (how much of its rated life is used up)
    uint64_t powerOnHours = 0;
    std::wstring model;       // "Samsung SSD 990 PRO 2TB"
    std::wstring bus;         // "NVMe", "SATA", "USB" …
};

// Looks the drives up now (slow: seconds), on the calling thread.
std::vector<DriveExtra> StorageQuery(const std::vector<std::wstring>& roots);
// Looks the drives up on a worker thread; posts WM_STRATA_STORAGE with a std::vector<DriveExtra>*.
void StorageQueryAsync(HWND notify, const std::vector<std::wstring>& roots);

// Safely removes a drive on a worker thread; posts WM_STRATA_EJECT with an EjectResult*.
struct EjectResult {
    std::wstring root;
    bool ok = false;
    std::wstring message;     // what to tell the user when it didn't work
};
void EjectDriveAsync(HWND notify, const std::wstring& root);
