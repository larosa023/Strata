// Strata - background folder enumeration, drives, folder watching
#include "fs.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <winnetwk.h>
#include <condition_variable>
#include <set>
#include <thread>
#include <atomic>
#include <mutex>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <functional>

// ---------------------------------------------------------------- path helpers
static bool IsDriveRoot(const std::wstring& p) { return p.size() == 3 && p[1] == L':' && p[2] == L'\\'; }

std::wstring NormalizeFolder(const std::wstring& in) {
    std::wstring p = in;
    for (auto& c : p) if (c == L'/') c = L'\\';
    if (p.size() == 2 && p[1] == L':') p += L'\\';
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    if (p.size() == 3 && p[1] == L':') p[0] = towupper(p[0]);
    return p;
}

std::wstring PathJoin(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (dir.back() == L'\\') return dir + name;
    return dir + L"\\" + name;
}

std::wstring PathParent(const std::wstring& path) {
    std::wstring p = NormalizeFolder(path);
    if (p.empty() || IsDriveRoot(p)) return L"";
    if (p.rfind(L"\\\\", 0) == 0) {  // UNC: \\server\share is a root
        size_t s1 = p.find(L'\\', 2);
        size_t s2 = s1 == std::wstring::npos ? s1 : p.find(L'\\', s1 + 1);
        if (s2 == std::wstring::npos) return L"";
    }
    size_t s = p.find_last_of(L'\\');
    if (s == std::wstring::npos) return L"";
    std::wstring parent = p.substr(0, s);
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';
    return parent;
}

std::wstring PathLeaf(const std::wstring& path) {
    std::wstring p = NormalizeFolder(path);
    if (p.empty()) return L"This PC";
    if (IsDriveRoot(p)) return p.substr(0, 2);
    size_t s = p.find_last_of(L'\\');
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

bool IsDirectory(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::vector<std::wstring> SplitPath(const std::wstring& path, std::vector<std::wstring>* fullPaths) {
    std::vector<std::wstring> parts;
    if (fullPaths) fullPaths->clear();
    std::wstring p = NormalizeFolder(path);
    if (p.empty()) return parts;
    std::wstring cur;
    size_t pos = 0;
    if (p.rfind(L"\\\\", 0) == 0) {
        size_t s1 = p.find(L'\\', 2);
        size_t s2 = s1 == std::wstring::npos ? std::wstring::npos : p.find(L'\\', s1 + 1);
        cur = p.substr(0, s2);
        parts.push_back(cur);
        if (fullPaths) fullPaths->push_back(cur);
        pos = s2 == std::wstring::npos ? p.size() : s2 + 1;
    } else if (p.size() >= 2 && p[1] == L':') {
        cur = p.substr(0, 2) + L"\\";
        parts.push_back(p.substr(0, 2));
        if (fullPaths) fullPaths->push_back(cur);
        pos = 3;
    }
    while (pos < p.size()) {
        size_t next = p.find(L'\\', pos);
        std::wstring seg = p.substr(pos, next == std::wstring::npos ? std::wstring::npos : next - pos);
        if (!seg.empty()) {
            cur = PathJoin(cur, seg);
            parts.push_back(seg);
            if (fullPaths) fullPaths->push_back(cur);
        }
        if (next == std::wstring::npos) break;
        pos = next + 1;
    }
    return parts;
}

// Long-path aware search pattern
static std::wstring SearchPattern(const std::wstring& folder) {
    std::wstring base = folder;
    if (base.size() > 200 && base.rfind(L"\\\\?\\", 0) != 0) {
        if (base.rfind(L"\\\\", 0) == 0) base = L"\\\\?\\UNC\\" + base.substr(2);
        else base = L"\\\\?\\" + base;
    }
    return PathJoin(base, L"*");
}

std::vector<std::wstring> ListSubfolders(const std::wstring& folder, size_t max, bool includeHidden) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(SearchPattern(folder).c_str(), FindExInfoBasic, &fd, FindExSearchLimitToDirectories,
                                nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!includeHidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        out.push_back(fd.cFileName);
    } while (out.size() < max && FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
    });
    return out;
}

