/************************************************************************
 *
 *  WinMR - EPUB Books
 *
 *  FILE:      epub.cpp
 *
 *  PURPOSE:   See epub.h. Four parts: a ZIP reader over the file's bytes,
 *             a forgiving HTML/XML tokenizer (EPUB 2 books are often not
 *             well-formed XML, and use HTML entities an XML parser rejects),
 *             the XHTML to Markdown converter, and the package and table of
 *             contents readers.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "epub.h"
#include "document.h"

#include <windows.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

namespace winmr::epub {

// ===================== ZIP archive =======================

namespace {

constexpr uintmax_t MaxBookBytes = 512u << 20;    // the .epub file
constexpr size_t MaxPartBytes = 64u << 20;        // one unpacked file in it
constexpr size_t MaxMarkdownBytes = 64u << 20;    // the whole book as Markdown
constexpr size_t MaxContents = 10000;
constexpr unsigned MaxDepth = 32;

std::runtime_error Damaged() { return std::runtime_error("The EPUB file is damaged."); }

std::string Lower(std::string_view text) {
  std::string result(text);
  for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  return result;
}

} // namespace

class Archive {
public:
  explicit Archive(std::string bytes) : data(std::move(bytes)) {
    if (data.size() < 22) throw std::runtime_error("This is not an EPUB book.");
    // The end-of-directory record is the last thing in the file, followed
    // only by a comment of up to 64 KB.
    size_t end = std::string::npos;
    for (size_t at = data.size() - 22;; --at) {
      if (U32(at) == 0x06054b50) { end = at; break; }
      if (at == 0 || data.size() - at > 22 + 0xffff) break;
    }
    if (end == std::string::npos) throw std::runtime_error("This is not an EPUB book.");
    const unsigned count = U16(end + 10);
    const uint32_t offset = U32(end + 16);
    if (count == 0xffff || offset == 0xffffffff) throw std::runtime_error("ZIP64 EPUB files are not supported.");
    size_t at = offset;
    for (unsigned i = 0; i < count; ++i) {
      if (at > end || end - at < 46 || U32(at) != 0x02014b50) throw Damaged();
      const Item item{U16(at + 8), U16(at + 10), U32(at + 20), U32(at + 24), U32(at + 42)};
      const size_t nameSize = U16(at + 28);
      if (end - at - 46 < nameSize) throw Damaged();
      std::string name = data.substr(at + 46, nameSize);
      lower.emplace(Lower(name), name);
      items.emplace(std::move(name), item);
      at += 46 + nameSize + U16(at + 30) + U16(at + 32);
    }
  }

  // The archive's own spelling of `name`; names are matched without case
  // as a fallback, since books are often made on Windows or macOS.
  const std::string* Name(std::string_view name) const {
    if (const auto found = items.find(name); found != items.end()) return &found->first;
    if (const auto found = lower.find(Lower(name)); found != lower.end()) return &found->second;
    return nullptr;
  }

  // nullopt for a missing file; throws when it cannot be unpacked.
  std::optional<std::string> Read(std::string_view name, size_t limit = MaxPartBytes) const {
    const auto* actual = Name(name);
    if (!actual) return std::nullopt;
    const auto& item = items.find(*actual)->second;
    if (item.flags & 1) throw std::runtime_error("This EPUB is protected (DRM) and cannot be shown.");
    if (item.local > data.size() || data.size() - item.local < 30 || U32(item.local) != 0x04034b50) throw Damaged();
    const size_t start = item.local + 30 + U16(item.local + 26) + U16(item.local + 28);
    if (start > data.size() || item.packed > data.size() - start) throw Damaged();
    if (item.size > limit) throw std::runtime_error("A file in the EPUB is too large to show.");
    const std::string_view packed(data.data() + start, item.packed);
    if (item.method == 0) {
      if (packed.size() != item.size) throw Damaged();
      return std::string(packed);
    }
    if (item.method != 8) throw std::runtime_error("The EPUB uses a compression method WinMR does not know.");
    std::string output(item.size, '\0');
    if (output.empty()) return output;
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) throw Damaged();
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(packed.data()));
    stream.avail_in = static_cast<uInt>(packed.size());
    stream.next_out = reinterpret_cast<Bytef*>(output.data());
    stream.avail_out = static_cast<uInt>(output.size());
    const int result = inflate(&stream, Z_FINISH);
    const auto produced = stream.total_out;
    inflateEnd(&stream);
    if (result != Z_STREAM_END || produced != output.size()) throw Damaged();
    return output;
  }

private:
  struct Item {
    unsigned flags;
    unsigned method;
    uint32_t packed;      // compressed size
    uint32_t size;        // unpacked size
    uint32_t local;       // offset of the local header
  };
  unsigned U16(size_t at) const {
    return static_cast<unsigned char>(data[at]) | static_cast<unsigned>(static_cast<unsigned char>(data[at + 1])) << 8;
  }
  uint32_t U32(size_t at) const { return U16(at) | static_cast<uint32_t>(U16(at + 2)) << 16; }

  std::string data;
  std::map<std::string, Item, std::less<>> items;
  std::map<std::string, std::string, std::less<>> lower;
};

std::vector<unsigned char> Book::Picture(size_t index) const {
  if (!archive || index >= pictures.size()) return {};
  try {
    const auto bytes = archive->Read(pictures[index], 32u << 20);
    if (!bytes) return {};
    return {bytes->begin(), bytes->end()};
  } catch (const std::exception&) {
    return {};
  }
}

bool IsEpubFile(const std::filesystem::path& path) {
  return _wcsicmp(path.extension().c_str(), L".epub") == 0;
}

namespace {

// ===================== Text and paths =======================

bool ValidUtf8(std::string_view text) {
  return text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), nullptr, 0) > 0;
}

std::string Narrow(const std::wstring& text) {
  if (text.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
  return result;
}

std::wstring Widen(std::string_view text, UINT codePage) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(codePage, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(codePage, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
  return result;
}

// A part's text as UTF-8: UTF-8 (the EPUB rule), UTF-16 with a byte order
// mark, or Windows-1252 for old books that are neither.
std::string Utf8(std::string bytes) {
  if (bytes.starts_with("\xEF\xBB\xBF")) bytes.erase(0, 3);
  else if (bytes.starts_with("\xFF\xFE") || bytes.starts_with("\xFE\xFF")) {
    const bool big = bytes[0] == '\xFE';
    std::wstring wide;
    for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
      const auto a = static_cast<unsigned char>(bytes[i]);
      const auto b = static_cast<unsigned char>(bytes[i + 1]);
      wide += static_cast<wchar_t>(big ? (a << 8 | b) : (b << 8 | a));
    }
    return Narrow(wide);
  }
  if (ValidUtf8(bytes)) return bytes;
  return Narrow(Widen(bytes, 1252));
}

// Decodes HTML character references (&amp; &#160; &nbsp; ...).
std::string Decode(std::string_view text) {
  if (text.find('&') == std::string_view::npos) return std::string(text);
  std::string result;
  result.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    if (text[i] == '&') {
      const auto semicolon = text.find(';', i + 1);
      if (semicolon != std::string_view::npos && semicolon - i <= 40 && semicolon > i + 1) {
        const auto entity = text.substr(i, semicolon - i + 1);
        const bool plain = std::all_of(entity.begin() + 1, entity.end() - 1, [](char ch) {
          return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '#';
        });
        if (plain) {
          result += Narrow(DecodeHtmlEntity(entity));
          i = semicolon + 1;
          continue;
        }
      }
    }
    result += text[i++];
  }
  return result;
}

std::string PercentDecode(std::string_view text) {
  std::string result;
  const auto digit = [](char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0) {
      result += static_cast<char>(digit(text[i + 1]) * 16 + digit(text[i + 2]));
      i += 2;
    } else result += text[i];
  }
  return result;
}

std::string Directory(std::string_view file) {
  const auto slash = file.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(file.substr(0, slash + 1));
}

// "http:", "mailto:" and the like; a single letter is a drive, not a scheme.
bool HasScheme(std::string_view href) {
  const auto colon = href.find(':');
  if (colon == std::string_view::npos || colon < 2) return false;
  return std::all_of(href.begin(), href.begin() + static_cast<std::ptrdiff_t>(colon), [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.';
  });
}

// An archive path from `href` (without its fragment) relative to
// `directory`, with "." and ".." resolved.
std::string Join(std::string_view directory, std::string_view href) {
  const auto decoded = PercentDecode(href);
  const std::string combined = decoded.starts_with('/') ? decoded.substr(1) : std::string(directory) + decoded;
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= combined.size()) {
    auto end = combined.find('/', start);
    if (end == std::string::npos) end = combined.size();
    const auto part = combined.substr(start, end - start);
    if (part == "..") { if (!parts.empty()) parts.pop_back(); }
    else if (!part.empty() && part != ".") parts.push_back(part);
    start = end + 1;
  }
  std::string result;
  for (const auto& part : parts) result += (result.empty() ? "" : "/") + part;
  return result;
}

// The canonical "path" or "path#fragment" key of an in-book link target;
// "#fragment" alone is in `current`, the file that holds the link.
std::string TargetKey(const Archive& archive, std::string_view directory, std::string_view href,
  std::string_view current = {}) {
  const auto hash = href.find('#');
  auto file = href.substr(0, hash);
  if (const auto query = file.find('?'); query != std::string_view::npos) file = file.substr(0, query);
  std::string path(current);
  if (!file.empty()) path = Join(directory, file);
  if (const auto* actual = archive.Name(path)) path = *actual;
  if (hash == std::string_view::npos) return path;
  return path + "#" + PercentDecode(href.substr(hash + 1));
}

bool HasWord(std::string_view text, std::string_view word) {
  size_t start = 0;
  while (start < text.size()) {
    auto end = text.find(' ', start);
    if (end == std::string_view::npos) end = text.size();
    if (text.substr(start, end - start) == word) return true;
    start = end + 1;
  }
  return false;
}

// ===================== Tokenizer =======================

struct Tag {
  std::string name;   // local name in lower case: "p", "navpoint", "title" for dc:title
  std::vector<std::pair<std::string, std::string>> attributes;   // names in lower case, values decoded
  bool closing = false;
  bool empty = false; // <br/>, or an HTML void element

  // `name` exactly, else any prefix ("xlink:href" for "href").
  const std::string* Attribute(std::string_view wanted) const {
    for (const auto& [key, value] : attributes) if (key == wanted) return &value;
    for (const auto& [key, value] : attributes) {
      if (key.size() > wanted.size() && key.ends_with(wanted) && key[key.size() - wanted.size() - 1] == ':') return &value;
    }
    return nullptr;
  }
  std::string Value(std::string_view wanted) const {
    const auto* value = Attribute(wanted);
    return value ? *value : std::string();
  }
};

bool Space(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f'; }

bool VoidElement(std::string_view name) {
  static const char* const names[] = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
    "param", "source", "track", "wbr"};
  return std::any_of(std::begin(names), std::end(names), [&](const char* known) { return name == known; });
}

// Calls `onTag` for each start and end tag (a self-closing or void element
// gets both) and `onText` for decoded text between them. Comments,
// declarations and processing instructions are skipped, and so is the text
// of script and style elements.
void Scan(std::string_view xml, const std::function<void(const Tag&)>& onTag,
  const std::function<void(std::string_view)>& onText) {
  size_t i = 0;
  const auto find = [&](std::string_view what, size_t from) {
    const auto at = xml.find(what, from);
    return at == std::string_view::npos ? xml.size() : at;
  };
  while (i < xml.size()) {
    if (xml[i] != '<') {
      const auto next = find("<", i);
      onText(Decode(xml.substr(i, next - i)));
      i = next;
      continue;
    }
    const auto rest = xml.substr(i);
    if (rest.starts_with("<!--")) { i = std::min(xml.size(), find("-->", i + 4) + 3); continue; }
    if (rest.starts_with("<![CDATA[")) {
      const auto end = find("]]>", i + 9);
      onText(xml.substr(i + 9, end - i - 9));
      i = std::min(xml.size(), end + 3);
      continue;
    }
    if (rest.size() > 1 && (rest[1] == '!' || rest[1] == '?')) { i = std::min(xml.size(), find(">", i) + 1); continue; }
    size_t j = i + 1;
    Tag tag;
    if (j < xml.size() && xml[j] == '/') { tag.closing = true; ++j; }
    const size_t nameStart = j;
    while (j < xml.size() && (isalnum(static_cast<unsigned char>(xml[j])) || (xml[j] && strchr(":-_.", xml[j])))) ++j;
    if (j == nameStart) {
      onText("<");
      ++i;
      continue;
    }
    tag.name = Lower(xml.substr(nameStart, j - nameStart));
    if (const auto colon = tag.name.rfind(':'); colon != std::string::npos) tag.name.erase(0, colon + 1);
    while (j < xml.size()) {
      while (j < xml.size() && Space(xml[j])) ++j;
      if (j >= xml.size()) break;
      if (xml[j] == '>') { ++j; break; }
      if (xml[j] == '/') { tag.empty = true; ++j; continue; }
      const size_t keyStart = j;
      while (j < xml.size() && !Space(xml[j]) && xml[j] != '=' && xml[j] != '>' && xml[j] != '/') ++j;
      if (j == keyStart) { ++j; continue; }
      auto key = Lower(xml.substr(keyStart, j - keyStart));
      while (j < xml.size() && Space(xml[j])) ++j;
      std::string_view value;
      if (j < xml.size() && xml[j] == '=') {
        ++j;
        while (j < xml.size() && Space(xml[j])) ++j;
        if (j < xml.size() && (xml[j] == '"' || xml[j] == '\'')) {
          const auto end = find(std::string_view(&xml[j], 1), j + 1);
          value = xml.substr(j + 1, end - j - 1);
          j = std::min(xml.size(), end + 1);
        } else {
          const size_t valueStart = j;
          while (j < xml.size() && !Space(xml[j]) && xml[j] != '>') ++j;
          value = xml.substr(valueStart, j - valueStart);
        }
      }
      tag.attributes.emplace_back(std::move(key), Decode(value));
    }
    i = j;
    if (tag.closing) {
      if (!VoidElement(tag.name)) onTag(tag);
      continue;
    }
    if (VoidElement(tag.name)) tag.empty = true;
    onTag(tag);
    if (tag.empty) {
      Tag end;
      end.name = tag.name;
      end.closing = true;
      onTag(end);
    } else if (tag.name == "script" || tag.name == "style") {
      // Raw text up to the matching end tag, which is then read normally.
      size_t at = find("</", i);
      while (at < xml.size() && Lower(xml.substr(at + 2, tag.name.size())) != tag.name) at = find("</", at + 2);
      i = at;
    }
  }
}

// Whitespace collapsed to single spaces and trimmed.
std::string Collapse(std::string_view text) {
  std::string result;
  bool space = false;
  for (const char ch : text) {
    if (Space(ch)) { space = true; continue; }
    if (space && !result.empty()) result += ' ';
    space = false;
    result += ch;
  }
  return result;
}

// ===================== Book fonts =======================

// A little of the book's CSS: the font-family of simple selectors ("p",
// ".kt", "span.quote") and of style attributes, with @font-face names.
// Sizes, colours, spacing and everything else keep the reader's look.
class Styles {
public:
  void AddSheet(std::string_view css) {
    std::string text;
    for (size_t i = 0; i < css.size(); ++i) {       // without comments
      if (css.substr(i, 2) == "/*") {
        const auto end = css.find("*/", i + 2);
        if (end == std::string_view::npos) break;
        i = end + 1;
        continue;
      }
      text += css[i];
    }
    size_t at = 0;
    while (at < text.size()) {
      while (at < text.size() && (Space(text[at]) || text[at] == ';' || text[at] == '}')) ++at;
      if (at >= text.size()) break;
      const auto open = text.find_first_of(text[at] == '@' ? "{;" : "{", at);
      if (open == std::string::npos) break;
      const auto prelude = Trim(std::string_view(text).substr(at, open - at));
      if (text[open] == ';') {      // @import, @charset
        at = open + 1;
        continue;
      }
      const auto close = BlockEnd(text, open);
      const auto body = std::string_view(text).substr(open + 1, close - open - 1);
      at = close + 1;
      if (prelude.starts_with('@')) {
        if (Lower(prelude) == "@font-face") FontFace(body);
        continue;                   // @media, @page and the like
      }
      Rule(prelude, body);
    }
  }

  // The font-family list an element asks for, empty when it inherits.
  std::string Family(const std::string& tag, const std::string& classes, const std::string& style) const {
    std::vector<std::string> names;
    for (size_t at = 0; at < classes.size();) {
      while (at < classes.size() && Space(classes[at])) ++at;
      const auto start = at;
      while (at < classes.size() && !Space(classes[at])) ++at;
      if (at > start) names.push_back(Lower(std::string_view(classes).substr(start, at - start)));
    }
    if (!style.empty()) {
      if (auto family = Declared(style); !family.empty()) return family;
    }
    std::string family;
    int best = -1;
    for (const auto& rule : rules) {
      if (rule.specificity < best || (!rule.tag.empty() && rule.tag != tag)) continue;
      if (!std::all_of(rule.classes.begin(), rule.classes.end(), [&](const std::string& name) {
        return std::find(names.begin(), names.end(), name) != names.end();
      })) continue;
      family = rule.family;     // a later rule of the same specificity wins
      best = rule.specificity;
    }
    return family;
  }

  // The installed font a font-family list names, or nothing for the
  // reader's own (a generic family, or none of them installed).
  std::wstring Resolve(const std::string& family) const {
    for (const auto& name : List(family)) {
      const auto lower = Lower(name);
      if (lower == "serif" || lower == "sans-serif" || lower == "cursive" || lower == "fantasy" ||
        lower == "system-ui" || lower == "inherit" || lower == "initial")
        return {};
      if (lower == "monospace") return L"Consolas";
      if (const auto face = faces.find(lower); face != faces.end()) {
        for (const auto& local : face->second) {
          if (auto installed = Installed(local); !installed.empty()) return installed;
        }
        continue;
      }
      if (auto installed = Installed(name); !installed.empty()) return installed;
    }
    return {};
  }

