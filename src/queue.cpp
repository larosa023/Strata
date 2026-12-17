// Strata - transfer queue (see queue.h)
#include "queue.h"
#include "fs.h"
#include <objbase.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <algorithm>
#include <functional>
#include <map>
#include "config.h"

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Job {
    JobInfo info;
    std::vector<std::pair<std::wstring, std::wstring>> pairs;   // top-level (source, full destination)
    std::atomic<bool> cancel{false};
    std::atomic<bool> paused{false};
    HANDLE resume = nullptr;                                     // signaled while not paused
    bool sync = false;                                           // folder compare: older destinations go to the Recycle Bin
};
}  // namespace

static std::mutex g_lock;
static std::condition_variable g_cv;
static std::deque<std::shared_ptr<Job>> g_jobs;                 // all jobs (finished ones until cleared)
static HWND g_notify = nullptr;
static int g_nextId = 1;
static bool g_started = false;
static std::atomic<bool> g_shutdown{false};
static DWORD g_lastNotify = 0;

std::wstring FormatDuration(double s) {
    if (s < 0) return L"";
    if (s < 60) return std::to_wstring((int)std::max(1.0, s)) + L" sec";
    if (s < 3600) return std::to_wstring((int)(s / 60 + 0.5)) + L" min";
    int h = (int)(s / 3600);
    return std::to_wstring(h) + L" hr " + std::to_wstring((int)((s - h * 3600) / 60)) + L" min";
}

static void Notify(bool force = false) {
    DWORD now = GetTickCount();
    if (!force && now - g_lastNotify < 120) return;
    g_lastNotify = now;
    if (g_notify) PostMessageW(g_notify, WM_STRATA_QUEUE, 0, 0);
}

std::vector<JobInfo> QueueSnapshot() {
    std::lock_guard<std::mutex> l(g_lock);
    std::vector<JobInfo> out;
    for (auto& j : g_jobs) out.push_back(j->info);
    return out;
}

bool QueueBusy() {
    std::lock_guard<std::mutex> l(g_lock);
    for (auto& j : g_jobs)
        if (j->info.state == JobState::Queued || j->info.state == JobState::Scanning || j->info.state == JobState::Running ||
            j->info.state == JobState::Paused) return true;
    return false;
}

void QueuePause(int id, bool pause) {
    std::lock_guard<std::mutex> l(g_lock);
    for (auto& j : g_jobs) {
        if (j->info.id != id) continue;
        j->paused = pause;
        if (pause) ResetEvent(j->resume); else SetEvent(j->resume);
        if (j->info.state == JobState::Running || j->info.state == JobState::Paused)
            j->info.state = pause ? JobState::Paused : JobState::Running;
    }
    Notify(true);
}

void QueueCancel(int id) {
    std::lock_guard<std::mutex> l(g_lock);
    for (auto& j : g_jobs) {
        if (j->info.id != id) continue;
        j->cancel = true;
        SetEvent(j->resume);
        if (j->info.state == JobState::Queued) j->info.state = JobState::Cancelled;
    }
    Notify(true);
}

void QueueClearFinished() {
    std::lock_guard<std::mutex> l(g_lock);
    g_jobs.erase(std::remove_if(g_jobs.begin(), g_jobs.end(), [](const std::shared_ptr<Job>& j) {
        return j->info.state == JobState::Done || j->info.state == JobState::Failed || j->info.state == JobState::Cancelled;
    }), g_jobs.end());
    Notify(true);
}

void QueueShutdown() {
    g_shutdown = true;
    std::lock_guard<std::mutex> l(g_lock);
    for (auto& j : g_jobs) { j->cancel = true; SetEvent(j->resume); }
    g_cv.notify_all();
}

// ---------------------------------------------------------------- helpers
static std::wstring VolumeOf(const std::wstring& path) {
    wchar_t vol[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), vol, MAX_PATH)) return L"";
    return ToLower(vol);
}

static bool IsInside(const std::wstring& child, const std::wstring& parent) {
    std::wstring c = ToLower(child), p = ToLower(parent);
    return c.size() > p.size() && c.compare(0, p.size(), p) == 0 && c[p.size()] == L'\\';
}

static std::wstring KeepBothName(const std::wstring& dst) {
    std::wstring folder = PathParent(dst), leaf = PathLeaf(dst), base = leaf, ext;
    DWORD a = GetFileAttributesW(dst.c_str());
    size_t dot = leaf.find_last_of(L'.');
    if (!(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) && dot != std::wstring::npos && dot > 0) {
        base = leaf.substr(0, dot);
        ext = leaf.substr(dot);
    }
    for (int i = 2; i < 10000; ++i) {
        std::wstring cand = PathJoin(folder, base + L" (" + std::to_wstring(i) + L")" + ext);
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) return cand;
    }
    return dst;
}

static std::wstring CopyName(const std::wstring& dst) {
    // duplicating in the same folder: "name - Copy", "name - Copy (2)"
    std::wstring folder = PathParent(dst), leaf = PathLeaf(dst), base = leaf, ext;
    size_t dot = leaf.find_last_of(L'.');
    if (!IsDirectory(dst) && dot != std::wstring::npos && dot > 0) { base = leaf.substr(0, dot); ext = leaf.substr(dot); }
    std::wstring cand = PathJoin(folder, base + L" - Copy" + ext);
    for (int i = 2; GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES && i < 10000; ++i)
        cand = PathJoin(folder, base + L" - Copy (" + std::to_wstring(i) + L")" + ext);
    return cand;
}

