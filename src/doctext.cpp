// Strata - text out of documents (see doctext.h). Standard C++ only.
#include "doctext.h"
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

// ============================================================ small helpers
static void AppendCp(std::wstring& s, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) return;
    if (sizeof(wchar_t) == 2 && cp >= 0x10000) {
        cp -= 0x10000;
        s += (wchar_t)(0xD800 + (cp >> 10));
        s += (wchar_t)(0xDC00 + (cp & 0x3FF));
    } else {
        s += (wchar_t)cp;
    }
}

static std::wstring FromUtf8(const char* p, size_t n) {
    std::wstring out;
    out.reserve(n);
    const unsigned char* s = (const unsigned char*)p;
    for (size_t i = 0; i < n;) {
        uint32_t c = s[i];
        int extra = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (extra < 0 || i + extra >= n) { AppendCp(out, 0xFFFD); ++i; continue; }
        if (extra) c &= (0x3F >> extra);
        bool ok = true;
        for (int k = 1; k <= extra; ++k) {
            if (i + k >= n || (s[i + k] & 0xC0) != 0x80) { ok = false; break; }
            c = (c << 6) | (s[i + k] & 0x3F);
        }
        if (!ok) { ++i; continue; }
        AppendCp(out, c);
        i += extra + 1;
    }
    return out;
}

static std::wstring LowerW(const std::wstring& s) {
    std::wstring r(s);
    for (auto& c : r) c = (wchar_t)towlower(c);
    return r;
}

static std::wstring ExtOfName(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    size_t sl = name.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (sl != std::wstring::npos && dot < sl)) return L"";
    return LowerW(name.substr(dot + 1));
}

DocKind DocKindOf(const std::wstring& fileName) {
    std::wstring e = ExtOfName(fileName);
    if (e.empty()) return DocKind::None;
    if (e == L"pdf") return DocKind::Pdf;
    if (e == L"docx" || e == L"docm" || e == L"dotx") return DocKind::Docx;
    if (e == L"pptx" || e == L"pptm" || e == L"ppsx") return DocKind::Pptx;
    if (e == L"xlsx" || e == L"xlsm") return DocKind::Xlsx;
    if (e == L"odt" || e == L"ods" || e == L"odp") return DocKind::Odf;
    static const std::set<std::wstring> text = {
        L"txt", L"md", L"markdown", L"csv", L"tsv", L"log", L"json", L"jsonc", L"xml", L"html", L"htm", L"css", L"ini", L"cfg",
        L"conf", L"yml", L"yaml", L"toml", L"rtf", L"tex", L"srt", L"vtt", L"sql", L"c", L"h", L"cpp", L"hpp", L"cc", L"cs",
        L"java", L"js", L"jsx", L"ts", L"tsx", L"py", L"rb", L"go", L"rs", L"php", L"swift", L"kt", L"lua", L"sh", L"ps1",
        L"bat", L"cmd", L"vb", L"r", L"m", L"gradle", L"cmake", L"properties", L"env", L"gitignore", L"eml", L"nfo"};
    if (text.count(e)) return DocKind::Text;
    return DocKind::None;
}

// ============================================================ inflate (RFC 1950/1951)
namespace {
struct Inf {
    const uint8_t* in;
    size_t len, pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    std::string* out;
    bool eof = false;
    int Bits(int need) {
        uint32_t val = bitbuf;
        while (bitcnt < need) {
            if (pos >= len) { eof = true; return 0; }
            val |= (uint32_t)in[pos++] << bitcnt;
            bitcnt += 8;
        }
        bitbuf = val >> need;
        bitcnt -= need;
        return (int)(val & ((1u << need) - 1));
    }
};
struct Huff {
    short count[16];
    short symbol[320];
};
}  // namespace

static int HuffDecode(Inf& s, const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; ++len) {
        code |= s.Bits(1);
        if (s.eof) return -1;
        int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int HuffBuild(Huff& h, const short* length, int n) {
    for (int len = 0; len < 16; ++len) h.count[len] = 0;
    for (int sym = 0; sym < n; ++sym) h.count[length[sym]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; ++len) offs[len + 1] = offs[len] + h.count[len];
    for (int sym = 0; sym < n; ++sym)
        if (length[sym] != 0) h.symbol[offs[length[sym]]++] = (short)sym;
    return left;
}

static bool InfCodes(Inf& s, const Huff& lencode, const Huff& distcode) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                    4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    std::string& out = *s.out;
    for (;;) {
        int sym = HuffDecode(s, lencode);
        if (sym < 0) return false;
        if (sym < 256) { out += (char)sym; continue; }
        if (sym == 256) return true;
        sym -= 257;
        if (sym >= 29) return false;
        int len = lbase[sym] + s.Bits(lext[sym]);
        int dsym = HuffDecode(s, distcode);
        if (dsym < 0 || dsym >= 30) return false;
        size_t dist = (size_t)dbase[dsym] + s.Bits(dext[dsym]);
        if (s.eof || dist > out.size()) return false;
        size_t from = out.size() - dist;
        for (int i = 0; i < len; ++i) out += out[from + i];
        if (out.size() > (size_t)1 << 30) return false;   // a bomb
    }
}

static bool InflateImpl(const uint8_t* data, size_t len, std::string& out, bool zlib);
bool Inflate(const uint8_t* data, size_t len, std::string& out) {
    bool hdr = len >= 2 && (data[0] & 0x0F) == 8 && ((data[0] << 8) | data[1]) % 31 == 0;
    return InflateImpl(data, len, out, hdr);
}
static bool InflateRaw(const uint8_t* data, size_t len, std::string& out) { return InflateImpl(data, len, out, false); }

static bool InflateImpl(const uint8_t* data, size_t len, std::string& out, bool zlib) {
    Inf s{data, len, 0, 0, 0, &out};
    if (zlib) s.pos = 2;
    bool any = false;
    for (;;) {
        int last = s.Bits(1);
        int type = s.Bits(2);
        if (s.eof) return any;
        if (type == 0) {
            s.bitbuf = 0;
            s.bitcnt = 0;
            if (s.pos + 4 > len) return any;
            unsigned n = data[s.pos] | (data[s.pos + 1] << 8);
            s.pos += 4;
            if (s.pos + n > len) { out.append((const char*)data + s.pos, len - s.pos); return true; }
            out.append((const char*)data + s.pos, n);
            s.pos += n;
        } else if (type == 1) {
            static Huff lencode, distcode;
            static bool built = false;
            if (!built) {
                short lengths[288];
                int sym = 0;
                for (; sym < 144; ++sym) lengths[sym] = 8;
                for (; sym < 256; ++sym) lengths[sym] = 9;
                for (; sym < 280; ++sym) lengths[sym] = 7;
                for (; sym < 288; ++sym) lengths[sym] = 8;
                HuffBuild(lencode, lengths, 288);
                for (sym = 0; sym < 30; ++sym) lengths[sym] = 5;
                HuffBuild(distcode, lengths, 30);
                built = true;
            }
            if (!InfCodes(s, lencode, distcode)) return any || !out.empty();
        } else if (type == 2) {
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int nlen = s.Bits(5) + 257, ndist = s.Bits(5) + 1, ncode = s.Bits(4) + 4;
            if (s.eof || nlen > 286 || ndist > 30) return any || !out.empty();
            short lengths[320] = {};
            for (int i = 0; i < ncode; ++i) lengths[order[i]] = (short)s.Bits(3);
            Huff lencode{}, distcode{};
            if (HuffBuild(lencode, lengths, 19) != 0) return any || !out.empty();
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = HuffDecode(s, lencode);
                if (sym < 0) return any || !out.empty();
                if (sym < 16) { lengths[idx++] = (short)sym; continue; }
                short l = 0;
                int rep;
                if (sym == 16) {
                    if (idx == 0) return any || !out.empty();
                    l = lengths[idx - 1];
                    rep = 3 + s.Bits(2);
                } else if (sym == 17) rep = 3 + s.Bits(3);
                else rep = 11 + s.Bits(7);
                if (idx + rep > nlen + ndist) return any || !out.empty();
                while (rep--) lengths[idx++] = l;
            }
            int err = HuffBuild(lencode, lengths, nlen);
            if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return any || !out.empty();
            err = HuffBuild(distcode, lengths + nlen, ndist);
            if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) return any || !out.empty();
            if (!InfCodes(s, lencode, distcode)) return any || !out.empty();
        } else {
            return any || !out.empty();
        }
        any = true;
        if (last) return true;
    }
}

// ============================================================ zip
namespace {
struct ZipEntry {
    std::string name;
    uint16_t method = 0;
    uint32_t csize = 0, usize = 0, local = 0;
};
}  // namespace