private:
  struct Selector {
    std::string tag;
    std::vector<std::string> classes;
    int specificity;
    std::string family;
  };
  std::vector<Selector> rules;
  std::map<std::string, std::vector<std::string>> faces;   // @font-face family, lower case: its local() names

  static std::string_view Trim(std::string_view text) {
    while (!text.empty() && Space(text.front())) text.remove_prefix(1);
    while (!text.empty() && Space(text.back())) text.remove_suffix(1);
    return text;
  }

  static std::string Unquote(std::string_view text) {
    text = Trim(text);
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front())
      text = text.substr(1, text.size() - 2);
    return std::string(Trim(text));
  }

  static size_t BlockEnd(const std::string& text, size_t open) {
    int depth = 0;
    char quote = 0;
    for (size_t i = open; i < text.size(); ++i) {
      const char ch = text[i];
      if (quote) {
        if (ch == quote) quote = 0;
      } else if (ch == '"' || ch == '\'') quote = ch;
      else if (ch == '{') ++depth;
      else if (ch == '}' && --depth == 0) return i;
    }
    return text.size();
  }

  // Splits on `separator` outside quotes and brackets.
  static std::vector<std::string> Split(std::string_view text, char separator) {
    std::vector<std::string> parts(1);
    char quote = 0;
    int depth = 0;
    for (const char ch : text) {
      if (quote) {
        if (ch == quote) quote = 0;
      } else if (ch == '"' || ch == '\'') quote = ch;
      else if (ch == '(') ++depth;
      else if (ch == ')') --depth;
      else if (ch == separator && depth <= 0) {
        parts.emplace_back();
        continue;
      }
      parts.back() += ch;
    }
    return parts;
  }

  static std::vector<std::string> List(const std::string& family) {
    std::vector<std::string> names;
    for (const auto& part : Split(family, ',')) {
      if (auto name = Unquote(part); !name.empty()) names.push_back(std::move(name));
    }
    return names;
  }

  // The font-family a declaration block sets, from "font-family" or the
  // "font" shorthand ([style] [weight] size[/line-height] family).
  static std::string Declared(std::string_view body) {
    std::string family;
    for (const auto& declaration : Split(body, ';')) {
      const auto colon = declaration.find(':');
      if (colon == std::string::npos) continue;
      const auto property = Lower(Trim(std::string_view(declaration).substr(0, colon)));
      auto value = std::string(Trim(std::string_view(declaration).substr(colon + 1)));
      if (const auto important = Lower(value).find("!important"); important != std::string::npos)
        value = std::string(Trim(std::string_view(value).substr(0, important)));
      if (property == "font-family") family = value;
      else if (property == "font") {
        for (size_t at = 0; at < value.size();) {
          while (at < value.size() && Space(value[at])) ++at;
          const auto start = at;
          while (at < value.size() && !Space(value[at])) ++at;
          if (at > start && (isdigit(static_cast<unsigned char>(value[start])) || value[start] == '.')) {
            family = std::string(Trim(std::string_view(value).substr(at)));
            break;
          }
        }
      }
    }
    return family;
  }

  void Rule(std::string_view selectors, std::string_view body) {
    auto family = Declared(body);
    if (family.empty()) return;
    for (const auto& part : Split(selectors, ',')) {
      const auto selector = Lower(Trim(part));
      // Only a tag, classes, or both: descendants, ids and states are beyond this.
      if (selector.empty() || selector.find_first_of(" \t\r\n>+~:[]*#()|\\\"'") != std::string::npos) continue;
      Selector rule{{}, {}, 0, family};
      const auto dot = selector.find('.');
      rule.tag = selector.substr(0, dot);
      bool valid = true;
      for (size_t at = dot; at != std::string::npos;) {
        const auto next = selector.find('.', at + 1);
        auto name = selector.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1);
        valid = valid && !name.empty();
        rule.classes.push_back(std::move(name));
        at = next;
      }
      if (!valid) continue;
      rule.specificity = static_cast<int>(rule.classes.size()) * 10 + (rule.tag.empty() ? 0 : 1);
      rules.push_back(std::move(rule));
    }
  }

  void FontFace(std::string_view body) {
    std::string family;
    std::vector<std::string> locals;
    for (const auto& declaration : Split(body, ';')) {
      const auto colon = declaration.find(':');
      if (colon == std::string::npos) continue;
      const auto property = Lower(Trim(std::string_view(declaration).substr(0, colon)));
      const auto value = std::string_view(declaration).substr(colon + 1);
      if (property == "font-family") family = Lower(Unquote(value));
      else if (property == "src") {
        for (const auto& source : Split(value, ',')) {
          const auto item = Trim(source);
          if (item.size() > 7 && Lower(item.substr(0, 6)) == "local(" && item.back() == ')')
            locals.push_back(Unquote(item.substr(6, item.size() - 7)));
        }
      }
    }
    if (!family.empty()) faces[family] = std::move(locals);
  }

  // An installed font by name, as Windows lists it. Chinese books name
  // their fonts in Chinese, which Windows may list in English.
  static std::wstring Installed(const std::string& name) {
    static const std::map<std::wstring, std::wstring> fonts = [] {
      std::map<std::wstring, std::wstring> found;
      LOGFONTW font{};
      font.lfCharSet = DEFAULT_CHARSET;
      const HDC dc = GetDC(nullptr);
      EnumFontFamiliesExW(dc, &font, [](const LOGFONTW* face, const TEXTMETRICW*, DWORD, LPARAM data) {
        std::wstring name = face->lfFaceName;
        if (!name.empty() && name[0] != L'@') {
          auto key = name;
          for (auto& ch : key) ch = static_cast<wchar_t>(towlower(ch));
          reinterpret_cast<std::map<std::wstring, std::wstring>*>(data)->emplace(key, name);
        }
        return 1;
      }, reinterpret_cast<LPARAM>(&found), 0);
      ReleaseDC(nullptr, dc);
      return found;
    }();
    static const std::map<std::wstring, std::wstring> english = {
      {L"宋体", L"simsun"}, {L"新宋体", L"nsimsun"}, {L"楷体", L"kaiti"}, {L"楷体_gb2312", L"kaiti"},
      {L"仿宋", L"fangsong"}, {L"仿宋_gb2312", L"fangsong"}, {L"黑体", L"simhei"}, {L"微软雅黑", L"microsoft yahei"},
      {L"等线", L"dengxian"}, {L"幼圆", L"youyuan"}, {L"隶书", L"lisu"}, {L"华文楷体", L"stkaiti"},
      {L"华文仿宋", L"stfangsong"}, {L"华文宋体", L"stsong"}, {L"华文中宋", L"stzhongsong"}, {L"华文细黑", L"stxihei"},
      {L"华文行楷", L"stxingkai"}, {L"明体", L"mingliu"}, {L"细明体", L"mingliu"}, {L"新细明体", L"pmingliu"},
      {L"標楷體", L"dfkai-sb"}, {L"微軟正黑體", L"microsoft jhenghei"}};
    std::wstring key;
    try {
      key = FromUtf8(name);
    } catch (const std::exception&) {
      return {};
    }
    for (auto& ch : key) ch = static_cast<wchar_t>(towlower(ch));
    if (const auto found = fonts.find(key); found != fonts.end()) return found->second;
    if (const auto alias = english.find(key); alias != english.end()) {
      if (const auto found = fonts.find(alias->second); found != fonts.end()) return found->second;
    }
    return {};
  }
};

