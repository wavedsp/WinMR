/************************************************************************
 *
 *  WinMR - RichEdit Reader
 *
 *  FILE:      reader.h
 *
 *  PURPOSE:   What the WinMR window and the Total Commander Lister plugin
 *             share around the read-only RichEdit reader: the Ayu palettes,
 *             streaming a rendered document in, and finding where RichEdit
 *             actually put its headings and links.
 *
 *  Update:    2026.12 Split out of main.cpp for the Lister plugin
 *
 ************************************************************************/

#pragma once

#include "document.h"

#include <windows.h>
#include <filesystem>
#include <string>

namespace winmr {

// MarkText's Ayu themes. `title` is the H1 orange, used for the About title.
struct Palette {
  Theme theme;
  const wchar_t* name;
  bool dark;
  COLORREF background;             // reader page
  COLORREF sidebar;                // tab strip, contents, status line
  COLORREF surface;                // active tab, buttons, find box
  COLORREF foreground;
  COLORREF muted;
  COLORREF accent;
  COLORREF title;
};

constexpr Palette AyuDark{Theme::AyuDark, L"Ayu Dark", true,
  RGB(10, 14, 20), RGB(7, 10, 14), RGB(19, 23, 33), RGB(179, 177, 173),
  RGB(98, 106, 115), RGB(57, 186, 230), RGB(255, 143, 64)};
constexpr Palette AyuLight{Theme::AyuLight, L"Ayu Light", false,
  RGB(250, 250, 250), RGB(245, 245, 245), RGB(231, 232, 233), RGB(87, 95, 102),
  RGB(134, 140, 145), RGB(57, 158, 230), RGB(250, 141, 62)};

// The text exactly as RichEdit stores it, table row and cell marks and
// picture characters included, so that character positions agree with
// EM_EXSETSEL.
std::wstring RichText(HWND view);

// Replaces the control's content with `rtf`. Throws when RichEdit rejects it.
void StreamRtf(HWND view, const std::string& rtf);

// Streams `document` into a read-only RichEdit reader, then records where
// RichEdit placed each heading and link and marks the links clickable
// (CFE_LINK, so every click arrives as EN_LINK and RichEdit never launches
// anything itself). Leaves the selection at the start; the caller owns
// WM_SETREDRAW and the scroll position.
void ShowDocument(HWND reader, Document& document);

// What a clicked link should do. A document can come from anywhere, so a
// link is never handed to the shell blindly: only web and mail links go out
// to the browser. Anything else must be a path relative to the document (or
// a drive path); Markdown, PDF and EPUB are shown, a picture opens in the default
// viewer, and everything else, executables and other URL schemes included,
// is ignored.
struct LinkAction {
  enum class Kind { Ignore, Anchor, Web, Markdown, Pdf, Book, Picture };
  Kind kind = Kind::Ignore;
  std::wstring slug;               // Anchor: the heading slug, %XX decoded
  std::filesystem::path path;      // Markdown, Pdf, Book, Picture: the file
  std::wstring fragment;           // Markdown: "#slug" to jump to once shown, or empty
};
LinkAction ResolveLink(const std::filesystem::path& document, const std::wstring& target);

// `label` cut to fit `available` pixels in the font selected into `dc`,
// ending in an ellipsis. For the contents tree, which has no horizontal
// scroll and would otherwise cut a title off mid-letter.
std::wstring FitText(HDC dc, const std::wstring& label, int available);

} // namespace winmr