static uint16_t Rd16(const std::string& b, size_t o) { return o + 2 <= b.size() ? (uint16_t)((uint8_t)b[o] | ((uint8_t)b[o + 1] << 8)) : 0; }
static uint32_t Rd32(const std::string& b, size_t o) { return o + 4 <= b.size() ? (uint32_t)Rd16(b, o) | ((uint32_t)Rd16(b, o + 2) << 16) : 0; }

static std::vector<ZipEntry> ZipList(const std::string& b) {
    std::vector<ZipEntry> v;
    if (b.size() < 22) return v;
    size_t stop = b.size() > 65557 ? b.size() - 65557 : 0;
    size_t eocd = std::string::npos;
    for (size_t i = b.size() - 22 + 1; i-- > stop;)
        if (Rd32(b, i) == 0x06054b50) { eocd = i; break; }
    if (eocd == std::string::npos) return v;
    unsigned count = Rd16(b, eocd + 10);
    size_t p = Rd32(b, eocd + 16);
    for (unsigned i = 0; i < count && p + 46 <= b.size(); ++i) {
        if (Rd32(b, p) != 0x02014b50) break;
        ZipEntry e;
        e.method = Rd16(b, p + 10);
        e.csize = Rd32(b, p + 20);
        e.usize = Rd32(b, p + 24);
        unsigned nl = Rd16(b, p + 28), xl = Rd16(b, p + 30), cl = Rd16(b, p + 32);
        e.local = Rd32(b, p + 42);
        if (p + 46 + nl > b.size()) break;
        e.name = b.substr(p + 46, nl);
        v.push_back(std::move(e));
        p += 46 + nl + xl + cl;
    }
    return v;
}

static bool ZipRead(const std::string& b, const ZipEntry& e, std::string& out) {
    size_t p = e.local;
    if (Rd32(b, p) != 0x04034b50) return false;
    size_t data = p + 30 + Rd16(b, p + 26) + Rd16(b, p + 28);
    if (data > b.size()) return false;
    size_t n = std::min<size_t>(e.csize, b.size() - data);
    if (e.method == 0) { out.assign(b, data, n); return true; }
    if (e.method == 8) {
        std::string tmp;
        tmp.reserve(e.usize);
        bool ok = InflateRaw((const uint8_t*)b.data() + data, n, tmp);
        out.swap(tmp);
        return ok;
    }
    return false;
}

static const ZipEntry* ZipFind(const std::vector<ZipEntry>& v, const char* name) {
    for (auto& e : v) if (e.name == name) return &e;
    return nullptr;
}

// ============================================================ XML (just enough: tags, attributes, text, entities)
static std::wstring XmlText(const char* p, size_t n) {
    // decode entities in character data
    std::string s;
    s.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (p[i] != '&') { s += p[i]; continue; }
        size_t semi = i + 1;
        while (semi < n && semi - i < 12 && p[semi] != ';') ++semi;
        if (semi >= n || p[semi] != ';') { s += '&'; continue; }
        std::string ent(p + i + 1, semi - i - 1);
        uint32_t cp = 0;
        if (ent == "amp") cp = '&';
        else if (ent == "lt") cp = '<';
        else if (ent == "gt") cp = '>';
        else if (ent == "quot") cp = '"';
        else if (ent == "apos") cp = '\'';
        else if (ent.size() > 1 && ent[0] == '#') cp = (uint32_t)strtoul(ent.c_str() + (ent[1] == 'x' ? 2 : 1), nullptr, ent[1] == 'x' ? 16 : 10);
        if (cp) {
            // back to UTF-8 so the whole run decodes in one go
            if (cp < 0x80) s += (char)cp;
            else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
            else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
            else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
        }
        i = semi;
    }
    return FromUtf8(s.data(), s.size());
}

namespace {
struct XmlTag {
    std::string name;     // without namespace prefix handling: as written ("w:t")
    bool close = false;   // </x>
    bool empty = false;   // <x/>
    const char* attrs = nullptr;
    size_t attrsLen = 0;
};
}  // namespace

static std::string XmlAttr(const XmlTag& t, const char* key) {
    std::string a(t.attrs, t.attrsLen);
    size_t k = 0, kl = strlen(key);
    while ((k = a.find(key, k)) != std::string::npos) {
        bool startOk = k == 0 || a[k - 1] == ' ' || a[k - 1] == '\t' || a[k - 1] == '\n' || a[k - 1] == '\r';
        size_t eq = k + kl;
        while (eq < a.size() && a[eq] == ' ') ++eq;
        if (startOk && eq < a.size() && a[eq] == '=') {
            size_t q = eq + 1;
            while (q < a.size() && a[q] == ' ') ++q;
            if (q < a.size() && (a[q] == '"' || a[q] == '\'')) {
                size_t e = a.find(a[q], q + 1);
                if (e != std::string::npos) return a.substr(q + 1, e - q - 1);
            }
        }
        k += kl;
    }
    return "";
}

// Walks the document: onText(chars) for character data, onTag(tag) for each tag.
static void XmlWalk(const std::string& x, const std::function<void(const XmlTag&)>& onTag,
                    const std::function<void(const char*, size_t)>& onText) {
    size_t i = 0, n = x.size();
    while (i < n) {
        size_t lt = x.find('<', i);
        if (lt == std::string::npos) lt = n;
        if (lt > i && onText) onText(x.data() + i, lt - i);
        if (lt >= n) break;
        if (x.compare(lt, 4, "<!--") == 0) { size_t e = x.find("-->", lt); i = e == std::string::npos ? n : e + 3; continue; }
        if (x.compare(lt, 9, "<![CDATA[") == 0) {
            size_t e = x.find("]]>", lt);
            if (e == std::string::npos) e = n;
            if (onText) {
                // CDATA is literal: escape & so XmlText leaves it alone
                std::string raw = x.substr(lt + 9, e - lt - 9), esc;
                for (char c : raw) { if (c == '&') esc += "&amp;"; else esc += c; }
                onText(esc.data(), esc.size());
            }
            i = e + 3;
            continue;
        }
        if (lt + 1 < n && (x[lt + 1] == '?' || x[lt + 1] == '!')) { size_t e = x.find('>', lt); i = e == std::string::npos ? n : e + 1; continue; }
        size_t gt = lt + 1;
        char quote = 0;
        while (gt < n && (quote || x[gt] != '>')) {
            if (quote) { if (x[gt] == quote) quote = 0; }
            else if (x[gt] == '"' || x[gt] == '\'') quote = x[gt];
            ++gt;
        }
        if (gt >= n) break;
        XmlTag t;
        size_t p = lt + 1;
        if (x[p] == '/') { t.close = true; ++p; }
        size_t ns = p;
        while (p < gt && x[p] != ' ' && x[p] != '\t' && x[p] != '\n' && x[p] != '\r' && x[p] != '/') ++p;
        t.name = x.substr(ns, p - ns);
        size_t end = gt;
        if (end > p && x[end - 1] == '/') { t.empty = true; --end; }
        t.attrs = x.data() + p;
        t.attrsLen = end - p;
        if (onTag) onTag(t);
        i = gt + 1;
    }
}

static std::string LocalName(const std::string& n) {
    size_t c = n.find(':');
    return c == std::string::npos ? n : n.substr(c + 1);
}

// ============================================================ Office Open XML / OpenDocument
static bool ExtractDocx(const std::string& b, std::vector<DocPart>& parts) {
    auto z = ZipList(b);
    const ZipEntry* e = ZipFind(z, "word/document.xml");
    std::string xml;
    if (!e || !ZipRead(b, *e, xml)) return false;
    int page = 1;
    bool sawBreak = false;
    DocPart cur;
    cur.number = 1;
    bool inText = false;
    // Word marks where pages broke when it last laid the document out; hard breaks only if it didn't
    bool rendered = xml.find("lastRenderedPageBreak") != std::string::npos;
    auto flush = [&] {
        if (!cur.text.empty()) parts.push_back(cur);
        cur.text.clear();
    };
    XmlWalk(xml, [&](const XmlTag& t) {
        std::string ln = LocalName(t.name);
        if (ln == "t" || ln == "delText") inText = !t.close && !t.empty;
        else if (ln == "p" && t.close) cur.text += L'\n';
        else if ((ln == "tab" || ln == "cr") && !t.close) cur.text += L' ';
        else if ((!rendered && ln == "br" && XmlAttr(t, "w:type") == "page") || (rendered && ln == "lastRenderedPageBreak")) {
            flush();
            cur.number = ++page;
            sawBreak = true;
        }
    }, [&](const char* p, size_t n) { if (inText) cur.text += XmlText(p, n); });
    flush();
    // headers/footers/footnotes count as the document too
    for (auto& ze : z) {
        if (ze.name.rfind("word/header", 0) == 0 || ze.name.rfind("word/footer", 0) == 0 || ze.name == "word/footnotes.xml" || ze.name == "word/endnotes.xml") {
            std::string x2;
            if (!ZipRead(b, ze, x2)) continue;
            DocPart extra;
            bool in2 = false;
            XmlWalk(x2, [&](const XmlTag& t) {
                std::string ln = LocalName(t.name);
                if (ln == "t") in2 = !t.close && !t.empty;
                else if (ln == "p" && t.close) extra.text += L'\n';
            }, [&](const char* p, size_t n) { if (in2) extra.text += XmlText(p, n); });
            if (!extra.text.empty()) parts.push_back(extra);
        }
    }
    for (auto& p : parts) if (p.number > 0) p.kind = sawBreak ? DocPartKind::Page : DocPartKind::Whole;
    if (!sawBreak) for (auto& p : parts) p.number = 0;
    return true;
}

