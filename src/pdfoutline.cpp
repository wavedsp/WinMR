/************************************************************************
 *
 *  WinMR - PDF Bookmarks
 *
 *  FILE:      pdfoutline.cpp
 *
 *  PURPOSE:   Reads the outline (bookmarks) of a PDF with PDFio, which is
 *             compiled into WinMR. Windows.Data.Pdf renders the pages but
 *             has no way to get at the outline.
 *
 *             Each bookmark's target is resolved to a page index: an
 *             explicit destination array, a named destination (the
 *             catalog's /Names /Dests name tree or the older /Dests
 *             dictionary), or a GoTo action. Bookmark titles are UTF-16 or
 *             PDFDocEncoding and come back as UTF-8.
 *
 *             Every walk is bounded and guarded against cycles, and any
 *             failure just gives fewer (or no) bookmarks: a PDF is still
 *             shown without them.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "pdfengine.h"

#include <pdfio.h>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

extern "C" const unsigned char* winmr_pdfio_obj_string(pdfio_obj_t* obj, size_t* length);

namespace winmr::pdf {
namespace {

constexpr size_t MaxTitleBytes = 1000;
constexpr size_t MaxNameTreeSteps = 1000000;

// PDFDocEncoding where it differs from Latin-1 (0x18-0x1F and 0x80-0xA0).
constexpr char32_t DocLow[8] = {0x02D8, 0x02C7, 0x02C6, 0x02D9, 0x02DD, 0x02DB, 0x02DA, 0x02DC};
constexpr char32_t DocHigh[33] = {
  0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039, 0x203A, 0x2212,
  0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141,
  0x0152, 0x0160, 0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD, 0x20AC};

void AppendUtf8(std::string& out, char32_t c) {
  if (c >= 0xD800 && c <= 0xDFFF) c = 0xFFFD;
  if (c < 0x80) out += static_cast<char>(c);
  else if (c < 0x800) {
    out += static_cast<char>(0xC0 | (c >> 6));
    out += static_cast<char>(0x80 | (c & 0x3F));
  } else if (c < 0x10000) {
    out += static_cast<char>(0xE0 | (c >> 12));
    out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (c & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (c >> 18));
    out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (c & 0x3F));
  }
}

bool ValidUtf8(std::string_view text) {
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    size_t extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 4;
    if (extra > 3 || (extra == 1 && c < 0xC2) || i + extra >= text.size()) return false;
    for (size_t k = 1; k <= extra; ++k) {
      if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
    }
    i += extra + 1;
  }
  return true;
}

// Text string bytes as UTF-8. PDFio has already turned UTF-16 literal
// strings into UTF-8; hex strings arrive as raw bytes.
std::string DecodeText(std::string_view bytes) {
  std::string out;
  const auto byte = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
  if (bytes.size() >= 2 && ((byte(0) == 0xFE && byte(1) == 0xFF) || (byte(0) == 0xFF && byte(1) == 0xFE))) {
    const bool big = byte(0) == 0xFE;
    const auto unit = [&](size_t i) -> char32_t {
      return big ? (byte(i) << 8 | byte(i + 1)) : (byte(i + 1) << 8 | byte(i));
    };
    for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
      char32_t c = unit(i);
      if (c >= 0xD800 && c < 0xDC00 && i + 3 < bytes.size()) {
        const char32_t low = unit(i + 2);
        if (low >= 0xDC00 && low <= 0xDFFF) {
          c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
          i += 2;
        }
      }
      AppendUtf8(out, c);
    }
    return out;
  }
  if (bytes.size() >= 3 && byte(0) == 0xEF && byte(1) == 0xBB && byte(2) == 0xBF) bytes.remove_prefix(3);
  if (ValidUtf8(bytes)) return std::string(bytes);
  for (size_t i = 0; i < bytes.size(); ++i) {
    const unsigned char c = byte(i);
    if (c >= 0x18 && c <= 0x1F) AppendUtf8(out, DocLow[c - 0x18]);
    else if (c >= 0x80 && c <= 0xA0) AppendUtf8(out, DocHigh[c - 0x80]);
    else AppendUtf8(out, c);
  }
  return out;
}

// Control characters (line breaks in long titles) become spaces, runs of
// spaces one, and the ends are trimmed. Very long titles are cut short.
std::string CleanTitle(const std::string& text) {
  std::string out;
  for (const char c : text) {
    const bool space = static_cast<unsigned char>(c) < 0x20 || c == ' ';
    if (space) {
      if (!out.empty() && out.back() != ' ') out += ' ';
    } else out += c;
    if (out.size() >= MaxTitleBytes) {
      // Back off to the start of a UTF-8 sequence.
      while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
      if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xC0) out.pop_back();
      out += "\xE2\x80\xA6";
      break;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

pdfio_dict_t* DictOf(pdfio_dict_t* dict, const char* key) {
  if (auto* direct = pdfioDictGetDict(dict, key)) return direct;
  auto* object = pdfioDictGetObj(dict, key);
  return object ? pdfioObjGetDict(object) : nullptr;
}

pdfio_array_t* ArrayOf(pdfio_dict_t* dict, const char* key) {
  if (auto* direct = pdfioDictGetArray(dict, key)) return direct;
  auto* object = pdfioDictGetObj(dict, key);
  return object ? pdfioObjGetArray(object) : nullptr;
}

// A string's bytes as stored: the key of a name tree entry, or a title.
bool StringOf(pdfio_valtype_t type, const char* text, const unsigned char* data, size_t length, std::string& out) {
  if (type == PDFIO_VALTYPE_STRING && text) out = text;
  else if (type == PDFIO_VALTYPE_BINARY && data) out.assign(reinterpret_cast<const char*>(data), length);
  else return false;
  return true;
}

// A string stored as an object of its own (src/pdfiostring.c).
bool ObjectString(pdfio_obj_t* object, std::string& out) {
  size_t length = 0;
  const auto* data = winmr_pdfio_obj_string(object, &length);
  return StringOf(PDFIO_VALTYPE_BINARY, nullptr, data, length, out);
}

bool DictString(pdfio_dict_t* dict, const char* key, std::string& out) {
  const auto type = pdfioDictGetType(dict, key);
  size_t length = 0;
  if (type == PDFIO_VALTYPE_INDIRECT) return ObjectString(pdfioDictGetObj(dict, key), out);
  if (type == PDFIO_VALTYPE_STRING) return StringOf(type, pdfioDictGetString(dict, key), nullptr, 0, out);
  if (type == PDFIO_VALTYPE_BINARY) {
    const auto* data = pdfioDictGetBinary(dict, key, &length);
    return StringOf(type, nullptr, data, length, out);
  }
  return false;
}

bool ArrayString(pdfio_array_t* array, size_t n, std::string& out) {
  const auto type = pdfioArrayGetType(array, n);
  size_t length = 0;
  if (type == PDFIO_VALTYPE_INDIRECT) return ObjectString(pdfioArrayGetObj(array, n), out);
  if (type == PDFIO_VALTYPE_STRING) return StringOf(type, pdfioArrayGetString(array, n), nullptr, 0, out);
  if (type == PDFIO_VALTYPE_BINARY) {
    const auto* data = pdfioArrayGetBinary(array, n, &length);
    return StringOf(type, nullptr, data, length, out);
  }
  return false;
}

// A destination as found: an array, a dictionary holding /D, or a name.
struct Target {
  pdfio_array_t* array = nullptr;
  pdfio_dict_t* dict = nullptr;
  std::string name;
  bool named = false;
};

Target TargetOf(pdfio_dict_t* dict, const char* key) {
  Target target;
  switch (pdfioDictGetType(dict, key)) {
    case PDFIO_VALTYPE_ARRAY: target.array = pdfioDictGetArray(dict, key); break;
    case PDFIO_VALTYPE_DICT: target.dict = pdfioDictGetDict(dict, key); break;
    case PDFIO_VALTYPE_NAME:
      if (const char* name = pdfioDictGetName(dict, key)) {
        target.name = name;
        target.named = true;
      }
      break;
    case PDFIO_VALTYPE_STRING:
    case PDFIO_VALTYPE_BINARY: target.named = DictString(dict, key, target.name); break;
    case PDFIO_VALTYPE_INDIRECT:
      if (auto* object = pdfioDictGetObj(dict, key)) {
        target.array = pdfioObjGetArray(object);
        target.dict = pdfioObjGetDict(object);
        if (!target.array && !target.dict) target.named = ObjectString(object, target.name);
      }
      break;
    default: break;
  }
  return target;
}

Target TargetAt(pdfio_array_t* array, size_t n) {
  Target target;
  switch (pdfioArrayGetType(array, n)) {
    case PDFIO_VALTYPE_ARRAY: target.array = pdfioArrayGetArray(array, n); break;
    case PDFIO_VALTYPE_DICT: target.dict = pdfioArrayGetDict(array, n); break;
    case PDFIO_VALTYPE_INDIRECT:
      if (auto* object = pdfioArrayGetObj(array, n)) {
        target.array = pdfioObjGetArray(object);
        target.dict = pdfioObjGetDict(object);
        if (!target.array && !target.dict) target.named = ObjectString(object, target.name);
      }
      break;
    default: break;
  }
  return target;
}

class OutlineReader {
public:
  explicit OutlineReader(pdfio_file_t* file) : file(file) {
    const size_t count = pdfioFileGetNumPages(file);
    for (size_t i = 0; i < count; ++i) {
      if (auto* page = pdfioFileGetPage(file, i)) pageIndex.emplace(pdfioObjGetNumber(page), static_cast<int>(i));
    }
    pages = static_cast<int>(count);
  }

  std::vector<OutlineItem> Read() {
    pdfio_dict_t* catalog = pdfioFileGetCatalog(file);
    pdfio_dict_t* outlines = catalog ? DictOf(catalog, "Outlines") : nullptr;
    if (outlines) Walk(pdfioDictGetObj(outlines, "First"), 1);
    return std::move(items);
  }

private:
  void Walk(pdfio_obj_t* object, unsigned level) {
    while (object && items.size() < MaxOutlineItems) {
      if (!visited.insert(pdfioObjGetNumber(object)).second) return;
      pdfio_dict_t* item = pdfioObjGetDict(object);
      if (!item) return;
      std::string raw;
      auto title = DictString(item, "Title", raw) ? CleanTitle(DecodeText(raw)) : std::string{};
      if (title.empty()) title = "(untitled)";
      items.push_back({std::move(title), level, PageOf(item)});
      if (level < MaxOutlineDepth) Walk(pdfioDictGetObj(item, "First"), level + 1);
      object = pdfioDictGetObj(item, "Next");
    }
  }

  int PageOf(pdfio_dict_t* item) {
    if (pdfioDictGetType(item, "Dest") != PDFIO_VALTYPE_NONE) return Resolve(TargetOf(item, "Dest"), 0);
    pdfio_dict_t* action = DictOf(item, "A");
    if (!action) return -1;
    const char* type = pdfioDictGetName(action, "S");
    if (!type || std::strcmp(type, "GoTo") != 0) return -1;
    return Resolve(TargetOf(action, "D"), 0);
  }

  int Resolve(const Target& target, int depth) {
    if (target.array) return PageOfArray(target.array);
    // A named destination's value may be a dictionary with the array in /D.
    if (target.dict && depth < 4) return Resolve(TargetOf(target.dict, "D"), depth + 1);
    if (target.named && depth == 0) {
      LoadNames();
      const auto found = names.find(target.name);
      return found == names.end() ? -1 : found->second;
    }
    return -1;
  }

  // [page /XYZ left top zoom] and the like; only the page is used. Some
  // writers put a page number where the page reference belongs.
  int PageOfArray(pdfio_array_t* array) {
    if (pdfioArrayGetSize(array) == 0) return -1;
    if (pdfioArrayGetType(array, 0) == PDFIO_VALTYPE_NUMBER) {
      const double number = pdfioArrayGetNumber(array, 0);
      return number >= 0 && number < pages ? static_cast<int>(number) : -1;
    }
    auto* page = pdfioArrayGetObj(array, 0);
    if (!page) return -1;
    const auto found = pageIndex.find(pdfioObjGetNumber(page));
    return found == pageIndex.end() ? -1 : found->second;
  }

  // All named destinations, resolved to pages once, the first time a
  // bookmark needs one.
  void LoadNames() {
    if (namesLoaded) return;
    namesLoaded = true;
    pdfio_dict_t* catalog = pdfioFileGetCatalog(file);
    if (!catalog) return;
    if (pdfio_dict_t* dests = DictOf(catalog, "Dests")) {
      const size_t count = pdfioDictGetNumPairs(dests);
      for (size_t i = 0; i < count && i < MaxNameTreeSteps; ++i) {
        if (const char* key = pdfioDictGetKey(dests, i)) names.emplace(key, Resolve(TargetOf(dests, key), 1));
      }
    }
    pdfio_dict_t* tree = DictOf(catalog, "Names");
    if (tree) tree = DictOf(tree, "Dests");
    std::unordered_set<size_t> nodes;
    size_t steps = 0;
    WalkNames(tree, nodes, steps, 0);
  }

  void WalkNames(pdfio_dict_t* node, std::unordered_set<size_t>& nodes, size_t& steps, int depth) {
    if (!node || depth > 64) return;
    if (pdfio_array_t* pairs = ArrayOf(node, "Names")) {
      const size_t count = pdfioArrayGetSize(pairs);
      for (size_t i = 0; i + 1 < count && ++steps < MaxNameTreeSteps; i += 2) {
        std::string key;
        if (ArrayString(pairs, i, key)) names.emplace(std::move(key), Resolve(TargetAt(pairs, i + 1), 1));
      }
    }
    if (pdfio_array_t* kids = ArrayOf(node, "Kids")) {
      const size_t count = pdfioArrayGetSize(kids);
      for (size_t i = 0; i < count && ++steps < MaxNameTreeSteps; ++i) {
        auto* kid = pdfioArrayGetObj(kids, i);
        if (!kid || !nodes.insert(pdfioObjGetNumber(kid)).second) continue;
        WalkNames(pdfioObjGetDict(kid), nodes, steps, depth + 1);
      }
    }
  }

  pdfio_file_t* file;
  int pages = 0;
  std::unordered_map<size_t, int> pageIndex;   // page object number -> index
  std::unordered_set<size_t> visited;          // outline items seen, against cycles
  std::unordered_map<std::string, int> names;  // named destination -> page
  bool namesLoaded = false;
  std::vector<OutlineItem> items;
};

// PDFio reports problems here; carrying on lets it repair what it can.
bool IgnoreError(pdfio_file_t*, const char*, void*) { return true; }

} // namespace

std::vector<OutlineItem> ReadOutline(const std::filesystem::path& path) {
  pdfio_file_t* file = nullptr;
  try {
    const auto utf8 = path.u8string();
    const std::string name(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    file = pdfioFileOpen(name.c_str(), nullptr, nullptr, IgnoreError, nullptr);
    if (!file) return {};
    auto items = OutlineReader(file).Read();
    pdfioFileClose(file);
    return items;
  } catch (...) {
    if (file) pdfioFileClose(file);
    return {};
  }
}

} // namespace winmr::pdf
