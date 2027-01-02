// Strata - search inside files (content:"phrase"): walks the folders, reads PDFs, Office files and
// text files with doctext.cpp, and streams matches with where they matched (page, slide, row, line).
#include "search.h"
#include "query.h"
#include "doctext.h"
#include <objbase.h>
#include <atomic>
#include <list>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <algorithm>

// ---- what's already been read, by path (dropped when the file's size or date changes)
namespace {
struct CachedText {
    uint64_t size = 0, mtime = 0;
    bool ok = false;
    std::vector<DocPart> parts;
    size_t chars = 0;
    std::list<std::wstring>::iterator lru;
};
}  // namespace
static std::mutex g_ctMutex;
static std::unordered_map<std::wstring, CachedText> g_ctCache;
static std::list<std::wstring> g_ctLru;   // front = most recent
static size_t g_ctChars = 0;
static const size_t kCacheChars = 48u << 20;   // ~96 MB of text at most

static bool CacheGet(const std::wstring& path, uint64_t size, uint64_t mtime, std::vector<DocPart>& parts, bool& ok) {
    std::lock_guard<std::mutex> lk(g_ctMutex);
    auto it = g_ctCache.find(path);
    if (it == g_ctCache.end() || it->second.size != size || it->second.mtime != mtime) return false;
    g_ctLru.splice(g_ctLru.begin(), g_ctLru, it->second.lru);
    parts = it->second.parts;
    ok = it->second.ok;
    return true;
}

static void CachePut(const std::wstring& path, uint64_t size, uint64_t mtime, const std::vector<DocPart>& parts, bool ok) {
    size_t chars = 0;
    for (auto& p : parts) chars += p.text.size() + p.label.size() + 16;
    if (chars > kCacheChars / 4) return;
    std::lock_guard<std::mutex> lk(g_ctMutex);
    auto it = g_ctCache.find(path);
    if (it != g_ctCache.end()) { g_ctChars -= it->second.chars; g_ctLru.erase(it->second.lru); g_ctCache.erase(it); }
    while (g_ctChars + chars > kCacheChars && !g_ctLru.empty()) {
        auto old = g_ctCache.find(g_ctLru.back());
        if (old != g_ctCache.end()) { g_ctChars -= old->second.chars; g_ctCache.erase(old); }
        g_ctLru.pop_back();
    }
    g_ctLru.push_front(path);
    CachedText c;
    c.size = size;
    c.mtime = mtime;
    c.ok = ok;
    c.parts = parts;
    c.chars = chars;
    c.lru = g_ctLru.begin();
    g_ctCache.emplace(path, std::move(c));
    g_ctChars += chars;
}

static bool ReadWhole(const std::wstring& path, uint64_t size, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.resize((size_t)size);
    size_t got = 0;
    while (got < out.size()) {
        DWORD n = 0;
        DWORD want = (DWORD)std::min<size_t>(out.size() - got, 8u << 20);
        if (!ReadFile(h, &out[got], want, &n, nullptr) || n == 0) break;
        got += n;
    }
    CloseHandle(h);
    out.resize(got);
    return got > 0;
}

namespace {
struct Candidate {
    std::wstring path, name;
    WIN32_FIND_DATAW fd;
};
}  // namespace

static bool SkipFolder(const wchar_t* nm, bool atDriveRoot) {
    if (nm[0] == L'$' || nm[0] == L'.') return true;   // $Recycle.Bin, .git, .cache ...
    static const wchar_t* always[] = {L"node_modules", L"System Volume Information", L"__pycache__", L"AppData"};
    for (auto* a : always) if (!_wcsicmp(nm, a)) return true;
    if (atDriveRoot) {
        static const wchar_t* sys[] = {L"Windows", L"Program Files", L"Program Files (x86)", L"ProgramData", L"Recovery", L"PerfLogs", L"MSOCache"};
        for (auto* a : sys) if (!_wcsicmp(nm, a)) return true;
    }
    return false;
}