static bool ExtractPptx(const std::string& b, std::vector<DocPart>& parts) {
    auto z = ZipList(b);
    std::vector<std::pair<int, const ZipEntry*>> slides;
    for (auto& e : z) {
        const char* pre = "ppt/slides/slide";
        if (e.name.rfind(pre, 0) == 0 && e.name.size() > 4 && e.name.compare(e.name.size() - 4, 4, ".xml") == 0) {
            int n = atoi(e.name.c_str() + strlen(pre));
            if (n > 0) slides.push_back({n, &e});
        }
    }
    if (slides.empty()) return !z.empty();
    std::sort(slides.begin(), slides.end(), [](auto& a, auto& c) { return a.first < c.first; });
    // speaker notes: each slide's relationships name its notes page
    std::map<int, std::wstring> notes;
    for (auto& [n, se] : slides) {
        (void)se;
        std::string rels;
        const ZipEntry* re = ZipFind(z, ("ppt/slides/_rels/slide" + std::to_string(n) + ".xml.rels").c_str());
        if (!re || !ZipRead(b, *re, rels)) continue;
        std::string target;
        XmlWalk(rels, [&](const XmlTag& t) {
            if (LocalName(t.name) == "Relationship" && XmlAttr(t, "Type").find("/notesSlide") != std::string::npos) target = XmlAttr(t, "Target");
        }, nullptr);
        size_t sl = target.find_last_of('/');
        if (target.empty()) continue;
        const ZipEntry* ne = ZipFind(z, ("ppt/notesSlides/" + target.substr(sl == std::string::npos ? 0 : sl + 1)).c_str());
        {
            std::string x;
            if (!ne || !ZipRead(b, *ne, x)) continue;
            bool in = false;
            std::wstring& note = notes[n];
            XmlWalk(x, [&](const XmlTag& t) {
                std::string ln = LocalName(t.name);
                if (ln == "t") in = !t.close && !t.empty;
                else if (ln == "p" && t.close) note += L'\n';
            }, [&](const char* p, size_t len) { if (in) note += XmlText(p, len); });
        }
    }
    for (auto& [n, e] : slides) {
        std::string x;
        if (!ZipRead(b, *e, x)) continue;
        DocPart part;
        part.kind = DocPartKind::Slide;
        part.number = n;
        bool in = false;
        XmlWalk(x, [&](const XmlTag& t) {
            std::string ln = LocalName(t.name);
            if (ln == "t") in = !t.close && !t.empty;
            else if (ln == "p" && t.close) part.text += L'\n';
            else if (ln == "br") part.text += L' ';
        }, [&](const char* p, size_t len) { if (in) part.text += XmlText(p, len); });
        auto nt = notes.find(n);
        if (nt != notes.end()) part.text += L"\n" + nt->second;
        parts.push_back(std::move(part));
    }
    return true;
}

static bool ExtractXlsx(const std::string& b, std::vector<DocPart>& parts) {
    auto z = ZipList(b);
    std::vector<std::wstring> shared;
    if (const ZipEntry* e = ZipFind(z, "xl/sharedStrings.xml")) {
        std::string x;
        if (ZipRead(b, *e, x)) {
            bool inT = false, inRph = false;
            std::wstring cur;
            XmlWalk(x, [&](const XmlTag& t) {
                std::string ln = LocalName(t.name);
                if (ln == "si") { if (t.close) { shared.push_back(cur); cur.clear(); } else if (t.empty) shared.push_back(L""); }
                else if (ln == "rPh") inRph = !t.close && !t.empty;   // phonetic hints: not the text
                else if (ln == "t") inT = !t.close && !t.empty;
            }, [&](const char* p, size_t n) { if (inT && !inRph) cur += XmlText(p, n); });
        }
    }
    // sheet names, in workbook order, and where each one lives
    std::map<std::string, std::string> relTarget;
    if (const ZipEntry* e = ZipFind(z, "xl/_rels/workbook.xml.rels")) {
        std::string x;
        if (ZipRead(b, *e, x))
            XmlWalk(x, [&](const XmlTag& t) {
                if (LocalName(t.name) == "Relationship" && !t.close) relTarget[XmlAttr(t, "Id")] = XmlAttr(t, "Target");
            }, nullptr);
    }
    std::vector<std::pair<std::wstring, std::string>> sheets;
    if (const ZipEntry* e = ZipFind(z, "xl/workbook.xml")) {
        std::string x;
        if (ZipRead(b, *e, x))
            XmlWalk(x, [&](const XmlTag& t) {
                if (LocalName(t.name) != "sheet" || t.close) return;
                std::string nm = XmlAttr(t, "name"), rid = XmlAttr(t, "r:id");
                std::string target = relTarget.count(rid) ? relTarget[rid] : "";
                if (target.empty()) return;
                if (target[0] == '/') target = target.substr(1);
                else target = "xl/" + target;
                sheets.push_back({XmlText(nm.data(), nm.size()), target});
            }, nullptr);
    }
    if (sheets.empty())
        for (auto& e : z)
            if (e.name.rfind("xl/worksheets/sheet", 0) == 0)
                sheets.push_back({L"Sheet" + std::to_wstring(sheets.size() + 1), e.name});
    size_t budget = 40u << 20;   // at most ~40M characters from one workbook
    for (auto& [name, path] : sheets) {
        const ZipEntry* e = ZipFind(z, path.c_str());
        std::string x;
        if (!e || !ZipRead(b, *e, x)) continue;
        DocPart row;
        row.kind = DocPartKind::Row;
        row.label = name;
        std::string cellType;
        bool inV = false, inIsT = false, inIs = false;
        std::wstring val;
        XmlWalk(x, [&](const XmlTag& t) {
            std::string ln = LocalName(t.name);
            if (ln == "row") {
                if (!t.close) { row.text.clear(); row.number = atoi(XmlAttr(t, "r").c_str()); if (row.number <= 0) row.number = (int)parts.size() + 1; }
                if (t.close || t.empty) {
                    if (!row.text.empty() && budget > row.text.size()) { budget -= row.text.size(); parts.push_back(row); }
                    row.text.clear();
                }
            } else if (ln == "c") {
                if (!t.close) { cellType = XmlAttr(t, "t"); val.clear(); }
                if (t.close || t.empty) {
                    std::wstring cell = val;
                    if (cellType == "s") {
                        size_t idx = (size_t)wcstoul(val.c_str(), nullptr, 10);
                        cell = idx < shared.size() ? shared[idx] : L"";
                    }
                    if (!cell.empty()) { if (!row.text.empty()) row.text += L"  "; row.text += cell; }
                    val.clear();
                }
            } else if (ln == "v") inV = !t.close && !t.empty;
            else if (ln == "is") inIs = !t.close && !t.empty;
            else if (ln == "t" && inIs) inIsT = !t.close && !t.empty;
        }, [&](const char* p, size_t n) { if (inV || inIsT) val += XmlText(p, n); });
    }
    return !z.empty();
}

static bool ExtractOdf(const std::string& b, std::vector<DocPart>& parts) {
    auto z = ZipList(b);
    const ZipEntry* e = ZipFind(z, "content.xml");
    std::string x;
    if (!e || !ZipRead(b, *e, x)) return false;
    // text:p / text:h paragraphs; draw:page = a slide, table:table-row = a row (ods)
    DocPart cur;
    int slide = 0, row = 0;
    std::wstring sheet;
    bool isPres = false, isSheet = false;
    int depthText = 0;
    XmlWalk(x, [&](const XmlTag& t) {
        std::string ln = t.name;
        if (ln == "office:presentation") isPres = true;
        if (ln == "office:spreadsheet") isSheet = true;
        if (ln == "draw:page" && !t.close) {
            if (!cur.text.empty()) parts.push_back(cur);
            cur = DocPart();
            cur.kind = DocPartKind::Slide;
            cur.number = ++slide;
        } else if (ln == "table:table" && !t.close && isSheet) {
            std::string nm = XmlAttr(t, "table:name");
            sheet = XmlText(nm.data(), nm.size());
            row = 0;
        } else if (ln == "table:table-row" && isSheet) {
            if (!t.close) {
                int rep = atoi(XmlAttr(t, "table:number-rows-repeated").c_str());
                cur = DocPart();
                cur.kind = DocPartKind::Row;
                cur.label = sheet;
                cur.number = ++row;
                if (rep > 1) row += rep - 1;
            }
            if (t.close || t.empty) { if (!cur.text.empty()) parts.push_back(cur); cur = DocPart(); }
        } else if (ln == "text:p" || ln == "text:h") {
            if (!t.close && !t.empty) ++depthText;
            if (t.close) { --depthText; cur.text += isSheet ? L"  " : L"\n"; }
        } else if ((ln == "text:s" || ln == "text:tab" || ln == "text:line-break") && !t.close) {
            cur.text += L' ';
        }
    }, [&](const char* p, size_t n) { if (depthText > 0) cur.text += XmlText(p, n); });
    if (!cur.text.empty()) parts.push_back(cur);
    (void)isPres;
    return true;
}

