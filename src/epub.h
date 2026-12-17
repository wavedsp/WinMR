/************************************************************************
 *
 *  WinMR - EPUB Books
 *
 *  FILE:      epub.h
 *
 *  PURPOSE:   Reads an EPUB 2 or EPUB 3 book into Markdown, so the reader
 *             shows it like any Markdown file: find, text size, themes,
 *             printing and links all work unchanged.
 *
 *             An EPUB is a ZIP archive (unpacked with zlib) holding XHTML
 *             chapters, pictures and a package file that lists the reading
 *             order. Each chapter's headings, paragraphs, emphasis, lists,
 *             quotes, code, tables, pictures and links become Markdown. Of
 *             the publisher's CSS only fonts apply: simple tag and class
 *             rules and style attributes that set text apart in another
 *             installed font (a quote in KaiTi); the body font, sizes and
 *             colours stay the reader's. The book's own table of
 *             contents (EPUB 3 nav, or the EPUB 2 NCX) is kept for the
 *             contents sidebar. When it lists fewer entries than the book's
 *             own contents pages (pages that are mostly links into the book)
 *             or its styled chapter paragraphs, those fill it in and the
 *             paragraphs they lead to become headings. A picture sized in
 *             em (a rare character drawn as a "gaiji") keeps that size.
 *
 *             Books protected by DRM cannot be read and are reported.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include "document.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace winmr::epub {

bool IsEpubFile(const std::filesystem::path& path);

// One entry of the book's table of contents.
struct Entry {
  std::wstring title;
  unsigned level = 1;     // nesting depth, 1 based
  size_t offset = 0;      // where its target starts in Book::markdown
};

class Archive;

struct Book {
  std::wstring title;               // dc:title, may be empty
  std::string markdown;             // the chapters in reading order, as UTF-8 Markdown
  std::vector<Entry> contents;      // empty when the book has no usable table of contents
  // Links within the book are written as "#epub-N" (LinkPrefix + N);
  // anchors[N] is the Markdown offset the link leads to, or npos when its
  // target is not in the book.
  std::vector<size_t> anchors;
  // Pictures are written as "epub-picture:N" (PicturePrefix + N) and
  // name pictures[N] in the archive.
  std::vector<std::string> pictures;
  // Text the book's CSS sets in another installed font (a quote in KaiTi).
  TextFonts fonts;
  std::shared_ptr<const Archive> archive;

  // The bytes of picture N, empty when it is missing or cannot be unpacked.
  std::vector<unsigned char> Picture(size_t index) const;
};

inline constexpr std::wstring_view LinkPrefix = L"epub-";
inline constexpr std::wstring_view PicturePrefix = L"epub-picture:";

// Both throw std::runtime_error with a message fit for the status line:
// not an EPUB, damaged, protected by DRM, or too large.
Book Read(const std::filesystem::path& path);
Book Parse(std::string bytes);      // the bytes of an .epub file

} // namespace winmr::epub
