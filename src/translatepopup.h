/************************************************************************
 *
 *  WinMR - Translation Popup
 *
 *  FILE:      translatepopup.h
 *
 *  PURPOSE:   The small window that shows a dictionary translation next to
 *             a word of the reader: each word in large type (simplified)
 *             with its pinyin, then its senses. It never takes the focus
 *             or the mouse, so reading and selecting go on underneath.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include "dictionary.h"
#include "reader.h"

#include <windows.h>
#include <string>
#include <vector>

namespace winmr {

class TranslationPopup {
public:
  TranslationPopup() = default;
  TranslationPopup(const TranslationPopup&) = delete;
  TranslationPopup& operator=(const TranslationPopup&) = delete;
  ~TranslationPopup();

  // Shows `translation` below `word` (screen coordinates), or above it when
  // there is no room below. `note` is an extra muted line ("eating → eat",
  // or why there is nothing to show). `dpi` scales the layout.
  void Show(HWND owner, const dictionary::Translation& translation, const std::wstring& note, RECT word,
    const Palette& colors, UINT dpi);
  void Hide();
  bool Visible() const { return window && IsWindowVisible(window); }
  HWND Window() const { return window; }

private:
  struct Line {
    enum class Kind { Headword, Senses, Note, Rule } kind;
    std::wstring headword;
    std::wstring pinyin;
    std::wstring text;
    RECT box{};                    // where it is drawn, client coordinates
  };

  static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
  void Fonts(UINT dpi);
  SIZE Measure();
  void Paint(HDC dc);
  int Px(int value) const { return MulDiv(value, static_cast<int>(dpi), 96); }

  HWND window = nullptr;
  HFONT headFont = nullptr;
  HFONT textFont = nullptr;
  HFONT smallFont = nullptr;
  UINT dpi = 0;
  Palette colors = AyuDark;
  std::vector<Line> lines;
};

} // namespace winmr
