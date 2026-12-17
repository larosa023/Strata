// Strata - terminal and custom actions (see actions.h)
#include "actions.h"
#include "fs.h"
#include <shellapi.h>
#include <shlobj.h>

static std::wstring Quote(const std::wstring& s) {
    std::wstring q = s;
    if (!q.empty() && q.back() == L'\\') q += L'\\';   // "C:\" would escape the closing quote
    return L"\"" + q + L"\"";
}

// ShellExecuteEx; returns ERROR_SUCCESS or the error (ERROR_CANCELLED when the user said no to the admin prompt)
static DWORD Launch(HWND owner, const std::wstring& file, const std::wstring& params, const std::wstring& dir, bool admin) {
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = owner;
    sei.lpVerb = admin ? L"runas" : L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) return ERROR_SUCCESS;
    DWORD e = GetLastError();
    return e ? e : ERROR_FILE_NOT_FOUND;
}

void OpenTerminalHere(HWND owner, const std::wstring& folder, bool admin) {
    if (folder.empty()) return;
    std::wstring ps = folder;
    for (size_t k = 0; (k = ps.find(L'\'', k)) != std::wstring::npos; k += 2) ps.insert(k, 1, L'\'');
    std::wstring psArgs = L"-NoExit -Command \"Set-Location -LiteralPath '" + ps + L"'\"";
    struct Try { const wchar_t* exe; std::wstring args; };
    Try wt{L"wt.exe", L"-d " + Quote(folder)}, pwsh{L"pwsh.exe", psArgs}, posh{L"powershell.exe", psArgs},
        cmd{L"cmd.exe", L"/k cd /d " + Quote(folder)};
    std::vector<Try> order;
    const std::wstring& t = g_config.terminal;
    if (t == L"pwsh") order = {pwsh, posh};
    else if (t == L"powershell") order = {posh};
    else if (t == L"cmd") order = {cmd};
    else order = {wt, posh, cmd};   // auto / Windows Terminal
    for (auto& o : order) {
        DWORD e = Launch(owner, o.exe, o.args, folder, admin);
        if (e == ERROR_SUCCESS || e == ERROR_CANCELLED) return;
    }
}

static std::wstring ExpandArgs(const std::wstring& tmpl, const std::wstring& folder, const std::wstring& one,
                               const std::vector<std::wstring>& all, bool* usedSingle, bool* usedAny) {
    std::wstring out;
    for (size_t i = 0; i < tmpl.size();) {
        if (tmpl[i] == L'{') {
            size_t close = tmpl.find(L'}', i);
            if (close != std::wstring::npos) {
                std::wstring key = ToLower(tmpl.substr(i + 1, close - i - 1));
                bool inQuotes = i > 0 && tmpl[i - 1] == L'"';
                auto put = [&](const std::wstring& v) { out += inQuotes ? v : Quote(v); };
                bool known = true;
                if (key == L"path") { put(one); *usedSingle = true; }
                else if (key == L"name") { put(PathLeaf(one)); *usedSingle = true; }
                else if (key == L"folder") put(folder);
                else if (key == L"paths") {
                    for (size_t k = 0; k < all.size(); ++k) { if (k) out += L' '; out += Quote(all[k]); }
                } else known = false;
                if (known) { *usedAny = true; i = close + 1; continue; }
            }
        }
        out += tmpl[i++];
    }
    return out;
}

bool RunCustomAction(HWND owner, const CustomAction& a, const std::wstring& folder, const std::vector<std::wstring>& paths, std::wstring* error) {
    std::vector<std::wstring> targets = paths;
    if (targets.empty() && !folder.empty()) targets.push_back(folder);
    std::wstring program = a.program;
    while (!program.empty() && program.front() == L'"') program.erase(program.begin());
    while (!program.empty() && program.back() == L'"') program.pop_back();
    wchar_t expanded[MAX_PATH * 2] = {};
    if (ExpandEnvironmentStringsW(program.c_str(), expanded, (DWORD)std::size(expanded))) program = expanded;
    std::wstring ext = ToLower(program.size() > 4 ? program.substr(program.size() - 4) : L"");
    std::wstring workDir = folder.empty() && !targets.empty() ? PathParent(targets[0]) : folder;

    // find out whether the arguments need one run per item
    bool single = false, any = false;
    ExpandArgs(a.args, workDir, targets.empty() ? L"" : targets[0], targets, &single, &any);
    std::vector<std::wstring> runs;
    if (single && targets.size() > 1) {
        for (size_t k = 0; k < targets.size() && k < 50; ++k) {
            bool s = false, y = false;
            runs.push_back(ExpandArgs(a.args, workDir, targets[k], targets, &s, &y));
        }
    } else {
        bool s = false, y = false;
        std::wstring args = ExpandArgs(a.args, workDir, targets.empty() ? L"" : targets[0], targets, &s, &y);
        if (!any) {   // no placeholders: the selected items go at the end
            for (auto& p : targets) { if (!args.empty()) args += L' '; args += Quote(p); }
        }
        runs.push_back(args);
    }
    for (auto& args : runs) {
        std::wstring file = program, params = args;
        if (ext == L".ps1") {
            file = L"powershell.exe";
            params = L"-NoProfile -ExecutionPolicy Bypass -File " + Quote(program) + (args.empty() ? L"" : L" " + args);
        }
        DWORD e = Launch(owner, file, params, workDir, a.admin);
        if (e == ERROR_CANCELLED) return true;
        if (e != ERROR_SUCCESS) {
            if (error) {
                wchar_t* buf = nullptr;
                FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (LPWSTR)&buf, 0, nullptr);
                *error = buf ? buf : L"Unknown error";
                LocalFree(buf);
                while (!error->empty() && (error->back() == L'\n' || error->back() == L'\r' || error->back() == L' ')) error->pop_back();
            }
            Log(L"Action \"%ls\" couldn't start %ls (%lu)", a.name.c_str(), program.c_str(), e);
            return false;
        }
    }
    return true;
}

static std::wstring FindVsCode() {
    wchar_t buf[MAX_PATH];
    std::vector<std::wstring> tries;
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)) tries.push_back(std::wstring(buf) + L"\\Programs\\Microsoft VS Code\\Code.exe");
    if (GetEnvironmentVariableW(L"ProgramFiles", buf, MAX_PATH)) tries.push_back(std::wstring(buf) + L"\\Microsoft VS Code\\Code.exe");
    for (auto& t : tries) if (GetFileAttributesW(t.c_str()) != INVALID_FILE_ATTRIBUTES) return t;
    return L"code";
}

std::vector<ActionPreset> ActionPresets() {
    return {
        {L"Open in VS Code", FindVsCode(), L"{paths}"},
        {L"Edit in Notepad", L"notepad.exe", L"{path}"},
        {L"Run with PowerShell", L"powershell.exe", L"-NoExit -ExecutionPolicy Bypass -File {path}"},
    };
}