// Font markers in a paragraph being built: FontOpen, the face number and
// FontFace start a run in that face (0 for the reader's own); FontClose
// ends it. Write takes them out and records the runs.
constexpr char FontOpen = '\x01', FontFace = '\x02', FontClose = '\x03';

// The last character `text` shows before `end`, markers aside; 0 when none.
char LastShown(const std::string& text, size_t end) {
  while (end) {
    const char ch = text[end - 1];
    if (ch == FontClose) {
      --end;
    } else if (ch == FontFace) {
      const auto open = text.rfind(FontOpen, end - 1);
      if (open == std::string::npos) return 0;
      end = open;
    } else return ch;
  }
  return 0;
}

// How many bytes of markers start `text`.
size_t MarkerPrefix(std::string_view text) {
  size_t at = 0;
  while (at < text.size()) {
    if (text[at] == FontClose) ++at;
    else if (text[at] == FontOpen) {
      const auto end = text.find(FontFace, at);
      if (end == std::string_view::npos) break;
      at = end + 1;
    } else break;
  }
  return at;
}

std::string WithoutMarkers(std::string_view text) {
  std::string result;
  for (size_t at = 0; at < text.size(); ++at) {
    if (const auto skip = MarkerPrefix(text.substr(at))) at += skip - 1;
    else result += text[at];
  }
  return result;
}

