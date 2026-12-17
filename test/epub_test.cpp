/************************************************************************
 *
 *  WinMR - EPUB Unit Test
 *
 *  FILE:      epub_test.cpp
 *
 *  PURPOSE:   Reads the EPUBs in test/data (made by make_test_epubs.py)
 *             and checks the Markdown, contents, links and pictures they
 *             become, the EPUB 2 (NCX) path with its old-style markup,
 *             and the DRM and damaged messages. Renders the test book to
 *             check a picture is drawn and its place is marked, and the
 *             fonts book to check its CSS fonts reach the RTF.
 *
 *             Run by CTest as epub_reading (build.ps1 -Test).
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "epub.h"
#include "document.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace winmr::epub;

void Check(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

bool StartsAt(const Book& book, size_t offset, const std::string& text) {
  return offset != std::string::npos && book.markdown.compare(offset, text.size(), text) == 0;
}

// The anchor the link "[label](<#epub-N>)" leads to.
size_t LinkTarget(const Book& book, const std::string& label) {
  const auto at = book.markdown.find("[" + label + "](<#epub-");
  Check(at != std::string::npos, "missing link " + label);
  const auto index = std::stoul(book.markdown.substr(at + label.size() + 10));
  Check(index < book.anchors.size(), "link index out of range: " + label);
  return book.anchors[index];
}

void CheckBook(const fs::path& data) {
  const auto book = Read(data / L"book.epub");
  const auto& md = book.markdown;
  Check(book.title == L"The Test Book", "wrong title");

  // The landmarks nav is not the contents; an entry without a link
  // ("Part Two") leads where the next entry does.
  const wchar_t* titles[] = {L"Chapter One", L"Lists and Quotes", L"Code", L"Part Two", L"Chapter Two", L"A Table"};
  const unsigned levels[] = {1, 2, 2, 1, 2, 2};
  Check(book.contents.size() == 6, "book.epub should have 6 contents entries");
  for (size_t i = 0; i < 6; ++i)
    Check(book.contents[i].title == titles[i] && book.contents[i].level == levels[i], "wrong contents entry");
  Check(StartsAt(book, book.contents[0].offset, "# Chapter One"), "Chapter One misplaced");
  Check(StartsAt(book, book.contents[2].offset, "## Code"), "Code misplaced");
  Check(book.contents[3].offset == book.contents[4].offset, "Part Two should lead to Chapter Two");
  Check(StartsAt(book, book.contents[5].offset, "## A Table"), "A Table misplaced");

  // Links across files, within a file and to a "two%20part.xhtml" name.
  Check(StartsAt(book, LinkTarget(book, "the table"), "## A Table"), "link to the table");
  Check(StartsAt(book, LinkTarget(book, "the code"), "## Code"), "link to the code");
  Check(StartsAt(book, LinkTarget(book, "the lists"), "## Lists and Quotes"), "link back to the lists");
  Check(Has(md, "[web link](<https://example.com/>)"), "web link lost");

  // Markdown characters in the text stay text; the chapters are kept apart.
  Check(Has(md, "Stars \\* and\\_underscores"), "markdown characters not escaped");
  Check(Has(md, "1984\\. was a year"), "number at a line start not escaped");
  Check(Has(md, "*emphasis*, **strong words**"), "emphasis lost");
  Check(Has(md, "  1) Nested one"), "nested list lost");
  Check(Has(md, "> Another *quoted* line."), "quote lost");
  Check(Has(md, "```\nint main() {\n    return 0;\n}\n```"), "code block lost");
  Check(Has(md, "Inline `x < y` code.\\\nAfter a break."), "inline code or break lost");
  Check(Has(md, "| alpha | 1 \\| 2 |") && Has(md, "| --- | --- |"), "table lost");
  Check(Has(md, "\n---\n"), "chapters not separated");

  // Page-break markers, scripts and styles are dropped, as are remote pictures.
  Check(Has(md, "[the code](<#epub-1>).\n"), "page-break number shown");
  Check(!Has(md, "hidden") && !Has(md, "color"), "script or style text shown");
  Check(!Has(md, "remote.png") && !Has(md, "remote]") && Has(md, "Remote pictures are not fetched."), "remote picture kept");

  // The picture is in the archive and is a PNG.
  Check(book.pictures.size() == 2 && Has(md, "![A blue square](<epub-picture:0>)"), "picture missing");
  // A picture standing for a character keeps its size in em.
  Check(Has(md, "A rare ![](<epub-picture:1> \"em:0.8x0\") glyph."), "character picture size lost");
  const auto png = book.Picture(0);
  Check(png.size() > 8 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G', "picture is not a PNG");
  Check(book.Picture(5).empty(), "a picture beyond the list should be empty");

  // Rendered, the picture is drawn and marks its place, and the headings
  // are found where the contents expect them.
  winmr::Picture dummy;
  dummy.hex = "00";
  dummy.width = dummy.height = 1;
  bool asked = false;
  const auto document = winmr::RenderMarkdown(md, 12000, winmr::Theme::AyuDark, 100,
    [&](const std::wstring& target) -> const winmr::Picture* {
      asked = true;
      return target == L"epub-picture:0" || target == L"epub-picture:1" ? &dummy : nullptr;
    });
  Check(asked && Has(document.rtf, "\\pict"), "picture not drawn");
  Check(std::count(document.text.begin(), document.text.end(), L'\xfffc') == 2, "picture not in the text");
  // 0.8 em of 12 pt text is 192 twips; at its pixel size it would be 15.
  Check(Has(document.rtf, "\\picwgoal192\\pichgoal192"), "character picture not sized to the text");
  const auto picture = md.find("![A blue square]");
  Check(std::any_of(document.sources.begin(), document.sources.end(),
    [&](const winmr::SourceMark& mark) { return mark.offset > picture && mark.offset < picture + 40; }),
    "picture place not marked");
  // "Part Two" is only a contents entry; the text has five headings.
  Check(document.headings.size() == 5, "wrong rendered heading count");
}

void CheckLegacy(const fs::path& data) {
  const auto book = Read(data / L"legacy.epub");
  Check(book.title == L"Old Book", "wrong legacy title");
  Check(book.contents.size() == 3, "legacy.epub should have 3 contents entries");
  Check(book.contents[0].title == L"Beginning" && book.contents[0].level == 1, "wrong NCX entry");
  Check(book.contents[1].title == L"Middle & More" && book.contents[1].level == 2, "NCX entity or level");
  Check(book.contents[2].title == L"Ending" && book.contents[2].level == 1, "wrong NCX entry");
  // Chapter1.html is listed as chapter1.html; the windows-1252 text and
  // named entities come out as UTF-8.
  Check(StartsAt(book, book.contents[2].offset, "# Ending"), "file name case not ignored");
  Check(Has(book.markdown, "Caf\xc3\xa9") && Has(book.markdown, "\xe2\x80\x94") && Has(book.markdown, "\xc2\xa9 2001"),
    "encoding or entities wrong");
  Check(Has(book.markdown, "Unknown \\&bogus; entity stays."), "unknown entity lost");
  Check(Has(book.markdown, "a\\\nbreak."), "upper-case BR lost");
}

// Converted books keep chapters out of the table of contents: on contents
// pages of links, or only as styled paragraphs.
void CheckSupplemented(const fs::path& data) {
  const auto book = Read(data / L"converted.epub");
  const wchar_t* titles[] = {L"卷一　晚清", L"自序", L"第一章　开始", L"第二章　继续", L"卷二　共和", L"第三章　转折",
    L"第四章　结局", L"后记"};
  const unsigned levels[] = {1, 2, 2, 2, 1, 2, 2, 2};
  Check(book.contents.size() == 8, "converted.epub should have 8 contents entries");
  for (size_t i = 0; i < 8; ++i)
    Check(book.contents[i].title == titles[i] && book.contents[i].level == levels[i], "wrong supplemented entry");
  // The paragraphs they lead to are shown as headings; the volumes' own
  // entries are left as they are.
  Check(StartsAt(book, book.contents[3].offset, "## 第二章　继续\n"), "chapter from a contents page misplaced");
  Check(!StartsAt(book, book.contents[0].offset, "#"), "an entry of the book's own contents changed");
  // A chapter run together into one paragraph is split at the old "　　"
  // indents, even inside emphasis; a single "　" is text.
  Check(Has(book.markdown, "他走了。\n\n她留下。\n\n*天黑*\n\n*了*，一　人。\n"), "run-together paragraphs not split");

  const auto styled = Read(data / L"styled.epub");
  Check(styled.contents.size() == 3, "styled.epub should have 3 contents entries");
  Check(styled.contents[0].title == L"Part One" && styled.contents[0].level == 1, "wrong styled part");
  Check(styled.contents[1].title == L"Chapter 1" && styled.contents[1].level == 2, "wrong styled chapter");
  Check(styled.contents[2].title == L"Chapter 2: The Road" && styled.contents[2].level == 2, "wrong styled chapter");
  Check(StartsAt(styled, styled.contents[2].offset, "## Chapter 2: The Road"), "styled chapter misplaced");
  Check(StartsAt(styled, styled.contents[0].offset, "# Part One"), "styled part not a heading");
}

// The book's CSS sets a few things apart in other fonts; its body font,
// rules it cannot match and fonts not installed change nothing.
void CheckFonts(const fs::path& data) {
  const auto book = Read(data / L"fonts.epub");
  const auto& faces = book.fonts.faces;
  Check(faces.size() == 2 && faces[0] == L"Georgia" && faces[1] == L"Courier New", "wrong book fonts");
  std::vector<std::string> georgia, courier, reader;
  for (const auto& run : book.fonts.runs) {
    Check(run.start < run.end && run.end <= book.markdown.size(), "font run out of range");
    const auto text = book.markdown.substr(run.start, run.end - run.start);
    if (run.face == 1) georgia.push_back(text);
    else if (run.face == 2) courier.push_back(text);
    else reader.push_back(text);
  }
  Check((georgia == std::vector<std::string>{"Quoted aside words.", "styled", "Body again.", "\\- not a list"}), "wrong Georgia runs");
  Check((courier == std::vector<std::string>{"aside", "typed"}), "wrong Courier New runs");
  // Inside the Georgia div, the p rule names the body font again.
  Check((reader == std::vector<std::string>{"Body again."}), "wrong runs back in the reader's font");
  Check(Has(book.markdown, "# Title\n"), "heading lost");
  for (size_t i = 1; i < book.fonts.runs.size(); ++i)
    Check(book.fonts.runs[i - 1].start <= book.fonts.runs[i].start, "font runs not sorted");

  const auto document = winmr::RenderMarkdown(book.markdown, 12000, winmr::Theme::AyuLight, 100, {}, &book.fonts);
  const auto table = document.rtf.substr(0, document.rtf.find("}}") + 2);
  Check(Has(table, "{\\f3\\fnil") && Has(table, " Georgia;}{\\f4\\fnil") && Has(table, " Courier New;}"),
    "book fonts not in the font table");
  Check(Has(document.rtf, "{\\f3 Quoted }{\\f4 aside}{\\f3  words.}"), "nested font runs not written");
  Check(Has(document.rtf, "{\\f4 typed}"), "style attribute font not written");
  Check(!Has(document.rtf, "Title}") && !Has(document.rtf, "Plain words.}") && !Has(document.rtf, "Body again.}") &&
    Has(document.rtf, "Body again."), "font in a heading or plain text");
  const auto plain = winmr::RenderMarkdown(book.markdown, 12000, winmr::Theme::AyuLight, 100);
  Check(!Has(plain.rtf, "Georgia") && plain.text == document.text, "fonts changed the text");

  // RichEdit gives Chinese text the last Chinese font it met; the first
  // Chinese character after a run names its usual font again.
  const std::string chinese = "\xe5\xbc\x95 \xe6\xad\xa3\xe6\x96\x87";  // "引 正文"
  const winmr::TextFonts quote{{L"KaiTi"}, {{0, 3, 1}}};
  const auto mixed = winmr::RenderMarkdown(chinese, 12000, winmr::Theme::AyuLight, 100, {}, &quote);
  Check(Has(mixed.rtf, "{\\f3 \\u24341?}"), "Chinese run not written");
  if (Has(mixed.rtf, "{\\f4\\fnil"))
    Check(Has(mixed.rtf, "{\\f4 \\u27491?}\\u25991?"), "Chinese font not named again after a run");
}

void CheckFailures(const fs::path& data) {
  const auto message = [](const fs::path& path) {
    try { Read(path); } catch (const std::runtime_error& error) { return std::string(error.what()); }
    return std::string();
  };
  Check(message(data / L"drm.epub") == "This EPUB is protected (DRM) and cannot be shown.", "wrong DRM message");
  Check(message(data / L"damaged.epub") == "This is not an EPUB book.", "wrong damaged message");
  Check(!message(data / L"pages.pdf").empty(), "a PDF read as a book");
  Check(IsEpubFile(L"x.EPUB") && !IsEpubFile(L"x.pdf"), "EPUB detection");
}

} // namespace

int main() {
  try {
    const fs::path data = WINMR_TEST_DATA;
    CheckBook(data);
    CheckLegacy(data);
    CheckSupplemented(data);
    CheckFonts(data);
    CheckFailures(data);
    std::cout << "EPUB tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "EPUB test failed: " << error.what() << "\n";
    return 1;
  }
}