// ---------------------------------------------------------------- formatting
std::wstring FormatSize(uint64_t b) {
    wchar_t buf[64];
    if (b < 1024) { swprintf(buf, 64, L"%llu B", (unsigned long long)b); return buf; }
    const wchar_t* units[] = {L"KB", L"MB", L"GB", L"TB", L"PB"};
    double v = (double)b / 1024.0;
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; ++u; }
    if (v < 10) swprintf(buf, 64, L"%.1f %ls", v, units[u]);
    else swprintf(buf, 64, L"%.0f %ls", v, units[u]);
    return buf;
}

// Dates are drawn for every visible row on every frame; turning a FILETIME into local date text goes
// through the time zone and the locale each time, so the text is kept per minute (what is shown).
static std::atomic<uint32_t> g_dateGen{0};
void FormatDateReset() { ++g_dateGen; }   // the time zone or date format changed

static std::wstring FormatDateNow(const FILETIME& ft);
std::wstring FormatDate(const FILETIME& ft) {
    if (!ft.dwHighDateTime && !ft.dwLowDateTime) return L"";
    thread_local std::unordered_map<uint64_t, std::wstring> cache;
    thread_local uint32_t gen = 0;
    uint32_t want = g_dateGen.load();
    if (gen != want || cache.size() > 20000) { cache.clear(); gen = want; }
    uint64_t minute = (((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 600000000ull;
    auto it = cache.find(minute);
    if (it != cache.end()) return it->second;
    std::wstring s = FormatDateNow(ft);
    cache.emplace(minute, s);
    return s;
}

static std::wstring FormatDateNow(const FILETIME& ft) {
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return L"";
    wchar_t d[64] = {}, t[64] = {};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, t, 64);
    return std::wstring(d) + L"  " + t;
}

static std::wstring ExtLower(const std::wstring& name);
static std::wstring ExtLowerOf(const std::wstring& name) { return ExtLower(name); }

// ---------------------------------------------------------------- type + icon cache
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct TypeInfo { std::wstring name; int icon = -1; };
}  // namespace
static std::mutex g_typeLock;
static std::unordered_map<std::wstring, TypeInfo> g_typeCache;   // key: lowercase extension, "<dir>"

static TypeInfo LookupType(const std::wstring& extLower, bool dir) {
    std::wstring key = dir ? L"<dir>" : extLower;
    {
        std::lock_guard<std::mutex> lock(g_typeLock);
        auto it = g_typeCache.find(key);
        if (it != g_typeCache.end()) return it->second;
    }
    SHFILEINFOW sfi{};
    std::wstring fake = dir ? L"folder" : (L"file" + extLower);
    TypeInfo ti;
    if (SHGetFileInfoW(fake.c_str(), dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME | SHGFI_SYSICONINDEX)) {
        ti.name = sfi.szTypeName;
        ti.icon = sfi.iIcon;
    }
    if (ti.name.empty()) {
        if (dir) ti.name = L"File folder";
        else if (extLower.empty()) ti.name = L"File";
        else { std::wstring e = extLower.substr(1); CharUpperBuffW(&e[0], (DWORD)e.size()); ti.name = e + L" File"; }
    }
    std::lock_guard<std::mutex> lock(g_typeLock);
    g_typeCache[key] = ti;
    return ti;
}

int FolderIconIndex() { return LookupType(L"", true).icon; }

void TypeAndIcon(const std::wstring& name, bool dir, std::wstring& typeName, int& icon) {
    TypeInfo ti = LookupType(dir ? L"" : ExtLowerOf(name), dir);
    typeName = ti.name;
    icon = ti.icon;
}

bool Superseded(int tab, uint64_t gen);
void MarkLatest(int tab, uint64_t gen);

static bool NeedsRealIcon(const std::wstring& extLower, DWORD attrs) {
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return (attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM)) != 0;  // desktop.ini folders
    static const wchar_t* kExts[] = {L".exe", L".lnk", L".ico", L".url", L".cur", L".ani", L".msc", L".cpl", L".scr", L".appref-ms"};
    for (auto e : kExts) if (extLower == e) return true;
    return false;
}