// ===================== XHTML to Markdown =======================

class Converter {
public:
  explicit Converter(const Archive& source) : archive(source) {}

  std::string out;
  std::map<std::string, size_t> ids;            // "path" and "path#id" to Markdown offsets
  std::vector<std::string> links;               // target key of each "#epub-N" link
  std::vector<std::string> pictures;            // archive name of each picture
  // A link of a contents page: a chapter that is mostly links within the
  // book, which a book whose own table of contents is sparse still has.
  struct ContentsLink {
    std::string title;
    std::string key;
  };
  std::vector<ContentsLink> contentsLinks;
  std::vector<std::pair<size_t, size_t>> contentsPages;   // where each is in `out`
  // A short paragraph that names a chapter ("第一章 ..."), for a book whose
  // chapter titles are styled paragraphs rather than headings.
  struct Styled {
    std::string title;
    unsigned rank;
    size_t offset;
  };
  std::vector<Styled> styled;
  size_t headings = 0;                          // headings written
  // Text in the book's own fonts, by Markdown offset; outer runs first.
  std::vector<std::wstring> fontFaces;
  std::vector<FontRun> fontRuns;

  // The book's CSS. Its body and paragraph fonts are the reader's own, so
  // only text set apart (quotes in KaiTi, notes in FangSong) changes.
  void UseStyles(const Styles& sheet) {
    styles = &sheet;
    for (const char* tag : {"html", "body", "div", "p"}) {
      if (auto face = sheet.Resolve(sheet.Family(tag, {}, {})); !face.empty()) baseFaces.insert(std::move(face));
    }
  }

  // Sorts the runs: by start, the longer (outer) first, then by depth.
  void FinishFonts() {
    std::vector<size_t> order(fontRuns.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      const auto& x = fontRuns[a];
      const auto& y = fontRuns[b];
      if (x.start != y.start) return x.start < y.start;
      if (x.end != y.end) return x.end > y.end;
      return runDepths[a] < runDepths[b];
    });
    std::vector<FontRun> sorted;
    for (const auto i : order) sorted.push_back(fontRuns[i]);
    fontRuns = std::move(sorted);
    runDepths.clear();
  }

  void Chapter(const std::string& path, std::string_view xhtml) {
    if (!out.empty()) Write("---");
    file = path;
    directory = Directory(path);
    ids.emplace(path, out.size());
    elements.clear();
    containers.clear();
    lists.clear();
    spans.clear();
    fontStack.clear();
    skip = svg = pre = code = table = 0;
    heading = 0;
    cell = false;
    line.clear();
    space = false;
    plain.clear();
    plainSpace = linked = false;
    pageLinks.clear();
    openLink = std::string::npos;
    textBytes = linkBytes = 0;
    Scan(xhtml, [this](const Tag& tag) { tag.closing ? Close(tag.name) : Open(tag); },
      [this](std::string_view text) { Text(text); });
    while (!elements.empty()) Close(elements.back().name);
    EndParagraph();
    if (pageLinks.size() >= 3 && linkBytes * 10 >= textBytes * 6) {
      contentsPages.emplace_back(ids[path], out.size());
      for (auto& link : pageLinks) {
        if (!link.title.empty()) contentsLinks.push_back(std::move(link));
      }
    }
    if (out.size() > MaxMarkdownBytes) throw std::runtime_error("This book is too large to show.");
  }

