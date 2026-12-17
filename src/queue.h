// Strata - transfer queue: copy / move with pause, resume, cancel, skip-on-error, verification,
// speed and time remaining. Jobs run one at a time on a background thread.
#pragma once
#include "common.h"

enum class JobKind { Copy, Move, Zip, Extract };
enum class JobState { Queued, Scanning, Running, Paused, Done, Failed, Cancelled };

struct JobInfo {
    int id = 0;
    JobKind kind = JobKind::Copy;
    JobState state = JobState::Queued;
    std::wstring title;          // "Copying 12 items to Bids"
    std::wstring dest;           // destination folder
    std::wstring current;        // file being copied
    uint64_t totalBytes = 0, doneBytes = 0;
    size_t totalFiles = 0, doneFiles = 0;
    double bytesPerSec = 0;
    double etaSec = -1;
    size_t errors = 0, skipped = 0;
    bool verify = false;
    std::wstring lastError;
};

// One finished job, for refresh + undo
struct JobResult {
    int id = 0;
    JobKind kind = JobKind::Copy;
    bool ok = false, cancelled = false;
    std::wstring dest;
    std::vector<std::pair<std::wstring, std::wstring>> moved;   // (from, to) top-level items that now live at `to`
    std::vector<std::wstring> created;                           // top-level items a copy created (or the zip / extracted folder)
    std::vector<std::wstring> replaced;                          // folder sync: older files that went to the Recycle Bin
    size_t errors = 0, skipped = 0;
    uint64_t bytes = 0;      // total bytes transferred
    size_t files = 0;
    DWORD ms = 0;            // how long it took
};

// Questions the worker asks the UI (sent synchronously with WM_STRATA_QUEUEASK, lParam = QueueAsk*)
struct QueueAsk {
    enum Kind { Conflict, Error, LowSpace } kind = Conflict;
    std::wstring src, dst, message;
    int answer = 0;              // Conflict: 0 replace, 1 skip, 2 keep both, 3 cancel job
                                 // Error: 0 retry, 1 skip, 2 cancel job;  LowSpace: 0 continue, 1 cancel
    bool applyToAll = false;
};

void QueueInit(HWND notify);
// Copy or move `sources` into `destFolder`. Returns the job id.
int QueueAdd(JobKind kind, const std::vector<std::wstring>& sources, const std::wstring& destFolder, bool verify);
// Move explicit (from, to) pairs (used by undo).
int QueueAddPairs(JobKind kind, const std::vector<std::pair<std::wstring, std::wstring>>& pairs, const std::wstring& title);
// Folder compare: copy (source file, destination file) pairs. A destination that already exists is
// older: it goes to the Recycle Bin first (on drives that have one), so undo can bring it back.
int QueueAddSync(const std::vector<std::pair<std::wstring, std::wstring>>& pairs, const std::wstring& destFolder, const std::wstring& title);
// Make `zipPath` from `sources` (files and folders that share one parent folder).
int QueueAddZip(const std::vector<std::wstring>& sources, const std::wstring& zipPath);
// Extract `archive` into a new folder inside `destParent` (named after the archive).
int QueueAddExtract(const std::wstring& archive, const std::wstring& destParent);
void QueuePause(int id, bool pause);
void QueueCancel(int id);
void QueueClearFinished();
std::vector<JobInfo> QueueSnapshot();
bool QueueBusy();                // a job is queued or running
void QueueShutdown();            // cancels everything (app exit)

std::wstring FormatDuration(double seconds);
