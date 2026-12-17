// Strata - folder compare (see compare.h)
#include "compare.h"
#include <thread>
#include <mutex>
#include <map>
#include <memory>
#include <functional>

static std::mutex g_cmpLock;
static std::map<int, uint64_t> g_cmpLatest;   // tab -> newest compare generation

static bool Stale(int tab, uint64_t gen) {
    std::lock_guard<std::mutex> l(g_cmpLock);
    auto it = g_cmpLatest.find(tab);
    return it == g_cmpLatest.end() || it->second != gen;
}

void CompareCancel(int tab) {
    std::lock_guard<std::mutex> l(g_cmpLock);
    g_cmpLatest[tab] = ~0ull;
}

bool CompareSameTime(const FILETIME& a, const FILETIME& b) {
    ULARGE_INTEGER x{{a.dwLowDateTime, a.dwHighDateTime}}, y{{b.dwLowDateTime, b.dwHighDateTime}};
    uint64_t d = x.QuadPart > y.QuadPart ? x.QuadPart - y.QuadPart : y.QuadPart - x.QuadPart;
    return d <= 20000000ull;   // 2 seconds
}

namespace {
struct Entry { DWORD attrs; uint64_t size; FILETIME modified; std::wstring name; };
}

static void ListDir(const std::wstring& dir, std::map<std::wstring, Entry>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        out[ToLower(fd.cFileName)] = {fd.dwFileAttributes, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow, fd.ftLastWriteTime, fd.cFileName};
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool SameBytes(const std::wstring& a, const std::wstring& b, const std::function<bool()>& stop) {
    HANDLE ha = CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (ha == INVALID_HANDLE_VALUE) return false;
    HANDLE hb = CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hb == INVALID_HANDLE_VALUE) { CloseHandle(ha); return false; }
    std::vector<char> ba(1 << 20), bb(1 << 20);
    bool same = true;
    for (;;) {
        DWORD ra = 0, rb = 0;
        if (!ReadFile(ha, ba.data(), (DWORD)ba.size(), &ra, nullptr) || !ReadFile(hb, bb.data(), (DWORD)bb.size(), &rb, nullptr)) { same = false; break; }
        if (ra != rb || memcmp(ba.data(), bb.data(), ra) != 0) { same = false; break; }
        if (!ra) break;
        if (stop()) { same = false; break; }
    }
    CloseHandle(ha);
    CloseHandle(hb);
    return same;
}

static bool FilesSame(const std::wstring& a, const std::wstring& b, const Entry& ea, const Entry& eb, bool contents,
                      const std::function<bool()>& stop) {
    if (ea.size != eb.size) return false;
    if (!contents) return CompareSameTime(ea.modified, eb.modified);
    return SameBytes(a, b, stop);
}

// Deep compare; stops at the first difference
static bool FoldersSame(const std::wstring& a, const std::wstring& b, bool contents, const std::function<bool()>& stop) {
    std::map<std::wstring, Entry> la, lb;
    ListDir(a, la);
    ListDir(b, lb);
    if (la.size() != lb.size()) return false;
    for (auto& kv : la) {
        if (stop()) return false;
        auto it = lb.find(kv.first);
        if (it == lb.end()) return false;
        const Entry& ea = kv.second;
        const Entry& eb = it->second;
        bool da = (ea.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0, db = (eb.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (da != db) return false;
        std::wstring pa = PathJoin(a, ea.name), pb = PathJoin(b, eb.name);
        if (da) {
            if ((ea.attrs | eb.attrs) & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // never follow junctions
            if (!FoldersSame(pa, pb, contents, stop)) return false;
        } else if (!FilesSame(pa, pb, ea, eb, contents, stop)) {
            return false;
        }
    }
    return true;
}

void CompareCheckAsync(HWND notify, int tab, uint64_t gen, const std::wstring& left, const std::wstring& right,
                       const std::vector<std::wstring>& folders, const std::vector<std::wstring>& files, bool contents) {
    {
        std::lock_guard<std::mutex> l(g_cmpLock);
        g_cmpLatest[tab] = gen;
    }
    if (folders.empty() && files.empty()) return;
    std::thread([=] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        auto stop = [&] { return Stale(tab, gen); };
        auto post = [&](const std::wstring& name, bool folder, bool same) {
            if (stop()) return;
            auto* c = new CompareCheck{tab, gen, name, folder, same};
            if (!PostMessageW(notify, WM_STRATA_COMPARE, 0, (LPARAM)c)) delete c;
        };
        // files first: they are quick, and their marks show up right away
        for (auto& f : files) {
            if (stop()) return;
            post(f, false, SameBytes(PathJoin(left, f), PathJoin(right, f), stop));
        }
        for (auto& f : folders) {
            if (stop()) return;
            bool same = FoldersSame(PathJoin(left, f), PathJoin(right, f), contents, stop);
            post(f, true, same);
        }
    }).detach();
}

static uint64_t TreeBytes(const std::wstring& dir) {
    uint64_t total = 0;
    std::map<std::wstring, Entry> l;
    ListDir(dir, l);
    for (auto& kv : l) {
        if (kv.second.attrs & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(kv.second.attrs & FILE_ATTRIBUTE_REPARSE_POINT)) total += TreeBytes(PathJoin(dir, kv.second.name));
        } else {
            total += kv.second.size;
        }
    }
    return total;
}

void SyncPlan(const std::wstring& src, const std::wstring& dst, std::vector<std::pair<std::wstring, std::wstring>>& pairs,
              size_t& added, size_t& updated, size_t& skipped, uint64_t& bytes) {
    std::map<std::wstring, Entry> ls, ld;
    ListDir(src, ls);
    ListDir(dst, ld);
    for (auto& kv : ls) {
        const Entry& es = kv.second;
        bool ds = (es.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        std::wstring ps = PathJoin(src, es.name);
        auto it = ld.find(kv.first);
        if (it == ld.end()) {
            pairs.push_back({ps, PathJoin(dst, es.name)});
            ++added;
            bytes += ds ? TreeBytes(ps) : es.size;
            continue;
        }
        const Entry& ed = it->second;
        bool dd = (ed.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        std::wstring pd = PathJoin(dst, ed.name);
        if (ds != dd) { ++skipped; continue; }   // a file on one side, a folder on the other: left for you to sort out
        if (ds) {
            if ((es.attrs | ed.attrs) & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            SyncPlan(ps, pd, pairs, added, updated, skipped, bytes);
            continue;
        }
        if (CompareSameTime(es.modified, ed.modified)) {
            if (es.size != ed.size) ++skipped;
            continue;
        }
        if (CompareFileTime(&es.modified, &ed.modified) > 0) {
            pairs.push_back({ps, pd});
            ++updated;
            bytes += es.size;
        }
    }
}
