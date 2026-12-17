/************************************************************************
 *
 *  WinMR - Renderer Unit Test
 *
 *  FILE:      document_test.cpp
 *
 *  PURPOSE:   Feeds the generated RTF to a real, hidden RichEdit control
 *             and checks the text it ends up holding, so a test passes only
 *             if Windows accepts the RTF, not merely if the string looks
 *             right. Also covers file encodings and link decoding.
 *
 *             Run by CTest as markdown_rendering (build.ps1 -Test).
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "document.h"
#include "highlight.h"
#include <windows.h>
#include <richedit.h>
#include <iostream>
#include <fstream>
#include <stdexcept>

namespace {

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

struct Stream {
  const std::string& text;
  size_t offset = 0;
};

DWORD CALLBACK Read(DWORD_PTR cookie, LPBYTE bytes, LONG count, LONG* copied) {
  auto& source = *reinterpret_cast<Stream*>(cookie);
  const auto size = std::min(source.text.size() - source.offset, static_cast<size_t>(count));
  memcpy(bytes, source.text.data() + source.offset, size);
  source.offset += size;
  *copied = static_cast<LONG>(size);
  return 0;
}

std::wstring NativeText(HWND reader, const winmr::Document& document) {
  Stream source{document.rtf};
  EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&source), 0, Read};
  SendMessageW(reader, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&stream));
  Check(!stream.dwError, "RichEdit rejected the generated RTF");
  GETTEXTLENGTHEX count{GTL_NUMCHARS | GTL_PRECISE, 1200};
  std::wstring text(static_cast<size_t>(SendMessageW(reader, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&count), 0)) + 2, L'\0');
  // GT_RAWTEXT, as the reader uses: positions then agree with EM_EXSETSEL.
  GETTEXTEX get{static_cast<DWORD>(text.size() * sizeof(wchar_t)), GT_RAWTEXT, 1200, nullptr, nullptr};
  const auto length = SendMessageW(reader, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&get),
    reinterpret_cast<LPARAM>(text.data()));
  text.resize(static_cast<size_t>(length));
  return text;
}

} // namespace

int main() {
  const HMODULE module = LoadLibraryW(L"Msftedit.dll");
  const HWND reader = CreateWindowExW(0, MSFTEDIT_CLASS, L"", ES_MULTILINE,
    0, 0, 1000, 800, nullptr, nullptr, nullptr, nullptr);
  if (!reader) return 1;
  const auto temporary = std::filesystem::temp_directory_path() /
    (L"winmr-encoding-" + std::to_wstring(GetCurrentProcessId()) + L".md");
  try {
    const auto document = winmr::RenderMarkdown(
      "# Hello **reader** &amp; `code`\n\n"
      "A [link](https://example.com/a?x=1&amp;y=2) and ~~deleted~~ text.\n\n"
      "| Name | Value |\n| --- | ---: |\n| alpha | **42** |\n\n"
      "## After table\n\n"
      "```cpp\nstd::string value = \"{\\\\}\";\n```\n\n"
      "- [x] Done\n- [ ] Next\n\n"
      "## After table\n\n"
      "### \xe4\xb8\xad\xe6\x96\x87 \xf0\x9f\x98\x80\n");
    const auto native = NativeText(reader, document);
    Check(document.headings.size() == 4, "Heading count");
    Check(document.headings[0].title == L"Hello reader & code", "Inline heading formatting");
    Check(document.headings[1].slug == L"after-table", "Heading slug");
    Check(document.headings[2].slug == L"after-table-1", "Duplicate heading slug");
    Check(document.links.size() == 1, "Link count");
    Check(document.links[0].target == L"https://example.com/a?x=1&y=2", "Link entity decoding");
    Check(native.find(L"alpha") != std::wstring::npos, "Table content");
    Check(native.find(L"After table") != std::wstring::npos, "Content after table");
    Check(native.find(L"std::string value = \"{\\\\}\";") != std::wstring::npos, "Literal code and RTF escaping");
    Check(native.find(L"\u4e2d\u6587 \xd83d\xde00") != std::wstring::npos, "CJK and surrogate pairs");
    // Every heading and link must land exactly where RichEdit puts it, even
    // after tables, inside list items and in nested links.
    const auto placed = winmr::RenderMarkdown(
      "Intro\n\n| A | B |\n| --- | --- |\n| 1 | 2 |\n| 3 | [cell](c.md) |\n\n"
      "## After\n\n- ## Listed\n\n[![pic](p.png)](d.md) and [last](e.md)\n");
    const auto placedText = NativeText(reader, placed);
    for (const auto& heading : placed.headings) {
      Check(placedText.compare(static_cast<size_t>(heading.sourcePosition), heading.title.size(), heading.title) == 0,
        "Predicted heading position");
    }
    Check(placed.links.size() == 4, "Nested link count");
    // RichEdit keeps the final paragraph mark out of its text.
    Check(placed.text == placedText + L"\r", "Predicted text matches RichEdit, tables included");
    for (const auto& link : placed.links) {
      Check(placedText.compare(static_cast<size_t>(link.sourceStart), link.label.size(), link.label) == 0,
        "Predicted link position");
    }
    const auto anchors = winmr::RenderMarkdown("# A\n# A-1\n# A\n# A\n");
    Check(anchors.headings[0].slug == L"a" && anchors.headings[1].slug == L"a-1" &&
      anchors.headings[2].slug == L"a-2" && anchors.headings[3].slug == L"a-3", "Unique slugs after a collision");
    const auto light = winmr::RenderMarkdown("# Light\n", 12000, winmr::Theme::AyuLight);
    Check(light.rtf.find("\\red250\\green250\\blue250") != std::string::npos, "Ayu Light page colour");
    Check(NativeText(reader, light).find(L"Light") != std::wstring::npos, "Ayu Light renders");
    // Text size scales fonts and spacing alike: body 12 pt and H1 22 pt at
    // 100 % become 18 pt and 33 pt at 150 %; out of range sizes are clamped.
    const auto larger = winmr::RenderMarkdown("# Big\n\nBody `code`\n", 12000, winmr::Theme::AyuDark, 150);
    Check(larger.rtf.find("\\fs66") != std::string::npos && larger.rtf.find("\\fs36\\cf1\\sa225\\sl510") != std::string::npos &&
      larger.rtf.find("\\fs33") != std::string::npos, "Text size scales headings, body and code");
    Check(NativeText(reader, larger).find(L"Body code") != std::wstring::npos, "Scaled RTF renders");
    // Columns are as wide as their content wants, and a table whose content
    // fits leaves the rest of the page empty.
    const auto edges = [](const std::string& rtf) {
      std::vector<long> found;
      for (size_t at = rtf.find("\\cellx"); at != std::string::npos; at = rtf.find("\\cellx", at + 1))
        found.push_back(std::stol(rtf.substr(at + 6)));
      return found;
    };
    const auto narrow = edges(winmr::RenderMarkdown("| # | Name |\n|---|---|\n| 1 | Alpha |\n", 12000).rtf);
    Check(narrow.size() == 4 && narrow[0] < narrow[1] - narrow[0] && narrow[1] < 6000 && narrow[0] == narrow[2],
      "Narrow table keeps its content width");
    const auto wide = winmr::RenderMarkdown(
      std::string("| # | Text |\n|---|---|\n| 1 | short |\n") +
      "| 2 | " + [] { std::string s; for (int i = 0; i < 300; ++i) s += "lorem "; return s; }() + "|\n", 12000);
    const auto wideEdges = edges(wide.rtf);
    Check(wideEdges.size() == 6 && wideEdges[1] <= 11900 && wideEdges[1] > 11000 && wideEdges[0] < 1500,
      "Long column fills the page, short one stays narrow");
    Check(NativeText(reader, wide).find(L"lorem lorem") != std::wstring::npos, "Sized table renders");
    const std::string longWord(80, 'x');
    const auto crowded = edges(winmr::RenderMarkdown("| Status | A | B | C |\n|---|---|---|---|\n| ZERO | " +
      longWord + " | " + longWord + " | " + longWord + " |\n", 12000).rtf);
    Check(crowded.size() == 8 && crowded[0] >= 800 && crowded[3] <= 11900 && crowded[2] - crowded[1] == crowded[3] - crowded[2],
      "Unbreakable words that don't fit squeeze only their own columns");
    const auto clamped = winmr::RenderMarkdown("Body\n", 12000, winmr::Theme::AyuDark, 1000);
    Check(clamped.rtf.find("\\fs60\\cf1") != std::string::npos, "Text size is clamped to 250 %");
    // A place in the reader leads back to its line in the file, front matter
    // and code blocks included, for Edit externally.
    const std::string mapped = "---\ntitle: x\n---\n# Top\r\n\r\nFirst para\n\n```\ncode line\n```\n\n## \xe4\xb8\xad end\n";
    const auto map = winmr::RenderMarkdown(mapped);
    const auto lineOf = [&](std::wstring_view text) {
      const auto at = map.text.find(text);
      Check(at != std::wstring::npos, "Mapped text present");
      return winmr::LocateSource(mapped, winmr::SourceOffset(map, mapped, static_cast<long>(at))).line;
    };
    Check(lineOf(L"title") == 2 && lineOf(L"Top") == 4 && lineOf(L"First") == 6 && lineOf(L"code line") == 9 &&
      lineOf(L"\u4e2d end") == 12, "Reader position to source line");
    const auto para = map.text.find(L"para");
    Check(winmr::LocateSource(mapped, winmr::SourceOffset(map, mapped, static_cast<long>(para))).column == 7,
      "Reader position to source column");
    const auto place = winmr::LocateSource("a\r\nb\n\xe4\xb8\xad\xf0\x9f\x98\x80x", 12);
    Check(place.line == 3 && place.column == 4 && place.richEditOffset == 7 && place.editOffset == 8,
      "Source place counts line ends and UTF-16 units");
    const auto hostile = winmr::RenderMarkdown("# {\\rtf1 injected}\n\n<script>alert(1)</script>\n");
    const auto literal = NativeText(reader, hostile);
    Check(literal.find(L"{\\rtf1 injected}") != std::wstring::npos, "RTF control injection escaped");
    Check(literal.find(L"<script>") != std::wstring::npos, "HTML is displayed, never executed");
    const auto entities = winmr::RenderMarkdown("&#x1F600; &copy; &#x110000;\n");
    const auto decoded = NativeText(reader, entities);
    Check(decoded.find(L"\xd83d\xde00") != std::wstring::npos, "Numeric entity");
    Check(decoded.find(L"\u00a9") != std::wstring::npos, "Named entity");
    Check(entities.text.find(L"\ufffd") != std::wstring::npos, "Invalid entity");
    Check(winmr::ToUtf8(winmr::FromUtf8("Hello \xe4\xb8\xad\xe6\x96\x87")) == "Hello \xe4\xb8\xad\xe6\x96\x87",
      "UTF-8 round trip");
    const auto write = [&](const std::string& bytes) {
      std::ofstream output(temporary, std::ios::binary);
      output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };
    const auto read = [&](winmr::Encoding encoding = winmr::Encoding::Unknown) {
      return winmr::ReadMarkdown(temporary, encoding);
    };
    write("\xef\xbb\xbf# UTF-8\n");
    Check(read() == "# UTF-8\n", "UTF-8 BOM");
    write(std::string("\xff\xfe#\0 \0", 6) + "\x2d\x4e");
    Check(read() == "# \xe4\xb8\xad", "UTF-16 little endian");
    write(std::string("\xfe\xff\0#\0 ", 6) + "\x4e\x2d");
    Check(read() == "# \xe4\xb8\xad", "UTF-16 big endian");
    write("# caf\xe9\n");
    auto encoding = winmr::Encoding::Unknown;
    const auto ansi = winmr::ReadMarkdown(temporary, encoding);
    Check(ansi.starts_with("# caf") && encoding == winmr::Encoding::Ansi, "ANSI fallback opens the file");
    if (GetACP() == 1252 || GetACP() == CP_UTF8) Check(ansi == "# caf\xc3\xa9\n", "Windows-1252 fallback");
    if (GetACP() == 1252 || GetACP() == CP_UTF8) {
      write("# \xd6\xd0\xce\xc4\r\n\xb5\xda\xd2\xbb\xd5\xc2\xa3\xac\xbf\xaa\xca\xbc\xa1\xa3\r\n");
      encoding = winmr::Encoding::Unknown;
      Check(winmr::ReadMarkdown(temporary, encoding) == "# 中文\r\n第一章，开始。\r\n" &&
        encoding == winmr::Encoding::Gb18030, "GBK text decodes as GB18030");
      write("\xa3\xa0\xa3\xa0\xd6\xd0\xce\xc4\xa1\xa3\r\n");
      Check(read() == "\u3000\u3000中文。\r\n", "GBK A3 A0 indent is a full-width space");
      write("Les caf\xe9s, l'\xe9l\xe8ve et la for\xeat\n");
      encoding = winmr::Encoding::Unknown;
      Check(winmr::ReadMarkdown(temporary, encoding) == "Les caf\xc3\xa9s, l'\xc3\xa9l\xc3\xa8ve et la for\xc3\xaat\n" &&
        encoding == winmr::Encoding::Ansi, "Accented Windows-1252 text is not taken for GBK");
    }
    write("# caf\xe9");
    Check(read().starts_with("# caf"), "ANSI file ending in a UTF-8 lead byte opens on first load");
    write("# \xe4\xb8\xad\xe6\x96");
    bool rejected = false;
    try { read(winmr::Encoding::Utf8); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "UTF-8 file cut off mid-character is a partial write, not ANSI");
    write("");
    Check(read().empty(), "Empty file");
    // Plain text books get headings from their chapter lines, line for line.
    const auto book = winmr::AddChapterHeadings(
      "风雪定陵\r\n\r\n目录\r\n1. 第一章 抉择\r\n2. 第二章 迷雾\r\n\r\n序言\r\n\u3000\u3000正文。\r\n"
      "\u3000第一章 抉择\r\n第一章讲的是定陵。\r\n第二章　迷雾\r\n正文\r\n往事如烟（代跋）\r\n");
    Check(book == "# 风雪定陵\r\n\r\n## 目录\r\n1. 第一章 抉择\r\n2. 第二章 迷雾\r\n\r\n## 序言\r\n\u3000\u3000正文。\r\n"
      "## 第一章 抉择\r\n第一章讲的是定陵。\r\n## 第二章　迷雾\r\n正文\r\n## 往事如烟（代跋）\r\n", "Chinese chapter headings");
    const auto parts = winmr::RenderMarkdown(winmr::AddChapterHeadings(
      "A long first line that is a sentence rather than a title of the book.\n\nPart One\n\nChapter 1\nText.\n"
      "Chapter 2 is mentioned here\n\nCHAPTER II. The Road\n\nChapter 3 was written later.\n"));
    Check(parts.headings.size() == 3 && parts.headings[0].title == L"Part One" && parts.headings[0].level == 1 &&
      parts.headings[1].title == L"Chapter 1" && parts.headings[1].level == 2 &&
      parts.headings[2].title == L"CHAPTER II. The Road" && parts.headings[2].level == 2, "English chapter headings");
    for (const auto* unchanged : {"# Notes\n\nChapter 1\n\nChapter 2\n", "Title\n\nChapter 1\n\nText.\n",
      "```\nChapter 1\n\nChapter 2\n```\n", "目录\n\n1. 买菜\n\n2. 做饭\n\n3. 洗碗\n", "书\n\n1.开始\n\n3.结束\n\n4.后来\n"})
      Check(winmr::AddChapterHeadings(unchanged) == unchanged, "Text kept as it is");
    // Chapters numbered 1, 2, 3 after a blank line; a contents list is not.
    Check(winmr::AddChapterHeadings("1.汉者　2.豺狼　3.英雄\n1.汉者\n\n1.“犯强汉者，虽远必诛！”\n——副题\n正文。\n\n"
      "2.豺狼当道　安问狐狸\n正文。\n\n3.英雄一跌千古恨\n正文。\n\n5.不在其中\n") ==
      "1.汉者　2.豺狼　3.英雄\n1.汉者\n\n# 1.“犯强汉者，虽远必诛！”\n——副题\n正文。\n\n# 2.豺狼当道　安问狐狸\n正文。\n\n"
      "# 3.英雄一跌千古恨\n正文。\n\n5.不在其中\n", "Numbered Chinese chapters");
    {
      // Book conversion: a contents list whose titles come again, parts "(2)".
      const auto filler = [](int lines) {
        std::string text;
        for (int i = 0; i < lines; ++i) {
          text += "\u3000\u3000正文" + std::to_string(i);
          for (int k = 0; k < i % 5 * 6; ++k) text += "长";
          text += "。\n";
        }
        return text;
      };
      const auto contents = winmr::PlainTextToMarkdown(
        "目录：\n1、混乱年代\n2、寂寂江山\n3、潘岳一县花\n4、历史中国\n\n混乱年代　　文 / 梅毅\n" + filler(5) +
        "寂寂江山(1)\n" + filler(5) + "寂寂江山(2)\n" + filler(5) + "潘岳一县花\n" + filler(5) +
        "历史中国很大\n" + filler(5), L"书");
      Check(contents.starts_with("# 书\n\n## 目录：\n\n1、混乱年代\\\n2、寂寂江山\\\n3、潘岳一县花\\\n4、历史中国\n\n"
        "## 混乱年代　　文 / 梅毅\n\n正文0。\n\n正文1长") &&
        contents.find("\n## 寂寂江山(1)\n") != std::string::npos && contents.find("\n### 寂寂江山(2)\n") != std::string::npos &&
        contents.find("\n## 潘岳一县花\n") != std::string::npos && contents.find("#  历史中国很大") == std::string::npos &&
        contents.find("\n历史中国很大\n") != std::string::npos, "Contents titles found in the book");
      // Series numbering the same words, with or without a prefix, spread
      // through the book; another line naming one is its part.
      const auto series = winmr::PlainTextToMarkdown(
        "煮酒之一 东晋\n" + filler(8) + "煮酒之二 匈奴\n" + filler(8) + "二读，煮酒之二（下）\n" + filler(8) +
        "煮酒之三 鲜卑\n" + filler(8) + "列表之一\n列表之二\n列表之三\n" + filler(2));
      Check(series.find("## 煮酒之一 东晋\n") != std::string::npos && series.find("## 煮酒之三 鲜卑\n") != std::string::npos &&
        series.find("### 二读，煮酒之二（下）\n") != std::string::npos && series.find("#  列表") == std::string::npos &&
        series.find("\n列表之二\n") != std::string::npos, "Chapter series");
      const auto numbered = winmr::PlainTextToMarkdown(
        "1壮丽的废墟——回望元朝\n\n" + filler(8) + "2泥足的巨人\n\n" + filler(8) + "3经济危机下的帝国\n\n" + filler(8) +
        "这年他有2匹马\n");
      Check(numbered.find("## 1壮丽的废墟——回望元朝\n") != std::string::npos && numbered.find("## 3经济危机下的帝国\n") != std::string::npos &&
        numbered.find("\n这年他有2匹马") != std::string::npos, "Chapters numbered without a dot");
      // Hard wrapped paragraphs are joined; dashed titles, with a subtitle line.
      std::string wrapped;
      const std::string row = "汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉汉";
      for (int part = 0; part < 3; ++part) {
        wrapped += part ? "\u3000\u3000――副题" + std::to_string(part) + "\n" : "\u3000\u3000甲乙丙丁\n\u3000\u3000——副题0\n";
        for (int i = 0; i < 3; ++i) wrapped += "\u3000\u3000" + row + "\n" + row + "\n" + row + "。\n";
      }
      const auto joined = winmr::PlainTextToMarkdown(wrapped);
      Check(joined.starts_with("## 甲乙丙丁——副题0\n\n" + row + row + row + "。\n\n") &&
        joined.find("\n## ――副题2\n") != std::string::npos && joined.find("\n——副题0") == std::string::npos,
        "Hard wrapped book with dashed titles");
      // An EPUB book with headings of its own: those found are its parts.
      const auto epub = winmr::AddParagraphChapters(
        "# 书\n\n## 第一章\n\n追捕 （1）\n\n" + std::string(30, 'x') + "\n\n追捕（2）\n\n" + "a\n\nb\n\nc\n\nd\n\ne\n\n"
        "## 第二章\n\n## 第三章\n\n追捕（3）\n\n文\n");
      Check(epub.find("\n### 追捕 （1）\n") != std::string::npos && epub.find("\n#### 追捕（2）\n") != std::string::npos &&
        epub.find("\n#### 追捕（3）\n") != std::string::npos, "Paragraph chapters under the book's own headings");
    }
    Check(winmr::IsPlainText(L"book.TXT") && !winmr::IsPlainText(L"book.md"), "Plain text detection");
    // Plain text keeps a paragraph per line, but joins hard-wrapped lines.
    const auto plain = [&](const std::string& text) {
      return NativeText(reader, winmr::RenderMarkdown(text, 12000, winmr::Theme::AyuDark, 100, {}, nullptr, true));
    };
    Check(plain("\u3000\u3000第一段。\r\n第二段。\r\n\u3000\u3000第三段。\r\nOne *em\r\nphasis*\r\n").find(
      L"\u3000\u3000第一段。\r第二段。\r\u3000\u3000第三段。\rOne em phasis") != std::wstring::npos,
      "A paragraph per line of plain text, never inside a span");
    std::string wrapped, wrappedChinese;
    for (int i = 0; i < 10; ++i) {
      wrapped += "This line of the book was wrapped at seventy columns by its editor\r\n";
      wrappedChinese += "这一行文字被编辑按照三十个字的宽度折行了以便在终端里阅读方便\r\n";
    }
    wrapped += "  An indented line.\r\n";
    const auto english = plain(wrapped);
    Check(english.find(L"editor This line") != std::wstring::npos && english.find(L"editor\r  An indented") ==
      std::wstring::npos && english.find(L"editor\rAn indented") != std::wstring::npos,
      "Hard-wrapped text joined, an indented line apart");
    Check(plain(wrappedChinese).find(L"方便这一行") != std::wstring::npos, "Wrapped Chinese joined with no space");
    Check(NativeText(reader, winmr::RenderMarkdown("One\nTwo\n")).find(L"One Two") != std::wstring::npos,
      "Markdown lines still join");
    Check(winmr::DecodeUrl(L"my%20notes%2Ecaf%C3%A9.md") == L"my notes.caf\u00e9.md", "URL escapes");
    Check(winmr::DecodeUrl(L"100%.md") == L"100%.md", "Incomplete escape kept");
    Check(winmr::DecodeUrl(L"bad%FF.md") == L"bad%FF.md", "Invalid UTF-8 escape kept");

    // Emoji shortcodes become emoji in text, never inside code or in times.
    const auto emoji = NativeText(reader, winmr::RenderMarkdown(
      "Launch :rocket: at 10:30:00 and :not_an_emoji:, `:tada:`\n\n```\n:smile:\n```\n"));
    Check(emoji.find(L"Launch \xd83d\xde80 at 10:30:00 and :not_an_emoji:, :tada:") != std::wstring::npos,
      "Emoji shortcodes in text only");
    Check(emoji.find(L":smile:") != std::wstring::npos, "No emoji in code blocks");

    // Front matter is shown as a block, not read as a rule and a heading.
    const auto front = winmr::RenderMarkdown("---\ntitle: Notes\ntags: [a, b]\n---\n# Body\n");
    Check(front.headings.size() == 1 && front.headings[0].title == L"Body", "Front matter is not a heading");
    const auto frontText = NativeText(reader, front);
    Check(frontText.find(L"title: Notes") != std::wstring::npos && frontText.find(L"---") == std::wstring::npos,
      "Front matter shown without its fences");
    Check(frontText.compare(static_cast<size_t>(front.headings[0].sourcePosition), 4, L"Body") == 0,
      "Heading position after front matter");

    // Highlighting colours code without changing a character of it.
    const std::string code = "int main() { return 0; } // done\n";
    const auto highlighted = winmr::RenderMarkdown("```cpp\n" + code + "```\n");
    Check(highlighted.rtf.find("\\cf15") != std::string::npos && highlighted.rtf.find("\\cf17") != std::string::npos,
      "Keywords and comments coloured");
    Check(NativeText(reader, highlighted).find(L"int main() { return 0; } // done") != std::wstring::npos,
      "Highlighted code text unchanged");
    for (const auto* language : {L"cpp", L"python", L"powershell", L"json", L"yaml", L"diff", L"html", L"sql", L"nope"}) {
      const std::wstring sample = L"x = \"a\\\"b\" # c /* d */ <e f=\"g\"> 0x1F -- h\n+ i\n'j";
      size_t total = 0;
      for (const auto& span : winmr::Highlight(language, sample)) total += span.length;
      Check(total == sample.size(), "Highlight spans cover the code exactly");
    }

    // A picture the source supplies is embedded; the image stays a link,
    // labelled with the object character RichEdit stores for the picture.
    const winmr::Picture png{"89504e470d0a1a0a0000000d4948445200000002000000020802000000fdd49a73"
      "0000001149444154789c63f8cfc0c0f01f8c8018001df003fdd3d07d260000000049454e44ae426082", false, 2, 2};
    const winmr::PictureSource source = [&](const std::wstring& target) {
      return target == L"p.png" ? &png : nullptr;
    };
    const auto pictured = winmr::RenderMarkdown("Before ![pic](p.png) after ![gone](q.png)\n\n## End\n",
      12000, winmr::Theme::AyuDark, 100, source);
    Check(pictured.rtf.find("\\pngblip") != std::string::npos, "Picture embedded");
    const auto picturedText = NativeText(reader, pictured);
    Check(picturedText.find(L"Before \uFFFC after [Image: gone]") != std::wstring::npos, "Picture and missing picture");
    Check(pictured.links.size() == 2, "Pictures stay links");
    for (const auto& link : pictured.links) {
      Check(picturedText.compare(static_cast<size_t>(link.sourceStart), link.label.size(), link.label) == 0,
        "Predicted picture link position");
    }
    Check(picturedText.compare(static_cast<size_t>(pictured.headings[0].sourcePosition), 3, L"End") == 0,
      "Heading position after a picture");
    std::filesystem::remove(temporary);
    std::cout << "PASS: native RTF tables, Markdown formatting, headings, links, Unicode, and escaping\n";
  } catch (const std::exception& error) {
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    std::cerr << "FAIL: " << error.what() << "\n";
    DestroyWindow(reader);
    FreeLibrary(module);
    return 1;
  }
  DestroyWindow(reader);
  FreeLibrary(module);
  return 0;
}