void ContentSearchThread(HWND notify, int tab, uint64_t gen, std::vector<std::wstring> roots, std::wstring query, std::vector<std::wstring> allDrives) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    SearchQuery m = ParseQuery(query);
    if (roots.empty()) roots = allDrives;
    std::mutex postMutex;
    auto* batch = new SearchBatch;
    std::map<std::wstring, int> typeIdx;
    std::atomic<size_t> filesRead{0}, found{0};
    std::atomic<bool> stop{false};
    DWORD lastPost = GetTickCount();
    auto post = [&](bool done, bool capped) {   // call with postMutex held
        batch->tab = tab;
        batch->gen = gen;
        batch->done = done;
        batch->capped = capped;
        batch->scannedFolders = filesRead;
        if (!PostMessageW(notify, WM_STRATA_SEARCH, 0, (LPARAM)batch)) delete batch;
        batch = new SearchBatch;
        typeIdx.clear();
        lastPost = GetTickCount();
    };
    auto work = [&](std::vector<Candidate>& cands) {
        std::atomic<size_t> next{0};
        auto worker = [&] {
            for (;;) {
                size_t i = next++;
                if (i >= cands.size() || stop) return;
                Candidate& c = cands[i];
                uint64_t size = ((uint64_t)c.fd.nFileSizeHigh << 32) | c.fd.nFileSizeLow;
                uint64_t mt = ((uint64_t)c.fd.ftLastWriteTime.dwHighDateTime << 32) | c.fd.ftLastWriteTime.dwLowDateTime;
                DocKind kind = DocKindOf(c.name);
                std::vector<DocPart> parts;
                bool ok = false;
                if (!CacheGet(c.path, size, mt, parts, ok)) {
                    std::string bytes;
                    if (ReadWhole(c.path, size, bytes)) ok = ExtractDocText(kind, bytes, parts);
                    if (kind != DocKind::Text) CachePut(c.path, size, mt, parts, ok);   // text files are cheap to read again
                }
                ++filesRead;
                DocHit hit;
                if (!ok || !FindInParts(parts, m.content, hit)) continue;
                Item it;
                it.name = c.name;
                it.path = c.path;
                it.attrs = c.fd.dwFileAttributes;
                it.modified = c.fd.ftLastWriteTime;
                it.size = size;
                std::wstring where = DescribeHit(parts, hit);
                it.hit = where.empty() ? hit.snippet : where + L"  \x00B7  " + hit.snippet;
                std::wstring tn;
                TypeAndIcon(it.name, false, tn, it.icon);
                std::lock_guard<std::mutex> lk(postMutex);
                auto ti = typeIdx.find(tn);
                if (ti == typeIdx.end()) { ti = typeIdx.emplace(tn, (int)batch->typeNames.size()).first; batch->typeNames.push_back(tn); }
                it.type = ti->second;
                batch->items.push_back(std::move(it));
                if (++found >= kSearchMaxResults) stop = true;
            }
        };
        unsigned n = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
        std::vector<std::thread> pool;
        for (unsigned k = 1; k < n; ++k) pool.emplace_back(worker);
        worker();
        for (auto& th : pool) th.join();
        cands.clear();
    };

    UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
    std::vector<std::wstring> stack(roots.rbegin(), roots.rend());
    std::vector<Candidate> cands;
    size_t folders = 0;
    bool cancelled = false;
    while (!stack.empty() && !stop) {
        std::wstring dir = stack.back();
        stack.pop_back();
        if ((++folders & 15) == 0 && Superseded(tab, gen)) { cancelled = true; break; }
        bool atRoot = dir.size() <= 3;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        size_t subStart = stack.size();
        do {
            const wchar_t* nm = fd.cFileName;
            if (!wcscmp(nm, L".") || !wcscmp(nm, L"..")) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !SkipFolder(nm, atRoot)) stack.push_back(PathJoin(dir, nm));
                continue;
            }
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN)) continue;   // cloud-only: don't download it
            DocKind kind = DocKindOf(nm);
            if (kind == DocKind::None) continue;
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (fsz == 0 || fsz > (kind == DocKind::Text ? (32ull << 20) : (200ull << 20))) continue;
            // the name part of the query (words, type:, size:, modified:) still applies
            if (!m.Match(ToLower(nm), false, fsz, fd.ftLastWriteTime)) continue;
            cands.push_back({PathJoin(dir, nm), nm, fd});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::reverse(stack.begin() + subStart, stack.end());
        if (cands.size() >= 48 || (stack.empty() && !cands.empty())) {
            work(cands);
            if (Superseded(tab, gen)) { cancelled = true; break; }
        }
        if (GetTickCount() - lastPost > 250) { std::lock_guard<std::mutex> lk(postMutex); post(false, false); }
    }
    if (!cancelled && !cands.empty() && !stop) work(cands);
    SetErrorMode(oldMode);
    std::lock_guard<std::mutex> lk(postMutex);
    if (cancelled || Superseded(tab, gen)) delete batch;
    else post(true, found >= kSearchMaxResults);
    CoUninitialize();
}