// ============================================================ plain text
static bool ExtractText(const std::string& b, std::vector<DocPart>& parts) {
    std::wstring all;
    const unsigned char* s = (const unsigned char*)b.data();
    size_t n = b.size();
    if (n >= 2 && ((s[0] == 0xFF && s[1] == 0xFE) || (s[0] == 0xFE && s[1] == 0xFF))) {
        bool le = s[0] == 0xFF;
        for (size_t i = 2; i + 1 < n; i += 2) {
            uint32_t u = le ? (s[i] | (s[i + 1] << 8)) : ((s[i] << 8) | s[i + 1]);
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < n) {
                uint32_t lo = le ? (s[i + 2] | (s[i + 3] << 8)) : ((s[i + 2] << 8) | s[i + 3]);
                if (lo >= 0xDC00 && lo < 0xE000) { AppendCp(all, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00)); i += 2; continue; }
            }
            AppendCp(all, u);
        }
    } else {
        size_t start = n >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF ? 3 : 0;
        // binary files with a text extension: give up at the first run of NULs
        size_t probe = std::min<size_t>(n, 8192);
        for (size_t i = start; i < probe; ++i) if (s[i] == 0) return false;
        all = FromUtf8(b.data() + start, n - start);
    }
    int line = 1;
    size_t p = 0;
    while (p <= all.size()) {
        size_t e = all.find(L'\n', p);
        if (e == std::wstring::npos) e = all.size();
        if (e > p) {
            DocPart part;
            part.kind = DocPartKind::Line;
            part.number = line;
            part.text = all.substr(p, e - p);
            if (!part.text.empty() && part.text.back() == L'\r') part.text.pop_back();
            if (!part.text.empty()) parts.push_back(std::move(part));
        }
        ++line;
        p = e + 1;
    }
    return true;
}

// ============================================================ PDF
namespace pdf {

struct Val;
using Arr = std::vector<Val>;
using Dict = std::vector<std::pair<std::string, Val>>;

struct Val {
    enum T : uint8_t { Null, Bool, Num, Str, Name, Array, Dictionary, Ref, Op } t = Null;
    double n = 0;
    int ref = 0;
    std::string s;                  // string bytes, name (without '/'), operator keyword
    std::shared_ptr<Arr> a;
    std::shared_ptr<Dict> d;
    const Val* Get(const char* key) const {
        if (t != Dictionary || !d) return nullptr;
        for (auto& kv : *d) if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

static bool IsWs(unsigned char c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }
static bool IsDelim(unsigned char c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }

struct Lexer {
    const char* b;
    size_t n, p;
    bool refs;   // recognize "N G R"
    void SkipWs() {
        while (p < n) {
            unsigned char c = (unsigned char)b[p];
            if (IsWs(c)) { ++p; continue; }
            if (c == '%') { while (p < n && b[p] != '\n' && b[p] != '\r') ++p; continue; }
            break;
        }
    }
    bool ReadInt(long& v) {
        size_t q = p;
        if (q < n && (b[q] == '+' || b[q] == '-')) ++q;
        size_t d = q;
        while (q < n && b[q] >= '0' && b[q] <= '9') ++q;
        if (q == d || (q < n && (b[q] == '.' || (!IsWs((unsigned char)b[q]) && !IsDelim((unsigned char)b[q]))))) return false;
        v = strtol(std::string(b + p, q - p).c_str(), nullptr, 10);
        p = q;
        return true;
    }
    Val Parse(int depth = 0) {
        Val v;
        SkipWs();
        if (p >= n || depth > 64) return v;
        unsigned char c = (unsigned char)b[p];
        if (c == '/') {
            ++p;
            v.t = Val::Name;
            while (p < n && !IsWs((unsigned char)b[p]) && !IsDelim((unsigned char)b[p])) {
                if (b[p] == '#' && p + 2 < n && isxdigit((unsigned char)b[p + 1]) && isxdigit((unsigned char)b[p + 2])) {
                    v.s += (char)strtol(std::string(b + p + 1, 2).c_str(), nullptr, 16);
                    p += 3;
                } else v.s += b[p++];
            }
            return v;
        }
        if (c == '(') {
            ++p;
            v.t = Val::Str;
            int nest = 1;
            while (p < n) {
                char ch = b[p++];
                if (ch == '\\' && p < n) {
                    char e = b[p++];
                    switch (e) {
                        case 'n': v.s += '\n'; break;
                        case 'r': v.s += '\r'; break;
                        case 't': v.s += '\t'; break;
                        case 'b': v.s += '\b'; break;
                        case 'f': v.s += '\f'; break;
                        case '\r': if (p < n && b[p] == '\n') ++p; break;
                        case '\n': break;
                        default:
                            if (e >= '0' && e <= '7') {
                                int o = e - '0';
                                for (int k = 0; k < 2 && p < n && b[p] >= '0' && b[p] <= '7'; ++k) o = o * 8 + (b[p++] - '0');
                                v.s += (char)o;
                            } else v.s += e;
                    }
                    continue;
                }
                if (ch == '(') ++nest;
                else if (ch == ')' && --nest == 0) break;
                v.s += ch;
            }
            return v;
        }
        if (c == '<' && p + 1 < n && b[p + 1] == '<') {
            p += 2;
            v.t = Val::Dictionary;
            v.d = std::make_shared<Dict>();
            for (;;) {
                SkipWs();
                if (p >= n) break;
                if (b[p] == '>' && p + 1 < n && b[p + 1] == '>') { p += 2; break; }
                if (b[p] != '/') {   // damaged: skip a token
                    Val junk = Parse(depth + 1);
                    if (junk.t == Val::Null && p < n) ++p;
                    continue;
                }
                Val key = Parse(depth + 1);
                Val val = Parse(depth + 1);
                v.d->push_back({key.s, std::move(val)});
            }
            return v;
        }
        if (c == '<') {
            ++p;
            v.t = Val::Str;
            int hi = -1;
            while (p < n && b[p] != '>') {
                int h = isxdigit((unsigned char)b[p]) ? (isdigit((unsigned char)b[p]) ? b[p] - '0' : (tolower(b[p]) - 'a' + 10)) : -1;
                ++p;
                if (h < 0) continue;
                if (hi < 0) hi = h;
                else { v.s += (char)(hi * 16 + h); hi = -1; }
            }
            if (hi >= 0) v.s += (char)(hi * 16);
            if (p < n) ++p;
            return v;
        }
        if (c == '[') {
            ++p;
            v.t = Val::Array;
            v.a = std::make_shared<Arr>();
            for (;;) {
                SkipWs();
                if (p >= n) break;
                if (b[p] == ']') { ++p; break; }
                size_t before = p;
                v.a->push_back(Parse(depth + 1));
                if (p == before) ++p;
            }
            return v;
        }
        if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
            size_t start = p;
            long i1;
            if (refs && ReadInt(i1)) {
                size_t save = p;
                SkipWs();
                long g;
                if (p < n && b[p] >= '0' && b[p] <= '9' && ReadInt(g)) {
                    SkipWs();
                    if (p < n && b[p] == 'R' && (p + 1 >= n || IsWs((unsigned char)b[p + 1]) || IsDelim((unsigned char)b[p + 1]))) {
                        ++p;
                        v.t = Val::Ref;
                        v.ref = (int)i1;
                        return v;
                    }
                }
                p = save;
                v.t = Val::Num;
                v.n = (double)i1;
                return v;
            }
            p = start;
            if (b[p] == '+' || b[p] == '-') ++p;
            while (p < n && ((b[p] >= '0' && b[p] <= '9') || b[p] == '.')) ++p;
            v.t = Val::Num;
            v.n = atof(std::string(b + start, p - start).c_str());
            return v;
        }
        if (c == ')' || c == '>' || c == ']' || c == '{' || c == '}') { ++p; return v; }
        // keyword / operator
        size_t start = p;
        while (p < n && !IsWs((unsigned char)b[p]) && !IsDelim((unsigned char)b[p])) ++p;
        v.s.assign(b + start, p - start);
        if (v.s == "true" || v.s == "false") { v.t = Val::Bool; v.n = v.s == "true"; }
        else if (v.s == "null") v.t = Val::Null;
        else v.t = Val::Op;
        return v;
    }
};

struct Obj {
    Val v;
    bool stream = false;
    size_t off = 0, len = 0;   // stream data in the file
};

struct Doc {
    const std::string& f;
    std::unordered_map<int, Obj> objs;
    std::map<std::string, std::string> decodedCache;
    explicit Doc(const std::string& file) : f(file) {}