static std::wstring ExtLower(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return L"";
    return ToLower(name.substr(dot));
}

// ---------------------------------------------------------------- drives
std::wstring DriveDisplayName(const DriveInfo& d) {
    std::wstring letter = d.root.substr(0, 2);
    std::wstring label = d.label;
    if (label.empty()) {
        switch (d.type) {
            case DRIVE_REMOVABLE: label = L"USB Drive"; break;
            case DRIVE_REMOTE: label = L"Network Drive"; break;
            case DRIVE_CDROM: label = L"DVD Drive"; break;
            case DRIVE_RAMDISK: label = L"RAM Disk"; break;
            default: label = L"Local Disk"; break;
        }
    }
    return label + L" (" + letter + L")";
}

// ---- network drives and shares: looked at on their own threads with a time limit, so a NAS that's
// turned off never holds up the drive list, This PC or the sidebar (Windows can wait ~20 s for one)
namespace {
struct ProbeResult { int state = 0; uint64_t total = 0, freeBytes = 0; std::wstring label; DWORD at = 0; };
struct ProbeSlot { bool running = false; ProbeResult last; };
std::mutex g_probeLock;
std::condition_variable g_probeCv;
std::map<std::wstring, ProbeSlot> g_probes;   // lowercase root
}  // namespace

// Starts a look at each root that isn't already being looked at, then waits up to `waitMs` for all of
// them. A root that doesn't answer in time counts as offline; its look carries on and the next call
// uses whatever it found.
static std::vector<ProbeResult> NetProbe(const std::vector<std::wstring>& roots, DWORD waitMs) {
    std::vector<std::wstring> keys;
    {
        std::lock_guard<std::mutex> l(g_probeLock);
        for (auto& r : roots) {
            std::wstring k = ToLower(r);
            keys.push_back(k);
            ProbeSlot& s = g_probes[k];
            if (s.running) continue;
            s.running = true;
            std::thread([k, r] {
                UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
                ProbeResult res;
                std::wstring root = r;
                if (root.back() != L'\\') root += L'\\';
                ULARGE_INTEGER freeToCaller{}, total{}, totalFree{};
                if (GetDiskFreeSpaceExW(root.c_str(), &freeToCaller, &total, &totalFree)) {
                    res.state = 1;
                    res.total = total.QuadPart;
                    res.freeBytes = totalFree.QuadPart;
                    wchar_t label[MAX_PATH + 1] = {};
                    if (GetVolumeInformationW(root.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0)) res.label = label;
                } else {
                    res.state = 2;
                }
                SetErrorMode(oldMode);
                res.at = GetTickCount();
                std::lock_guard<std::mutex> l(g_probeLock);
                ProbeSlot& s = g_probes[k];
                s.running = false;
                s.last = res;
                g_probeCv.notify_all();
            }).detach();
        }
    }
    std::unique_lock<std::mutex> l(g_probeLock);
    auto allDone = [&] { for (auto& k : keys) if (g_probes[k].running) return false; return true; };
    g_probeCv.wait_for(l, std::chrono::milliseconds(waitMs), allDone);
    std::vector<ProbeResult> out;
    for (auto& k : keys) {
        ProbeSlot& s = g_probes[k];
        ProbeResult r = s.last;
        if (s.running && (r.state == 0 || GetTickCount() - r.at > 5 * 60 * 1000)) r.state = 2;   // still waiting: offline for now
        if (r.state == 0) r.state = 2;
        out.push_back(r);
    }
    return out;
}

