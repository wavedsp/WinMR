/************************************************************************
 *
 *  WinMR - RichEdit Reader
 *
 *  FILE:      reader.cpp
 *
 *  PURPOSE:   See reader.h.
 *
 *  Update:    2026.12 Split out of main.cpp for the Lister plugin
 *
 ************************************************************************/

#include "reader.h"

#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <stdexcept>

namespace winmr {
namespace {

struct Stream {
  const std::string& bytes;
  size_t offset = 0;
};

// Freezes a RichEdit's display through its text object model while it
// lives. WM_SETREDRAW only stops painting: every link marked afterwards
// still lays the whole document out again, which in a long book with
// pictures and a thousand footnote links takes seconds.
class Frozen {
public:
  explicit Frozen(HWND view) {
    IUnknown* unknown = nullptr;
    if (!SendMessageW(view, EM_GETOLEINTERFACE, 0, reinterpret_cast<LPARAM>(&unknown)) || !unknown) return;
    if (FAILED(unknown->QueryInterface(__uuidof(ITextDocument), reinterpret_cast<void**>(&document)))) document = nullptr;
    unknown->Release();
    long count = 0;
    if (document) document->Freeze(&count);
  }
  ~Frozen() {
    if (!document) return;
    long count = 0;
    document->Unfreeze(&count);
    document->Release();
  }
  Frozen(const Frozen&) = delete;
  Frozen& operator=(const Frozen&) = delete;

private:
  ITextDocument* document = nullptr;
};

// EM_STREAMIN pulls the RTF through this callback in chunks.
DWORD CALLBACK StreamIn(DWORD_PTR cookie, LPBYTE buffer, LONG count, LONG* read) {
  auto& input = *reinterpret_cast<Stream*>(cookie);
  const auto remaining = input.bytes.size() - input.offset;
  const auto length = std::min(remaining, static_cast<size_t>(count));
  memcpy(buffer, input.bytes.data() + input.offset, length);
  input.offset += length;
  *read = static_cast<LONG>(length);
  return 0;
}

} // namespace

// GT_DEFAULT leaves the table row marks out. 1200 is the UTF-16 code page.
std::wstring RichText(HWND view) {
  GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
  const auto count = SendMessageW(view, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&length), 0);
  std::wstring text(static_cast<size_t>(count) + 2, L'\0');
  GETTEXTEX get{static_cast<DWORD>(text.size() * sizeof(wchar_t)), GT_RAWTEXT, 1200, nullptr, nullptr};
  const auto copied = SendMessageW(view, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&get),
    reinterpret_cast<LPARAM>(text.data()));
  text.resize(static_cast<size_t>(copied));
  return text;
}

void StreamRtf(HWND view, const std::string& rtf) {
  Stream input{rtf};
  EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&input), 0, StreamIn};
  SendMessageW(view, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&stream));
  if (stream.dwError) throw std::runtime_error("Native Markdown rendering failed.");
}