    const Val* Resolve(const Val* v, int hops = 0) const {
        while (v && v->t == Val::Ref && hops++ < 16) {
            auto it = objs.find(v->ref);
            if (it == objs.end()) return nullptr;
            v = &it->second.v;
        }
        return v;
    }
    const Obj* ObjOf(const Val* v) const {
        if (!v || v->t != Val::Ref) return nullptr;
        auto it = objs.find(v->ref);
        return it == objs.end() ? nullptr : &it->second;
    }
    double Num(const Val* v) const { v = Resolve(v); return v && v->t == Val::Num ? v->n : 0; }
};

static void ScanObjects(Doc& d) {
    const std::string& f = d.f;
    size_t pos = 0;
    while (pos < f.size()) {
        size_t o = f.find("obj", pos);
        if (o == std::string::npos) break;
        pos = o + 3;
        if (o + 3 < f.size() && !IsWs((unsigned char)f[o + 3]) && !IsDelim((unsigned char)f[o + 3])) continue;
        // back: spaces, generation digits, spaces, number digits
        size_t q = o;
        auto back = [&](bool digits) {
            size_t st = q;
            while (q > 0 && (digits ? (f[q - 1] >= '0' && f[q - 1] <= '9') : IsWs((unsigned char)f[q - 1]))) --q;
            return q < st;
        };
        if (!back(false) || !back(true) || !back(false) || !back(true)) continue;
        if (q > 0 && !IsWs((unsigned char)f[q - 1]) && !IsDelim((unsigned char)f[q - 1])) continue;
        int num = atoi(f.c_str() + q);
        Lexer lx{f.data(), f.size(), o + 3, true};
        Obj ob;
        ob.v = lx.Parse();
        lx.SkipWs();
        if (ob.v.t == Val::Dictionary && f.compare(lx.p, 6, "stream") == 0) {
            size_t s = lx.p + 6;
            if (s < f.size() && f[s] == '\r') ++s;
            if (s < f.size() && f[s] == '\n') ++s;
            size_t len = 0;
            const Val* L = ob.v.Get("Length");
            bool good = false;
            if (L && L->t == Val::Num && L->n >= 0 && s + (size_t)L->n <= f.size()) {
                len = (size_t)L->n;
                size_t e = s + len;
                while (e < f.size() && IsWs((unsigned char)f[e])) ++e;
                good = f.compare(e, 9, "endstream") == 0;
            }
            if (!good) {
                size_t e = f.find("endstream", s);
                if (e == std::string::npos) e = f.size();
                len = e - s;
                if (len && f[s + len - 1] == '\n') --len;
                if (len && f[s + len - 1] == '\r') --len;
            }
            ob.stream = true;
            ob.off = s;
            ob.len = len;
            pos = s + len;
        } else {
            pos = std::max(pos, lx.p);
        }
        d.objs[num] = std::move(ob);   // later definitions (incremental saves) win
    }
}

static std::string Unpredict(const std::string& in, const Val* parms, const Doc& d) {
    if (!parms) return in;
    int pred = (int)d.Num(parms->Get("Predictor"));
    if (pred < 10) return in;
    int cols = parms->Get("Columns") ? (int)d.Num(parms->Get("Columns")) : 1;
    int colors = parms->Get("Colors") ? (int)d.Num(parms->Get("Colors")) : 1;
    int bpc = parms->Get("BitsPerComponent") ? (int)d.Num(parms->Get("BitsPerComponent")) : 8;
    size_t bpp = std::max(1, colors * bpc / 8), row = (size_t)((cols * colors * bpc + 7) / 8);
    if (row == 0 || row > (1u << 20)) return in;
    std::string out;
    std::string prev(row, '\0'), cur(row, '\0');
    for (size_t p = 0; p + 1 + row <= in.size(); p += 1 + row) {
        int type = (unsigned char)in[p];
        for (size_t i = 0; i < row; ++i) {
            unsigned char x = (unsigned char)in[p + 1 + i];
            unsigned char a = i >= bpp ? (unsigned char)cur[i - bpp] : 0, b = (unsigned char)prev[i], c = i >= bpp ? (unsigned char)prev[i - bpp] : 0;
            switch (type) {
                case 1: x += a; break;
                case 2: x += b; break;
                case 3: x += (unsigned char)((a + b) / 2); break;
                case 4: {
                    int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c);
                    x += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                    break;
                }
                default: break;
            }
            cur[i] = (char)x;
        }
        out += cur;
        prev.swap(cur);
    }
    return out;
}

static bool Decode(const Doc& d, const Obj& o, std::string& out) {
    std::string data = d.f.substr(o.off, o.len);
    const Val* filt = d.Resolve(o.v.Get("Filter"));
    const Val* parms = d.Resolve(o.v.Get("DecodeParms"));
    std::vector<std::string> names;
    std::vector<const Val*> parmList;
    if (filt && filt->t == Val::Name) { names.push_back(filt->s); parmList.push_back(parms && parms->t == Val::Dictionary ? parms : nullptr); }
    else if (filt && filt->t == Val::Array)
        for (size_t i = 0; i < filt->a->size(); ++i) {
            const Val* fi = d.Resolve(&(*filt->a)[i]);
            if (fi && fi->t == Val::Name) names.push_back(fi->s);
            const Val* pi = parms && parms->t == Val::Array && i < parms->a->size() ? d.Resolve(&(*parms->a)[i]) : nullptr;
            parmList.push_back(pi && pi->t == Val::Dictionary ? pi : nullptr);
        }
    for (size_t k = 0; k < names.size(); ++k) {
        const std::string& nm = names[k];
        std::string next;
        if (nm == "FlateDecode" || nm == "Fl") {
            if (!Inflate((const uint8_t*)data.data(), data.size(), next) && next.empty()) return false;
            next = Unpredict(next, parmList[k], d);
        } else if (nm == "ASCIIHexDecode" || nm == "AHx") {
            int hi = -1;
            for (char c : data) {
                if (c == '>') break;
                if (!isxdigit((unsigned char)c)) continue;
                int h = isdigit((unsigned char)c) ? c - '0' : tolower(c) - 'a' + 10;
                if (hi < 0) hi = h; else { next += (char)(hi * 16 + h); hi = -1; }
            }
            if (hi >= 0) next += (char)(hi * 16);
        } else if (nm == "ASCII85Decode" || nm == "A85") {
            uint32_t acc = 0;
            int cnt = 0;
            size_t i = 0;
            if (data.compare(0, 2, "<~") == 0) i = 2;
            for (; i < data.size(); ++i) {
                char c = data[i];
                if (c == '~') break;
                if (IsWs((unsigned char)c)) continue;
                if (c == 'z' && cnt == 0) { next.append(4, '\0'); continue; }
                if (c < '!' || c > 'u') continue;
                acc = acc * 85 + (c - '!');
                if (++cnt == 5) {
                    for (int s = 3; s >= 0; --s) next += (char)((acc >> (s * 8)) & 0xFF);
                    acc = 0;
                    cnt = 0;
                }
            }
            if (cnt > 1) {
                for (int k2 = cnt; k2 < 5; ++k2) acc = acc * 85 + 84;
                for (int k2 = 0; k2 < cnt - 1; ++k2) next += (char)((acc >> ((3 - k2) * 8)) & 0xFF);
            }
        } else if (nm == "LZWDecode" || nm == "LZW") {
            // variable-width LZW, early change
            std::vector<std::string> table;
            auto reset = [&] { table.clear(); for (int c = 0; c < 256; ++c) table.push_back(std::string(1, (char)c)); table.push_back(""); table.push_back(""); };
            reset();
            int width = 9;
            uint32_t buf = 0;
            int bits = 0;
            std::string prev;
            bool hasPrev = false;
            for (unsigned char c : data) {
                buf = (buf << 8) | c;
                bits += 8;
                while (bits >= width) {
                    int code = (buf >> (bits - width)) & ((1 << width) - 1);
                    bits -= width;
                    if (code == 256) { reset(); width = 9; hasPrev = false; continue; }
                    if (code == 257) { bits = 0; break; }
                    std::string entry;
                    if (code < (int)table.size() && (code < 256 || code > 257)) entry = table[code];
                    else if (hasPrev && code == (int)table.size()) entry = prev + prev[0];
                    else { bits = 0; break; }
                    next += entry;
                    if (hasPrev && table.size() < 4096) table.push_back(prev + entry[0]);
                    prev = entry;
                    hasPrev = true;
                    if (table.size() + 1 >= (size_t)(1 << width) && width < 12) ++width;
                }
            }
        } else {
            return false;   // images (DCT, JPX, CCITT, JBIG2) or something unknown
        }
        data.swap(next);
    }
    out.swap(data);
    return true;
}

static void ExpandObjectStreams(Doc& d) {
    std::vector<int> streams;
    for (auto& [num, o] : d.objs) {
        const Val* t = o.v.Get("Type");
        if (o.stream && t && t->t == Val::Name && t->s == "ObjStm") streams.push_back(num);
    }
    for (int num : streams) {
        Obj os = d.objs[num];
        std::string data;
        if (!Decode(d, os, data)) continue;
        int count = (int)d.Num(os.v.Get("N")), first = (int)d.Num(os.v.Get("First"));
        if (count <= 0 || first <= 0 || (size_t)first > data.size()) continue;
        Lexer hdr{data.data(), (size_t)first, 0, false};
        std::vector<std::pair<int, long>> entries;
        for (int i = 0; i < count; ++i) {
            Val a = hdr.Parse(), b = hdr.Parse();
            if (a.t != Val::Num || b.t != Val::Num) break;
            entries.push_back({(int)a.n, (long)b.n});
        }
        for (auto& [on, off] : entries) {
            if (d.objs.count(on)) continue;   // a regular object of the same number (newer save) wins
            if ((size_t)first + off >= data.size()) continue;
            Lexer lx{data.data(), data.size(), (size_t)first + off, true};
            Obj ob;
            ob.v = lx.Parse();
            d.objs[on] = std::move(ob);
        }
    }
}

// ---------------------------------------------------------------- fonts
struct Font {
    int codeBytes = 1;
    bool skip = false;                              // a CID font with no way back to Unicode
    std::unordered_map<uint32_t, std::wstring> uni; // ToUnicode
    std::unordered_map<uint32_t, uint32_t> diff;    // /Differences glyph names we know
};

static uint32_t GlyphNameToCp(const std::string& g) {
    if (g.size() == 1 && isalnum((unsigned char)g[0])) return (unsigned char)g[0];
    if (g.size() == 7 && g.compare(0, 3, "uni") == 0) return (uint32_t)strtoul(g.c_str() + 3, nullptr, 16);
    if (g.size() >= 5 && g.size() <= 7 && g[0] == 'u' && std::all_of(g.begin() + 1, g.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }))
        return (uint32_t)strtoul(g.c_str() + 1, nullptr, 16);
    static const std::unordered_map<std::string, uint32_t> k = {
        {"space", ' '}, {"exclam", '!'}, {"quotedbl", '"'}, {"numbersign", '#'}, {"dollar", '$'}, {"percent", '%'}, {"ampersand", '&'},
        {"quotesingle", '\''}, {"parenleft", '('}, {"parenright", ')'}, {"asterisk", '*'}, {"plus", '+'}, {"comma", ','}, {"hyphen", '-'},
        {"period", '.'}, {"slash", '/'}, {"zero", '0'}, {"one", '1'}, {"two", '2'}, {"three", '3'}, {"four", '4'}, {"five", '5'},
        {"six", '6'}, {"seven", '7'}, {"eight", '8'}, {"nine", '9'}, {"colon", ':'}, {"semicolon", ';'}, {"less", '<'}, {"equal", '='},
        {"greater", '>'}, {"question", '?'}, {"at", '@'}, {"bracketleft", '['}, {"backslash", '\\'}, {"bracketright", ']'},
        {"underscore", '_'}, {"quoteleft", 0x2018}, {"quoteright", 0x2019}, {"quotedblleft", 0x201C}, {"quotedblright", 0x201D},
        {"endash", 0x2013}, {"emdash", 0x2014}, {"bullet", 0x2022}, {"ellipsis", 0x2026}, {"fi", 0xFB01}, {"fl", 0xFB02},
        {"ff", 0xFB00}, {"ffi", 0xFB03}, {"ffl", 0xFB04}, {"eacute", 0xE9}, {"egrave", 0xE8}, {"agrave", 0xE0}, {"ccedilla", 0xE7},
        {"udieresis", 0xFC}, {"odieresis", 0xF6}, {"adieresis", 0xE4}, {"germandbls", 0xDF}, {"degree", 0xB0}, {"copyright", 0xA9},
        {"registered", 0xAE}, {"trademark", 0x2122}, {"Euro", 0x20AC}, {"sterling", 0xA3}, {"section", 0xA7}, {"paragraph", 0xB6},
        {"nbspace", 0xA0}, {"minus", 0x2212}, {"grave", '`'}, {"asciitilde", '~'}, {"bar", '|'}, {"braceleft", '{'}, {"braceright", '}'}};
    auto it = k.find(g);
    return it == k.end() ? 0 : it->second;
}

