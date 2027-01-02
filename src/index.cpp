// Strata - whole-PC index: every file and folder on the fixed drives, kept in memory and on disk
// (index.bin) so search is instant without Everything.
//
// Kept up to date live: each fixed drive is watched (ReadDirectoryChangesW on the drive root, the whole
// tree), so a file that's created, renamed, moved or deleted shows up (or goes away) in search within a
// moment. Watching costs nothing while nothing changes: the index thread sleeps until Windows reports
// a change. When Strata starts, or Windows says it lost track of changes (a huge burst), a catch-up pass
// looks at every indexed folder's "last changed" time and re-reads only the folders that changed. A full
// rebuild still runs once a day as a safety net (every 6 hours for drives that can't be watched, such as
// network drives).
//
// Watching the drive root needs no administrator rights (the NTFS change journal would). USB and other
// removable drives are not watched, so Strata never stops Windows from safely removing them.
#include "index.h"
#include "config.h"
#include "updater.h"
#include <winioctl.h>
#include <shellapi.h>
#include <thread>
#include <mutex>
#include <shared_mutex>
#include <ctime>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <sstream>
#include <functional>

namespace {  // file-local types (keeps them from clashing with same-named types in other files)
constexpr uint16_t kFolder = 1;    // a folder
constexpr uint16_t kDeleted = 2;   // gone (kept in place until the next rebuild; its subtree is hidden too)
constexpr uint16_t kNoKids = 4;    // a folder whose contents aren't indexed ($Recycle.Bin, junctions …)
constexpr uint32_t kNone = UINT32_MAX;

struct Entry {
    uint32_t parent;       // index of the parent folder entry (kNone for roots)
    uint32_t nameOff;      // offset into the name pool
    uint16_t nameLen;
    uint16_t flags;
    uint64_t size;
    uint64_t modified;     // FILETIME (folders: when their list of contents last changed)
};

struct IndexData {
    std::vector<Entry> entries;
    std::wstring names;             // original case (searches lowercase each name as they go)
    time_t built = 0;               // when the last full crawl finished
    uint32_t version = 0;           // file version it was loaded from (0 = crawled in this session)
    // lookup by (parent, lowercase name): open addressing, entry indices, kNone = empty
    std::vector<uint32_t> table;
    size_t tableUsed = 0;
    size_t deleted = 0;
    std::vector<uint32_t> roots;    // the drive root entries (a change on D: mustn't look through all of C: to find D:)
    size_t Live() const { return entries.size() - deleted; }
};

struct Watch {
    std::wstring root;      // "C:\"
    HANDLE dir = INVALID_HANDLE_VALUE;
    HANDLE ev = nullptr;
    OVERLAPPED ov{};
    std::vector<BYTE> buf;
    bool reading = false;
};

struct Change { DWORD action; std::wstring path; };

// ---------------------------------------------------------------- names and lookup
// Same result as CharLowerBuffW on the name (it maps each character on its own), with a quick path
// for plain ASCII letters, which most names are made of.
void LowerInto(const wchar_t* s, size_t n, std::wstring& out) {
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        wchar_t c = s[i];
        if (c < 0x80) { if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32); }
        else CharLowerBuffW(&c, 1);
        out[i] = c;
    }
}

uint64_t KeyHash(uint32_t parent, const wchar_t* lower, size_t n) {
    uint64_t h = 1469598103934665603ULL ^ ((uint64_t)parent * 0x9E3779B97F4A7C15ULL);
    for (size_t i = 0; i < n; ++i) { h ^= (uint16_t)lower[i]; h *= 1099511628211ULL; }
    return h ^ (h >> 29);
}

bool NameIs(const IndexData& d, const Entry& e, const std::wstring& lower, std::wstring& tmp) {
    if (e.nameLen != lower.size()) return false;
    LowerInto(d.names.data() + e.nameOff, e.nameLen, tmp);
    return tmp == lower;
}

void TableInsert(IndexData& d, uint32_t i, std::wstring& tmp);

void BuildTable(IndexData& d) {
    size_t want = (size_t)((d.Live() + 4096) / 0.85) + 1, cap = 1024;
    while (cap < want) cap <<= 1;
    d.table.assign(cap, kNone);
    d.table.shrink_to_fit();
    d.tableUsed = 0;
    d.roots.clear();
    std::wstring tmp;
    for (uint32_t i = 0; i < d.entries.size(); ++i) {
        if (d.entries[i].flags & kDeleted) continue;
        TableInsert(d, i, tmp);
        if (d.entries[i].parent == kNone) d.roots.push_back(i);
    }
}

void TableInsert(IndexData& d, uint32_t i, std::wstring& tmp) {
    if (d.table.empty() || d.tableUsed + 1 > d.table.size() * 85 / 100) { BuildTable(d); return; }   // (BuildTable inserts i too)
    const Entry& e = d.entries[i];
    LowerInto(d.names.data() + e.nameOff, e.nameLen, tmp);
    size_t mask = d.table.size() - 1, s = KeyHash(e.parent, tmp.data(), tmp.size()) & mask;
    while (d.table[s] != kNone) s = (s + 1) & mask;
    d.table[s] = i;
    ++d.tableUsed;
}

// The live entry named `lower` (lowercase) inside folder `parent`, or kNone
uint32_t Find(const IndexData& d, uint32_t parent, const std::wstring& lower) {
    if (d.table.empty()) return kNone;
    std::wstring tmp;
    size_t mask = d.table.size() - 1, s = KeyHash(parent, lower.data(), lower.size()) & mask;
    for (size_t probes = 0; d.table[s] != kNone && probes <= mask; s = (s + 1) & mask, ++probes) {
        const Entry& e = d.entries[d.table[s]];
        if (e.parent == parent && !(e.flags & kDeleted) && NameIs(d, e, lower, tmp)) return d.table[s];
    }
    return kNone;
}