static std::wstring RemoteOf(const std::wstring& letter) {   // "Z:" -> "\\nas\media"
    wchar_t remote[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    DWORD r = WNetGetConnectionW(letter.c_str(), remote, &len);
    return r == NO_ERROR || r == ERROR_CONNECTION_UNAVAIL ? std::wstring(remote) : L"";
}

static std::vector<DriveInfo> EnumDrives() {
    std::vector<DriveInfo> drives;
    wchar_t buf[512];
    DWORD n = GetLogicalDriveStringsW((DWORD)std::size(buf), buf);
    if (!n || n > std::size(buf)) return drives;
    UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);   // no "insert a disk" dialogs
    std::vector<std::wstring> remote;
    for (wchar_t* p = buf; *p; p += wcslen(p) + 1) {
        DriveInfo d;
        d.root = p;
        d.type = GetDriveTypeW(p);
        if (d.type == DRIVE_NO_ROOT_DIR) continue;
        if (d.type == DRIVE_REMOTE) {
            remote.push_back(d.root);   // looked at below, all at once and with a time limit
            std::wstring r = RemoteOf(d.root.substr(0, 2));
            size_t s = r.find_last_of(L'\\');
            d.label = s == std::wstring::npos ? r : r.substr(s + 1);
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(p, FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES)) d.icon = sfi.iIcon;
            drives.push_back(d);
            continue;
        }
        ULARGE_INTEGER freeToCaller{}, total{}, totalFree{};
        if (GetDiskFreeSpaceExW(p, &freeToCaller, &total, &totalFree)) {
            d.ready = true;
            d.total = total.QuadPart;
            d.freeBytes = totalFree.QuadPart;
            wchar_t label[MAX_PATH + 1] = {};
            if (GetVolumeInformationW(p, label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0)) d.label = label;
        }
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(p, 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX)) d.icon = sfi.iIcon;
        drives.push_back(d);
    }
    SetErrorMode(oldMode);
    if (!remote.empty()) {
        auto res = NetProbe(remote, 1500);
        size_t k = 0;
        for (auto& d : drives) {
            if (d.type != DRIVE_REMOTE) continue;
            const ProbeResult& r = res[k++];
            d.ready = r.state == 1;
            d.total = r.total;
            d.freeBytes = r.freeBytes;
            if (d.ready && !r.label.empty() && d.label.empty()) d.label = r.label;
        }
    }
    return drives;
}

