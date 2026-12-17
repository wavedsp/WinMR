/************************************************************************
 *
 *  WinMR - PDF Documents
 *
 *  FILE:      pdfengine.h
 *
 *  PURPOSE:   Opens PDF files and renders their pages to bitmaps through
 *             Windows.Data.Pdf, which every Windows 10 and 11 has, so no
 *             extra DLL is needed.
 *
 *             Windows.Data.Pdf is asynchronous and must not block the UI
 *             thread. One worker thread (pdfview.cpp) opens the documents,
 *             renders and destroys them again. That thread must have joined
 *             the multi-threaded COM apartment before OpenDocument is
 *             called.
 *
 *             The bookmarks (outline) are read separately by PDFio, which
 *             is compiled in (pdfoutline.cpp), because Windows.Data.Pdf
 *             does not expose them.
 *
 *             No window dependency, so it is unit tested on its own.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace winmr::pdf {

// Why a file could not be opened; each has its own message for the user.
enum class Problem { Unreadable, TooLarge, Password, Damaged, Unsupported };

// The user-facing message is what() (UTF-8), ready for the status line.
class Error : public std::runtime_error {
public:
  Error(Problem problem, const std::string& message) : std::runtime_error(message), problem(problem) {}
  Problem problem;
};

// The fixed text for a password-protected file, shared by all ports.
inline constexpr const char* PasswordMessage =
  "This PDF is password protected; password-protected PDFs are not supported yet.";

// Files are read into memory whole, so the size is capped.
inline constexpr uintmax_t MaxPdfBytes = 512ull * 1024 * 1024;

// Page size in points (1/72 inch), with the page's rotation applied.
struct PageSize {
  double width = 0;
  double height = 0;
};

// 32-bit BGRA pixels, top row first, no padding, fully opaque.
struct Bitmap {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> pixels;
};

class Document {
public:
  virtual ~Document() = default;
  // Collected when the document is opened.
  const std::vector<PageSize>& Pages() const { return pages; }
  // `width` x `height` pixels on a white background; throws on failure.
  virtual Bitmap Render(int page, int width, int height) = 0;
protected:
  std::vector<PageSize> pages;
};

// Takes the whole file; throws Error (Password, Damaged, Unsupported).
std::unique_ptr<Document> OpenDocument(const std::vector<uint8_t>& bytes);

// One bookmark, in document order; children follow their parent.
struct OutlineItem {
  std::string title;     // UTF-8, never empty
  unsigned level = 1;    // 1 for a top-level bookmark
  int page = -1;         // 0-based target page, -1 when it has none
};

// Bookmarks beyond these limits are left out.
inline constexpr size_t MaxOutlineItems = 10000;
inline constexpr unsigned MaxOutlineDepth = 32;

// The bookmarks of the PDF at `path`. A file without bookmarks, or one PDFio
// cannot read, gives an empty list; it never throws. Unicode paths work.
std::vector<OutlineItem> ReadOutline(const std::filesystem::path& path);

// True for a ".pdf" name (any case).
bool HasPdfExtension(const std::filesystem::path& path);

// True when "%PDF-<digit>" starts a line in the first 1024 bytes.
bool HasPdfSignature(std::string_view head);

// A file to show as PDF: by extension, or by its signature whatever its name.
bool IsPdfFile(const std::filesystem::path& path);

// The whole file; throws Error (Unreadable, TooLarge). Unicode paths work.
std::vector<uint8_t> ReadPdfFile(const std::filesystem::path& path);

} // namespace winmr::pdf