// Full path of an entry, or "" when it (or a folder it is in) is gone
std::wstring FullPath(const IndexData& d, uint32_t i) {
    uint32_t chain[512];
    int n = 0;
    for (uint32_t k = i; k != kNone && n < 512; k = d.entries[k].parent) {
        if (d.entries[k].flags & kDeleted) return L"";
        chain[n++] = k;
    }
    std::wstring p;
    for (int j = n - 1; j >= 0; --j) {
        const Entry& e = d.entries[chain[j]];
        if (p.empty()) p.assign(d.names, e.nameOff, e.nameLen);   // the root ("C:\")
        else {
            if (p.back() != L'\\') p += L'\\';
            p.append(d.names, e.nameOff, e.nameLen);
        }
    }
    return p;
}

// Adds an entry. Vectors grow by a sixteenth at a time, not by doubling (the index is big).
uint32_t Append(IndexData& d, uint32_t parent, const wchar_t* name, size_t len, uint16_t flags, uint64_t size, uint64_t modified, bool table) {
    if (d.entries.size() == d.entries.capacity()) d.entries.reserve(d.entries.size() + std::max<size_t>(4096, d.entries.size() / 16));
    if (d.names.size() + len > d.names.capacity()) d.names.reserve(d.names.size() + len + std::max<size_t>(65536, d.names.size() / 16));
    Entry e{parent, (uint32_t)d.names.size(), (uint16_t)len, flags, size, modified};
    d.names.append(name, len);
    d.entries.push_back(e);
    uint32_t i = (uint32_t)d.entries.size() - 1;
    if (table) { std::wstring tmp; TableInsert(d, i, tmp); }
    return i;
}

bool SkipKids(const WIN32_FIND_DATAW& fd) {
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || fd.cFileName[0] == L'$';
}

uint64_t Ft(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

// Reads everything under entry `top` (a folder already in d at `topPath`) into d (no lookup table entries)
void CrawlTree(IndexData& d, uint32_t top, const std::wstring& topPath, const std::atomic<bool>& stop, std::atomic<size_t>* progress) {
    std::vector<std::pair<uint32_t, std::wstring>> stack{{top, topPath}};
    while (!stack.empty() && !stop) {
        auto [idx, dir] = std::move(stack.back());
        stack.pop_back();
        while (updater::UserIsBusy() && !stop) Sleep(3000);   // never compete with games
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            size_t len = wcslen(fd.cFileName);
            if (len > 0xFFFF) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            bool noKids = isDir && SkipKids(fd);
            uint32_t i = Append(d, idx, fd.cFileName, len, (uint16_t)((isDir ? kFolder : 0) | (noKids ? kNoKids : 0)),
                                isDir ? 0 : (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow), Ft(fd.ftLastWriteTime), false);
            if (isDir && !noKids) stack.push_back({i, PathJoin(dir, fd.cFileName)});
            if (progress && (d.entries.size() & 4095) == 0) *progress = d.entries.size();
        } while (FindNextFileW(h, &fd) && d.entries.size() < 40000000);
        FindClose(h);
    }
}

// Is this drive on USB / FireWire / an SD card (so Windows may be asked to safely remove it)?
bool OnRemovableBus(const std::wstring& root) {
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED || root.size() < 2 || root[1] != L':') return true;
    std::wstring dev = L"\\\\.\\" + root.substr(0, 2);
    HANDLE h = CreateFileW(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    BYTE out[1024] = {};
    DWORD got = 0;
    bool removable = false;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, out, sizeof out, &got, nullptr) && got >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        auto* sd = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(out);
        int bus = (int)sd->BusType;
        removable = sd->RemovableMedia || bus == 7 /*USB*/ || bus == 4 /*1394*/ || bus == 12 /*SD*/ || bus == 13 /*MMC*/;
    }
    CloseHandle(h);
    return removable;
}

// ---------------------------------------------------------------- the live index
class LiveIndex {
public:
    std::shared_mutex lock;          // readers (searches) share it; changes to `d` take it alone
    std::mutex writer;               // one writer at a time (the index thread; a rebuild swapping in)
    IndexData d;
    std::atomic<bool> ready{false};
    std::atomic<bool> building{false};
    std::atomic<bool> watching{false};
    std::atomic<size_t> progress{0};
    std::atomic<bool> stop{false};
    std::atomic<DWORD> lastApplyMs{0};
    std::vector<Watch> watches;
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<std::wstring> unwatched;   // roots that can only be refreshed by rebuilding (index thread only)
    std::atomic<bool> someUnwatched{false};
    std::function<void()> onChange;        // after the index changed (called on the index thread)
    bool quiet = false;                    // no log lines (the self-check)

    ~LiveIndex() { CloseWatches(); if (stopEv) CloseHandle(stopEv); }

    // ---- full crawl of `roots` into a fresh IndexData (slow; at background priority)
    IndexData CrawlRoots(const std::vector<std::wstring>& roots) {
        IndexData fresh;
        UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
        for (auto& r : roots) {
            if (stop) break;
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            uint64_t mt = GetFileAttributesExW(r.c_str(), GetFileExInfoStandard, &fa) ? Ft(fa.ftLastWriteTime) : 0;
            uint32_t root = Append(fresh, kNone, r.data(), r.size(), kFolder, 0, mt, false);
            CrawlTree(fresh, root, r, stop, &progress);
        }
        SetErrorMode(oldMode);
        fresh.built = time(nullptr);
        fresh.entries.shrink_to_fit();   // the crawl grew these by doubling: give the spare room back
        fresh.names.shrink_to_fit();
        BuildTable(fresh);
        return fresh;
    }