private:
  enum class Kind { Other, Skip, Block, Heading, Quote, List, Item, Pre, Code, Span, Link, Svg, Table, Row, Cell };
  struct Element {
    std::string name;
    Kind kind;
    bool font = false;    // it opened a font span
  };
  struct Container {
    bool quote;           // "> ", else a list item with `marker`
    std::string marker;
    bool used = false;    // the item's first line is written
  };
  struct List {
    bool ordered;
    unsigned next;
  };
  // An open emphasis or link. `start` is where its opener is in `line`,
  // npos once a paragraph break has closed it (it opens again before the
  // next text).
  struct Span {
    std::string opener;
    std::string closer;
    size_t start = std::string::npos;
    size_t end = 0;
  };

  const Archive& archive;
  std::string file, directory;
  std::vector<Element> elements;
  std::vector<Container> containers;
  std::vector<List> lists;
  std::vector<Span> spans;
  unsigned listCount = 0;       // alternates bullets, so adjacent lists stay apart
  int skip = 0, svg = 0, pre = 0, code = 0, table = 0;
  unsigned heading = 0;
  std::string line;             // the open paragraph (or table cell), as Markdown
  bool space = false;           // whitespace seen and not yet written
  std::string codeText;         // inline code or a <pre> block being collected
  std::vector<std::vector<std::string>> rows;
  bool cell = false;
  std::string plain;            // the open paragraph's text, without Markdown
  bool plainSpace = false;
  bool linked = false;          // the open paragraph has a link
  std::vector<ContentsLink> pageLinks;          // this chapter's links within the book
  size_t openLink = std::string::npos;          // the one being read
  size_t textBytes = 0, linkBytes = 0;          // this chapter's text, and how much is in those links
  const Styles* styles = nullptr;
  std::set<std::wstring> baseFaces;
  std::vector<unsigned> fontStack;              // the faces of the open font spans
  std::vector<std::pair<size_t, unsigned>> openRuns;   // font runs being written: start in `out`, face
  std::vector<size_t> runDepths;                // how deep each of fontRuns is

  // Opens a font span when the element asks for a face other than the one
  // around it.
  void OpenFont(const Tag& tag) {
    const auto family = styles->Family(tag.name, tag.Value("class"), tag.Value("style"));
    if (family.empty()) return;
    const auto resolved = styles->Resolve(family);
    unsigned face = 0;
    if (!resolved.empty() && !baseFaces.contains(resolved)) {
      const auto found = std::find(fontFaces.begin(), fontFaces.end(), resolved);
      face = static_cast<unsigned>(found - fontFaces.begin()) + 1;
      if (found == fontFaces.end()) fontFaces.push_back(resolved);
    }
    if (face == (fontStack.empty() ? 0u : fontStack.back())) return;
    OpenSpan(FontOpen + std::to_string(face) + FontFace, std::string(1, FontClose));
    fontStack.push_back(face);
    elements.back().font = true;
  }

  static Kind KindOf(const Tag& tag) {
    const auto& name = tag.name;
    static const char* const skipped[] = {"head", "script", "style", "title", "template", "rp", "noscript"};
    static const char* const blocks[] = {"p", "div", "section", "article", "header", "footer", "aside", "nav", "main",
      "figure", "figcaption", "address", "center", "body", "html", "dl", "dt", "dd", "caption", "details", "summary",
      "hgroup", "legend", "fieldset", "form", "option"};
    static const char* const spans[] = {"b", "strong", "i", "em", "cite", "dfn", "var", "del", "s", "strike"};
    const auto in = [&](const auto& list) {
      return std::any_of(std::begin(list), std::end(list), [&](const char* known) { return name == known; });
    };
    if (tag.Attribute("hidden")) return Kind::Skip;
    // Printed page numbers (<span epub:type="pagebreak">12</span>) are not text.
    if (HasWord(tag.Value("epub:type"), "pagebreak") || HasWord(tag.Value("role"), "doc-pagebreak")) return Kind::Skip;
    if (in(skipped)) return Kind::Skip;
    if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') return Kind::Heading;
    if (name == "blockquote") return Kind::Quote;
    if (name == "ul" || name == "ol" || name == "menu") return Kind::List;
    if (name == "li") return Kind::Item;
    if (name == "pre" || name == "listing" || name == "xmp") return Kind::Pre;
    if (name == "code" || name == "kbd" || name == "samp" || name == "tt") return Kind::Code;
    if (in(spans)) return Kind::Span;
    if (name == "a") return Kind::Link;
    if (name == "svg") return Kind::Svg;
    if (name == "table") return Kind::Table;
    if (name == "tr") return Kind::Row;
    if (name == "td" || name == "th") return Kind::Cell;
    if (in(blocks)) return Kind::Block;
    return Kind::Other;
  }

  void Open(const Tag& tag) {
    if (skip) {
      if (!tag.empty) elements.push_back({tag.name, Kind::Other});
      return;
    }
    // Ids are link targets; a link lands at the start of the block that holds it.
    for (const auto* key : {"id", "name"}) {
      if (const auto* id = tag.Attribute(key); id && !id->empty() && (key[0] == 'i' || tag.name == "a"))
        ids.emplace(file + "#" + *id, out.size());
    }
    if (tag.name == "img" || (tag.name == "image" && svg)) {
      Picture(tag.Value(tag.name == "img" ? "src" : "href"), tag.Value("alt"), EmSize(tag));
      if (!tag.empty) elements.push_back({tag.name, Kind::Other});
      return;
    }
    if (tag.name == "br") {
      Break();
      elements.push_back({tag.name, Kind::Other});
      return;
    }
    if (tag.name == "hr") {
      EndParagraph();
      if (!cell) Write("---");
      elements.push_back({tag.name, Kind::Other});
      return;
    }
    auto kind = KindOf(tag);
    if (pre && kind != Kind::Skip) kind = Kind::Other;   // only the text matters in a code block
    if (code && kind != Kind::Skip) kind = Kind::Other;
    if (table > 1 && (kind == Kind::Table || kind == Kind::Row || kind == Kind::Cell)) kind = Kind::Block;
    elements.push_back({tag.name, kind});
    switch (kind) {
      case Kind::Skip: ++skip; break;
      case Kind::Svg: ++svg; break;
      case Kind::Block:
        EndParagraph();
        if (tag.name == "dt") OpenSpan("**", "**");
        break;
      case Kind::Heading:
        EndParagraph();
        if (!cell) heading = static_cast<unsigned>(tag.name[1] - '0');
        break;
      case Kind::Quote:
        EndParagraph();
        if (!cell) containers.push_back({true, {}});
        break;
      case Kind::List: {
        EndParagraph();
        const auto start = tag.Value("start");
        lists.push_back({tag.name == "ol", start.empty() ? 1u : static_cast<unsigned>(std::clamp(atoi(start.c_str()), 0, 999999999))});
        ++listCount;
        break;
      }
      case Kind::Item: {
        EndParagraph();
        if (cell) break;
        std::string marker;
        if (!lists.empty() && lists.back().ordered) marker = std::to_string(lists.back().next++) + (listCount % 2 ? ". " : ") ");
        else marker = listCount % 2 ? "- " : "* ";
        containers.push_back({false, marker});
        break;
      }
      case Kind::Pre:
        EndParagraph();
        ++pre;
        codeText.clear();
        break;
      case Kind::Code:
        Reopen();
        WriteSpace();
        ++code;
        codeText.clear();
        break;
      case Kind::Span: {
        const auto& name = tag.name;
        if (name == "b" || name == "strong") OpenSpan("**", "**");
        else if (name == "del" || name == "s" || name == "strike") OpenSpan("~~", "~~");
        else OpenSpan("*", "*");
        break;
      }
      case Kind::Link: {
        const auto href = tag.Value("href");
        const bool inLink = std::any_of(spans.begin(), spans.end(), [](const Span& span) { return span.opener == "["; });
        if (href.empty() || inLink) {
          elements.back().kind = Kind::Other;
          break;
        }
        OpenSpan("[", "](<" + Target(href) + ">)");
        linked = true;
        if (!HasScheme(href)) {
          pageLinks.push_back({{}, links.back()});
          openLink = pageLinks.size() - 1;
        }
        break;
      }
      case Kind::Table:
        if (++table == 1) {
          EndParagraph();
          rows.clear();
        }
        break;
      case Kind::Row:
        if (table == 1) {
          EndCell();
          rows.emplace_back();
        }
        break;
      case Kind::Cell:
        if (table == 1) {
          EndCell();
          if (rows.empty()) rows.emplace_back();
          cell = true;
          line.clear();
          space = false;
        }
        break;
      default: break;
    }
    // Not in headings, which keep the reader's heading font, nor in code.
    if (styles && kind != Kind::Skip && kind != Kind::Svg && !heading && !pre && !code) OpenFont(tag);
  }

  void Close(const std::string& name) {
    const auto found = std::find_if(elements.rbegin(), elements.rend(), [&](const Element& element) {
      return element.name == name;
    });
    if (found == elements.rend()) return;   // a stray end tag
    const auto count = static_cast<size_t>(found - elements.rbegin()) + 1;
    for (size_t i = 0; i < count; ++i) {
      const auto element = elements.back();
      elements.pop_back();
      End(element);
    }
  }

  void End(const Element& element) {
    if (skip) {
      if (element.kind == Kind::Skip) --skip;
      return;
    }
    if (element.font) {     // opened last, so closed first
      CloseSpan();
      if (!fontStack.empty()) fontStack.pop_back();
    }
    switch (element.kind) {
      case Kind::Svg: --svg; break;
      case Kind::Block:
        if (element.name == "dt") CloseSpan();
        EndParagraph();
        break;
      case Kind::Heading:
        EndParagraph();
        heading = 0;
        break;
      case Kind::Quote:
        EndParagraph();
        if (!cell && !containers.empty()) {
          containers.pop_back();
          // A truly blank line, so what follows cannot continue the quote.
          if (!out.ends_with("\n\n")) out += '\n';
        }
        break;
      case Kind::List:
        EndParagraph();
        if (!lists.empty()) lists.pop_back();
        break;
      case Kind::Item:
        EndParagraph();
        if (!cell && !containers.empty()) containers.pop_back();
        break;
      case Kind::Pre:
        if (--pre == 0) CodeBlock();
        break;
      case Kind::Code:
        if (--code == 0) CodeSpan();
        break;
      case Kind::Span:
        CloseSpan();
        break;
      case Kind::Link:
        openLink = std::string::npos;
        CloseSpan();
        break;
      case Kind::Table:
        if (--table == 0) {
          EndCell();
          WriteTable();
        }
        break;
      case Kind::Cell:
        if (table == 1) EndCell();
        break;
      default: break;
    }
  }

  // ----- inline text -----

  void Text(std::string_view input) {
    if (skip || svg) return;
    // Control characters are not text, and some mark fonts here.
    std::string kept;
    for (const char ch : input) {
      if (static_cast<unsigned char>(ch) >= 9) kept += ch;
    }
    const std::string_view text = kept;
    if (pre) { codeText += text; return; }
    if (code) { codeText += text; return; }
    if (table && !cell) return;
    static constexpr std::string_view indent = "\xE3\x80\x80";   // U+3000
    for (size_t i = 0; i < text.size(); ++i) {
      const char ch = text[i];
      // Books made from plain text often lost their line breaks, leaving a
      // whole chapter in one paragraph with each old paragraph's "　　"
      // indent inside it: that indent starts a new paragraph.
      if (text.substr(i).starts_with(indent) && text.substr(i + indent.size()).starts_with(indent) && !heading &&
          !cell && openLink == std::string::npos) {
        if (const char last = LastShown(line, line.size()); last && last != '\n') {
          while (i < text.size() && (Space(text[i]) || text.substr(i).starts_with(indent)))
            i += Space(text[i]) ? 1 : indent.size();
          --i;
          EndParagraph();
          continue;
        }
      }
      if (Space(ch)) { space = plainSpace = true; continue; }
      ++textBytes;
      if (plainSpace && !plain.empty()) plain += ' ';
      plain += ch;
      if (openLink != std::string::npos) {
        ++linkBytes;
        auto& title = pageLinks[openLink].title;
        if (plainSpace && !title.empty()) title += ' ';
        title += ch;
      }
      plainSpace = false;
      Reopen();
      WriteSpace();
      if (strchr("\\`*_[]<>#!|~&", ch)) line += '\\';
      line += ch;
    }
  }

  // The pending space, unless it would land just inside an opener ("** x"):
  // then it goes before the openers instead.
  void WriteSpace() {
    if (!space) return;
    space = false;
    if (const char last = LastShown(line, line.size()); !last || last == '\n') return;
    const auto open = std::find_if(spans.begin(), spans.end(), [&](const Span& span) {
      return span.start != std::string::npos && span.end == line.size();
    });
    if (open == spans.end()) { line += ' '; return; }
    if (const char before = LastShown(line, open->start); before && before != ' ' && before != '\n') {
      line.insert(open->start, 1, ' ');
      for (auto& span : spans) {
        if (span.start != std::string::npos && span.start >= open->start) { ++span.start; ++span.end; }
      }
    }
  }

  void OpenSpan(std::string opener, std::string closer) {
    spans.push_back({std::move(opener), std::move(closer)});
  }

  // Writes the openers of spans that are not yet in this paragraph; they
  // wait for text so that an empty span leaves no stray markers.
  void Reopen() {
    for (auto& span : spans) {
      if (span.start != std::string::npos) continue;
      if (space) WriteSpace();
      span.start = line.size();
      line += span.opener;
      span.end = line.size();
    }
  }

  void CloseSpan() {
    if (spans.empty()) return;
    const auto span = spans.back();
    spans.pop_back();
    Finish(span);
  }

  void Finish(const Span& span) {
    if (span.start == std::string::npos) return;
    if (line.size() == span.end) line.resize(span.start);   // nothing inside
    else line += span.closer;
  }

  void Break() {
    if (pre) { codeText += '\n'; return; }
    plainSpace = true;
    if (const char last = LastShown(line, line.size()); heading || cell || !last || last == '\n') {
      space = true;
      return;
    }
    space = false;
    line += "\\\n";
  }

  // A picture standing for a character the fonts may lack (a "gaiji") is
  // sized in em by its style, or is one em high by its class; returns the
  // Markdown title that keeps that size ("em:WxH"), or nothing.
  static std::string EmSize(const Tag& tag) {
    const auto style = Lower(tag.Value("style"));
    const auto length = [&](std::string_view name) {
      for (size_t at = style.find(name); at != std::string::npos; at = style.find(name, at + 1)) {
        if (at && !strchr("; \t\n{", style[at - 1])) continue;
        size_t i = at + name.size();
        while (i < style.size() && Space(style[i])) ++i;
        if (i >= style.size() || style[i] != ':') continue;
        ++i;
        while (i < style.size() && Space(style[i])) ++i;
        char* end = nullptr;
        const double value = strtod(style.c_str() + i, &end);
        if (end != style.c_str() + i && std::string_view(end).starts_with("em") && value > 0 && value <= 50)
          return value;
      }
      return 0.0;
    };
    double width = length("width"), height = length("height");
    if (!width && !height && HasWord(Lower(tag.Value("class")), "gaiji")) height = 1;
    if (!width && !height) return {};
    char text[64];
    snprintf(text, sizeof text, "%gx%g", width, height);
    return Narrow(std::wstring(PictureEmTitle)) + text;
  }

  void Picture(const std::string& src, const std::string& alt, const std::string& title = {}) {
    if (src.empty() || skip) return;
    if (HasScheme(src)) return;   // remote pictures are never fetched
    const auto key = TargetKey(archive, directory, src);
    if (!archive.Name(key)) return;
    if (table && !cell) return;
    Reopen();
    WriteSpace();
    pictures.push_back(key);
    line += "![";
    for (const char ch : Collapse(alt)) {
      if (static_cast<unsigned char>(ch) < 9) continue;
      if (strchr("\\`*_[]<>#!|~&", ch)) line += '\\';
      line += ch;
    }
    line += "](<" + Narrow(std::wstring(PicturePrefix)) + std::to_string(pictures.size() - 1) + ">" +
      (title.empty() ? "" : " \"" + title + "\"") + ")";
  }

  // The Markdown target of a link: web links as they are, links within the
  // book as "#epub-N".
  std::string Target(const std::string& href) {
    std::string target;
    if (HasScheme(href)) target = href;
    else {
      links.push_back(TargetKey(archive, directory, href, file));
      target = "#" + Narrow(std::wstring(LinkPrefix)) + std::to_string(links.size() - 1);
    }
    std::string safe;
    for (const char ch : target) {
      if (ch == '<') safe += "%3C";
      else if (ch == '>') safe += "%3E";
      else if (ch == '|') safe += "%7C";
      else if (ch == '\n' || ch == '\r' || static_cast<unsigned char>(ch) < 9) continue;
      else safe += ch;
    }
    return safe;
  }

  void CodeSpan() {
    const auto text = Collapse(codeText);
    codeText.clear();
    if (text.empty()) return;
    size_t longest = 0, run = 0;
    for (const char ch : text) {
      run = ch == '`' ? run + 1 : 0;
      longest = std::max(longest, run);
    }
    const std::string fence(longest + 1, '`');
    const bool pad = text.front() == '`' || text.back() == '`';
    line += fence + (pad ? " " : "") + (cell ? Escape(text, "|") : text) + (pad ? " " : "") + fence;
  }

  static std::string Escape(const std::string& text, const char* special) {
    std::string result;
    for (const char ch : text) {
      if (strchr(special, ch)) result += '\\';
      result += ch;
    }
    return result;
  }

  void CodeBlock() {
    std::string text;
    for (const char ch : codeText) if (ch != '\r') text += ch;
    codeText.clear();
    if (text.starts_with('\n')) text.erase(0, 1);
    while (!text.empty() && Space(text.back())) text.pop_back();
    if (text.empty()) return;
    if (cell) {
      space = true;
      Text(text);
      return;
    }
    size_t longest = 0, run = 0;
    for (const char ch : text) {
      run = ch == '`' ? run + 1 : 0;
      longest = std::max(longest, run);
    }
    const std::string fence(std::max<size_t>(3, longest + 1), '`');
    Write(fence + "\n" + text + "\n" + fence);
  }

  // ----- blocks -----

  void EndParagraph() {
    if (cell) {
      space = !line.empty();
      return;
    }
    // Spans stay open across the break and open again in the next paragraph.
    for (auto it = spans.rbegin(); it != spans.rend(); ++it) {
      Finish(*it);
    }
    for (auto& span : spans) span.start = std::string::npos;
    std::string text = std::move(line);
    line.clear();
    space = false;
    const auto words = std::move(plain);
    const bool hasLink = linked;
    plain.clear();
    plainSpace = linked = false;
    {
      // A trailing break or space goes, even inside font runs that end here.
      size_t tail = text.size();
      while (tail && text[tail - 1] == FontClose) --tail;
      const std::string closers = text.substr(tail);
      text.resize(tail);
      while (text.ends_with("\\\n")) text.resize(text.size() - 2);
      while (!text.empty() && text.back() == ' ') text.pop_back();
      text += closers;
    }
    if (!LastShown(text, text.size())) return;
    // Text that would read as Markdown at the start of a line: a list
    // marker, a numbered item, a rule or a setext underline.
    std::string safe;
    size_t start = 0;
    while (start < text.size()) {
      auto end = text.find('\n', start);
      if (end == std::string::npos) end = text.size();
      std::string part = text.substr(start, end - start);
      const auto lead = MarkerPrefix(part);
      size_t digits = 0;
      while (lead + digits < part.size() && part[lead + digits] >= '0' && part[lead + digits] <= '9') ++digits;
      if (lead < part.size() && strchr("-+=", part[lead])) part.insert(lead, 1, '\\');
      else if (digits && lead + digits < part.size() && (part[lead + digits] == '.' || part[lead + digits] == ')'))
        part.insert(lead + digits, 1, '\\');
      safe += part;
      if (end < text.size()) safe += '\n';
      start = end + 1;
    }
    if (heading) {
      safe = WithoutMarkers(safe);
      for (auto& ch : safe) if (ch == '\n') ch = ' ';
      Write(std::string(heading, '#') + " " + safe);
      ++headings;
      return;
    }
    if (containers.empty() && !hasLink && words.size() <= 160) {
      try {
        if (const auto rank = ChapterRank(FromUtf8(words))) styled.push_back({words, rank, out.size()});
      } catch (const std::exception&) {}
    }
    Write(safe);
  }

  // Writes a block, each line behind the quote and list prefixes, followed
  // by a blank line.
  void Write(const std::string& block) {
    size_t start = 0;
    bool first = true;
    while (start <= block.size()) {
      auto end = block.find('\n', start);
      if (end == std::string::npos) end = block.size();
      std::string prefix;
      for (auto& container : containers) {
        if (container.quote) prefix += "> ";
        else prefix += first && !container.used ? container.marker : std::string(container.marker.size(), ' ');
      }
      out += prefix;
      Append(std::string_view(block).substr(start, end - start));
      out += '\n';
      first = false;
      for (auto& container : containers) container.used = true;
      start = end + 1;
    }
    std::string blank;
    for (const auto& container : containers) blank += container.quote ? "> " : std::string(container.marker.size(), ' ');
    while (!blank.empty() && blank.back() == ' ') blank.pop_back();
    out += blank + "\n";
  }

  // Adds text to `out`, turning font markers into runs.
  void Append(std::string_view text) {
    for (size_t at = 0; at < text.size(); ++at) {
      const char ch = text[at];
      if (ch == FontOpen) {
        const auto end = text.find(FontFace, at);
        if (end == std::string_view::npos) break;
        openRuns.emplace_back(out.size(), static_cast<unsigned>(atoi(std::string(text.substr(at + 1, end - at - 1)).c_str())));
        at = end;
      } else if (ch == FontClose) {
        if (openRuns.empty()) continue;
        const auto [runStart, face] = openRuns.back();
        openRuns.pop_back();
        if (out.size() > runStart) {
          fontRuns.push_back({runStart, out.size(), face});
          runDepths.push_back(openRuns.size());
        }
      } else if (static_cast<unsigned char>(ch) >= 9) out += ch;
    }
  }

  void EndCell() {
    if (!cell) return;
    for (auto it = spans.rbegin(); it != spans.rend(); ++it) Finish(*it);
    for (auto& span : spans) span.start = std::string::npos;
    std::string text = std::move(line);
    line.clear();
    space = false;
    cell = false;
    plain.clear();
    plainSpace = linked = false;
    for (auto& ch : text) if (ch == '\n') ch = ' ';
    while (text.ends_with("\\ ")) text.resize(text.size() - 2);
    while (!text.empty() && text.back() == ' ') text.pop_back();
    if (rows.empty()) rows.emplace_back();
    rows.back().push_back(std::move(text));
  }

  void WriteTable() {
    rows.erase(std::remove_if(rows.begin(), rows.end(), [](const auto& row) { return row.empty(); }), rows.end());
    size_t columns = 0;
    for (const auto& row : rows) columns = std::max(columns, row.size());
    if (!columns) return;
    std::string block;
    const auto writeRow = [&](const std::vector<std::string>& row) {
      block += "|";
      for (size_t i = 0; i < columns; ++i) block += " " + (i < row.size() ? row[i] : std::string()) + " |";
      block += "\n";
    };
    writeRow(rows[0]);
    block += "|";
    for (size_t i = 0; i < columns; ++i) block += " --- |";
    block += "\n";
    for (size_t i = 1; i < rows.size(); ++i) writeRow(rows[i]);
    block.pop_back();
    rows.clear();
    Write(block);
  }
};