void ShowDocument(HWND reader, Document& document) {
  const Frozen frozen(reader);
  // A read-only RichEdit drops pictures while streaming RTF in.
  SendMessageW(reader, EM_SETREADONLY, FALSE, 0);
  try {
    StreamRtf(reader, document.rtf);
  } catch (...) {
    SendMessageW(reader, EM_SETREADONLY, TRUE, 0);
    throw;
  }
  SendMessageW(reader, EM_SETREADONLY, TRUE, 0);
  // The renderer predicts where RichEdit puts each heading and link. The
  // prediction is checked against RichEdit's actual text, and only when it
  // misses is a small window around it searched, carrying the difference
  // forward. Each lookup is bounded, so a document with many headings or
  // links maps in linear time.
  const auto text = RichText(reader);
  constexpr long Window = 2048;
  const auto locate = [&](long predicted, long drift, const std::wstring& label) -> long {
    const long size = static_cast<long>(text.size());
    const long expected = std::clamp(predicted + drift, 0L, size);
    if (label.empty() || text.compare(static_cast<size_t>(expected), label.size(), label) == 0) return expected;
    const auto from = static_cast<size_t>(std::max(0L, expected - Window));
    const auto to = static_cast<size_t>(std::min(size, expected + Window + static_cast<long>(label.size())));
    long best = -1;
    for (auto at = text.find(label, from); at != std::wstring::npos && at + label.size() <= to;
      at = text.find(label, at + 1)) {
      const long candidate = static_cast<long>(at);
      if (best < 0 || std::abs(candidate - expected) < std::abs(best - expected)) best = candidate;
      if (candidate >= expected) break;
    }
    return best;
  };
  long drift = 0;
  for (auto& heading : document.headings) {
    const long found = locate(heading.sourcePosition, drift, heading.title);
    // Not found (a title with a line break, say): the prediction is still
    // the best place to jump to.
    if (found < 0) heading.position = std::clamp(heading.sourcePosition + drift, 0L, static_cast<long>(text.size()));
    else {
      heading.position = found;
      drift = found - heading.sourcePosition;
    }
  }
  drift = 0;
  for (auto& link : document.links) {
    const long found = locate(link.sourceStart, drift, link.label);
    if (found < 0) {
      link.start = link.end = -1;   // never matches a click
      continue;
    }
    drift = found - link.sourceStart;
    link.start = found;
    link.end = found + static_cast<long>(link.label.size());
    CHARRANGE range{link.start, link.end};
    SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_LINK;
    format.dwEffects = CFE_LINK;
    SendMessageW(reader, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
  }
  CHARRANGE start{0, 0};
  SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&start));
}

LinkAction ResolveLink(const std::filesystem::path& document, const std::wstring& target) {
  LinkAction action;
  if (target.empty()) return action;
  if (target[0] == L'#') {
    action.kind = LinkAction::Kind::Anchor;
    action.slug = DecodeUrl(std::wstring_view(target).substr(1));
    return action;
  }
  const auto lower = [](std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t ch) {
      return static_cast<wchar_t>(towlower(ch));
    });
    return text;
  };
  const auto scheme = lower(target);
  if (scheme.starts_with(L"https://") || scheme.starts_with(L"http://") || scheme.starts_with(L"mailto:")) {
    action.kind = LinkAction::Kind::Web;
    return action;
  }
  const auto fragment = target.find(L'#');
  const auto file = DecodeUrl(std::wstring_view(target).substr(0, fragment));
  const auto colon = file.find(L':');
  // A colon anywhere but after a drive letter means a URL scheme.
  if (colon != std::wstring::npos && colon != 1) return action;
  action.path = (document.parent_path() / file).lexically_normal();
  const auto extension = lower(action.path.extension().wstring());
  if (extension == L".md" || extension == L".markdown" || extension == L".txt") {
    action.kind = LinkAction::Kind::Markdown;
    if (fragment != std::wstring::npos) action.fragment = target.substr(fragment);
  } else if (extension == L".pdf") {
    action.kind = LinkAction::Kind::Pdf;
  } else if (extension == L".epub") {
    action.kind = LinkAction::Kind::Book;
  } else if (extension == L".png" || extension == L".jpg" || extension == L".jpeg" ||
    extension == L".gif" || extension == L".webp" || extension == L".bmp" ||
    extension == L".tif" || extension == L".tiff" || extension == L".ico") {
    action.kind = LinkAction::Kind::Picture;
  }
  return action;
}

std::wstring FitText(HDC dc, const std::wstring& label, int available) {
  const auto fits = [&](const std::wstring& value) {
    SIZE size{};
    GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size);
    return size.cx <= available;
  };
  if (fits(label)) return label;
  // Binary search for the longest prefix that fits with the ellipsis.
  size_t low = 0;
  size_t high = label.size();
  while (low < high) {
    const auto middle = (low + high + 1) / 2;
    if (fits(label.substr(0, middle) + L"\u2026")) low = middle;
    else high = middle - 1;
  }
  // Never cut between the halves of a surrogate pair.
  if (low && low < label.size() && label[low - 1] >= 0xd800 && label[low - 1] <= 0xdbff) --low;
  return label.substr(0, low) + L"\u2026";
}

} // namespace winmr