    std::vector<std::wstring> Roots() {
        std::vector<std::wstring> r;
        for (uint32_t i : d.roots)
            if (!(d.entries[i].flags & kDeleted)) r.push_back(d.names.substr(d.entries[i].nameOff, d.entries[i].nameLen));
        return r;
    }

    // ---- find a path: the entry itself, or (parentOnly) the folder it is in, with its name in `leaf`
    uint32_t Locate(const std::wstring& path, bool parentOnly, std::wstring* leaf, bool* blocked) {
        std::wstring low = ToLower(path);
        while (low.size() > 3 && low.back() == L'\\') low.pop_back();
        std::wstring tmp;
        uint32_t cur = kNone;
        size_t pos = 0;
        for (uint32_t i : d.roots) {
            const Entry& e = d.entries[i];
            if (e.parent != kNone || (e.flags & kDeleted)) continue;
            LowerInto(d.names.data() + e.nameOff, e.nameLen, tmp);
            while (tmp.size() > 3 && tmp.back() == L'\\') tmp.pop_back();
            if (low.size() >= tmp.size() && low.compare(0, tmp.size(), tmp) == 0 &&
                (low.size() == tmp.size() || tmp.back() == L'\\' || low[tmp.size()] == L'\\')) {
                cur = i;
                pos = tmp.size();
                break;
            }
        }
        if (cur == kNone) return kNone;
        std::vector<std::wstring> parts;
        while (pos < low.size()) {
            while (pos < low.size() && low[pos] == L'\\') ++pos;
            size_t e = low.find(L'\\', pos);
            if (e == std::wstring::npos) e = low.size();
            if (e > pos) parts.push_back(low.substr(pos, e - pos));
            pos = e;
        }
        if (parentOnly) {
            if (parts.empty()) return kNone;
            if (leaf) *leaf = parts.back();
            parts.pop_back();
        }
        for (auto& p : parts) {
            if (d.entries[cur].flags & kNoKids) { if (blocked) *blocked = true; return kNone; }
            uint32_t c = Find(d, cur, p);
            if (c == kNone) return kNone;
            cur = c;
        }
        return cur;
    }

    void MarkDeleted(uint32_t i) {
        if (d.entries[i].flags & kDeleted) return;
        d.entries[i].flags |= kDeleted;
        ++d.deleted;
    }

    // Adds folder `name` (and everything in it) under `parent`; the crawl runs before taking the lock
    void AddTree(uint32_t parent, const std::wstring& parentPath, const WIN32_FIND_DATAW& fd) {
        size_t len = wcslen(fd.cFileName);
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        bool noKids = isDir && SkipKids(fd);
        uint16_t flags = (uint16_t)((isDir ? kFolder : 0) | (noKids ? kNoKids : 0));
        uint64_t size = isDir ? 0 : (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow), mt = Ft(fd.ftLastWriteTime);
        if (!isDir || noKids) {
            std::unique_lock<std::shared_mutex> l(lock);
            Append(d, parent, fd.cFileName, len, flags, size, mt, true);
            return;
        }
        IndexData sub;   // its entry 0 is the new folder; the rest point at sub indices
        Append(sub, kNone, fd.cFileName, len, flags, size, mt, false);
        CrawlTree(sub, 0, PathJoin(parentPath, fd.cFileName), stop, nullptr);
        std::unique_lock<std::shared_mutex> l(lock);
        uint32_t base = (uint32_t)d.entries.size();
        std::wstring tmp;
        for (uint32_t k = 0; k < sub.entries.size(); ++k) {
            const Entry& e = sub.entries[k];
            Append(d, k == 0 ? parent : base + e.parent, sub.names.data() + e.nameOff, e.nameLen, e.flags, e.size, e.modified, true);
        }
    }