// ===================== Package and contents =======================

struct Item {
  std::string path;
  std::string type;
  std::string properties;
};

struct Pending {
  std::string title;
  std::string href;
  unsigned level;
  bool done = false;
};

// EPUB 3: the <nav epub:type="toc"> of the navigation document.
std::vector<Pending> NavContents(std::string_view xhtml) {
  std::vector<Pending> entries;
  std::vector<size_t> open;     // index in `entries` of each open <li>
  int navs = 0, tocNav = 0;     // open <nav> elements; the toc's depth, 0 when outside
  unsigned depth = 0;           // <ol> nesting inside the toc
  bool finished = false;
  Scan(xhtml, [&](const Tag& tag) {
    if (finished) return;
    if (tag.name == "nav") {
      if (!tag.closing) {
        ++navs;
        if (!tocNav && HasWord(tag.Value("epub:type"), "toc")) tocNav = navs;
      } else {
        if (navs == tocNav) finished = true;
        --navs;
      }
      return;
    }
    if (!tocNav) return;
    if (tag.name == "ol" || tag.name == "ul") {
      if (!tag.closing) {
        ++depth;
        if (!open.empty()) entries[open.back()].done = true;
      } else if (depth) --depth;
    } else if (tag.name == "li") {
      if (!tag.closing) {
        if (entries.size() >= MaxContents) { finished = true; return; }
        entries.push_back({{}, {}, std::clamp(depth, 1u, MaxDepth)});
        open.push_back(entries.size() - 1);
      } else if (!open.empty()) {
        entries[open.back()].done = true;
        open.pop_back();
      }
    } else if (tag.name == "a" && !tag.closing && !open.empty() && !entries[open.back()].done) {
      auto& entry = entries[open.back()];
      if (entry.href.empty()) entry.href = tag.Value("href");
    }
  }, [&](std::string_view text) {
    if (finished || !tocNav || open.empty() || entries[open.back()].done) return;
    entries[open.back()].title += text;
  });
  return entries;
}

