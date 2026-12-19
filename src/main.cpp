/************************************************************************
 *
 *  WinMR - Multi-Reader for Windows
 *
 *  FILE:      main.cpp
 *
 *  PURPOSE:   The application window: tabs, toolbar, contents sidebar,
 *             find bar and status line around a read-only RichEdit reader.
 *
 *             Everything is plain Win32. The reader is the RichEdit control
 *             that ships with Windows (Msftedit.dll), fed the RTF made by
 *             document.cpp, so start-up costs one DLL load and no runtime.
 *             The tab strip, toolbar and status line are painted by hand
 *             into one back buffer, which is why there are no button
 *             controls: hits[] records what was drawn where.
 *
 *             Settings and the open-tab session live in
 *             %USERPROFILE%\.winmr\settings.ini, as WPlayer and WVista keep
 *             theirs in %USERPROFILE%. A second launch hands its files to the
 *             running window and exits.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "document.h"
#include "dictionary.h"
#include "epub.h"
#include "helpwindow.h"
#include "pdfengine.h"
#include "pdfview.h"
#include "pictures.h"
#include "reader.h"
#include "resource.h"
#include "translatepopup.h"
#include "version.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <richedit.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

using winmr::AyuDark;
using winmr::AyuLight;
using winmr::Palette;
using winmr::RichText;

struct MonitorSearch {
  std::wstring device;
  HMONITOR result = nullptr;
};

BOOL CALLBACK FindMonitorCallback(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
  auto* search = reinterpret_cast<MonitorSearch*>(parameter);
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info) && search->device == info.szDevice) {
    search->result = monitor;
    return FALSE;
  }
  return TRUE;
}

HMONITOR FindMonitorByDevice(const std::wstring& device) {
  if (device.empty()) return nullptr;
  MonitorSearch search{device};
  EnumDisplayMonitors(nullptr, nullptr, FindMonitorCallback, reinterpret_cast<LPARAM>(&search));
  return search.result;
}

MONITORINFOEXW MonitorDetails(HMONITOR monitor) {
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (monitor) GetMonitorInfoW(monitor, &info);
  return info;
}

void ClampToMonitorWorkArea(RECT& rect, const RECT& work) {
  const int workWidth = static_cast<int>(work.right - work.left);
  const int workHeight = static_cast<int>(work.bottom - work.top);
  const int width = std::clamp(static_cast<int>(rect.right - rect.left), 1, workWidth);
  const int height = std::clamp(static_cast<int>(rect.bottom - rect.top), 1, workHeight);
  rect.left = std::clamp(static_cast<int>(rect.left), static_cast<int>(work.left),
    static_cast<int>(work.right) - width);
  rect.top = std::clamp(static_cast<int>(rect.top), static_cast<int>(work.top),
    static_cast<int>(work.bottom) - height);
  rect.right = rect.left + width;
  rect.bottom = rect.top + height;
}

// The tab strip shows every open file, ten to a row in at most two rows, so
// nothing is ever scrolled out of sight. Opening more is refused with a warning.
constexpr size_t MaxTabs = 20;
constexpr size_t TabsPerRow = 10;
constexpr int TabRowHeight = 38;   // 96 dpi pixels
// The sidebar lists at most this many headings. Each tree item is a native
// allocation and a text measurement, so a generated file with a million
// headings would otherwise stall the window.
constexpr size_t MaxContents = 2000;

// The active file is polled once a second. A time and size check is one
// metadata call and needs no watcher thread.
constexpr UINT RefreshTimer = 1;
// Tables are laid out to the text width, so a width change means a fresh
// render. The timer waits for a drag or resize to settle before doing it.
constexpr UINT ReflowTimer = 2;
constexpr UINT SmokeTimer = 3;
// Applies the text size once a slider drag pauses, so a large document is
// not rendered again for every pixel the mouse moves.
constexpr UINT ScaleTimer = 4;
// The mouse resting on a word for TranslateTimer shows its translation;
// PopupTimer then watches for the mouse leaving it.
constexpr UINT TranslateTimer = 5;
constexpr UINT PopupTimer = 6;
constexpr UINT ScrollMessage = WM_APP + 1;   // sync the sidebar after RichEdit has scrolled
constexpr UINT OpenMessage = WM_APP + 2;     // open files handed over by a second launch
constexpr UINT WarnMessage = WM_APP + 3;     // report refused files once the window is up
constexpr UINT PdfMessage = WM_APP + 4;      // the PDF view's page, zoom or load state changed
constexpr UINT DictionaryMessage = WM_APP + 5;   // the dictionary finished loading

// Toolbar and keyboard commands
constexpr int OpenCommand = 100;
constexpr int FindCommand = 101;
constexpr int EditCommand = 102;
constexpr int ReloadCommand = 103;
constexpr int TocCommand = 104;
constexpr int FindNextCommand = 105;
constexpr int FindPreviousCommand = 106;
constexpr int HideFindCommand = 107;
constexpr int AboutCommand = 108;
constexpr int ThemeCommand = 109;
// Text size control at the right of the status line
constexpr int SmallerCommand = 110;
constexpr int LargerCommand = 111;
constexpr int ResetScaleCommand = 112;
constexpr int ScaleTrackCommand = 113;
constexpr int PrintCommand = 114;
// The tab menu (right-click on a tab); they act on `menuTab`.
constexpr int CopyNameCommand = 115;
constexpr int CopyPathCommand = 116;
constexpr int RevealCommand = 117;
constexpr int ReloadTabCommand = 118;
constexpr int CloseTabCommand = 119;
constexpr int HelpCommand = 120;
// The contents menu (right-click on the sidebar)
constexpr int ExpandAllCommand = 121;
constexpr int CollapseAllCommand = 122;
// The reader menu (right-click on the text)
constexpr int TranslateCommand = 123;
constexpr int HoverTranslateCommand = 124;
constexpr int CopyCommand = 125;
constexpr int SelectAllCommand = 126;
constexpr size_t MaxHistory = 200; // documents remembered in settings.ini's [History]
constexpr int ScaleStep = 10;      // percent per key press, wheel notch or "A" click
constexpr int TextScaleTip = 1000; // tooltip id; the tab tools count up from 1

struct Options {
  std::filesystem::path profile;   // --profile <dir>, keeps tests away from the real settings
  std::filesystem::path report;    // --report <file>, where --smoke-test writes its result
  std::vector<std::filesystem::path> paths;
  bool smoke = false;              // --smoke-test, a self-check that leaves settings untouched
};

struct Tab {
  std::filesystem::path path;
  std::string source;              // kept so a width change re-renders without re-reading
  winmr::Document document;
  winmr::Encoding encoding = winmr::Encoding::Unknown;   // as last read successfully
  // Last good read, or before the first good read, the last failed attempt,
  // so a file that cannot be read is retried only after it changes.
  std::filesystem::file_time_type modified{};
  uintmax_t size = 0;
  POINT scroll{};                  // reading position the user wants
  // A reload can show a shorter document that cannot scroll as far as
  // `scroll`, e.g. a file caught while being rewritten. While the reader
  // stays at the clamped position the wanted one is kept, so the finished
  // file comes back at the old place.
  bool clamped = false;
  long clampedAt = 0;
  std::set<std::wstring> collapsed;   // slugs of folded sidebar entries
  // A PDF's bookmarks are first shown folded to the top level; after that
  // the folding is the user's, kept like a Markdown file's.
  bool folded = false;
  bool loaded = false;             // restored tabs load only when first shown
  int renderWidth = 0;             // twips the document was laid out for, 0 to force a render
  int renderScale = 0;             // text size it was rendered at
  // A PDF is shown in the page view instead of the reader; it keeps its own
  // page and zoom (0 = fit width) rather than a scroll offset and text size.
  bool pdf = false;
  winmr::PdfPosition pdfPosition;
  int pdfZoom = 0;
  // The page view's document whose bookmarks are in `document.headings`
  // (a PDF heading's position is its target page, -1 for none).
  uint64_t pdfDocument = 0;
  // An EPUB book is shown in the reader as the Markdown in `source`; `book`
  // keeps its table of contents, link targets and pictures. Its contents
  // are first shown folded to the top level, like a PDF's bookmarks.
  bool epub = false;
  std::shared_ptr<const winmr::epub::Book> book;
  bool hoverTranslate = false;     // show translations when the mouse rests on a word
};

// What WinMR remembers about a document after its tab is closed, so opening
// it again comes back to the same place with the same settings. Kept in
// settings.ini's [History], most recently used first.
struct DocumentRecord {
  std::filesystem::path path;
  LONG scroll = 0;                 // the reader's vertical scroll position
  winmr::PdfPosition pdfPosition;  // a PDF's page and zoom (0 = fit width)
  int pdfZoom = 0;
  bool folded = false;             // a PDF's or EPUB book's contents folded once
  std::set<std::wstring> collapsed;
  bool hoverTranslate = false;
};

// A clickable area of the hand-painted chrome.
struct Hit {
  RECT rect;
  int command;                     // a toolbar command, or -1 select tab, -2 close tab
  int tab = -1;
};

// ===================== Helpers =======================

std::wstring WindowText(HWND window) {
  const int length = GetWindowTextLengthW(window);
  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  const int copied = GetWindowTextW(window, text.data(), length + 1);
  text.resize(copied);
  return text;
}

void Fill(HDC dc, RECT rect, COLORREF color) {
  const HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}

// `amount` of `over` laid on `base`, in percent; the hover highlight.
COLORREF Mix(COLORREF base, COLORREF over, int amount) {
  const auto blend = [&](BYTE from, BYTE to) { return static_cast<BYTE>(from + (to - from) * amount / 100); };
  return RGB(blend(GetRValue(base), GetRValue(over)), blend(GetGValue(base), GetGValue(over)),
    blend(GetBValue(base), GetBValue(over)));
}

// ===================== External editor =======================

// The program Edit externally starts, chosen at startup. Notepad comes
// first. Windows 11 lets Notepad be uninstalled (it is a Store app, and the
// classic one an optional feature), so without it the file's own default
// editor is used, and failing that the Open with dialog.
struct Editor {
  enum class Kind { None, Notepad, VsCode, NotepadPlusPlus, Sublime, Other };
  Kind kind = Kind::None;
  std::filesystem::path program;
};

bool IsFile(const std::filesystem::path& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

// " " and Windows' text for an error code, or nothing.
std::wstring SystemMessage(DWORD error) {
  if (!error) return {};
  wchar_t* text = nullptr;
  const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
    nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::wstring message = length ? L" " + std::wstring(text, length) : L" Error " + std::to_wstring(error) + L".";
  LocalFree(text);
  while (!message.empty() && std::iswspace(message.back())) message.pop_back();
  return message;
}

// Editors with a command line option for the line to open at.
Editor::Kind EditorKind(const std::filesystem::path& program) {
  std::wstring name = program.filename().wstring();
  std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  if (name == L"notepad.exe") return Editor::Kind::Notepad;
  if (name == L"code.exe" || name == L"code - insiders.exe" || name == L"vscodium.exe") return Editor::Kind::VsCode;
  if (name == L"notepad++.exe") return Editor::Kind::NotepadPlusPlus;
  if (name == L"sublime_text.exe") return Editor::Kind::Sublime;
  return Editor::Kind::Other;
}

// Every editor worth trying, best first, so one that will not start (an
// app alias can fail with "The file cannot be accessed by the system")
// falls through to the next.
std::vector<Editor> FindEditors() {
  std::vector<Editor> editors;
  // The Store Notepad's app execution alias first: it is the tabbed Notepad
  // that typing "notepad" starts. Without it (the app removed, or the
  // alias turned off in Settings) the classic one is used.
  std::vector<std::filesystem::path> notepads;
  PWSTR local = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
    notepads.push_back(std::filesystem::path(local) / L"Microsoft\\WindowsApps\\notepad.exe");
  CoTaskMemFree(local);
  wchar_t folder[MAX_PATH]{};
  if (GetSystemDirectoryW(folder, MAX_PATH)) notepads.push_back(std::filesystem::path(folder) / L"notepad.exe");
  if (GetWindowsDirectoryW(folder, MAX_PATH)) notepads.push_back(std::filesystem::path(folder) / L"notepad.exe");
  for (const auto& notepad : notepads) {
    if (IsFile(notepad)) editors.push_back({Editor::Kind::Notepad, notepad});
  }
  wchar_t self[MAX_PATH]{};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  // An "edit" verb is the user's editor of choice; an "open" verb for .md
  // may be WinMR, this copy or another, which is skipped; .txt is plain text's editor.
  const std::pair<const wchar_t*, const wchar_t*> associations[] = {
    {L".md", L"edit"}, {L".md", L"open"}, {L".txt", L"edit"}, {L".txt", L"open"}};
  for (const auto& [type, verb] : associations) {
    wchar_t program[2 * MAX_PATH]{};
    DWORD size = ARRAYSIZE(program);
    if (FAILED(AssocQueryStringW(ASSOCF_NOTRUNCATE | ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, type, verb,
      program, &size))) continue;
    const std::filesystem::path path(program);
    std::error_code error;
    if (!IsFile(path) || std::filesystem::equivalent(path, self, error) || !_wcsicmp(path.filename().c_str(), L"WinMR.exe")) continue;
    if (std::none_of(editors.begin(), editors.end(), [&](const Editor& known) {
      return std::filesystem::equivalent(known.program, path, error); }))
      editors.push_back({EditorKind(path), path});
  }
  return editors;
}

std::wstring EditorArguments(Editor::Kind kind, const std::filesystem::path& file, const winmr::SourcePlace& place) {
  const auto at = file.wstring() + L":" + std::to_wstring(place.line) + L":" + std::to_wstring(place.column);
  switch (kind) {
    case Editor::Kind::VsCode: return L"--goto \"" + at + L"\"";
    case Editor::Kind::NotepadPlusPlus:
      return L"-n" + std::to_wstring(place.line) + L" -c" + std::to_wstring(place.column) + L" \"" + file.wstring() + L"\"";
    case Editor::Kind::Sublime: return L"\"" + at + L"\"";
    default: return L"\"" + file.wstring() + L"\"";
  }
}

// The Notepad window showing `name` in its active tab, and that tab's text
// control: a RichEdit in Windows 11 Notepad, one per tab with only the
// active one visible, or the classic Notepad's Edit control.
std::pair<HWND, HWND> FindNotepad(const std::wstring& name) {
  struct Search { const std::wstring& name; HWND top = nullptr; HWND text = nullptr; } search{name};
  EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
    auto& found = *reinterpret_cast<Search*>(parameter);
    wchar_t type[64]{};
    GetClassNameW(window, type, ARRAYSIZE(type));
    if (wcscmp(type, L"Notepad") || !IsWindowVisible(window)) return TRUE;
    auto title = WindowText(window);
    if (!title.empty() && title[0] == L'*') title.erase(0, 1);
    if (title.size() <= found.name.size() || title[found.name.size()] != L' ' ||
      CompareStringOrdinal(title.c_str(), static_cast<int>(found.name.size()), found.name.c_str(),
        static_cast<int>(found.name.size()), TRUE) != CSTR_EQUAL) return TRUE;
    found.top = window;
    found.text = nullptr;
    EnumChildWindows(window, [](HWND child, LPARAM inner) -> BOOL {
      auto& text = *reinterpret_cast<HWND*>(inner);
      wchar_t kind[64]{};
      GetClassNameW(child, kind, ARRAYSIZE(kind));
      if (IsWindowVisible(child) && (!wcscmp(kind, L"RichEditD2DPT") || !wcscmp(kind, L"Edit"))) {
        text = child;
        return FALSE;
      }
      return TRUE;
    }, reinterpret_cast<LPARAM>(&found.text));
    return !found.text;
  }, reinterpret_cast<LPARAM>(&search));
  return {search.top, search.text};
}

// Where to put Notepad's caret. Windows 11 Notepad shows a .md file either
// as plain text, where the source place applies, or formatted, as WinMR
// does; there the place is found by the text shown: `snippet` is the text
// at the reading position and the `occurrence`th (0 based) of its kind,
// with the nearest heading above as a second choice.
struct NotepadTarget {
  std::wstring name;               // file name, as Notepad's title shows it
  winmr::SourcePlace place;
  winmr::SourcePlace end;         // the place at the end of the file
  std::wstring snippet;
  size_t occurrence = 0;
  std::wstring heading;
  size_t headingOccurrence = 0;
  double height = 0;               // the place's height in WinMR's reader, 0 top to 1 bottom
};

// The `occurrence`th match of `needle`, or the last one when there are
// fewer; npos when there is none.
size_t FindOccurrence(const std::wstring& text, const std::wstring& needle, size_t occurrence) {
  if (needle.empty()) return std::wstring::npos;
  size_t found = std::wstring::npos;
  for (size_t at = text.find(needle); at != std::wstring::npos; at = text.find(needle, at + 1)) {
    found = at;
    if (!occurrence--) break;
  }
  return found;
}

size_t CountBefore(const std::wstring& text, const std::wstring& needle, size_t end) {
  size_t count = 0;
  if (needle.empty()) return count;
  for (size_t at = text.find(needle); at != std::wstring::npos && at < end; at = text.find(needle, at + 1)) ++count;
  return count;
}

// Notepad has no command line option for a line. Once it shows the file,
// the caret is moved with edit control messages, which work across
// processes (WM_GETTEXT is copied over by Windows, the others carry only
// numbers), and the line is put at the height WinMR showed it at. Runs
// on its own thread: Notepad can take a while to start, and a large file
// loads in the background.
void BringToFront(HWND window);

void PlaceNotepadCaret(NotepadTarget target) {
  std::thread([target = std::move(target)] {
    const auto send = [](HWND control, UINT message, WPARAM wParam, LPARAM lParam) {
      DWORD_PTR result = 0;
      SendMessageTimeoutW(control, message, wParam, lParam, SMTO_ABORTIFHUNG, 2000, &result);
      return static_cast<LONG_PTR>(result);
    };
    // RichEdit counts each line end as one character but reports its length
    // and text with CR LF ends; the classic Edit control holds whatever the
    // file has.
    const auto& place = target.place;
    const auto& end = target.end;
    const long crlfLength = end.richEditOffset + static_cast<long>(end.line) - 1;
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    long lastLength = -1;
    int steady = 0;
    for (Sleep(300); Clock::now() < deadline; Sleep(100)) {
      const auto [top, text] = FindNotepad(target.name);
      if (!text) continue;
      const long length = static_cast<long>(send(text, WM_GETTEXTLENGTH, 0, 0));
      steady = length == lastLength ? steady + 1 : 0;
      lastLength = length;
      // Loaded when the length is that of the plain file, or has stopped
      // changing (formatted, decoded differently, or changed since).
      if (length != crlfLength && length != end.editOffset && (length <= 0 || steady < 5)) continue;
      wchar_t kind[64]{};
      GetClassNameW(text, kind, ARRAYSIZE(kind));
      long offset = -1;
      if (!wcscmp(kind, L"Edit")) {
        offset = length == crlfLength ? place.richEditOffset + static_cast<long>(place.line) - 1 : place.editOffset;
      } else if (length == crlfLength) {
        offset = place.richEditOffset;
      } else {
        // The length may count a line end as one character while the text
        // comes with CR LF, so there is room for both.
        std::wstring shown(static_cast<size_t>(length) * 2 + 1, L'\0');
        shown.resize(static_cast<size_t>(send(text, WM_GETTEXT, shown.size(), reinterpret_cast<LPARAM>(shown.data()))));
        auto at = FindOccurrence(shown, target.snippet, target.occurrence);
        if (at == std::wstring::npos) at = FindOccurrence(shown, target.heading, target.headingOccurrence);
        if (at != std::wstring::npos) offset = static_cast<long>(at - CountBefore(shown, L"\r\n", at));
      }
      // Scrolled only by bringing the caret into view, as Notepad's own Go
      // To and Find do: its smooth wheel and touchpad scrolling carries on
      // from where its own scrolling left the view, so a view moved by
      // EM_LINESCROLL jumped back at the first turn of the wheel. Bringing
      // a line into view from below puts it at the top edge, so the view
      // goes to the end first, then to the reading line, then up to the
      // line that leaves the reading line at WinMR's height.
      const auto reveal = [&](long at) {
        send(text, EM_SETSEL, static_cast<WPARAM>(at), at);
        send(text, EM_SCROLLCARET, 0, 0);
      };
      // The edit control form of EM_POSFROMCHAR, which RichEdit also takes;
      // positions above the view are negative.
      const auto lineY = [&](LONG_PTR line) {
        const auto start = send(text, EM_LINEINDEX, static_cast<WPARAM>(line), 0);
        return static_cast<int>(static_cast<short>(HIWORD(send(text, EM_POSFROMCHAR, static_cast<WPARAM>(start), 0))));
      };
      // A just opened tab can still reset its caret, so the move is checked
      // once more after a moment.
      for (int attempt = 0; offset >= 0 && attempt < 2; ++attempt) {
        offset = std::clamp(offset, 0L, length);
        const auto line = send(text, EM_LINEFROMCHAR, static_cast<WPARAM>(offset), 0);
        if (attempt && send(text, EM_LINEFROMCHAR, static_cast<WPARAM>(-1), 0) == line) break;
        reveal(length);
        reveal(offset);
        RECT client{};
        GetClientRect(text, &client);
        const int lineTop = lineY(line);
        // The whole line stays in view, however tall Notepad draws it.
        const auto lines = send(text, EM_GETLINECOUNT, 0, 0);
        const int lineHeight = line + 1 < lines ? lineY(line + 1) - lineTop : 0;
        const int room = std::min(static_cast<int>(std::lround(target.height * client.bottom)),
          static_cast<int>(client.bottom) - lineHeight);
        auto first = line;
        while (first > 0 && lineTop - lineY(first - 1) <= room) --first;
        if (first < line) {
          reveal(static_cast<long>(send(text, EM_LINEINDEX, static_cast<WPARAM>(first), 0)));
          send(text, EM_SETSEL, static_cast<WPARAM>(offset), offset);
        }
        Sleep(500);
      }
      if (IsIconic(top)) ShowWindow(top, SW_RESTORE);
      BringToFront(top);
      return;
    }
  }).detach();
}

// ===================== Settings file =======================

std::filesystem::path KnownFolder(REFKNOWNFOLDERID id) {
  PWSTR folder = nullptr;
  const HRESULT result = SHGetKnownFolderPath(id, 0, nullptr, &folder);
  if (FAILED(result)) throw std::runtime_error("Cannot locate the user profile directory.");
  std::filesystem::path path(folder);
  CoTaskMemFree(folder);
  return path;
}

// GetPrivateProfileString only reads Unicode when the file starts with a UTF-16 BOM,
// so the file is created here with one rather than left to WritePrivateProfileString,
// which would make an ANSI file and lose non-Latin file names.
void CreateDefaultSettings(const std::filesystem::path& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (!error && size > 0) return;
  const std::wstring defaults = L"[WinMR]\r\nCount=0\r\nActive=-1\r\nSidebarWidth=280\r\nTocVisible=1\r\nTheme=dark\r\n";
  std::ofstream output(path, std::ios::binary);
  output.write("\xff\xfe", 2);
  output.write(reinterpret_cast<const char*>(defaults.data()),
    static_cast<std::streamsize>(defaults.size() * sizeof(wchar_t)));
}

// Settings live in %USERPROFILE%\.winmr, like WPlayer and WVista.
std::filesystem::path ProfilePath(const Options& options) {
  const auto directory = options.profile.empty()
    ? KnownFolder(FOLDERID_Profile) / L".winmr"
    : std::filesystem::absolute(options.profile);
  std::filesystem::create_directories(directory);
  const auto state = directory / L"settings.ini";
  CreateDefaultSettings(state);
  return state;
}

// Windows refuses SetForegroundWindow from a background process and flashes
// the taskbar button instead. Joining the input queue of the window that has
// the foreground lets this thread activate its own window, which is what the
// user asked for by opening a file. A minimized window needs none of this:
// SW_RESTORE activates it.
void BringToFront(HWND window) {
  if (SetForegroundWindow(window) && GetForegroundWindow() == window) return;
  const HWND foreground = GetForegroundWindow();
  const DWORD foregroundThread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
  const DWORD thisThread = GetCurrentThreadId();
  const bool attached = foregroundThread && foregroundThread != thisThread
    && AttachThreadInput(thisThread, foregroundThread, TRUE);
  BringWindowToTop(window);
  SetForegroundWindow(window);
  SetActiveWindow(window);
  if (attached) AttachThreadInput(thisThread, foregroundThread, FALSE);
}

// ===================== Application =======================

class App {
public:
  Options options;
  std::filesystem::path state;     // settings.ini
  std::vector<Tab> tabs;
  winmr::PictureCache pictures;   // decoded inline pictures, shared by all tabs
  HWND window = nullptr;
  HWND reader = nullptr;           // read-only RichEdit
  HWND tree = nullptr;             // contents sidebar
  HWND splitter = nullptr;
  HWND search = nullptr;
  HWND tips = nullptr;             // tooltips with the full path of each tab
  winmr::PdfView pdfView;         // shown instead of the reader while a PDF is active
  HWND pdfWindow = nullptr;
  bool pdfShown = false;           // the layout is the PDF one
  int smokeWaits = 0;              // smoke test checks spent waiting for a PDF to render
  HFONT font = nullptr;
  HFONT smallFont = nullptr;
  HFONT tocFont = nullptr;         // follows the text size
  HFONT largeLetterFont = nullptr; // the big "A" of the text size control
  const Palette* colors = &AyuDark;
  HBRUSH editBrush = nullptr;
  HBRUSH dialogBrush = nullptr;
  std::vector<Hit> hits;           // rebuilt on every paint
  // The painted control under the mouse, drawn highlighted so it is plain
  // what can be clicked: its command (0 for none) and, for a tab, its index.
  int hotCommand = 0;
  int hotTab = -1;
  bool trackingMouse = false;      // asked for WM_MOUSELEAVE
  std::vector<Editor> editors = FindEditors();
  std::vector<HTREEITEM> treeItems;   // the first headings, up to MaxContents
  std::vector<std::wstring> refused;  // files not opened because MaxTabs were open
  std::vector<std::wstring> incoming; // paths from a second launch, opened by OpenMessage
  std::wstring tipText;            // must outlive the TTN_GETDISPINFO reply
  size_t tipCount = 0;             // tools registered with `tips`, one per tab
  int layoutRows = 1;              // tab rows the current layout was made for
  int minimumTabWidth = 0;         // physical pixels, measured in CreateFonts
  int active = -1;
  int sidebarWidth = 280;          // as chosen by the user, 96 dpi pixels
  int actualSidebar = 280;         // as laid out, physical pixels
  UINT dpi = 96;
  bool tocVisible = true;
  bool findVisible = false;
  bool dragging = false;
  // Text size in percent. `textScale` is what the documents are rendered at;
  // `shownScale` is what the slider shows, ahead of it during a drag.
  int textScale = 100;
  int shownScale = 100;
  bool draggingScale = false;
  int wheelRemainder = 0;          // part notches from precision wheels and touchpads
  RECT scaleTrack{};               // slider track, as last painted
  RECT scaleArea{};                // whole text size control, for its tooltip and the wheel
  // Guards against our own tree changes being taken for user clicks, which
  // would otherwise jump the document while the sidebar is rebuilt or synced.
  bool rebuildingTree = false;
  bool synchronizingTree = false;
  // The heading last chosen in the sidebar, and where the reader was left.
  struct Jump {
    int tab = -1;
    size_t heading = 0;
    LONG scroll = -1;
  } jumped;
  // A tab pressed with the left button; it becomes a drag once the mouse
  // moves past the system drag distance.
  int pressedTab = -1;
  POINT pressedAt{};
  bool draggingTab = false;
  int menuTab = -1;                // the tab last right-clicked, for the tab menu commands
  // CC-CEDICT, loaded on a worker thread the first time a translation may
  // be wanted; `loaded` and `loadError` belong to that thread until it is joined.
  enum class DictionaryState { Idle, Loading, Ready, Missing } dictionaryState = DictionaryState::Idle;
  std::unique_ptr<winmr::dictionary::Dictionary> dictionary;
  std::unique_ptr<winmr::dictionary::Dictionary> loaded;
  std::string loadError;
  std::thread dictionaryLoader;
  winmr::TranslationPopup popup;
  std::vector<DocumentRecord> history;
  bool popupPinned = false;        // opened from the menu: stays until a click, key or scroll
  LONG popupStart = 0;             // the reader characters the popup is about
  LONG popupEnd = 0;
  int popupMisses = 0;             // PopupTimer ticks with the mouse off those characters
  POINT lastMouse{-1, -1};         // reader client coordinates of the last WM_MOUSEMOVE
  std::wstring status;
  Clock::time_point started;
  double startupMs = 0;            // launch to first frame on screen
  int smokeResult = 0;

  App(Options initialOptions, Clock::time_point start)
    : options(std::move(initialOptions)), state(ProfilePath(options)), started(start) {}

  ~App() {
    if (dictionaryLoader.joinable()) dictionaryLoader.join();
    if (font) DeleteObject(font);
    if (smallFont) DeleteObject(smallFont);
    if (tocFont) DeleteObject(tocFont);
    if (largeLetterFont) DeleteObject(largeLetterFont);
    if (editBrush) DeleteObject(editBrush);
    if (dialogBrush) DeleteObject(dialogBrush);
  }

  // 96 dpi design pixels to physical pixels for the window's monitor.
  int Px(int value) const { return MulDiv(value, static_cast<int>(dpi), 96); }

  // The same, also scaled to the text size, for the contents sidebar.
  int ScaledPx(int value) const { return MulDiv(Px(value), textScale, 100); }

  int TabRows() const { return tabs.size() > TabsPerRow ? 2 : 1; }

  // Height of the tab strip; the toolbar and everything below start here.
  int StripHeight() const { return Px(TabRowHeight) * TabRows(); }

  Tab* Current() {
    return active >= 0 && active < static_cast<int>(tabs.size()) ? &tabs[active] : nullptr;
  }

  // ===================== Session =======================

  std::wstring ReadSetting(const std::wstring& key, const std::wstring& fallback = L"") const {
    std::wstring value(32768, L'\0');   // long enough for any path
    const DWORD count = GetPrivateProfileStringW(L"WinMR", key.c_str(), fallback.c_str(),
      value.data(), static_cast<DWORD>(value.size()), state.c_str());
    value.resize(count);
    return value;
  }

  int ReadNumber(const wchar_t* key, int fallback) const {
    return static_cast<int>(GetPrivateProfileIntW(L"WinMR", key, fallback, state.c_str()));
  }

  // ===================== Document history =======================

  std::vector<DocumentRecord>::iterator FindRecord(const std::filesystem::path& path) {
    return std::find_if(history.begin(), history.end(), [&](const DocumentRecord& record) {
      return _wcsicmp(record.path.c_str(), path.c_str()) == 0;
    });
  }

  bool IsOpen(const std::filesystem::path& path) const {
    return std::any_of(tabs.begin(), tabs.end(),
      [&](const Tab& tab) { return _wcsicmp(tab.path.c_str(), path.c_str()) == 0; });
  }

  // Gives a tab the place and settings it had when the document was last open.
  void ApplyRecord(Tab& tab) {
    const auto found = FindRecord(tab.path);
    if (found == history.end()) return;
    tab.scroll.y = found->scroll;
    if (tab.pdf) {
      tab.pdfPosition = found->pdfPosition;
      tab.pdfZoom = found->pdfZoom;
    }
    tab.folded = (tab.pdf || tab.epub) && found->folded;
    tab.collapsed = found->collapsed;
    tab.hoverTranslate = found->hoverTranslate;
  }

  // Records the tab's place and settings. When `used`, the document becomes
  // the most recently used, the last to be forgotten: opening it, switching
  // to its tab and closing it all count as use.
  void Remember(const Tab& tab, bool used = true) {
    auto found = FindRecord(tab.path);
    if (found == history.end() || used) {
      if (found != history.end()) history.erase(found);
      history.insert(history.begin(), DocumentRecord{tab.path});
      found = history.begin();
    }
    found->scroll = tab.scroll.y;
    found->pdfPosition = tab.pdf ? tab.pdfPosition : winmr::PdfPosition{};
    found->pdfZoom = tab.pdf ? tab.pdfZoom : 0;
    found->folded = (tab.pdf || tab.epub) && tab.folded;
    found->collapsed = tab.collapsed;
    found->hoverTranslate = tab.hoverTranslate;
    // Past MaxHistory the least recently used documents are forgotten,
    // though never one that is open in a tab.
    for (size_t i = history.size(); i-- > 0 && history.size() > MaxHistory;) {
      if (!IsOpen(history[i].path)) history.erase(history.begin() + static_cast<ptrdiff_t>(i));
    }
  }

  // The keys of a whole section. One read instead of one per key, as
  // [History] has several keys for each of up to MaxHistory documents.
  std::map<std::wstring, std::wstring> ReadSection(const wchar_t* section) const {
    std::wstring buffer(65536, L'\0');
    DWORD count = 0;
    while ((count = GetPrivateProfileSectionW(section, buffer.data(), static_cast<DWORD>(buffer.size()),
             state.c_str())) == buffer.size() - 2) {
      buffer.resize(buffer.size() * 2);
    }
    std::map<std::wstring, std::wstring> keys;
    for (size_t at = 0; at < count;) {
      const std::wstring line(buffer.c_str() + at);
      at += line.size() + 1;
      const auto equals = line.find(L'=');
      if (equals != std::wstring::npos) keys[line.substr(0, equals)] = line.substr(equals + 1);
    }
    return keys;
  }

  // Replaces a whole section in one write, for the same reason.
  void WriteSection(const wchar_t* section, const std::vector<std::pair<std::wstring, std::wstring>>& keys) {
    std::wstring block;
    for (const auto& [key, value] : keys) block += key + L"=" + value + L'\0';
    block += L'\0';
    WritePrivateProfileSectionW(section, block.c_str(), state.c_str());
  }

  static int ToNumber(const std::map<std::wstring, std::wstring>& keys, const std::wstring& key, int fallback) {
    const auto found = keys.find(key);
    if (found == keys.end()) return fallback;
    try {
      return std::stoi(found->second);
    } catch (const std::exception&) {
      return fallback;
    }
  }

  // Folded sections are stored by slug, so they survive edits that move
  // headings around. Slugs never contain a tab.
  static std::wstring JoinSlugs(const std::set<std::wstring>& slugs) {
    std::wstring joined;
    for (const auto& slug : slugs) joined += slug + L"\t";
    return joined;
  }

  static std::set<std::wstring> SplitSlugs(const std::wstring& joined) {
    std::set<std::wstring> slugs;
    std::wistringstream stream(joined);
    std::wstring slug;
    while (std::getline(stream, slug, L'\t')) {
      if (!slug.empty()) slugs.insert(slug);
    }
    return slugs;
  }

  // Reads a document's place from its [History] keys.
  static void ReadPlace(const std::map<std::wstring, std::wstring>& keys, const std::wstring& suffix,
                        DocumentRecord& record) {
    record.scroll = std::max(0, ToNumber(keys, L"Scroll" + suffix, 0));
    record.pdfPosition.page = std::max(0, ToNumber(keys, L"Page" + suffix, 0));
    record.pdfPosition.fraction = std::clamp(ToNumber(keys, L"PageOffset" + suffix, 0), 0, 999) / 1000.0;
    const int zoom = ToNumber(keys, L"Zoom" + suffix, 0);
    record.pdfZoom = zoom ? std::clamp(zoom, winmr::PdfView::MinZoom, winmr::PdfView::MaxZoom) : 0;
    record.folded = ToNumber(keys, L"Folded" + suffix, 0) != 0;
    const auto collapsed = keys.find(L"Collapsed" + suffix);
    if (collapsed != keys.end()) record.collapsed = SplitSlugs(collapsed->second);
  }

  void ReadHistory() {
    history.clear();
    const auto keys = ReadSection(L"History");
    const int count = std::clamp(ToNumber(keys, L"Count", 0), 0, static_cast<int>(MaxHistory));
    for (int i = 0; i < count; ++i) {
      const auto suffix = std::to_wstring(i);
      const auto file = keys.find(L"File" + suffix);
      if (file == keys.end() || file->second.empty() || FindRecord(file->second) != history.end()) continue;
      DocumentRecord record;
      record.path = file->second;
      ReadPlace(keys, suffix, record);
      record.hoverTranslate = ToNumber(keys, L"Hover" + suffix, 0) != 0;
      history.push_back(std::move(record));
    }
  }

  void Save() {
    // A smoke test opens and resizes things on purpose; it must not leave
    // that behind as the user's session.
    if (options.smoke) return;
    CaptureScroll();
    // The user may have deleted the file while we ran; recreate it with the
    // BOM before WritePrivateProfileString makes an ANSI one.
    CreateDefaultSettings(state);
    std::vector<std::pair<std::wstring, std::wstring>> session;
    const auto write = [&](const std::wstring& key, const std::wstring& value) { session.emplace_back(key, value); };
    write(L"Count", std::to_wstring(tabs.size()));
    write(L"Active", std::to_wstring(active));
    write(L"SidebarWidth", std::to_wstring(sidebarWidth));
    write(L"TocVisible", tocVisible ? L"1" : L"0");
    write(L"Theme", colors->dark ? L"dark" : L"light");
    write(L"TextScale", std::to_wstring(textScale));
    // [WinMR] lists the open tabs; where each document is, and its
    // settings, are kept in [History] with the closed ones.
    for (size_t i = 0; i < tabs.size(); ++i) write(L"File" + std::to_wstring(i), tabs[i].path.wstring());
    WINDOWPLACEMENT placement{sizeof(placement)};
    GetWindowPlacement(window, &placement);
    // The normal position, so a maximised window comes back to its old size
    // when it is restored down.
    RECT rect = placement.rcNormalPosition;
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const MONITORINFOEXW monitorInfo = MonitorDetails(monitor);
    OffsetRect(&rect, monitorInfo.rcWork.left - monitorInfo.rcMonitor.left,
      monitorInfo.rcWork.top - monitorInfo.rcMonitor.top);
    write(L"Left", std::to_wstring(rect.left));
    write(L"Top", std::to_wstring(rect.top));
    write(L"Width", std::to_wstring(rect.right - rect.left));
    write(L"Height", std::to_wstring(rect.bottom - rect.top));
    write(L"Monitor", monitorInfo.szDevice);
    write(L"MonitorOffsetX", std::to_wstring(rect.left - monitorInfo.rcWork.left));
    write(L"MonitorOffsetY", std::to_wstring(rect.top - monitorInfo.rcWork.top));
    write(L"Maximized", IsZoomed(window) ? L"1" : L"0");
    WriteSection(L"WinMR", session);

    for (const auto& tab : tabs) Remember(tab, false);
    std::vector<std::pair<std::wstring, std::wstring>> records;
    records.emplace_back(L"Count", std::to_wstring(history.size()));
    for (size_t i = 0; i < history.size(); ++i) {
      const auto& record = history[i];
      const auto suffix = std::to_wstring(i);
      records.emplace_back(L"File" + suffix, record.path.wstring());
      records.emplace_back(L"Scroll" + suffix, std::to_wstring(record.scroll));
      if (winmr::pdf::IsPdfFile(record.path)) {
        // Page, thousandths of the way down it, and zoom (0 is fit width).
        records.emplace_back(L"Page" + suffix, std::to_wstring(record.pdfPosition.page));
        records.emplace_back(L"PageOffset" + suffix,
          std::to_wstring(std::clamp(static_cast<int>(record.pdfPosition.fraction * 1000), 0, 999)));
        records.emplace_back(L"Zoom" + suffix, std::to_wstring(record.pdfZoom));
      }
      if (record.folded) records.emplace_back(L"Folded" + suffix, L"1");
      if (!record.collapsed.empty()) records.emplace_back(L"Collapsed" + suffix, JoinSlugs(record.collapsed));
      records.emplace_back(L"Hover" + suffix, record.hoverTranslate ? L"1" : L"0");
    }
    WriteSection(L"History", records);
  }

  // Files that have been moved or deleted since the last session are dropped
  // quietly. Tabs are only listed here; each loads when first shown.
  void Restore() {
    sidebarWidth = std::clamp(ReadNumber(L"SidebarWidth", 280), 180, 600);
    tocVisible = ReadNumber(L"TocVisible", 1) != 0;
    colors = ReadSetting(L"Theme") == L"light" ? &AyuLight : &AyuDark;
    textScale = shownScale = SnapScale(ReadNumber(L"TextScale", 100));
    if (options.smoke) return;
    ReadHistory();
    const auto session = ReadSection(L"WinMR");
    // Older versions allowed 100 tabs; files beyond MaxTabs are reported.
    const int count = std::clamp(ToNumber(session, L"Count", 0), 0, 100);
    const int savedActive = ToNumber(session, L"Active", 0);
    int restoredActive = 0;
    for (int i = 0; i < count; ++i) {
      const auto suffix = std::to_wstring(i);
      // Indices shift as missing files are dropped. If the active file is
      // itself gone, the next surviving tab takes its place.
      if (i == savedActive) restoredActive = static_cast<int>(tabs.size());
      const auto file = session.find(L"File" + suffix);
      if (file == session.end()) continue;
      const std::filesystem::path path = file->second;
      std::error_code error;
      const bool exists = std::filesystem::is_regular_file(path, error);
      if (!exists) continue;
      if (tabs.size() >= MaxTabs) {
        refused.push_back(path.wstring());
        continue;
      }
      Tab tab;
      tab.path = path;
      tab.pdf = winmr::pdf::IsPdfFile(tab.path);
      tab.epub = winmr::epub::IsEpubFile(tab.path);
      ApplyRecord(tab);
      tabs.push_back(std::move(tab));
    }
    if (!tabs.empty()) active = std::clamp(restoredActive, 0, static_cast<int>(tabs.size()) - 1);
  }

  // ===================== Window set-up =======================

  void CreateFonts() {
    if (font) DeleteObject(font);
    if (smallFont) DeleteObject(smallFont);
    if (largeLetterFont) DeleteObject(largeLetterFont);
    font = CreateFontW(-Px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH, L"Segoe UI");
    smallFont = CreateFontW(-Px(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH, L"Segoe UI");
    largeLetterFont = CreateFontW(-Px(17), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH, L"Segoe UI");
    CreateTocFont();
    SendMessageW(search, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    // The narrowest tab still shows five characters of the name and the
    // ellipsis, plus the left inset and the close box.
    const HDC dc = GetDC(window);
    const auto old = SelectObject(dc, font);
    SIZE extent{};
    GetTextExtentPoint32W(dc, L"abcde...", 8, &extent);
    SelectObject(dc, old);
    ReleaseDC(window, dc);
    minimumTabWidth = extent.cx + Px(10 + 27 + 4);
  }

  // The contents sidebar is sized with the document: 14 pixel titles in
  // 29 pixel rows at 100 %, against the reader's 16 pixel (12 pt) body text.
  void CreateTocFont() {
    if (tocFont) DeleteObject(tocFont);
    tocFont = CreateFontW(-ScaledPx(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
      DEFAULT_PITCH, L"Segoe UI");
    SendMessageW(tree, WM_SETFONT, reinterpret_cast<WPARAM>(tocFont), TRUE);
    // After the font, which would otherwise pick its own row height.
    TreeView_SetIndent(tree, ScaledPx(14));
    TreeView_SetItemHeight(tree, ScaledPx(29));
  }

  // ===================== Text size =======================

  static int SnapScale(int percent) {
    const int snapped = (percent + ScaleStep / 2) / ScaleStep * ScaleStep;
    return std::clamp(snapped, winmr::MinTextScale, winmr::MaxTextScale);
  }

  // Renders every document and the sidebar at a new text size. The line at
  // the top of the reader stays at the top. Other tabs keep their place
  // approximately, by scaling their scroll offsets.
  void SetTextScale(int percent) {
    KillTimer(window, ScaleTimer);
    if (PdfActive()) {
      SetPdfZoom(SnapZoom(percent));
      return;
    }
    percent = SnapScale(percent);
    shownScale = percent;
    if (percent == textScale) {
      InvalidateRect(window, &scaleArea, FALSE);
      return;
    }
    auto* tab = Current();
    long anchor = -1;
    if (tab && tab->loaded) {
      RECT text{};
      SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
      POINTL corner{text.left, text.top};
      anchor = static_cast<long>(SendMessageW(reader, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&corner)));
    }
    CaptureScroll();
    for (auto& other : tabs) {
      other.scroll.y = MulDiv(other.scroll.y, percent, textScale);
      other.clamped = false;
    }
    textScale = percent;
    CreateTocFont();
    if (tab) {
      LoadCurrent();
      if (anchor >= 0 && tab->loaded) {
        POINT point{};
        SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), anchor);
        RECT text{};
        SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
        POINT scroll{};
        SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
        scroll.y = std::max(0L, scroll.y + point.y - text.top);
        SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
        CaptureScroll();
        PostMessageW(window, ScrollMessage, 0, 0);
      }
    } else Welcome();
    Save();
  }

  // Slider position to text size, while dragging. The slider moves at once;
  // the documents follow when the mouse rests or is released.
  void DragScale(int x) {
    const int width = std::max(1L, scaleTrack.right - scaleTrack.left);
    const int offset = std::clamp(x - static_cast<int>(scaleTrack.left), 0, width);
    const int low = ScaleMinimum(), high = ScaleMaximum();
    const int value = low + MulDiv(offset, high - low, width);
    const int percent = PdfActive() ? SnapZoom(value) : SnapScale(value);
    if (percent == shownScale) return;
    shownScale = percent;
    InvalidateRect(window, &scaleArea, FALSE);
    SetTimer(window, ScaleTimer, 150, nullptr);
  }

  // ===================== PDF zoom =======================
  // While a PDF is active the text size control, its keys and Ctrl+wheel
  // zoom the pages instead; `shownScale` then holds the zoom in effect.

  bool PdfActive() const {
    return active >= 0 && active < static_cast<int>(tabs.size()) && tabs[active].pdf;
  }

  // A PDF with bookmarks shows them in the contents sidebar.
  bool PdfHasContents() const {
    return PdfActive() && !tabs[active].document.headings.empty();
  }

  int ScaleMinimum() const { return PdfActive() ? winmr::PdfView::MinZoom : winmr::MinTextScale; }
  int ScaleMaximum() const { return PdfActive() ? winmr::PdfView::MaxZoom : winmr::MaxTextScale; }

  static int SnapZoom(int percent) {
    const int snapped = (percent + ScaleStep / 2) / ScaleStep * ScaleStep;
    return std::clamp(snapped, winmr::PdfView::MinZoom, winmr::PdfView::MaxZoom);
  }

  // Percent, or 0 for fit width.
  void SetPdfZoom(int percent) {
    auto* tab = Current();
    if (!tab || !tab->pdf) return;
    tab->pdfZoom = percent;
    pdfView.SetZoom(percent);
    PdfChanged();
    Save();
  }

  // Ctrl+0 and the percentage: 100 % text, or fit width for a PDF.
  void ResetScale() {
    if (PdfActive()) {
      KillTimer(window, ScaleTimer);
      SetPdfZoom(0);
    } else SetTextScale(100);
  }

  // The page view reported a new page, zoom or load state.
  void PdfChanged() {
    auto* tab = Current();
    if (!tab || !tab->pdf) return;
    const auto& pdf = pdfView.State();
    if (!draggingScale && pdf.zoom > 0) shownScale = pdf.zoom;
    if (pdf.phase == winmr::PdfState::Phase::Ready && pdf.document != tab->pdfDocument) LoadBookmarks(*tab);
    else if (pdf.phase == winmr::PdfState::Phase::Failed && !tab->document.headings.empty()) {
      tab->document.headings.clear();
      tab->pdfDocument = 0;
      RebuildTree();
      Layout();
    }
    if (pdf.phase == winmr::PdfState::Phase::Ready) FollowScroll();
    std::wstring text;
    switch (pdf.phase) {
      case winmr::PdfState::Phase::Ready:
        text = L"Page " + std::to_wstring(pdf.page) + L" of " + std::to_wstring(pdf.pages) +
          L"  |  " + std::to_wstring(pdf.zoom) + L"%" + (pdf.fitWidth ? L" (fit width)" : L"") +
          L"  |  " + tab->path.wstring();
        break;
      case winmr::PdfState::Phase::Failed:
        text = L"Cannot open PDF: " + pdf.message + L"  |  " + tab->path.wstring();
        break;
      default:
        text = L"Opening " + tab->path.wstring() + L"...";
        break;
    }
    if (text != status) {
      status = std::move(text);
      InvalidateRect(window, nullptr, FALSE);
    }
    InvalidateRect(window, &scaleArea, FALSE);
  }

  // A wheel notch is one step; precision wheels send part notches, which
  // are added up.
  void WheelScale(int delta) {
    wheelRemainder += delta;
    const int notches = wheelRemainder / WHEEL_DELTA;
    if (!notches) return;
    wheelRemainder -= notches * WHEEL_DELTA;
    SetTextScale(shownScale + notches * ScaleStep);
  }

  // Toolbar buttons in order; widths in 96 dpi pixels.
  struct Button { int command; int width; };
  static constexpr Button Buttons[] = {
    {OpenCommand, 68}, {FindCommand, 68}, {EditCommand, 123}, {ReloadCommand, 68},
    {PrintCommand, 68}, {TocCommand, 94}, {ThemeCommand, 94}, {HelpCommand, 60}, {AboutCommand, 68}
  };

  // The narrowest client area that keeps every toolbar button and, with
  // ten tabs to a row, a readable part of each file name.
  int MinimumClientWidth() const {
    int toolbar = Px(10);
    for (const auto& button : Buttons) toolbar += Px(button.width + 7);
    const int columns = std::min(static_cast<int>(tabs.size()), static_cast<int>(TabsPerRow));
    const int strip = Px(16) + columns * (minimumTabWidth + Px(2));
    return std::max(toolbar + Px(3), strip);
  }

  // The same, as an outer window size, for WM_GETMINMAXINFO.
  SIZE MinimumWindowSize() const {
    RECT rect{0, 0, MinimumClientWidth(), Px(420)};
    AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES, dpi);
    return {rect.right - rect.left, rect.bottom - rect.top};
  }

  // Opening more tabs raises the minimum; widen a window that is now too
  // narrow rather than squeeze the names. A maximized window keeps the
  // monitor's width, and a monitor narrower than the minimum still wins.
  void EnsureMinimumWidth() {
    if (!window || IsIconic(window) || IsZoomed(window)) return;
    RECT rect{};
    GetWindowRect(window, &rect);
    const int needed = MinimumWindowSize().cx;
    if (rect.right - rect.left >= needed) return;
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const int width = std::min(needed, static_cast<int>(monitor.rcWork.right - monitor.rcWork.left));
    const int left = std::max(static_cast<int>(monitor.rcWork.left),
      std::min(static_cast<int>(rect.left), static_cast<int>(monitor.rcWork.right) - width));
    SetWindowPos(window, nullptr, left, rect.top, width, rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
  }

  void Initialize() {
    dpi = GetDpiForWindow(window);
    Restore();
    reader = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
      WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(1), nullptr, nullptr);
    tree = CreateWindowExW(0, WC_TREEVIEWW, L"Table of contents",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT |
      TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_INFOTIP,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(2), nullptr, nullptr);
    splitter = CreateWindowExW(0, L"STATIC", L"Resize table of contents",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | SS_NOTIFY,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(3), nullptr, nullptr);
    search = CreateWindowExW(0, L"EDIT", L"",
      WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
      0, 0, 0, 0, window, reinterpret_cast<HMENU>(4), nullptr, nullptr);
    if (!reader || !tree || !splitter || !search) throw std::runtime_error("Cannot create native controls.");
    pdfWindow = pdfView.Create(window, 5, PdfMessage);
    if (!pdfWindow) throw std::runtime_error("Cannot create the PDF view.");
    tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
      CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, nullptr, nullptr);
    SendMessageW(tree, CCM_SETUNICODEFORMAT, TRUE, 0);
    TTTOOLINFOW scaleTip{};
    scaleTip.cbSize = sizeof(scaleTip);
    scaleTip.uFlags = TTF_SUBCLASS;
    scaleTip.hwnd = window;
    scaleTip.uId = TextScaleTip;
    scaleTip.lpszText = LPSTR_TEXTCALLBACKW;
    SendMessageW(tips, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&scaleTip));
    ApplyTheme();
    SendMessageW(reader, EM_EXLIMITTEXT, 0, 128 * 1024 * 1024);   // characters; the default is 32K
    SendMessageW(reader, EM_SETUNDOLIMIT, 0, 0);                   // read-only, no undo memory
    // Lets code block and table fills run to the right edge, not stop at the text.
    SendMessageW(reader, EM_SETEDITSTYLE, SES_EXTENDBACKCOLOR, SES_EXTENDBACKCOLOR);
    SendMessageW(reader, EM_SETEVENTMASK, 0, ENM_LINK | ENM_SCROLL);
    SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Find in document"));
    SetWindowSubclass(reader, ReaderProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    SetWindowSubclass(splitter, SplitterProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    CreateFonts();
    DragAcceptFiles(window, TRUE);
    for (const auto& path : options.paths) AddPath(path);
    Layout();
    if (Current()) LoadCurrent();
    else Welcome();
    SetTimer(window, RefreshTimer, 1000, nullptr);
    if (options.smoke) SetTimer(window, SmokeTimer, 450, nullptr);
    // Shown once the window is on screen, not over an invisible owner.
    PostMessageW(window, WarnMessage, 0, 0);
  }

  // Colours for the chosen palette. The painted chrome picks them up on its
  // next paint; documents are re-rendered by the caller.
  void ApplyTheme() {
    HidePopup();
    const BOOL dark = colors->dark;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    const wchar_t* visualStyle = colors->dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(tree, visualStyle, nullptr);
    SetWindowTheme(reader, visualStyle, nullptr);
    TreeView_SetBkColor(tree, colors->sidebar);
    TreeView_SetTextColor(tree, colors->foreground);
    TreeView_SetLineColor(tree, colors->muted);
    SendMessageW(reader, EM_SETBKGNDCOLOR, 0, colors->background);
    pdfView.SetColors(colors->background, Mix(colors->background, colors->foreground, 25), colors->foreground);
    if (editBrush) DeleteObject(editBrush);
    if (dialogBrush) DeleteObject(dialogBrush);
    editBrush = CreateSolidBrush(colors->surface);
    dialogBrush = CreateSolidBrush(colors->background);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
  }

  void ToggleTheme() {
    CaptureScroll();
    colors = colors->dark ? &AyuLight : &AyuDark;
    ApplyTheme();
    // The RTF carries its own colour table, so every document is rendered
    // again: the visible one now, the others when next shown.
    for (auto& tab : tabs) tab.renderWidth = 0;
    if (Current()) LoadCurrent();
    else Welcome();
    Save();
  }

  // ===================== Layout =======================

  RECT Client() const {
    RECT rect{};
    GetClientRect(window, &rect);
    return rect;
  }

  // The find bar belongs to Markdown, and the contents sidebar to Markdown
  // and PDFs with bookmarks. Other PDFs hide them without forgetting
  // whether they were open.
  bool TocShown() const { return tocVisible && (!PdfActive() || PdfHasContents()); }
  bool FindShown() const { return findVisible && !PdfActive(); }

  // Top to bottom: tab strip of one or two 38 pixel rows, toolbar 40,
  // optional find bar 36, then the sidebar and reader, then the status
  // line 25 (96 dpi pixels). A PDF takes the place of the reader.
  void Layout() {
    HidePopup();
    const auto rect = Client();
    layoutRows = TabRows();
    const bool pdf = PdfActive();
    const bool toc = TocShown();
    const bool find = FindShown();
    const int strip = StripHeight();
    const int top = strip + Px(40 + (find ? 36 : 0));
    const int bottom = std::max(top, static_cast<int>(rect.bottom) - Px(25));
    // Whatever the saved width, leave the reader at least 320 pixels.
    const int maximum = std::max(Px(180), static_cast<int>(rect.right) - Px(320));
    actualSidebar = toc ? std::min(Px(sidebarWidth), maximum) : 0;
    const int left = actualSidebar + (toc ? Px(4) : 0);
    MoveWindow(pdfWindow, left, top, std::max(0, static_cast<int>(rect.right) - left), bottom - top, TRUE);
    if (pdf != pdfShown) {
      pdfShown = pdf;
      const HWND focus = GetFocus();
      ShowWindow(pdfWindow, pdf ? SW_SHOW : SW_HIDE);
      ShowWindow(reader, pdf ? SW_HIDE : SW_SHOW);
      if (pdf && (focus == reader || focus == search || focus == tree)) SetFocus(pdfWindow);
      else if (!pdf && focus == pdfWindow) SetFocus(reader);
    }
    ShowWindow(tree, toc ? SW_SHOW : SW_HIDE);
    ShowWindow(splitter, toc ? SW_SHOW : SW_HIDE);
    ShowWindow(search, find ? SW_SHOW : SW_HIDE);
    // Keep the tree's painting and scroll blits outside the divider's hit area.
    MoveWindow(tree, 0, top + Px(32), std::max(0, actualSidebar - Px(4)),
      std::max(0, bottom - top - Px(32)), TRUE);
    MoveWindow(splitter, actualSidebar - Px(4), top, Px(8), bottom - top, TRUE);
    // Keep vertical padding outside RichEdit so table scroll blits cannot draw into it.
    const int padding = Px(18);
    MoveWindow(reader, left, top + padding, std::max(0, static_cast<int>(rect.right) - left),
      std::max(0, bottom - top - 2 * padding), TRUE);
    MoveWindow(search, Px(12), strip + Px(44), std::max(1, static_cast<int>(rect.right) - Px(235)), Px(26), TRUE);
    // Horizontal padding goes inside, through EM_SETRECT, so the scroll bar
    // stays at the window edge.
    RECT text{};
    GetClientRect(reader, &text);
    text.left += Px(28);
    text.right -= Px(28);
    SendMessageW(reader, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&text));
    // Measuring every label on each mouse move makes the drag lag; they are
    // refitted once when the divider is released.
    if (!dragging) UpdateTreeLabels();
    InvalidateRect(window, nullptr, FALSE);
  }

  // Lays the window out again when a tab added or closed changes the number
  // of tab rows, and widens it if the tabs no longer fit.
  void SyncTabRows() {
    EnsureMinimumWidth();
    if (TabRows() != layoutRows) Layout();
  }

  // The width tables are laid out to, in twips: the reader less its 28 pixel
  // insets and some room for the scroll bar.
  int TextWidthTwips() const {
    RECT rect{};
    GetClientRect(reader, &rect);
    return std::max(2400, MulDiv(std::max(0L, rect.right - Px(64)), 1440, static_cast<int>(dpi)));
  }

  // ===================== Tabs =======================

  // Records the reading position and the sidebar folding of the current tab
  // before it is hidden, reloaded or saved.
  void CaptureScroll() {
    if (auto* tab = Current()) {
      if (tab->pdf) {
        // Only while this tab's file is the one in the view and laid out.
        if (pdfView.Path() == tab->path && pdfView.State().phase == winmr::PdfState::Phase::Ready) {
          tab->pdfPosition = pdfView.Position();
          tab->pdfZoom = pdfView.Zoom();
        }
        return;
      }
      POINT position{};
      SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&position));
      // Still parked where a shorter reload clamped it: keep the wanted place.
      const bool parked = tab->clamped && position.y == tab->clampedAt;
      if (!parked) {
        tab->scroll = position;
        tab->clamped = false;
      }
      const auto shown = std::min(treeItems.size(), tab->document.headings.size());
      for (size_t i = 0; i < shown; ++i) {
        const auto child = TreeView_GetChild(tree, treeItems[i]);
        if (!child) continue;
        const auto expanded = TreeView_GetItemState(tree, treeItems[i], TVIS_EXPANDED);
        const auto& slug = tab->document.headings[i].slug;
        if (expanded & TVIS_EXPANDED) tab->collapsed.erase(slug);
        else tab->collapsed.insert(slug);
      }
    }
  }

  // Selects the file's tab, adding one if needed. The path is made canonical
  // and compared without case, so the same file reached through a relative
  // link, a short name or different capitals never gets a second tab.
  // With MaxTabs open, a new file is listed in `refused` instead; the caller
  // reports the batch with WarnRefused.
  void AddPath(const std::filesystem::path& input) {
    std::error_code error;
    const auto path = std::filesystem::weakly_canonical(std::filesystem::absolute(input), error);
    if (error || !std::filesystem::is_regular_file(path, error)) {
      status = L"File not found: " + input.wstring();
      return;
    }
    const auto found = std::find_if(tabs.begin(), tabs.end(), [&](const Tab& tab) {
      return _wcsicmp(tab.path.c_str(), path.c_str()) == 0;
    });
    if (found != tabs.end()) {
      active = static_cast<int>(found - tabs.begin());
      Remember(*found);
    }
    else if (tabs.size() >= MaxTabs) refused.push_back(path.wstring());
    else {
      Tab tab;
      tab.path = path;
      tab.pdf = winmr::pdf::IsPdfFile(path);
      tab.epub = winmr::epub::IsEpubFile(path);
      ApplyRecord(tab);
      Remember(tab);
      tabs.push_back(std::move(tab));
      active = static_cast<int>(tabs.size()) - 1;
    }
  }

  void OpenPath(const std::filesystem::path& path) {
    CaptureScroll();
    AddPath(path);
    LoadCurrent();
    Save();
    WarnRefused();
  }

  // Files handed over by a second launch through WM_COPYDATA.
  void OpenIncoming() {
    if (incoming.empty()) return;
    CaptureScroll();
    auto paths = std::move(incoming);
    incoming.clear();
    for (const auto& path : paths) AddPath(path);
    if (Current()) LoadCurrent();
    else Welcome();
    Save();
    WarnRefused();
  }

  // One message for everything a batch could not open. The smoke test runs
  // unattended, so it only notes the count in the status line.
  void WarnRefused() {
    if (refused.empty()) return;
    std::wstring message = L"WinMR can keep up to " + std::to_wstring(MaxTabs) +
      L" files open. Close a tab, then open again:\n\n";
    for (size_t i = 0; i < refused.size() && i < 10; ++i) {
      message += std::filesystem::path(refused[i]).filename().wstring() + L"\n";
    }
    if (refused.size() > 10) message += L"... and " + std::to_wstring(refused.size() - 10) + L" more\n";
    status = std::to_wstring(refused.size()) + L" file(s) not opened: tab limit reached";
    refused.clear();
    InvalidateRect(window, nullptr, FALSE);
    if (options.smoke) return;
    ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
    BringToFront(window);
    MessageBoxW(window, message.c_str(), L"WinMR", MB_OK | MB_ICONWARNING);
  }

  void SwitchTab(int index) {
    if (tabs.empty()) return;
    CaptureScroll();
    active = std::clamp(index, 0, static_cast<int>(tabs.size()) - 1);
    Remember(tabs[static_cast<size_t>(active)]);
    LoadCurrent();
    Save();
  }

  void CloseTab(int index) {
    if (index < 0 || index >= static_cast<int>(tabs.size())) return;
    CaptureScroll();
    Remember(tabs[static_cast<size_t>(index)]);
    tabs.erase(tabs.begin() + index);
    jumped = {};
    if (index < active) --active;
    active = tabs.empty() ? -1 : std::clamp(active, 0, static_cast<int>(tabs.size()) - 1);
    if (Current()) LoadCurrent();
    else Welcome();
    Save();
  }

  // Tabs are all one width, ten to a row, shrinking to fit the window.
  int TabWidth() const {
    const int perRow = std::min(static_cast<int>(tabs.size()), static_cast<int>(TabsPerRow));
    if (!perRow) return 0;
    RECT client{};
    GetClientRect(window, &client);
    return std::min(Px(190), (static_cast<int>(client.right) - Px(16)) / perRow - Px(2));
  }

  // The tab slot nearest to `point`, so a drag past either end of a row, or
  // out of the strip, still lands on the first or last tab.
  int TabAt(POINT point) const {
    const int count = static_cast<int>(tabs.size());
    if (!count) return -1;
    const int row = std::clamp(static_cast<int>(point.y) / Px(TabRowHeight), 0, TabRows() - 1);
    const int column = std::clamp((static_cast<int>(point.x) - Px(8)) / (TabWidth() + Px(2)), 0,
      static_cast<int>(TabsPerRow) - 1);
    return std::min(row * static_cast<int>(TabsPerRow) + column, count - 1);
  }

  // Moves a tab to another slot; the tabs between shift over by one. The
  // active file stays active wherever it ends up.
  void MoveTab(int from, int to) {
    const int count = static_cast<int>(tabs.size());
    if (from < 0 || to < 0 || from >= count || to >= count || from == to) return;
    if (from < to) std::rotate(tabs.begin() + from, tabs.begin() + from + 1, tabs.begin() + to + 1);
    else std::rotate(tabs.begin() + to, tabs.begin() + from, tabs.begin() + from + 1);
    if (active == from) active = to;
    else if (from < active && active <= to) --active;
    else if (to <= active && active < from) ++active;
    jumped = {};
    InvalidateRect(window, nullptr, FALSE);
  }

  // ===================== Document display =======================

  void Welcome() {
    HidePopup();
    SyncTabRows();
    if (!pdfView.Path().empty()) pdfView.Close();
    if (pdfShown) Layout();
    shownScale = textScale;
    SetWindowTextW(window, L"WinMR");
    SetWindowTextW(reader, L"WinMR\r\rMulti-Reader for Windows\r\r"
      L"Open Markdown, PDF and EPUB files with Ctrl+O, or drop files into this window.\r\r"
      L"Ctrl+F  Find     Ctrl+Tab  Switch tabs     Ctrl+W  Close tab\r"
      L"Drag a tab to move it\r"
      L"Ctrl+B  Toggle contents     Ctrl+E  Edit externally\r"
      L"Ctrl+P  Print (choose Microsoft Print to PDF for a PDF)\r"
      L"Ctrl+T  Switch between Ayu Dark and Ayu Light\r"
      L"F1  Help\r"
      L"Ctrl+Plus / Minus  Text size     Ctrl+0  Normal size\r\r"
      L"Your tabs and reading positions are saved in %USERPROFILE%\\.winmr\\settings.ini.");
    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE;
    format.crTextColor = colors->foreground;
    format.yHeight = MulDiv(260, textScale, 100);   // twips
    wcscpy_s(format.szFaceName, L"Segoe UI");
    SendMessageW(reader, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
    TreeView_DeleteAllItems(tree);
    treeItems.clear();
    status = L"Read-only  |  " + std::wstring(colors->name) + L"  |  Ctrl+O to open";
    InvalidateRect(window, nullptr, FALSE);
  }

  // Every link click arrives as EN_LINK and goes through the checks in OpenLink.
  void StreamDocument(Tab& tab) {
    SendMessageW(reader, WM_SETREDRAW, FALSE, 0);
    winmr::ShowDocument(reader, tab.document);
    SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&tab.scroll));
    POINT reached{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&reached));
    tab.clamped = reached.y < tab.scroll.y;
    tab.clampedAt = reached.y;
    SendMessageW(reader, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(reader, nullptr, TRUE);
  }

  // Inline pictures for a tab, resolved against the folder of its file, or
  // for a book, taken from inside it.
  winmr::PictureSource Pictures(const Tab& tab) {
    if (tab.epub) return BookPictures(tab.book, BookKey(tab.path, tab.modified, tab.size));
    return [this, folder = tab.path.parent_path()](const std::wstring& target) {
      return pictures.Find(folder, target);
    };
  }

  // Names a book's pictures in the cache by file and version.
  static std::wstring BookKey(const std::filesystem::path& path, std::filesystem::file_time_type modified, uintmax_t size) {
    return path.wstring() + L"|" + std::to_wstring(modified.time_since_epoch().count()) + L"|" + std::to_wstring(size);
  }

  // A book writes its pictures as "epub-picture:N".
  winmr::PictureSource BookPictures(std::shared_ptr<const winmr::epub::Book> book, std::wstring key) {
    return [this, book = std::move(book), key = std::move(key)](const std::wstring& target) -> const winmr::Picture* {
      const std::wstring_view prefix = winmr::epub::PicturePrefix;
      if (!book || !target.starts_with(prefix) || target.size() == prefix.size() || target.size() > prefix.size() + 9 ||
        !std::all_of(target.begin() + static_cast<std::ptrdiff_t>(prefix.size()), target.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
        return nullptr;
      const size_t index = std::stoul(target.substr(prefix.size()));
      if (index >= book->pictures.size()) return nullptr;
      return pictures.FindData(key + L"|" + std::to_wstring(index), [&] { return book->Picture(index); });
    };
  }

  // The reader position RichEdit is expected to give Markdown byte `offset`:
  // the start of the first run of text at or after it.
  static long ReaderPosition(const winmr::Document& document, size_t offset) {
    const auto mark = std::lower_bound(document.sources.begin(), document.sources.end(), offset,
      [](const winmr::SourceMark& candidate, size_t wanted) { return candidate.offset < wanted; });
    return mark == document.sources.end() ? static_cast<long>(document.text.size()) : mark->position;
  }

  // The slug of the next entry at `level` in a contents tree: its path of
  // sibling numbers ("2.1.3"), so folding is remembered by place.
  static std::wstring NumberSlug(std::vector<unsigned>& numbers, unsigned level) {
    numbers.resize(std::max(1u, level), 0);
    ++numbers.back();
    std::wstring slug;
    for (const auto number : numbers) slug += (slug.empty() ? L"" : L".") + std::to_wstring(number);
    return slug;
  }

  // A book with a table of contents lists it in the sidebar instead of the
  // headings of its text.
  static void ApplyContents(winmr::Document& document, const winmr::epub::Book& book) {
    if (book.contents.empty()) return;
    std::vector<winmr::Heading> headings;
    std::vector<unsigned> numbers;
    for (const auto& entry : book.contents) {
      winmr::Heading heading;
      heading.title = entry.title;
      heading.slug = NumberSlug(numbers, entry.level);
      heading.level = entry.level;
      heading.position = heading.sourcePosition = ReaderPosition(document, entry.offset);
      headings.push_back(std::move(heading));
    }
    document.headings = std::move(headings);
  }

  // Follows a link within a book ("#epub-N") to where its target is shown.
  // Returns false when the link is not one, or its target is not in the book.
  bool JumpToAnchor(const std::wstring& slug) {
    const auto* tab = Current();
    const std::wstring_view prefix = winmr::epub::LinkPrefix;
    if (!tab || !tab->book || !slug.starts_with(prefix) || slug.size() == prefix.size() || slug.size() > prefix.size() + 9 ||
      !std::all_of(slug.begin() + static_cast<std::ptrdiff_t>(prefix.size()), slug.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
      return false;
    const size_t index = std::stoul(slug.substr(prefix.size()));
    if (index >= tab->book->anchors.size() || tab->book->anchors[index] == std::string::npos) return false;
    const long predicted = ReaderPosition(tab->document, tab->book->anchors[index]);
    // RichEdit's actual layout drifts from the prediction; the nearest entry
    // of the contents at or before it shows by how much.
    long drift = 0;
    for (const auto& heading : tab->document.headings) {
      if (heading.sourcePosition <= predicted) drift = heading.position - heading.sourcePosition;
    }
    const long position = std::clamp(predicted + drift, 0L, static_cast<long>(RichText(reader).size()));
    SetFocus(reader);
    CHARRANGE range{position, position};
    SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    RevealPosition(position);
    jumped = {};
    return true;
  }

  // Prints the current document through the standard print dialog;
  // "Microsoft Print to PDF" makes a PDF. The page is always laid out in
  // Ayu Light at normal size, whatever the screen shows, so dark mode never
  // prints white-on-black and the text size slider never changes the paper.
  void Print() {
    auto* tab = Current();
    if (!tab || !tab->loaded) return;
    PRINTDLGW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.Flags = PD_RETURNDC | PD_NOSELECTION | PD_NOPAGENUMS | PD_USEDEVMODECOPIESANDCOLLATE;
    if (!PrintDlgW(&dialog)) return;
    struct Job {
      PRINTDLGW& dialog;
      HWND edit = nullptr;
      ~Job() {
        if (edit) DestroyWindow(edit);
        if (dialog.hDC) DeleteDC(dialog.hDC);
        if (dialog.hDevMode) GlobalFree(dialog.hDevMode);
        if (dialog.hDevNames) GlobalFree(dialog.hDevNames);
      }
    } job{dialog};
    const HDC printer = dialog.hDC;
    if (!printer) throw std::runtime_error("The printer could not be opened.");

    // Twips relative to the printable area, which starts at the physical
    // offset; margins of 3/4 inch from the paper edge where the printer allows.
    const int dpiX = GetDeviceCaps(printer, LOGPIXELSX);
    const int dpiY = GetDeviceCaps(printer, LOGPIXELSY);
    const auto twipsX = [&](int pixels) { return MulDiv(pixels, 1440, dpiX); };
    const auto twipsY = [&](int pixels) { return MulDiv(pixels, 1440, dpiY); };
    const int offsetX = twipsX(GetDeviceCaps(printer, PHYSICALOFFSETX));
    const int offsetY = twipsY(GetDeviceCaps(printer, PHYSICALOFFSETY));
    const int paperWidth = twipsX(GetDeviceCaps(printer, PHYSICALWIDTH));
    const int paperHeight = twipsY(GetDeviceCaps(printer, PHYSICALHEIGHT));
    const int printableWidth = twipsX(GetDeviceCaps(printer, HORZRES));
    const int printableHeight = twipsY(GetDeviceCaps(printer, VERTRES));
    constexpr int Margin = 1080;
    RECT body{std::max(0, Margin - offsetX), std::max(0, Margin - offsetY),
      std::min(printableWidth, paperWidth - Margin - offsetX), std::min(printableHeight, paperHeight - Margin - offsetY)};
    if (body.right - body.left < 1440 || body.bottom - body.top < 1440)
      throw std::runtime_error("The paper is too small to print on.");

    const auto document = winmr::RenderMarkdown(tab->source, body.right - body.left - 60, winmr::Theme::AyuLight, 100,
      Pictures(*tab), tab->book ? &tab->book->fonts : nullptr, winmr::IsPlainText(tab->path));
    job.edit = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | ES_MULTILINE, 0, 0, 0, 0, window, nullptr,
      GetModuleHandleW(nullptr), nullptr);
    if (!job.edit) throw std::runtime_error("Cannot create the print layout.");
    SendMessageW(job.edit, EM_EXLIMITTEXT, 0, -1);
    winmr::StreamRtf(job.edit, document.rtf);
    GETTEXTLENGTHEX lengthQuery{GTL_NUMCHARS | GTL_PRECISE, 1200};
    const long length = static_cast<long>(SendMessageW(job.edit, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&lengthQuery), 0));

    const auto name = tab->path.filename().wstring();
    DOCINFOW info{};
    info.cbSize = sizeof(info);
    info.lpszDocName = name.c_str();
    if (StartDocW(printer, &info) <= 0) throw std::runtime_error("The printer did not start the document.");
    const HFONT footerFont = CreateFontW(-MulDiv(9, dpiY, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    FORMATRANGE range{};
    range.hdc = range.hdcTarget = printer;
    range.rcPage = {0, 0, printableWidth, printableHeight};
    range.chrg = {0, -1};
    bool failed = false;
    for (int page = 1; range.chrg.cpMin < length; ++page) {
      if (StartPage(printer) <= 0) { failed = true; break; }
      range.rc = body;
      const long next = static_cast<long>(SendMessageW(job.edit, EM_FORMATRANGE, TRUE, reinterpret_cast<LPARAM>(&range)));
      const int saved = SaveDC(printer);
      SetMapMode(printer, MM_TEXT);
      SelectObject(printer, footerFont);
      SetTextColor(printer, RGB(110, 110, 110));
      SetBkMode(printer, TRANSPARENT);
      const auto footer = name + L"  \u2014  page " + std::to_wstring(page);
      const int footerTop = MulDiv(body.bottom + 240, dpiY, 1440);
      RECT footerRect{MulDiv(body.left, dpiX, 1440), footerTop, MulDiv(body.right, dpiX, 1440), footerTop + MulDiv(400, dpiY, 1440)};
      DrawTextW(printer, footer.c_str(), -1, &footerRect, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
      RestoreDC(printer, saved);
      if (EndPage(printer) <= 0) { failed = true; break; }
      if (next <= range.chrg.cpMin) break;   // nothing fitted: stop rather than loop forever
      range.chrg.cpMin = next;
    }
    SendMessageW(job.edit, EM_FORMATRANGE, FALSE, 0);
    DeleteObject(footerFont);
    if (failed) {
      AbortDoc(printer);
      throw std::runtime_error("Printing failed.");
    }
    EndDoc(printer);
  }

  // Shows the current tab, reading the file only when it is new or has
  // changed on disk, and re-rendering when the reader width has changed.
  void LoadCurrent(bool reload = false) {
    auto* tab = Current();
    if (!tab) return;
    HidePopup();
    SyncTabRows();
    SetWindowTextW(window, (tab->path.filename().wstring() + L" - WinMR").c_str());
    if (tab->pdf != pdfShown) Layout();
    if (tab->pdf) {
      ShowPdf(*tab, reload);
      return;
    }
    // The page view keeps nothing for Markdown tabs; a PDF tab opens its
    // file again when it is next shown.
    if (!pdfView.Path().empty()) pdfView.Close();
    shownScale = textScale;
    try {
      if (tab->loaded && !reload) {
        std::error_code error;
        const auto modified = std::filesystem::last_write_time(tab->path, error);
        if (!error) {
          const auto size = std::filesystem::file_size(tab->path, error);
          if (!error) reload = modified != tab->modified || size != tab->size;
        }
      }
      if (reload || !tab->loaded) {
        // Stamp before reading so a write during the read is detected on the next check.
        const auto modified = std::filesystem::last_write_time(tab->path);
        const auto size = std::filesystem::file_size(tab->path);
        if (!tab->loaded) {
          tab->modified = modified;
          tab->size = size;
        }
        auto encoding = tab->encoding;
        std::string source;
        std::shared_ptr<const winmr::epub::Book> book;
        if (tab->epub) {
          auto read = std::make_shared<winmr::epub::Book>(winmr::epub::Read(tab->path));
          source = std::move(read->markdown);
          read->markdown.clear();
          book = std::move(read);
        } else {
          source = winmr::ReadMarkdown(tab->path, encoding);
          if (winmr::IsPlainText(tab->path)) source = winmr::AddChapterHeadings(std::move(source));
        }
        // Changed while we read: a mix of old and new bytes. Keep what is on
        // screen; the next poll sees the new stamp and reads it again.
        std::error_code error;
        const auto modifiedAfter = std::filesystem::last_write_time(tab->path, error);
        const auto sizeAfter = error ? size : std::filesystem::file_size(tab->path, error);
        if (error || modifiedAfter != modified || sizeAfter != size)
          throw std::runtime_error("The file changed while it was being read.");
        auto document = winmr::RenderMarkdown(source, TextWidthTwips(), colors->theme, textScale,
          book ? BookPictures(book, BookKey(tab->path, modified, size)) : Pictures(*tab), book ? &book->fonts : nullptr,
          winmr::IsPlainText(tab->path));
        if (book) ApplyContents(document, *book);
        tab->source = std::move(source);
        tab->book = std::move(book);
        tab->document = std::move(document);
        tab->encoding = encoding;
        tab->modified = modified;
        tab->size = size;
        tab->loaded = true;
        tab->renderWidth = TextWidthTwips();
        tab->renderScale = textScale;
        if (tab->epub && !tab->folded && !tab->document.headings.empty()) {
          tab->collapsed = ParentSlugs(tab->document.headings);
          tab->folded = true;
        }
      } else if (tab->renderWidth != TextWidthTwips() || tab->renderScale != textScale) {
        tab->document = winmr::RenderMarkdown(tab->source, TextWidthTwips(), colors->theme, textScale, Pictures(*tab),
          tab->book ? &tab->book->fonts : nullptr, winmr::IsPlainText(tab->path));
        if (tab->book) ApplyContents(tab->document, *tab->book);
        tab->renderWidth = TextWidthTwips();
        tab->renderScale = textScale;
      }
      if (GetFocus() != search && GetFocus() != splitter) SetFocus(reader);
      StreamDocument(*tab);
      RebuildTree();
      if (tab->book) {
        status = tab->path.wstring() + L"  |  " + (tab->book->title.empty() ? L"" : tab->book->title + L"  |  ") +
          std::to_wstring(tab->document.headings.size()) +
          (tab->book->contents.empty() ? L" headings" : L" contents entries");
      } else status = tab->path.wstring() + L"  |  " + std::to_wstring(tab->document.headings.size()) + L" headings";
      if (tab->document.headings.size() > MaxContents)
        status += L" (contents lists the first " + std::to_wstring(MaxContents) + L")";
    } catch (const std::exception& error) {
      SendMessageW(reader, WM_SETREDRAW, TRUE, 0);
      status = winmr::FromUtf8(error.what()) + L" " + tab->path.wstring();
      // A file caught half written by another program fails to read. Keep
      // the last good copy on screen; the next poll picks up the finished one.
      if (tab->loaded) {
        StreamDocument(*tab);
        RebuildTree();
      } else {
        SetWindowTextW(reader, status.c_str());
        TreeView_DeleteAllItems(tree);
        treeItems.clear();
      }
    }
    InvalidateRect(window, nullptr, FALSE);
  }

  // Shows a PDF tab in the page view. Reading and rendering happen on the
  // view's worker thread; the status line follows through PdfChanged. The
  // file is opened again when it is new to the view, when asked to reload,
  // or when it has changed on disk, keeping the page in view.
  void ShowPdf(Tab& tab, bool reload) {
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(tab.path, error);
    const auto size = error ? 0 : std::filesystem::file_size(tab.path, error);
    if (!error) {
      if (tab.loaded && (modified != tab.modified || size != tab.size)) reload = true;
      tab.modified = modified;
      tab.size = size;
    }
    tab.loaded = true;
    const bool fresh = pdfView.Path() != tab.path;
    if (fresh) pdfView.Open(tab.path, tab.pdfPosition, tab.pdfZoom, false);
    else if (reload) pdfView.Open(tab.path, tab.pdfPosition, tab.pdfZoom, true);
    // The bookmarks from the last load stay until the view has read the
    // file again (PdfChanged).
    if (fresh) tab.pdfDocument = 0;
    RebuildTree();
    Layout();
    if (fresh && GetFocus() != splitter && IsWindowVisible(window)) SetFocus(pdfWindow);
    PdfChanged();
    InvalidateRect(window, nullptr, FALSE);
  }

  // ===================== Contents sidebar =======================

  // Takes the page view's bookmarks into the tab as headings. Their slug is
  // the path of sibling numbers ("2.1.3"), so folding is remembered by place.
  void LoadBookmarks(Tab& tab) {
    tab.pdfDocument = pdfView.State().document;
    std::vector<winmr::Heading> headings;
    std::vector<unsigned> numbers;
    for (const auto& item : pdfView.Outline()) {
      winmr::Heading heading;
      heading.title = winmr::FromUtf8(item.title);
      heading.slug = NumberSlug(numbers, item.level);
      heading.level = item.level;
      heading.position = item.page;
      headings.push_back(std::move(heading));
    }
    tab.document.headings = std::move(headings);
    if (!tab.folded && !tab.document.headings.empty()) {
      tab.collapsed = ParentSlugs(tab.document.headings);
      tab.folded = true;
    }
    jumped = {};
    RebuildTree();
    Layout();
  }

  // The slugs of the entries that have entries under them.
  static std::set<std::wstring> ParentSlugs(const std::vector<winmr::Heading>& headings) {
    std::set<std::wstring> slugs;
    for (size_t i = 0; i + 1 < headings.size(); ++i) {
      if (headings[i + 1].level > headings[i].level) slugs.insert(headings[i].slug);
    }
    return slugs;
  }

  // Expand all / Collapse all from the contents menu. Collapsing leaves the
  // top level, with the section in view selected.
  void FoldAll(bool collapse) {
    auto* tab = Current();
    if (!tab || tab->document.headings.empty()) return;
    tab->collapsed = collapse ? ParentSlugs(tab->document.headings) : std::set<std::wstring>{};
    if (tab->pdf || tab->epub) tab->folded = true;
    RebuildTree();
    FollowScroll();
    if (const auto item = TreeView_GetSelection(tree)) TreeView_EnsureVisible(tree, item);
  }

  // The menu of the contents sidebar, at `point` in screen coordinates
  // (-1, -1 from the keyboard: at the selected entry).
  void TreeMenu(POINT point) {
    const auto* tab = Current();
    if (!tab || tab->document.headings.empty()) return;
    if (point.x == -1 && point.y == -1) {
      RECT rect{};
      const auto item = TreeView_GetSelection(tree);
      if (!item || !TreeView_GetItemRect(tree, item, &rect, TRUE)) rect = {Px(8), Px(8), Px(8), Px(8)};
      point = {rect.left, rect.bottom};
      ClientToScreen(tree, &point);
    }
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, ExpandAllCommand, L"&Expand All");
    AppendMenuW(menu, MF_STRING, CollapseAllCommand, L"&Collapse All");
    SetForegroundWindow(window);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
  }

  // ===================== Translation =======================

  // CC-CEDICT is read the first time the mouse moves over the text (about
  // a second for its 120,000 entries), on a worker thread so the reader
  // never waits for it. Without the file next to WinMR.exe translation is
  // simply not offered.
  static std::filesystem::path DictionaryPath() {
    std::wstring module(MAX_PATH, L'\0');
    DWORD length = 0;
    while ((length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()))) == module.size())
      module.resize(module.size() * 2);
    module.resize(length);
    return std::filesystem::path(module).parent_path() / winmr::dictionary::FileName;
  }

  void StartDictionary() {
    if (dictionaryState != DictionaryState::Idle) return;
    const auto path = DictionaryPath();
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) {
      dictionaryState = DictionaryState::Missing;
      return;
    }
    dictionaryState = DictionaryState::Loading;
    const HWND target = window;
    dictionaryLoader = std::thread([this, path, target] {
      try {
        loaded = winmr::dictionary::Dictionary::Load(path);
      } catch (const std::exception& failure) {
        loadError = failure.what();
      } catch (...) {
        loadError = "unknown error";
      }
      PostMessageW(target, DictionaryMessage, 0, 0);
    });
  }

  void FinishDictionary() {
    if (!dictionaryLoader.joinable()) return;
    dictionaryLoader.join();
    if (loaded) {
      dictionary = std::move(loaded);
      dictionaryState = DictionaryState::Ready;
    } else {
      dictionaryState = DictionaryState::Missing;
      std::wstring reason;
      try { reason = winmr::FromUtf8(loadError); } catch (const std::exception&) { reason = L"invalid text"; }
      status = L"The dictionary could not be read: " + reason;
      InvalidateRect(window, nullptr, FALSE);
    }
  }

  // For the menu and the smoke test, which need the answer now.
  void WaitDictionary() {
    StartDictionary();
    FinishDictionary();
  }

  void HidePopup() {
    if (window) {
      KillTimer(window, TranslateTimer);
      KillTimer(window, PopupTimer);
    }
    popup.Hide();
    popupPinned = false;
  }

  LONG ReaderLength() const {
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    return static_cast<LONG>(SendMessageW(reader, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&length), 0));
  }

  std::wstring ReaderRange(LONG start, LONG end) const {
    if (end <= start) return {};
    std::wstring text(static_cast<size_t>(end - start) + 1, L'\0');
    TEXTRANGEW range{{start, end}, text.data()};
    const auto copied = SendMessageW(reader, EM_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&range));
    text.resize(static_cast<size_t>(std::max<LRESULT>(copied, 0)));
    return text;
  }

  POINT CharPosition(LONG index) const {
    POINTL point{};
    SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), index);
    return {point.x, point.y};
  }

  // The bottom of the line holding `index`: the top of the next line, or
  // for the last line an estimate from the text size.
  LONG LineBottom(LONG index) const {
    const auto top = CharPosition(index).y;
    const auto line = SendMessageW(reader, EM_EXLINEFROMCHAR, 0, index);
    const auto next = SendMessageW(reader, EM_LINEINDEX, line + 1, 0);
    if (next > index) {
      const auto bottom = CharPosition(static_cast<LONG>(next)).y;
      if (bottom > top) return bottom;
    }
    return top + Px(MulDiv(24, textScale, 100));
  }

  // The character under `point` (reader client coordinates), or -1 when
  // the point is beside the text, between lines or past a line's end;
  // EM_CHARFROMPOS alone always answers with the nearest character.
  LONG CharAt(POINT point) const {
    POINTL at{point.x, point.y};
    const auto index = static_cast<LONG>(SendMessageW(reader, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&at)));
    const auto length = ReaderLength();
    for (const LONG candidate : {index, index - 1}) {
      if (candidate < 0 || candidate >= length) continue;
      const auto start = CharPosition(candidate);
      const auto end = CharPosition(candidate + 1);
      if (point.y < start.y || point.y >= LineBottom(candidate)) continue;
      const LONG right = end.y == start.y && end.x > start.x ? end.x : start.x + Px(MulDiv(16, textScale, 100));
      if (point.x >= start.x && point.x < right) return candidate;
    }
    return -1;
  }

  // The screen rectangle of characters [start, end): their box on one
  // line, the width of the reader when they span lines.
  RECT RangeRect(LONG start, LONG end) const {
    const auto first = CharPosition(start);
    const auto last = CharPosition(end - 1);
    const auto after = CharPosition(end);
    RECT rect{first.x, first.y, 0, LineBottom(end - 1)};
    if (last.y == first.y) {
      rect.right = after.y == last.y && after.x > last.x ? after.x : last.x + Px(MulDiv(16, textScale, 100));
    } else {
      RECT client{};
      GetClientRect(reader, &client);
      rect.left = client.left;
      rect.right = client.right;
    }
    MapWindowPoints(reader, nullptr, reinterpret_cast<POINT*>(&rect), 2);
    return rect;
  }

  struct ReaderTranslation {
    winmr::dictionary::Translation translation;
    LONG start = 0;                // the reader characters it covers
    LONG end = 0;
    std::wstring note;
  };

  // The translation of the selection or the word at `index`. A hover
  // (`hover`) translates an English word by itself, but Chinese only when
  // it is selected: Chinese has no spaces, so the word under the mouse is a
  // guess, while a selection says what is meant. Empty `words` for nothing.
  ReaderTranslation TranslateIndex(LONG index, bool hover) {
    ReaderTranslation result;
    if (!dictionary || index < 0) return result;
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    if (selection.cpMin < selection.cpMax && index >= selection.cpMin && index < selection.cpMax) {
      constexpr LONG MaxSelection = 200;
      if (selection.cpMax - selection.cpMin > MaxSelection) {
        result.note = L"The selection is too long to translate.";
        return result;
      }
      const auto text = ReaderRange(selection.cpMin, selection.cpMax);
      result.translation = winmr::dictionary::TranslateText(*dictionary, text, 12);
      result.start = selection.cpMin;
      result.end = selection.cpMax;
      if (result.translation.words.empty()) result.note = L"Not found in the dictionary.";
      return result;
    }
    constexpr LONG Around = 64;
    const LONG from = std::max<LONG>(0, index - Around);
    const auto text = ReaderRange(from, std::min(ReaderLength(), index + Around));
    const auto position = static_cast<size_t>(index - from);
    if (position >= text.size()) return result;
    const auto target = winmr::dictionary::WordAt(text, position);
    if (!target.length || (hover && target.chinese)) return result;
    result.translation = winmr::dictionary::TranslateAt(*dictionary, text, position, hover ? 4 : 8);
    if (result.translation.words.empty()) return result;
    result.start = from + static_cast<LONG>(result.translation.start);
    result.end = result.start + static_cast<LONG>(result.translation.length);
    if (!result.translation.chinese) {
      const auto word = text.substr(result.translation.start, result.translation.length);
      if (CompareStringOrdinal(word.data(), static_cast<int>(word.size()), result.translation.query.data(),
            static_cast<int>(result.translation.query.size()), TRUE) != CSTR_EQUAL)
        result.note = word + L" \x2192 " + result.translation.query;
    }
    return result;
  }

  void ShowTranslation(const ReaderTranslation& found, bool pinned) {
    if (found.translation.words.empty() && found.note.empty()) return;
    popup.Show(window, found.translation, found.note, RangeRect(found.start, std::max(found.end, found.start + 1)),
      *colors, dpi);
    popupStart = found.start;
    popupEnd = std::max(found.end, found.start + 1);
    popupPinned = pinned;
    popupMisses = 0;
    if (!pinned) SetTimer(window, PopupTimer, 100, nullptr);
  }

  // Translate on Hover, which each document keeps for itself.
  bool HoverTranslate() {
    const auto* tab = Current();
    return tab && tab->hoverTranslate;
  }

  // The reader saw the mouse move: a translation follows if it rests.
  void ReaderMouseMove(WPARAM keys, POINT point) {
    if (point.x == lastMouse.x && point.y == lastMouse.y) return;   // RichEdit repeats moves
    lastMouse = point;
    if (!HoverTranslate() || (keys & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) {
      KillTimer(window, TranslateTimer);
      return;
    }
    StartDictionary();
    if (dictionaryState == DictionaryState::Missing) return;
    UINT rest = 0;
    SystemParametersInfoW(SPI_GETMOUSEHOVERTIME, 0, &rest, 0);
    SetTimer(window, TranslateTimer, std::max<UINT>(rest, 500), nullptr);
  }

  // TranslateTimer: the mouse has rested on the text.
  void Hover() {
    KillTimer(window, TranslateTimer);
    if (dictionaryState == DictionaryState::Loading) {
      SetTimer(window, TranslateTimer, 200, nullptr);   // ask again once it is read
      return;
    }
    if (!HoverTranslate() || !dictionary || GetForegroundWindow() != window || !IsWindowVisible(reader)) return;
    POINT cursor{};
    GetCursorPos(&cursor);
    if (WindowFromPoint(cursor) != reader) return;
    ScreenToClient(reader, &cursor);
    const auto index = CharAt(cursor);
    if (index < 0) return;
    if (popup.Visible() && index >= popupStart && index < popupEnd) return;   // already shown
    const auto found = TranslateIndex(index, true);
    if (found.translation.words.empty() && found.end <= found.start) return;
    ShowTranslation(found, false);
  }

  // PopupTimer: a hover translation closes once the mouse leaves its word
  // for a moment (three ticks, so crossing a gap between letters is fine).
  void WatchPopup() {
    if (!popup.Visible() || popupPinned) {
      KillTimer(window, PopupTimer);
      return;
    }
    POINT cursor{};
    GetCursorPos(&cursor);
    RECT word = RangeRect(popupStart, popupEnd);
    InflateRect(&word, Px(4), Px(4));
    const bool over = PtInRect(&word, cursor) && WindowFromPoint(cursor) == reader;
    popupMisses = over ? 0 : popupMisses + 1;
    if (popupMisses >= 3) HidePopup();
  }

  // Right-click on the text: Translate, Copy, Select All and the hover
  // switch. `point` is in screen coordinates, -1, -1 from the keyboard.
  void ReaderMenu(POINT point) {
    HidePopup();
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    LONG index = -1;
    if (point.x == -1 && point.y == -1) {
      index = selection.cpMin;
      auto at = CharPosition(index);
      at.y = LineBottom(index);
      ClientToScreen(reader, &at);
      point = at;
    } else {
      POINT client = point;
      ScreenToClient(reader, &client);
      index = CharAt(client);
    }
    WaitDictionary();
    const auto found = Current() ? TranslateIndex(index, false) : ReaderTranslation{};
    std::wstring label = L"&Translate";
    if (!dictionary) label += L" (no dictionary)";
    else if (!found.translation.words.empty()) {
      auto shown = found.translation.chinese ? found.translation.query : ReaderRange(found.start, found.end);
      std::replace_if(shown.begin(), shown.end(), [](wchar_t c) { return c < L' '; }, L' ');
      if (shown.size() > 24) shown = shown.substr(0, 23) + L"\x2026";
      std::wstring escaped;
      for (const auto c : shown) escaped += c == L'&' ? std::wstring(L"&&") : std::wstring(1, c);
      label += L" \x201c" + escaped + L"\x201d";
    }
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (found.translation.words.empty() ? MF_GRAYED : 0), TranslateCommand, label.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (selection.cpMin < selection.cpMax ? 0 : MF_GRAYED), CopyCommand, L"&Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, SelectAllCommand, L"Select &All\tCtrl+A");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (HoverTranslate() ? MF_CHECKED : 0) | (dictionary && Current() ? 0 : MF_GRAYED),
      HoverTranslateCommand, L"Translate on &Hover");
    SetForegroundWindow(window);
    const auto chosen = static_cast<int>(TrackPopupMenu(menu,
      TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD, point.x, point.y, 0, window, nullptr));
    DestroyMenu(menu);
    switch (chosen) {
      case TranslateCommand: ShowTranslation(found, true); break;
      case CopyCommand: SendMessageW(reader, WM_COPY, 0, 0); break;
      case SelectAllCommand: SendMessageW(reader, EM_SETSEL, 0, -1); break;
      case HoverTranslateCommand:
        if (auto* tab = Current()) {
          tab->hoverTranslate = !tab->hoverTranslate;
          Remember(*tab);
          Save();
        }
        break;
      default: break;
    }
  }

  // The tree view has no horizontal scroll (TVS_NOHSCROLL) and would cut a
  // long title off at the edge mid-letter. Titles are fitted here instead,
  // ending in an ellipsis; the full title is the item's tooltip.
  // `level` is the tree depth, which sets the indent.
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
    auto* tab = Current();
    if (tab) {
      // Parent stack by heading level. A skipped level (H1 then H3) simply
      // nests one deeper.
      std::vector<std::pair<unsigned, HTREEITEM>> parents;
      const auto shown = std::min(tab->document.headings.size(), MaxContents);
      for (size_t i = 0; i < shown; ++i) {
        const auto& heading = tab->document.headings[i];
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
      for (size_t i = 0; i < treeItems.size(); ++i) {
        if (!tab->collapsed.contains(tab->document.headings[i].slug)) TreeView_Expand(tree, treeItems[i], TVE_EXPAND);
      }
    }
    SendMessageW(tree, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(tree, nullptr, TRUE);
    rebuildingTree = false;
  }

  // Re-fits the existing labels after a sidebar resize, without rebuilding
  // the tree and losing its folding and selection.
  void UpdateTreeLabels() {
    const auto* tab = Current();
    if (!tab || treeItems.size() > tab->document.headings.size()) return;
    for (size_t i = 0; i < treeItems.size(); ++i) {
      unsigned depth = 0;
      for (auto parent = TreeView_GetParent(tree, treeItems[i]); parent; parent = TreeView_GetParent(tree, parent)) ++depth;
      auto text = FitLabel(tab->document.headings[i].title, depth);
      TVITEMW item{};
      item.mask = TVIF_TEXT;
      item.hItem = treeItems[i];
      item.pszText = text.data();
      TreeView_SetItem(tree, &item);
    }
  }

  // Scrolls `position` to just below the top of the reader, with a little
  // context above it. Done by scroll position rather than EM_SCROLLCARET, so
  // it works while the find box keeps the keyboard focus.
  void RevealPosition(long position) {
    POINT point{};
    SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), position);
    RECT text{};
    SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    scroll.y = std::max(0L, scroll.y + point.y - text.top - Px(24));
    SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    PostMessageW(window, ScrollMessage, 0, 0);
  }

  void JumpToHeading(size_t index) {
    auto* tab = Current();
    if (!tab || index >= tab->document.headings.size()) return;
    if (tab->pdf) {
      const long page = tab->document.headings[index].position;
      if (page < 0) return;
      SetFocus(pdfWindow);
      pdfView.GoToPage(static_cast<int>(page));
      jumped = {active, index, pdfView.ScrollOffset()};
      FollowScroll();
      return;
    }
    SetFocus(reader);
    const long position = tab->document.headings[index].position;
    CHARRANGE range{position, position};
    SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    RevealPosition(position);
    POINT scroll{};
    SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    jumped = {active, index, scroll.y};
  }

  // Highlights the heading of the section at the top of the reader. If that
  // heading is inside a folded branch, the visible ancestor is selected.
  // A heading chosen in the sidebar stays selected until the reader moves:
  // near the end of a document it cannot reach the top, so by position the
  // previous section would still be the one showing there.
  void FollowScroll() {
    const auto* tab = Current();
    if (!tab || tab->document.headings.empty()) return;
    POINT scroll{};
    if (tab->pdf) scroll.y = pdfView.ScrollOffset();
    else SendMessageW(reader, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    const bool stillAtJump = jumped.tab == active && jumped.scroll == scroll.y &&
      jumped.heading < tab->document.headings.size();
    size_t current = 0;
    if (stillAtJump) current = jumped.heading;
    else if (tab->pdf) {
      // The bookmark aiming nearest before or at the page in the middle of
      // the view; of several on that page, the last (usually the deepest).
      jumped = {};
      const long page = pdfView.State().page - 1;
      bool found = false;
      long best = -1;
      for (size_t i = 0; i < tab->document.headings.size(); ++i) {
        const long target = tab->document.headings[i].position;
        if (target < 0 || target > page || target < best) continue;
        best = target;
        current = i;
        found = true;
      }
      if (!found) {
        synchronizingTree = true;
        TreeView_SelectItem(tree, nullptr);
        synchronizingTree = false;
        return;
      }
    } else {
      jumped = {};
      // Measured the way RevealPosition places a heading, so a heading it has
      // just revealed counts as the one at the top.
      const int line = Px(24) + Px(4);
      for (size_t i = 0; i < tab->document.headings.size(); ++i) {
        POINT point{};
        SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&point), tab->document.headings[i].position);
        if (point.y > line) break;
        current = i;
      }
    }
    if (current >= treeItems.size()) return;
    auto item = treeItems[current];
    for (auto parent = TreeView_GetParent(tree, item); parent; parent = TreeView_GetParent(tree, parent)) {
      const UINT stateValue = TreeView_GetItemState(tree, parent, TVIS_EXPANDED);
      if (!(stateValue & TVIS_EXPANDED)) item = parent;
    }
    synchronizingTree = true;
    TreeView_SelectItem(tree, item);
    synchronizingTree = false;
  }

  // `physicalWidth` is in screen pixels; the stored width is kept at 96 dpi
  // so it means the same thing on every monitor.
  void ResizeSidebar(int physicalWidth) {
    sidebarWidth = std::clamp(MulDiv(physicalWidth, 96, static_cast<int>(dpi)), 180, 600);
    Layout();
    SetTimer(window, ReflowTimer, 200, nullptr);
  }

  // ===================== File watching and find =======================

  // Only the visible tab is checked. Hidden tabs are checked when shown.
  // A tab that has never loaded (the file was locked, say) is retried once
  // its time or size moves on from the failed attempt.
  void CheckFiles() {
    auto* tab = Current();
    if (!tab) return;
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(tab->path, error);
    if (error) return;
    const auto size = std::filesystem::file_size(tab->path, error);
    if (!error && (modified != tab->modified || size != tab->size)) {
      CaptureScroll();
      LoadCurrent(tab->loaded);
    }
  }

  // Searches from the current selection and wraps round once. `restart`
  // searches from the top, used while the user is still typing the query.
  void Find(bool backwards, bool restart = false) {
    if (PdfActive()) return;
    const auto query = WindowText(search);
    if (query.empty()) return;
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    FINDTEXTEXW find{};
    find.lpstrText = query.c_str();
    find.chrg.cpMin = restart ? 0 : (backwards ? selection.cpMin : selection.cpMax);
    find.chrg.cpMax = backwards ? 0 : -1;
    const WPARAM flags = backwards ? 0 : FR_DOWN;
    auto result = SendMessageW(reader, EM_FINDTEXTEXW, flags, reinterpret_cast<LPARAM>(&find));
    if (result < 0 && !restart) {
      find.chrg.cpMin = backwards ? GetWindowTextLengthW(reader) : 0;
      result = SendMessageW(reader, EM_FINDTEXTEXW, flags, reinterpret_cast<LPARAM>(&find));
    }
    if (result >= 0) {
      SendMessageW(reader, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&find.chrgText));
      RevealPosition(find.chrgText.cpMin);
      status = L"Found: " + query;
    } else status = L"No match: " + query;
    InvalidateRect(window, nullptr, FALSE);
  }

  // ===================== Commands =======================

  void OpenDialog() {
    std::vector<wchar_t> buffer(65536, L'\0');   // room for a large multiple selection
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"All supported (*.md;*.markdown;*.mdown;*.txt;*.pdf;*.epub)\0*.md;*.markdown;*.mdown;*.txt;*.pdf;*.epub\0"
      L"Markdown files (*.md;*.markdown;*.mdown;*.txt)\0*.md;*.markdown;*.mdown;*.txt\0"
      L"PDF documents (*.pdf)\0*.pdf\0EPUB books (*.epub)\0*.epub\0All files\0*.*\0";
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    const BOOL chosen = GetOpenFileNameW(&dialog);
    if (!chosen) return;
    const std::filesystem::path first(buffer.data());
    // One file comes back as a full path. Several come back as the folder,
    // then each name, every one null terminated, with an extra null at the end.
    const wchar_t* next = buffer.data() + first.wstring().size() + 1;
    CaptureScroll();
    if (!*next) AddPath(first);
    else {
      while (*next) {
        AddPath(first / next);
        next += wcslen(next) + 1;
      }
    }
    LoadCurrent();
    Save();
    WarnRefused();
  }

  // Where the user is reading: the selection (a click or a find result)
  // when it is on screen, otherwise the first character shown.
  long ReadingPosition() {
    RECT text{};
    SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&text));
    POINTL corner{text.left, text.top};
    const auto top = static_cast<long>(SendMessageW(reader, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&corner)));
    corner = {text.right - 1, text.bottom - 1};
    const auto bottom = static_cast<long>(SendMessageW(reader, EM_CHARFROMPOS, 0, reinterpret_cast<LPARAM>(&corner)));
    CHARRANGE selection{};
    SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    return selection.cpMin >= top && selection.cpMin <= bottom ? selection.cpMin : top;
  }

  // The visible text at reader `position`, to find the same place in
  // Notepad's formatted view: from the first letter or digit on (bullets
  // and numbers are drawn differently), to the end of the line or at most
  // 40 characters.
  static std::wstring SnippetAt(const std::wstring& text, size_t& position) {
    const auto stops = [](wchar_t c) { return c < 0x20 || c >= 0xfff0; };   // breaks, table marks, pictures
    for (size_t skipped = 0; position < text.size() && !std::iswalnum(text[position]) && skipped < 200; ++skipped) ++position;
    size_t end = position;
    while (end < text.size() && end - position < 40 && !stops(text[end])) ++end;
    while (end > position && std::iswspace(text[end - 1])) --end;
    return text.substr(std::min(position, text.size()), end - std::min(position, end));
  }

  // Opens the file in Notepad, or the default editor when there is no
  // Notepad, at the place being read. Failures are reported, not swallowed.
  void ExternalEdit() {
    const auto* tab = Current();
    if (!tab) return;
    if (editors.empty() || !IsFile(editors.front().program)) editors = FindEditors();
    winmr::SourcePlace place;
    NotepadTarget target;
    if (tab->loaded) {
      const auto& text = tab->document.text;
      // A blank line at the top is the gap before the next block; that
      // block is what the user is about to read.
      long reading = ReadingPosition();
      while (reading >= 0 && static_cast<size_t>(reading) < text.size() && std::iswspace(text[static_cast<size_t>(reading)])) ++reading;
      place = winmr::LocateSource(tab->source, winmr::SourceOffset(tab->document, tab->source, reading));
      size_t start = static_cast<size_t>(std::max(0L, reading));
      target.snippet = SnippetAt(text, start);
      target.occurrence = CountBefore(text, target.snippet, start);
      const auto& headings = tab->document.headings;
      const auto above = std::find_if(headings.rbegin(), headings.rend(),
        [&](const winmr::Heading& heading) { return heading.position <= reading; });
      if (above != headings.rend()) {
        target.heading = above->title;
        target.headingOccurrence = CountBefore(text, above->title, static_cast<size_t>(above->position));
      }
      target.name = tab->path.filename().wstring();
      target.place = place;
      target.end = winmr::LocateSource(tab->source, tab->source.size());
      RECT shown{};
      SendMessageW(reader, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&shown));
      POINTL at{};
      SendMessageW(reader, EM_POSFROMCHAR, reinterpret_cast<WPARAM>(&at), reading);
      if (shown.bottom > shown.top)
        target.height = std::clamp(static_cast<double>(at.y - shown.top) / (shown.bottom - shown.top), 0.0, 1.0);
    }
    // The editor, or the Notepad already running that the new one hands
    // the file to, may come to the front.
    AllowSetForegroundWindow(ASFW_ANY);
    DWORD failure = 0;
    const Editor* failed = nullptr;
    const auto folder = tab->path.parent_path().wstring();
    for (const auto& editor : editors) {
      const auto arguments = EditorArguments(editor.kind, tab->path, place);
      SHELLEXECUTEINFOW run{sizeof(run)};
      run.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
      run.hwnd = window;
      run.lpVerb = L"open";
      run.lpFile = editor.program.c_str();
      run.lpParameters = arguments.c_str();
      run.lpDirectory = folder.c_str();
      run.nShow = SW_SHOWNORMAL;
      if (ShellExecuteExW(&run)) {
        if (editor.kind == Editor::Kind::Notepad && tab->loaded) PlaceNotepadCaret(std::move(target));
        return;
      }
      // The first choice's error is the one worth reporting.
      if (!failed) {
        failed = &editor;
        failure = GetLastError();
      }
    }
    // No editor found, or none would start: let the user pick one.
    const auto file = tab->path.wstring();
    OPENASINFO choose{file.c_str(), nullptr, OAIF_EXEC};
    const HRESULT chosen = SHOpenWithDialog(window, &choose);
    if (SUCCEEDED(chosen) || chosen == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    const auto message = (!failed
      ? std::wstring(L"No text editor was found: Notepad is not installed and no program is set to edit .md or .txt files.")
      : L"Cannot start " + failed->program.wstring() + L"." + SystemMessage(failure)) +
      L"\n\nOpen the file in an editor of your choice:\n" + file;
    MessageBoxW(window, message.c_str(), L"Edit externally", MB_OK | MB_ICONWARNING);
  }

  // Links are checked by winmr::ResolveLink. Markdown, PDF and EPUB open in a tab.
  void OpenLink(const std::wstring& target) {
    const auto* tab = Current();
    if (!tab || target.empty()) return;
    const auto link = winmr::ResolveLink(tab->path, target);
    switch (link.kind) {
      case winmr::LinkAction::Kind::Anchor:
        if (tab->book) {
          JumpToAnchor(link.slug);
          return;
        }
        for (size_t i = 0; i < tab->document.headings.size(); ++i) {
          if (tab->document.headings[i].slug == link.slug) {
            JumpToHeading(i);
            return;
          }
        }
        return;
      case winmr::LinkAction::Kind::Web:
        ShellExecuteW(window, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
      case winmr::LinkAction::Kind::Markdown:
      case winmr::LinkAction::Kind::Pdf:
      case winmr::LinkAction::Kind::Book: {
        CaptureScroll();
        AddPath(link.path);
        // Refused at the tab limit: the fragment belongs to the other file,
        // so it must not jump within this one.
        const bool opened = refused.empty();
        LoadCurrent();
        Save();
        WarnRefused();
        if (opened && !link.fragment.empty()) OpenLink(link.fragment);
        return;
      }
      case winmr::LinkAction::Kind::Picture:
        ShellExecuteW(window, L"open", link.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
      case winmr::LinkAction::Kind::Ignore:
        return;
    }
  }

  static INT_PTR CALLBACK AboutProcedure(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
      app = reinterpret_cast<App*>(lParam);
      SetWindowLongPtrW(dialog, DWLP_USER, lParam);
      BOOL dark = app->colors->dark;
      DwmSetWindowAttribute(dialog, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
      SetDlgItemTextW(dialog, IDC_VERSION_TEXT, L"Version " WINMR_VERSION_WSTRING);
      SendDlgItemMessageW(dialog, IDC_APP_TITLE, WM_SETFONT, reinterpret_cast<WPARAM>(app->font), TRUE);
      SetWindowTheme(GetDlgItem(dialog, IDOK), app->colors->dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
      RECT owner{};
      RECT bounds{};
      GetWindowRect(app->window, &owner);
      GetWindowRect(dialog, &bounds);
      SetWindowPos(dialog, nullptr, owner.left + (owner.right - owner.left - bounds.right + bounds.left) / 2,
        owner.top + (owner.bottom - owner.top - bounds.bottom + bounds.top) / 2,
        0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      return TRUE;
    }
    if (!app) return FALSE;
    switch (message) {
      case WM_CTLCOLORDLG: return reinterpret_cast<INT_PTR>(app->dialogBrush);
      case WM_CTLCOLORSTATIC: {
        const HDC dc = reinterpret_cast<HDC>(wParam);
        SetBkColor(dc, app->colors->background);
        // The title in the H1 orange, as WinSap's About shows its name in colour.
        SetTextColor(dc, GetDlgCtrlID(reinterpret_cast<HWND>(lParam)) == IDC_APP_TITLE ? app->colors->title : app->colors->foreground);
        return reinterpret_cast<INT_PTR>(app->dialogBrush);
      }
      case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
          EndDialog(dialog, LOWORD(wParam));
          return TRUE;
        }
        break;
      case WM_CLOSE: EndDialog(dialog, IDCANCEL); return TRUE;
      default: break;
    }
    return FALSE;
  }

  void Command(int command) {
    if (!Available(command)) return;
    switch (command) {
      case OpenCommand: OpenDialog(); break;
      case FindCommand:
        findVisible = true;
        Layout();
        SetFocus(search);
        SendMessageW(search, EM_SETSEL, 0, -1);
        break;
      case HideFindCommand: findVisible = false; Layout(); SetFocus(reader); break;
      case FindNextCommand: Find(false); break;
      case FindPreviousCommand: Find(true); break;
      case EditCommand: ExternalEdit(); break;
      case PrintCommand: Print(); break;
      case HelpCommand: ShowHelpTopics(); break;
      case AboutCommand: {
        const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_ABOUTBOX),
          window, AboutProcedure, reinterpret_cast<LPARAM>(this));
        if (result == -1) throw std::runtime_error("Cannot open the About dialog.");
        break;
      }
      case ReloadCommand: CaptureScroll(); LoadCurrent(true); break;
      case TocCommand:
        tocVisible = !tocVisible;
        Layout();
        SetTimer(window, ReflowTimer, 200, nullptr);
        Save();
        break;
      case ThemeCommand: ToggleTheme(); break;
      case SmallerCommand: SetTextScale(shownScale - ScaleStep); break;
      case LargerCommand: SetTextScale(shownScale + ScaleStep); break;
      case ResetScaleCommand: ResetScale(); break;
      case CopyNameCommand:
      case CopyPathCommand:
      case RevealCommand:
      case ReloadTabCommand:
      case CloseTabCommand: TabCommand(command); break;
      case ExpandAllCommand: FoldAll(false); break;
      case CollapseAllCommand: FoldAll(true); break;
      default: break;
    }
  }

  // The menu of a right-clicked tab, at `point` in client coordinates. Its
  // command comes back through WM_COMMAND and acts on `menuTab`.
  void TabMenu(int index, POINT point) {
    if (index < 0 || index >= static_cast<int>(tabs.size())) return;
    menuTab = index;
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, CopyNameCommand, L"Copy File &Name");
    AppendMenuW(menu, MF_STRING, CopyPathCommand, L"Copy Full &Path");
    AppendMenuW(menu, MF_STRING, RevealCommand, L"Show in &Folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ReloadTabCommand, L"&Reload");
    AppendMenuW(menu, MF_STRING, CloseTabCommand, L"&Close");
    ClientToScreen(window, &point);
    // The window must be in the foreground, or the menu does not close when
    // the user clicks elsewhere.
    SetForegroundWindow(window);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
    DestroyMenu(menu);
  }

  void TabCommand(int command) {
    if (menuTab < 0 || menuTab >= static_cast<int>(tabs.size())) return;
    const auto path = tabs[menuTab].path;
    switch (command) {
      case CopyNameCommand:
      case CopyPathCommand: {
        const auto text = command == CopyNameCommand ? path.filename().wstring() : path.wstring();
        status = CopyText(text) ? L"Copied: " + text : L"Cannot copy to the clipboard.";
        InvalidateRect(window, nullptr, FALSE);
        break;
      }
      case RevealCommand: {
        // Explorer opens the folder with the file selected.
        const std::wstring arguments = L"/select,\"" + path.wstring() + L"\"";
        ShellExecuteW(window, nullptr, L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
        break;
      }
      case ReloadTabCommand:
        if (menuTab != active) SwitchTab(menuTab);
        Command(ReloadCommand);
        break;
      case CloseTabCommand: CloseTab(menuTab); break;
      default: break;
    }
  }

  bool CopyText(const std::wstring& text) {
    if (!OpenClipboard(window)) return false;
    bool copied = false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
      if (void* target = GlobalLock(memory)) {
        memcpy(target, text.c_str(), bytes);
        GlobalUnlock(memory);
        copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
      }
      if (!copied) GlobalFree(memory);
    }
    CloseClipboard();
    return copied;
  }

  // The Help Topics window, in the current theme's colours.
  void ShowHelpTopics() const {
    static const wchar_t* const Markup =
      L"# WinMR Help\n"
      L"WinMR is a fast, read-only reader for Markdown, PDF and EPUB files. Open them with **Open** or Ctrl+O, "
      L"drop them onto the window, or start WinMR with file names.\n"
      L"## Reading\n"
      L"- Up to 20 files open in tabs, in at most two rows of ten. Drag a tab to move it; the \u00d7 or a middle-click "
      L"closes it. Point at a tab to see its full path.\n"
      L"- **Contents** shows the headings as a tree. Click one to go there; the current section follows as you "
      L"read. Drag the divider to resize the sidebar.\n"
      L"- Links to #headings scroll within the file, links to other .md files open in a new tab, and web and "
      L"mail links open in your browser or mail program.\n"
      L"- Local pictures are shown in the text; click one to open it.\n"
      L"- A file that changes on disk reloads by itself and keeps your place.\n"
      L"- A .txt file without headings gets them from its chapter lines (第一章, 第十回, 序言, Chapter 3, Epilogue, "
      L"...), and its first line becomes the title, so the contents list its chapters.\n"
      L"## PDF documents\n"
      L"- PDF files open in tabs like Markdown files: all pages one under another, fitted to the window width. "
      L"Scroll with the wheel, the scroll bars or the arrow, Page Up/Down, Space, Home and End keys.\n"
      L"- The text size control, Ctrl+Plus/Minus and Ctrl+wheel zoom the pages from 20% to 400%; Ctrl+0 or a click "
      L"on the percentage fits the width again.\n"
      L"- The status line shows the page and the zoom. PDFs are shown by the PDF support built into Windows.\n"
      L"- The bookmarks of a PDF are shown in the contents sidebar, folded to the top level when first opened; "
      L"choose one to go to its page. Right-click the contents for Expand All and Collapse All. "
      L"Find, Edit externally and Print are for Markdown and are muted while a PDF is shown, "
      L"as is Contents for a PDF without bookmarks. "
      L"Password-protected PDFs are not supported yet.\n"
      L"## EPUB books\n"
      L"- EPUB 2 and EPUB 3 books open in tabs and read like Markdown: Find, text size, themes and Print all work. "
      L"Each chapter follows the one before, divided by a line.\n"
      L"- The book's own table of contents is shown in the contents sidebar, folded to the top level when first "
      L"opened; a book that lists only its parts there is filled in from its own contents pages, and those chapter "
      L"titles are shown as headings. Links within the book move to their place, and the book's pictures are shown "
      L"in the text.\n"
      L"- Of the publisher's styles only fonts installed on this PC are used, such as quotes in KaiTi; the body "
      L"font, sizes and colours stay the reader's. Fixed-layout pages are not applied, and Edit externally is muted. "
      L"Books protected by DRM cannot be shown.\n"
      L"## Translation\n"
      L"- Chinese and English words in Markdown, text and EPUB files can be looked up in the CC-CEDICT "
      L"dictionary that comes with WinMR.\n"
      L"- English: rest the mouse on a word for a moment to see its Chinese. Plain word forms are found too "
      L"(eating, books, tried).\n"
      L"- Chinese: select a word or phrase, then rest the mouse on the selection to see its pinyin and meanings. "
      L"Chinese has no spaces between words, so WinMR does not guess the word under the mouse by itself.\n"
      L"- Right-click the text for **Translate** (the selection, or the word under the mouse, Chinese included), "
      L"**Copy**, **Select All** and **Translate on Hover**, which turns the hover translation on or off.\n"
      L"- The translation closes when the mouse leaves the word, or with a click, a key or Esc.\n"
      L"## Toolbar\n"
      L"Open\tOpen one or more Markdown, PDF or EPUB files\n"
      L"Find\tShow the find bar\n"
      L"Edit externally\tOpen the file in Notepad at the line you are reading (or in your .md editor)\n"
      L"Reload\tRead the file again\n"
      L"Print\tPrint in Ayu Light; choose Microsoft Print to PDF for a PDF\n"
      L"Contents\tShow or hide the contents sidebar\n"
      L"Ayu Dark / Light\tSwitch the theme\n"
      L"Help, About\tThis page, and the version\n"
      L"Buttons light up under the mouse. Edit externally, Reload and Print are muted while no file is open.\n"
      L"## Tab menu\n"
      L"Right-click a tab for **Copy File Name**, **Copy Full Path**, **Show in Folder**, **Reload** and **Close**.\n"
      L"## Text size\n"
      L"One size, 50% to 250%, applies to the whole document and the contents. Drag the slider at the right of the "
      L"status line, click its small or large A, or use the keys below. Click the percentage for 100%.\n"
      L"## Shortcut keys\n"
      L"### Files and tabs\n"
      L"Ctrl+O\tOpen files\n"
      L"Ctrl+W\tClose the tab\n"
      L"Ctrl+Tab / Ctrl+Shift+Tab\tNext or previous tab\n"
      L"Ctrl+1 \u2026 Ctrl+9\tGo to tab 1 \u2026 9\n"
      L"Ctrl+R or F5\tReload\n"
      L"Ctrl+E\tEdit externally\n"
      L"Ctrl+P\tPrint\n"
      L"### Reading\n"
      L"Ctrl+F\tFind\n"
      L"F3 / Shift+F3\tFind next or previous\n"
      L"Esc\tClose the find bar or the translation\n"
      L"Ctrl+B\tShow or hide the contents\n"
      L"F6\tMove between the contents and the document\n"
      L"Ctrl+T\tSwitch between Ayu Dark and Ayu Light\n"
      L"### Text size\n"
      L"Ctrl+Plus / Ctrl+Minus\tLarger or smaller text\n"
      L"Ctrl+wheel\tLarger or smaller text\n"
      L"Ctrl+0\tNormal size\n"
      L"### Help\n"
      L"F1\tThis page\n"
      L"## Settings\n"
      L"Open tabs, reading positions, the window, the sidebar, the theme and the text size are kept in "
      L"%USERPROFILE%\\.winmr\\settings.ini. Each document, even after its tab is closed, remembers where you "
      L"were reading, its contents folding and its own Translate on Hover (off at first), for the 200 most "
      L"recently used documents.\n";
    const wavedsp::HelpTheme theme{colors->background, colors->foreground, colors->title, colors->accent,
      colors->muted, colors->surface, colors->dark};
    wavedsp::ShowHelp(window, L"WinMR Help Topics", Markup, theme, MAKEINTRESOURCEW(IDI_WINMR));
  }

  // Called from the message loop before dispatch, so the shortcuts work
  // whichever child window has the focus. Returns true when the key was used.
  bool Key(MSG& message) {
    if (message.message != WM_KEYDOWN) return false;
    // The help window keeps its own keys.
    if (GetAncestor(message.hwnd, GA_ROOT) != window) return false;
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const auto key = message.wParam;
    if (control) {
      if (key == 'O') Command(OpenCommand);
      else if (key == 'F') Command(FindCommand);
      else if (key == 'E') Command(EditCommand);
      else if (key == 'P') Command(PrintCommand);
      else if (key == 'R') Command(ReloadCommand);
      else if (key == 'B') Command(TocCommand);
      else if (key == 'T') Command(ThemeCommand);
      else if (key == 'W') CloseTab(active);
      else if (key == VK_TAB && !tabs.empty()) SwitchTab((active + (shift ? -1 : 1) + static_cast<int>(tabs.size())) % static_cast<int>(tabs.size()));
      else if (key >= '1' && key <= '9') SwitchTab(static_cast<int>(key - '1'));
      else if (key == VK_OEM_PLUS || key == VK_ADD) SetTextScale(shownScale + ScaleStep);
      else if (key == VK_OEM_MINUS || key == VK_SUBTRACT) SetTextScale(shownScale - ScaleStep);
      else if (key == '0' || key == VK_NUMPAD0) ResetScale();
      else return false;
      return true;
    }
    if (key == VK_F3) { Find(shift); return true; }
    if (key == VK_F1) { Command(HelpCommand); return true; }
    if (key == VK_F5) { Command(ReloadCommand); return true; }
    if (popup.Visible() && key == VK_ESCAPE) { HidePopup(); return true; }
    if (FindShown() && key == VK_ESCAPE) { Command(HideFindCommand); return true; }
    if (message.hwnd == search && key == VK_RETURN) { Find(shift); return true; }
    if (key == VK_F6) {
      const HWND document = PdfActive() ? pdfWindow : reader;
      SetFocus(TocShown() && GetFocus() != tree ? tree : document);
      return true;
    }
    return false;
  }

  // ===================== Painting =======================

  void Text(HDC dc, const std::wstring& text, RECT rect, COLORREF color, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) const {
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rect, flags | DT_NOPREFIX);
  }

  // One tooltip tool per tab, its id the tab index plus one, kept in step
  // with the painted rectangles. The text is fetched on demand through
  // TTN_GETDISPINFO, so a tab that moves never shows a stale name.
  void UpdateTips(const std::vector<RECT>& rects) {
    for (size_t i = 0; i < rects.size(); ++i) {
      TTTOOLINFOW tool{};
      tool.cbSize = sizeof(tool);
      tool.hwnd = window;
      tool.uId = i + 1;
      tool.rect = rects[i];
      if (i < tipCount) SendMessageW(tips, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
      else {
        tool.uFlags = TTF_SUBCLASS;
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tips, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
      }
    }
    for (size_t i = rects.size(); i < tipCount; ++i) {
      TTTOOLINFOW tool{};
      tool.cbSize = sizeof(tool);
      tool.hwnd = window;
      tool.uId = i + 1;
      SendMessageW(tips, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
    tipCount = rects.size();
  }

  // The text size control at the right of the status line: a small "A"
  // (smaller), the slider, a large "A" (larger) and the percentage, which
  // resets to 100 %. Widths are 96 dpi pixels.
  void PaintScaleControl(HDC dc, int top, const RECT& client) {
    const int bottom = static_cast<int>(client.bottom);
    const int middle = (top + bottom) / 2;
    int right = static_cast<int>(client.right) - Px(12);
    const RECT percent{right - Px(42), top, right, bottom};
    right = percent.left - Px(6);
    const RECT larger{right - Px(20), top, right, bottom};
    right = larger.left - Px(8);
    const RECT track{right - Px(120), top, right, bottom};
    right = track.left - Px(8);
    const RECT smaller{right - Px(16), top, right, bottom};
    scaleTrack = track;
    scaleArea = {smaller.left, top, percent.right, bottom};

    const int width = track.right - track.left;
    const int low = ScaleMinimum(), high = ScaleMaximum();
    const auto at = [&](int scale) {
      return static_cast<int>(track.left) + MulDiv(std::clamp(scale, low, high) - low, width, high - low);
    };
    const int thumb = at(shownScale);
    // A PDF at fit width shows its zoom muted, like text at 100 %.
    const bool usual = PdfActive() ? pdfView.Zoom() == 0 : shownScale == 100;
    Fill(dc, {track.left, middle - Px(1), track.right, middle + Px(1)}, colors->surface);
    Fill(dc, {track.left, middle - Px(1), thumb, middle + Px(1)}, colors->accent);
    const int normal = at(100);
    Fill(dc, {normal, middle + Px(4), normal + std::max(1, Px(1)), middle + Px(8)}, colors->muted);
    Fill(dc, {thumb - Px(3), middle - Px(7), thumb + Px(3), middle + Px(7)},
      draggingScale ? colors->accent : colors->foreground);

    Text(dc, L"A", smaller, Hot(SmallerCommand) ? colors->accent : colors->muted, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    const auto previous = SelectObject(dc, largeLetterFont);
    Text(dc, L"A", larger, Hot(LargerCommand) ? colors->accent : colors->muted, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, previous);
    Text(dc, std::to_wstring(shownScale) + L"%", percent,
      Hot(ResetScaleCommand) ? colors->accent : usual ? colors->muted : colors->foreground,
      DT_RIGHT | DT_SINGLELINE | DT_VCENTER);

    hits.push_back({smaller, SmallerCommand});
    hits.push_back({larger, LargerCommand});
    hits.push_back({percent, ResetScaleCommand});
    // The thumb is narrow; the track takes presses a little beyond its ends.
    hits.push_back({{track.left - Px(6), top, track.right + Px(6), bottom}, ScaleTrackCommand});

    TTTOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.hwnd = window;
    tool.uId = TextScaleTip;
    tool.rect = scaleArea;
    SendMessageW(tips, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
  }

  // Commands that need an open file; without one they are drawn muted and
  // never highlighted. Find, editing and printing work on Markdown only, so
  // they are muted while a PDF is shown; so is Contents for a PDF without
  // bookmarks. A book has no Markdown file to edit.
  bool Available(int command) const {
    if (command == EditCommand && active >= 0 && active < static_cast<int>(tabs.size()) && tabs[active].epub)
      return false;
    if (PdfActive() && (command == FindCommand || command == HideFindCommand || command == FindNextCommand ||
      command == FindPreviousCommand || command == EditCommand || command == PrintCommand ||
      (command == TocCommand && !PdfHasContents())))
      return false;
    return active >= 0 || (command != EditCommand && command != ReloadCommand && command != PrintCommand);
  }

  // Tracks the painted control under the mouse and repaints when it changes.
  void Hover(POINT point) {
    int command = 0;
    int tab = -1;
    const auto hit = std::find_if(hits.begin(), hits.end(), [&](const Hit& candidate) { return PtInRect(&candidate.rect, point); });
    if (hit != hits.end() && (hit->command < 0 || Available(hit->command))) {
      command = hit->command;
      tab = hit->tab;
    }
    if (!trackingMouse) {
      TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
      trackingMouse = TrackMouseEvent(&track) != FALSE;
    }
    if (command == hotCommand && tab == hotTab) return;
    hotCommand = command;
    hotTab = tab;
    InvalidateRect(window, nullptr, FALSE);
  }

  bool Hot(int command) const { return hotCommand == command && command != 0; }

  // Paints the tab strip, toolbar, find bar labels, sidebar heading and status
  // line into a back buffer and copies it out in one go, so nothing flickers.
  // The child windows paint themselves.
  void Paint() {
    PAINTSTRUCT paint{};
    const HDC target = BeginPaint(window, &paint);
    const auto client = Client();
    const HDC dc = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target, std::max(1L, client.right), std::max(1L, client.bottom));
    const auto oldBitmap = SelectObject(dc, bitmap);
    const auto oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    const int strip = StripHeight();
    Fill(dc, client, colors->background);
    Fill(dc, {0, 0, client.right, strip}, colors->sidebar);
    hits.clear();
    // Ten tabs a row, all the same width, shrinking to fit the window, so
    // every open file always has a tab on screen. The full path is in the
    // tooltip when the name is cut short.
    const int count = static_cast<int>(tabs.size());
    const int width = TabWidth();
    const int close = std::min(Px(27), width / 3);
    std::vector<RECT> tipRects;
    for (int i = 0; i < count; ++i) {
      const int x = Px(8) + (i % static_cast<int>(TabsPerRow)) * (width + Px(2));
      const int y = (i / static_cast<int>(TabsPerRow)) * Px(TabRowHeight);
      const RECT rect{x, y + Px(3), x + width, y + Px(TabRowHeight)};
      const bool hotTabHere = hotTab == i;
      Fill(dc, rect, i == active ? colors->surface : hotTabHere ? Mix(colors->sidebar, colors->surface, 70) : colors->sidebar);
      Text(dc, tabs[i].path.filename().wstring(), {x + Px(10), y + Px(3), x + width - close, y + Px(37)},
        i == active || hotTabHere ? colors->foreground : colors->muted);
      if (i == active) Fill(dc, {x, y + Px(36), x + width, y + Px(TabRowHeight)}, colors->accent);
      const RECT closeRect{x + width - close, y + Px(3), x + width - Px(2), y + Px(37)};
      if (hotTabHere && hotCommand == -2) Fill(dc, closeRect, Mix(colors->surface, colors->accent, 25));
      Text(dc, L"\u00d7", closeRect, hotTabHere && hotCommand == -2 ? colors->foreground : colors->muted,
        DT_CENTER | DT_SINGLELINE | DT_VCENTER);
      hits.push_back({{x + width - close, y + Px(3), x + width, y + Px(TabRowHeight)}, -2, i});
      hits.push_back({rect, -1, i});
      tipRects.push_back(rect);
    }
    UpdateTips(tipRects);
    if (tabs.empty()) Text(dc, L"WinMR", {Px(14), 0, Px(180), strip}, colors->foreground);
    int x = Px(10);
    for (const auto& button : Buttons) {
      const auto command = button.command;
      const wchar_t* label = command == OpenCommand ? L"Open" : command == FindCommand ? L"Find" :
        command == EditCommand ? L"Edit externally" : command == ReloadCommand ? L"Reload" :
        command == PrintCommand ? L"Print" :
        command == TocCommand ? L"Contents" : command == ThemeCommand ? colors->name :
        command == HelpCommand ? L"Help" : L"About";
      const int buttonWidth = Px(button.width);
      RECT rect{x, strip + Px(5), x + buttonWidth, strip + Px(35)};
      // The mouse lights a button up and underlines it in the accent colour;
      // a button that needs an open file is muted while none is open.
      const bool available = Available(command);
      const bool hot = available && Hot(command);
      Fill(dc, rect, hot ? Mix(colors->surface, colors->accent, colors->dark ? 22 : 18) : colors->surface);
      if (hot) Fill(dc, {rect.left, rect.bottom - Px(2), rect.right, rect.bottom}, colors->accent);
      Text(dc, label, rect, !available ? colors->muted : command == TocCommand && TocShown() ? colors->accent : colors->foreground,
        DT_CENTER | DT_SINGLELINE | DT_VCENTER);
      hits.push_back({rect, command});
      x += buttonWidth + Px(7);
    }
    if (FindShown()) {
      const int right = static_cast<int>(client.right);
      Text(dc, L"Previous", {right - Px(215), strip + Px(42), right - Px(130), strip + Px(74)},
        Hot(FindPreviousCommand) ? colors->accent : colors->foreground);
      Text(dc, L"Next", {right - Px(125), strip + Px(42), right - Px(65), strip + Px(74)},
        Hot(FindNextCommand) ? colors->accent : colors->foreground);
      Text(dc, L"Close", {right - Px(60), strip + Px(42), right - Px(8), strip + Px(74)},
        Hot(HideFindCommand) ? colors->accent : colors->muted);
      hits.push_back({{right - Px(220), strip + Px(42), right - Px(130), strip + Px(76)}, FindPreviousCommand});
      hits.push_back({{right - Px(130), strip + Px(42), right - Px(65), strip + Px(76)}, FindNextCommand});
      hits.push_back({{right - Px(65), strip + Px(42), right - Px(5), strip + Px(76)}, HideFindCommand});
    }
    const int top = strip + Px(40 + (FindShown() ? 36 : 0));
    const int bottom = static_cast<int>(client.bottom) - Px(25);
    if (TocShown()) {
      Fill(dc, {0, top, actualSidebar, bottom}, colors->sidebar);
      SelectObject(dc, smallFont);
      Text(dc, L"CONTENTS", {Px(14), top, actualSidebar - Px(14), top + Px(32)}, colors->muted);
    }
    SelectObject(dc, smallFont);
    Fill(dc, {0, bottom, client.right, client.bottom}, colors->sidebar);
    PaintScaleControl(dc, bottom, client);
    Text(dc, status, {Px(12), bottom, scaleArea.left - Px(16), client.bottom}, colors->muted);
    BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &paint);
  }

  // ===================== Notifications =======================

  void Notify(NMHDR* header) {
    if (header->hwndFrom == tips && header->code == TTN_GETDISPINFOW) {
      auto* info = reinterpret_cast<NMTTDISPINFOW*>(header);
      const auto index = static_cast<size_t>(header->idFrom) - 1;
      if (header->idFrom == TextScaleTip) {
        tipText = PdfActive()
          ? L"Zoom of the PDF pages\nCtrl+Plus / Ctrl+Minus or Ctrl+wheel; click the percentage to fit the width"
          : L"Text size of the document and contents\n"
            L"Ctrl+Plus / Ctrl+Minus or Ctrl+wheel; click the percentage for 100%";
        // Lets the tooltip break the text at the \n.
        SendMessageW(tips, TTM_SETMAXTIPWIDTH, 0, Px(420));
      } else tipText = index < tabs.size() ? tabs[index].path.wstring() : std::wstring{};
      info->lpszText = tipText.data();
      info->hinst = nullptr;
      return;
    }
    if (header->hwndFrom == tree && !rebuildingTree) {
      if ((header->code == TVN_SELCHANGEDW || header->code == TVN_SELCHANGEDA) && !synchronizingTree) {
        const auto* change = reinterpret_cast<NMTREEVIEWW*>(header);
        JumpToHeading(static_cast<size_t>(change->itemNew.lParam));
      } else if (header->code == TVN_ITEMEXPANDEDW || header->code == TVN_ITEMEXPANDEDA) {
        const auto* change = reinterpret_cast<NMTREEVIEWW*>(header);
        auto* tab = Current();
        const auto index = static_cast<size_t>(change->itemNew.lParam);
        if (tab && index < tab->document.headings.size()) {
          const auto& slug = tab->document.headings[index].slug;
          if (change->action == TVE_COLLAPSE) tab->collapsed.insert(slug);
          else tab->collapsed.erase(slug);
        }
      } else if (header->code == TVN_GETINFOTIPW) {
        auto* tip = reinterpret_cast<NMTVGETINFOTIPW*>(header);
        const auto* tab = Current();
        const auto index = static_cast<size_t>(tip->lParam);
        if (tab && index < tab->document.headings.size()) {
          wcsncpy_s(tip->pszText, tip->cchTextMax, tab->document.headings[index].title.c_str(), _TRUNCATE);
        }
      }
    } else if (header->hwndFrom == reader && header->code == EN_LINK) {
      const auto* link = reinterpret_cast<ENLINK*>(header);
      if (link->msg != WM_LBUTTONUP) return;
      const auto* tab = Current();
      if (!tab) return;
      for (const auto& item : tab->document.links) {
        if (link->chrg.cpMin >= item.start && link->chrg.cpMin < item.end) {
          // Copied first: opening a link can add a tab, which moves `tabs`
          // and would leave `item` dangling.
          const auto target = item.target;
          OpenLink(target);
          break;
        }
      }
    }
  }

  // ===================== Smoke test =======================

  // WinMR.exe --smoke-test --report result.txt <file.md>
  // Checks heading positions, tab de-duplication, sidebar resizing, contents
  // navigation and search against a real document, writes PASS or FAIL with
  // the start-up time, and closes.
  void Smoke() {
    KillTimer(window, SmokeTimer);
    std::ostringstream report;
    try {
      auto* tab = Current();
      if (tab && tab->pdf) {
        // The pages load and render on the worker thread: look again later.
        if (!SmokePdf(*tab, report)) {
          SetTimer(window, SmokeTimer, 250, nullptr);
          return;
        }
      } else SmokeMarkdown(tab, report);
    } catch (const std::exception& error) {
      report << "FAIL\n" << error.what() << "\n";
      smokeResult = 1;
    }
    if (!options.report.empty()) {
      std::ofstream output(options.report, std::ios::binary);
      output << report.str();
    }
    if (!options.report.empty()) PostMessageW(window, WM_CLOSE, 0, 0);
  }

  void SmokeMarkdown(Tab* tab, std::ostringstream& report) {
    if (!tab) throw std::runtime_error("No document loaded.");
    if (!tab->loaded) throw std::runtime_error(winmr::ToUtf8(status));
    const auto text = RichText(reader);
    // A book's contents entries need not repeat the text they lead to
    // ("Part Two" over a "Chapter Two" heading); they are counted instead.
    size_t matched = 0, first = 0;
    for (size_t i = 0; i < tab->document.headings.size(); ++i) {
      const auto& heading = tab->document.headings[i];
      const auto at = static_cast<size_t>(heading.position);
      if (text.substr(at, heading.title.size()) == heading.title) {
        if (!matched++) first = i;
      } else if (!tab->book) throw std::runtime_error("Incorrect heading navigation position.");
    }
    const auto initialCount = tabs.size();
    const auto path = tab->path;
    OpenPath(path);
    if (tabs.size() != initialCount) throw std::runtime_error("Duplicate file tab.");
    const int oldWidth = sidebarWidth;
    ResizeSidebar(Px(380));
    if (sidebarWidth != 380) throw std::runtime_error("Sidebar resizing failed.");
    ResizeSidebar(Px(oldWidth));
    if (!tab->document.headings.empty()) {
      JumpToHeading(tab->document.headings.size() - 1);
      CHARRANGE range{};
      SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&range));
      if (range.cpMin != tab->document.headings.back().position) throw std::runtime_error("TOC jump failed.");
      if (matched) {
        SetWindowTextW(search, tab->document.headings[first].title.c_str());
        Find(false, true);
        SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&range));
        if (range.cpMin != tab->document.headings[first].position) throw std::runtime_error("Search failed.");
      }
    }
    std::ostringstream book;
    if (tab->book) {
      if (Available(EditCommand)) throw std::runtime_error("Edit externally is not muted for a book.");
      const auto shown = std::count(text.begin(), text.end(), L'\xfffc');
      book << "book_title=" << winmr::ToUtf8(tab->book->title) << "\nbook_contents=" << tab->book->contents.size()
        << "\nbook_contents_matched=" << matched << "\nbook_pictures=" << tab->book->pictures.size()
        << "\nbook_pictures_shown=" << shown << "\n";
      // Follow links within the book and report where the first one that
      // moves lands. A link may rightly lead to the place it sits (a book's
      // own contents page pointing at its file), so only fail when none move.
      bool tried = false, moved = false;
      for (const auto& link : tab->document.links) {
        const std::wstring prefix = L"#" + std::wstring(winmr::epub::LinkPrefix);
        if (!link.target.starts_with(prefix) || link.start < 0) continue;
        const auto index = std::stoul(link.target.substr(prefix.size()));
        if (index >= tab->book->anchors.size() || tab->book->anchors[index] == std::string::npos) continue;
        OpenLink(link.target);
        CHARRANGE range{};
        SendMessageW(reader, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&range));
        tried = true;
        if (range.cpMin == link.start) continue;
        moved = true;
        auto landed = text.substr(static_cast<size_t>(range.cpMin), 40);
        if (const auto end = landed.find_first_of(L"\r\n"); end != std::wstring::npos) landed.resize(end);
        book << "book_link=" << winmr::ToUtf8(link.label) << "\nbook_link_target=" << winmr::ToUtf8(landed) << "\n";
        break;
      }
      if (tried && !moved) throw std::runtime_error("No link within the book moved.");
    }
    report << "PASS\nheadings=" << tab->document.headings.size()
      << "\ncharacters=" << text.size() << "\nstartup_ms=" << startupMs
      << "\nsidebar_resize=pass\ntoc_navigation=pass\nsearch=pass\nduplicate_tabs=pass\n" << book.str()
      << SmokeTranslation(text);
    POINT top{};
    SendMessageW(reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&top));
  }

  // With the dictionary next to WinMR.exe: the first English word that has
  // a translation shows it on hover; a Chinese character does not until it
  // is selected. `text` is the reader's text.
  std::string SmokeTranslation(const std::wstring& text) {
    if (!std::filesystem::exists(DictionaryPath())) return "translation=skipped\n";
    WaitDictionary();
    if (!dictionary) throw std::runtime_error("The dictionary did not load.");
    std::ostringstream result;
    result << "dictionary_entries=" << dictionary->Size() << "\n";
    const auto hovered = [&](LONG index) {
      HidePopup();
      ShowTranslation(TranslateIndex(index, true), false);
      return popup.Visible();
    };
    SendMessageW(reader, EM_SETSEL, 0, 0);
    bool english = false;
    for (size_t i = 0; i < text.size() && !english; ++i) {
      if (!iswalpha(text[i]) || text[i] > 0x7f || (i > 0 && iswalpha(text[i - 1]))) continue;
      const auto found = TranslateIndex(static_cast<LONG>(i), true);
      if (found.translation.words.empty()) continue;
      if (!hovered(static_cast<LONG>(i))) throw std::runtime_error("Hovering an English word showed no translation.");
      result << "translation_english=" << winmr::ToUtf8(found.translation.query) << " "
        << winmr::ToUtf8(found.translation.words.front().headword) << "\n";
      english = true;
    }
    const auto han = std::find_if(text.begin(), text.end(), [](wchar_t c) { return winmr::dictionary::IsHan(c); });
    if (han != text.end()) {
      const auto at = static_cast<LONG>(han - text.begin());
      if (hovered(at)) throw std::runtime_error("Hovering unselected Chinese showed a translation.");
      if (TranslateIndex(at, false).translation.words.empty())
        throw std::runtime_error("Translate on the menu found nothing for Chinese.");
      LONG end = at;
      while (end < static_cast<LONG>(text.size()) && end - at < 4 && winmr::dictionary::IsHan(text[static_cast<size_t>(end)])) ++end;
      SendMessageW(reader, EM_SETSEL, at, end);
      if (!hovered(at)) throw std::runtime_error("Hovering selected Chinese showed no translation.");
      result << "translation_chinese=" << winmr::ToUtf8(text.substr(static_cast<size_t>(at), static_cast<size_t>(end - at))) << "\n";
      SendMessageW(reader, EM_SETSEL, 0, 0);
    }
    HidePopup();
    result << "translation=pass\n";
    return result.str();
  }

  // A PDF tab: waits (returning false) until the pages in view are drawn,
  // then checks zoom, fit width, the Markdown-only UI, the bookmarks in the
  // contents sidebar (if the PDF has any) and tab de-duplication. A PDF that
  // cannot be opened fails with its message.
  bool SmokePdf(Tab& tab, std::ostringstream& report) {
    const auto& pdf = pdfView.State();
    if (pdf.phase == winmr::PdfState::Phase::Failed) throw std::runtime_error(winmr::ToUtf8(pdf.message));
    if (pdf.phase != winmr::PdfState::Phase::Ready || !pdf.rendered) {
      if (++smokeWaits > 120) throw std::runtime_error("The PDF did not render within 30 seconds.");
      return false;
    }
    if (pdf.pages < 1 || pdf.page < 1 || pdf.page > pdf.pages) throw std::runtime_error("Wrong PDF page count or page.");
    if (!pdf.fitWidth && tab.pdfZoom == 0) throw std::runtime_error("PDF did not open at fit width.");
    const size_t bookmarks = tab.document.headings.size();
    if (pdf.document != tab.pdfDocument || bookmarks != pdfView.Outline().size())
      throw std::runtime_error("The PDF bookmarks were not loaded.");
    if (IsWindowVisible(reader) || !IsWindowVisible(pdfWindow) || IsWindowVisible(tree) != (tocVisible && bookmarks > 0))
      throw std::runtime_error("The Markdown reader is shown with a PDF, or the contents do not match its bookmarks.");
    if (Available(FindCommand) || Available(PrintCommand) || Available(TocCommand) != (bookmarks > 0))
      throw std::runtime_error("Markdown-only commands are available with a PDF.");
    if (bookmarks > 0) {
      // Folded to the top level when first shown; Expand / Collapse All.
      const auto parents = ParentSlugs(tab.document.headings);
      size_t parent = bookmarks;
      for (size_t i = 0; i < std::min(bookmarks, treeItems.size()) && parent == bookmarks; ++i)
        if (parents.contains(tab.document.headings[i].slug)) parent = i;
      if (parent < bookmarks) {
        const auto expanded = [&] { return (TreeView_GetItemState(tree, treeItems[parent], TVIS_EXPANDED) & TVIS_EXPANDED) != 0; };
        if (!tab.folded || expanded()) throw std::runtime_error("The PDF bookmarks did not start folded to the top level.");
        Command(ExpandAllCommand);
        if (!expanded() || !tab.collapsed.empty()) throw std::runtime_error("Expand All did not open the bookmarks.");
        Command(CollapseAllCommand);
        if (expanded() || tab.collapsed != parents) throw std::runtime_error("Collapse All did not fold the bookmarks.");
        Command(ExpandAllCommand);   // a folded bookmark would select its visible parent
      }
      // The last bookmark aiming at a later page than the first.
      size_t last = 0;
      for (size_t i = 0; i < bookmarks; ++i)
        if (tab.document.headings[i].position > tab.document.headings[last].position) last = i;
      const int before = pdfView.ScrollOffset();
      JumpToHeading(last);
      if (pdfView.ScrollOffset() <= before || last >= treeItems.size() || TreeView_GetSelection(tree) != treeItems[last])
        throw std::runtime_error("Choosing a PDF bookmark did not go to its page.");
      JumpToHeading(0);
      if (TreeView_GetSelection(tree) != treeItems[0]) throw std::runtime_error("The first PDF bookmark is not selected.");
    }
    const int fit = pdf.zoom;
    const auto pages = pdf.pages;
    Command(LargerCommand);
    if (pdfView.State().fitWidth || pdfView.State().zoom != SnapZoom(fit + ScaleStep) || shownScale != pdfView.State().zoom)
      throw std::runtime_error("PDF zoom failed.");
    Command(ResetScaleCommand);
    if (!pdfView.State().fitWidth || pdfView.State().zoom != fit) throw std::runtime_error("PDF fit width failed.");
    const auto initialCount = tabs.size();
    OpenPath(tab.path);
    if (tabs.size() != initialCount) throw std::runtime_error("Duplicate file tab.");
    report << "PASS\npdf_pages=" << pages << "\npdf_bookmarks=" << bookmarks << "\npdf_fit_zoom=" << fit << "\nstartup_ms=" << startupMs
      << "\npdf_zoom=pass\npdf_fit_width=pass\nmarkdown_ui_hidden=pass\nduplicate_tabs=pass\n";
    return true;
  }

  // ===================== Subclass procedures =======================

  // Scrolling comes from the wheel, the scroll bar and the keyboard. The
  // sidebar is synced after any of them; posting lets RichEdit finish first.
  static LRESULT CALLBACK ReaderProcedure(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR, DWORD_PTR data) {
    auto& app = *reinterpret_cast<App*>(data);
    // Ctrl+wheel would otherwise zoom RichEdit alone, leaving the sidebar
    // and the text size control behind.
    if (message == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL)) {
      app.WheelScale(GET_WHEEL_DELTA_WPARAM(wParam));
      return 0;
    }
    switch (message) {
      case WM_MOUSEMOVE: app.ReaderMouseMove(wParam, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}); break;
      case WM_CONTEXTMENU: app.ReaderMenu({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}); return 0;
      case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
      case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_VSCROLL: case WM_HSCROLL: case WM_KEYDOWN:
        if (app.popup.Visible() || message != WM_KEYDOWN) app.HidePopup();
        break;
      default: break;
    }
    const auto result = DefSubclassProc(control, message, wParam, lParam);
    if (message == WM_MOUSEWHEEL || message == WM_VSCROLL || message == WM_KEYUP) {
      PostMessageW(app.window, ScrollMessage, 0, 0);
    }
    return result;
  }

  // The divider between the sidebar and the reader. It lights up only while
  // dragged or focused, and can be moved with the arrow keys, Home and End.
  static LRESULT CALLBACK SplitterProcedure(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
    UINT_PTR, DWORD_PTR data) {
    auto& app = *reinterpret_cast<App*>(data);
    switch (message) {
      case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_SIZEWE)); return TRUE;
      case WM_LBUTTONDOWN:
        app.dragging = true;
        SetCapture(control);
        InvalidateRect(control, nullptr, FALSE);
        return 0;
      case WM_MOUSEMOVE:
        if (app.dragging) {
          POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          MapWindowPoints(control, app.window, &point, 1);
          app.ResizeSidebar(point.x);
        }
        return 0;
      case WM_LBUTTONUP:
        app.dragging = false;
        ReleaseCapture();
        InvalidateRect(control, nullptr, FALSE);
        app.Save();
        return 0;
      // Capture can be taken away (Alt+Tab, a dialog) without a button-up.
      case WM_CAPTURECHANGED:
        app.dragging = false;
        InvalidateRect(control, nullptr, FALSE);
        return 0;
      case WM_SETFOCUS:
      case WM_KILLFOCUS:
        InvalidateRect(control, nullptr, FALSE);
        break;
      case WM_GETDLGCODE: return DLGC_WANTARROWS;
      case WM_KEYDOWN:
        if (wParam == VK_LEFT) app.ResizeSidebar(app.Px(app.sidebarWidth - 10));
        else if (wParam == VK_RIGHT) app.ResizeSidebar(app.Px(app.sidebarWidth + 10));
        else if (wParam == VK_HOME) app.ResizeSidebar(app.Px(180));
        else if (wParam == VK_END) app.ResizeSidebar(app.Px(600));
        else break;
        app.Save();
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(control, &paint);
        RECT rect{};
        GetClientRect(control, &rect);
        Fill(dc, rect, app.dragging || GetFocus() == control ? app.colors->accent : app.colors->surface);
        EndPaint(control, &paint);
        return 0;
      }
      default: break;
    }
    return DefSubclassProc(control, message, wParam, lParam);
  }

  // ===================== Window procedure =======================

  static LRESULT CALLBACK Procedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
      app->window = handle;
      SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    if (!app) return DefWindowProcW(handle, message, wParam, lParam);
    try {
      switch (message) {
        case WM_CREATE: app->Initialize(); return 0;
        case WM_PAINT: app->Paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
          if (app->reader) {
            const int previousWidth = app->TextWidthTwips();
            app->Layout();
            if (wParam != SIZE_MINIMIZED && previousWidth != app->TextWidthTwips()) SetTimer(handle, ReflowTimer, 250, nullptr);
          }
          return 0;
        case WM_GETMINMAXINFO: {
          auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
          const auto minimum = app->MinimumWindowSize();
          info->ptMinTrackSize = {minimum.cx, minimum.cy};
          return 0;
        }
        case WM_DPICHANGED: {
          // Moved to a monitor with a different scale. Windows suggests the
          // new rectangle; WM_SIZE then lays everything out at the new dpi.
          app->dpi = HIWORD(wParam);
          app->CreateFonts();
          const auto* rect = reinterpret_cast<RECT*>(lParam);
          SetWindowPos(handle, nullptr, rect->left, rect->top, rect->right - rect->left,
            rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
          return 0;
        }
        case WM_TIMER:
          if (wParam == RefreshTimer) app->CheckFiles();
          else if (wParam == ReflowTimer) {
            KillTimer(handle, ReflowTimer);
            if (app->Current()) { app->CaptureScroll(); app->LoadCurrent(); }
          } else if (wParam == SmokeTimer) app->Smoke();
          else if (wParam == ScaleTimer) app->SetTextScale(app->shownScale);
          else if (wParam == TranslateTimer) app->Hover();
          else if (wParam == PopupTimer) app->WatchPopup();
          return 0;
        case DictionaryMessage: app->FinishDictionary(); return 0;
        case WM_ACTIVATEAPP:
          if (!wParam) app->HidePopup();
          break;
        case ScrollMessage: app->FollowScroll(); return 0;
        case OpenMessage: app->OpenIncoming(); return 0;
        case WarnMessage: app->WarnRefused(); return 0;
        case PdfMessage: app->PdfChanged(); return 0;
        case WM_NOTIFY: app->Notify(reinterpret_cast<NMHDR*>(lParam)); return 0;
        case WM_CONTEXTMENU:
          if (reinterpret_cast<HWND>(wParam) == app->tree) {
            app->TreeMenu({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
          }
          break;
        case WM_NOTIFYFORMAT: return NFR_UNICODE;
        case WM_COMMAND:
          if (reinterpret_cast<HWND>(lParam) == app->search && HIWORD(wParam) == EN_CHANGE) app->Find(false, true);
          else if (!lParam) app->Command(LOWORD(wParam));
          return 0;
        case WM_CTLCOLOREDIT: {
          const HDC dc = reinterpret_cast<HDC>(wParam);
          SetTextColor(dc, app->colors->foreground);
          SetBkColor(dc, app->colors->surface);
          return reinterpret_cast<LRESULT>(app->editBrush);
        }
        case WM_LBUTTONDOWN: {
          const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          // The close button's hit comes first, so a press on it is not a drag.
          const auto hit = std::find_if(app->hits.begin(), app->hits.end(),
            [&](const Hit& candidate) { return PtInRect(&candidate.rect, point); });
          if (hit != app->hits.end() && hit->command == -1) {
            app->pressedTab = hit->tab;
            app->pressedAt = point;
            SetCapture(handle);
          } else if (hit != app->hits.end() && hit->command == ScaleTrackCommand) {
            app->draggingScale = true;
            SetCapture(handle);
            app->DragScale(point.x);
          }
          return 0;
        }
        case WM_MOUSEMOVE: {
          if (app->draggingScale) {
            app->DragScale(GET_X_LPARAM(lParam));
            return 0;
          }
          if (!app->draggingTab) app->Hover({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
          if (app->pressedTab < 0 || !(wParam & MK_LBUTTON)) return 0;
          const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          if (!app->draggingTab) {
            app->draggingTab = std::abs(point.x - app->pressedAt.x) > GetSystemMetrics(SM_CXDRAG) ||
              std::abs(point.y - app->pressedAt.y) > GetSystemMetrics(SM_CYDRAG);
          }
          if (!app->draggingTab) return 0;
          const int target = app->TabAt(point);
          app->MoveTab(app->pressedTab, target);
          if (target >= 0) app->pressedTab = target;
          return 0;
        }
        case WM_MOUSELEAVE:
          app->trackingMouse = false;
          if (app->hotCommand || app->hotTab >= 0) {
            app->hotCommand = 0;
            app->hotTab = -1;
            InvalidateRect(handle, nullptr, FALSE);
          }
          return 0;
        case WM_SETCURSOR:
          // A hand over painted buttons and links, as over a web link.
          if (reinterpret_cast<HWND>(wParam) == handle && LOWORD(lParam) == HTCLIENT &&
            app->hotCommand > 0 && app->hotCommand != ScaleTrackCommand) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
          }
          break;
        case WM_CAPTURECHANGED:
          app->pressedTab = -1;
          app->draggingTab = false;
          // Released, or capture taken away: apply where the slider was left.
          if (app->draggingScale) {
            app->draggingScale = false;
            app->SetTextScale(app->shownScale);
          }
          return 0;
        case WM_MOUSEWHEEL: {
          // The reader and the sidebar take the wheel themselves; this is the
          // wheel over the painted chrome. Over the text size control, or
          // with Ctrl anywhere, it changes the text size.
          POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          ScreenToClient(handle, &point);
          if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) || PtInRect(&app->scaleArea, point))
            app->WheelScale(GET_WHEEL_DELTA_WPARAM(wParam));
          return 0;
        }
        case WM_LBUTTONUP: {
          const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          if (app->draggingScale) {
            // Applied here as well as in WM_CAPTURECHANGED, which does not
            // come when the capture was never granted.
            app->draggingScale = false;
            ReleaseCapture();
            app->SetTextScale(app->shownScale);
            return 0;
          }
          const bool dropped = app->draggingTab;
          if (app->pressedTab >= 0) ReleaseCapture();
          // A drag only reorders; the tab under the mouse is not selected.
          if (dropped) {
            app->Save();
            return 0;
          }
          for (const auto& hit : app->hits) {
            if (!PtInRect(&hit.rect, point)) continue;
            // Copied first: the command may repaint, and painting rebuilds hits.
            const auto chosen = hit;
            if (chosen.command == -2) app->CloseTab(chosen.tab);
            else if (chosen.command == -1) app->SwitchTab(chosen.tab);
            else app->Command(chosen.command);
            break;
          }
          return 0;
        }
        case WM_MBUTTONUP: {
          const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          for (const auto& hit : app->hits) {
            if (hit.tab >= 0 && PtInRect(&hit.rect, point)) { app->CloseTab(hit.tab); break; }
          }
          return 0;
        }
        case WM_RBUTTONUP: {
          const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
          for (const auto& hit : app->hits) {
            if (hit.tab >= 0 && PtInRect(&hit.rect, point)) {
              const int tab = hit.tab;   // the menu repaints, and painting rebuilds hits
              app->TabMenu(tab, point);
              break;
            }
          }
          return 0;
        }
        case WM_DROPFILES: {
          const auto drop = reinterpret_cast<HDROP>(wParam);
          const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
          app->CaptureScroll();
          for (UINT i = 0; i < count; ++i) {
            std::wstring path(static_cast<size_t>(DragQueryFileW(drop, i, nullptr, 0)) + 1, L'\0');
            DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()));
            path.pop_back();
            app->AddPath(path);
          }
          DragFinish(drop);
          app->LoadCurrent();
          app->Save();
          app->WarnRefused();
          return 0;
        }
        // Paths from a second WinMR launch, one per line. The data comes
        // from another process, so its size and termination are checked
        // first. The files are opened after the reply, from OpenMessage, so
        // the sender is not held up by a slow file or the tab-limit warning.
        case WM_COPYDATA: {
          const auto* data = reinterpret_cast<COPYDATASTRUCT*>(lParam);
          if (data->dwData != 1 || data->cbData < 2 || data->cbData > 1024 * 1024 || data->cbData % 2) return FALSE;
          const auto* buffer = static_cast<const wchar_t*>(data->lpData);
          const size_t count = data->cbData / sizeof(wchar_t);
          if (!buffer || buffer[count - 1] != L'\0') return FALSE;
          std::wistringstream paths(std::wstring(buffer, count - 1));
          std::wstring path;
          while (std::getline(paths, path)) {
            if (!path.empty()) app->incoming.emplace_back(path);
          }
          PostMessageW(handle, OpenMessage, 0, 0);
          ShowWindow(handle, IsIconic(handle) ? SW_RESTORE : SW_SHOW);
          BringToFront(handle);
          return TRUE;
        }
        case WM_CLOSE: app->Save(); DestroyWindow(handle); return 0;
        case WM_DESTROY: PostQuitMessage(app->smokeResult); return 0;
        default: break;
      }
    } catch (const std::exception& error) {
      MessageBoxW(handle, winmr::FromUtf8(error.what()).c_str(), L"WinMR", MB_OK | MB_ICONERROR);
      if (message == WM_CREATE) return -1;
    }
    return DefWindowProcW(handle, message, wParam, lParam);
  }
};

// ===================== Command line =======================

Options ParseOptions() {
  int count = 0;
  LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  Options options;
  for (int i = 1; i < count; ++i) {
    const std::wstring value(arguments[i]);
    if (value == L"--profile" && i + 1 < count) options.profile = arguments[++i];
    else if (value == L"--report" && i + 1 < count) options.report = arguments[++i];
    else if (value == L"--smoke-test") options.smoke = true;
    else options.paths.emplace_back(value);
  }
  LocalFree(arguments);
  return options;
}

} // namespace

// ===================== Entry point =======================

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
  const auto started = Clock::now();
  const HRESULT com = OleInitialize(nullptr);
  const HMODULE richEdit = LoadLibraryW(L"Msftedit.dll");
  if (!richEdit) return 1;
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_TREEVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
  InitCommonControlsEx(&controls);
  int result = 1;
  HANDLE instanceLock = nullptr;
  try {
    App app(ParseOptions(), started);
    // Single instance per settings file. The mutex and the class name carry
    // a hash of the settings path, so a test run with --profile never hands
    // its files to the copy the user has open. The mutex, not the window,
    // decides: two launches at once (a multi-file Explorer open) cannot both
    // miss the window and end up as two copies writing one settings file.
    std::wstring lowered = app.state.wstring();
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const auto profileHash = std::to_wstring(std::hash<std::wstring>{}(lowered));
    const auto className = L"WinMR.Window." + profileHash;
    if (!app.options.smoke) {
      instanceLock = CreateMutexW(nullptr, FALSE, (L"Local\\WinMR." + profileHash).c_str());
      const bool first = instanceLock && GetLastError() != ERROR_ALREADY_EXISTS;
      if (!first) {
        // The first copy may still be starting up; give it a few seconds to
        // create its window.
        HWND existing = nullptr;
        for (int attempt = 0; attempt < 50 && !existing; ++attempt) {
          existing = FindWindowW(className.c_str(), nullptr);
          if (!existing) Sleep(100);
        }
        std::wstring paths;
        for (const auto& path : app.options.paths) paths += std::filesystem::absolute(path).wstring() + L"\n";
        COPYDATASTRUCT copy{1, static_cast<DWORD>((paths.size() + 1) * sizeof(wchar_t)), paths.data()};
        // Explorer gave this launch the right to take the foreground; the
        // running copy is a background process, so without passing the right
        // on its SetForegroundWindow only flashes the taskbar button.
        DWORD existingProcess = 0;
        if (existing && GetWindowThreadProcessId(existing, &existingProcess)) AllowSetForegroundWindow(existingProcess);
        DWORD_PTR received = 0;
        const auto sent = existing ? SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&copy),
          SMTO_ABORTIFHUNG, 5000, &received) : 0;
        if (!sent || !received)
          MessageBoxW(nullptr, L"WinMR is already running but is not responding.", L"WinMR", MB_OK | MB_ICONWARNING);
        else
          SetForegroundWindow(existing);
        if (instanceLock) CloseHandle(instanceLock);
        FreeLibrary(richEdit);
        if (SUCCEEDED(com)) OleUninitialize();
        return 0;
      }
    }
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = App::Procedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    const auto largeIcon = LoadIconMetric(instance, MAKEINTRESOURCEW(IDI_WINMR), LIM_LARGE, &windowClass.hIcon);
    const auto smallIcon = LoadIconMetric(instance, MAKEINTRESOURCEW(IDI_WINMR), LIM_SMALL, &windowClass.hIconSm);
    if (FAILED(largeIcon) || FAILED(smallIcon)) throw std::runtime_error("Cannot load the WinMR application icon.");
    windowClass.lpszClassName = className.c_str();
    RegisterClassExW(&windowClass);
    const int width = std::clamp(app.ReadNumber(L"Width", 1280), 640, 5000);
    const int height = std::clamp(app.ReadNumber(L"Height", 850), 420, 4000);
    RECT savedRect{
      app.ReadNumber(L"Left", 80),
      app.ReadNumber(L"Top", 80),
      app.ReadNumber(L"Left", 80) + width,
      app.ReadNumber(L"Top", 80) + height
    };
    const std::wstring monitorDevice = app.ReadSetting(L"Monitor");
    const std::wstring offsetXSetting = app.ReadSetting(L"MonitorOffsetX");
    const std::wstring offsetYSetting = app.ReadSetting(L"MonitorOffsetY");
    const bool hasOffsets = !offsetXSetting.empty() && !offsetYSetting.empty();
    HMONITOR target = !monitorDevice.empty() ? FindMonitorByDevice(monitorDevice) : nullptr;
    if (!target && monitorDevice.empty()) target = MonitorFromRect(&savedRect, MONITOR_DEFAULTTONULL);
    if (!target) {
      const POINT origin{};
      target = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFOEXW targetInfo = MonitorDetails(target);
    RECT rect = savedRect;
    if (hasOffsets) {
      rect.left = targetInfo.rcWork.left + app.ReadNumber(L"MonitorOffsetX", 0);
      rect.top = targetInfo.rcWork.top + app.ReadNumber(L"MonitorOffsetY", 0);
      rect.right = rect.left + width;
      rect.bottom = rect.top + height;
    }
    ClampToMonitorWorkArea(rect, targetInfo.rcWork);
    const HWND window = CreateWindowExW(WS_EX_ACCEPTFILES, className.c_str(), L"WinMR",
      WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, width, height,
      nullptr, nullptr, instance, &app);
    if (!window) throw std::runtime_error("Cannot create the application window.");
    const bool maximized = !app.options.smoke && app.ReadNumber(L"Maximized", 0);
    // SetWindowPlacement uses workspace coordinates for rcNormalPosition.
    RECT workspaceRect = rect;
    OffsetRect(&workspaceRect, -(targetInfo.rcWork.left - targetInfo.rcMonitor.left),
      -(targetInfo.rcWork.top - targetInfo.rcMonitor.top));
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (GetWindowPlacement(window, &placement)) {
      placement.rcNormalPosition = workspaceRect;
      placement.showCmd = maximized ? SW_SHOWMAXIMIZED : show;
      SetWindowPlacement(window, &placement);
    } else ShowWindow(window, maximized ? SW_SHOWMAXIMIZED : show);
    if (auto* tab = app.Current()) {
      SetFocus(app.reader);
      SendMessageW(app.reader, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&tab->scroll));
    }
    UpdateWindow(window);
    UpdateWindow(app.reader);
    // Wait for the compositor, so startupMs is the time to a frame on screen.
    DwmFlush();
    app.startupMs = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    MSG message{};
    while (true) {
      const BOOL next = GetMessageW(&message, nullptr, 0, 0);
      if (next <= 0) { result = next == 0 ? static_cast<int>(message.wParam) : 1; break; }
      const bool handled = app.Key(message);
      if (handled) continue;
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  } catch (const std::exception& error) {
    MessageBoxW(nullptr, winmr::FromUtf8(error.what()).c_str(), L"WinMR", MB_OK | MB_ICONERROR);
  }
  FreeLibrary(richEdit);
  if (instanceLock) CloseHandle(instanceLock);
  if (SUCCEEDED(com)) OleUninitialize();
  return result;
}
