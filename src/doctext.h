// Strata - text out of documents, for "search inside files" (content: searches)
//
// Portable on purpose (only the C++ standard library), so the parsers are unit-tested on any OS:
//   PDF   - every object in the file (object streams too), the page tree in order, content streams
//           (Flate / ASCIIHex / ASCII85), Tj / TJ / ' / " text with ToUnicode maps, form XObjects.
//   Word (.docx), PowerPoint (.pptx), Excel (.xlsx), OpenDocument (.odt .ods .odp) - zip + XML.
//   Plain text and code - by line.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

enum class DocPartKind : uint8_t { Whole, Page, Slide, Row, Line };

struct DocPart {
    DocPartKind kind = DocPartKind::Whole;
    int number = 0;            // page / slide / row / line (1-based); 0 = no number
    std::wstring label;        // the sheet name for rows
    std::wstring text;
};

enum class DocKind { None, Pdf, Docx, Pptx, Xlsx, Odf, Text };

// What kind of document a file name is, by extension ("" -> None).
DocKind DocKindOf(const std::wstring& fileName);

// Pull the text out of a whole file's bytes. Returns false if the file isn't readable
// (damaged, password-protected, scanned images with no text); `why` says which.
bool ExtractDocText(DocKind kind, const std::string& bytes, std::vector<DocPart>& parts, std::string* why = nullptr);

struct DocHit {
    std::vector<int> parts;    // indexes into the parts that contain the phrase (first few hundred)
    std::wstring snippet;      // text around the first match, whitespace tidied
};

// Case-insensitive search for `phraseLower` (already lowercase). Also finds text a PDF spaced
// letter by letter ("R e p o r t") by comparing without spaces when the plain search misses.
bool FindInParts(const std::vector<DocPart>& parts, const std::wstring& phraseLower, DocHit& hit);

// "Page 3", "Pages 3, 7, 12 +4", "Slide 2", "Budget, row 14", "Line 80" - empty for Whole.
std::wstring DescribeHit(const std::vector<DocPart>& parts, const DocHit& hit);

// Raw zlib/deflate (exposed for tests).
bool Inflate(const uint8_t* data, size_t len, std::string& out);
