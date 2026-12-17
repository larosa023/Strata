// Strata - duplicate finder (see dupes.h)
#include "dupes.h"
#include <objbase.h>
#include <bcrypt.h>
#include <thread>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <functional>

namespace {
struct FileRec { std::wstring path; uint64_t size; FILETIME modified; DWORD attrs; };
}

static void PostProgress(HWND notify, int tab, uint64_t gen, const std::wstring& phase, size_t scanned, uint64_t hashed, uint64_t total) {
    if (Superseded(tab, gen)) return;
    auto* b = new DupesBatch;
    b->tab = tab;
    b->gen = gen;
    b->phase = phase;
    b->scanned = scanned;
    b->hashedBytes = hashed;
    b->hashTotal = total;
    if (!PostMessageW(notify, WM_STRATA_DUPES, 0, (LPARAM)b)) delete b;
}

// SHA-256 of the first `limit` bytes (0 = whole file). Empty on failure.
static std::string HashFile(const std::wstring& path, uint64_t limit, uint64_t& counted, const std::function<bool()>& stop) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<unsigned char> buf(1 << 20);
        uint64_t done = 0;
        bool ok = true;
        for (;;) {
            DWORD want = (DWORD)buf.size();
            if (limit && limit - done < want) want = (DWORD)(limit - done);
            if (!want) break;
            DWORD got = 0;
            if (!ReadFile(h, buf.data(), want, &got, nullptr)) { ok = false; break; }
            if (!got) break;
            BCryptHashData(hash, buf.data(), got, 0);
            done += got;
            counted += got;
            if (stop()) { ok = false; break; }
        }
        unsigned char digest[32];
        if (ok && BCryptFinishHash(hash, digest, 32, 0) == 0) out.assign((const char*)digest, 32);
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    return out;
}

static void Walk(const std::wstring& dir, std::vector<FileRec>& out, size_t& scanned, const std::function<bool()>& stop,
                 const std::function<void()>& tick) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring p = PathJoin(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // never follow junctions
            // skip Windows' own hidden system folders ($Recycle.Bin, System Volume Information)
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) && (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM)) continue;
            if (stop()) break;
            Walk(p, out, scanned, stop, tick);
            continue;
        }
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) continue;   // links, cloud-only files
        uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        ++scanned;
        if ((scanned & 1023) == 0) tick();
        if (!sz) continue;
        out.push_back({p, sz, fd.ftLastWriteTime, fd.dwFileAttributes});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void DupesThread(HWND notify, int tab, uint64_t gen, std::wstring root) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    auto stop = [&] { return Superseded(tab, gen); };
    DWORD last = GetTickCount();
    size_t scanned = 0;
    std::vector<FileRec> files;
    Walk(root, files, scanned, stop, [&] {
        DWORD now = GetTickCount();
        if (now - last > 300) { last = now; PostProgress(notify, tab, gen, L"Looking at files", scanned, 0, 0); }
    });
    if (stop()) { CoUninitialize(); return; }

    // 1) same size
    std::unordered_map<uint64_t, std::vector<int>> bySize;
    for (int i = 0; i < (int)files.size(); ++i) bySize[files[i].size].push_back(i);
    std::vector<std::vector<int>> sets;
    uint64_t hashTotal = 0;
    for (auto& kv : bySize)
        if (kv.second.size() > 1) {
            sets.push_back(kv.second);
            hashTotal += std::min<uint64_t>(kv.first, 65536) * kv.second.size();
        }
    // 2) same first 64 KB, 3) same whole-file SHA-256
    uint64_t hashed = 0;
    auto progress = [&] {
        DWORD now = GetTickCount();
        if (now - last > 300) { last = now; PostProgress(notify, tab, gen, L"Comparing contents", scanned, hashed, hashTotal); }
    };
    auto split = [&](const std::vector<std::vector<int>>& in, bool whole) {
        std::vector<std::vector<int>> out;
        for (auto& set : in) {
            if (stop()) break;
            std::map<std::string, std::vector<int>> byHash;
            for (int i : set) {
                std::string hsh = HashFile(files[i].path, whole ? 0 : 65536, hashed, stop);
                if (!hsh.empty()) byHash[hsh].push_back(i);
                progress();
                if (stop()) break;
            }
            for (auto& kv : byHash) if (kv.second.size() > 1) out.push_back(kv.second);
        }
        return out;
    };
    sets = split(sets, false);
    std::vector<std::vector<int>> small, big;
    for (auto& s : sets) (files[s[0]].size <= 65536 ? small : big).push_back(s);   // small files: the first 64 KB is the whole file
    uint64_t more = 0;
    for (auto& s : big) more += files[s[0]].size * s.size();
    hashTotal += more;
    big = split(big, true);
    if (stop()) { CoUninitialize(); return; }
    std::vector<std::vector<int>> all = small;
    all.insert(all.end(), big.begin(), big.end());
    // biggest savings first; newest copy first inside each set
    std::sort(all.begin(), all.end(), [&](const std::vector<int>& a, const std::vector<int>& b) {
        uint64_t wa = files[a[0]].size * (a.size() - 1), wb = files[b[0]].size * (b.size() - 1);
        if (wa != wb) return wa > wb;
        return _wcsicmp(files[a[0]].path.c_str(), files[b[0]].path.c_str()) < 0;
    });
    auto* b = new DupesBatch;
    b->tab = tab;
    b->gen = gen;
    b->done = true;
    b->scanned = scanned;
    std::map<std::wstring, int> typeIdx;
    uint32_t group = 0;
    for (auto& set : all) {
        if (b->items.size() + set.size() > kDupesMaxResults) { b->capped = true; break; }
        std::sort(set.begin(), set.end(), [&](int x, int y) { return CompareFileTime(&files[x].modified, &files[y].modified) > 0; });
        ++group;
        b->wasted += files[set[0]].size * (set.size() - 1);
        for (int i : set) {
            Item it;
            it.path = files[i].path;
            it.name = PathLeaf(files[i].path);
            it.size = files[i].size;
            it.modified = files[i].modified;
            it.attrs = files[i].attrs;
            it.group = group;
            std::wstring tn;
            TypeAndIcon(it.name, false, tn, it.icon);
            auto ti = typeIdx.find(tn);
            if (ti == typeIdx.end()) { ti = typeIdx.emplace(tn, (int)b->typeNames.size()).first; b->typeNames.push_back(tn); }
            it.type = ti->second;
            b->items.push_back(std::move(it));
        }
    }
    b->groups = group;
    Log(L"Duplicates in %ls: %u files looked at, %u sets", root.c_str(), (unsigned)scanned, (unsigned)group);
    if (stop() || !PostMessageW(notify, WM_STRATA_DUPES, 0, (LPARAM)b)) delete b;
    CoUninitialize();
}

void DupesAsync(HWND notify, int tab, uint64_t gen, const std::wstring& root) {
    MarkLatest(tab, gen);
    std::thread(DupesThread, notify, tab, gen, root).detach();
}