static bool Sha256File(const std::wstring& path, std::vector<unsigned char>& out, std::atomic<bool>& cancel) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<unsigned char> buf(1 << 20);
        DWORD read = 0;
        ok = true;
        while (ReadFile(h, buf.data(), (DWORD)buf.size(), &read, nullptr) && read) {
            if (cancel) { ok = false; break; }
            BCryptHashData(hash, buf.data(), read, 0);
        }
        out.assign(32, 0);
        if (ok) ok = BCryptFinishHash(hash, out.data(), 32, 0) == 0;
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    return ok;
}

// Folder sync replaces older files: they go to the Recycle Bin first, but only on drives that have one
static bool HasRecycleBin(const std::wstring& path) {
    std::wstring vol = VolumeOf(path);
    return !vol.empty() && GetDriveTypeW(vol.c_str()) == DRIVE_FIXED;
}
static bool RecycleOne(const std::wstring& path) {
    std::wstring from = path;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_NO_UI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

// ---------------------------------------------------------------- zip / extract helpers (Windows' own tools, no installs)
static std::wstring SystemTool(const wchar_t* rel) {
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    return std::wstring(sys) + L"\\" + rel;
}

static std::wstring Base64(const std::string& bytes) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring out;
    size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        uint32_t v = ((uint8_t)bytes[i] << 16) | ((uint8_t)bytes[i + 1] << 8) | (uint8_t)bytes[i + 2];
        out += k[v >> 18]; out += k[(v >> 12) & 63]; out += k[(v >> 6) & 63]; out += k[v & 63];
    }
    if (i + 1 == bytes.size()) {
        uint32_t v = (uint8_t)bytes[i] << 16;
        out += k[v >> 18]; out += k[(v >> 12) & 63]; out += L"==";
    } else if (i + 2 == bytes.size()) {
        uint32_t v = ((uint8_t)bytes[i] << 16) | ((uint8_t)bytes[i + 1] << 8);
        out += k[v >> 18]; out += k[(v >> 12) & 63]; out += k[(v >> 6) & 63]; out += L'=';
    }
    return out;
}

// PowerShell -EncodedCommand takes the script as UTF-16LE in base64
static std::wstring EncodedScript(const std::wstring& script) {
    std::string raw((const char*)script.data(), script.size() * sizeof(wchar_t));
    return Base64(raw);
}

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static bool WriteJobFile(const std::wstring& path, const std::vector<std::wstring>& lines) {
    std::string body = "\xEF\xBB\xBF";
    for (auto& l : lines) { body += ToUtf8(l); body += "\r\n"; }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    bool ok = WriteFile(h, body.data(), (DWORD)body.size(), &w, nullptr) && w == body.size();
    CloseHandle(h);
    return ok;
}

static void SuspendProcess(DWORD pid, bool suspend) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != pid) continue;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (suspend) SuspendThread(th); else ResumeThread(th);
            CloseHandle(th);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
}

