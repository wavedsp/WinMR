/************************************************************************
 *
 *  WinMR - Total Commander Lister Plugin
 *
 *  FILE:      lister.cpp
 *
 *  PURPOSE:   WinMR.wlx64, the WinMR reader inside Total Commander's
 *             Lister (F3 / Ctrl+Q): the same Markdown rendering, themes,
 *             pictures, links and collapsible contents sidebar as
 *             WinMR.exe, one document per Lister window instead of tabs.
 *
 *             Lister subclasses the window ListLoad returns to catch its
 *             own keys (Esc, N, P, 1-7 ...), so the reader and the sidebar
 *             keep only navigation and the plugin's shortcuts and post every
 *             other key to that window.
 *
 *             Settings (text size, sidebar, theme) live in the [WinMR]
 *             section of the ini file Lister names in ListSetDefaultParams.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "document.h"
#include "pictures.h"
#include "reader.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

// ===================== Lister plugin interface (listplug.h) =======================

constexpr int lc_copy = 1;
constexpr int lc_newparams = 2;
constexpr int lc_selectall = 3;
constexpr int lc_setpercent = 4;

constexpr int lcp_forceshow = 16;
constexpr int lcp_darkmode = 128;

constexpr int lcs_findfirst = 1;
constexpr int lcs_matchcase = 2;
constexpr int lcs_wholewords = 4;
constexpr int lcs_backwards = 8;

constexpr WORD itm_percent = 0xFFFE;

constexpr int LISTPLUGIN_OK = 0;
constexpr int LISTPLUGIN_ERROR = 1;

// ===================== Plugin constants =======================

constexpr wchar_t ClassName[] = L"WinMR.Lister";
constexpr wchar_t Section[] = L"WinMR";
constexpr char DetectString[] =
  R"(EXT="MD" | EXT="MARKDOWN" | EXT="MDOWN" | EXT="MKD" | EXT="MKDN" | EXT="MDWN")";

constexpr UINT ScrollMessage = WM_APP + 1;   // sync the sidebar and Lister's percent after a scroll
constexpr UINT ReflowTimer = 1;              // re-lay tables out once a resize settles
constexpr UINT RefreshTimer = 2;             // reload when the file changes on disk
constexpr UINT ScaleTimer = 3;               // apply the text size once the wheel rests
constexpr int ScaleStep = 10;
constexpr int SplitterWidth = 6;             // 96 dpi pixels
// The sidebar lists at most this many headings, as in WinMR.exe.
constexpr size_t MaxContents = 2000;

// Context menu
constexpr int CopyCommand = 100;
constexpr int SelectAllCommand = 101;
constexpr int BackCommand = 102;
constexpr int TocCommand = 103;
constexpr int ThemeCommand = 104;
constexpr int LargerCommand = 105;
constexpr int SmallerCommand = 106;
constexpr int ResetScaleCommand = 107;

std::wstring iniPath;            // from ListSetDefaultParams; empty keeps settings for the session only
size_t viewers = 0;              // open plugin windows, so the class is unregistered after the last

HINSTANCE Module() { return reinterpret_cast<HINSTANCE>(&__ImageBase); }

std::wstring ReadSetting(const wchar_t* key, const wchar_t* fallback) {
  if (iniPath.empty()) return fallback;
  wchar_t value[64]{};
  GetPrivateProfileStringW(Section, key, fallback, value, static_cast<DWORD>(std::size(value)), iniPath.c_str());
  return value;
}

int ReadNumber(const wchar_t* key, int fallback) {
  if (iniPath.empty()) return fallback;
  return static_cast<int>(GetPrivateProfileIntW(Section, key, fallback, iniPath.c_str()));
}

void WriteSetting(const wchar_t* key, const std::wstring& value) {
  if (!iniPath.empty()) WritePrivateProfileStringW(Section, key, value.c_str(), iniPath.c_str());
}

std::wstring Widen(const char* text) {
  if (!text) return {};
  const int length = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
  if (length <= 0) return {};
  std::wstring wide(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_ACP, 0, text, -1, wide.data(), length);
  wide.resize(static_cast<size_t>(length) - 1);
  return wide;
}

bool MarkdownExtension(const std::filesystem::path& path) {
  auto extension = path.extension().wstring();
  std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(towlower(ch));
  });
  for (const auto* known : {L".md", L".markdown", L".mdown", L".mkd", L".mkdn", L".mdwn"}) {
    if (extension == known) return true;
  }
  return false;
}

COLORREF Mix(COLORREF base, COLORREF over, int amount) {
  const auto blend = [&](BYTE from, BYTE to) { return static_cast<BYTE>(from + (to - from) * amount / 100); };
  return RGB(blend(GetRValue(base), GetRValue(over)), blend(GetGValue(base), GetGValue(over)),
    blend(GetBValue(base), GetBValue(over)));
}

void Fill(HDC dc, RECT rect, COLORREF color) {
  const HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}

// ===================== Viewer =======================

class Viewer {
public:
  HWND lister = nullptr;           // Lister's window, parent of ours
  HWND window = nullptr;
  HWND reader = nullptr;           // read-only RichEdit
  HWND tree = nullptr;             // contents sidebar
  HFONT tocFont = nullptr;
  int flags = 0;                   // Lister's ShowFlags
  const winmr::Palette* colors = &winmr::AyuLight;
  std::wstring theme = L"auto";    // auto follows Lister's dark mode; dark or light pins it

  std::filesystem::path path;
  std::string source;              // kept so a width or size change re-renders without re-reading
  winmr::Document document;
  winmr::Encoding encoding = winmr::Encoding::Unknown;
  std::filesystem::file_time_type modified{};
  uintmax_t size = 0;
  winmr::PictureCache pictures;
  int renderWidth = 0;
  int renderScale = 0;

  // Documents left by following a link, with the character that was at the
  // top of the reader, for Back (Alt+Left).
  std::vector<std::pair<std::filesystem::path, long>> history;

  std::vector<HTREEITEM> treeItems;
  bool rebuildingTree = false;     // our own tree changes are not user clicks
  bool synchronizingTree = false;
  struct Jump {
    size_t heading = 0;
    LONG scroll = -1;
  } jumped;                        // the heading last chosen, until the reader moves

  UINT dpi = 96;
  int textScale = 100;
  int sidebarWidth = 260;          // 96 dpi pixels
  int actualSidebar = 0;           // as laid out, physical pixels
  bool tocVisible = true;
  bool dragging = false;
  int wheelRemainder = 0;
  int lastPercent = -1;
  bool comInitialized = false;

  // What happens to the WM_CHAR that follows a WM_KEYDOWN in the reader or
  // the sidebar: it goes with its key, so a key Lister gets brings its
  // character along, and a shortcut the plugin handled brings nothing.
  enum class CharRoute { Forward, Local, Swallow } charRoute = CharRoute::Forward;

  Viewer() {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    comInitialized = SUCCEEDED(result);
    textScale = SnapScale(ReadNumber(L"TextScale", 100));
    sidebarWidth = std::clamp(ReadNumber(L"SidebarWidth", 260), 120, 600);
    tocVisible = ReadNumber(L"TocVisible", 1) != 0;
    theme = ReadSetting(L"Theme", L"auto");
  }

  ~Viewer() {
    if (tocFont) DeleteObject(tocFont);
    if (comInitialized) CoUninitialize();
  }

  static Viewer* From(HWND handle) {
    return handle ? reinterpret_cast<Viewer*>(GetWindowLongPtrW(handle, GWLP_USERDATA)) : nullptr;
  }

  int Px(int value) const { return MulDiv(value, static_cast<int>(dpi), 96); }
  int ScaledPx(int value) const { return MulDiv(Px(value), textScale, 100); }

  static int SnapScale(int percent) {
    const int snapped = (percent + ScaleStep / 2) / ScaleStep * ScaleStep;
    return std::clamp(snapped, winmr::MinTextScale, winmr::MaxTextScale);
  }

  // ===================== Set-up =======================

  bool Initialize() {
    dpi = GetDpiForWindow(window);
    reader = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
      WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(1), Module(), nullptr);
    tree = CreateWindowExW(0, WC_TREEVIEWW, L"Table of contents",
      WS_CHILD | WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_INFOTIP,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(2), Module(), nullptr);
    if (!reader || !tree) return false;
    SendMessageW(tree, CCM_SETUNICODEFORMAT, TRUE, 0);
    SendMessageW(reader, EM_EXLIMITTEXT, 0, 128 * 1024 * 1024);
    SendMessageW(reader, EM_SETUNDOLIMIT, 0, 0);
    SendMessageW(reader, EM_SETEDITSTYLE, SES_EXTENDBACKCOLOR, SES_EXTENDBACKCOLOR);
    SendMessageW(reader, EM_SETEVENTMASK, 0, ENM_LINK | ENM_SCROLL);
    SetWindowSubclass(reader, ChildProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(tree, ChildProcedure, 2, reinterpret_cast<DWORD_PTR>(this));
    ChooseTheme();
    ApplyTheme();
    CreateTocFont();
    Layout();
    SetTimer(window, RefreshTimer, 1000, nullptr);
    return true;
  }

  void ChooseTheme() {
    if (theme == L"dark") colors = &winmr::AyuDark;
    else if (theme == L"light") colors = &winmr::AyuLight;
    else colors = (flags & lcp_darkmode) ? &winmr::AyuDark : &winmr::AyuLight;
  }

  void ApplyTheme() {
    const wchar_t* visualStyle = colors->dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(tree, visualStyle, nullptr);
    SetWindowTheme(reader, visualStyle, nullptr);
    TreeView_SetBkColor(tree, colors->sidebar);
    TreeView_SetTextColor(tree, colors->foreground);
    TreeView_SetLineColor(tree, colors->muted);
    SendMessageW(reader, EM_SETBKGNDCOLOR, 0, colors->background);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
  }

  void CreateTocFont() {
    if (tocFont) DeleteObject(tocFont);
    tocFont = CreateFontW(-ScaledPx(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH, L"Segoe UI");
    SendMessageW(tree, WM_SETFONT, reinterpret_cast<WPARAM>(tocFont), TRUE);
    TreeView_SetIndent(tree, ScaledPx(14));
    TreeView_SetItemHeight(tree, ScaledPx(29));
  }

  // ===================== Layout =======================

  bool SidebarShown() const { return tocVisible && !document.headings.empty(); }

  // The sidebar, a divider, then the reader with a little padding above and
  // below it. Horizontal padding is inside the reader, through EM_SETRECT.
  void Layout() {
    RECT rect{};
    GetClientRect(window, &rect);
    const int maximum = std::max(Px(120), static_cast<int>(rect.right) - Px(240));
    actualSidebar = SidebarShown() ? std::min(Px(sidebarWidth), maximum) : 0;
    ShowWindow(tree, actualSidebar ? SW_SHOW : SW_HIDE);
    MoveWindow(tree, 0, Px(8), actualSidebar, std::max(0, static_cast<int>(rect.bottom) - Px(8)), TRUE);
    const int left = actualSidebar ? actualSidebar + Px(SplitterWidth) : 0;
    const int padding = Px(12);
    MoveWindow(reader, left, padding, std::max(0, static_cast<int>(rect.right) - left),
      std::max(0, static_cast<int>(rect.bottom) - 2 * padding), TRUE);
    RECT text{};
    GetClientRect(reader, &text);
    text.left += Px(28);
    text.right = std::max(text.left, text.right - Px(28));
    SendMessageW(reader, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&text));
    if (!dragging) UpdateTreeLabels();
    InvalidateRect(window, nullptr, TRUE);
  }

  RECT Divider() const {
    RECT rect{};
    GetClientRect(window, &rect);
    return {actualSidebar, 0, actualSidebar + Px(SplitterWidth), rect.bottom};
  }

  void Paint() {
    PAINTSTRUCT paint{};
    const HDC dc = BeginPaint(window, &paint);
    RECT rect{};
    GetClientRect(window, &rect);
    if (actualSidebar) {
      Fill(dc, {0, 0, actualSidebar, rect.bottom}, colors->sidebar);
      const auto divider = Divider();
      Fill(dc, divider, dragging ? Mix(colors->sidebar, colors->accent, 40) : colors->sidebar);
      Fill(dc, {divider.right - Px(1), 0, divider.right, rect.bottom}, Mix(colors->background, colors->muted, 35));
      Fill(dc, {divider.right, 0, rect.right, rect.bottom}, colors->background);
    } else Fill(dc, rect, colors->background);
    EndPaint(window, &paint);
  }

  // The width tables are laid out to, in twips: the reader less its insets
  // and some room for the scroll bar.
  int TextWidthTwips() const {
    RECT rect{};
    GetClientRect(reader, &rect);
    return std::max(2400, MulDiv(std::max(0L, rect.right - Px(64)), 1440, static_cast<int>(dpi)));
  }

  // ===================== Document =======================

  // The character at the top left of the reader, which stays at the top
  // when the document is laid out again.
  long TopCharacter() const {
    RECT text{};
    SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    POINTL corner{text.left, text.top};
    return static_cast<long>(SendMessageW(reader, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&corner)));
  }

  // Scrolls `position` to the top of the reader, `context` pixels down.
  void ScrollTo(long position, int context = 0) {
    POINT point{};
    SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), position);
    RECT text{};
    SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    scroll.y = std::max(0L, scroll.y + point.y - text.top - context);
    SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    PostMessageW(window, ScrollMessage, 0, 0);
  }

  // Lays the document out for the current width, theme and text size.
  // `top` is the character to bring back to the top of the reader. The
  // sidebar shows only when there are headings, so the first layout can
  // narrow the reader; tables are then laid out again for the new width.
  bool Render(long top) {
    const auto folder = path.parent_path();
    SendMessageW(reader, WM_SETREDRAW, FALSE, 0);
    for (int pass = 0; pass < 2; ++pass) {
      try {
        auto rendered = winmr::RenderMarkdown(source, TextWidthTwips(), colors->theme, textScale,
          [this, folder](const std::wstring& target) { return pictures.Find(folder, target); });
        winmr::ShowDocument(reader, rendered);
        document = std::move(rendered);
      } catch (const std::exception&) {
        SendMessageW(reader, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(reader, nullptr, TRUE);
        return false;
      }
      renderWidth = TextWidthTwips();
      renderScale = textScale;
      treeItems.clear();
      Layout();
      if (TextWidthTwips() == renderWidth) break;
    }
    jumped = {};
    SendMessageW(reader, WM_SETREDRAW, TRUE, 0);
    if (top > 0) ScrollTo(top);
    InvalidateRect(reader, nullptr, TRUE);
    RebuildTree();
    PostMessageW(window, ScrollMessage, 0, 0);
    return true;
  }

  // Reads and shows `file`. When it cannot be read, the document on screen
  // is kept. `keepPlace` holds the reading position, for a reload.
  bool Open(const std::filesystem::path& file, bool keepPlace = false) {
    try {
      const bool same = file == path;
      const auto stamp = std::filesystem::last_write_time(file);
      const auto bytes = std::filesystem::file_size(file);
      auto newEncoding = same ? encoding : winmr::Encoding::Unknown;
      auto text = winmr::ReadMarkdown(file, newEncoding);
      if (winmr::IsPlainText(file)) text = winmr::AddChapterHeadings(std::move(text));
      const long top = keepPlace ? TopCharacter() : 0;
      path = file;
      source = std::move(text);
      encoding = newEncoding;
      modified = stamp;
      size = bytes;
      if (!keepPlace) {
        POINT origin{};
        SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&origin));
      }
      return Render(top);
    } catch (const std::exception&) {
      return false;
    }
  }

  // Polled once a second, as WinMR.exe does. A file caught mid-write fails
  // to read and is tried again on the next poll.
  void CheckFile() {
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(path, error);
    if (error) return;
    const auto bytes = std::filesystem::file_size(path, error);
    if (!error && (stamp != modified || bytes != size)) Open(path, true);
  }

  // ===================== Contents sidebar =======================

  std::wstring FitLabel(const std::wstring& label, unsigned level) const {
    const HDC dc = GetDC(tree);
    const HGDIOBJ old = SelectObject(dc, tocFont);
    const int available = std::max(Px(24), actualSidebar - Px(28) - static_cast<int>(level + 1) * ScaledPx(14));
    auto result = winmr::FitText(dc, label, available);
    SelectObject(dc, old);
    ReleaseDC(tree, dc);
    return result;
  }

  void RebuildTree() {
    rebuildingTree = true;
    SendMessageW(tree, WM_SETREDRAW, FALSE, 0);
    TreeView_DeleteAllItems(tree);
    treeItems.clear();
    std::vector<std::pair<unsigned, HTREEITEM>> parents;
    const auto shown = std::min(document.headings.size(), MaxContents);
    for (size_t i = 0; i < shown; ++i) {
      const auto& heading = document.headings[i];
      while (!parents.empty() && parents.back().first >= heading.level) parents.pop_back();
      auto label = FitLabel(heading.title, static_cast<unsigned>(parents.size()));
      TVINSERTSTRUCTW insert{};
      insert.hParent = parents.empty() ? TVI_ROOT : parents.back().second;
      insert.hInsertAfter = TVI_LAST;
      insert.item.mask = TVIF_TEXT | TVIF_PARAM;
      insert.item.pszText = label.data();
      insert.item.lParam = static_cast<LPARAM>(i);
      const auto item = TreeView_InsertItem(tree, &insert);
      treeItems.push_back(item);
      parents.emplace_back(heading.level, item);
    }
    for (const auto item : treeItems) TreeView_Expand(tree, item, TVE_EXPAND);
    SendMessageW(tree, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(tree, nullptr, TRUE);
    rebuildingTree = false;
  }

  void UpdateTreeLabels() {
    if (!actualSidebar || treeItems.size() > document.headings.size()) return;
    for (size_t i = 0; i < treeItems.size(); ++i) {
      unsigned depth = 0;
      for (auto parent = TreeView_GetParent(tree, treeItems[i]); parent; parent = TreeView_GetParent(tree, parent)) ++depth;
      auto text = FitLabel(document.headings[i].title, depth);
      TVITEMW item{};
      item.mask = TVIF_TEXT;
      item.hItem = treeItems[i];
      item.pszText = text.data();
      TreeView_SetItem(tree, &item);
    }
  }

  void JumpToHeading(size_t index) {
    if (index >= document.headings.size()) return;
    SetFocus(reader);
    const long position = document.headings[index].position;
    CHARRANGE range{position, position};
    SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    ScrollTo(position, Px(24));
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    jumped = {index, scroll.y};
  }

  // Highlights the section at the top of the reader, or its visible
  // ancestor when it is folded away. A heading chosen in the sidebar stays
  // selected until the reader moves, since near the end of a document it
  // cannot reach the top.
  void FollowScroll() {
    if (document.headings.empty() || treeItems.empty()) return;
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    size_t current = 0;
    if (jumped.scroll == scroll.y && jumped.heading < document.headings.size()) current = jumped.heading;
    else {
      jumped = {};
      const int line = Px(24) + Px(4);
      for (size_t i = 0; i < document.headings.size(); ++i) {
        POINT point{};
        SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), document.headings[i].position);
        if (point.y > line) break;
        current = i;
      }
    }
    if (current >= treeItems.size()) return;
    auto item = treeItems[current];
    for (auto parent = TreeView_GetParent(tree, item); parent; parent = TreeView_GetParent(tree, parent)) {
      if (!(TreeView_GetItemState(tree, parent, TVIS_EXPANDED) & TVIS_EXPANDED)) item = parent;
    }
    synchronizingTree = true;
    TreeView_SelectItem(tree, item);
    synchronizingTree = false;
  }

  void ToggleContents() {
    tocVisible = !tocVisible;
    WriteSetting(L"TocVisible", tocVisible ? L"1" : L"0");
    if (!tocVisible && GetFocus() == tree) SetFocus(reader);
    Layout();
    SetTimer(window, ReflowTimer, 200, nullptr);
  }

  // ===================== Scroll position for Lister =======================

  // Pixels the reader can scroll, measured from the end of the text since
  // RichEdit's scroll bar range is scaled for long documents.
  LONG ScrollRange() const {
    RECT text{};
    SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    const auto count = SendMessageW(reader, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&length), 0);
    POINT end{};
    SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&end), count);
    return std::max(0L, scroll.y + end.y - text.bottom + Px(20));
  }

  // Lister shows how far through the file the reader is.
  void ReportPercent() {
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    const LONG range = ScrollRange();
    const int percent = range > 0 ? std::clamp(MulDiv(scroll.y, 100, range), 0, 100) : 100;
    if (percent == lastPercent) return;
    lastPercent = percent;
    PostMessageW(lister, WM_COMMAND, MAKEWPARAM(static_cast<WORD>(percent), itm_percent),
      reinterpret_cast<LPARAM>(window));
  }

  void SetPercent(int percent) {
    POINT scroll{0, MulDiv(ScrollRange(), std::clamp(percent, 0, 100), 100)};
    SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    PostMessageW(window, ScrollMessage, 0, 0);
  }

  // ===================== Commands =======================

  void SetTextScale(int percent) {
    KillTimer(window, ScaleTimer);
    percent = SnapScale(percent);
    if (percent == textScale) return;
    const long top = TopCharacter();
    textScale = percent;
    WriteSetting(L"TextScale", std::to_wstring(textScale));
    CreateTocFont();
    Render(top);
  }

  void WheelScale(int delta) {
    wheelRemainder += delta;
    const int notches = wheelRemainder / WHEEL_DELTA;
    if (!notches) return;
    wheelRemainder -= notches * WHEEL_DELTA;
    SetTextScale(textScale + notches * ScaleStep);
  }

  void ToggleTheme() {
    colors = colors->dark ? &winmr::AyuLight : &winmr::AyuDark;
    theme = colors->dark ? L"dark" : L"light";
    WriteSetting(L"Theme", theme);
    ApplyTheme();
    Render(TopCharacter());
  }

  // Lister's dark mode changed (lc_newparams). A pinned theme stays.
  void SetFlags(int newFlags) {
    flags = newFlags;
    const auto* before = colors;
    ChooseTheme();
    if (colors == before) return;
    ApplyTheme();
    Render(TopCharacter());
  }

  void Back() {
    if (history.empty()) return;
    const auto [previous, top] = history.back();
    history.pop_back();
    if (Open(previous)) ScrollTo(top);
  }

  // Links are checked by winmr::ResolveLink. A Markdown link replaces the
  // document in this window; Alt+Left comes back. The plugin shows Markdown
  // only, so a PDF opens in the default viewer like a picture.
  void OpenLink(const std::wstring& target) {
    const auto link = winmr::ResolveLink(path, target);
    switch (link.kind) {
      case winmr::LinkAction::Kind::Anchor:
        for (size_t i = 0; i < document.headings.size(); ++i) {
          if (document.headings[i].slug == link.slug) {
            JumpToHeading(i);
            return;
          }
        }
        return;
      case winmr::LinkAction::Kind::Web:
        ShellExecuteW(window, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
      case winmr::LinkAction::Kind::Markdown: {
        history.emplace_back(path, TopCharacter());
        if (!Open(link.path)) {
          history.pop_back();
          MessageBeep(MB_ICONWARNING);
          return;
        }
        if (!link.fragment.empty()) OpenLink(link.fragment);
        return;
      }
      case winmr::LinkAction::Kind::Pdf:
      case winmr::LinkAction::Kind::Book:
      case winmr::LinkAction::Kind::Picture:
        ShellExecuteW(window, L"open", link.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
      case winmr::LinkAction::Kind::Ignore:
        return;
    }
  }

  int Search(const std::wstring& text, int parameters) {
    if (text.empty()) return LISTPLUGIN_ERROR;
    const bool backwards = parameters & lcs_backwards;
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    const auto count = static_cast<LONG>(SendMessageW(reader, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&length), 0));
    FINDTEXTEXW find{};
    find.lpstrText = text.c_str();
    if (parameters & lcs_findfirst) find.chrg = backwards ? CHARRANGE{count, 0} : CHARRANGE{0, -1};
    else find.chrg = backwards ? CHARRANGE{selection.cpMin, 0} : CHARRANGE{selection.cpMax, -1};
    WPARAM options = backwards ? 0 : FR_DOWN;
    if (parameters & lcs_matchcase) options |= FR_MATCHCASE;
    if (parameters & lcs_wholewords) options |= FR_WHOLEWORD;
    if (SendMessageW(reader, EM_FINDTEXTEXW, options, reinterpret_cast<LPARAM>(&find)) < 0) return LISTPLUGIN_ERROR;
    SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&find.chrgText));
    ScrollTo(find.chrgText.cpMin, Px(24));
    return LISTPLUGIN_OK;
  }

  void Command(int command) {
    switch (command) {
      case CopyCommand: SendMessageW(reader, WM_COPY, 0, 0); break;
      case SelectAllCommand: SendMessageW(reader, EM_SETSEL, 0, -1); break;
      case BackCommand: Back(); break;
      case TocCommand: ToggleContents(); break;
      case ThemeCommand: ToggleTheme(); break;
      case LargerCommand: SetTextScale(textScale + ScaleStep); break;
      case SmallerCommand: SetTextScale(textScale - ScaleStep); break;
      case ResetScaleCommand: SetTextScale(100); break;
    }
  }

  void ContextMenu(POINT point) {
    if (point.x == -1 && point.y == -1) {
      RECT rect{};
      GetWindowRect(reader, &rect);
      point = {rect.left + Px(20), rect.top + Px(20)};
    }
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    const HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (selection.cpMin == selection.cpMax ? MF_GRAYED : 0), CopyCommand, L"&Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, SelectAllCommand, L"Select &all\tCtrl+A");
    AppendMenuW(menu, MF_STRING | (history.empty() ? MF_GRAYED : 0), BackCommand, L"&Back\tAlt+Left");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (tocVisible ? MF_CHECKED : 0) | (document.headings.empty() ? MF_GRAYED : 0),
      TocCommand, L"Show c&ontents\tCtrl+B");
    AppendMenuW(menu, MF_STRING | (colors->dark ? MF_CHECKED : 0), ThemeCommand, L"&Dark theme (Ayu Dark)\tCtrl+T");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (textScale >= winmr::MaxTextScale ? MF_GRAYED : 0), LargerCommand, L"&Larger text\tCtrl+Plus");
    AppendMenuW(menu, MF_STRING | (textScale <= winmr::MinTextScale ? MF_GRAYED : 0), SmallerCommand, L"&Smaller text\tCtrl+Minus");
    const auto reset = L"&Normal text size (now " + std::to_wstring(textScale) + L"%)\tCtrl+0";
    AppendMenuW(menu, MF_STRING | (textScale == 100 ? MF_GRAYED : 0), ResetScaleCommand, reset.c_str());
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
    if (command) Command(command);
  }

  // ===================== Keyboard =======================

  // The plugin's own shortcuts, from the reader or the sidebar.
  bool Shortcut(WPARAM key, bool alt) {
    const bool control = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (alt) {
      if (key == VK_LEFT && !control && !shift) {
        Back();
        return true;
      }
      return false;
    }
    if (!control) {
      if (key == VK_F6 && !shift && actualSidebar) {
        SetFocus(GetFocus() == tree ? reader : tree);
        return true;
      }
      return false;
    }
    if (shift) return false;
    switch (key) {
      case 'B': ToggleContents(); return true;
      case 'T': ToggleTheme(); return true;
      case VK_OEM_PLUS: case VK_ADD: SetTextScale(textScale + ScaleStep); return true;
      case VK_OEM_MINUS: case VK_SUBTRACT: SetTextScale(textScale - ScaleStep); return true;
      case '0': case VK_NUMPAD0: SetTextScale(100); return true;
    }
    return false;
  }

  // Keys the control itself needs; everything else belongs to Lister.
  bool Navigation(HWND control, WPARAM key) const {
    const bool controlKey = GetKeyState(VK_CONTROL) < 0;
    switch (key) {
      case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
      case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END:
      case VK_SHIFT: case VK_CONTROL:
        return true;
    }
    if (control == reader) return controlKey && (key == 'C' || key == 'A' || key == VK_INSERT);
    return !controlKey && (key == VK_ADD || key == VK_SUBTRACT || key == VK_MULTIPLY);
  }

  static LRESULT CALLBACK ChildProcedure(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR, DWORD_PTR data) {
    auto& viewer = *reinterpret_cast<Viewer*>(data);
    switch (message) {
      case WM_MOUSEWHEEL:
        // Ctrl+wheel would otherwise zoom RichEdit alone, leaving the sidebar behind.
        if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) {
          viewer.WheelScale(GET_WHEEL_DELTA_WPARAM(wParam));
          return 0;
        }
        break;
      case WM_KEYDOWN:
        if (viewer.Shortcut(wParam, false)) {
          viewer.charRoute = CharRoute::Swallow;
          return 0;
        }
        if (!viewer.Navigation(control, wParam)) {
          viewer.charRoute = CharRoute::Forward;
          PostMessageW(viewer.window, message, wParam, lParam);
          return 0;
        }
        viewer.charRoute = CharRoute::Local;
        break;
      case WM_SYSKEYDOWN:
        if (viewer.Shortcut(wParam, true)) {
          viewer.charRoute = CharRoute::Swallow;
          return 0;
        }
        break;
      case WM_KEYUP:
        if (!viewer.Navigation(control, wParam)) {
          PostMessageW(viewer.window, message, wParam, lParam);
          return 0;
        }
        break;
      case WM_CHAR: {
        const auto route = viewer.charRoute;
        viewer.charRoute = CharRoute::Forward;
        // A forwarded key's character is made again from the posted
        // WM_KEYDOWN by the message loop's TranslateMessage, so the
        // original is dropped rather than doubled.
        if (route != CharRoute::Local) return 0;
        break;
      }
    }
    const auto result = DefSubclassProc(control, message, wParam, lParam);
    if (control == viewer.reader && (message == WM_MOUSEWHEEL || message == WM_VSCROLL || message == WM_KEYUP ||
      message == WM_KEYDOWN)) {
      PostMessageW(viewer.window, ScrollMessage, 0, 0);
    }
    return result;
  }

  // ===================== Window procedure =======================

  void Notify(NMHDR* header) {
    if (header->hwndFrom == tree && !rebuildingTree) {
      if (header->code == TVN_SELCHANGEDW && !synchronizingTree) {
        const auto* change = reinterpret_cast<NMTREEVIEWW*>(header);
        JumpToHeading(static_cast<size_t>(change->itemNew.lParam));
      } else if (header->code == TVN_GETINFOTIPW) {
        auto* tip = reinterpret_cast<NMTVGETINFOTIPW*>(header);
        const auto index = static_cast<size_t>(tip->lParam);
        if (index < document.headings.size())
          wcsncpy_s(tip->pszText, tip->cchTextMax, document.headings[index].title.c_str(), _TRUNCATE);
      }
    } else if (header->hwndFrom == reader && header->code == EN_LINK) {
      const auto* link = reinterpret_cast<ENLINK*>(header);
      if (link->msg != WM_LBUTTONUP) return;
      for (const auto& item : document.links) {
        if (link->chrg.cpMin >= item.start && link->chrg.cpMin < item.end) {
          // Copied first: opening a Markdown link replaces `document`.
          const auto target = item.target;
          OpenLink(target);
          break;
        }
      }
    }
  }

  LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
      case WM_SIZE:
        Layout();
        SetTimer(window, ReflowTimer, 200, nullptr);
        return 0;
      case WM_SETFOCUS:
        SetFocus(reader);
        return 0;
      case WM_ERASEBKGND:
        return 1;
      case WM_PAINT:
        Paint();
        return 0;
      case WM_TIMER:
        if (wParam == ReflowTimer) {
          KillTimer(window, ReflowTimer);
          if (renderWidth != TextWidthTwips()) Render(TopCharacter());
          else UpdateTreeLabels();
        } else if (wParam == RefreshTimer) CheckFile();
        return 0;
      case ScrollMessage:
        FollowScroll();
        ReportPercent();
        return 0;
      case WM_NOTIFY:
        Notify(reinterpret_cast<NMHDR*>(lParam));
        return 0;
      case WM_COMMAND:
        if (reinterpret_cast<HWND>(lParam) == reader && HIWORD(wParam) == EN_VSCROLL)
          PostMessageW(window, ScrollMessage, 0, 0);
        return 0;
      case WM_CONTEXTMENU:
        ContextMenu({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
      case WM_APPCOMMAND:
        if (GET_APPCOMMAND_LPARAM(lParam) == APPCOMMAND_BROWSER_BACKWARD && !history.empty()) {
          Back();
          return TRUE;
        }
        break;
      case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(window, &point);
        const auto divider = Divider();
        if (actualSidebar && PtInRect(&divider, point)) {
          SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
          return TRUE;
        }
        break;
      }
      case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const auto divider = Divider();
        if (actualSidebar && PtInRect(&divider, point)) {
          dragging = true;
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      case WM_MOUSEMOVE:
        if (dragging) {
          sidebarWidth = std::clamp(MulDiv(GET_X_LPARAM(lParam), 96, static_cast<int>(dpi)), 120, 600);
          Layout();
          SetTimer(window, ReflowTimer, 200, nullptr);
        }
        return 0;
      case WM_LBUTTONUP:
      case WM_CAPTURECHANGED:
        if (dragging) {
          dragging = false;
          if (message == WM_LBUTTONUP) ReleaseCapture();
          WriteSetting(L"SidebarWidth", std::to_wstring(sidebarWidth));
          UpdateTreeLabels();
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      case WM_DPICHANGED_AFTERPARENT:
        dpi = GetDpiForWindow(window);
        CreateTocFont();
        Layout();
        Render(TopCharacter());
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }

  static LRESULT CALLBACK Procedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
      auto* viewer = static_cast<Viewer*>(create->lpCreateParams);
      viewer->window = handle;
      SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(viewer));
    }
    auto* viewer = From(handle);
    if (message == WM_NCDESTROY) {
      if (viewer) {
        RemoveWindowSubclass(viewer->reader, ChildProcedure, 1);
        RemoveWindowSubclass(viewer->tree, ChildProcedure, 2);
      }
      SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
      if (viewer && viewers) --viewers;
      delete viewer;
      return DefWindowProcW(handle, message, wParam, lParam);
    }
    return viewer ? viewer->Handle(message, wParam, lParam) : DefWindowProcW(handle, message, wParam, lParam);
  }
};

bool Register() {
  static HMODULE richEdit = LoadLibraryW(L"Msftedit.dll");
  if (!richEdit) return false;
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TREEVIEW_CLASSES};
  InitCommonControlsEx(&controls);
  WNDCLASSEXW windowClass{sizeof(windowClass)};
  if (GetClassInfoExW(Module(), ClassName, &windowClass)) return true;
  windowClass = {sizeof(windowClass)};
  windowClass.lpfnWndProc = Viewer::Procedure;
  windowClass.hInstance = Module();
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = ClassName;
  return RegisterClassExW(&windowClass) != 0;
}

// A class a DLL registers outlives the DLL unless it is unregistered, so it
// goes with the last plugin window.
void Destroy(HWND window) {
  DestroyWindow(window);
  if (!viewers) UnregisterClassW(ClassName, Module());
}

HWND Load(HWND parent, const std::wstring& file, int flags) {
  const std::filesystem::path path(file);
  if (!(flags & lcp_forceshow) && !MarkdownExtension(path)) return nullptr;
  if (!Register()) return nullptr;
  auto owned = std::make_unique<Viewer>();
  owned->lister = parent;
  owned->flags = flags;
  RECT rect{};
  GetClientRect(parent, &rect);
  const HWND window = CreateWindowExW(0, ClassName, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
    0, 0, rect.right, rect.bottom, parent, nullptr, Module(), owned.get());
  if (!window) return nullptr;
  // The window owns the viewer from here; WM_NCDESTROY deletes it.
  auto* viewer = owned.release();
  ++viewers;
  // An unreadable file returns nothing, so Lister falls back to another
  // plugin or its own text view.
  if (!viewer->Initialize() || !viewer->Open(path)) {
    Destroy(window);
    return nullptr;
  }
  SetFocus(viewer->reader);
  return window;
}

} // namespace

// ===================== Exports =======================

extern "C" {

HWND __stdcall ListLoadW(HWND parentWin, WCHAR* fileToLoad, int showFlags) {
  return fileToLoad ? Load(parentWin, fileToLoad, showFlags) : nullptr;
}

HWND __stdcall ListLoad(HWND parentWin, char* fileToLoad, int showFlags) {
  return fileToLoad ? Load(parentWin, Widen(fileToLoad), showFlags) : nullptr;
}

// Next or previous file in the same Lister window (N / P).
int __stdcall ListLoadNextW(HWND, HWND pluginWin, WCHAR* fileToLoad, int showFlags) {
  auto* viewer = Viewer::From(pluginWin);
  if (!viewer || !fileToLoad) return LISTPLUGIN_ERROR;
  const std::filesystem::path path(fileToLoad);
  if (!(showFlags & lcp_forceshow) && !MarkdownExtension(path)) return LISTPLUGIN_ERROR;
  viewer->SetFlags(showFlags);
  viewer->history.clear();
  return viewer->Open(path) ? LISTPLUGIN_OK : LISTPLUGIN_ERROR;
}

int __stdcall ListLoadNext(HWND parentWin, HWND pluginWin, char* fileToLoad, int showFlags) {
  if (!fileToLoad) return LISTPLUGIN_ERROR;
  auto file = Widen(fileToLoad);
  return ListLoadNextW(parentWin, pluginWin, file.data(), showFlags);
}

void __stdcall ListCloseWindow(HWND listWin) {
  if (Viewer::From(listWin)) Destroy(listWin);
}

void __stdcall ListGetDetectString(char* detectString, int maxlen) {
  if (detectString && maxlen > 0) strncpy_s(detectString, static_cast<size_t>(maxlen), DetectString, _TRUNCATE);
}

int __stdcall ListSearchTextW(HWND listWin, WCHAR* searchString, int searchParameter) {
  auto* viewer = Viewer::From(listWin);
  return viewer && searchString ? viewer->Search(searchString, searchParameter) : LISTPLUGIN_ERROR;
}

int __stdcall ListSearchText(HWND listWin, char* searchString, int searchParameter) {
  if (!searchString) return LISTPLUGIN_ERROR;
  auto text = Widen(searchString);
  return ListSearchTextW(listWin, text.data(), searchParameter);
}

int __stdcall ListSendCommand(HWND listWin, int command, int parameter) {
  auto* viewer = Viewer::From(listWin);
  if (!viewer) return LISTPLUGIN_ERROR;
  switch (command) {
    case lc_copy: SendMessageW(viewer->reader, WM_COPY, 0, 0); return LISTPLUGIN_OK;
    case lc_selectall: SendMessageW(viewer->reader, EM_SETSEL, 0, -1); return LISTPLUGIN_OK;
    case lc_setpercent: viewer->SetPercent(parameter); return LISTPLUGIN_OK;
    case lc_newparams: viewer->SetFlags(parameter); return LISTPLUGIN_OK;
  }
  return LISTPLUGIN_ERROR;
}

struct ListDefaultParamStruct {
  int size;
  DWORD PluginInterfaceVersionLow;
  DWORD PluginInterfaceVersionHi;
  char DefaultIniName[MAX_PATH];
};

void __stdcall ListSetDefaultParams(ListDefaultParamStruct* dps) {
  if (dps && dps->size >= static_cast<int>(sizeof(ListDefaultParamStruct))) iniPath = Widen(dps->DefaultIniName);
}

} // extern "C"