// Mapped drives (connected or not) and the network locations added in Explorer
static std::vector<NetPlace> EnumNetPlaces() {
    std::vector<NetPlace> out;
    std::set<std::wstring> seen;
    auto shareName = [](const std::wstring& unc) {   // "\\nas\media" -> "media on nas"
        std::wstring s = unc;
        while (!s.empty() && s.back() == L'\\') s.pop_back();
        size_t a = s.find_first_not_of(L'\\'), b = s.find(L'\\', a == std::wstring::npos ? 0 : a);
        if (a == std::wstring::npos || b == std::wstring::npos) return s;
        std::wstring server = s.substr(a, b - a), share = s.substr(b + 1);
        size_t last = share.find_last_of(L'\\');
        if (last != std::wstring::npos) share = share.substr(last + 1);
        return share + L" on " + server;
    };
    // connected mapped drives
    wchar_t buf[512];
    DWORD n = GetLogicalDriveStringsW((DWORD)std::size(buf), buf);
    for (wchar_t* p = buf; n && n <= std::size(buf) && *p; p += wcslen(p) + 1) {
        if (GetDriveTypeW(p) != DRIVE_REMOTE) continue;
        NetPlace np;
        np.path = p;
        np.drive = true;
        np.remote = RemoteOf(np.path.substr(0, 2));
        np.name = (np.remote.empty() ? std::wstring(L"Network drive") : shareName(np.remote)) + L" (" + np.path.substr(0, 2) + L")";
        seen.insert(ToLower(np.path.substr(0, 2)));
        if (!np.remote.empty()) seen.insert(ToLower(np.remote));
        out.push_back(np);
    }
    // remembered mapped drives that aren't connected right now (Explorer shows them with a red X)
    HANDLE en = nullptr;
    if (WNetOpenEnumW(RESOURCE_REMEMBERED, RESOURCETYPE_DISK, 0, nullptr, &en) == NO_ERROR) {
        std::vector<BYTE> rb(16384);
        for (;;) {
            DWORD count = (DWORD)-1, size = (DWORD)rb.size();
            DWORD r = WNetEnumResourceW(en, &count, rb.data(), &size);
            if (r == ERROR_MORE_DATA) { rb.resize(size + 1024); continue; }
            if (r != NO_ERROR) break;
            auto* nr = reinterpret_cast<NETRESOURCEW*>(rb.data());
            for (DWORD i = 0; i < count; ++i) {
                if (!nr[i].lpLocalName || !nr[i].lpRemoteName) continue;
                std::wstring letter = nr[i].lpLocalName;
                if (letter.size() != 2 || seen.count(ToLower(letter))) continue;
                NetPlace np;
                np.path = letter + L"\\";
                np.drive = true;
                np.disconnected = true;
                np.remote = nr[i].lpRemoteName;
                np.name = shareName(np.remote) + L" (" + letter + L")";
                seen.insert(ToLower(letter));
                seen.insert(ToLower(np.remote));
                out.push_back(np);
            }
        }
        WNetCloseEnum(en);
    }
    // network locations ("Add a network location" in Explorer): shortcuts in Network Shortcuts
    wchar_t* appdata = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_NetHood, 0, nullptr, &appdata)) && appdata) {
        std::wstring dir = appdata;
        CoTaskMemFree(appdata);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(PathJoin(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                std::wstring item = PathJoin(dir, fd.cFileName), lnk, display = fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) lnk = PathJoin(item, L"target.lnk");
                else if (ToLower(display).size() > 4 && ToLower(display).substr(display.size() - 4) == L".lnk") { lnk = item; display = display.substr(0, display.size() - 4); }
                if (lnk.empty() || GetFileAttributesW(lnk.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
                IShellLinkW* sl = nullptr;
                std::wstring target;
                if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) {
                    IPersistFile* pf = nullptr;
                    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
                        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
                            wchar_t t[MAX_PATH * 2] = {};
                            if (SUCCEEDED(sl->GetPath(t, (int)std::size(t), nullptr, SLGP_RAWPATH)) && t[0]) target = t;
                            if (target.empty()) {
                                PIDLIST_ABSOLUTE pidl = nullptr;
                                if (SUCCEEDED(sl->GetIDList(&pidl)) && pidl) {
                                    if (SHGetPathFromIDListW(pidl, t)) target = t;
                                    CoTaskMemFree(pidl);
                                }
                            }
                        }
                        pf->Release();
                    }
                    sl->Release();
                }
                if (target.size() < 3 || target[0] != L'\\' || target[1] != L'\\' || seen.count(ToLower(target))) continue;   // shares only (no FTP or web)
                NetPlace np;
                np.path = target;
                np.remote = target;
                np.name = display;
                seen.insert(ToLower(target));
                out.push_back(np);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // is each one there right now?
    std::vector<std::wstring> roots;
    for (auto& np : out) if (!np.disconnected) roots.push_back(np.path);
    auto res = NetProbe(roots, 3000);
    size_t k = 0;
    for (auto& np : out) {
        if (np.disconnected) { np.state = 2; continue; }
        const ProbeResult& r = res[k++];
        np.state = r.state;
        np.total = r.total;
        np.freeBytes = r.freeBytes;
    }
    return out;
}

void ListNetworkAsync(HWND notify) {
    static std::atomic<bool> busy{false};
    if (busy.exchange(true)) return;   // one look at a time
    std::thread([notify] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        auto* places = new std::vector<NetPlace>(EnumNetPlaces());
        busy = false;
        if (!PostMessageW(notify, WM_STRATA_NETWORK, 0, (LPARAM)places)) delete places;
        CoUninitialize();
    }).detach();
}