static void RemoveTree(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(PathJoin(path, L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                RemoveTree(PathJoin(path, fd.cFileName));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        RemoveDirectoryW(path.c_str());
    } else {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (a & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(path.c_str()); else DeleteFileW(path.c_str());
    }
}

static const wchar_t* kZipScript =
    L"$ErrorActionPreference='Stop'\n"
    L"[Console]::OutputEncoding=[Text.Encoding]::UTF8\n"
    L"Add-Type -AssemblyName System.IO.Compression\n"
    L"Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
    L"function Msg($x){$m=$x.Exception;while($m.InnerException){$m=$m.InnerException};$m.Message}\n"
    L"$l=[IO.File]::ReadAllLines($job,[Text.Encoding]::UTF8)\n"
    L"$fs=[IO.File]::Open($l[0],[IO.FileMode]::CreateNew)\n"
    L"$z=New-Object IO.Compression.ZipArchive($fs,[IO.Compression.ZipArchiveMode]::Create)\n"
    L"$lvl=[IO.Compression.CompressionLevel]::Optimal\n"
    L"for($i=1;$i -lt $l.Length;$i++){\n"
    L" if($l[$i] -eq ''){continue}\n"
    L" $p=$l[$i].Split([char]9)\n"
    L" try{\n"
    L"  if($p[0] -eq 'D'){[void]$z.CreateEntry($p[1])}\n"
    L"  else{[void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($z,$p[2],$p[1],$lvl)}\n"
    L"  [Console]::WriteLine('+')\n"
    L" }catch{[Console]::WriteLine('!'+$p[$p.Length-1]+'  '+(Msg $_))}\n"
    L"}\n"
    L"$z.Dispose();$fs.Dispose()\n"
    L"[Console]::WriteLine('ok')\n";

static const wchar_t* kUnzipScript =
    L"$ErrorActionPreference='Stop'\n"
    L"[Console]::OutputEncoding=[Text.Encoding]::UTF8\n"
    L"Add-Type -AssemblyName System.IO.Compression\n"
    L"Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
    L"function Msg($x){$m=$x.Exception;while($m.InnerException){$m=$m.InnerException};$m.Message}\n"
    L"$l=[IO.File]::ReadAllLines($job,[Text.Encoding]::UTF8)\n"
    L"$dest=[IO.Path]::GetFullPath($l[1]);if(-not $dest.EndsWith('\\')){$dest+='\\'}\n"
    L"$z=[IO.Compression.ZipFile]::OpenRead($l[0])\n"
    L"$n=0;$b=0;foreach($e in $z.Entries){$n++;$b+=$e.Length}\n"
    L"[Console]::WriteLine('T'+$n+' '+$b)\n"
    L"foreach($e in $z.Entries){\n"
    L" try{\n"
    L"  $name=$e.FullName.Replace('/','\\')\n"
    L"  $t=[IO.Path]::GetFullPath([IO.Path]::Combine($dest,$name))\n"
    L"  if(-not $t.StartsWith($dest,[StringComparison]::OrdinalIgnoreCase)){throw 'it points outside the folder, so it was skipped'}\n"
    L"  if($name.EndsWith('\\')){[void][IO.Directory]::CreateDirectory($t)}\n"
    L"  else{[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($t));[IO.Compression.ZipFileExtensions]::ExtractToFile($e,$t,$true)}\n"
    L"  [Console]::WriteLine('+'+$e.Length)\n"
    L" }catch{[Console]::WriteLine('!'+$e.FullName+'  '+(Msg $_))}\n"
    L"}\n"
    L"$z.Dispose()\n"
    L"[Console]::WriteLine('ok')\n";

// ---------------------------------------------------------------- the copy engine
namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Entry { std::wstring src, dst; bool dir; uint64_t size; };
}  // namespace

namespace {  // file-local type (keeps it from clashing with same-named types in other files)
struct Runner {
    std::shared_ptr<Job> job;
    JobResult* result;
    int conflictAll = -1;      // remembered "do this for all" conflict answer
    bool skipAllErrors = false;
    uint64_t sampleBytes = 0;
    DWORD sampleTick = 0;
    double rate = 0;

    void Update(const std::function<void(JobInfo&)>& f, bool force = false) {
        { std::lock_guard<std::mutex> l(g_lock); f(job->info); }
        Notify(force);
    }

    int Ask(QueueAsk::Kind kind, const std::wstring& src, const std::wstring& dst, const std::wstring& msg, bool* all) {
        QueueAsk a;
        a.kind = kind;
        a.src = src;
        a.dst = dst;
        a.message = msg;
        DWORD_PTR r = 0;
        if (!SendMessageTimeoutW(g_notify, WM_STRATA_QUEUEASK, 0, (LPARAM)&a, SMTO_NORMAL, 0x7FFFFFFF, &r)) return kind == QueueAsk::Conflict ? 3 : 2;
        if (all) *all = a.applyToAll;
        return a.answer;
    }

    bool WaitIfPaused() {
        if (job->paused) {
            Update([](JobInfo& i) { i.state = JobState::Paused; i.bytesPerSec = 0; }, true);
            WaitForSingleObject(job->resume, INFINITE);
            sampleTick = GetTickCount();
            Update([](JobInfo& i) { if (i.state == JobState::Paused) i.state = JobState::Running; }, true);
        }
        return !job->cancel;
    }

    void Progress(uint64_t done) {
        DWORD now = GetTickCount();
        if (!sampleTick) { sampleTick = now; sampleBytes = done; }
        DWORD dt = now - sampleTick;
        if (dt >= 400) {
            double inst = (double)(done - sampleBytes) * 1000.0 / dt;
            rate = rate <= 0 ? inst : rate * 0.7 + inst * 0.3;   // smoothed
            sampleTick = now;
            sampleBytes = done;
        }
        Update([&](JobInfo& i) {
            i.doneBytes = done;
            i.bytesPerSec = rate;
            i.etaSec = rate > 1 ? (double)(i.totalBytes > done ? i.totalBytes - done : 0) / rate : -1;
        });
    }

    // Error handling: returns true to retry, false to skip; sets cancel on cancel.
    bool OnError(const std::wstring& what, const std::wstring& path, DWORD err) {
        std::wstring msg = what + L"\n" + path + L"\n\n" + ErrorText(err);
        Update([&](JobInfo& i) { i.lastError = msg; });
        if (skipAllErrors || g_skipErrorsDefault) { Update([](JobInfo& i) { i.skipped++; i.errors++; }); return false; }
        bool all = false;
        int a = Ask(QueueAsk::Error, path, L"", msg, &all);
        if (a == 0) return true;
        if (a == 1) { if (all) skipAllErrors = true; Update([](JobInfo& i) { i.skipped++; i.errors++; }); return false; }
        job->cancel = true;
        return false;
    }

    static std::wstring ErrorText(DWORD err) {
        wchar_t* buf = nullptr;
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0,
                       (LPWSTR)&buf, 0, nullptr);
        std::wstring s = buf ? buf : L"Unknown error";
        LocalFree(buf);
        while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
        return s;
    }

    static bool g_skipErrorsDefault;

    void Scan(const std::wstring& src, const std::wstring& dst, std::vector<Entry>& out, uint64_t& bytes) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &fa)) {
            out.push_back({src, dst, false, 0});   // will report the error when copied
            return;
        }
        if (!(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            uint64_t sz = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            out.push_back({src, dst, false, sz});
            bytes += sz;
            return;
        }
        out.push_back({src, dst, true, 0});
        if (fa.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return;   // copy junctions as empty folders, never follow them
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(PathJoin(src, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (job->cancel) break;
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            Scan(PathJoin(src, fd.cFileName), PathJoin(dst, fd.cFileName), out, bytes);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    static DWORD CALLBACK CopyProgress(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                                       HANDLE, HANDLE, LPVOID ctx) {
        auto* c = static_cast<std::pair<Runner*, uint64_t>*>(ctx);
        Runner* r = c->first;
        if (r->job->cancel) return PROGRESS_CANCEL;
        if (r->job->paused) {
            // block inside the copy; CopyFileEx resumes where it was
            r->Update([](JobInfo& i) { i.state = JobState::Paused; i.bytesPerSec = 0; }, true);
            WaitForSingleObject(r->job->resume, INFINITE);
            r->sampleTick = GetTickCount();
            r->Update([](JobInfo& i) { if (i.state == JobState::Paused) i.state = JobState::Running; }, true);
            if (r->job->cancel) return PROGRESS_CANCEL;
        }
        r->Progress(c->second + (uint64_t)transferred.QuadPart);
        return PROGRESS_CONTINUE;
    }

    // Copies one file; returns true when the file is at `dst` (or was deliberately skipped -> false)
    bool CopyOne(const Entry& e, std::wstring& dstOut, uint64_t baseBytes) {
        std::wstring dst = e.dst;
        if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (_wcsicmp(dst.c_str(), e.src.c_str()) == 0) {
                dst = CopyName(dst);
            } else if (job->sync && !IsDirectory(dst) && HasRecycleBin(dst) && RecycleOne(dst)) {
                result->replaced.push_back(dst);   // the older copy is in the Recycle Bin; undo brings it back
            } else {
                int a = conflictAll;
                if (a < 0) {
                    bool all = false;
                    a = Ask(QueueAsk::Conflict, e.src, dst, L"", &all);
                    if (all) conflictAll = a;
                }
                if (a == 1) { Update([](JobInfo& i) { i.skipped++; }); return false; }
                if (a == 3) { job->cancel = true; return false; }
                if (a == 2) dst = KeepBothName(dst);
                if (a == 0) SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
            }
        }
        Update([&](JobInfo& i) { i.current = PathLeaf(e.src); });
        std::pair<Runner*, uint64_t> ctx{this, baseBytes};
        DWORD flags = COPY_FILE_ALLOW_DECRYPTED_DESTINATION;
        if (e.size > 256ull * 1024 * 1024) flags |= COPY_FILE_NO_BUFFERING;   // big files copy faster unbuffered
        for (;;) {
            BOOL cancelFlag = FALSE;
            if (CopyFileExW(e.src.c_str(), dst.c_str(), CopyProgress, &ctx, &cancelFlag, flags)) break;
            DWORD err = GetLastError();
            if (err == ERROR_REQUEST_ABORTED || job->cancel) { DeleteFileW(dst.c_str()); job->cancel = true; return false; }
            if (!OnError(L"Couldn't copy", e.src, err)) return false;
        }
        if (job->info.verify) {
            Update([&](JobInfo& i) { i.current = L"Verifying " + PathLeaf(e.src); });
            std::vector<unsigned char> a, b;
            if (!Sha256File(e.src, a, job->cancel) || !Sha256File(dst, b, job->cancel) || a != b) {
                if (job->cancel) return false;
                DeleteFileW(dst.c_str());
                OnError(L"The copy didn't match the original (verification failed)", e.src, ERROR_CRC);
                return false;
            }
        }
        dstOut = dst;
        return true;
    }

    // Runs one of Windows' own command-line tools hidden, feeding each output line to `onLine`.
    // Honors pause (suspends the tool) and cancel (stops it). Returns the exit code, -1 when cancelled, -2 when it couldn't start.
    int RunTool(const std::wstring& exe, const std::wstring& cmdline, const std::wstring& cwd, const std::function<void(const std::string&)>& onLine) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return -2;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = nul;
        si.hStdOutput = wr;
        si.hStdError = wr;
        PROCESS_INFORMATION pi{};
        std::wstring cl = cmdline;
        BOOL started = CreateProcessW(exe.c_str(), &cl[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                                      cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
        DWORD startErr = GetLastError();
        CloseHandle(wr);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!started) {
            CloseHandle(rd);
            Log(L"Couldn't start %ls (%lu)", exe.c_str(), startErr);
            return -2;
        }
        std::string pending;
        auto drain = [&] {
            DWORD avail = 0;
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
                char buf[4096];
                DWORD got = 0;
                if (!ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || !got) break;
                pending.append(buf, got);
                size_t nl;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    std::string line = pending.substr(0, nl);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    pending.erase(0, nl + 1);
                    onLine(line);
                }
            }
        };
        int code = -1;
        for (;;) {
            drain();
            if (job->cancel) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 3000); break; }
            if (job->paused) {
                SuspendProcess(pi.dwProcessId, true);
                Update([](JobInfo& i) { i.state = JobState::Paused; i.bytesPerSec = 0; }, true);
                WaitForSingleObject(job->resume, INFINITE);
                SuspendProcess(pi.dwProcessId, false);
                Update([](JobInfo& i) { if (i.state == JobState::Paused) i.state = JobState::Running; }, true);
                continue;
            }
            if (WaitForSingleObject(pi.hProcess, 60) == WAIT_OBJECT_0) {
                drain();
                if (!pending.empty()) { onLine(pending); pending.clear(); }
                DWORD ec = 1;
                GetExitCodeProcess(pi.hProcess, &ec);
                code = (int)ec;
                break;
            }
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(rd);
        return job->cancel ? -1 : code;
    }

    int RunPowerShell(const wchar_t* script, const std::wstring& jobFile, const std::function<void(const std::string&)>& onLine) {
        std::wstring quoted = jobFile;
        for (size_t k = 0; (k = quoted.find(L'\'', k)) != std::wstring::npos; k += 2) quoted.insert(k, 1, L'\'');
        std::wstring full = L"$job='" + quoted + L"'\n" + script;
        std::wstring exe = SystemTool(L"WindowsPowerShell\\v1.0\\powershell.exe");
        return RunTool(exe, L"\"" + exe + L"\" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + EncodedScript(full),
                       L"", onLine);
    }

    std::wstring TempJobFile() {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        return PathJoin(tmp, L"strata-job-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(job->info.id) + L".txt");
    }

    void Problem(const std::wstring& what) {
        Update([&](JobInfo& i) { i.errors++; i.lastError = what; });
        Log(L"Archive job %d: %ls", job->info.id, what.c_str());
    }

    void Finish() {
        Update([&](JobInfo& i) {
            i.state = job->cancel ? JobState::Cancelled : (i.errors && result->created.empty()) ? JobState::Failed : JobState::Done;
            i.current.clear();
            i.bytesPerSec = 0;
            i.etaSec = -1;
            i.doneBytes = i.totalBytes;
        }, true);
    }

    // Plan a zip: entry names use '/', folders get their own entries so empty ones survive
    void ZipScan(const std::wstring& path, const std::wstring& entry, std::vector<std::wstring>& lines, uint64_t& bytes, std::vector<uint64_t>& sizes) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) { Problem(L"Couldn't read " + path); return; }
        if (!(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            uint64_t sz = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            lines.push_back(L"F\t" + entry + L"\t" + path);
            sizes.push_back(sz);
            bytes += sz;
            return;
        }
        lines.push_back(L"D\t" + entry + L"/");
        sizes.push_back(0);
        if (fa.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return;   // never follow junctions
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(PathJoin(path, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (job->cancel) break;
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            ZipScan(PathJoin(path, fd.cFileName), entry + L"/" + fd.cFileName, lines, bytes, sizes);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    void RunZip() {
        Update([](JobInfo& i) { i.state = JobState::Scanning; }, true);
        std::wstring zipPath = job->pairs.empty() ? L"" : job->pairs[0].second;
        if (GetFileAttributesW(zipPath.c_str()) != INVALID_FILE_ATTRIBUTES) zipPath = KeepBothName(zipPath);
        std::wstring partial = zipPath + L".partial";
        DeleteFileW(partial.c_str());
        std::vector<std::wstring> lines{partial};
        std::vector<uint64_t> sizes{0};
        uint64_t total = 0;
        for (auto& p : job->pairs) {
            if (job->cancel) break;
            ZipScan(p.first, PathLeaf(p.first), lines, total, sizes);
        }
        size_t files = 0;
        for (auto& l : lines) if (l.size() > 1 && l[0] == L'F') ++files;
        Update([&](JobInfo& i) { i.totalBytes = total; i.totalFiles = files; i.state = JobState::Running; i.current = PathLeaf(zipPath); }, true);
        std::wstring jf = TempJobFile();
        if (!job->cancel) {
            if (!WriteJobFile(jf, lines)) Problem(L"Couldn't write a temporary file");
            else {
                size_t k = 0;
                uint64_t done = 0;
                bool ok = false;
                int code = RunPowerShell(kZipScript, jf, [&](const std::string& line) {
                    if (line == "ok") { ok = true; return; }
                    if (!line.empty() && (line[0] == '+' || line[0] == '!')) {
                        ++k;
                        if (k < sizes.size()) done += sizes[k];
                        if (line[0] == '!') Problem(L"Couldn't add " + FromUtf8(line.substr(1)));
                        else if (k < lines.size() && lines[k][0] == L'F') Update([](JobInfo& i) { i.doneFiles++; });
                        Progress(done);
                        return;
                    }
                    if (!line.empty() && !ok) Update([&](JobInfo& i) { i.lastError = FromUtf8(line); });
                });
                if (code == -2) Problem(L"Windows PowerShell couldn't be started, so the zip wasn't made");
                else if (!job->cancel && (!ok || code != 0)) Problem(L"The zip couldn't be made" + (job->info.lastError.empty() ? L"" : L": " + job->info.lastError));
                if (ok && code == 0 && !job->cancel) {
                    if (MoveFileExW(partial.c_str(), zipPath.c_str(), 0)) result->created.push_back(zipPath);
                    else Problem(L"Couldn't name the zip " + PathLeaf(zipPath));
                }
            }
            DeleteFileW(jf.c_str());
        }
        DeleteFileW(partial.c_str());
        Finish();
    }

    void RunExtract() {
        Update([](JobInfo& i) { i.state = JobState::Scanning; }, true);
        std::wstring archive = job->pairs.empty() ? L"" : job->pairs[0].first;
        std::wstring parent = job->pairs.empty() ? L"" : job->pairs[0].second;
        std::wstring leaf = PathLeaf(archive), base = leaf;
        size_t dot = base.find_last_of(L'.');
        std::wstring ext = dot == std::wstring::npos ? L"" : ToLower(base.substr(dot));
        if (dot != std::wstring::npos && dot > 0) base = base.substr(0, dot);
        if (base.size() > 4 && _wcsicmp(base.c_str() + base.size() - 4, L".tar") == 0) base = base.substr(0, base.size() - 4);   // x.tar.gz
        std::wstring dest = PathJoin(parent, base);
        if (GetFileAttributesW(dest.c_str()) != INVALID_FILE_ATTRIBUTES) dest = KeepBothName(dest);
        if (!CreateDirectoryW(dest.c_str(), nullptr)) {
            Problem(L"Couldn't create the folder " + dest + L" (" + ErrorText(GetLastError()) + L")");
            Finish();
            return;
        }
        Update([&](JobInfo& i) { i.state = JobState::Running; i.current = leaf; }, true);
        bool ok = false;
        int code = 0;
        uint64_t done = 0;
        if (ext == L".zip") {
            std::wstring jf = TempJobFile();
            if (!WriteJobFile(jf, {archive, dest})) Problem(L"Couldn't write a temporary file");
            else {
                code = RunPowerShell(kUnzipScript, jf, [&](const std::string& line) {
                    if (line == "ok") { ok = true; return; }
                    if (line.size() > 1 && line[0] == 'T') {
                        unsigned long long n = 0, b = 0;
                        sscanf(line.c_str() + 1, "%llu %llu", &n, &b);
                        Update([&](JobInfo& i) { i.totalFiles = (size_t)n; i.totalBytes = b; }, true);
                        return;
                    }
                    if (!line.empty() && line[0] == '+') {
                        done += strtoull(line.c_str() + 1, nullptr, 10);
                        Update([](JobInfo& i) { i.doneFiles++; });
                        Progress(done);
                        return;
                    }
                    if (!line.empty() && line[0] == '!') { Problem(L"Couldn't extract " + FromUtf8(line.substr(1))); return; }
                    if (!line.empty() && !ok) Update([&](JobInfo& i) { i.lastError = FromUtf8(line); });
                });
                DeleteFileW(jf.c_str());
            }
            if (code == -2) Problem(L"Windows PowerShell couldn't be started, so nothing was extracted");
        } else {
            // 7z, rar, tar, tar.gz and friends: Windows' built-in tar
            std::wstring arc = archive;
            for (wchar_t ch : arc) if (ch > 127) {
                wchar_t sp[MAX_PATH] = {};
                if (GetShortPathNameW(archive.c_str(), sp, MAX_PATH)) arc = sp;
                break;
            }
            std::wstring tar = SystemTool(L"tar.exe");
            code = RunTool(tar, L"\"" + tar + L"\" -x -v -f \"" + arc + L"\"", dest, [&](const std::string& line) {
                if (line.size() > 2 && line[0] == 'x' && line[1] == ' ') {
                    Update([&](JobInfo& i) { i.doneFiles++; i.current = FromUtf8(line.substr(2)); });
                    return;
                }
                if (!line.empty()) Update([&](JobInfo& i) { i.lastError = FromUtf8(line); });
            });
            ok = code == 0;
            if (code == -2) Problem(L"Windows' tar tool couldn't be started (it comes with Windows 10 1803 and later)");
        }
        if (job->cancel) { RemoveTree(dest); Finish(); return; }
        if (!ok || code != 0) {
            if (code != -2) Problem(L"Some files couldn't be extracted" + (job->info.lastError.empty() ? L"" : L": " + job->info.lastError));
        }
        // nothing came out: remove the empty folder
        bool empty = true;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(PathJoin(dest, L"*").c_str(), &fd);
        std::wstring only;
        int count = 0;
        bool onlyIsDir = false;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                empty = false;
                ++count;
                only = fd.cFileName;
                onlyIsDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (empty) { RemoveDirectoryW(dest.c_str()); Finish(); return; }
        // the archive held one folder: use it instead of a folder inside a folder
        if (count == 1 && onlyIsDir) {
            std::wstring inner = PathJoin(dest, only), target = PathJoin(parent, only);
            if (_wcsicmp(only.c_str(), PathLeaf(dest).c_str()) == 0) {
                std::wstring tmp = dest + L".strata-tmp";
                if (MoveFileExW(inner.c_str(), tmp.c_str(), 0)) {
                    if (RemoveDirectoryW(dest.c_str()) && MoveFileExW(tmp.c_str(), dest.c_str(), 0)) {}
                    else MoveFileExW(tmp.c_str(), inner.c_str(), 0);
                }
            } else if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES && MoveFileExW(inner.c_str(), target.c_str(), 0)) {
                RemoveDirectoryW(dest.c_str());
                dest = target;
            }
        }
        result->created.push_back(dest);
        Finish();
    }

    void Run() {
        if (job->info.kind == JobKind::Zip) { RunZip(); return; }
        if (job->info.kind == JobKind::Extract) { RunExtract(); return; }
        JobInfo& info = job->info;
        bool isMove = info.kind == JobKind::Move;
        Update([](JobInfo& i) { i.state = JobState::Scanning; }, true);

        // Fast path: moving within one drive is just a rename
        std::vector<std::pair<std::wstring, std::wstring>> slow;
        for (auto& p : job->pairs) {
            if (job->cancel) break;
            if (IsInside(p.second, p.first) || _wcsicmp(p.first.c_str(), p.second.c_str()) == 0) {
                if (isMove && _wcsicmp(p.first.c_str(), p.second.c_str()) == 0) continue;   // already there
                if (IsInside(p.second, p.first)) {
                    OnError(L"A folder can't be copied or moved into itself", p.first, ERROR_INVALID_PARAMETER);
                    continue;
                }
            }
            if (isMove && VolumeOf(p.first) == VolumeOf(PathParent(p.second)) && !VolumeOf(p.first).empty()) {
                std::wstring dst = p.second;
                if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    if (IsDirectory(dst) && IsDirectory(p.first)) { slow.push_back(p); continue; }   // merge folders the slow way
                    int a = conflictAll;
                    if (a < 0) { bool all = false; a = Ask(QueueAsk::Conflict, p.first, dst, L"", &all); if (all) conflictAll = a; }
                    if (a == 1) { Update([](JobInfo& i) { i.skipped++; }); continue; }
                    if (a == 3) { job->cancel = true; break; }
                    if (a == 2) dst = KeepBothName(dst);
                }
                for (;;) {
                    if (MoveFileExW(p.first.c_str(), dst.c_str(), a_replace(dst, p.first) ? MOVEFILE_REPLACE_EXISTING : 0)) {
                        result->moved.push_back({p.first, dst});
                        TagsMovedHook(p.first, dst);
                        break;
                    }
                    if (!OnError(L"Couldn't move", p.first, GetLastError())) break;
                }
                continue;
            }
            slow.push_back(p);
        }

        // Plan the rest
        std::vector<Entry> plan;
        uint64_t total = 0;
        for (auto& p : slow) {
            if (job->cancel) break;
            std::wstring dst = p.second;
            if (!isMove && _wcsicmp(p.first.c_str(), dst.c_str()) == 0) dst = CopyName(dst);   // duplicate in place
            Scan(p.first, dst, plan, total);
        }
        size_t files = 0;
        for (auto& e : plan) if (!e.dir) ++files;
        Update([&](JobInfo& i) { i.totalBytes = total; i.totalFiles = files; i.state = JobState::Running; }, true);

        // Enough space?
        if (!plan.empty() && !job->cancel) {
            ULARGE_INTEGER freeBytes{};
            if (GetDiskFreeSpaceExW(info.dest.c_str(), &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < total) {
                std::wstring m = L"The destination has " + FormatSize(freeBytes.QuadPart) + L" free, but " + FormatSize(total) +
                                 L" is needed.";
                if (Ask(QueueAsk::LowSpace, L"", info.dest, m, nullptr) != 0) job->cancel = true;
            }
        }

        // Copy
        uint64_t done = 0;
        std::vector<std::wstring> createdDirs;
        std::vector<std::wstring> copiedFiles;   // sources successfully copied (for move)
        std::map<std::wstring, std::wstring> topRenamed;
        for (size_t k = 0; k < plan.size() && !job->cancel; ++k) {
            Entry e = plan[k];
            if (!WaitIfPaused()) break;
            if (e.dir) {
                for (;;) {
                    if (CreateDirectoryW(e.dst.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) break;
                    if (!OnError(L"Couldn't create the folder", e.dst, GetLastError())) break;
                }
                createdDirs.push_back(e.src);
                continue;
            }
            std::wstring dstOut;
            bool ok = CopyOne(e, dstOut, done);
            done += e.size;
            Progress(done);
            if (ok) {
                copiedFiles.push_back(e.src);
                if (isMove) {
                    SetFileAttributesW(e.src.c_str(), FILE_ATTRIBUTE_NORMAL);
                    if (!DeleteFileW(e.src.c_str())) Log(L"Move: couldn't delete source %ls (%lu)", e.src.c_str(), GetLastError());
                }
                if (dstOut != e.dst) topRenamed[e.dst] = dstOut;
            }
            Update([](JobInfo& i) { i.doneFiles++; });
        }
        // Moving folders across drives: remove the (now empty) source folders, deepest first
        if (isMove && !job->cancel)
            for (auto it = createdDirs.rbegin(); it != createdDirs.rend(); ++it) RemoveDirectoryW(it->c_str());

        // Record top-level results for undo / selection
        for (auto& p : slow) {
            std::wstring dst = p.second;
            if (!isMove && _wcsicmp(p.first.c_str(), dst.c_str()) == 0) continue;
            auto r = topRenamed.find(dst);
            if (r != topRenamed.end()) dst = r->second;
            if (GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            if (isMove) { result->moved.push_back({p.first, dst}); TagsMovedHook(p.first, dst); }
            else if (std::find(result->replaced.begin(), result->replaced.end(), dst) == result->replaced.end()) result->created.push_back(dst);
        }
        Update([&](JobInfo& i) {
            i.state = job->cancel ? JobState::Cancelled : (i.errors && i.doneFiles == 0 && i.totalFiles) ? JobState::Failed : JobState::Done;
            i.current.clear();
            i.bytesPerSec = 0;
            i.etaSec = -1;
            i.doneBytes = i.totalBytes;
        }, true);
    }

    static bool a_replace(const std::wstring& dst, const std::wstring& src) {
        return GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES && _wcsicmp(dst.c_str(), src.c_str()) != 0;
    }
    static void TagsMovedHook(const std::wstring& from, const std::wstring& to);
};
}  // namespace

bool Runner::g_skipErrorsDefault = false;

void Runner::TagsMovedHook(const std::wstring&, const std::wstring&) {}   // tags are updated on the UI thread from JobResult

static void Worker() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock<std::mutex> l(g_lock);
            g_cv.wait(l, [] {
                if (g_shutdown) return true;
                for (auto& j : g_jobs) if (j->info.state == JobState::Queued) return true;
                return false;
            });
            if (g_shutdown) break;
            for (auto& j : g_jobs) if (j->info.state == JobState::Queued) { job = j; break; }
        }
        if (!job) continue;
        auto* result = new JobResult;
        result->id = job->info.id;
        result->kind = job->info.kind;
        result->dest = job->info.dest;
        Runner::g_skipErrorsDefault = g_config.skipErrors;
        Runner r{job, result};
        // Settings > File operations > "When a file already exists"
        if (g_config.conflictDefault == L"replace") r.conflictAll = 0;
        else if (g_config.conflictDefault == L"skip") r.conflictAll = 1;
        else if (g_config.conflictDefault == L"keepboth") r.conflictAll = 2;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        DWORD t0 = GetTickCount();
        r.Run();
        result->ms = GetTickCount() - t0;
        result->bytes = job->info.doneBytes;
        result->files = job->info.doneFiles;
        result->cancelled = job->cancel;
        result->ok = !job->cancel && job->info.errors == 0;
        result->errors = job->info.errors;
        result->skipped = job->info.skipped;
        Log(L"Job %d (%ls) finished: ok=%d cancelled=%d errors=%u", job->info.id, job->info.title.c_str(), result->ok,
            result->cancelled, (unsigned)result->errors);
        if (!PostMessageW(g_notify, WM_STRATA_JOBDONE, 0, (LPARAM)result)) delete result;
    }
    CoUninitialize();
}

