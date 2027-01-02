// Strata - "Strata.exe --self-check <folder> <report.txt>": runs the Windows build of the document
// readers, the image converter and the drive lookups on test files, writes a report, and exits with
// 0 (everything as expected) or 1. The release workflow runs it on a real Windows machine.
#include "common.h"
#include "doctext.h"
#include "imagetools.h"
#include "storage.h"
#include "index.h"
#include <wincodec.h>
#include <fstream>
#include <sstream>

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring FromUtf8s(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static bool ReadFileAll(const std::wstring& p, std::string& out) {
    std::ifstream f(p.c_str(), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}
static bool ImageSize(const std::wstring& p, UINT& w, UINT& h, GUID& fmt) {
    IWICImagingFactory* wic = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
              SUCCEEDED(wic->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
              SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&w, &h)) && SUCCEEDED(dec->GetContainerFormat(&fmt));
    if (fr) fr->Release();
    if (dec) dec->Release();
    if (wic) wic->Release();
    return ok;
}

int RunSelfCheck(const std::wstring& dir, const std::wstring& reportPath) {
    DWORD started = GetTickCount();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::ostringstream rep;
    int fails = 0, checks = 0;
    auto line = [&](bool ok, const std::string& what) { ++checks; if (!ok) ++fails; rep << (ok ? "ok    " : "FAIL  ") << what << "\n"; };

    // 1. search inside files: expect.txt lines are  file|phrase|what DescribeHit should say
    std::string spec;
    if (!ReadFileAll(dir + L"\\expect.txt", spec)) line(false, "expect.txt is missing");
    std::istringstream in(spec);
    std::string l;
    while (std::getline(in, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        size_t a = l.find('|'), b = l.find('|', a + 1);
        if (a == std::string::npos || b == std::string::npos) continue;
        std::wstring file = FromUtf8s(l.substr(0, a)), phrase = FromUtf8s(l.substr(a + 1, b - a - 1));
        std::string want = l.substr(b + 1);
        std::string bytes, why, got;
        std::vector<DocPart> parts;
        DWORD t0 = GetTickCount();
        if (!ReadFileAll(dir + L"\\" + file, bytes)) got = "(missing)";
        else if (!ExtractDocText(DocKindOf(file), bytes, parts, &why)) got = "(unreadable: " + why + ")";
        else {
            std::wstring lower = phrase;
            CharLowerBuffW(&lower[0], (DWORD)lower.size());
            DocHit hit;
            got = FindInParts(parts, lower, hit) ? ToUtf8(DescribeHit(parts, hit)) : "(not found)";
            if (got.empty()) got = "(found)";
            rep << "      snippet: " << ToUtf8(hit.snippet) << "\n";
        }
        line(got == want, ToUtf8(file) + "  \"" + ToUtf8(phrase) + "\"  -> " + got + (got == want ? "" : "   (expected " + want + ")") +
                              "  [" + std::to_string(GetTickCount() - t0) + " ms]");
    }

    // 2. images: a 4000x3000 photo whose EXIF says "turn 90°" comes out upright and 1280 px tall for email
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring outDir = std::wstring(tmp) + L"strata-selfcheck-images";
    struct ImgCase { const wchar_t* file; int preset; UINT wantW, wantH; bool wantJpg; };
    const ImgCase cases[] = {
        {L"photo-rotated.jpg", 0, 960, 1280, true},    // email: upright, longest side 1280, JPG
        {L"photo-rotated.jpg", 3, 1500, 2000, true},   // half size, still upright
        {L"graphic.png", 4, 800, 600, true},           // convert to JPG, same size
        {L"graphic.png", 5, 800, 600, false},          // PNG stays PNG
    };
    for (auto& c : cases) {
        ImageJob job;
        job.outDir = outDir;
        if (c.preset == 0) { job.maxSide = 1280; job.format = 1; job.quality = 0.8f; }
        else if (c.preset == 3) job.percent = 50;
        else if (c.preset == 4) job.format = 1;
        else if (c.preset == 5) job.format = 2;
        std::wstring out, err;
        DWORD ti = GetTickCount();
        bool ok = ImageConvertFile(job, dir + L"\\" + c.file, out, err);
        ti = GetTickCount() - ti;
        UINT w = 0, h = 0;
        GUID fmt{};
        bool sized = ok && ImageSize(out, w, h, fmt);
        bool isJpg = IsEqualGUID(fmt, GUID_ContainerFormatJpeg);
        bool pass = sized && w == c.wantW && h == c.wantH && isJpg == c.wantJpg && ti < 15000;   // and not slow
        char buf[256];
        snprintf(buf, sizeof buf, "image %s preset %d -> %ux%u %s (expected %ux%u %s)  [%lu ms]%s%s", ToUtf8(c.file).c_str(), c.preset, w, h,
                 sized ? (isJpg ? "JPG" : "PNG") : "-", c.wantW, c.wantH, c.wantJpg ? "JPG" : "PNG", (unsigned long)ti, err.empty() ? "" : "  ", ToUtf8(err).c_str());
        line(pass, buf);
        if (!out.empty()) DeleteFileW(out.c_str());
    }
    RemoveDirectoryW(outDir.c_str());

    // 3. drives: look every drive up (must not crash or hang); print what Windows says
    std::vector<std::wstring> roots;
    wchar_t drives[512];
    DWORD n = GetLogicalDriveStringsW(512, drives);
    for (wchar_t* p = drives; n && *p; p += wcslen(p) + 1) roots.push_back(p);
    DWORD t0 = GetTickCount();
    auto extras = StorageQuery(roots);
    line(extras.size() == roots.size(), "drive lookup answered for " + std::to_string(extras.size()) + " of " + std::to_string(roots.size()) +
                                            " drives in " + std::to_string(GetTickCount() - t0) + " ms");
    for (auto& x : extras)
        rep << "      " << ToUtf8(x.root) << "  model=" << ToUtf8(x.model) << "  bus=" << ToUtf8(x.bus) << "  ejectable=" << x.ejectable
            << "  health=" << x.health << " " << ToUtf8(x.healthWhy) << "  temp=" << x.tempC << "  worn=" << x.wornPct << "  hours=" << x.powerOnHours << "\n";

    // 4. the whole-PC index keeps up with changes as they happen (the live index, on a test folder)
    {
        std::string ir;
        DWORD ti = GetTickCount();
        int bad = IndexSelfCheck(std::wstring(tmp) + L"strata-selfcheck-index", ir);
        std::istringstream lines(ir);
        std::string one;
        while (std::getline(lines, one)) { ++checks; rep << one << "\n"; }
        fails += bad;
        rep << "      live index check took " << (GetTickCount() - ti) << " ms\n";
    }

    rep << "      self-check took " << (GetTickCount() - started) << " ms\n";
    rep << (fails ? "RESULT FAIL " : "RESULT PASS ") << (checks - fails) << "/" << checks << "\n";
    std::ofstream o(reportPath.c_str(), std::ios::binary);
    o << rep.str();
    CoUninitialize();
    return fails ? 1 : 0;
}