// EPUB 2: the navMap of the NCX file.
std::vector<Pending> NcxContents(std::string_view xml) {
  std::vector<Pending> entries;
  std::vector<size_t> open;
  bool label = false;           // inside <navLabel><text>
  bool inLabel = false;
  Scan(xml, [&](const Tag& tag) {
    if (tag.name == "navpoint") {
      if (!tag.closing) {
        if (entries.size() >= MaxContents) return;
        if (!open.empty()) entries[open.back()].done = true;
        entries.push_back({{}, {}, std::clamp(static_cast<unsigned>(open.size() + 1), 1u, MaxDepth)});
        open.push_back(entries.size() - 1);
      } else if (!open.empty()) {
        entries[open.back()].done = true;
        open.pop_back();
      }
    } else if (tag.name == "navlabel") inLabel = !tag.closing;
    else if (tag.name == "text") label = !tag.closing && inLabel;
    else if (tag.name == "content" && !tag.closing && !open.empty() && !entries[open.back()].done) {
      auto& entry = entries[open.back()];
      if (entry.href.empty()) entry.href = tag.Value("src");
    }
  }, [&](std::string_view text) {
    if (label && !open.empty() && !entries[open.back()].done) entries[open.back()].title += text;
  });
  return entries;
}

std::string Required(const Archive& archive, std::string_view name) {
  auto bytes = archive.Read(name);
  if (!bytes) throw Damaged();
  return Utf8(std::move(*bytes));
}

// Font obfuscation is listed in encryption.xml too; it hides only fonts,
// which are never read. Anything else means the text is encrypted.
void CheckProtection(const Archive& archive) {
  if (archive.Name("META-INF/rights.xml")) throw std::runtime_error("This EPUB is protected (DRM) and cannot be shown.");
  const auto encryption = archive.Read("META-INF/encryption.xml");
  if (!encryption) return;
  bool protectedText = false;
  Scan(Utf8(*encryption), [&](const Tag& tag) {
    if (tag.name != "encryptionmethod" || tag.closing) return;
    const auto algorithm = tag.Value("algorithm");
    if (algorithm != "http://www.idpf.org/2008/embedding" && algorithm != "http://ns.adobe.com/pdf/enc#RC")
      protectedText = true;
  }, [](std::string_view) {});
  if (protectedText) throw std::runtime_error("This EPUB is protected (DRM) and cannot be shown.");
}

} // namespace

// Whether a Markdown paragraph line shows just `title`: emphasis, escapes
// and link targets aside, and not already a heading, quote or list item.
bool IsTitleLine(std::string_view line, const std::wstring& title) {
  if (line.empty() || strchr("#> -+|`", line[0]) || line.starts_with("* ")) return false;
  std::string shown;
  for (size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (ch == '\\' && i + 1 < line.size()) shown += line[++i];
    else if (ch == '!' && i + 1 < line.size() && line[i + 1] == '[') return false;    // a picture
    else if (ch == ']' && i + 1 < line.size() && line[i + 1] == '(') {
      const auto close = line.find(')', i);
      if (close == std::string_view::npos) return false;
      i = close;
    } else if (!strchr("*_[", ch)) shown += ch;
  }
  const auto squeeze = [](std::string_view text) {
    std::string result;
    for (const char ch : text) if (!Space(ch)) result += ch;
    return result;
  };
  return !shown.empty() && squeeze(shown) == squeeze(ToUtf8(title));
}