void QueueInit(HWND notify) {
    g_notify = notify;
    if (g_started) return;
    g_started = true;
    std::thread(Worker).detach();
}

static int AddJob(JobKind kind, std::vector<std::pair<std::wstring, std::wstring>> pairs, const std::wstring& dest,
                  const std::wstring& title, bool verify, bool sync = false) {
    auto job = std::make_shared<Job>();
    job->sync = sync;
    job->resume = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    job->pairs = std::move(pairs);
    std::lock_guard<std::mutex> l(g_lock);
    job->info.id = g_nextId++;
    job->info.kind = kind;
    job->info.dest = dest;
    job->info.title = title;
    job->info.verify = verify;
    g_jobs.push_back(job);
    if (g_jobs.size() > 40) {
        auto it = std::find_if(g_jobs.begin(), g_jobs.end(), [](const std::shared_ptr<Job>& j) {
            return j->info.state == JobState::Done || j->info.state == JobState::Cancelled || j->info.state == JobState::Failed;
        });
        if (it != g_jobs.end()) g_jobs.erase(it);
    }
    g_cv.notify_all();
    Notify(true);
    return job->info.id;
}

int QueueAdd(JobKind kind, const std::vector<std::wstring>& sources, const std::wstring& destFolder, bool verify) {
    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    for (auto& s : sources) pairs.push_back({s, PathJoin(destFolder, PathLeaf(s))});
    std::wstring what = sources.size() == 1 ? L"\"" + PathLeaf(sources[0]) + L"\"" : std::to_wstring(sources.size()) + L" items";
    std::wstring title = (kind == JobKind::Copy ? L"Copying " : L"Moving ") + what + L" to " + PathLeaf(destFolder);
    return AddJob(kind, std::move(pairs), destFolder, title, verify);
}

