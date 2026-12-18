/************************************************************************
 *
 *  WinMR - Translation Popup
 *
 *  FILE:      translatepopup.cpp
 *
 *  PURPOSE:   Lays out and paints the translation popup, a plain popup
 *             that never activates (WS_EX_NOACTIVATE, MA_NOACTIVATE) and
 *             lets the mouse through (HTTRANSPARENT), so it behaves like a
 *             tooltip that the app places itself.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "translatepopup.h"

#include <algorithm>

namespace winmr {
namespace {

constexpr wchar_t ClassName[] = L"WinMR.Translation";
constexpr size_t MaxSenses = 400;   // characters of senses shown per word

COLORREF Mix(COLORREF a, COLORREF b, int percentB) {
  const auto channel = [&](int x, int y) { return (x * (100 - percentB) + y * percentB) / 100; };
  return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)), channel(GetBValue(a), GetBValue(b)));
}

SIZE TextSize(HDC dc, HFONT font, const std::wstring& text) {
  SIZE size{};
  if (text.empty()) return size;
  const auto old = SelectObject(dc, font);
  GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
  SelectObject(dc, old);
  return size;
}

int Wrapped(HDC dc, HFONT font, const std::wstring& text, int width, int& usedWidth) {
  RECT box{0, 0, width, 0};
  const auto old = SelectObject(dc, font);
  DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &box, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
  SelectObject(dc, old);
  usedWidth = box.right - box.left;
  return box.bottom - box.top;
}

} // namespace

TranslationPopup::~TranslationPopup() {
  if (window) DestroyWindow(window);
  for (const auto font : {headFont, textFont, smallFont}) {
    if (font) DeleteObject(font);
  }
}

void TranslationPopup::Fonts(UINT newDpi) {
  if (dpi == newDpi && headFont) return;
  dpi = newDpi;
  for (auto* font : {&headFont, &textFont, &smallFont}) {
    if (*font) DeleteObject(*font);
  }
  const auto make = [&](int size, int weight, const wchar_t* face) {
    return CreateFontW(-Px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
      CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
  };
  headFont = make(22, FW_NORMAL, L"Microsoft YaHei UI");
  textFont = make(14, FW_NORMAL, L"Segoe UI");
  smallFont = make(12, FW_NORMAL, L"Segoe UI");
}

void TranslationPopup::Show(HWND owner, const dictionary::Translation& translation, const std::wstring& note,
  RECT word, const Palette& palette, UINT newDpi) {
  if (!window) {
    static const ATOM atom = [] {
      WNDCLASSEXW type{sizeof(type)};
      type.style = CS_DROPSHADOW;
      type.lpfnWndProc = Procedure;
      type.hInstance = GetModuleHandleW(nullptr);
      type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
      type.lpszClassName = ClassName;
      return RegisterClassExW(&type);
    }();
    if (!atom) return;
    window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, ClassName, L"", WS_POPUP, 0, 0, 0, 0, owner,
      nullptr, GetModuleHandleW(nullptr), this);
    if (!window) return;
  }
  colors = palette;
  Fonts(newDpi);

  lines.clear();
  for (size_t i = 0; i < translation.words.size(); ++i) {
    const auto& entry = translation.words[i];
    if (i) lines.push_back({Line::Kind::Rule});
    Line head{Line::Kind::Headword};
    head.headword = entry.headword;
    head.pinyin = entry.pinyin;
    lines.push_back(std::move(head));
    std::wstring senses;
    for (const auto& sense : entry.senses) {
      if (!senses.empty()) senses += L"  \x2022  ";
      senses += sense;
    }
    if (senses.size() > MaxSenses) senses = senses.substr(0, MaxSenses) + L"\x2026";
    Line text{Line::Kind::Senses};
    text.text = std::move(senses);
    lines.push_back(std::move(text));
  }
  std::wstring footer = note;
  if (translation.more) {
    if (!footer.empty()) footer += L"\n";
    footer += L"+" + std::to_wstring(translation.more) + L" more";
  }
  if (!footer.empty()) {
    Line line{Line::Kind::Note};
    line.text = std::move(footer);
    lines.push_back(std::move(line));
  }

  const SIZE size = Measure();
  MONITORINFO monitor{sizeof(monitor)};
  GetMonitorInfoW(MonitorFromRect(&word, MONITOR_DEFAULTTONEAREST), &monitor);
  const RECT& work = monitor.rcWork;
  const int width = static_cast<int>(size.cx), height = static_cast<int>(size.cy);
  int x = std::clamp(static_cast<int>(word.left), static_cast<int>(work.left),
    std::max(static_cast<int>(work.left), static_cast<int>(work.right) - width));
  int y = word.bottom + Px(4);
  if (y + height > work.bottom) y = word.top - Px(4) - height;
  y = std::clamp(y, static_cast<int>(work.top), std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - height));
  SetWindowPos(window, HWND_TOP, x, y, size.cx, size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(window, nullptr, FALSE);
}

void TranslationPopup::Hide() {
  if (Visible()) ShowWindow(window, SW_HIDE);
}

SIZE TranslationPopup::Measure() {
  const int pad = Px(10);
  const int maxText = Px(440);
  const HDC dc = GetDC(window);
  int width = Px(140);
  int y = pad;
  for (auto& line : lines) {
    int lineWidth = 0;
    int height = 0;
    switch (line.kind) {
    case Line::Kind::Headword: {
      const auto head = TextSize(dc, headFont, line.headword);
      const auto pinyin = TextSize(dc, textFont, line.pinyin);
      lineWidth = head.cx + (pinyin.cx ? Px(10) + pinyin.cx : 0);
      height = head.cy;
      break;
    }
    case Line::Kind::Senses:
      height = Wrapped(dc, textFont, line.text, maxText, lineWidth) + Px(2);
      break;
    case Line::Kind::Note:
      height = Wrapped(dc, smallFont, line.text, maxText, lineWidth) + Px(2);
      y += Px(4);
      break;
    case Line::Kind::Rule:
      height = Px(9);
      break;
    }
    line.box = {pad, y, pad + lineWidth, y + height};
    width = std::max(width, lineWidth + 2 * pad);
    y += height;
  }
  ReleaseDC(window, dc);
  width = std::min(width, Px(560));
  for (auto& line : lines) line.box.right = width - pad;
  return {width, y + pad};
}

void TranslationPopup::Paint(HDC dc) {
  RECT client;
  GetClientRect(window, &client);
  const COLORREF border = Mix(colors.surface, colors.accent, 45);
  const auto background = CreateSolidBrush(colors.surface);
  FillRect(dc, &client, background);
  DeleteObject(background);
  const auto frame = CreateSolidBrush(border);
  FrameRect(dc, &client, frame);
  SetBkMode(dc, TRANSPARENT);
  const auto old = SelectObject(dc, textFont);
  for (const auto& line : lines) {
    RECT box = line.box;
    switch (line.kind) {
    case Line::Kind::Headword: {
      SelectObject(dc, headFont);
      SetTextColor(dc, colors.title);
      TEXTMETRICW head{};
      GetTextMetricsW(dc, &head);
      DrawTextW(dc, line.headword.c_str(), -1, &box, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      box.left += TextSize(dc, headFont, line.headword).cx;
      SelectObject(dc, textFont);
      TEXTMETRICW text{};
      GetTextMetricsW(dc, &text);
      // Smaller text on the headword's baseline.
      box.top += head.tmAscent - text.tmAscent;
      if (!line.pinyin.empty()) {
        box.left += Px(10);
        SetTextColor(dc, colors.accent);
        DrawTextW(dc, line.pinyin.c_str(), -1, &box, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      }
      break;
    }
    case Line::Kind::Senses:
      SelectObject(dc, textFont);
      SetTextColor(dc, colors.foreground);
      DrawTextW(dc, line.text.c_str(), -1, &box, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
      break;
    case Line::Kind::Note:
      SelectObject(dc, smallFont);
      SetTextColor(dc, colors.muted);
      DrawTextW(dc, line.text.c_str(), -1, &box, DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
      break;
    case Line::Kind::Rule: {
      RECT rule{box.left, (box.top + box.bottom) / 2, box.right, (box.top + box.bottom) / 2 + 1};
      FillRect(dc, &rule, frame);
      break;
    }
    }
  }
  SelectObject(dc, old);
  DeleteObject(frame);
}

LRESULT CALLBACK TranslationPopup::Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_NCCREATE) {
    SetWindowLongPtrW(window, GWLP_USERDATA,
      reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
  }
  auto* popup = reinterpret_cast<TranslationPopup*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  switch (message) {
  case WM_MOUSEACTIVATE:
    return MA_NOACTIVATE;
  case WM_NCHITTEST:
    return HTTRANSPARENT;
  case WM_ERASEBKGND:
    return 1;
  case WM_PAINT: {
    PAINTSTRUCT paint;
    const HDC dc = BeginPaint(window, &paint);
    if (popup) {
      RECT client;
      GetClientRect(window, &client);
      const HDC buffer = CreateCompatibleDC(dc);
      const HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
      const auto oldBitmap = SelectObject(buffer, bitmap);
      popup->Paint(buffer);
      BitBlt(dc, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
      SelectObject(buffer, oldBitmap);
      DeleteObject(bitmap);
      DeleteDC(buffer);
    }
    EndPaint(window, &paint);
    return 0;
  }
  case WM_NCDESTROY:
    if (popup) popup->window = nullptr;
    break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace winmr
