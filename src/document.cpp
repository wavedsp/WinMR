/************************************************************************
 *
 *  WinMR - Markdown Renderer
 *
 *  FILE:      document.cpp
 *
 *  PURPOSE:   Reads a Markdown file and renders it to RTF with MD4C.
 *
 *             MD4C is a streaming parser: it calls back on every block and
 *             span as it walks the text, and the Renderer below writes RTF
 *             directly from those callbacks. There is no intermediate HTML
 *             or DOM, which is most of why a large file opens in a few ms.
 *
 *             Raw HTML is switched off in the parser, so <script> and the
 *             like are shown as text, never interpreted.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "document.h"
#include "emoji.h"
#include "highlight.h"

#include <windows.h>
#include <richedit.h>
#include <md4c.h>
extern "C" {
#include <entity.h>
}
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace winmr {

// ===================== Text encoding =======================

std::wstring FromUtf8(std::string_view text) {
  if (text.empty()) return {};
  if (text.size() > INT_MAX) throw std::runtime_error("Text is too large.");
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), nullptr, 0);
  if (!count) throw std::runtime_error("This file is not valid UTF-8.");
  std::wstring result(count, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), result.data(), count);
  return result;
}

std::string ToUtf8(std::wstring_view text) {
  if (text.empty()) return {};
  const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (!count) throw std::runtime_error("Invalid Unicode text.");
  std::string result(count, '\0');
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
  return result;
}

// ===================== File reading =======================

namespace {

bool IsUtf8(std::string_view bytes) {
  // A null output buffer makes Windows validate without allocating the
  // UTF-16 copy, which MD4C does not need.
  return bytes.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
    static_cast<int>(bytes.size()), nullptr, 0) != 0;
}

// Byte count of an unfinished UTF-8 sequence at the end of the text, or 0.
size_t IncompleteTail(std::string_view bytes) {
  for (size_t length = 1; length <= 3 && length <= bytes.size(); ++length) {
    const auto ch = static_cast<unsigned char>(bytes[bytes.size() - length]);
    if ((ch & 0xc0) == 0x80) continue;                  // continuation byte
    const size_t needed = ch >= 0xf0 ? 4 : ch >= 0xe0 ? 3 : ch >= 0xc0 ? 2 : 1;
    return needed > length ? length : 0;
  }
  return 0;
}

constexpr UINT Gb18030 = 54936;

// Chinese text in GB18030 (which includes GBK and GB2312), for a system whose
// ANSI code page is not East Asian. Almost any byte pair is valid GBK, so
// Western text with accents (0xE9 0x73 in "cafés") would decode as well;
// real Chinese mostly uses GB2312's common characters, whose two bytes are
// both A1-FE, while an accent is followed by an ASCII byte.
bool LooksLikeGb18030(std::string_view bytes) {
  switch (GetACP()) {
  case 932: case 936: case 949: case 950: case Gb18030: return false;
  }
  size_t pairs = 0, common = 0;
  for (size_t i = 0; i < bytes.size();) {
    const auto lead = static_cast<unsigned char>(bytes[i]);
    if (lead < 0x80) { ++i; continue; }
    if (i + 1 >= bytes.size()) return false;
    const auto trail = static_cast<unsigned char>(bytes[i + 1]);
    if (trail >= '0' && trail <= '9') { i += 4; continue; }   // four-byte sequence
    ++pairs;
    // A3 A0 is the full-width space old Chinese text tools wrote to indent.
    if (lead >= 0xa1 && lead <= 0xfe && (trail >= 0xa1 || (lead == 0xa3 && trail == 0xa0)) && trail <= 0xfe) ++common;
    i += 2;
  }
  return pairs && common * 10 >= pairs * 8 &&
    MultiByteToWideChar(Gb18030, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
}

std::string Decode(UINT codePage, std::string_view bytes) {
  const int count = MultiByteToWideChar(codePage, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
  if (!count) throw std::runtime_error("Cannot decode this file.");
  std::wstring text(count, L'\0');
  MultiByteToWideChar(codePage, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), count);
  // GBK leaves A3 A0 undefined, so Windows gives a private-use character
  // that fonts draw as a box; it is the full-width space of that row.
  if (codePage == 936 || codePage == Gb18030) std::replace(text.begin(), text.end(), L'\xe5e5', L'\x3000');
  return ToUtf8(text);
}

} // namespace

std::string ReadMarkdown(const std::filesystem::path& path, Encoding& encoding) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("Cannot open this file.");
  input.seekg(0, std::ios::end);
  const auto size = input.tellg();
  if (size < 0 || size > 64 * 1024 * 1024) throw std::runtime_error("File exceeds the 64 MB reader limit.");
  input.seekg(0);
  std::string bytes(static_cast<size_t>(size), '\0');
  input.read(bytes.data(), size);
  // Fewer bytes than the size we just measured: the file is being rewritten.
  if (input.gcount() != size) throw std::runtime_error("The file changed while it was being read.");
  if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0, 3);
  // Windows tools such as PowerShell 5 still write UTF-16 by default.
  if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
    if (bytes.size() % 2) throw std::runtime_error("Truncated UTF-16 file.");
    const bool littleEndian = bytes.starts_with("\xff\xfe");
    std::wstring text;
    for (size_t i = 2; i < bytes.size(); i += 2) {
      const auto a = static_cast<unsigned char>(bytes[i]);
      const auto b = static_cast<unsigned char>(bytes[i + 1]);
      text.push_back(static_cast<wchar_t>(littleEndian ? a | (b << 8) : (a << 8) | b));
    }
    auto result = ToUtf8(text);
    encoding = Encoding::Utf16;
    return result;
  }
  if (IsUtf8(bytes)) {
    encoding = Encoding::Utf8;
    return bytes;
  }
  // A UTF-8 file caught mid-write by another program can only be broken at
  // the very end. Report that so the reader keeps its last good copy,
  // instead of showing the half file decoded as the wrong encoding. Only a
  // file already read as UTF-8 counts: a complete ANSI file can end in a
  // byte such as 0xE9 (é) that looks like the start of a UTF-8 character.
  const auto tail = IncompleteTail(bytes);
  const bool partial = tail && IsUtf8(std::string_view(bytes).substr(0, bytes.size() - tail));
  if (partial && encoding == Encoding::Utf8) throw std::runtime_error("This file ends inside a UTF-8 character.");
  if (LooksLikeGb18030(bytes)) {
    auto result = Decode(Gb18030, bytes);
    encoding = Encoding::Gb18030;
    return result;
  }
  // Otherwise assume an older file saved in the Windows ANSI code page
  // (e.g. Notepad before Windows 10 1903). When the system code page is
  // itself UTF-8 (the "Beta: Use Unicode UTF-8" option), Windows-1252 is the
  // most likely legacy encoding. No MB_ERR_INVALID_CHARS here: a stray byte
  // becomes a default character rather than refusing the whole file.
  auto result = Decode(GetACP() == CP_UTF8 ? 1252 : GetACP(), bytes);
  encoding = Encoding::Ansi;
  return result;
}

// ===================== Chapter headings for plain text =======================

bool IsPlainText(const std::filesystem::path& path) {
  auto extension = path.extension().wstring();
  for (auto& ch : extension) ch = static_cast<wchar_t>(std::towlower(ch));
  return extension == L".txt";
}

namespace {

// The longest line, in characters, that can name a chapter.
constexpr size_t MaxChapterLine = 40;

bool LineSpace(wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\x3000' || ch == L'\xa0'; }

std::wstring_view TrimLine(std::wstring_view line) {
  while (!line.empty() && LineSpace(line.front())) line.remove_prefix(1);
  while (!line.empty() && LineSpace(line.back())) line.remove_suffix(1);
  return line;
}

bool Digit(wchar_t ch) { return (ch >= L'0' && ch <= L'9') || (ch >= L'\xff10' && ch <= L'\xff19'); }

bool Numeral(wchar_t ch) {
  return Digit(ch) || std::wstring_view(L"零〇一二三四五六七八九十百千两壹贰叁肆伍陆柒捌玖拾佰").find(ch) != std::wstring_view::npos;
}

// What may follow the number of a chapter or a named section: nothing,
// a space, or punctuation that leads into its title.
bool Boundary(std::wstring_view rest) {
  return rest.empty() || std::wstring_view(L" \t\x3000:：、.．·—–-－(（").find(rest.front()) != std::wstring_view::npos;
}

bool StartsWithAscii(std::wstring_view text, std::wstring_view word, bool anyCase) {
  if (text.size() < word.size()) return false;
  for (size_t i = 0; i < word.size(); ++i) {
    const wchar_t a = text[i], b = word[i];
    if (a == b) continue;
    if (!anyCase || a > 127 || std::towlower(a) != std::towlower(b)) return false;
  }
  return true;
}

// "Chapter" or "CHAPTER", but not "chapter", which starts ordinary text.
bool StartsWithWord(std::wstring_view text, std::wstring_view word) {
  std::wstring upper(word);
  for (auto& ch : upper) ch = static_cast<wchar_t>(std::towupper(ch));
  return StartsWithAscii(text, word, false) || StartsWithAscii(text, upper, false);
}

// The number of an English chapter: 12, XII or Twelve.
bool ChapterNumber(std::wstring_view token) {
  while (!token.empty() && (token.back() == L'.' || token.back() == L':')) token.remove_suffix(1);
  if (token.empty()) return false;
  if (std::all_of(token.begin(), token.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) return true;
  const bool upper = std::all_of(token.begin(), token.end(), [](wchar_t ch) { return std::wstring_view(L"IVXLCDM").find(ch) != std::wstring_view::npos; });
  const bool lower = std::all_of(token.begin(), token.end(), [](wchar_t ch) { return std::wstring_view(L"ivxlcdm").find(ch) != std::wstring_view::npos; });
  if (upper || lower) return true;
  static const wchar_t* const words[] = {L"one", L"two", L"three", L"four", L"five", L"six", L"seven", L"eight",
    L"nine", L"ten", L"eleven", L"twelve", L"thirteen", L"fourteen", L"fifteen", L"sixteen", L"seventeen",
    L"eighteen", L"nineteen", L"twenty", L"thirty", L"forty", L"fifty", L"first", L"second", L"third",
    L"fourth", L"fifth", L"sixth", L"seventh", L"eighth", L"ninth", L"tenth", L"last"};
  for (const auto* word : words) {
    if (token.size() == wcslen(word) && StartsWithAscii(token, word, true)) return true;
  }
  return false;
}

// ChapterRank, and whether the line is English; English chapter words also
// start ordinary sentences, so plain text needs a blank line before them.
unsigned Rank(std::wstring_view line, bool& latin) {
  latin = false;
  line = TrimLine(line);
  if (line.empty() || line.size() > MaxChapterLine) return 0;
  // "1. 第一章 ..." is an entry of a contents list, not the chapter itself.
  size_t digits = 0;
  while (digits < line.size() && Digit(line[digits])) ++digits;
  if (digits && digits < line.size() && std::wstring_view(L".)、．").find(line[digits]) != std::wstring_view::npos) return 0;
  // A sentence that happens to start with "第三章" or "Chapter 3" is text.
  if (std::wstring_view(L"。！？，；!?,;").find(line.back()) != std::wstring_view::npos) return 0;

  const auto numbered = [&](size_t at) {   // numerals at `at`, then a boundary
    size_t end = at;
    while (end < line.size() && Numeral(line[end])) ++end;
    return end > at && Boundary(line.substr(end)) ? end : 0;
  };
  if (line[0] == L'第') {
    size_t end = 1;
    while (end < line.size() && Numeral(line[end])) ++end;
    if (end > 1 && end < line.size() && Boundary(line.substr(end + 1))) {
      const wchar_t unit = line[end];
      if (std::wstring_view(L"部卷篇集册").find(unit) != std::wstring_view::npos) return 1;
      if (unit == L'章' || unit == L'回') return 2;
      if (unit == L'节' || unit == L'節') return 3;
    }
  }
  if (line[0] == L'卷' && numbered(1)) return 1;
  static const wchar_t* const named[] = {L"序言", L"序章", L"自序", L"代序", L"前言", L"引子", L"引言", L"楔子",
    L"导言", L"目录", L"目錄", L"尾声", L"尾聲", L"后记", L"後記", L"跋", L"结束语", L"結束語", L"结语", L"附录",
    L"附錄", L"序"};
  for (const auto* word : named) {
    const std::wstring_view name(word);
    if (!line.starts_with(name)) continue;
    size_t end = name.size();
    while (end < line.size() && Numeral(line[end])) ++end;
    if (Boundary(line.substr(end))) return 2;
  }
  for (const auto* ending : {L"（代序）", L"（代跋）", L"(代序)", L"(代跋)"}) {
    if (line.ends_with(ending)) return 2;
  }

  latin = true;
  for (const auto* word : {L"Chapter", L"Part", L"Book"}) {
    const std::wstring_view name(word);
    if (!StartsWithWord(line, name) || line.size() <= name.size() || line[name.size()] != L' ') continue;
    auto rest = line.substr(name.size() + 1);
    const auto token = rest.substr(0, rest.find(L' '));
    // "Chapter 3." is a chapter; "Chapter 3 was written later." is not.
    if (line.back() == L'.' && token.size() < rest.size()) continue;
    if (ChapterNumber(token)) return name == L"Chapter" ? 2 : 1;
  }
  for (const auto* word : {L"Prologue", L"Epilogue", L"Preface", L"Contents", L"Introduction", L"Foreword",
    L"Afterword", L"Appendix"}) {
    const std::wstring_view name(word);
    if (!StartsWithWord(line, name)) continue;
    auto rest = line.substr(name.size());
    if (rest.empty() || rest == L"." || rest == L":") return 2;
    if (name == L"Appendix" && rest.front() == L' ') return 2;
  }
  latin = false;
  return 0;
}

// The number of a chapter line such as "1.“犯强汉者，虽远必诛！”" or
// "12、梦溪拾英", 0 for other lines. Such a line is a chapter only in a run
// numbered 1, 2, 3 (see AddChapterHeadings). The title follows the number
// at once, so a Markdown list item ("1. text") is never one.
unsigned SequenceNumber(std::wstring_view line) {
  if (line.size() > MaxChapterLine) return 0;
  unsigned number = 0;
  size_t at = 0;
  for (; at < line.size() && at < 3 && Digit(line[at]); ++at)
    number = number * 10 + (line[at] >= L'\xff10' ? line[at] - L'\xff10' : line[at] - L'0');
  if (!at || at + 1 >= line.size() || std::wstring_view(L".．、").find(line[at]) == std::wstring_view::npos) return 0;
  const auto title = line.substr(at + 1);
  if (title.front() < 128 || LineSpace(title.front()) || Digit(title.front())) return 0;
  if (std::wstring_view(L"。，；：").find(title.back()) != std::wstring_view::npos) return 0;
  bool latin = false;
  if (Rank(title, latin)) return 0;   // "1.第一章 ..." is an entry of a contents list
  return number;
}

} // namespace

unsigned ChapterRank(std::wstring_view line) {
  bool latin = false;
  return Rank(line, latin);
}

namespace {

struct ChapterLine {
  size_t start, end;      // bytes, without the line end
  unsigned rank;          // 0 for the title
  std::wstring title;
  unsigned number = 0;    // of a numbered chapter, see SequenceNumber
};

// The chapter lines of plain text, as AddChapterHeadings marks them.
// `markdown` is set, and nothing returned, when the text already has a
// Markdown heading, unless `anyText`.
std::vector<ChapterLine> FindChapterLines(std::string_view text, bool& markdown, bool anyText = false) {
  using Line = ChapterLine;
  markdown = false;
  std::vector<Line> found;
  bool fence = false, blankBefore = true, titled = false;
  for (size_t next = 0; next < text.size();) {
    const size_t lineStart = next;
    next = text.find('\n', lineStart);
    if (next == std::string::npos) next = text.size();
    size_t end = next;
    if (end > lineStart && text[end - 1] == '\r') --end;
    ++next;
    const auto line = std::string_view(text).substr(lineStart, end - lineStart);
    size_t indent = 0;
    while (indent < line.size() && indent < 4 && line[indent] == ' ') ++indent;
    const auto body = line.substr(indent);
    if (indent < 4 && (body.starts_with("```") || body.starts_with("~~~"))) fence = !fence;
    if (fence) { blankBefore = false; continue; }
    // A file that already has Markdown headings is left as it is.
    if (indent < 4 && body.starts_with('#')) {
      size_t hashes = 0;
      while (hashes < body.size() && body[hashes] == '#') ++hashes;
      if (hashes <= 6 && (hashes == body.size() || body[hashes] == ' ' || body[hashes] == '\t')) {
        if (!anyText) { markdown = true; return {}; }
        blankBefore = false;
        titled = true;
        continue;
      }
    }
    const bool afterBlank = blankBefore;
    blankBefore = false;
    if (line.size() > MaxChapterLine * 4) { titled = true; continue; }
    std::wstring wide;
    try { wide = FromUtf8(line); } catch (const std::exception&) { titled = true; continue; }
    const auto trimmed = TrimLine(wide);
    if (trimmed.empty()) { blankBefore = true; continue; }
    if (const unsigned number = afterBlank ? SequenceNumber(trimmed) : 0) {
      found.push_back({lineStart, end, 2, std::wstring(trimmed), number});
      titled = true;
      continue;
    }
    bool latin = false;
    const unsigned rank = Rank(trimmed, latin);
    if (rank && (!latin || afterBlank)) found.push_back({lineStart, end, rank, std::wstring(trimmed)});
    else if (!titled && trimmed.size() <= MaxChapterLine) found.push_back({lineStart, end, 0, std::wstring(trimmed)});
    titled = true;
  }
  // Numbered lines are chapters only in a run of at least three, numbered
  // 1, 2, 3 and so on; a new 1 starts another run, and the longest wins, so
  // a short contents list before the chapters does not count.
  std::vector<size_t> run, best;
  for (size_t i = 0; i < found.size(); ++i) {
    if (!found[i].number) continue;
    if (!run.empty() && found[i].number == found[run.back()].number + 1) run.push_back(i);
    else if (found[i].number == 1) run = {i};
    if (run.size() >= best.size()) best = run;
  }
  for (size_t i = found.size(); i-- > 0;) {
    const bool chapter = best.size() >= 3 && std::find(best.begin(), best.end(), i) != best.end();
    if (found[i].number && !chapter) found.erase(found.begin() + static_cast<std::ptrdiff_t>(i));
  }
  // A contents list written as plain lines names each chapter twice; the
  // chapter itself is the last one.
  std::vector<Line> headings;
  for (size_t i = 0; i < found.size(); ++i) {
    const bool repeated = found[i].rank && std::any_of(found.begin() + static_cast<std::ptrdiff_t>(i) + 1, found.end(),
      [&](const Line& later) { return later.rank && later.title == found[i].title; });
    if (!repeated) headings.push_back(std::move(found[i]));
  }
  return headings;
}

} // namespace

std::string AddChapterHeadings(std::string text) {
  using Line = ChapterLine;
  bool markdown = false;
  auto headings = FindChapterLines(text, markdown);
  const auto chapters = std::count_if(headings.begin(), headings.end(), [](const Line& line) { return line.rank != 0; });
  if (chapters < 2) return text;
  const bool title = !headings.empty() && headings.front().rank == 0;
  bool used[4] = {};
  for (const auto& line : headings) used[line.rank] = true;
  std::string result;
  size_t copied = 0;
  for (const auto& line : headings) {
    unsigned level = 1;
    if (line.rank) {
      level = title ? 2 : 1;
      for (unsigned rank = 1; rank < line.rank; ++rank) level += used[rank] ? 1 : 0;
    }
    result.append(text, copied, line.start - copied);
    result += std::string(level, '#') + " " + ToUtf8(line.title);
    copied = line.end;
  }
  result.append(text, copied, std::string::npos);
  return result;
}

// ===================== Links and anchors =======================

std::wstring DecodeUrl(std::wstring_view text) {
  if (text.find(L'%') == std::wstring_view::npos) return std::wstring(text);
  const auto hex = [](char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  // Escapes are decoded as UTF-8 bytes, so %C3%A9 becomes one character.
  const auto bytes = ToUtf8(text);
  std::string decoded;
  for (size_t i = 0; i < bytes.size(); ++i) {
    const int high = i + 2 < bytes.size() && bytes[i] == '%' ? hex(bytes[i + 1]) : -1;
    const int low = high >= 0 ? hex(bytes[i + 2]) : -1;
    if (low >= 0) {
      decoded += static_cast<char>(high * 16 + low);
      i += 2;
    } else decoded += bytes[i];
  }
  const bool valid = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, decoded.data(),
    static_cast<int>(decoded.size()), nullptr, 0) != 0;
  return valid ? FromUtf8(decoded) : std::wstring(text);
}

// Follows the GitHub rule so links written for GitHub, MarkText or VS Code
// land on the same heading: lower case, spaces to '-', punctuation dropped
// except '-' and '_'.
std::wstring Slug(std::wstring_view text) {
  std::wstring result;
  for (const wchar_t ch : text) {
    if (ch == L' ' || ch == L'\t') result += L'-';
    else if (!iswpunct(ch) || ch == L'-' || ch == L'_') result += static_cast<wchar_t>(towlower(ch));
  }
  return result;
}

namespace {

// ===================== Entities and attributes =======================

// Out of range values and lone surrogates become U+FFFD, as CommonMark asks.
std::wstring Codepoint(unsigned value) {
  if (!value || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) value = 0xfffd;
  if (value <= 0xffff) return std::wstring(1, static_cast<wchar_t>(value));
  value -= 0x10000;
  return {static_cast<wchar_t>(0xd800 + (value >> 10)), static_cast<wchar_t>(0xdc00 + (value & 1023))};
}

std::wstring DecodeEntity(std::string_view entity) {
  if (entity.size() > 3 && entity[1] == '#') {
    const bool hex = entity[2] == 'x' || entity[2] == 'X';
    unsigned value = 0;
    for (size_t i = hex ? 3 : 2; i + 1 < entity.size(); ++i) {
      const char ch = entity[i];
      unsigned digit = 99;   // anything >= 16 means not a digit
      if (ch >= '0' && ch <= '9') digit = ch - '0';
      if (hex && ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10;
      if (hex && ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
      const unsigned base = hex ? 16 : 10;
      if (digit >= base || value > (0x10ffff - digit) / base) return L"\ufffd";
      value = value * base + digit;
    }
    return Codepoint(value);
  }
  const ENTITY* found = entity_lookup(entity.data(), entity.size());
  if (!found) return FromUtf8(entity);
  return Codepoint(found->codepoints[0]) +
    (found->codepoints[1] ? Codepoint(found->codepoints[1]) : L"");
}

// MD4C hands attributes (href, src) over as runs of plain text and entities.
std::wstring Attribute(const MD_ATTRIBUTE& attribute) {
  std::wstring result;
  if (!attribute.size) return result;
  for (unsigned i = 0; attribute.substr_offsets[i] < attribute.size; ++i) {
    const auto start = attribute.substr_offsets[i];
    const auto end = attribute.substr_offsets[i + 1];
    const std::string_view text(attribute.text + start, end - start);
    result += attribute.substr_types[i] == MD_TEXT_ENTITY ? DecodeEntity(text) : FromUtf8(text);
  }
  return result;
}

// ===================== Renderer =======================

// The reader's faces, as the RTF font table numbers them.
enum class Face { Text, Code, Strong };

// Advance width of `ch` in `face`, in units of 1/2200 em, for laying tables
// out. RichEdit has no automatic column widths, so the renderer measures the
// cells itself with the same fonts RichEdit draws them in.
int Advance(wchar_t ch, Face face) {
  struct Fonts {
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT fonts[3]{};
    std::vector<int16_t> widths[3];
    std::mutex lock;
    Fonts() {
      const wchar_t* names[] = {L"Segoe UI", L"Consolas", L"Segoe UI Semibold"};
      for (int i = 0; i < 3; ++i) {
        fonts[i] = CreateFontW(-2200, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, names[i]);
        widths[i].assign(0x10000, -1);
      }
    }
    ~Fonts() {
      for (const auto font : fonts) if (font) DeleteObject(font);
      if (dc) DeleteDC(dc);
    }
  };
  static Fonts fonts;
  // East Asian text falls back to a font where it is a full em wide, and an
  // emoji is about an em for its two surrogates.
  if (ch >= 0xd800 && ch <= 0xdfff) return 1100;
  if ((ch >= 0x1100 && ch <= 0x115f) || (ch >= 0x2e80 && ch <= 0xa4cf) || (ch >= 0xac00 && ch <= 0xd7a3) ||
    (ch >= 0xf900 && ch <= 0xfaff) || (ch >= 0xff00 && ch <= 0xff60)) return 2200;
  const auto index = static_cast<int>(face);
  std::lock_guard guard(fonts.lock);
  auto& width = fonts.widths[index][ch];
  if (width < 0) {
    INT measured = 1100;
    if (!fonts.dc || !fonts.fonts[index] || !SelectObject(fonts.dc, fonts.fonts[index]) ||
      !GetCharWidth32W(fonts.dc, ch, ch, &measured)) measured = 1100;
    width = static_cast<int16_t>(std::clamp(measured, 0, 8800));
  }
  return width;
}

// The character at the start of UTF-8 text, 0 for none. Characters beyond
// the BMP come back as a high surrogate, enough to tell their class.
char32_t FirstCharacter(std::string_view text) {
  if (text.empty()) return 0;
  const auto lead = static_cast<unsigned char>(text[0]);
  const size_t length = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
  if (length == 1 || text.size() < length) return lead;
  char32_t value = lead & (0x7f >> length);
  for (size_t i = 1; i < length; ++i) value = value << 6 | (static_cast<unsigned char>(text[i]) & 0x3f);
  return value > 0xffff ? 0xd800 : value;
}

// Chinese, Japanese and Korean characters, written two columns wide and with
// no spaces between words.
bool Wide(char32_t ch) {
  return (ch >= 0x1100 && ch <= 0x115f) || (ch >= 0x2e80 && ch <= 0xa4cf) || (ch >= 0xac00 && ch <= 0xd7a3) ||
    (ch >= 0xf900 && ch <= 0xfaff) || (ch >= 0xfe30 && ch <= 0xfe4f) || (ch >= 0xff00 && ch <= 0xff60) ||
    (ch >= 0xd800 && ch <= 0xdbff);
}

// A line of plain text that starts a paragraph of its own: indented by an
// ideographic space, a tab or two spaces.
bool IndentedLine(std::string_view line) {
  return line.starts_with("\xe3\x80\x80") || line.starts_with('\t') || line.starts_with("  ");
}

// Plain text is hard wrapped when its lines run on to the next at about the
// same width, as Project Gutenberg books do at 70 columns; paragraphs are
// then apart by blank lines. Otherwise each line is a paragraph.
bool HardWrapped(std::string_view text) {
  std::vector<size_t> widths;   // in columns, of each line followed by another line
  size_t previous = 0;          // width of the line before, 0 when blank
  for (size_t start = 0; start < text.size();) {
    auto end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    auto line = text.substr(start, end - start);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
    size_t width = 0;
    for (size_t at = 0; at < line.size();) {
      const auto lead = static_cast<unsigned char>(line[at]);
      const size_t length = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
      width += Wide(FirstCharacter(line.substr(at))) ? 2 : 1;
      at += length;
    }
    auto rest = line;
    while (!rest.empty() && (rest[0] == ' ' || rest[0] == '\t' || rest.starts_with("\xe3\x80\x80")))
      rest.remove_prefix(rest[0] == ' ' || rest[0] == '\t' ? 1 : 3);
    if (rest.empty()) width = 0;    // blank, perhaps with ideographic spaces
    if (previous && width) widths.push_back(previous);
    previous = width;
    start = end + 1;
  }
  if (widths.size() < 8) return false;
  std::sort(widths.begin(), widths.end());
  const size_t limit = widths[widths.size() * 95 / 100];    // the wrap column, give or take a long line
  if (limit > 160) return false;
  const auto full = std::count_if(widths.begin(), widths.end(), [&](size_t width) { return width * 4 >= limit * 3; });
  // Short paragraphs leave many short last lines, but still half the lines
  // or more end right at the wrap column.
  const auto atLimit = std::count_if(widths.begin(), widths.end(), [&](size_t width) { return width + 2 >= limit; });
  return static_cast<size_t>(full) * 4 >= widths.size() * 3 || static_cast<size_t>(atLimit) * 2 >= widths.size();
}

struct List {
  unsigned next;    // number of the next ordered item
  bool ordered;
};

// The widest a column's content wants to be, and the narrowest it can be
// without breaking a word, both in twips.
struct ColumnSize {
  double widest = 0;
  double longestWord = 0;
};

// Receives the MD4C callbacks and writes RTF and the matching plain text side
// by side. The plain text lets the window map headings and links to RichEdit
// character positions without asking RichEdit to parse anything back.
class Renderer {
public:
  Document document;
  int width;                    // text width, twips
  int scale;                    // text size, percent of normal
  const PictureSource& pictures;
  bool paragraph = false;
  bool code = false;
  bool cell = false;
  bool tableHeader = false;
  bool hideText = false;        // inside an image drawn as a picture: its alt text is not shown
  unsigned columns = 0;
  unsigned quoteDepth = 0;
  unsigned strongDepth = 0;
  unsigned codeDepth = 0;       // open inline code spans
  unsigned spanDepth = 0;       // open spans of any kind, each an RTF group
  bool plainText = false;       // a .txt file: lines are paragraphs, see SoftBreak
  bool wrapped = false;         // the plain text is hard wrapped
  size_t textEnd = 0;           // the source offset just past the last text
  // The table being written: its rows go out with a placeholder where the
  // cell definitions belong, filled in once every cell has been measured.
  size_t tableStart = 0;
  std::vector<bool> rowHeaders;
  std::vector<ColumnSize> columnSizes;
  unsigned cellIndex = 0;
  double lineWidth = 0;         // the current cell's line, twips
  double wordWidth = 0;
  double cellWord = 0;          // its longest word so far
  static constexpr char RowPlaceholder = '\x01';
  std::wstring pending;         // ordinary text not yet written, so a :shortcode: split
                                // across MD4C callbacks is still seen whole
  std::wstring codeText;        // the current code block, coloured when it ends
  std::wstring codeLanguage;
  std::vector<List> lists;
  std::wstring prefix;          // bullet or number waiting for the item's first paragraph
  std::vector<size_t> openLinks;
  enum class Image { Link, Picture, Silent };
  std::vector<Image> images;    // open image spans, innermost last
  std::map<std::wstring, unsigned> slugs;   // every slug handed out, with its repeat count
  // Headings cannot nest and nothing else is added to `headings` while one is
  // open, so the pointer stays valid until LeaveBlock clears it.
  Heading* heading = nullptr;
  std::string_view source;      // the whole Markdown, for SourceMark offsets
  const TextFonts* fonts = nullptr;
  unsigned pendingFace = 0;     // the font of `pending`, 0 for the reader's own
  size_t nextRun = 0;           // the first run of `fonts` not yet entered
  std::vector<const FontRun*> runs;   // the runs around the last text, innermost last
  size_t lastOffset = 0;
  bool inFace = false;          // writing a run in a book face
  bool rebind = false;          // a book face was used since the last Chinese character
  int hanFont = -1;             // the font RichEdit gives Chinese characters on its own

  // RichEdit draws Chinese characters the reader's fonts lack in the last
  // Chinese font it met, so after one quote in KaiTi the whole book would
  // be KaiTi. The font it picks for them on its own, asked once.
  static const std::wstring& HanFont() {
    static const std::wstring face = [] {
      std::wstring found;
      if (!LoadLibraryW(L"Msftedit.dll")) return found;
      const HWND edit = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_POPUP | ES_MULTILINE, 0, 0, 10, 10, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
      if (!edit) return found;
      SETTEXTEX set{ST_DEFAULT, CP_ACP};
      SendMessageW(edit, EM_SETTEXTEX, reinterpret_cast<WPARAM>(&set),
        reinterpret_cast<LPARAM>("{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Segoe UI;}}\\f0 \\u20013?}"));
      CHARRANGE range{0, 1};
      SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
      CHARFORMAT2W format{};
      format.cbSize = sizeof format;
      SendMessageW(edit, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
      if (_wcsicmp(format.szFaceName, L"Segoe UI")) found = format.szFaceName;
      DestroyWindow(edit);
      return found;
    }();
    return face;
  }

  static bool IsHan(wchar_t ch) {
    return (ch >= 0x3000 && ch <= 0x303F) || (ch >= 0x3400 && ch <= 0x4DBF) || (ch >= 0x4E00 && ch <= 0x9FFF) ||
      (ch >= 0xF900 && ch <= 0xFAFF) || (ch >= 0xFF00 && ch <= 0xFFEF);
  }

  // Puts the book's faces in the font table, after the reader's three.
  // East Asian faces say so, or RichEdit draws their characters in another font.
  void AddFaces() {
    if (!fonts || fonts->faces.empty()) return;
    const auto end = document.rtf.find("}}");
    if (end == std::string::npos) return;
    std::string table;
    auto faces = fonts->faces;
    if (const auto& han = HanFont(); !han.empty()) {
      hanFont = static_cast<int>(3 + faces.size());
      faces.push_back(han);
    }
    for (size_t i = 0; i < faces.size(); ++i) {
      const auto& face = faces[i];
      table += "{\\f" + std::to_string(3 + i) + "\\fnil\\fcharset" + std::to_string(Charset(face)) + " ";
      for (const wchar_t ch : face) {
        if (ch >= 32 && ch < 127 && ch != L'\\' && ch != L'{' && ch != L'}' && ch != L';') table += static_cast<char>(ch);
        else table += "\\u" + std::to_string(static_cast<int16_t>(ch)) + "?";
      }
      table += ";}";
    }
    document.rtf.insert(end + 1, table);
  }

  static int Charset(const std::wstring& face) {
    const HDC dc = GetDC(nullptr);
    int found = DEFAULT_CHARSET;
    for (const int charset : {GB2312_CHARSET, CHINESEBIG5_CHARSET, SHIFTJIS_CHARSET, HANGUL_CHARSET}) {
      LOGFONTW font{};
      font.lfCharSet = static_cast<BYTE>(charset);
      wcsncpy_s(font.lfFaceName, face.c_str(), _TRUNCATE);
      bool has = false;
      EnumFontFamiliesExW(dc, &font, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM data) {
        *reinterpret_cast<bool*>(data) = true;
        return 0;
      }, reinterpret_cast<LPARAM>(&has), 0);
      if (has) { found = charset; break; }
    }
    ReleaseDC(nullptr, dc);
    return found;
  }

  // The face for the source byte at `offset`, and how far it lasts.
  unsigned FaceAt(size_t offset, size_t& until) {
    until = std::string::npos;
    if (!fonts || fonts->runs.empty()) return 0;
    if (offset < lastOffset) {
      nextRun = 0;
      runs.clear();
    }
    lastOffset = offset;
    const auto& all = fonts->runs;
    while (true) {
      while (!runs.empty() && runs.back()->end <= offset) runs.pop_back();
      if (nextRun < all.size() && all[nextRun].start <= offset) {
        if (all[nextRun].end > offset) runs.push_back(&all[nextRun]);
        ++nextRun;
        continue;
      }
      break;
    }
    if (nextRun < all.size()) until = all[nextRun].start;
    if (!runs.empty()) until = std::min(until, runs.back()->end);
    const unsigned face = runs.empty() ? 0 : runs.back()->face;
    return face <= fonts->faces.size() ? face : 0;
  }

  // Adds ordinary source text to `pending`, starting a new run wherever
  // its font changes.
  void AddText(const char* text, size_t size) {
    if (!fonts || text < source.data() || text + size > source.data() + source.size()) {
      pending += FromUtf8({text, size});
      return;
    }
    size_t offset = static_cast<size_t>(text - source.data());
    const size_t end = offset + size;
    while (offset < end) {
      size_t until = 0;
      const auto face = FaceAt(offset, until);
      const auto stop = std::min(end, std::max(until, offset + 1));
      if (face != pendingFace) {
        Flush();
        pendingFace = face;
      }
      pending += FromUtf8(source.substr(offset, stop - offset));
      offset = stop;
    }
  }

  // Text MD4C made itself (an entity, a break) takes the font of where it is.
  void FaceFor(const char* text) {
    if (!fonts || text < source.data() || text >= source.data() + source.size()) return;
    size_t until = 0;
    const auto face = FaceAt(static_cast<size_t>(text - source.data()), until);
    if (face != pendingFace) {
      Flush();
      pendingFace = face;
    }
  }

  // Writes `text` in the current run's font.
  void WriteFaced(std::wstring_view text) {
    if (!pendingFace || heading || code || codeDepth) {
      Write(text);
      return;
    }
    if (!paragraph && !cell) StartParagraph();
    document.rtf += "{\\f" + std::to_string(2 + pendingFace) + (strongDepth ? "\\b " : " ");
    inFace = true;
    Write(text);
    inFace = false;
    document.rtf += "}";
    rebind = hanFont >= 0;
  }

  // Notes that reader text from here on comes from `text` in the source.
  // Pointers MD4C makes up itself (line breaks, entities it decoded) are not
  // in the source and are skipped.
  void Mark(long position, const char* text) {
    if (text < source.data() || text >= source.data() + source.size()) return;
    const auto offset = static_cast<size_t>(text - source.data());
    auto& marks = document.sources;
    if (!marks.empty()) {
      position = std::max(position, marks.back().position);
      if (offset <= marks.back().offset) return;
      if (position == marks.back().position) { marks.back().offset = offset; return; }
    }
    marks.push_back({position, offset});
  }
  // Colour table, 1 based as RTF numbers it. The palettes are MarkText's
  // Ayu Dark and Ayu Light themes:
  //    1 body text      2 page        3 strong        4 link, H2
  //    5 code fill      6 code text   7 H1 orange     8 H3 green
  //    9 H4 blue       10 H5         11 H6           12 quote text
  //   13 rules, borders              14 emphasis
  // and for code: 15 keyword  16 string  17 comment  18 number
  //               19 function 20 type
  Renderer(int widthTwips, Theme theme, int scalePercent, const PictureSource& source)
    : width(std::clamp(widthTwips, 2400, 30000)), scale(std::clamp(scalePercent, MinTextScale, MaxTextScale)),
      pictures(source) {
    const char* colors = theme == Theme::AyuLight
      ? "{\\colortbl;\\red87\\green95\\blue102;\\red250\\green250\\blue250;"
        "\\red87\\green95\\blue102;\\red57\\green158\\blue230;"
        "\\red240\\green240\\blue240;\\red87\\green95\\blue102;"
        "\\red250\\green141\\blue62;\\red134\\green179\\blue0;"
        "\\red85\\green180\\blue212;\\red163\\green122\\blue204;"
        "\\red240\\green113\\blue113;\\red152\\green157\\blue161;"
        "\\red219\\green219\\blue219;\\red168\\green98\\blue10;"
        "\\red250\\green141\\blue62;\\red118\\green160\\blue0;\\red135\\green140\\blue145;"
        "\\red163\\green122\\blue204;\\red219\\green140\\blue40;\\red57\\green158\\blue230;}"
      : "{\\colortbl;\\red179\\green177\\blue173;\\red10\\green14\\blue20;"
        "\\red230\\green225\\blue207;\\red57\\green186\\blue230;"
        "\\red19\\green23\\blue33;\\red191\\green189\\blue182;"
        "\\red255\\green143\\blue64;\\red194\\green217\\blue76;"
        "\\red89\\green194\\blue255;\\red242\\green150\\blue104;"
        "\\red240\\green113\\blue120;\\red98\\green106\\blue115;"
        "\\red38\\green49\\blue60;\\red255\\green180\\blue84;"
        "\\red255\\green143\\blue64;\\red170\\green217\\blue76;\\red125\\green133\\blue143;"
        "\\red210\\green166\\blue255;\\red255\\green180\\blue84;\\red89\\green194\\blue255;}";
    document.rtf = std::string("{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1"
      "{\\fonttbl{\\f0 Segoe UI;}{\\f1 Consolas;}{\\f2 Segoe UI Semibold;}}") + colors +
      "\\viewkind4" + Scaled("deftab", 400) + "\\paperw" + std::to_string(width) +
      "\\margl0\\margr0\\f0" + Scaled("fs", 24) + "\\cf1 ";
  }

  // An RTF control word with a size at 100 % (half points for \fs, twips
  // otherwise), scaled to the chosen text size. Widths that follow the
  // window, and border weights, are not scaled.
  std::string Scaled(const char* word, int value) const {
    return std::string("\\") + word + std::to_string((value * scale + 50) / 100);
  }

  long Position() const { return static_cast<long>(document.text.size()); }

  // Strong text, table headers and headings use the semibold face rather
  // than bold, which is heavy at reading sizes.
  static constexpr const char* Strong = "\\f2";

  static constexpr int HeadingSizes[] = {44, 38, 34, 30, 28, 26};   // half points, H1 to H6

  // Half points of inline code: a step below the text around it, since
  // Consolas runs larger than Segoe UI at the same size.
  int CodeSize() const { return cell ? 20 : 22; }

  // Adds a written character to the current table cell's measurements.
  void MeasureCell(wchar_t ch) {
    if (ch == L'\v') {
      lineWidth = wordWidth = 0;
      return;
    }
    const auto face = codeDepth ? Face::Code : strongDepth || tableHeader ? Face::Strong : Face::Text;
    const int size = codeDepth ? CodeSize() : 22;
    const double advance = Advance(ch, face) * static_cast<double>(size) * scale / (220.0 * 100);
    lineWidth += advance;
    // RichEdit wraps at spaces and after hyphens.
    if (ch == L' ' || ch == L'\t') wordWidth = 0;
    else {
      wordWidth += advance;
      cellWord = std::max(cellWord, wordWidth);
      if (ch == L'-') wordWidth = 0;
    }
    if (cellIndex < columnSizes.size()) {
      auto& column = columnSizes[cellIndex];
      column.widest = std::max(column.widest, lineWidth);
      column.longestWord = std::max(column.longestWord, cellWord);
    }
  }

  // Column widths for the table just measured, in twips: each column gets
  // what its longest word needs, and the room left over goes to the columns
  // in proportion to how much more they want, as browsers lay tables out.
  // A table whose content fits is only as wide as it needs to be. When even
  // the longest words don't fit, short columns keep theirs and only the
  // columns with the longest words are cut to a common width, breaking
  // their words, rather than squeezing every column alike.
  std::vector<long> ColumnWidths() const {
    const double available = width - 100.0;
    constexpr double padding = 260;     // \trgaph on both sides, borders and some slack
    const double floor = 400, ceiling = available / 2;
    std::vector<double> narrowest, widest;
    double totalNarrowest = 0, totalWidest = 0;
    for (const auto& column : columnSizes) {
      const double low = std::clamp(column.longestWord + padding, floor, std::max(floor, ceiling));
      narrowest.push_back(low);
      totalNarrowest += low;
    }
    if (totalNarrowest > available) {
      auto sorted = narrowest;
      std::sort(sorted.begin(), sorted.end());
      double rest = available, cap = 0;
      for (size_t i = 0; i < sorted.size(); ++i) {
        const auto left = static_cast<double>(sorted.size() - i);
        if (sorted[i] * left > rest) {
          cap = rest / left;
          break;
        }
        rest -= sorted[i];
      }
      totalNarrowest = 0;
      for (auto& low : narrowest) totalNarrowest += low = std::min(low, cap);
    }
    for (size_t i = 0; i < columnSizes.size(); ++i) {
      widest.push_back(std::max(columnSizes[i].widest + padding, narrowest[i]));
      totalWidest += widest.back();
    }
    std::vector<long> result;
    for (size_t i = 0; i < columnSizes.size(); ++i) {
      double size = widest[i];
      if (totalWidest > available) {
        size = totalNarrowest >= available
          ? available * narrowest[i] / totalNarrowest
          : narrowest[i] + (widest[i] - narrowest[i]) * (available - totalNarrowest) / (totalWidest - totalNarrowest);
      }
      result.push_back(static_cast<long>(size));
    }
    return result;
  }

  // Puts each row's cell definitions in place of its placeholder.
  void FinishTable() {
    const auto widths = ColumnWidths();
    std::string definitions[2];
    for (int header = 0; header < 2; ++header) {
      long edge = 0;
      for (const auto size : widths) {
        edge += size;
        definitions[header] += "\\clbrdrt\\brdrs\\brdrw10\\brdrcf13"
          "\\clbrdrl\\brdrs\\brdrw10\\brdrcf13"
          "\\clbrdrb\\brdrs\\brdrw10\\brdrcf13"
          "\\clbrdrr\\brdrs\\brdrw10\\brdrcf13\\clcbpat" +
          std::to_string(header ? 5 : 2) + "\\cellx" + std::to_string(edge);
      }
    }
    std::string table;
    table.reserve(document.rtf.size() - tableStart + rowHeaders.size() * definitions[0].size());
    size_t row = 0;
    for (size_t at = tableStart; at < document.rtf.size(); ++at) {
      const char ch = document.rtf[at];
      if (ch != RowPlaceholder) table += ch;
      else table += definitions[row < rowHeaders.size() && rowHeaders[row++] ? 1 : 0];
    }
    document.rtf.replace(tableStart, std::string::npos, table);
  }

  void EndParagraph() {
    if (!paragraph) return;
    document.rtf += "\\par\n";
    document.text += L'\r';
    paragraph = false;
  }

  void StartParagraph(const std::string& style = {}) {
    EndParagraph();
    // \sa space after and \sl line spacing are twips; 340 is about 1.4 lines
    // of 12 pt text.
    document.rtf += "\\pard\\plain\\f0" + Scaled("fs", 24) + "\\cf1" + Scaled("sa", 150) + Scaled("sl", 340) + "\\slmult0";
    const int indent = static_cast<int>(lists.size()) * 320 + static_cast<int>(quoteDepth) * 280;
    if (indent) document.rtf += Scaled("li", indent);
    if (quoteDepth) document.rtf += "\\cf12\\brdrl\\brdrs\\brdrw18\\brdrcf13" + Scaled("brsp", 100);
    // Hanging indent, so a wrapped list item lines up after its bullet.
    if (!prefix.empty()) document.rtf += Scaled("fi", -240) + Scaled("tx", indent);
    document.rtf += style + " ";
    paragraph = true;
    if (!prefix.empty()) {
      const auto marker = std::move(prefix);
      prefix.clear();
      Write(marker);
    }
  }

  void Write(std::wstring_view text) {
    if (!paragraph && !cell) StartParagraph();
    for (const wchar_t ch : text) {
      if (heading) heading->title += ch == L'\n' ? L' ' : ch;
      if (ch == L'\r') continue;
      if (cell) MeasureCell(ch == L'\n' ? L'\v' : ch);
      // \v is RichEdit's soft line break, a new line inside the same paragraph.
      if (ch == L'\n' || ch == L'\v') {
        document.rtf += "\\line ";
        document.text += L'\v';
      } else if (ch == L'\t') {
        document.rtf += "\\tab ";
        document.text += ch;
      } else {
        if (ch == L'\\' || ch == L'{' || ch == L'}') document.rtf += '\\';
        const bool bind = rebind && !inFace && IsHan(ch);
        if (bind) {
          document.rtf += "{\\f" + std::to_string(hanFont) + " ";
          rebind = false;
        }
        if (ch >= 32 && ch < 127) document.rtf += static_cast<char>(ch);
        // RTF takes \u as a signed 16 bit value, and "?" is the fallback a
        // non-Unicode reader would show. Surrogate pairs go out as two \u.
        else document.rtf += "\\u" + std::to_string(static_cast<int16_t>(ch)) + "?";
        if (bind) document.rtf += "}";
        document.text += ch;
      }
    }
  }

  void Flush() {
    if (pending.empty()) return;
    const auto text = ReplaceEmoji(pending);
    pending.clear();
    WriteFaced(text);
  }

  std::string CodeStyle() const {
    return "\\f1" + Scaled("fs", 22) + "\\cf6\\cbpat5" + Scaled("sb", 100) + Scaled("sa", 160) +
      Scaled("sl", 300) + Scaled("li", 180) + Scaled("ri", 180);
  }

  // Writes a code block's text in its language's colours. The characters are
  // exactly those of the plain block, so positions are not affected.
  void WriteCode(std::wstring_view language, std::wstring_view text) {
    // Colour table entry by Token; 0 keeps the block's own colour.
    static constexpr int colors[] = {0, 15, 16, 17, 18, 19, 20, 16, 11};
    size_t at = 0;
    for (const auto& span : Highlight(language, text)) {
      const auto piece = text.substr(at, span.length);
      at += span.length;
      const int color = colors[static_cast<int>(span.token)];
      if (!color) {
        Write(piece);
        continue;
      }
      document.rtf += "{\\cf" + std::to_string(color) + " ";
      Write(piece);
      document.rtf += "}";
    }
  }

  void CodeBlock(std::wstring_view language, std::wstring_view text) {
    StartParagraph(CodeStyle());
    WriteCode(language, text);
    EndParagraph();
  }

  // Draws an image where its alt text would be. A picture follows the text
  // size like everything else (100 % shows one image pixel per 96 dpi
  // pixel), but is never wider than the column it sits in. A title of
  // "em:WxH" (see PictureEmTitle) sizes it to the text around it instead.
  // RichEdit holds it as one object character, U+FFFC.
  bool EmbedPicture(const std::wstring& target, std::wstring_view title) {
    if (!pictures) return false;
    const Picture* picture = pictures(target);
    if (!picture || !picture->width || !picture->height || picture->hex.empty()) return false;
    const long long indent = static_cast<long long>(lists.size()) * 320 + static_cast<long long>(quoteDepth) * 280;
    long long room = cell ? (width - 100) / std::max(columns, 1u) - 200 : width - indent * scale / 100;
    room = std::max(room, 300LL);
    long long goalWidth = picture->width * 15LL * scale / 100;
    long long goalHeight = picture->height * 15LL * scale / 100;
    double emWidth = 0, emHeight = 0;
    if (title.starts_with(PictureEmTitle) && swscanf_s(std::wstring(title.substr(PictureEmTitle.size())).c_str(),
      L"%lfx%lf", &emWidth, &emHeight) == 2 && emWidth >= 0 && emHeight >= 0 && emWidth <= 50 && emHeight <= 50 &&
      (emWidth > 0 || emHeight > 0)) {
      // One em is the font size: half points times 10 is twips.
      const int halfPoints = heading ? HeadingSizes[heading->level - 1] : cell ? 22 : 24;
      const double em = halfPoints * 10.0 * scale / 100;
      if (emHeight > 0) {
        goalHeight = std::llround(emHeight * em);
        goalWidth = emWidth > 0 ? std::llround(emWidth * em) : goalHeight * picture->width / picture->height;
      } else {
        goalWidth = std::llround(emWidth * em);
        goalHeight = goalWidth * picture->height / picture->width;
      }
    }
    if (goalWidth > room) {
      goalHeight = goalHeight * room / goalWidth;
      goalWidth = room;
    }
    if (cell && cellIndex < columnSizes.size()) {
      // A picture is one unbreakable word.
      lineWidth += static_cast<double>(goalWidth);
      wordWidth += static_cast<double>(goalWidth);
      cellWord = std::max(cellWord, wordWidth);
      auto& column = columnSizes[cellIndex];
      column.widest = std::max(column.widest, lineWidth);
      column.longestWord = std::max(column.longestWord, cellWord);
    }
    document.rtf += std::string("{\\pict") + (picture->jpeg ? "\\jpegblip" : "\\pngblip") +
      "\\picw" + std::to_string(picture->width) + "\\pich" + std::to_string(picture->height) +
      "\\picwgoal" + std::to_string(std::max(goalWidth, 15LL)) + "\\pichgoal" + std::to_string(std::max(goalHeight, 15LL)) +
      "\n" + picture->hex + "}";
    document.text += L'\uFFFC';
    return true;
  }

  void EnterBlock(MD_BLOCKTYPE type, void* detail) {
    Flush();
    switch (type) {
      case MD_BLOCK_QUOTE: EndParagraph(); ++quoteDepth; break;
      case MD_BLOCK_UL: lists.push_back({1, false}); break;
      case MD_BLOCK_OL: lists.push_back({static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start, true}); break;
      case MD_BLOCK_LI: {
        EndParagraph();
        const auto* item = static_cast<MD_BLOCK_LI_DETAIL*>(detail);
        if (item->is_task) prefix = item->task_mark == ' ' ? L"\u2610\t" : L"\u2611\t";
        else if (!lists.empty() && lists.back().ordered) prefix = std::to_wstring(lists.back().next++) + L".\t";
        else prefix = L"\u2022\t";
        break;
      }
      case MD_BLOCK_P: StartParagraph(); break;
      case MD_BLOCK_H: {
        const auto level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
        const int colors[] = {7, 4, 8, 9, 10, 11};      // colour table entries
        StartParagraph(Scaled("sb", 260) + Scaled("sa", 160) + "\\keepn" + Strong + Scaled("fs", HeadingSizes[level - 1]) +
          "\\cf" + std::to_string(colors[level - 1]));
        document.headings.push_back({{}, {}, level, Position(), Position()});
        heading = &document.headings.back();
        break;
      }
      case MD_BLOCK_CODE:
        StartParagraph(CodeStyle());
        code = true;
        codeText.clear();
        codeLanguage = Attribute(static_cast<MD_BLOCK_CODE_DETAIL*>(detail)->lang);
        break;
      case MD_BLOCK_HR:
        StartParagraph("\\cf13");
        Write(L"\u2014\u2014\u2014\u2014\u2014\u2014\u2014\u2014\u2014\u2014");
        EndParagraph();
        break;
      case MD_BLOCK_TABLE:
        EndParagraph();
        columns = static_cast<MD_BLOCK_TABLE_DETAIL*>(detail)->col_count;
        tableStart = document.rtf.size();
        rowHeaders.clear();
        columnSizes.assign(columns, {});
        break;
      case MD_BLOCK_TR:
        // The cell definitions take the placeholder's place when the table
        // ends (FinishTable). 100 twips are kept back for the cell gaps.
        // RichEdit stores a row as U+FFF9 CR, each cell ended by U+0007,
        // U+FFFB CR.
        document.rtf += std::string("\\trowd\\trgaph100\\trleft0") + RowPlaceholder;
        document.text += L"\uFFF9\r";
        rowHeaders.push_back(tableHeader);
        cellIndex = 0;
        break;
      case MD_BLOCK_THEAD: tableHeader = true; break;
      case MD_BLOCK_TH:
      case MD_BLOCK_TD: {
        cell = true;
        lineWidth = wordWidth = cellWord = 0;
        document.rtf += "{\\pard\\intbl\\f0" + Scaled("fs", 22) + "\\cf1" + Scaled("sa", 80) + Scaled("sb", 80) +
          Scaled("sl", 300) + " ";
        if (type == MD_BLOCK_TH) document.rtf += std::string(Strong) + "\\cf3 ";
        const auto align = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
        if (align == MD_ALIGN_CENTER) document.rtf += "\\qc ";
        if (align == MD_ALIGN_RIGHT) document.rtf += "\\qr ";
        break;
      }
      default: break;
    }
  }

  void LeaveBlock(MD_BLOCKTYPE type) {
    Flush();
    switch (type) {
      case MD_BLOCK_H: {
        // Repeated titles get -1, -2 and so on, as GitHub numbers them. A
        // number that collides with a real title ("A", "A-1", "A") moves on
        // to the next free one, so every anchor is unique.
        const auto base = Slug(heading->title);
        auto slug = base;
        if (slugs.contains(slug)) {
          auto& repeat = slugs[base];
          do slug = base + L"-" + std::to_wstring(++repeat);
          while (slugs.contains(slug));
        }
        slugs.emplace(slug, 0);
        heading->slug = slug;
        heading = nullptr;
        EndParagraph();
        break;
      }
      case MD_BLOCK_P:
      case MD_BLOCK_LI: EndParagraph(); prefix.clear(); break;
      case MD_BLOCK_CODE:
        WriteCode(codeLanguage, codeText);
        codeText.clear();
        EndParagraph();
        code = false;
        break;
      case MD_BLOCK_QUOTE: EndParagraph(); --quoteDepth; break;
      case MD_BLOCK_UL:
      case MD_BLOCK_OL: EndParagraph(); lists.pop_back(); break;
      case MD_BLOCK_THEAD: tableHeader = false; break;
      case MD_BLOCK_TH:
      case MD_BLOCK_TD:
        document.rtf += "\\cell}";
        document.text += L'\a';
        cell = false;
        ++cellIndex;
        break;
      case MD_BLOCK_TR:
        document.rtf += "\\row\n";
        document.text += L"\uFFFB\r";
        break;
      case MD_BLOCK_TABLE:
        FinishTable();
        document.rtf += "\\pard\\par ";
        document.text += L'\r';
        break;
      default: break;
    }
  }

  void EnterSpan(MD_SPANTYPE type, void* detail) {
    Flush();
    if (!paragraph && !cell) StartParagraph();
    ++spanDepth;
    document.rtf += "{";
    switch (type) {
      case MD_SPAN_EM: document.rtf += "\\i\\cf14 "; break;
      case MD_SPAN_STRONG: ++strongDepth; document.rtf += std::string(Strong) + "\\cf3 "; break;
      case MD_SPAN_DEL: document.rtf += "\\strike "; break;
      case MD_SPAN_CODE: ++codeDepth; document.rtf += "\\f1" + Scaled("fs", CodeSize()) + "\\cf6\\highlight5 "; break;
      case MD_SPAN_A: {
        const auto& href = static_cast<MD_SPAN_A_DETAIL*>(detail)->href;
        openLinks.push_back(document.links.size());
        document.links.push_back({Attribute(href), Position(), 0, {}});
        document.rtf += "\\ul\\cf4 ";
        break;
      }
      case MD_SPAN_IMG: {
        // An image inside the alt text of a picture is not shown at all.
        if (hideText) {
          images.push_back(Image::Silent);
          break;
        }
        // A picture the source can supply is drawn inline; anything else
        // (a remote URL, a missing file) becomes a link labelled with the
        // alt text that opens the picture in the default viewer. Either
        // way the image is a link, so clicking a picture opens it too.
        const auto& src = static_cast<MD_SPAN_IMG_DETAIL*>(detail)->src;
        const auto target = Attribute(src);
        const long at = Position();
        openLinks.push_back(document.links.size());
        document.links.push_back({target, Position(), 0, {}});
        if (EmbedPicture(target, Attribute(static_cast<MD_SPAN_IMG_DETAIL*>(detail)->title))) {
          // A drawn picture shows no text to mark; its target stands in, so
          // a place in a picture-only paragraph can still be found.
          Mark(at, src.text);
          images.push_back(Image::Picture);
          hideText = true;
          break;
        }
        images.push_back(Image::Link);
        document.rtf += "\\ul\\cf4 ";
        Write(L"[Image: ");
        break;
      }
      default: break;
    }
  }

  void LeaveSpan(MD_SPANTYPE type) {
    Flush();
    if (spanDepth) --spanDepth;
    if (type == MD_SPAN_STRONG && strongDepth) --strongDepth;
    if (type == MD_SPAN_CODE && codeDepth) --codeDepth;
    if (type == MD_SPAN_IMG) {
      const auto image = images.back();
      images.pop_back();
      if (image == Image::Silent) {
        document.rtf += "}";
        return;
      }
      if (image == Image::Picture) hideText = false;
      else Write(L"]");
    }
    if (type == MD_SPAN_A || type == MD_SPAN_IMG) {
      auto& link = document.links[openLinks.back()];
      link.end = Position();
      link.label = document.text.substr(link.start, link.end - link.start);
      link.sourceStart = link.start;
      openLinks.pop_back();
    }
    document.rtf += "}";
  }

  // A line break inside a paragraph. In Markdown it is a space, as is a line
  // of hard-wrapped plain text; other plain text keeps each line a paragraph,
  // as do indented lines. Lines joined from Chinese text get no space.
  void SoftBreak() {
    if (!plainText) {
      Write(L" ");
      return;
    }
    const auto end = source.find('\n', std::min(textEnd, source.size()));
    const auto line = end == std::string_view::npos ? std::string_view{} : source.substr(end + 1);
    // A span is an RTF group, so a paragraph cannot end inside one.
    if ((!wrapped || IndentedLine(line)) && paragraph && !heading && !cell && !spanDepth && !inFace) {
      StartParagraph();
      return;
    }
    const auto first = line.find_first_not_of(" \t");
    if (first != std::string_view::npos && !document.text.empty() && Wide(document.text.back()) &&
      Wide(FirstCharacter(line.substr(first)))) return;
    Write(L" ");
  }
};

// YAML front matter: "---" alone on the first line, closed by a "---" or
// "..." line. Returns the offset where the Markdown body starts, 0 when
// there is no front matter; `yaml` gets the lines in between.
size_t FrontMatter(std::string_view markdown, std::string_view& yaml) {
  const auto lineEnd = [&](size_t from) {
    const auto end = markdown.find('\n', from);
    return end == std::string_view::npos ? markdown.size() : end;
  };
  const auto line = [&](size_t from, size_t to) {
    auto text = markdown.substr(from, to - from);
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
  };
  const auto first = lineEnd(0);
  if (line(0, first) != "---") return 0;
  for (size_t at = first + 1; at < markdown.size();) {
    const auto end = lineEnd(at);
    const auto text = line(at, end);
    if (text == "---" || text == "...") {
      yaml = markdown.substr(first + 1, at - first - 1);
      return std::min(end + 1, markdown.size());
    }
    at = end + 1;
  }
  return 0;
}

}

// ===================== Public entry =======================

size_t SourceOffset(const Document& document, std::string_view markdown, long position) {
  const auto& marks = document.sources;
  const auto after = std::upper_bound(marks.begin(), marks.end(), position,
    [](long value, const SourceMark& mark) { return value < mark.position; });
  if (after == marks.begin()) return 0;
  const auto& mark = *std::prev(after);
  // Walks on through the run, one reader character per source character,
  // but never past the end of its line: markup and entities can make the
  // two differ, and the line is what matters most.
  size_t offset = std::min(mark.offset, markdown.size());
  for (long left = position - mark.position; left > 0 && offset < markdown.size(); ) {
    const auto byte = static_cast<unsigned char>(markdown[offset]);
    if (byte == '\r' || byte == '\n') break;
    size_t length = 1;
    while (offset + length < markdown.size() && (static_cast<unsigned char>(markdown[offset + length]) & 0xc0) == 0x80) ++length;
    left -= byte >= 0xf0 ? 2 : 1;
    offset += length;
  }
  return offset;
}

SourcePlace LocateSource(std::string_view markdown, size_t offset) {
  SourcePlace place;
  offset = std::min(offset, markdown.size());
  for (size_t i = 0; i < offset; ++i) {
    const auto byte = static_cast<unsigned char>(markdown[i]);
    if (byte == '\r' || byte == '\n') {
      const bool pair = byte == '\r' && i + 1 < markdown.size() && markdown[i + 1] == '\n';
      if (pair && i + 1 < offset) ++i;
      else if (pair) break;         // the offset is between CR and LF; stay on this line
      place.richEditOffset += 1;
      place.editOffset += pair ? 2 : 1;
      ++place.line;
      place.column = 1;
      continue;
    }
    if ((byte & 0xc0) == 0x80) continue;           // UTF-8 continuation byte
    const long units = byte >= 0xf0 ? 2 : 1;        // beyond the BMP: a surrogate pair
    place.richEditOffset += units;
    place.editOffset += units;
    place.column += static_cast<size_t>(units);
  }
  return place;
}

Document RenderMarkdown(std::string_view markdown, int widthTwips, Theme theme, int scalePercent,
  const PictureSource& pictures, const TextFonts* fonts, bool plainText) {
  if (markdown.size() > std::numeric_limits<MD_SIZE>::max()) throw std::runtime_error("Markdown is too large.");
  Renderer renderer(widthTwips, theme, scalePercent, pictures);
  renderer.source = markdown;
  renderer.fonts = fonts;
  renderer.plainText = plainText;
  renderer.wrapped = plainText && HardWrapped(markdown);
  renderer.AddFaces();
  // Front matter is metadata for static site generators and note apps, not
  // part of the text; it is shown as a YAML block, as MarkText does, rather
  // than read as a rule and a heading.
  std::string_view yaml;
  if (const auto body = FrontMatter(markdown, yaml)) {
    if (!yaml.empty()) {
      renderer.Mark(renderer.Position(), yaml.data());
      renderer.CodeBlock(L"yaml", FromUtf8(yaml));
    }
    markdown.remove_prefix(body);
  }
  MD_PARSER parser{};
  parser.flags = MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS |
    MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_NOHTML;   // GitHub flavour, minus raw HTML
  parser.enter_block = [](MD_BLOCKTYPE type, void* detail, void* context) {
    static_cast<Renderer*>(context)->EnterBlock(type, detail); return 0;
  };
  parser.leave_block = [](MD_BLOCKTYPE type, void*, void* context) {
    static_cast<Renderer*>(context)->LeaveBlock(type); return 0;
  };
  parser.enter_span = [](MD_SPANTYPE type, void* detail, void* context) {
    static_cast<Renderer*>(context)->EnterSpan(type, detail); return 0;
  };
  parser.leave_span = [](MD_SPANTYPE type, void*, void* context) {
    static_cast<Renderer*>(context)->LeaveSpan(type); return 0;
  };
  parser.text = [](MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* context) {
    auto& output = *static_cast<Renderer*>(context);
    if (text >= output.source.data() && text < output.source.data() + output.source.size())
      output.textEnd = static_cast<size_t>(text - output.source.data()) + size;
    if (output.hideText) return 0;
    if (output.code) {
      output.Mark(output.Position() + static_cast<long>(output.codeText.size()), text);
      output.codeText += type == MD_TEXT_NULLCHAR ? std::wstring(L"\ufffd") : FromUtf8({text, size});
      return 0;
    }
    if (type == MD_TEXT_NORMAL) {
      output.Mark(output.Position() + static_cast<long>(output.pending.size()), text);
      output.AddText(text, size);
      return 0;
    }
    output.FaceFor(text);
    output.Flush();
    output.Mark(output.Position(), text);
    if (type == MD_TEXT_SOFTBR) output.SoftBreak();
    else if (type == MD_TEXT_BR) output.Write(L"\v");
    else if (type == MD_TEXT_NULLCHAR) output.Write(L"\ufffd");
    else if (type == MD_TEXT_ENTITY) output.WriteFaced(DecodeEntity({text, size}));
    else output.WriteFaced(FromUtf8({text, size}));
    return 0;
  };
  const int result = md_parse(markdown.data(), static_cast<MD_SIZE>(markdown.size()), &parser, &renderer);
  if (result) {
    throw std::runtime_error("Markdown parsing failed.");
  }
  renderer.Flush();
  renderer.EndParagraph();
  renderer.document.rtf += "}";
  return std::move(renderer.document);
}

std::wstring DecodeHtmlEntity(std::string_view entity) { return DecodeEntity(entity); }

// ===================== Plain text books as Markdown =======================

namespace {

constexpr unsigned ContentsEntry = 1;   // in BookLevels: a line of a contents list
constexpr unsigned Subtitle = 100;      // the subtitle of the heading above

bool ClauseEnd(wchar_t ch) { return std::wstring_view(L"。，；：,;:.").find(ch) != std::wstring_view::npos; }

// The last character but closing quotes: "“好。”" ends a sentence.
wchar_t LastMark(std::wstring_view line) {
  while (line.size() > 1 && std::wstring_view(L"”’」』\"'）)").find(line.back()) != std::wstring_view::npos)
    line.remove_suffix(1);
  return line.empty() ? 0 : line.back();
}

// Without a leading "12." or "12、".
std::wstring_view WithoutNumber(std::wstring_view line) {
  size_t at = 0;
  while (at < line.size() && at < 3 && Digit(line[at])) ++at;
  if (at && at + 1 < line.size() && std::wstring_view(L".．、)）").find(line[at]) != std::wstring_view::npos)
    return TrimLine(line.substr(at + 1));
  return line;
}

// The length of a part number at the end, "(2)" or "（下）", else 0.
size_t PartSuffix(std::wstring_view line) {
  if (line.empty() || (line.back() != L')' && line.back() != L'）')) return 0;
  const auto open = line.find_last_of(L"(（");
  if (open == std::wstring_view::npos || open == 0) return 0;
  const auto inner = line.substr(open + 1, line.size() - open - 2);
  if (inner.empty() || inner.size() > 3) return 0;
  const bool part = std::all_of(inner.begin(), inner.end(), [](wchar_t ch) {
    return Numeral(ch) || std::wstring_view(L"上中下续續").find(ch) != std::wstring_view::npos;
  });
  return part ? line.size() - open : 0;
}

// A title of a contents list without its number and part.
std::wstring ContentsTitle(std::wstring_view line) {
  line = WithoutNumber(TrimLine(line));
  if (const size_t part = PartSuffix(line)) line = TrimLine(line.substr(0, line.size() - part));
  return std::wstring(line);
}

// The number at the start of `text` (12, １２ or 十二, up to 999) and its
// length, 0 when there is none.
size_t ParseNumber(std::wstring_view text, unsigned& value, bool& chinese) {
  value = 0;
  chinese = false;
  size_t at = 0;
  if (!text.empty() && Digit(text[0])) {
    while (at < text.size() && Digit(text[at])) {
      value = value * 10 + (text[at] >= L'\xff10' ? text[at] - L'\xff10' : text[at] - L'0');
      if (++at > 3) return 0;
    }
    return at;
  }
  static constexpr std::wstring_view units = L"一二三四五六七八九";
  unsigned total = 0, current = 0;
  for (; at < text.size() && at < 6; ++at) {
    const wchar_t ch = text[at];
    if (ch == L'〇' || ch == L'零') current = 0;
    else if (ch == L'两') current = 2;
    else if (const auto unit = units.find(ch); unit != std::wstring_view::npos) current = static_cast<unsigned>(unit) + 1;
    else if (ch == L'十') { total += (current ? current : 1) * 10; current = 0; }
    else if (ch == L'百') { total += (current ? current : 1) * 100; current = 0; }
    else break;
  }
  value = total + current;
  chinese = true;
  return value ? at : 0;
}

// The heading level of each line of a book (0 for text, ContentsEntry for
// a line of its contents list), from the whole text: chapter lines as
// AddChapterHeadings finds them, the titles of a contents list where they
// come again, and series of short lines numbered 1, 2, 3 after the same
// words ("煮酒论英雄之一", "之二", ...). `eligible` limits the lines that may
// become headings.
std::vector<unsigned> BookLevels(std::string_view text, const std::vector<std::wstring>& lines,
  const std::vector<size_t>& starts, bool wrapped, const std::vector<bool>& eligible) {
  const size_t count = lines.size();
  std::vector<unsigned> levels(count, 0);
  std::vector<bool> afterBlank(count, true);
  for (size_t i = 1; i < count; ++i) afterBlank[i] = TrimLine(lines[i - 1]).empty();
  const auto free = [&](size_t i) { return eligible[i] && !levels[i]; };

  // A contents list: three or more short lines in a row in the first third
  // of the book, whose titles come again later on lines of their own; a
  // title that comes again ("(2)", "（下）") is a part of that chapter.
  // Hard wrapped text has rows of short lines anywhere, so it is skipped.
  bool contents = false;
  if (!wrapped) {
    const auto entry = [&](size_t i) {
      const auto line = TrimLine(lines[i]);
      return eligible[i] && !line.empty() && line.size() <= MaxChapterLine && !ClauseEnd(LastMark(line));
    };
    size_t bestStart = 0, bestEnd = 0;
    for (size_t i = 0; i < std::max<size_t>(count / 3, 1) && i < count;) {
      if (!entry(i)) { ++i; continue; }
      size_t end = i;
      while (end < count && entry(end)) ++end;
      if (end - i > bestEnd - bestStart) { bestStart = i; bestEnd = end; }
      i = end;
    }
    if (bestEnd - bestStart >= 3) {
      std::vector<std::wstring> titles;
      for (size_t i = bestStart; i < bestEnd; ++i) {
        auto title = ContentsTitle(lines[i]);
        if (title.size() >= 2 && std::find(titles.begin(), titles.end(), title) == titles.end()) titles.push_back(title);
      }
      std::vector<std::pair<size_t, size_t>> matches;   // line, title
      std::vector<bool> matched(titles.size());
      for (size_t i = bestEnd; i < count; ++i) {
        const auto line = TrimLine(lines[i]);
        if (!eligible[i] || line.empty() || line.size() > 60 || ClauseEnd(LastMark(line))) continue;
        const auto key = WithoutNumber(line);
        size_t best = titles.size();
        for (size_t t = 0; t < titles.size(); ++t) {
          if (!key.starts_with(titles[t])) continue;
          const auto rest = key.substr(titles[t].size());
          if (!rest.empty() && !LineSpace(rest.front()) && rest.front() != L'(' && rest.front() != L'（') continue;
          if (best == titles.size() || titles[t].size() > titles[best].size()) best = t;
        }
        if (best == titles.size()) continue;
        matches.emplace_back(i, best);
        matched[best] = true;
      }
      const auto found = static_cast<size_t>(std::count(matched.begin(), matched.end(), true));
      if (found >= 3 && found * 3 >= titles.size()) {
        contents = true;
        for (size_t i = bestStart; i < bestEnd; ++i) levels[i] = ContentsEntry;
        std::vector<bool> seen(titles.size());
        for (const auto& [line, title] : matches) {
          levels[line] = seen[title] ? 3 : 2;
          seen[title] = true;
        }
      }
    }
  }

  // Chapter lines (第一章, 序言, Chapter 3, a numbered run).
  {
    bool markdown = false;
    const auto found = FindChapterLines(text, markdown, true);
    bool volumes = false;
    for (const auto& line : found) volumes = volumes || line.rank == 1;
    for (const auto& line : found) {
      if (!line.rank) continue;
      const auto i = static_cast<size_t>(std::upper_bound(starts.begin(), starts.end(), line.start) - starts.begin()) - 1;
      if (i < count && free(i)) levels[i] = line.rank == 1 ? 2 : line.rank + (volumes ? 1 : 0);
    }
  }

  // A named part spaced out: "前 言".
  for (size_t i = 0; i < count; ++i) {
    const auto line = TrimLine(lines[i]);
    if (!free(i) || line.size() > 10 || line.find_first_of(L" \x3000") == std::wstring_view::npos) continue;
    if (wrapped && !afterBlank[i]) continue;
    std::wstring joined;
    for (const wchar_t ch : line) if (!LineSpace(ch)) joined += ch;
    bool latin = false;
    if (Rank(joined, latin) && !latin) levels[i] = 2;
  }

  // Series: short lines that number the same words 1, 2, 3, at least three,
  // spread through the book rather than a list. When a contents list gave
  // the chapters, a series is the sections of one ("大战之一").
  struct Candidate {
    size_t line;
    unsigned value;
    std::wstring label;   // the words and the number, "煮酒论英雄之三"
  };
  std::map<std::wstring, std::vector<Candidate>> series;
  const auto shortLine = [&](size_t i) {
    const auto line = TrimLine(lines[i]);
    return free(i) && !line.empty() && line.size() <= 50 && !ClauseEnd(LastMark(line)) && (afterBlank[i] || !wrapped);
  };
  for (size_t i = 0; i < count; ++i) {
    if (!shortLine(i)) continue;
    const auto line = TrimLine(lines[i]);
    bool latin = false;
    if (Rank(line, latin)) continue;
    for (size_t at = 0; at < line.size() && at <= 15; ++at) {
      if (std::wstring_view(L"。，；：！？,;!?").find(line[at]) != std::wstring_view::npos) break;
      if (!Numeral(line[at]) || (at && Numeral(line[at - 1]))) continue;
      unsigned value = 0;
      bool chinese = false;
      const size_t length = ParseNumber(line.substr(at), value, chinese);
      if (!length || !value) continue;
      const wchar_t next = at + length < line.size() ? line[at + length] : 0;
      if (next < 128 && (iswalnum(next) || next == L'%')) continue;
      if (std::wstring_view(L"年月日号岁%").find(next) != std::wstring_view::npos && next) continue;
      if (!at && chinese && std::wstring_view(L"、.．　 ").find(next) == std::wstring_view::npos) continue;
      std::wstring key;   // "追捕 （" and "追捕（" are one series
      for (const wchar_t ch : line.substr(0, at)) if (!LineSpace(ch)) key += ch;
      series[key].push_back({i, value, std::wstring(line.substr(0, at + length))});
    }
  }
  std::vector<std::wstring> labels;
  for (const auto& [prefix, candidates] : series) {
    std::vector<const Candidate*> run, best;
    for (const auto& candidate : candidates) {
      if (!run.empty() && candidate.value == run.back()->value + 1 && candidate.line > run.back()->line) run.push_back(&candidate);
      else if (candidate.value == 1) run = {&candidate};
      if (run.size() >= best.size()) best = run;
    }
    if (best.size() < 3 || best.back()->line - best.front()->line < 8 * (best.size() - 1)) continue;
    // Parts of one chapter, "半明半灭大明朝(2)", go under the first.
    const bool parts = !prefix.empty() && (prefix.back() == L'(' || prefix.back() == L'（');
    for (const auto* candidate : best) {
      if (free(candidate->line))
        levels[candidate->line] = (contents ? 3 : 2) + (parts && candidate != best.front() ? 1 : 0);
      if (!prefix.empty()) labels.push_back(candidate->label);
    }
  }
  // Another line naming one of them ("二读五胡录，煮酒论英雄之七（下）") is a part.
  for (size_t i = 0; i < count && !labels.empty(); ++i) {
    if (!shortLine(i)) continue;
    const auto line = TrimLine(lines[i]);
    for (const auto& label : labels) {
      const auto at = line.find(label);
      if (at == std::wstring_view::npos) continue;
      const size_t end = at + label.size();
      if (end < line.size() && Numeral(line[end])) continue;
      levels[i] = 3;
      break;
    }
  }

  // Last, in a book with no chapters found: titles with a subtitle after a
  // dash ("梦幻帝京――汴梁的生活"), or only the subtitle ("――岳飞之死"),
  // on a paragraph of their own. A subtitle line under a short title line
  // belongs to it. "——张祜《洛阳春望》" names the poet of a quote.
  if (std::count_if(levels.begin(), levels.end(), [](unsigned level) { return level >= 2; }) < 3) {
    const auto indented = [&](size_t i) { return i >= count || lines[i].empty() || LineSpace(lines[i][0]); };
    const auto paragraph = [&](size_t i) {
      return !wrapped || ((afterBlank[i] || indented(i)) && (i + 1 >= count || indented(i + 1)));
    };
    const auto titleEnd = [](std::wstring_view line) {
      const wchar_t last = LastMark(line);
      return !ClauseEnd(last) && std::wstring_view(L"！？!?…—―-").find(last) == std::wstring_view::npos &&
        line.find_first_of(L"。！？!?；;") == std::wstring_view::npos;
    };
    std::vector<size_t> found;
    for (size_t i = 0; i < count; ++i) {
      const auto line = TrimLine(lines[i]);
      if (!free(i) || line.empty() || line.size() > MaxChapterLine || !paragraph(i) || !titleEnd(line)) continue;
      const auto dash = line.find_first_of(L"—―");
      if (dash == std::wstring_view::npos) continue;
      if (!dash && (line.back() == L'》' || line.find_first_not_of(L"—―") == std::wstring_view::npos)) continue;
      found.push_back(i);
    }
    if (found.size() >= 3 && found.back() - found.front() >= 8 * (found.size() - 1)) {
      for (const size_t i : found) {
        const auto line = TrimLine(lines[i]);
        size_t above = i;
        while (above && TrimLine(lines[above - 1]).empty() && i - above < 1) --above;
        if (above && line.find_first_of(L"—―") == 0) {
          const auto title = TrimLine(lines[above - 1]);
          if (free(above - 1) && !title.empty() && title.size() <= MaxChapterLine && paragraph(above - 1) && titleEnd(title) &&
              title.find_first_of(L"—―（）()《》") == std::wstring_view::npos) {
            levels[above - 1] = 2;
            levels[i] = Subtitle;
            continue;
          }
        }
        levels[i] = 2;
      }
    }
  }
  return levels;
}

// Splits UTF-8 text into lines (without CR LF) and where each starts.
void SplitLines(std::string_view text, std::vector<std::wstring>& lines, std::vector<size_t>& starts) {
  for (size_t start = 0; start <= text.size();) {
    auto end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    auto line = text.substr(start, end - start);
    if (line.ends_with('\r')) line.remove_suffix(1);
    starts.push_back(start);
    try { lines.push_back(FromUtf8(line)); } catch (const std::exception&) { lines.push_back(L"\x1"); }
    start = end + 1;
  }
}

// Text as Markdown that shows it as written: characters Markdown would read
// as syntax are escaped, and at a line start so are list markers and rules.
std::string MarkdownText(std::wstring_view text, bool lineStart) {
  std::wstring result;
  for (const wchar_t ch : text) {
    if (std::wstring_view(L"\\`*_[]<>|~&#").find(ch) != std::wstring_view::npos) result += L'\\';
    result += ch;
  }
  if (lineStart && !result.empty()) {
    size_t digits = 0;
    while (digits < result.size() && result[digits] >= L'0' && result[digits] <= L'9') ++digits;
    if (std::wstring_view(L"-+=").find(result[0]) != std::wstring_view::npos) result.insert(0, 1, L'\\');
    else if (digits && digits < result.size() && (result[digits] == L'.' || result[digits] == L')'))
      result.insert(digits, 1, L'\\');
  }
  return ToUtf8(result);
}

} // namespace

std::string PlainTextToMarkdown(std::string_view text, std::wstring_view title) {
  std::vector<std::wstring> lines;
  std::vector<size_t> starts;
  SplitLines(text, lines, starts);
  const bool wrapped = HardWrapped(text);
  const auto levels = BookLevels(text, lines, starts, wrapped, std::vector<bool>(lines.size(), true));
  // A line well short of the wrap column ends its paragraph.
  const auto width = [](std::wstring_view line) {
    size_t columns = 0;
    for (const wchar_t ch : line) columns += Wide(ch) ? 2 : 1;
    return columns;
  };
  size_t wrapWidth = 0;
  if (wrapped) {
    std::vector<size_t> widths;
    for (const auto& line : lines) if (!TrimLine(line).empty()) widths.push_back(width(line));
    std::sort(widths.begin(), widths.end());
    if (!widths.empty()) wrapWidth = widths[widths.size() * 95 / 100];
  }

  std::string out;
  if (!title.empty()) out += "# " + MarkdownText(title, false) + "\n\n";
  std::string paragraph;
  bool contents = false;      // the paragraph is a contents list
  wchar_t last = 0;           // the paragraph's last character
  bool full = false;          // the line before ran to the wrap column
  const auto flush = [&] {
    if (!paragraph.empty()) out += paragraph + "\n\n";
    paragraph.clear();
    contents = false;
  };
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto line = TrimLine(lines[i]);
    const bool runsOn = full;
    full = width(lines[i]) * 2 >= wrapWidth;
    if (line.empty() || line == L"\x1") { flush(); continue; }
    if (levels[i] == Subtitle) continue;
    if (levels[i] >= 2) {
      flush();
      std::wstring heading(line);
      for (size_t next = i + 1; next < lines.size() && next <= i + 2; ++next) {
        if (levels[next] != Subtitle) continue;
        heading += TrimLine(lines[next]);
        break;
      }
      out += std::string(std::min(levels[i], 6u), '#') + " " + MarkdownText(heading, false) + "\n\n";
      continue;
    }
    if (levels[i] == ContentsEntry) {
      if (!contents) flush();
      if (!paragraph.empty()) paragraph += "\\\n";
      paragraph += MarkdownText(line, true);
      contents = true;
    } else if (wrapped && runsOn && !paragraph.empty() && !contents && !IndentedLine(ToUtf8(lines[i]))) {
      // A hard wrapped line runs on; Chinese needs no space between them.
      if (!Wide(last) || !Wide(line.front())) paragraph += ' ';
      paragraph += MarkdownText(line, false);
    } else {
      flush();
      paragraph = MarkdownText(line, true);
    }
    last = line.back();
  }
  flush();
  while (out.ends_with("\n\n")) out.pop_back();
  return out;
}

std::string AddParagraphChapters(std::string markdown) {
  std::vector<std::wstring> lines;
  std::vector<size_t> starts;
  SplitLines(markdown, lines, starts);
  // A paragraph of one line of text, not Markdown syntax.
  std::vector<bool> eligible(lines.size());
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& line = lines[i];
    if (line.empty() || std::wstring_view(L"#>|!`-*[< \t").find(line[0]) != std::wstring_view::npos) continue;
    if (line.ends_with(L'\\')) continue;
    if ((i && !lines[i - 1].empty()) || (i + 1 < lines.size() && !lines[i + 1].empty())) continue;
    eligible[i] = true;
  }
  // Escapes go, so that "1\.标题" is read as "1.标题".
  std::vector<std::wstring> plain(lines.size());
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!eligible[i]) continue;
    for (size_t at = 0; at < lines[i].size(); ++at) {
      if (lines[i][at] == L'\\' && at + 1 < lines[i].size()) ++at;
      plain[i] += lines[i][at];
    }
  }
  const auto levels = BookLevels(markdown, plain, starts, false, eligible);
  if (std::count_if(levels.begin(), levels.end(), [](unsigned level) { return level >= 2; }) < 2) return markdown;
  // A book with headings of its own keeps them; those found are parts of
  // the one before them ("追捕（2）" in "第一章").
  const auto headingLevel = [&](size_t i) -> unsigned {
    size_t hashes = 0;
    while (hashes < lines[i].size() && lines[i][hashes] == L'#') ++hashes;
    return hashes && hashes <= 6 && hashes < lines[i].size() && lines[i][hashes] == L' ' ? static_cast<unsigned>(hashes) : 0;
  };
  size_t own = 0;
  for (size_t i = 0; i < lines.size(); ++i) own += headingLevel(i) ? 1 : 0;
  unsigned above = 1;   // the level of the book's last heading
  std::string result;
  size_t copied = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (const auto level = headingLevel(i)) above = level;
    if (levels[i] < 2 || levels[i] == Subtitle) continue;
    const unsigned level = own >= 3 ? above + levels[i] - 1 : levels[i];
    result.append(markdown, copied, starts[i] - copied);
    result += std::string(std::min(level, 6u), '#') + " ";
    copied = starts[i];
  }
  result.append(markdown, copied, std::string::npos);
  return result;
}

} // namespace winmr