int QueueAddPairs(JobKind kind, const std::vector<std::pair<std::wstring, std::wstring>>& pairs, const std::wstring& title) {
    return AddJob(kind, pairs, pairs.empty() ? L"" : PathParent(pairs[0].second), title, false);
}

int QueueAddSync(const std::vector<std::pair<std::wstring, std::wstring>>& pairs, const std::wstring& destFolder, const std::wstring& title) {
    return AddJob(JobKind::Copy, pairs, destFolder, title, g_config.verifyCopies, true);
}

int QueueAddZip(const std::vector<std::wstring>& sources, const std::wstring& zipPath) {
    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    for (auto& s : sources) pairs.push_back({s, zipPath});
    std::wstring what = sources.size() == 1 ? L"\"" + PathLeaf(sources[0]) + L"\"" : std::to_wstring(sources.size()) + L" items";
    return AddJob(JobKind::Zip, std::move(pairs), PathParent(zipPath), L"Zipping " + what + L" into " + PathLeaf(zipPath), false);
}

int QueueAddExtract(const std::wstring& archive, const std::wstring& destParent) {
    return AddJob(JobKind::Extract, {{archive, destParent}}, destParent, L"Extracting \"" + PathLeaf(archive) + L"\" to " + PathLeaf(destParent), false);
}