void NetReconnectAsync(HWND notify, const std::wstring& letter, const std::wstring& remote) {
    std::thread([notify, letter, remote] {
        NETRESOURCEW nr{};
        nr.dwType = RESOURCETYPE_DISK;
        std::wstring local = letter.substr(0, 2), rem = remote;
        nr.lpLocalName = &local[0];
        nr.lpRemoteName = &rem[0];
        // the saved connection, with the saved user name; Windows asks for a password itself if it needs one
        DWORD r = WNetAddConnection3W(notify, &nr, nullptr, nullptr, CONNECT_INTERACTIVE);
        if (r == ERROR_ALREADY_ASSIGNED || r == ERROR_DEVICE_ALREADY_REMEMBERED) r = NO_ERROR;
        auto* res = new NetReconnect{local + L"\\", r};
        if (!PostMessageW(notify, WM_STRATA_NETRECONNECT, 0, (LPARAM)res)) delete res;
    }).detach();
}

void ListDrivesAsync(HWND notify) {
    std::thread([notify] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        auto* drives = new std::vector<DriveInfo>(EnumDrives());
        if (!PostMessageW(notify, WM_STRATA_DRIVES, 0, (LPARAM)drives)) delete drives;
        CoUninitialize();
    }).detach();
}

// ---------------------------------------------------------------- archives (browsed through the Windows shell)
bool IsArchiveFile(const std::wstring& path) {
    std::wstring e = ExtLower(path);
    return e == L".zip" || e == L".7z" || e == L".rar" || e == L".tar" || e == L".tgz" || e == L".gz" || e == L".bz2" ||
           e == L".xz" || e == L".cab" || e == L".tbz2" || e == L".txz";
}

// If `path` is an archive file or a folder inside one, returns the archive file's path.
std::wstring ArchiveOf(const std::wstring& path) {
    std::vector<std::wstring> full;
    SplitPath(path, &full);
    for (auto& p : full) {
        DWORD a = GetFileAttributesW(p.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) return L"";       // past the archive: the rest is virtual
        if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return IsArchiveFile(p) ? p : L"";
    }
    return L"";
}

