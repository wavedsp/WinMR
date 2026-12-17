/************************************************************************
 *
 *  WinMR - PDF Page View
 *
 *  FILE:      pdfview.cpp
 *
 *  PURPOSE:   The page view window and its worker thread. The UI thread
 *             and the worker share only Shared, under one mutex: the UI
 *             puts an open or close task and replaces the list of pages
 *             it wants rendered; the worker answers into an outbox and
 *             posts ResultMessage. Every task carries the generation of
 *             the document it is meant for, so answers for a document
 *             that has since been replaced are dropped on both sides.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "pdfview.h"
#include "pdfengine.h"

#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace winmr {
namespace {

constexpr UINT ResultMessage = WM_APP + 1;
constexpr wchar_t ClassName[] = L"WinMR.PdfView";
constexpr int CachePages = 12;
constexpr size_t CacheBytes = 200u * 1024 * 1024;
// One page bitmap is at most 64 MB; larger pages are drawn stretched.
constexpr double MaxBitmapPixels = 16.0 * 1024 * 1024;
constexpr int LineStep = 48;   // logical pixels per arrow key or wheel line

std::wstring Wide(const char* text) {
  const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
  if (length <= 1) return {};
  std::wstring result(static_cast<size_t>(length - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), length);
  return result;
}

} // namespace

struct PdfView::Shared {
  struct OpenTask {
    std::filesystem::path path;
    uint64_t generation = 0;
    bool keep = false;          // keep the open document if this one fails
  };
  struct RenderTask {
    uint64_t generation = 0;
    int page = 0;
    int width = 0;
    int height = 0;
    bool operator==(const RenderTask&) const = default;
  };
  struct Result {
    bool open = false;          // an open answer, otherwise a page
    uint64_t generation = 0;
    bool ok = false;
    bool kept = false;          // the open failed and the old document stays
    std::wstring message;
    std::vector<pdf::PageSize> pages;
    std::vector<pdf::OutlineItem> outline;
    int page = 0;
    pdf::Bitmap bitmap;
  };

  std::mutex mutex;
  std::condition_variable wake;
  HWND window = nullptr;
  bool stop = false;
  bool close = false;
  std::optional<OpenTask> open;
  std::vector<RenderTask> renders;
  std::vector<Result> results;
  std::thread thread;

  void Post(Result result) {
    {
      std::lock_guard lock(mutex);
      if (!result.open) {
        // The UI may have asked for this page again while it was rendered.
        const RenderTask done{result.generation, result.page, result.bitmap.width, result.bitmap.height};
        std::erase(renders, done);
      }
      results.push_back(std::move(result));
    }
    // Fails harmlessly once the window is gone; Shared frees the outbox.
    PostMessageW(window, ResultMessage, 0, 0);
  }

  static Result OpenFailed(const OpenTask& task, const std::string& message, bool kept) {
    Result result;
    result.open = true;
    result.generation = task.generation;
    result.message = Wide(message.c_str());
    result.kept = kept;
    return result;
  }

  void Run() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    std::unique_ptr<pdf::Document> document;
    uint64_t generation = 0;
    for (;;) {
      std::unique_lock lock(mutex);
      wake.wait(lock, [this] { return stop || close || open || !renders.empty(); });
      if (stop) break;
      if (close) {
        close = false;
        lock.unlock();
        document.reset();
        generation = 0;
        continue;
      }
      if (open) {
        const OpenTask task = std::move(*open);
        open.reset();
        lock.unlock();
        try {
          auto opened = pdf::OpenDocument(pdf::ReadPdfFile(task.path));
          Result result;
          result.open = true;
          result.ok = true;
          result.generation = task.generation;
          result.pages = opened->Pages();
          result.outline = pdf::ReadOutline(task.path);
          document = std::move(opened);
          generation = task.generation;
          Post(std::move(result));
        } catch (const std::exception& error) {
          if (!task.keep) {
            document.reset();
            generation = 0;
          }
          Post(OpenFailed(task, error.what(), task.keep && document));
        } catch (const winrt::hresult_error&) {
          if (!task.keep) {
            document.reset();
            generation = 0;
          }
          Post(OpenFailed(task, "The file is damaged or is not a PDF.", task.keep && document));
        }
        continue;
      }
      const RenderTask task = renders.front();
      renders.erase(renders.begin());
      if (!document || task.generation != generation) continue;
      lock.unlock();
      Result result;
      result.generation = task.generation;
      result.page = task.page;
      try {
        result.bitmap = document->Render(task.page, task.width, task.height);
        result.ok = true;
      } catch (...) {
        // An unrenderable page stays a blank placeholder.
        result.bitmap.width = task.width;
        result.bitmap.height = task.height;
      }
      Post(std::move(result));
    }
    // The WinRT objects are released on the thread that made them.
    document.reset();
    winrt::uninit_apartment();
  }
};

PdfView::PdfView() : shared(std::make_shared<Shared>()) {}

PdfView::~PdfView() {
  Stop();
  if (font) DeleteObject(font);
}

void PdfView::Stop() {
  if (!shared->thread.joinable()) return;
  {
    std::lock_guard lock(shared->mutex);
    shared->stop = true;
  }
  shared->wake.notify_all();
  shared->thread.join();
}

HWND PdfView::Create(HWND parent, int id, UINT notifyMessage) {
  const HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
  WNDCLASSEXW type{sizeof(type)};
  if (!GetClassInfoExW(instance, ClassName, &type)) {
    type = {sizeof(type)};
    type.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    type.lpfnWndProc = Procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = ClassName;
    RegisterClassExW(&type);
  }
  notify = notifyMessage;
  window = CreateWindowExW(0, ClassName, L"", WS_CHILD | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | WS_CLIPSIBLINGS,
    0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, this);
  if (window) {
    shared->window = window;
    shared->thread = std::thread([state = shared] { state->Run(); });
  }
  return window;
}

void PdfView::Open(const std::filesystem::path& file, PdfPosition position, int percent, bool reload) {
  const bool keep = reload && file == path && documentGeneration;
  pending = keep ? Anchor() : position;
  if (!keep) {
    zoom = percent ? std::clamp(percent, MinZoom, MaxZoom) : 0;
    pointWidths.clear();
    pointHeights.clear();
    cache.clear();
    cacheBytes = 0;
    outline.clear();
    documentGeneration = 0;
    state = {};
    state.phase = PdfState::Phase::Loading;
    scrollX = scrollY = 0;
  }
  path = file;
  openGeneration = ++nextGeneration;
  {
    std::lock_guard lock(shared->mutex);
    shared->open = Shared::OpenTask{file, openGeneration, keep};
    shared->close = false;
    if (!keep) shared->renders.clear();
  }
  shared->wake.notify_all();
  Layout();
  InvalidateRect(window, nullptr, FALSE);
  Report();
}

void PdfView::Close() {
  {
    std::lock_guard lock(shared->mutex);
    shared->open.reset();
    shared->renders.clear();
    shared->close = true;
  }
  shared->wake.notify_all();
  path.clear();
  openGeneration = ++nextGeneration;
  documentGeneration = 0;
  outline.clear();
  pointWidths.clear();
  pointHeights.clear();
  cache.clear();
  cacheBytes = 0;
  state = {};
  scrollX = scrollY = 0;
  Layout();
  InvalidateRect(window, nullptr, FALSE);
}

void PdfView::SetZoom(int percent) {
  const int value = percent ? std::clamp(percent, MinZoom, MaxZoom) : 0;
  if (value == zoom) return;
  zoom = value;
  Layout();
  InvalidateRect(window, nullptr, FALSE);
  Schedule();
  Report();
}

void PdfView::SetColors(COLORREF back, COLORREF frame, COLORREF ink) {
  background = back;
  border = frame;
  text = ink;
  if (window) InvalidateRect(window, nullptr, FALSE);
}

int PdfView::Dpi() const {
  const UINT dpi = window ? GetDpiForWindow(window) : 96;
  return dpi ? static_cast<int>(dpi) : 96;
}

// The zoom at which the widest page fills the view between the margins.
int PdfView::FitZoom() const {
  if (pointWidths.empty() || viewWidth <= 0) return 100;
  const double widest = *std::max_element(pointWidths.begin(), pointWidths.end());
  const int margin = MulDiv(12, Dpi(), 96);
  const double fit = (viewWidth - 2.0 * margin) * 72.0 * 100.0 / (widest * Dpi());
  return std::clamp(static_cast<int>(std::floor(fit)), 5, MaxFitZoom);
}

// ===================== Layout and scrolling =======================

PdfPosition PdfView::Anchor() const {
  if (tops.empty()) return pending;
  // The last page starting at or above the view's top edge.
  const auto next = std::upper_bound(tops.begin(), tops.end(), scrollY);
  const int page = next == tops.begin() ? 0 : static_cast<int>(next - tops.begin()) - 1;
  return {page, static_cast<double>(scrollY - tops[page]) / std::max(1, heights[page])};
}

PdfPosition PdfView::Position() const {
  return documentGeneration ? Anchor() : pending;
}

void PdfView::Restore(PdfPosition position) {
  if (tops.empty()) return;
  const int page = std::clamp(position.page, 0, static_cast<int>(tops.size()) - 1);
  const double fraction = std::clamp(position.fraction, 0.0, 1.0);
  scrollY = tops[page] + static_cast<int>(std::lround(fraction * heights[page]));
}

// Places the pages for the current zoom, DPI and size, keeping the page and
// the point within it at the top of the view where they were.
void PdfView::Layout() {
  if (!window || laying) return;
  laying = true;
  const PdfPosition anchor = Anchor();
  const bool hadLayout = !tops.empty();
  const int dpi = Dpi();
  const int margin = MulDiv(12, dpi, 96);
  // Twice at most: showing or hiding the horizontal bar changes the height.
  for (int pass = 0; pass < 2; ++pass) {
    RECT client{};
    GetClientRect(window, &client);
    viewWidth = client.right;
    viewHeight = client.bottom;
    const double scale = (zoom ? zoom : FitZoom()) / 100.0 * dpi / 72.0;
    tops.clear();
    widths.clear();
    heights.clear();
    int y = margin, widest = 0;
    for (size_t i = 0; i < pointWidths.size(); ++i) {
      widths.push_back(std::max(1, static_cast<int>(std::lround(pointWidths[i] * scale))));
      heights.push_back(std::max(1, static_cast<int>(std::lround(pointHeights[i] * scale))));
      tops.push_back(y);
      y += heights.back() + margin;
      widest = std::max(widest, widths.back());
    }
    contentHeight = tops.empty() ? 0 : y;
    contentWidth = tops.empty() ? 0 : widest + 2 * margin;
    if (hadLayout) Restore(anchor);
    else if (!tops.empty()) Restore(pending);
    UpdateScrollBars();
    RECT after{};
    GetClientRect(window, &after);
    if (after.right == viewWidth && after.bottom == viewHeight) break;
  }
  laying = false;
}

void PdfView::UpdateScrollBars() {
  scrollY = std::clamp(scrollY, 0, std::max(0, contentHeight - viewHeight));
  scrollX = std::clamp(scrollX, 0, std::max(0, contentWidth - viewWidth));
  // The vertical bar is always there (disabled when not needed), so the
  // width, and with it the fit-width zoom, does not flip as pages load.
  SCROLLINFO info{sizeof(info), SIF_ALL | SIF_DISABLENOSCROLL, 0, std::max(0, contentHeight - 1),
    static_cast<UINT>(std::max(0, viewHeight)), scrollY};
  SetScrollInfo(window, SB_VERT, &info, TRUE);
  SCROLLINFO across{sizeof(across), SIF_ALL, 0, std::max(0, contentWidth - 1),
    static_cast<UINT>(std::max(0, viewWidth)), scrollX};
  SetScrollInfo(window, SB_HORZ, &across, TRUE);
}

void PdfView::ScrollTo(int x, int y) {
  x = std::clamp(x, 0, std::max(0, contentWidth - viewWidth));
  y = std::clamp(y, 0, std::max(0, contentHeight - viewHeight));
  if (x == scrollX && y == scrollY) return;
  scrollX = x;
  scrollY = y;
  UpdateScrollBars();
  InvalidateRect(window, nullptr, FALSE);
  Schedule();
  Report();
}

void PdfView::GoToPage(int page) {
  if (tops.empty()) {
    pending = {std::max(0, page), 0};
    return;
  }
  ScrollTo(scrollX, tops[std::clamp(page, 0, static_cast<int>(tops.size()) - 1)]);
}

void PdfView::Scrolled(int bar, WPARAM request) {
  SCROLLINFO info{sizeof(info), SIF_ALL};
  GetScrollInfo(window, bar, &info);
  const int line = MulDiv(LineStep, Dpi(), 96);
  int position = info.nPos;
  switch (LOWORD(request)) {
    case SB_LINEUP: position -= line; break;
    case SB_LINEDOWN: position += line; break;
    case SB_PAGEUP: position -= static_cast<int>(info.nPage); break;
    case SB_PAGEDOWN: position += static_cast<int>(info.nPage); break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: position = info.nTrackPos; break;
    case SB_TOP: position = 0; break;
    case SB_BOTTOM: position = info.nMax; break;
    default: return;
  }
  if (bar == SB_VERT) ScrollTo(scrollX, position);
  else ScrollTo(position, scrollY);
}

void PdfView::Key(WPARAM key) {
  const int line = MulDiv(LineStep, Dpi(), 96);
  const int page = std::max(line, viewHeight - line);
  const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
  switch (key) {
    case VK_UP: ScrollTo(scrollX, scrollY - line); break;
    case VK_DOWN: ScrollTo(scrollX, scrollY + line); break;
    case VK_PRIOR: ScrollTo(scrollX, scrollY - page); break;
    case VK_NEXT: ScrollTo(scrollX, scrollY + page); break;
    case VK_SPACE: ScrollTo(scrollX, scrollY + (shift ? -page : page)); break;
    case VK_HOME: ScrollTo(scrollX, 0); break;
    case VK_END: ScrollTo(scrollX, contentHeight); break;
    case VK_LEFT: ScrollTo(scrollX - line, scrollY); break;
    case VK_RIGHT: ScrollTo(scrollX + line, scrollY); break;
    default: break;
  }
}

void PdfView::Wheel(int delta, bool horizontal) {
  UINT lines = 3;
  SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
  // Fine-grained touchpad deltas add up instead of being lost.
  wheelRest += delta;
  const int amount = lines == WHEEL_PAGESCROLL
    ? MulDiv(wheelRest, viewHeight, WHEEL_DELTA)
    : MulDiv(wheelRest, static_cast<int>(lines) * MulDiv(LineStep, Dpi(), 96) / 2, WHEEL_DELTA);
  if (!amount) return;
  wheelRest = 0;
  if (horizontal) ScrollTo(scrollX - amount, scrollY);
  else ScrollTo(scrollX, scrollY - amount);
}

// ===================== Rendering =======================

// The bitmap size for a page at the current zoom, capped in pixel count.
SIZE PdfView::Target(int page) const {
  double width = widths[page], height = heights[page];
  const double pixels = width * height;
  if (pixels > MaxBitmapPixels) {
    const double shrink = std::sqrt(MaxBitmapPixels / pixels);
    width *= shrink;
    height *= shrink;
  }
  return {std::max(1L, std::lround(width)), std::max(1L, std::lround(height))};
}

// Takes the finished pages and replaces the worker's wish list with the
// pages in view and one either side that are not drawn at this size yet.
// Both happen under one lock, so a page is never asked for twice.
void PdfView::Schedule() {
  if (!documentGeneration || tops.empty()) return;
  const int count = static_cast<int>(tops.size());
  const auto firstAfter = std::upper_bound(tops.begin(), tops.end(), scrollY);
  const int first = std::max(0, static_cast<int>(firstAfter - tops.begin()) - 1);
  int last = first;
  while (last + 1 < count && tops[last + 1] < scrollY + viewHeight) ++last;
  const int from = std::max(0, first - 1), to = std::min(count - 1, last + 1);

  std::vector<Shared::RenderTask> wanted;
  bool complete = true;
  {
    std::lock_guard lock(shared->mutex);
    for (auto it = shared->results.begin(); it != shared->results.end();) {
      if (it->open) {
        ++it;
        continue;
      }
      if (it->generation == documentGeneration && it->page < count) {
        auto& slot = cache[it->page];
        cacheBytes -= slot.pixels.size();
        slot.generation = it->generation;
        slot.width = it->bitmap.width;
        slot.height = it->bitmap.height;
        slot.pixels = std::move(it->bitmap.pixels);
        cacheBytes += slot.pixels.size();
        InvalidateRect(window, nullptr, FALSE);
      }
      it = shared->results.erase(it);
    }
    // Evict the pages farthest from the view, never those about to be drawn.
    while (cache.size() > CachePages || cacheBytes > CacheBytes) {
      auto farthest = cache.end();
      int distance = -1;
      for (auto it = cache.begin(); it != cache.end(); ++it) {
        if (it->first >= from && it->first <= to) continue;
        const int d = it->first < from ? from - it->first : it->first - to;
        if (d > distance) {
          distance = d;
          farthest = it;
        }
      }
      if (farthest == cache.end()) break;
      cacheBytes -= farthest->second.pixels.size();
      cache.erase(farthest);
    }
    auto want = [&](int page) {
      const SIZE size = Target(page);
      const auto found = cache.find(page);
      if (found != cache.end() && found->second.generation == documentGeneration && found->second.width == size.cx &&
        found->second.height == size.cy) return;
      if (page >= first && page <= last) complete = false;
      wanted.push_back({documentGeneration, page, size.cx, size.cy});
    };
    for (int page = first; page <= last; ++page) want(page);
    if (from < first) want(from);
    if (to > last) want(to);
    if (wanted != shared->renders) shared->renders = wanted;
  }
  if (!wanted.empty()) shared->wake.notify_all();
  drawn = complete;
}

// Handles the worker's answers to open tasks; pages go through Schedule.
void PdfView::Pump() {
  std::vector<Shared::Result> answers;
  {
    std::lock_guard lock(shared->mutex);
    for (auto it = shared->results.begin(); it != shared->results.end();) {
      if (it->open) {
        answers.push_back(std::move(*it));
        it = shared->results.erase(it);
      } else ++it;
    }
  }
  for (auto& answer : answers) {
    if (answer.generation != openGeneration) continue;   // a newer open is under way
    if (answer.ok) {
      documentGeneration = answer.generation;
      // A reload keeps the old bitmaps on screen until the new ones arrive.
      if (answer.pages.size() != pointWidths.size()) {
        cache.clear();
        cacheBytes = 0;
      }
      pointWidths.clear();
      pointHeights.clear();
      for (const auto& page : answer.pages) {
        pointWidths.push_back(page.width);
        pointHeights.push_back(page.height);
      }
      outline = std::move(answer.outline);
      for (auto& item : outline) {
        if (item.page >= static_cast<int>(pointWidths.size())) item.page = -1;
      }
      state.document = answer.generation;
      const PdfPosition place = pending;
      tops.clear();
      pending = place;
      state.phase = PdfState::Phase::Ready;
      state.message.clear();
      Layout();
      InvalidateRect(window, nullptr, FALSE);
    } else if (!answer.kept) {
      documentGeneration = 0;
      pointWidths.clear();
      pointHeights.clear();
      cache.clear();
      cacheBytes = 0;
      outline.clear();
      state.document = 0;
      state.phase = PdfState::Phase::Failed;
      state.message = answer.message;
      Layout();
      InvalidateRect(window, nullptr, FALSE);
    }
  }
  Schedule();
  Report();
}

// Sends the parent the notify message when what it shows has changed.
void PdfView::Report() {
  PdfState now = state;
  now.pages = static_cast<int>(tops.size());
  now.fitWidth = zoom == 0;
  now.rendered = documentGeneration && drawn;
  now.zoom = tops.empty() ? zoom : (zoom ? zoom : FitZoom());
  now.page = 0;
  if (!tops.empty()) {
    // The page at the middle of the view; at the very end, the last page.
    const int middle = scrollY + viewHeight / 2;
    const auto next = std::upper_bound(tops.begin(), tops.end(), middle);
    now.page = std::max(1, static_cast<int>(next - tops.begin()));
    if (scrollY > 0 && scrollY >= contentHeight - viewHeight) now.page = now.pages;
  }
  state = now;
  if (now == reported) return;
  reported = now;
  if (notify) SendMessageW(GetParent(window), notify, 0, 0);
}

// ===================== Painting =======================

void PdfView::Paint() {
  PAINTSTRUCT paint{};
  const HDC target = BeginPaint(window, &paint);
  RECT client{};
  GetClientRect(window, &client);
  const HDC dc = CreateCompatibleDC(target);
  const HBITMAP surface = CreateCompatibleBitmap(target, std::max(1L, client.right), std::max(1L, client.bottom));
  const HGDIOBJ oldSurface = SelectObject(dc, surface);
  const HBRUSH back = CreateSolidBrush(background);
  FillRect(dc, &client, back);
  DeleteObject(back);

  if (!tops.empty()) {
    const HBRUSH frame = CreateSolidBrush(border);
    const HBRUSH white = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    const int shadow = std::max(1, MulDiv(2, Dpi(), 96));
    for (size_t i = 0; i < tops.size(); ++i) {
      const int top = tops[i] - scrollY;
      if (top > client.bottom) break;
      if (top + heights[i] + shadow < 0) continue;
      const int left = std::max(contentWidth, viewWidth) / 2 - widths[i] / 2 - scrollX;
      RECT page{left, top, left + widths[i], top + heights[i]};
      // A thin frame with a soft offset shadow below and to the right.
      RECT drop{page.left + shadow, page.top + shadow, page.right + shadow, page.bottom + shadow};
      FillRect(dc, &drop, frame);
      RECT edge{page.left - 1, page.top - 1, page.right + 1, page.bottom + 1};
      FrameRect(dc, &edge, frame);
      const auto found = cache.find(static_cast<int>(i));
      if (found == cache.end() || found->second.pixels.empty()) {
        FillRect(dc, &page, white);
        continue;
      }
      const auto& bitmap = found->second;
      BITMAPINFO info{};
      info.bmiHeader.biSize = sizeof(info.bmiHeader);
      info.bmiHeader.biWidth = bitmap.width;
      info.bmiHeader.biHeight = -bitmap.height;   // top row first
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      // Exact size: a straight copy. Otherwise (while a new zoom renders,
      // or for a capped page) a smooth stretch of what there is.
      const bool exact = bitmap.width == widths[i] && bitmap.height == heights[i];
      SetStretchBltMode(dc, exact ? COLORONCOLOR : HALFTONE);
      SetBrushOrgEx(dc, 0, 0, nullptr);
      StretchDIBits(dc, page.left, page.top, widths[i], heights[i], 0, 0, bitmap.width, bitmap.height,
        bitmap.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    }
    DeleteObject(frame);
  } else if (state.phase != PdfState::Phase::Empty) {
    if (!font || fontDpi != Dpi()) {
      if (font) DeleteObject(font);
      NONCLIENTMETRICSW metrics{sizeof(metrics)};
      SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, static_cast<UINT>(Dpi()));
      metrics.lfMessageFont.lfHeight = -MulDiv(11, Dpi(), 72);
      font = CreateFontIndirectW(&metrics.lfMessageFont);
      fontDpi = Dpi();
    }
    const std::wstring message = state.phase == PdfState::Phase::Loading
      ? L"Opening " + path.filename().wstring() + L"\x2026"
      : L"Cannot show " + path.filename().wstring() + L"\n\n" + state.message;
    const HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);
    const int margin = MulDiv(32, Dpi(), 96);
    RECT box{client.left + margin, 0, client.right - margin, 0};
    DrawTextW(dc, message.c_str(), -1, &box, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
    const int height = box.bottom - box.top;
    box = {client.left + margin, (client.bottom - height) / 2, client.right - margin, (client.bottom + height) / 2};
    DrawTextW(dc, message.c_str(), -1, &box, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, oldFont);
  }

  BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldSurface);
  DeleteObject(surface);
  DeleteDC(dc);
  EndPaint(window, &paint);
}

// ===================== Window procedure =======================

LRESULT CALLBACK PdfView::Procedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam) {
  auto* view = reinterpret_cast<PdfView*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    view = static_cast<PdfView*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
    view->window = handle;
    SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
  }
  if (!view) return DefWindowProcW(handle, message, wParam, lParam);
  try {
    return view->Handle(message, wParam, lParam);
  } catch (...) {
    // Never let an exception unwind through the window manager.
    return DefWindowProcW(handle, message, wParam, lParam);
  }
}

LRESULT PdfView::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_PAINT: Paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
      Layout();
      Schedule();
      Report();
      return 0;
    case WM_VSCROLL: Scrolled(SB_VERT, wParam); return 0;
    case WM_HSCROLL: Scrolled(SB_HORZ, wParam); return 0;
    case WM_MOUSEWHEEL:
      // Ctrl+wheel zooms, which the main window handles for both views.
      if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) return SendMessageW(GetParent(window), message, wParam, lParam);
      Wheel(GET_WHEEL_DELTA_WPARAM(wParam), (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0);
      return 0;
    case WM_MOUSEHWHEEL: Wheel(-GET_WHEEL_DELTA_WPARAM(wParam), true); return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
      SetFocus(window);
      return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_KEYDOWN: Key(wParam); return 0;
    case ResultMessage: Pump(); return 0;
    case WM_DESTROY:
      Stop();
      return 0;
    default: return DefWindowProcW(window, message, wParam, lParam);
  }
}

} // namespace winmr