static std::wstring Utf16Be(const std::string& s) {
    std::wstring out;
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        uint32_t u = ((unsigned char)s[i] << 8) | (unsigned char)s[i + 1];
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < s.size()) {
            uint32_t lo = ((unsigned char)s[i + 2] << 8) | (unsigned char)s[i + 3];
            if (lo >= 0xDC00 && lo < 0xE000) { AppendCp(out, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00)); i += 2; continue; }
        }
        AppendCp(out, u);
    }
    if (s.size() == 1) AppendCp(out, (unsigned char)s[0]);
    return out;
}

static uint32_t CodeOf(const std::string& s) {
    uint32_t c = 0;
    for (unsigned char ch : s) c = (c << 8) | ch;
    return c;
}

static void ParseCMap(const std::string& cm, Font& f) {
    Lexer lx{cm.data(), cm.size(), 0, false};
    std::vector<Val> ops;
    while (lx.p < lx.n) {
        size_t before = lx.p;
        Val v = lx.Parse();
        if (lx.p == before) ++lx.p;
        if (v.t != Val::Op) { ops.push_back(std::move(v)); if (ops.size() > 200000) ops.clear(); continue; }
        if (v.s == "endcodespacerange") {
            if (!ops.empty() && ops[0].t == Val::Str && !ops[0].s.empty()) f.codeBytes = (int)std::min<size_t>(4, ops[0].s.size());
        } else if (v.s == "endbfchar") {
            for (size_t i = 0; i + 1 < ops.size(); i += 2)
                if (ops[i].t == Val::Str && ops[i + 1].t == Val::Str) f.uni[CodeOf(ops[i].s)] = Utf16Be(ops[i + 1].s);
        } else if (v.s == "endbfrange") {
            for (size_t i = 0; i + 2 < ops.size(); i += 3) {
                if (ops[i].t != Val::Str || ops[i + 1].t != Val::Str) continue;
                uint32_t lo = CodeOf(ops[i].s), hi = CodeOf(ops[i + 1].s);
                if (hi < lo || hi - lo > 65535) continue;
                if (ops[i + 2].t == Val::Str) {
                    std::string dst = ops[i + 2].s;
                    for (uint32_t c = lo; c <= hi; ++c) {
                        f.uni[c] = Utf16Be(dst);
                        if (!dst.empty()) {
                            // increment the last byte (carrying into the one before)
                            size_t k = dst.size();
                            while (k-- > 0) { if (++reinterpret_cast<unsigned char&>(dst[k]) != 0) break; }
                        }
                    }
                } else if (ops[i + 2].t == Val::Array) {
                    auto& arr = *ops[i + 2].a;
                    for (uint32_t c = lo; c <= hi && c - lo < arr.size(); ++c)
                        if (arr[c - lo].t == Val::Str) f.uni[c] = Utf16Be(arr[c - lo].s);
                }
            }
        }
        ops.clear();
    }
}

static const uint16_t kWinAnsi80[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                        0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};

static std::shared_ptr<Font> LoadFont(Doc& d, const Val* fontRef, std::map<const Val*, std::shared_ptr<Font>>& cache) {
    const Val* fd = d.Resolve(fontRef);
    if (!fd) return std::make_shared<Font>();
    auto it = cache.find(fd);
    if (it != cache.end()) return it->second;
    auto f = std::make_shared<Font>();
    const Val* sub = d.Resolve(fd->Get("Subtype"));
    bool type0 = sub && sub->t == Val::Name && sub->s == "Type0";
    if (type0) f->codeBytes = 2;
    const Obj* tu = d.ObjOf(fd->Get("ToUnicode"));
    std::string cm;
    if (tu && tu->stream && Decode(d, *tu, cm)) {
        int bytesBefore = f->codeBytes;
        ParseCMap(cm, *f);
        if (!type0) f->codeBytes = 1;   // simple fonts are always one byte a code
        else if (f->codeBytes < 1) f->codeBytes = bytesBefore;
    }
    if (type0 && f->uni.empty()) f->skip = true;
    const Val* enc = d.Resolve(fd->Get("Encoding"));
    if (enc && enc->t == Val::Dictionary) {
        const Val* diffs = d.Resolve(enc->Get("Differences"));
        if (diffs && diffs->t == Val::Array) {
            uint32_t code = 0;
            for (auto& e : *diffs->a) {
                if (e.t == Val::Num) code = (uint32_t)e.n;
                else if (e.t == Val::Name) { if (uint32_t cp = GlyphNameToCp(e.s)) f->diff[code] = cp; ++code; }
            }
        }
    }
    cache[fd] = f;
    return f;
}

