// Native test for src/doctext.cpp (any OS):  g++ -std=c++17 tests/doctext_test.cpp src/doctext.cpp -o dtt && ./dtt tests/fixtures
#include "../src/doctext.h"
#include <cstdio>
#include <fstream>
#include <sstream>
#include <locale>
#include <clocale>
#include <cstring>

static std::string ReadAll(const std::string& p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
static std::string N(const std::wstring& w) { std::string s; for (wchar_t c : w) { if (c < 0x80) s += (char)c; else { char b[16]; snprintf(b, sizeof b, "\\u%04x", (unsigned)c); s += b; } } return s; }

static int fails = 0;
static void Expect(const std::string& dir, const char* file, const wchar_t* phrase, const char* want) {
    std::wstring wf(file, file + strlen(file));
    std::vector<DocPart> parts;
    std::string why;
    bool ok = ExtractDocText(DocKindOf(wf), ReadAll(dir + "/" + file), parts, &why);
    DocHit hit;
    bool found = ok && FindInParts(parts, phrase, hit);
    std::string got = found ? N(DescribeHit(parts, hit)) : ok ? "(not found)" : "(unreadable: " + why + ")";
    bool pass = got == want;
    if (!pass) ++fails;
    printf("%s %-12s %-28s -> %-22s %s\n", pass ? "ok  " : "FAIL", file, N(phrase).c_str(), got.c_str(), found ? ("\"" + N(hit.snippet) + "\"").c_str() : "");
}

int main(int argc, char** argv) {
    setlocale(LC_ALL, "C.UTF-8");
    std::string d = argc > 1 ? argv[1] : ".";
    Expect(d, "rl.pdf", L"quarterly revenue", "Page 2");
    Expect(d, "rl.pdf", L"introduction", "Page 1");
    Expect(d, "rl.pdf", L"déjà vu", "Page 3");
    Expect(d, "rl.pdf", L"pour schedule", "Page 3");
    Expect(d, "rl-raw.pdf", L"second line", "Page 2");
    Expect(d, "lo.pdf", L"structural steel", "Page 2");
    Expect(d, "lo.pdf", L"drywall allowance", "Page 3");
    Expect(d, "objstm.pdf", L"drywall allowance", "Page 3");
    Expect(d, "lo-pptx.pdf", L"budget overrun", "Page 3");
    Expect(d, "enc.pdf", L"revenue", "(unreadable: password-protected)");
    Expect(d, "t.docx", L"rebar", "Page 2");
    Expect(d, "t.docx", L"drywall", "Page 3");
    Expect(d, "t.docx", L"steel takeoff & rebar", "Page 2");
    Expect(d, "t.xlsx", L"elevator", "Budget, row 14 +1 in 2 sheets");
    Expect(d, "t.xlsx", L"shaft framing", "Budget, row 14");
    Expect(d, "t.pptx", L"milestones", "Slide 2");
    Expect(d, "t.pptx", L"crane permit", "Slide 2");
    Expect(d, "t.pptx", L"body text", "Slides 1, 2, 3");
    Expect(d, "t.odt", L"drywall allowance", "");
    Expect(d, "t.ods", L"shaft framing", "Budget, row 14");
    Expect(d, "t.odp", L"overrun", "Slide 3");
    Expect(d, "t.txt", L"needle", "Line 4");
    Expect(d, "t.txt", L"zebra", "(not found)");
    // real TeX output: ligatures, curly quotes, words hyphenated across lines (tests/make-fixtures.sh makes these)
    Expect(d, "tex-lua.pdf", L"waterproofing", "Page 4");
    Expect(d, "tex-lua.pdf", L"\u201cfirm\u201d bid", "Page 1");
    Expect(d, "tex-xe.pdf", L"efficient, flooring", "Page 1");
    printf("%d failed\n", fails);
    return fails != 0;
}