Book Parse(std::string bytes) {
  Book book;
  auto archive = std::make_shared<const Archive>(std::move(bytes));
  CheckProtection(*archive);

  // META-INF/container.xml names the package file.
  std::string package;
  Scan(Required(*archive, "META-INF/container.xml"), [&](const Tag& tag) {
    if (tag.name == "rootfile" && !tag.closing && package.empty()) {
      const auto type = tag.Value("media-type");
      if (type.empty() || type == "application/oebps-package+xml") package = tag.Value("full-path");
    }
  }, [](std::string_view) {});
  if (package.empty()) throw std::runtime_error("This EPUB has no package file.");
  package = Join("", package);
  const auto packageDirectory = Directory(package);

  // The package: title, manifest, and the spine (the reading order).
  std::map<std::string, Item> manifest;
  std::vector<std::string> spine;
  std::string ncxId;
  bool metadata = false, title = false;
  std::string titleText;
  Scan(Required(*archive, package), [&](const Tag& tag) {
    if (tag.name == "metadata") metadata = !tag.closing;
    else if (tag.name == "title" && metadata) {
      title = !tag.closing && titleText.empty();
    } else if (tag.name == "item" && !tag.closing) {
      const auto href = tag.Value("href");
      if (!href.empty()) {
        auto path = Join(packageDirectory, href.substr(0, href.find('#')));
        if (const auto* actual = archive->Name(path)) path = *actual;
        manifest[tag.Value("id")] = {path, Lower(tag.Value("media-type")), tag.Value("properties")};
      }
    } else if (tag.name == "spine" && !tag.closing) ncxId = tag.Value("toc");
    else if (tag.name == "itemref" && !tag.closing) spine.push_back(tag.Value("idref"));
  }, [&](std::string_view text) {
    if (title) titleText += text;
  });
  book.title = FromUtf8(Collapse(titleText));

  Styles styles;
  for (const auto& [id, item] : manifest) {
    if (item.type != "text/css") continue;
    if (const auto css = archive->Read(item.path)) styles.AddSheet(Utf8(*css));
  }
  Converter converter(*archive);
  converter.UseStyles(styles);
  size_t chapters = 0;
  for (const auto& id : spine) {
    const auto found = manifest.find(id);
    if (found == manifest.end()) continue;
    const auto& item = found->second;
    if (item.type != "application/xhtml+xml" && item.type != "text/html" && item.type != "application/xml" &&
      item.type != "text/xml" && !item.type.empty())
      continue;
    auto part = archive->Read(item.path);
    if (!part) continue;
    converter.Chapter(item.path, Utf8(std::move(*part)));
    ++chapters;
  }
  if (!chapters) throw std::runtime_error("This EPUB has no readable chapters.");

  const auto offsetOf = [&](const std::string& key) -> size_t {
    if (const auto found = converter.ids.find(key); found != converter.ids.end()) return found->second;
    if (const auto hash = key.find('#'); hash != std::string::npos) {
      if (const auto found = converter.ids.find(key.substr(0, hash)); found != converter.ids.end()) return found->second;
    }
    return std::string::npos;
  };
  for (const auto& key : converter.links) book.anchors.push_back(offsetOf(key));

  // The table of contents: EPUB 3 nav, else the EPUB 2 NCX.
  std::vector<Pending> entries;
  std::string contentsDirectory;
  for (const auto& [id, item] : manifest) {
    if (!HasWord(item.properties, "nav")) continue;
    if (const auto nav = archive->Read(item.path)) {
      entries = NavContents(Utf8(*nav));
      contentsDirectory = Directory(item.path);
    }
    break;
  }
  if (entries.empty()) {
    auto ncx = manifest.find(ncxId);
    if (ncx == manifest.end()) {
      ncx = std::find_if(manifest.begin(), manifest.end(), [](const auto& entry) {
        return entry.second.type == "application/x-dtbncx+xml";
      });
    }
    if (ncx != manifest.end()) {
      if (const auto xml = archive->Read(ncx->second.path)) {
        entries = NcxContents(Utf8(*xml));
        contentsDirectory = Directory(ncx->second.path);
      }
    }
  }
  // An entry without a target of its own (a heading in the nav) leads to
  // where the next entry does.
  size_t next = std::string::npos;
  std::vector<Entry> contents;
  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    const auto text = Collapse(it->title);
    size_t offset = std::string::npos;
    if (!it->href.empty() && !HasScheme(it->href)) offset = offsetOf(TargetKey(*archive, contentsDirectory, it->href));
    if (offset == std::string::npos) offset = next;
    if (text.empty() || offset == std::string::npos) continue;
    next = offset;
    contents.push_back({FromUtf8(text), it->level, offset});
  }
  std::reverse(contents.begin(), contents.end());

  // Many converted books list only their parts, or nothing, in the table of
  // contents, and keep the chapters on contents pages or as styled
  // paragraphs. Those fill it in when they name more places than the book's
  // own contents (or, without one, its headings) does, each nested under
  // the entry it falls in.
  std::vector<Entry> added;     // the entries supplement adds, at their final level
  const auto supplement = [&](std::vector<Entry> found) {
    std::set<size_t> offsets;
    std::set<std::wstring> titles;
    for (const auto& entry : contents) {
      offsets.insert(entry.offset);
      titles.insert(entry.title);
    }
    std::vector<Entry> fresh;
    for (auto& entry : found) {
      if (entry.title.empty() || entry.offset == std::string::npos || titles.contains(entry.title) ||
        !offsets.insert(entry.offset).second)
        continue;
      fresh.push_back(std::move(entry));
    }
    if (fresh.size() <= contents.size() || (contents.empty() && fresh.size() <= converter.headings)) return false;
    std::vector<std::pair<Entry, bool>> all;     // the entry, and whether it is new
    for (auto& entry : contents) all.emplace_back(std::move(entry), false);
    for (auto& entry : fresh) all.emplace_back(std::move(entry), true);
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first.offset < b.first.offset; });
    contents.clear();
    unsigned parent = 0;
    for (auto& [entry, isNew] : all) {
      if (isNew) entry.level = std::min(parent + entry.level, MaxDepth);
      else parent = entry.level;
      if (isNew) added.push_back(entry);
      contents.push_back(std::move(entry));
      if (contents.size() >= MaxContents) break;
    }
    return true;
  };
  // A "back to the contents" link leads to a contents page, not a chapter.
  const auto onContentsPage = [&](size_t offset) {
    return std::any_of(converter.contentsPages.begin(), converter.contentsPages.end(),
      [&](const auto& page) { return offset >= page.first && offset < page.second; });
  };
  std::vector<Entry> linked;
  for (const auto& link : converter.contentsLinks) {
    const auto offset = offsetOf(link.key);
    if (!onContentsPage(offset)) linked.push_back({FromUtf8(link.title), 1, offset});
  }
  if (!supplement(std::move(linked))) {
    bool used[4] = {};
    for (const auto& paragraph : converter.styled) used[paragraph.rank] = true;
    std::vector<Entry> styled;
    for (const auto& paragraph : converter.styled) {
      unsigned level = 1;
      for (unsigned rank = 1; rank < paragraph.rank; ++rank) level += used[rank] ? 1 : 0;
      styled.push_back({FromUtf8(paragraph.title), level, paragraph.offset});
    }
    if (styled.size() >= 2) supplement(std::move(styled));
  }
  // Levels may skip (a nav that starts at depth 2); each entry is at most
  // one deeper than the one before, so the sidebar tree stays well formed.
  unsigned previous = 0;
  for (auto& entry : contents) {
    entry.level = std::min(entry.level, previous + 1);
    previous = entry.level;
  }
  // The paragraphs those entries lead to become headings, so they look
  // like chapter titles; every later offset moves along with the text.
  std::vector<std::pair<size_t, size_t>> inserted;   // where, and how many bytes
  std::sort(added.begin(), added.end(), [](const Entry& a, const Entry& b) { return a.offset < b.offset; });
  std::string& out = converter.out;
  std::string promoted;
  size_t copied = 0;
  for (const auto& entry : added) {
    const auto start = entry.offset;
    if (start < copied || start >= out.size() || (start && out[start - 1] != '\n')) continue;
    const auto end = out.find('\n', start);
    if (end == std::string::npos || out.compare(end, 2, "\n\n") || !IsTitleLine(std::string_view(out).substr(start, end - start), entry.title))
      continue;
    const auto marks = std::string(std::min(entry.level, 6u), '#') + " ";
    promoted.append(out, copied, start - copied);
    promoted += marks;
    copied = start;
    inserted.emplace_back(start, marks.size());
  }
  if (!inserted.empty()) {
    promoted.append(out, copied, std::string::npos);
    out = std::move(promoted);
    const auto moved = [&](size_t offset) {
      if (offset == std::string::npos) return offset;
      size_t shift = 0;
      for (const auto& [at, size] : inserted) {
        if (at >= offset) break;
        shift += size;
      }
      return offset + shift;
    };
    for (auto& anchor : book.anchors) anchor = moved(anchor);
    for (auto& entry : contents) entry.offset = moved(entry.offset);
    for (auto& run : converter.fontRuns) {
      run.start = moved(run.start);
      run.end = moved(run.end);
    }
  }
  converter.FinishFonts();
  book.fonts.faces = std::move(converter.fontFaces);
  book.fonts.runs = std::move(converter.fontRuns);
  book.contents = std::move(contents);
  book.markdown = std::move(converter.out);
  book.pictures = std::move(converter.pictures);
  book.archive = std::move(archive);
  return book;
}

Book Read(const std::filesystem::path& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error) throw std::runtime_error("The file cannot be read.");
  if (size > MaxBookBytes) throw std::runtime_error("This book is too large to show.");
  std::ifstream input(path, std::ios::binary);
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("The file cannot be read.");
  return Parse(std::move(bytes));
}

} // namespace winmr::epub