static void DecodeString(const std::string& s, const Font* f, std::wstring& out) {
    if (f && f->skip) return;
    int cb = f ? f->codeBytes : 1;
    for (size_t i = 0; i + cb <= s.size(); i += cb) {
        uint32_t code = 0;
        for (int k = 0; k < cb; ++k) code = (code << 8) | (unsigned char)s[i + k];
        if (f) {
            auto u = f->uni.find(code);
            if (u != f->uni.end()) { out += u->second; continue; }
            auto df = f->diff.find(code);
            if (df != f->diff.end()) { AppendCp(out, df->second); continue; }
            if (cb > 1) continue;
        }
        if (code >= 0x80 && code < 0xA0) { if (kWinAnsi80[code - 0x80]) AppendCp(out, kWinAnsi80[code - 0x80]); }
        else if (code >= 0x20 || code == 9) AppendCp(out, code);
    }
}

struct PageRes {
    const Val* resources = nullptr;
};

static void RunContent(Doc& d, const std::string& content, const Val* resources, std::wstring& out,
                       std::map<const Val*, std::shared_ptr<Font>>& fontCache, int depth, std::set<int>& seenForms) {
    if (depth > 6) return;
    const Val* res = d.Resolve(resources);
    if (res && res->t != Val::Dictionary) res = nullptr;
    const Val* fonts = res ? d.Resolve(res->Get("Font")) : nullptr;
    const Val* xobjs = res ? d.Resolve(res->Get("XObject")) : nullptr;
    std::shared_ptr<Font> font;
    Lexer lx{content.data(), content.size(), 0, false};
    std::vector<Val> ops;
    double lastY = 0;
    auto space = [&] { if (!out.empty() && out.back() != L' ' && out.back() != L'\n') out += L' '; };
    auto newline = [&] { if (!out.empty() && out.back() != L'\n') out += L'\n'; };
    size_t guard = 0;
    while (lx.p < lx.n && ++guard < 20000000) {
        size_t before = lx.p;
        Val v = lx.Parse();
        if (lx.p == before) { ++lx.p; continue; }
        if (v.t != Val::Op) { ops.push_back(std::move(v)); if (ops.size() > 4096) ops.erase(ops.begin(), ops.begin() + 2048); continue; }
        const std::string& op = v.s;
        if (op == "BI") {
            // inline image: skip its data up to "EI"
            size_t idp = content.find("ID", lx.p);
            size_t q = idp == std::string::npos ? content.size() : idp + 2;
            for (; q + 2 < content.size(); ++q)
                if (content[q] == 'E' && content[q + 1] == 'I' && IsWs((unsigned char)content[q - 1]) && (q + 2 >= content.size() || IsWs((unsigned char)content[q + 2]))) break;
            lx.p = std::min(content.size(), q + 2);
        } else if (op == "Tf") {
            if (ops.size() >= 2 && ops[ops.size() - 2].t == Val::Name && fonts && fonts->t == Val::Dictionary)
                font = LoadFont(d, fonts->Get(ops[ops.size() - 2].s.c_str()), fontCache);
        } else if (op == "Tj") {
            if (!ops.empty() && ops.back().t == Val::Str) DecodeString(ops.back().s, font.get(), out);
        } else if (op == "'" ) {
            newline();
            if (!ops.empty() && ops.back().t == Val::Str) DecodeString(ops.back().s, font.get(), out);
        } else if (op == "\"") {
            newline();
            if (!ops.empty() && ops.back().t == Val::Str) DecodeString(ops.back().s, font.get(), out);
        } else if (op == "TJ") {
            if (!ops.empty() && ops.back().t == Val::Array)
                for (auto& e : *ops.back().a) {
                    if (e.t == Val::Str) DecodeString(e.s, font.get(), out);
                    else if (e.t == Val::Num && e.n < -180) space();
                }
        } else if (op == "Td" || op == "TD") {
            if (ops.size() >= 2 && ops[ops.size() - 1].t == Val::Num) {
                double ty = ops[ops.size() - 1].n;
                if (ty > 0.5 || ty < -0.5) newline(); else space();
            }
        } else if (op == "T*") {
            newline();
        } else if (op == "Tm") {
            if (ops.size() >= 6 && ops.back().t == Val::Num) {
                double y = ops.back().n;
                if (y - lastY > 0.5 || lastY - y > 0.5) newline(); else space();
                lastY = y;
            }
        } else if (op == "ET") {
            space();
        } else if (op == "Do") {
            if (!ops.empty() && ops.back().t == Val::Name && xobjs && xobjs->t == Val::Dictionary) {
                const Val* ref = xobjs->Get(ops.back().s.c_str());
                const Obj* xo = d.ObjOf(ref);
                if (xo && xo->stream && !seenForms.count(ref->ref)) {
                    const Val* st = d.Resolve(xo->v.Get("Subtype"));
                    if (st && st->t == Val::Name && st->s == "Form") {
                        seenForms.insert(ref->ref);
                        std::string inner;
                        if (Decode(d, *xo, inner)) {
                            const Val* r2 = xo->v.Get("Resources");
                            newline();
                            RunContent(d, inner, r2 ? r2 : resources, out, fontCache, depth + 1, seenForms);
                            newline();
                        }
                        seenForms.erase(ref->ref);
                    }
                }
            }
        }
        ops.clear();
    }
}

static void CollectPages(const Doc& d, const Val* node, const Val* inheritedRes, std::vector<std::pair<const Val*, const Val*>>& pages,
                         std::set<const Val*>& seen, int depth) {
    node = d.Resolve(node);
    if (!node || node->t != Val::Dictionary || depth > 64 || seen.count(node) || pages.size() > 20000) return;
    seen.insert(node);
    const Val* res = node->Get("Resources");
    if (!res) res = inheritedRes;
    const Val* type = d.Resolve(node->Get("Type"));
    const Val* kids = d.Resolve(node->Get("Kids"));
    if (kids && kids->t == Val::Array && (!type || type->s != "Page")) {
        for (auto& k : *kids->a) CollectPages(d, &k, res, pages, seen, depth + 1);
    } else {
        pages.push_back({node, res});
    }
}

