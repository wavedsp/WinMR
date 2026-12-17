/************************************************************************
 *
 *  WinMR - Markdown Document Model
 *
 *  FILE:      document.h
 *
 *  PURPOSE:   Turns a Markdown file into the RTF stream that the RichEdit
 *             reader displays, plus the headings and links the window needs
 *             for the contents sidebar and link clicks.
 *
 *             This part has no window dependency, so it is built as a static
 *             library and unit tested on its own.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace winmr {

// The two MarkText palettes WinMR offers.
enum class Theme { AyuDark, AyuLight };

// A picture titled "em:WxH" is drawn W em wide and H em high, an em being
// the size of the text around it; a 0 keeps the picture's proportions.
// EPUB books size the pictures that stand for rare characters this way.
inline constexpr std::wstring_view PictureEmTitle = L"em:";

// How a file's bytes were decoded, remembered between reloads.
enum class Encoding { Unknown, Utf8, Utf16, Gb18030, Ansi };

// Positions are UTF-16 character offsets into the reader text.
struct Heading {
  std::wstring title;
  std::wstring slug;          // GitHub style anchor, unique within the document
  unsigned level = 1;         // 1 to 6
  long position = 0;          // where RichEdit actually placed the heading
  long sourcePosition = 0;    // where RichEdit is expected to place it; the
                              // reader checks this before searching nearby
};

struct Link {
  std::wstring target;        // href or image src exactly as written, entities decoded
  long start = 0;             // in the reader, -1 when it could not be found
  long end = 0;
  std::wstring label;         // visible text, used to confirm the link's place in RichEdit
  long sourceStart = 0;       // expected start, as Heading::sourcePosition
};

// Where a run of reader text came from, so a place in the reader can be
// found again in the Markdown file (Edit externally opens the editor there).
struct SourceMark {
  long position = 0;          // in the reader
  size_t offset = 0;          // byte offset into the Markdown given to RenderMarkdown
};

struct Document {
  std::string rtf;
  std::wstring text;          // the text as RichEdit stores it (GT_RAWTEXT): table
                              // row and cell marks, U+FFFC for each picture
  std::vector<Heading> headings;
  std::vector<Link> links;
  std::vector<SourceMark> sources;   // in reader order
};

// The Markdown byte offset of the text shown at reader `position`, found
// from the text run that holds it and kept on that run's line. 0 when
// nothing is known.
size_t SourceOffset(const Document& document, std::string_view markdown, long position);

// A byte offset into UTF-8 Markdown, as an editor counts it. Lines and
// columns are 1 based, columns in UTF-16 units. RichEdit (Windows 11
// Notepad) keeps every line end as one character; the classic Edit control
// keeps the file's own line ends, so CR LF is two.
struct SourcePlace {
  size_t line = 1;
  size_t column = 1;
  long richEditOffset = 0;
  long editOffset = 0;
};
SourcePlace LocateSource(std::string_view markdown, size_t offset);

// Both conversions throw on invalid input rather than substituting U+FFFD,
// so a damaged file is reported instead of silently shown wrong.
std::wstring FromUtf8(std::string_view text);
std::string ToUtf8(std::wstring_view text);

// Returns UTF-8. Accepts UTF-8 with or without a BOM and UTF-16 with a BOM;
// anything else is decoded with the Windows ANSI code page.
// `encoding` is in and out: pass what the last good read found (Unknown on
// first load), and it is updated to what this read found. A file known to
// be UTF-8 that now ends mid-character is a write still in progress and
// throws; on first load the same bytes are taken as ANSI, since a complete
// ANSI file can end in what looks like a UTF-8 lead byte.
// Also throws for files over 64 MB and for short reads.
std::string ReadMarkdown(const std::filesystem::path& path, Encoding& encoding);

// A .txt file: read as Markdown, but given chapter headings when it has none.
bool IsPlainText(const std::filesystem::path& path);

// How a line names a part of a book: 1 for a part or volume (第一部, 卷二,
// Part 2), 2 for a chapter or a named section such as a preface (第三章,
// 第十回, 序言, 后记, Chapter 3, Epilogue), 3 for a section (第二节), and
// 0 for any other text. Only short lines count, and never an item of a
// numbered list, which is what a contents page in plain text looks like.
unsigned ChapterRank(std::wstring_view line);

// Turns the chapter lines of a plain text book into Markdown headings, so
// they are listed in the contents sidebar. The first line becomes the title
// when it is short. Text that already has a Markdown heading, or fewer than
// two chapter lines, is returned unchanged. Lines are only prefixed, never
// added or removed, so a line number in the result is one in the file.
std::string AddChapterHeadings(std::string text);

// A plain text book (UTF-8) as a Markdown file for any Markdown viewer,
// under the heading `title` when one is given. Unlike AddChapterHeadings it
// looks at the whole book: besides chapter lines it finds the titles of a
// contents list where they come again (a title that comes again, "(2)",
// is a part of that chapter) and series of short lines numbering the same
// words 1, 2, 3 ("煮酒论英雄之一", "1壮丽的废墟"). Each line becomes a
// paragraph, or, in hard wrapped text, the lines between blank lines; the
// contents list keeps its lines.
std::string PlainTextToMarkdown(std::string_view text, std::wstring_view title = {});

// Makes headings of the chapter lines of Markdown whose paragraphs are
// single lines, such as a converted EPUB book, the same way. In a book with
// headings of its own (three or more), those found are parts of the heading
// before them.
std::string AddParagraphChapters(std::string markdown);

std::wstring Slug(std::wstring_view text);

// Decodes %XX escapes in a link target. Returns the text unchanged when the
// decoded bytes are not valid UTF-8, so a stray '%' still finds its file.
std::wstring DecodeUrl(std::wstring_view text);

// One HTML character reference, "&amp;" or "&#160;" with the & and ;. Unknown
// names are returned as written.
std::wstring DecodeHtmlEntity(std::string_view entity);

// The one text size setting, in percent. It scales the document and the
// contents sidebar together.
constexpr int MinTextScale = 50;
constexpr int MaxTextScale = 250;

// A picture ready to embed in the RTF: PNG or JPEG file bytes, already
// written as hex digits, and the size in pixels.
struct Picture {
  std::string hex;
  bool jpeg = false;
  unsigned width = 0;
  unsigned height = 0;
};

// Returns the picture for an image target exactly as the document wrote it,
// or nullptr to show that image as a link instead. The pointer must stay
// valid until RenderMarkdown returns.
using PictureSource = std::function<const Picture*(const std::wstring& target)>;

// Text shown in another font, such as an EPUB book's quotes in KaiTi.
// `faces` are installed font names; a run's `face` is 1 based, 0 being the
// reader's own font (to undo an outer run). Runs are byte ranges of the
// Markdown, each inside or apart from the others. Headings and code keep
// the reader's fonts.
struct FontRun {
  size_t start = 0;
  size_t end = 0;
  unsigned face = 0;
};
struct TextFonts {
  std::vector<std::wstring> faces;
  std::vector<FontRun> runs;          // sorted by start, outer runs first
};

// `widthTwips` is the reader text width; tables are laid out to fill it.
// `scalePercent` sizes fonts, spacing, indents and pictures, clamped to the
// range above. Without a picture source every image is shown as a link.
// `plainText` is for a .txt file: each line is a paragraph of its own unless
// the text is hard wrapped, when only indented lines start one. Either way
// no line is added or removed.
Document RenderMarkdown(std::string_view markdown, int widthTwips = 12000, Theme theme = Theme::AyuDark,
  int scalePercent = 100, const PictureSource& pictures = {}, const TextFonts* fonts = nullptr,
  bool plainText = false);

} // namespace winmr