    // One reported change. `path` is a full path.
    void ApplyOne(DWORD action, const std::wstring& path, int depth = 0) {
        if (action == FILE_ACTION_REMOVED || action == FILE_ACTION_RENAMED_OLD_NAME) {
            uint32_t i = Locate(path, false, nullptr, nullptr);
            if (i != kNone && d.entries[i].parent != kNone) { std::unique_lock<std::shared_mutex> l(lock); MarkDeleted(i); }
            return;
        }
        // added, renamed to, modified
        std::wstring leaf;
        bool blocked = false;
        uint32_t p = Locate(path, true, &leaf, &blocked);
        if (blocked) return;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(path.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) return;   // already gone again (a temporary file)
        FindClose(h);
        if (p == kNone) {
            // the folder it is in isn't indexed yet (it was just made): add that folder first, which reads this too
            if (action == FILE_ACTION_MODIFIED || depth > 64) return;
            std::wstring parent = PathParent(path);
            if (parent.empty() || parent.size() >= path.size()) return;
            // only a folder made in the last hour: an older one missing from the index is left to the
            // catch-up pass and the daily rebuild (reading a big old folder on the spot isn't worth it)
            WIN32_FIND_DATAW pf{};
            HANDLE ph = FindFirstFileExW(parent.c_str(), FindExInfoBasic, &pf, FindExSearchNameMatch, nullptr, 0);
            if (ph == INVALID_HANDLE_VALUE) return;
            FindClose(ph);
            FILETIME nowFt;
            GetSystemTimeAsFileTime(&nowFt);
            if (Ft(nowFt) - std::min(Ft(nowFt), Ft(pf.ftCreationTime)) > 3600ULL * 10000000ULL) return;
            ApplyOne(FILE_ACTION_ADDED, parent, depth + 1);
            p = Locate(path, true, &leaf, &blocked);
            if (p == kNone) return;
        }
        if (d.entries[p].flags & kNoKids) return;
        std::wstring nameLower = ToLower(fd.cFileName);
        uint32_t c = Find(d, p, nameLower);
        if (c != kNone) {
            Entry& e = d.entries[c];
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir == ((e.flags & kFolder) != 0)) {
                if (!isDir) {
                    std::unique_lock<std::shared_mutex> l(lock);
                    e.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                    e.modified = Ft(fd.ftLastWriteTime);
                }
                return;
            }
            std::unique_lock<std::shared_mutex> l(lock);   // a file became a folder of the same name (or back)
            MarkDeleted(c);
        }
        if (action == FILE_ACTION_MODIFIED) return;   // a change to something never indexed: the add will come
        AddTree(p, PathParent(path), fd);
    }

    // A file or folder renamed (or moved) in one step keeps its place: nothing inside has to be read again
    bool RenameInPlace(const std::wstring& from, const std::wstring& to) {
        uint32_t i = Locate(from, false, nullptr, nullptr);
        if (i == kNone || d.entries[i].parent == kNone) return false;
        std::wstring leaf;
        bool blocked = false;
        uint32_t p = Locate(to, true, &leaf, &blocked);
        if (p == kNone || blocked || (d.entries[p].flags & kNoKids)) return false;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(to.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) return false;
        FindClose(h);
        if ((((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)) != ((d.entries[i].flags & kFolder) != 0)) return false;
        for (uint32_t k = p; k != kNone; k = d.entries[k].parent) if (k == i) return false;   // into itself: no
        size_t len = wcslen(fd.cFileName);
        std::unique_lock<std::shared_mutex> l(lock);
        uint32_t existing = Find(d, p, ToLower(fd.cFileName));
        if (existing != kNone && existing != i) MarkDeleted(existing);
        if (d.names.size() + len > d.names.capacity()) d.names.reserve(d.names.size() + len + std::max<size_t>(65536, d.names.size() / 16));
        Entry& e = d.entries[i];
        e.parent = p;
        e.nameOff = (uint32_t)d.names.size();
        e.nameLen = (uint16_t)len;
        d.names.append(fd.cFileName, len);
        if (!(e.flags & kFolder)) { e.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; e.modified = Ft(fd.ftLastWriteTime); }
        std::wstring tmp;
        TableInsert(d, i, tmp);
        return true;
    }

    void ApplyBatch(std::vector<Change>& batch) {
        std::lock_guard<std::mutex> w(writer);
        DWORD t0 = GetTickCount();
        UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
        std::unordered_set<std::wstring> seenModified;
        size_t n = 0;
        for (size_t k = 0; k < batch.size() && !stop; ++k) {
            Change& c = batch[k];
            if (c.action == FILE_ACTION_RENAMED_OLD_NAME && k + 1 < batch.size() && batch[k + 1].action == FILE_ACTION_RENAMED_NEW_NAME) {
                if (!RenameInPlace(c.path, batch[k + 1].path)) { ApplyOne(c.action, c.path); ApplyOne(FILE_ACTION_ADDED, batch[k + 1].path); }
                ++k;
                n += 2;
                continue;
            }
            if (c.action == FILE_ACTION_MODIFIED) {
                // only the last word on a file matters; skip repeats of the same path in this batch
                if (!seenModified.insert(c.path).second) continue;
                bool later = false;
                for (size_t j = k + 1; j < batch.size() && !later; ++j) later = batch[j].path == c.path;
                if (later) continue;
            }
            ApplyOne(c.action, c.path);
            ++n;
        }
        SetErrorMode(oldMode);
        lastApplyMs = GetTickCount() - t0;
        if (!quiet && n >= 50) Log(L"Index: %u changes applied in %lu ms", (unsigned)n, (unsigned long)lastApplyMs.load());
    }

    // ---- catch-up: re-read only the folders whose list of contents changed since they were read
    void CatchUp() {
        std::lock_guard<std::mutex> w(writer);
        DWORD t0 = GetTickCount();
        UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
        std::vector<std::pair<uint32_t, uint64_t>> changed;   // folder, its time now
        std::vector<uint32_t> gone;
        size_t folders = 0;
        uint32_t n = (uint32_t)d.entries.size();
        for (uint32_t i = 0; i < n && !stop; ++i) {
            const Entry& e = d.entries[i];
            if (!(e.flags & kFolder) || (e.flags & (kDeleted | kNoKids))) continue;
            std::wstring path = FullPath(d, i);
            if (path.empty()) continue;
            if ((++folders & 4095) == 0) while (updater::UserIsBusy() && !stop) Sleep(3000);
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) {
                DWORD err = GetLastError();
                if ((err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) && e.parent != kNone) gone.push_back(i);
                continue;
            }
            if (!(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { if (e.parent != kNone) gone.push_back(i); continue; }
            if (Ft(fa.ftLastWriteTime) != e.modified) changed.push_back({i, Ft(fa.ftLastWriteTime)});
        }
        if (stop) { SetErrorMode(oldMode); return; }
        {
            std::unique_lock<std::shared_mutex> l(lock);
            for (uint32_t i : gone) MarkDeleted(i);
        }
        // what the index holds in each changed folder
        std::unordered_map<uint32_t, std::vector<uint32_t>> kids;
        if (!changed.empty()) {
            std::vector<uint8_t> mark(n, 0);
            for (auto& c : changed) { mark[c.first] = 1; kids[c.first]; }
            for (uint32_t i = 0; i < n; ++i) {
                const Entry& e = d.entries[i];
                if (e.parent != kNone && mark[e.parent] && !(e.flags & kDeleted)) kids[e.parent].push_back(i);
            }
        }
        size_t added = 0, removed = 0;
        std::wstring tmp;
        for (auto& c : changed) {
            if (stop) break;
            uint32_t f = c.first;
            std::wstring dir = FullPath(d, f);
            if (dir.empty()) continue;
            std::unordered_map<std::wstring, WIN32_FIND_DATAW> now;
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                now.emplace(ToLower(fd.cFileName), fd);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            {
                std::unique_lock<std::shared_mutex> l(lock);
                for (uint32_t k : kids[f]) {
                    Entry& e = d.entries[k];
                    LowerInto(d.names.data() + e.nameOff, e.nameLen, tmp);
                    auto it = now.find(tmp);
                    bool isDir = it != now.end() && (it->second.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
                    if (it == now.end() || isDir != ((e.flags & kFolder) != 0)) { MarkDeleted(k); ++removed; continue; }
                    if (!isDir) { e.size = ((uint64_t)it->second.nFileSizeHigh << 32) | it->second.nFileSizeLow; e.modified = Ft(it->second.ftLastWriteTime); }
                    now.erase(it);
                }
                d.entries[f].modified = c.second;
            }
            for (auto& kv : now) { AddTree(f, dir, kv.second); ++added; }
        }
        SetErrorMode(oldMode);
        if (!quiet)
            Log(L"Index caught up: %u folders looked at, %u had changed (%u added, %u removed) in %lu ms", (unsigned)folders, (unsigned)changed.size(),
                (unsigned)added, (unsigned)(removed + gone.size()), (unsigned long)(GetTickCount() - t0));
    }

    // ---- watching
    void OpenWatches(const std::vector<std::wstring>& roots, bool allowRemovable) {
        CloseWatches();
        unwatched.clear();
        for (auto& r : roots) {
            if (!allowRemovable && OnRemovableBus(r)) { unwatched.push_back(r); continue; }
            Watch w;
            w.root = r;
            w.dir = CreateFileW(r.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
            if (w.dir == INVALID_HANDLE_VALUE) { unwatched.push_back(r); continue; }
            w.ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            w.buf.resize(128 * 1024);
            watches.push_back(std::move(w));
        }
        for (auto& w : watches) Arm(w);
        watching = !watches.empty();
        someUnwatched = !unwatched.empty();
    }
    void CloseWatches() {
        for (auto& w : watches) {
            if (w.dir != INVALID_HANDLE_VALUE) {
                CancelIoEx(w.dir, &w.ov);
                if (w.reading) { DWORD b; GetOverlappedResult(w.dir, &w.ov, &b, TRUE); }
                CloseHandle(w.dir);
            }
            if (w.ev) CloseHandle(w.ev);
        }
        watches.clear();
        watching = false;
    }
    bool Arm(Watch& w) {
        ResetEvent(w.ev);
        w.ov = OVERLAPPED{};
        w.ov.hEvent = w.ev;
        w.reading = ReadDirectoryChangesW(w.dir, w.buf.data(), (DWORD)w.buf.size(), TRUE,
                                          FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                          nullptr, &w.ov, nullptr) != 0;
        return w.reading;
    }

    // Waits for changes and applies them, until `stop`. Returns early (true) when it's time to check for
    // a rebuild. overflow is set when Windows lost track of changes (a catch-up pass is needed).
    void WatchLoop(DWORD checkEveryMs, const std::function<bool()>& rebuildDue) {
        std::vector<Change> pending;
        DWORD firstAt = 0, lastCheck = GetTickCount();
        for (;;) {
            if (stop) return;
            std::vector<HANDLE> hs{stopEv};
            std::vector<size_t> which;
            for (size_t k = 0; k < watches.size(); ++k) if (watches[k].reading) { hs.push_back(watches[k].ev); which.push_back(k); }
            DWORD timeout = 30000;
            if (!pending.empty()) { DWORD el = GetTickCount() - firstAt; timeout = el >= 250 ? 0 : 250 - el; }
            DWORD r = WaitForMultipleObjects((DWORD)hs.size(), hs.data(), FALSE, timeout);
            if (stop || r == WAIT_OBJECT_0) return;
            bool overflow = false;
            for (size_t j = 0; j < which.size(); ++j) {
                Watch& w = watches[which[j]];
                if (WaitForSingleObject(w.ev, 0) != WAIT_OBJECT_0) continue;
                DWORD bytes = 0;
                BOOL ok = GetOverlappedResult(w.dir, &w.ov, &bytes, FALSE);
                w.reading = false;
                if (!ok) {
                    DWORD err = GetLastError();
                    if (err == ERROR_IO_INCOMPLETE) { w.reading = true; continue; }
                    if (err == ERROR_NOTIFY_ENUM_DIR) overflow = true;
                    else if (!quiet) Log(L"Index: stopped watching %ls (error %lu)", w.root.c_str(), err);
                    if (err == ERROR_NOTIFY_ENUM_DIR) Arm(w);
                    continue;
                }
                if (bytes == 0) overflow = true;
                else {
                    size_t off = 0;
                    for (;;) {
                        auto* fni = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(w.buf.data() + off);
                        std::wstring rel(fni->FileName, fni->FileNameLength / sizeof(wchar_t));
                        if (pending.empty()) firstAt = GetTickCount();
                        pending.push_back({fni->Action, PathJoin(w.root, rel)});
                        if (!fni->NextEntryOffset) break;
                        off += fni->NextEntryOffset;
                    }
                }
                Arm(w);
            }
            if (overflow) {
                pending.clear();
                if (!quiet) Log(L"Index: too many changes at once, catching up");
                CatchUp();
                if (onChange) onChange();
            } else if (!pending.empty() && GetTickCount() - firstAt >= 250) {
                std::vector<Change> batch;
                batch.swap(pending);
                ApplyBatch(batch);
                if (onChange) onChange();
            }
            if (GetTickCount() - lastCheck >= checkEveryMs) {
                lastCheck = GetTickCount();
                if (rebuildDue && rebuildDue()) return;
            }
        }
    }

    // ---- searching
    template <class F> void ForEachMatch(const F& f) {
        std::shared_lock<std::shared_mutex> l(lock);
        std::wstring low;
        for (uint32_t i = 0; i < d.entries.size(); ++i) {
            const Entry& e = d.entries[i];
            if (e.parent == kNone || (e.flags & kDeleted)) continue;
            LowerInto(d.names.data() + e.nameOff, e.nameLen, low);
            if (!f(i, e, low)) break;
        }
    }
    std::vector<std::wstring> PathsNamed(const std::wstring& nameLower) {
        std::vector<std::wstring> out;
        ForEachMatch([&](uint32_t i, const Entry&, const std::wstring& low) {
            if (low == nameLower) { std::wstring p = FullPath(d, i); if (!p.empty()) out.push_back(p); }
            return true;
        });
        return out;
    }

    // ---- on disk
    bool Save(const std::wstring& path) {
        std::shared_lock<std::shared_mutex> l(lock);
        HANDLE h = CreateFileW((path + L".tmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD w;
        uint32_t magic = 0x58444E53, ver = 2;   // "SNDX"; 2 = folders keep their "contents changed" time, kNoKids
        uint64_t n = d.entries.size(), m = d.names.size(), built = (uint64_t)d.built;
        bool ok = WriteFile(h, &magic, 4, &w, nullptr) && WriteFile(h, &ver, 4, &w, nullptr) && WriteFile(h, &built, 8, &w, nullptr) &&
                  WriteFile(h, &n, 8, &w, nullptr) && WriteFile(h, &m, 8, &w, nullptr);
        for (uint64_t k = 0; ok && k < n; k += 1 << 20) {   // in pieces (WriteFile takes a DWORD count)
            uint64_t c = std::min<uint64_t>(1 << 20, n - k);
            ok = WriteFile(h, d.entries.data() + k, (DWORD)(c * sizeof(Entry)), &w, nullptr) != 0;
        }
        for (uint64_t k = 0; ok && k < m; k += 1 << 26) {
            uint64_t c = std::min<uint64_t>(1 << 26, m - k);
            ok = WriteFile(h, d.names.data() + k, (DWORD)(c * sizeof(wchar_t)), &w, nullptr) != 0;
        }
        CloseHandle(h);
        if (!ok) return false;
        return MoveFileExW((path + L".tmp").c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }

    static bool Load(const std::wstring& path, IndexData& out) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD r;
        uint32_t magic = 0, ver = 0;
        uint64_t n = 0, m = 0, built = 0;
        bool ok = ReadFile(h, &magic, 4, &r, nullptr) && magic == 0x58444E53 && ReadFile(h, &ver, 4, &r, nullptr) && (ver == 1 || ver == 2) &&
                  ReadFile(h, &built, 8, &r, nullptr) && ReadFile(h, &n, 8, &r, nullptr) && ReadFile(h, &m, 8, &r, nullptr) &&
                  n < 50000000 && m < 2000000000;
        if (ok) {
            out.entries.resize((size_t)n);
            out.names.resize((size_t)m);
            for (uint64_t k = 0; ok && k < n; k += 1 << 20) {
                uint64_t c = std::min<uint64_t>(1 << 20, n - k);
                ok = ReadFile(h, out.entries.data() + k, (DWORD)(c * sizeof(Entry)), &r, nullptr) && r == c * sizeof(Entry);
            }
            for (uint64_t k = 0; ok && k < m; k += 1 << 26) {
                uint64_t c = std::min<uint64_t>(1 << 26, m - k);
                ok = ReadFile(h, &out.names[(size_t)k], (DWORD)(c * sizeof(wchar_t)), &r, nullptr) && r == c * sizeof(wchar_t);
            }
            out.built = (time_t)built;
            out.version = ver;
        }
        CloseHandle(h);
        if (!ok) return false;
        for (auto& e : out.entries) {   // a damaged file must not send a search off the end
            if ((e.parent != kNone && e.parent >= n) || (uint64_t)e.nameOff + e.nameLen > m) return false;
            if (e.flags & kDeleted) ++out.deleted;
        }
        BuildTable(out);
        return true;
    }
};
}  // namespace

// ================================================================ the app's index
static LiveIndex* g_idx = nullptr;     // never freed: a stopped index thread may still hold it
static HWND g_notify = nullptr;
static bool g_threadStarted = false;

static std::wstring IndexPath() { return DataDir() + L"\\index.bin"; }

bool IndexReady() { return g_idx && g_idx->ready; }

std::wstring IndexStatusText() {
    if (!g_config.useIndex) return L"The index is off.";
    LiveIndex* x = g_idx;
    if (!x) return L"The index will build in the background.";
    if (x->building && !x->ready) return L"Building the index… " + std::to_wstring(x->progress.load()) + L" items so far.";
    std::shared_lock<std::shared_mutex> l(x->lock);
    if (!x->ready) return L"The index will build in the background.";
    wchar_t b[64] = L"";
    tm lt{};
    localtime_s(&lt, &x->d.built);
    wcsftime(b, 64, L"%b %d, %I:%M %p", &lt);
    std::wstring s = L"Indexed " + std::to_wstring(x->d.Live()) + L" items";
    if (x->watching) s += !x->someUnwatched ? L". New, renamed and deleted files show up in search right away."
                                               : L". Changes show up right away, except on USB and network drives (read again every few hours).";
    else s += std::wstring(L" (updated ") + b + L").";
    if (x->building) s += L" Refreshing now…";
    return s;
}

static std::vector<std::wstring> DrivesToIndex() {
    std::vector<std::wstring> out;
    wchar_t buf[512];
    DWORD n = GetLogicalDriveStringsW((DWORD)std::size(buf), buf);
    if (!n || n > std::size(buf)) return out;
    for (wchar_t* p = buf; *p; p += wcslen(p) + 1) {
        UINT t = GetDriveTypeW(p);
        if (t == DRIVE_FIXED || (t == DRIVE_REMOTE && g_config.searchNetwork)) out.push_back(p);
    }
    return out;
}

static void IndexThreadMain(LiveIndex* x) {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    auto notify = [] { if (g_notify) PostMessageW(g_notify, WM_STRATA_INDEX, 0, 0); };
    x->onChange = notify;
    bool fresh = false;   // can the loaded index be caught up (instead of read again from scratch)?
    {
        IndexData loaded;
        if (LiveIndex::Load(IndexPath(), loaded)) {
            fresh = loaded.version >= 2 && time(nullptr) - loaded.built < 24 * 3600;
            std::unique_lock<std::shared_mutex> l(x->lock);
            x->d = std::move(loaded);
            x->ready = true;
            notify();
        }
    }
    auto rebuild = [&] {
        x->building = true;
        x->progress = 0;
        notify();
        IndexData built = x->CrawlRoots(DrivesToIndex());
        if (x->stop) { x->building = false; return; }
        {
            std::lock_guard<std::mutex> w(x->writer);
            std::unique_lock<std::shared_mutex> l(x->lock);
            x->d = std::move(built);
            x->ready = true;
        }
        x->Save(IndexPath());
        x->building = false;
        Log(L"Index built: %u items", (unsigned)x->d.entries.size());
        notify();
    };
    while (!x->stop) {
        // watch first, so nothing that changes while the index is read or caught up is missed
        x->OpenWatches(x->ready ? x->Roots() : DrivesToIndex(), false);
        if (!fresh) rebuild();
        if (x->stop) break;
        x->CatchUp();   // (after a rebuild this picks up what changed while it was reading)
        notify();
        fresh = true;
        auto due = [x] {
            time_t age;
            { std::shared_lock<std::shared_mutex> l(x->lock); age = time(nullptr) - x->d.built; }
            bool anyUnwatched = !x->unwatched.empty() || !x->watching;
            return age > (anyUnwatched ? 6 : 24) * 3600;
        };
        x->WatchLoop(10 * 60 * 1000, due);
        if (x->stop) break;
        fresh = !due();   // a rebuild is due (or the drives changed): go round again
    }
    x->CloseWatches();
    std::lock_guard<std::mutex> w(x->writer);
    std::unique_lock<std::shared_mutex> l(x->lock);
    x->ready = false;
    x->d = IndexData();
}

void IndexInit(HWND notify) {
    g_notify = notify;
    IndexApplySettings();
}

void IndexApplySettings() {
    if (g_config.useIndex && !g_threadStarted) {
        g_threadStarted = true;
        g_idx = new LiveIndex();
        std::thread(IndexThreadMain, g_idx).detach();
    } else if (!g_config.useIndex && g_threadStarted) {
        g_threadStarted = false;
        LiveIndex* x = g_idx;
        g_idx = nullptr;
        x->ready = false;   // (searches stop using it now; the index thread lets go of the memory as it stops)
        x->stop = true;
        SetEvent(x->stopEv);
    }
}

bool IndexQuery(const std::vector<std::wstring>& roots, const SearchQuery& q, size_t max, std::vector<Item>& out, bool& capped) {
    LiveIndex* x = g_idx;
    if (!x || !x->ready) return false;
    capped = false;
    std::vector<std::wstring> rootsLower;
    for (auto& r : roots) rootsLower.push_back(ToLower(r));
    bool ok = true;
    x->ForEachMatch([&](uint32_t i, const Entry& e, const std::wstring& nameLower) {
        if (!x->ready) { ok = false; return false; }
        FILETIME mt{(DWORD)(e.modified & 0xFFFFFFFF), (DWORD)(e.modified >> 32)};
        if (!q.Match(nameLower, e.flags & kFolder, e.size, mt)) return true;
        std::wstring full = FullPath(x->d, i);
        if (full.empty()) return true;   // inside a folder that was deleted
        if (!rootsLower.empty()) {
            std::wstring fl = ToLower(full);
            bool inside = false;
            for (auto& r : rootsLower) if (fl.size() > r.size() && fl.compare(0, r.size(), r) == 0 && (r.back() == L'\\' || fl[r.size()] == L'\\')) inside = true;
            if (!inside) return true;
        }
        Item it;
        it.name = x->d.names.substr(e.nameOff, e.nameLen);
        it.path = full;
        it.attrs = (e.flags & kFolder) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        it.size = e.size;
        it.modified = mt;
        out.push_back(std::move(it));
        if (out.size() >= max) { capped = true; return false; }
        return true;
    });
    return ok;
}

// ================================================================ self-check
// Builds a small live index over a test folder, then makes, renames, moves and deletes files and
// folders the way a person would, and checks each change shows up in the index within 3 seconds.
int IndexSelfCheck(const std::wstring& base, std::string& report) {
    std::ostringstream rep;
    int fails = 0;
    auto u8 = [](const std::wstring& w) {
        std::string s;
        for (wchar_t c : w) s += c < 0x80 ? (char)c : '?';
        return s;
    };
    auto line = [&](bool ok, const std::string& what) { if (!ok) ++fails; rep << (ok ? "ok    " : "FAIL  ") << what << "\n"; };
    auto rmtree = [](const std::wstring& p) {
        std::wstring dbl = p + L'\0';
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = dbl.c_str();
        op.fFlags = FOF_NO_UI;
        SHFileOperationW(&op);
    };
    auto touch = [](const std::wstring& p, size_t bytes) {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        std::string s(bytes, 'x');
        DWORD w;
        WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr);
        CloseHandle(h);
        return true;
    };
    rmtree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    std::wstring a = base + L"\\Projects", b = base + L"\\Archive";
    CreateDirectoryW(a.c_str(), nullptr);
    CreateDirectoryW(b.c_str(), nullptr);
    for (int i = 0; i < 50; ++i) touch(a + L"\\note " + std::to_wstring(i) + L".txt", 10);

    auto x = std::make_unique<LiveIndex>();
    x->quiet = true;
    {
        IndexData d = x->CrawlRoots({base});
        std::unique_lock<std::shared_mutex> l(x->lock);
        x->d = std::move(d);
        x->ready = true;
    }
    line(x->PathsNamed(L"note 7.txt").size() == 1, "index read the test folder: " + std::to_string(x->d.Live()) + " items");
    x->OpenWatches({base}, true);
    line(x->watching, "watching the test folder for changes");
    std::thread watcher([&] { x->WatchLoop(60000, nullptr); });

    // waits until `want` holds; returns ms taken, or -1 after 3 s
    auto waitFor = [&](const std::function<bool()>& want) {
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 3000) { if (want()) return (long)(GetTickCount() - t0); Sleep(15); }
        return want() ? (long)(GetTickCount() - t0) : -1L;
    };
    auto at = [&](const std::wstring& name, const std::wstring& path) {
        auto v = x->PathsNamed(ToLower(name));
        for (auto& p : v) if (_wcsicmp(p.c_str(), path.c_str()) == 0) return v.size() == 1;
        return false;
    };
    auto none = [&](const std::wstring& name) { return x->PathsNamed(ToLower(name)).empty(); };
    auto step = [&](const std::string& what, const std::function<bool()>& act, const std::function<bool()>& want) {
        bool did = act();
        long ms = did ? waitFor(want) : -1;
        line(did && ms >= 0, what + (ms >= 0 ? "  [" + std::to_string(ms) + " ms]" : did ? "  (not in the index after 3 s)" : "  (couldn't do it)"));
    };

    std::wstring f1 = a + L"\\Bid Estimate rev3.xlsx", f2 = a + L"\\Bid Estimate FINAL.xlsx";
    step("a new file shows up", [&] { return touch(f1, 100); }, [&] { return at(L"Bid Estimate rev3.xlsx", f1); });
    step("a renamed file shows under its new name only", [&] { return MoveFileW(f1.c_str(), f2.c_str()) != 0; },
         [&] { return none(L"Bid Estimate rev3.xlsx") && at(L"Bid Estimate FINAL.xlsx", f2); });
    std::wstring sub = a + L"\\Site photos", inSub = sub + L"\\IMG_0001.jpg";
    step("a new folder and the file in it show up", [&] { return CreateDirectoryW(sub.c_str(), nullptr) && touch(inSub, 500); },
         [&] { return at(L"IMG_0001.jpg", inSub); });
    std::wstring moved = b + L"\\Site photos", movedFile = moved + L"\\IMG_0001.jpg";
    step("a moved folder takes its files along", [&] { return MoveFileW(sub.c_str(), moved.c_str()) != 0; },
         [&] { return at(L"IMG_0001.jpg", movedFile) && at(L"Site photos", moved); });
    std::wstring b2 = base + L"\\Archive 2025", movedFile2 = b2 + L"\\Site photos\\IMG_0001.jpg";
    step("a renamed folder: everything in it follows", [&] { return MoveFileW(b.c_str(), b2.c_str()) != 0; },
         [&] { return at(L"IMG_0001.jpg", movedFile2) && none(L"Archive"); });
    step("a deleted file goes away", [&] { return DeleteFileW(f2.c_str()) != 0; }, [&] { return none(L"Bid Estimate FINAL.xlsx"); });
    step("a deleted folder takes its files along", [&] { rmtree(b2 + L"\\Site photos"); return true; }, [&] { return none(L"IMG_0001.jpg"); });
    std::wstring zipDir = a + L"\\Unzipped";
    step("200 files at once (like unzipping) all show up", [&] {
        CreateDirectoryW(zipDir.c_str(), nullptr);
        for (int i = 0; i < 200; ++i) touch(zipDir + L"\\part " + std::to_wstring(i) + L".dwg", 20);
        return true;
    }, [&] { for (int i = 0; i < 200; i += 17) if (!at(L"part " + std::to_wstring(i) + L".dwg", zipDir + L"\\part " + std::to_wstring(i) + L".dwg")) return false;
             return at(L"part 199.dwg", zipDir + L"\\part 199.dwg"); });

    // stop watching, change things, then catch up the way Strata does when it starts
    x->stop = true;
    SetEvent(x->stopEv);
    watcher.join();
    x->stop = false;
    ResetEvent(x->stopEv);
    x->CloseWatches();
    std::wstring off = a + L"\\made while closed.pdf";
    touch(off, 30);
    DeleteFileW((a + L"\\note 3.txt").c_str());
    CreateDirectoryW((a + L"\\New folder").c_str(), nullptr);
    touch(a + L"\\New folder\\inside.txt", 5);
    Sleep(50);
    DWORD tc = GetTickCount();
    x->CatchUp();
    bool caught = at(L"made while closed.pdf", off) && none(L"note 3.txt") && at(L"inside.txt", a + L"\\New folder\\inside.txt");
    line(caught, "catching up finds what changed while Strata was closed  [" + std::to_string(GetTickCount() - tc) + " ms]");

    std::wstring saved = base + L".bin";
    IndexData back;
    bool rt = x->Save(saved) && LiveIndex::Load(saved, back) && back.entries.size() == x->d.entries.size() && back.version == 2;
    line(rt, "the index saves and loads back (" + std::to_string(back.entries.size()) + " entries)");
    DeleteFileW(saved.c_str());
    x.reset();
    rmtree(base);
    report = rep.str();
    (void)u8;
    return fails;
}