static bool ExtractPdf(const std::string& f, std::vector<DocPart>& parts, std::string* why) {
    if (f.compare(0, 5, "%PDF-") != 0 && f.find("%PDF-") > 1024) { if (why) *why = "not a PDF"; return false; }
    Doc d(f);
    ScanObjects(d);
    ExpandObjectStreams(d);
    // the trailer (or a cross-reference stream) names /Root and /Encrypt
    const Val* root = nullptr;
    bool encrypted = false;
    Val trailer;
    size_t tp = f.rfind("trailer");
    if (tp != std::string::npos) {
        Lexer lx{f.data(), f.size(), tp + 7, true};
        trailer = lx.Parse();
        if (trailer.t == Val::Dictionary) { root = trailer.Get("Root"); encrypted |= trailer.Get("Encrypt") != nullptr; }
    }
    for (auto& [num, o] : d.objs) {
        const Val* t = o.v.Get("Type");
        if (!t || t->t != Val::Name) continue;
        if (t->s == "XRef") { if (!root) root = o.v.Get("Root"); encrypted |= o.v.Get("Encrypt") != nullptr; }
        if (t->s == "Catalog" && (!root || !d.Resolve(root))) root = &o.v;
    }
    if (encrypted) { if (why) *why = "password-protected"; return false; }
    std::vector<std::pair<const Val*, const Val*>> pages;
    std::set<const Val*> seen;
    const Val* cat = d.Resolve(root);
    if (cat && cat->t == Val::Dictionary) CollectPages(d, cat->Get("Pages"), nullptr, pages, seen, 0);
    if (pages.empty()) {
        // no usable page tree: every /Type /Page in object-number order
        std::vector<int> nums;
        for (auto& [num, o] : d.objs) {
            const Val* t = o.v.Get("Type");
            if (t && t->t == Val::Name && t->s == "Page") nums.push_back(num);
        }
        std::sort(nums.begin(), nums.end());
        for (int n : nums) pages.push_back({&d.objs[n].v, d.objs[n].v.Get("Resources")});
    }
    if (pages.empty()) { if (why) *why = "no pages"; return false; }
    std::map<const Val*, std::shared_ptr<Font>> fontCache;
    bool anyText = false;
    size_t budget = 60u << 20;
    for (size_t i = 0; i < pages.size(); ++i) {
        const Val* pg = pages[i].first;
        const Val* contents = pg->Get("Contents");
        std::vector<const Obj*> streams;
        if (const Obj* o = d.ObjOf(contents)) {
            if (o->stream) streams.push_back(o);
            else if (o->v.t == Val::Array) for (auto& e : *o->v.a) if (const Obj* o2 = d.ObjOf(&e)) if (o2->stream) streams.push_back(o2);
        } else if (contents && contents->t == Val::Array) {
            for (auto& e : *contents->a) if (const Obj* o2 = d.ObjOf(&e)) if (o2->stream) streams.push_back(o2);
        }
        std::string content;
        for (auto* s : streams) {
            std::string one;
            if (Decode(d, *s, one)) { content += one; content += '\n'; }
        }
        DocPart part;
        part.kind = DocPartKind::Page;
        part.number = (int)i + 1;
        std::set<int> forms;
        RunContent(d, content, pages[i].second, part.text, fontCache, 0, forms);
        // annotations' text (form fields, comments)
        const Val* annots = d.Resolve(pg->Get("Annots"));
        if (annots && annots->t == Val::Array)
            for (auto& a : *annots->a) {
                const Val* ad = d.Resolve(&a);
                if (!ad || ad->t != Val::Dictionary) continue;
                for (const char* key : {"Contents", "V"}) {
                    const Val* s = d.Resolve(ad->Get(key));
                    if (s && s->t == Val::Str && !s->s.empty()) {
                        part.text += L"\n";
                        if (s->s.size() >= 2 && (unsigned char)s->s[0] == 0xFE && (unsigned char)s->s[1] == 0xFF) part.text += Utf16Be(s->s.substr(2));
                        else DecodeString(s->s, nullptr, part.text);
                    }
                }
            }
        bool has = false;
        for (wchar_t c : part.text) if (!iswspace(c)) { has = true; break; }
        if (has) {
            anyText = true;
            if (part.text.size() < budget) { budget -= part.text.size(); parts.push_back(std::move(part)); }
        }
    }
    if (!anyText) { if (why) *why = "no text (scanned pages?)"; return false; }
    return true;
}

}  // namespace pdf

bool ExtractDocText(DocKind kind, const std::string& bytes, std::vector<DocPart>& parts, std::string* why) {
    parts.clear();
    switch (kind) {
        case DocKind::Pdf: return pdf::ExtractPdf(bytes, parts, why);
        case DocKind::Docx: return ExtractDocx(bytes, parts);
        case DocKind::Pptx: return ExtractPptx(bytes, parts);
        case DocKind::Xlsx: return ExtractXlsx(bytes, parts);
        case DocKind::Odf: return ExtractOdf(bytes, parts);
        case DocKind::Text: return ExtractText(bytes, parts);
        default: return false;
    }
}

// ============================================================ searching
// lowercase, every run of whitespace one space, ligatures spelled out; `map` gives each output char's source index
static std::wstring Normalize(const std::wstring& s, bool dropSpaces, std::vector<uint32_t>* map) {
    std::wstring r;
    r.reserve(s.size());
    if (map) { map->clear(); map->reserve(s.size()); }
    bool ws = true;
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (iswspace(c) || c == 0xA0) {
            if (!ws && !dropSpaces) { r += L' '; if (map) map->push_back((uint32_t)i); }
            ws = true;
            continue;
        }
        // a word hyphenated at the end of a line ("floor-\ning") reads as one word
        if ((c == L'-' || c == 0x2010 || c == 0xAD) && i + 1 < s.size()) {
            size_t k = i + 1;
            while (k < s.size() && (s[k] == L' ' || s[k] == L'\r')) ++k;
            if (k < s.size() && s[k] == L'\n') {
                ++k;
                while (k < s.size() && (s[k] == L' ' || s[k] == L'\r')) ++k;
                if (k < s.size() && iswlower(s[k])) { i = k - 1; continue; }
            }
        }
        ws = false;
        const wchar_t* lig = nullptr;
        switch (c) {
            case 0xFB00: lig = L"ff"; break;
            case 0xFB01: lig = L"fi"; break;
            case 0xFB02: lig = L"fl"; break;
            case 0xFB03: lig = L"ffi"; break;
            case 0xFB04: lig = L"ffl"; break;
            case 0x2018: case 0x2019: lig = L"'"; break;
            case 0x201C: case 0x201D: lig = L"\""; break;
            case 0x2010: case 0x2011: case 0x2013: case 0x2212: lig = L"-"; break;
            case 0x00AD: continue;   // soft hyphen
            default: break;
        }
        if (lig) { for (; *lig; ++lig) { r += *lig; if (map) map->push_back((uint32_t)i); } continue; }
        r += (wchar_t)towlower(c);
        if (map) map->push_back((uint32_t)i);
    }
    return r;
}

bool FindInParts(const std::vector<DocPart>& parts, const std::wstring& phraseLower, DocHit& hit) {
    hit = DocHit();
    std::wstring want = Normalize(phraseLower, false, nullptr);
    while (!want.empty() && want.back() == L' ') want.pop_back();
    if (want.empty()) return false;
    std::wstring wantTight = Normalize(phraseLower, true, nullptr);
    for (int pass = 0; pass < 2 && hit.parts.empty(); ++pass) {
        bool tight = pass == 1;
        if (tight && wantTight.size() < 4) break;   // too short to guess across spacing
        const std::wstring& w = tight ? wantTight : want;
        for (size_t i = 0; i < parts.size(); ++i) {
            std::vector<uint32_t> map;
            std::wstring hay = Normalize(parts[i].text, tight, &map);
            size_t at = hay.find(w);
            if (at == std::wstring::npos) continue;
            if (hit.snippet.empty()) {
                const std::wstring& src = parts[i].text;
                size_t s0 = map[at], s1 = map[std::min(map.size() - 1, at + w.size() - 1)] + 1;
                size_t from = s0 > 40 ? s0 - 40 : 0, to = std::min(src.size(), s1 + 60);
                // start and end on word boundaries where there's one nearby
                if (from > 0) for (size_t k = from; k < s0 && k < from + 12; ++k) if (iswspace(src[k])) { from = k + 1; break; }
                if (to < src.size()) for (size_t k = to; k > s1 && k + 12 > to; --k) if (iswspace(src[k])) { to = k; break; }
                hit.snippet = src.substr(from, to - from);
                if (from > 0) hit.snippet = L"\x2026" + hit.snippet;
                if (to < src.size()) hit.snippet += L"\x2026";
            }
            if (hit.parts.size() < 500) hit.parts.push_back((int)i);
        }
    }
    if (hit.parts.empty()) return false;
    // tidy the snippet's whitespace
    std::wstring tidy;
    bool ws = false;
    for (wchar_t c : hit.snippet) {
        if (iswspace(c)) { if (!ws && !tidy.empty()) tidy += L' '; ws = true; }
        else { tidy += c; ws = false; }
    }
    while (!tidy.empty() && tidy.back() == L' ') tidy.pop_back();
    hit.snippet = tidy;
    return true;
}

std::wstring DescribeHit(const std::vector<DocPart>& parts, const DocHit& hit) {
    if (hit.parts.empty()) return L"";
    const DocPart& first = parts[hit.parts[0]];
    if (first.kind == DocPartKind::Whole || first.number <= 0) return L"";
    const wchar_t* one = L"Page";
    const wchar_t* many = L"Pages";
    if (first.kind == DocPartKind::Slide) { one = L"Slide"; many = L"Slides"; }
    if (first.kind == DocPartKind::Line) { one = L"Line"; many = L"Lines"; }
    if (first.kind == DocPartKind::Row) {
        std::wstring s = first.label.empty() ? L"Row " : first.label + L", row ";
        s += std::to_wstring(first.number);
        std::set<std::wstring> sheets;
        for (int i : hit.parts) sheets.insert(parts[i].label);
        if (hit.parts.size() > 1) s += L" +" + std::to_wstring(hit.parts.size() - 1) + (sheets.size() > 1 ? L" in " + std::to_wstring(sheets.size()) + L" sheets" : L"");
        return s;
    }
    std::vector<int> nums;
    for (int i : hit.parts) if (parts[i].number > 0 && (nums.empty() || nums.back() != parts[i].number)) nums.push_back(parts[i].number);
    std::wstring s = nums.size() == 1 ? std::wstring(one) + L" " : std::wstring(many) + L" ";
    size_t shown = std::min<size_t>(nums.size(), 4);
    for (size_t i = 0; i < shown; ++i) { if (i) s += L", "; s += std::to_wstring(nums[i]); }
    if (nums.size() > shown) s += L" +" + std::to_wstring(nums.size() - shown);
    return s;
}