static void ListViaShell(const std::wstring& folder, Listing* L, const std::function<int(const std::wstring&)>& typeOf) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    HRESULT hr = SHParseDisplayName(folder.c_str(), nullptr, &pidl, 0, nullptr);
    if (FAILED(hr) || !pidl) { L->error = ERROR_NOT_SUPPORTED; return; }
    IShellFolder* desktop = nullptr;
    IShellFolder2* sf = nullptr;
    SHGetDesktopFolder(&desktop);
    if (desktop) desktop->BindToObject(pidl, nullptr, IID_PPV_ARGS(&sf));
    if (!sf) { L->error = ERROR_NOT_SUPPORTED; if (desktop) desktop->Release(); CoTaskMemFree(pidl); return; }
    IEnumIDList* en = nullptr;
    if (SUCCEEDED(sf->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN, &en)) && en) {
        PITEMID_CHILD child = nullptr;
        while (en->Next(1, &child, nullptr) == S_OK) {
            Item it;
            STRRET sr;
            if (SUCCEEDED(sf->GetDisplayNameOf(child, SHGDN_INFOLDER | SHGDN_FORPARSING, &sr))) {
                wchar_t* nm = nullptr;
                if (SUCCEEDED(StrRetToStrW(&sr, child, &nm))) { it.name = nm; CoTaskMemFree(nm); }
            }
            SFGAOF attrs = SFGAO_FOLDER;
            sf->GetAttributesOf(1, (PCUITEMID_CHILD_ARRAY)&child, &attrs);
            bool dir = (attrs & SFGAO_FOLDER) != 0;
            it.attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
            VARIANT v;
            VariantInit(&v);
            SHCOLUMNID sizeKey{{0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 12};   // PKEY_Size
            SHCOLUMNID dateKey{{0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 14};   // PKEY_DateModified
            if (!dir && SUCCEEDED(sf->GetDetailsEx(child, &sizeKey, &v))) {
                if (v.vt == VT_UI8) it.size = v.ullVal;
                else if (v.vt == VT_UI4) it.size = v.ulVal;
                else if (v.vt == VT_I8) it.size = (uint64_t)v.llVal;
            }
            VariantClear(&v);
            if (SUCCEEDED(sf->GetDetailsEx(child, &dateKey, &v)) && v.vt == VT_DATE) {
                SYSTEMTIME st;
                VariantTimeToSystemTime(v.date, &st);
                FILETIME local;
                SystemTimeToFileTime(&st, &local);
                LocalFileTimeToFileTime(&local, &it.modified);
            }
            VariantClear(&v);
            if (!it.name.empty()) {
                std::wstring ext = dir ? L"" : ExtLower(it.name);
                TypeInfo ti = LookupType(ext, dir);
                it.type = typeOf(ti.name);
                it.icon = ti.icon;
                L->items.push_back(std::move(it));
            }
            CoTaskMemFree(child);
        }
        en->Release();
    }
    sf->Release();
    desktop->Release();
    CoTaskMemFree(pidl);
}

std::vector<std::wstring> ListArchiveNames(const std::wstring& archive) {
    Listing L;
    std::map<std::wstring, int> idx;
    ListViaShell(archive, &L, [&](const std::wstring& n) {
        auto it = idx.find(n);
        if (it != idx.end()) return it->second;
        int i = (int)L.types.size();
        L.types.push_back(n);
        idx[n] = i;
        return i;
    });
    std::vector<std::wstring> out;
    for (auto& it : L.items) out.push_back(it.name);
    return out;
}

// ---------------------------------------------------------------- folder listing
static std::mutex g_genLock;
static std::map<int, uint64_t> g_latestGen;   // tab -> latest requested generation

void MarkLatest(int tab, uint64_t gen) {
    std::lock_guard<std::mutex> lock(g_genLock);
    g_latestGen[tab] = gen;
}

bool Superseded(int tab, uint64_t gen) {
    std::lock_guard<std::mutex> lock(g_genLock);
    auto it = g_latestGen.find(tab);
    return it != g_latestGen.end() && it->second != gen;
}

void ListFolderAsync(HWND notify, int tab, uint64_t gen, const std::wstring& folder) {
    {
        std::lock_guard<std::mutex> lock(g_genLock);
        g_latestGen[tab] = gen;
    }
    std::thread([notify, tab, gen, folder] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);

        auto* L = new Listing;
        L->tab = tab;
        L->gen = gen;
        L->folder = folder;
        std::map<std::wstring, int> typeIndex;
        auto typeOf = [&](const std::wstring& name) -> int {
            auto it = typeIndex.find(name);
            if (it != typeIndex.end()) return it->second;
            int idx = (int)L->types.size();
            L->types.push_back(name);
            typeIndex[name] = idx;
            return idx;
        };
        std::vector<int> special;

        L->archive = ArchiveOf(folder);
        if (!L->archive.empty()) {
            ListViaShell(folder, L, typeOf);
        } else if (folder.empty()) {
            // This PC: drives as rows
            for (auto& d : EnumDrives()) {
                Item it;
                it.name = DriveDisplayName(d);
                it.path = d.root;
                it.attrs = FILE_ATTRIBUTE_DIRECTORY;
                it.icon = d.icon;
                it.total = d.total;
                it.freeBytes = d.freeBytes;
                it.size = d.total;
                const wchar_t* tn = d.type == DRIVE_REMOTE ? L"Network Drive" : d.type == DRIVE_REMOVABLE ? L"Removable Disk"
                                  : d.type == DRIVE_CDROM ? L"CD Drive" : L"Local Disk";
                it.type = typeOf(tn);
                L->items.push_back(std::move(it));
            }
        } else {
            UINT oldMode = SetErrorMode(SEM_FAILCRITICALERRORS);
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileExW(SearchPattern(folder).c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                        nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) {
                L->error = GetLastError();
                if (L->error == ERROR_FILE_NOT_FOUND) L->error = 0;   // empty drive root
            } else {
                size_t n = 0;
                do {
                    if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                    Item it;
                    it.name = fd.cFileName;
                    it.attrs = fd.dwFileAttributes;
                    it.modified = fd.ftLastWriteTime;
                    bool dir = it.isDir();
                    it.size = dir ? 0 : ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                    std::wstring ext = dir ? L"" : ExtLower(it.name);
                    TypeInfo ti = LookupType(ext, dir);
                    it.type = typeOf(ti.name);
                    it.icon = ti.icon;
                    if (NeedsRealIcon(ext, it.attrs)) special.push_back((int)L->items.size());
                    L->items.push_back(std::move(it));
                    if ((++n & 1023) == 0 && Superseded(tab, gen)) break;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            SetErrorMode(oldMode);
        }
        QueryPerformanceCounter(&t1);
        L->ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;

        // Copy what the icon pass needs before handing the listing over
        std::vector<std::wstring> specialNames;
        for (int i : special) specialNames.push_back(L->items[i].name);
        if (Superseded(tab, gen) || !PostMessageW(notify, WM_STRATA_LISTING, 0, (LPARAM)L)) {
            delete L;
            CoUninitialize();
            return;
        }

        // Second pass: real icons for exe / lnk / ico / customized folders
        IconBatch* batch = nullptr;
        for (size_t k = 0; k < special.size(); ++k) {
            if ((k & 31) == 0 && Superseded(tab, gen)) break;
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(PathJoin(folder, specialNames[k]).c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX)) {
                if (!batch) { batch = new IconBatch; batch->tab = tab; batch->gen = gen; }
                batch->icons.push_back({special[k], sfi.iIcon});
            }
            if (batch && (batch->icons.size() >= 64 || k + 1 == special.size())) {
                if (!PostMessageW(notify, WM_STRATA_ICONS, 0, (LPARAM)batch)) delete batch;
                batch = nullptr;
            }
        }
        delete batch;
        CoUninitialize();
    }).detach();
}

