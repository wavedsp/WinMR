/************************************************************************
 *
 *  WinMR - PDF Page View
 *
 *  FILE:      pdfview.h
 *
 *  PURPOSE:   The child window that shows a PDF in place of the RichEdit
 *             reader: every page stacked vertically and centred on the
 *             theme background, zoomed to fit the width by default, with
 *             scrolling by wheel, scroll bars and keys.
 *
 *             All PDF work happens on one worker thread owned by the view
 *             (pdfengine.h). The UI thread only asks for pages and paints
 *             the bitmaps that come back, so it never waits for rendering.
 *             Only the pages in view and one either side are rendered, at
 *             zoom x DPI, and a small cache keeps the most recent ones.
 *
 *             The view sends its parent the notify message given to
 *             Create whenever State() changes (page, zoom, load, error).
 *             The bookmarks are read on the worker too, right after the
 *             document opens, and come with it (Outline()).
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <windows.h>
#include "pdfengine.h"
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace winmr {

struct PdfState {
  enum class Phase { Empty, Loading, Ready, Failed };
  Phase phase = Phase::Empty;
  std::wstring message;    // why the file could not be shown
  int page = 0;            // 1-based, the page at the middle of the view
  int pages = 0;
  int zoom = 0;            // the zoom in effect, percent
  bool fitWidth = true;
  bool rendered = false;   // every page in view is drawn at full quality
  uint64_t document = 0;   // changes each time a (re)loaded document is shown
  bool operator==(const PdfState&) const = default;
};

// Reading place: a page (0-based) and how far down it the view's top is.
struct PdfPosition {
  int page = 0;
  double fraction = 0;
};

class PdfView {
public:
  static constexpr int MinZoom = 20;
  static constexpr int MaxZoom = 400;
  static constexpr int MaxFitZoom = 200;

  PdfView();
  ~PdfView();
  PdfView(const PdfView&) = delete;
  PdfView& operator=(const PdfView&) = delete;

  // A hidden child window; `notify` is sent to the parent on changes.
  HWND Create(HWND parent, int id, UINT notify);
  HWND Window() const { return window; }

  // Starts loading `path` and shows it at `position` and `zoom` (0 = fit
  // width) when it is ready. With `reload` the same file is read again and
  // the current place and zoom are kept; if the new copy cannot be opened
  // the old one stays on screen.
  void Open(const std::filesystem::path& path, PdfPosition position, int zoom, bool reload);
  // Releases the document and the page bitmaps.
  void Close();
  const std::filesystem::path& Path() const { return path; }

  // Percent from MinZoom to MaxZoom, or 0 for fit width.
  void SetZoom(int percent);
  int Zoom() const { return zoom; }

  const PdfState& State() const { return state; }
  PdfPosition Position() const;
  // The vertical scroll offset in pixels; it changes whenever the view moves.
  int ScrollOffset() const { return scrollY; }

  // The shown document's bookmarks; a target page beyond the last is -1.
  const std::vector<pdf::OutlineItem>& Outline() const { return outline; }
  // Scrolls the top of `page` (0-based) to the top of the view.
  void GoToPage(int page);

  void SetColors(COLORREF background, COLORREF border, COLORREF text);

  // Ends the worker thread (it closes the document).
  void Stop();

private:
  struct Shared;
  struct Cached {
    uint64_t generation = 0;    // the document it was rendered from
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;
  };

  static LRESULT CALLBACK Procedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam);
  LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam);
  void Layout();
  void UpdateScrollBars();
  void ScrollTo(int x, int y);
  PdfPosition Anchor() const;
  void Restore(PdfPosition position);
  void Pump();
  void Schedule();
  SIZE Target(int page) const;
  void Paint();
  void Key(WPARAM key);
  void Wheel(int delta, bool horizontal);
  void Scrolled(int bar, WPARAM request);
  void Report();
  int Dpi() const;
  int FitZoom() const;

  HWND window = nullptr;
  UINT notify = 0;
  std::shared_ptr<Shared> shared;
  std::filesystem::path path;
  uint64_t nextGeneration = 0;
  uint64_t openGeneration = 0;   // the latest open asked for
  uint64_t documentGeneration = 0; // the document whose pages are shown
  std::vector<double> pointWidths, pointHeights;
  std::vector<int> tops, widths, heights;
  std::map<int, Cached> cache;
  std::vector<pdf::OutlineItem> outline;
  size_t cacheBytes = 0;
  PdfPosition pending;           // applied when the open completes
  int zoom = 0;
  int scrollX = 0, scrollY = 0;
  int contentWidth = 0, contentHeight = 0;
  int viewWidth = 0, viewHeight = 0;
  int wheelRest = 0;
  bool laying = false;
  bool drawn = false;            // the pages in view are all rendered
  PdfState state;
  PdfState reported;   // what the parent was last told
  COLORREF background = RGB(240, 240, 240), border = RGB(200, 200, 200), text = RGB(0, 0, 0);
  HFONT font = nullptr;
  int fontDpi = 0;
};

} // namespace winmr