// ---------------------------------------------------------------- folder watchers (one per pane slot)
static std::atomic<uint64_t> g_watchGen[4];
static HANDLE g_watchStop[4] = {nullptr, nullptr, nullptr, nullptr};
static std::wstring g_watchPath[4];

uint64_t WatchGeneration(int slot) { return g_watchGen[slot & 3].load(); }

void WatchFolder(HWND notify, int slot, const std::wstring& folder) {
    slot &= 3;
    if (_wcsicmp(g_watchPath[slot].c_str(), folder.c_str()) == 0 && (g_watchStop[slot] || folder.empty())) return;
    g_watchPath[slot] = folder;
    if (g_watchStop[slot]) { SetEvent(g_watchStop[slot]); CloseHandle(g_watchStop[slot]); g_watchStop[slot] = nullptr; }
    uint64_t gen = ++g_watchGen[slot];
    if (folder.empty()) return;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE stopForThread = nullptr;
    DuplicateHandle(GetCurrentProcess(), stop, GetCurrentProcess(), &stopForThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_watchStop[slot] = stop;
    std::thread([notify, folder, gen, slot, stopForThread] {
        HANDLE ch = FindFirstChangeNotificationW(folder.c_str(), FALSE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES);
        if (ch != INVALID_HANDLE_VALUE) {
            HANDLE waits[2] = {stopForThread, ch};
            while (true) {
                DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (r != WAIT_OBJECT_0 + 1) break;
                if (g_watchGen[slot].load() != gen) break;
                PostMessageW(notify, WM_STRATA_DIRCHANGED, (WPARAM)gen, (LPARAM)slot);
                if (!FindNextChangeNotification(ch)) break;
            }
            FindCloseChangeNotification(ch);
        }
        CloseHandle(stopForThread);
    }).detach();
}
