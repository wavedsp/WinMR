/************************************************************************
 *
 *  WinMR - PDF Unit Test
 *
 *  FILE:      pdf_test.cpp
 *
 *  PURPOSE:   Opens and renders the PDFs in test/data with
 *             Windows.Data.Pdf. Checks page counts and sizes, real
 *             pixels, the password and damaged messages, a Unicode file
 *             name and the PDF detection rules. Reads the bookmarks of
 *             bookmarks.pdf with PDFio.
 *
 *             Run by CTest as pdf_rendering (build.ps1 -Test). Like the
 *             viewer, it does all PDF work in the multi-threaded
 *             apartment.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "pdfengine.h"
#include <windows.h>
#include <winrt/base.h>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace winmr::pdf;

void Check(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

bool Near(double a, double b) { return std::abs(a - b) < 0.6; }

// The pixel at (x, y) of a page rendered top row first.
const uint8_t* Pixel(const Bitmap& bitmap, int x, int y) {
  return bitmap.pixels.data() + (static_cast<size_t>(y) * bitmap.width + x) * 4;
}

void CheckDocuments(const fs::path& data) {
  auto document = OpenDocument(ReadPdfFile(data / L"pages.pdf"));
  const auto& pages = document->Pages();
  Check(pages.size() == 5, "pages.pdf should have 5 pages");
  const double sizes[5][2] = {{612, 792}, {595, 842}, {792, 612}, {300, 400}, {612, 1008}};
  for (size_t i = 0; i < 5; ++i)
    Check(Near(pages[i].width, sizes[i][0]) && Near(pages[i].height, sizes[i][1]), "wrong page size");

  // Page 4 is 300 x 400 points; at one pixel per point the blue square
  // covers x 36-136 and, counted from the top, y 264-364.
  const auto bitmap = document->Render(3, 300, 400);
  Check(bitmap.width == 300 && bitmap.height == 400 && bitmap.pixels.size() == 300u * 400 * 4, "bad bitmap size");
  const auto* blue = Pixel(bitmap, 86, 314);
  Check(blue[0] > 150 && blue[1] > 70 && blue[1] < 140 && blue[2] < 90, "the blue square is missing");
  const auto* white = Pixel(bitmap, 200, 200);
  Check(white[0] > 240 && white[1] > 240 && white[2] > 240, "the page background is not white");
  Check(blue[3] == 255 && white[3] == 255, "the bitmap is not opaque");

  // A larger render, as at high DPI and zoom.
  const auto large = document->Render(0, 1224, 1584);
  Check(large.width == 1224 && large.height == 1584, "bad large bitmap");

  try {
    OpenDocument(ReadPdfFile(data / L"password.pdf"));
    Check(false, "password.pdf opened without a password");
  } catch (const Error& error) {
    Check(error.problem == Problem::Password, "password.pdf not reported as password protected");
    Check(std::string(error.what()) == PasswordMessage, "wrong password message");
  }
  try {
    OpenDocument(ReadPdfFile(data / L"damaged.pdf"));
    Check(false, "damaged.pdf opened");
  } catch (const Error& error) {
    Check(error.problem == Problem::Damaged, "damaged.pdf not reported as damaged");
  }
}

struct Expected {
  const char* title;
  unsigned level;
  int page;
};

// The outline of bookmarks.pdf, written by make_test_pdfs.py. The /Next
// link of the last bookmark loops back to the first and must be ignored.
const Expected OUTLINE_EXPECTED[] = {
    {"Introduction", 1, 0},                                                      // explicit destination
    {"Kapitel 1 \xe2\x80\x93 \xc3\x9c" "ber \xe4\xb8\xad\xe6\x96\x87", 1, 1}, // UTF-16 title, GoTo action
    {"Section 1.1", 2, 2},                                                       // name tree, string object
    {"De\xef\xac\x81nition of terms", 2, 3},                                  // PDFDocEncoding, old /Dests
    {"Appendix", 1, 4},                                                          // string object title, page number
    {"No target", 1, -1},
};

void CheckOutline(const std::vector<OutlineItem>& outline, const std::string& name) {
  Check(outline.size() == std::size(OUTLINE_EXPECTED), name + ": wrong number of bookmarks");
  for (size_t i = 0; i < outline.size(); ++i) {
    const auto& want = OUTLINE_EXPECTED[i];
    Check(outline[i].title == want.title, name + ": wrong title of bookmark " + std::to_string(i + 1));
    Check(outline[i].level == want.level, name + ": wrong level of bookmark " + std::to_string(i + 1));
    Check(outline[i].page == want.page, name + ": wrong page of bookmark " + std::to_string(i + 1));
  }
}

void CheckOutlines(const fs::path& data) {
  CheckOutline(ReadOutline(data / L"bookmarks.pdf"), "bookmarks.pdf");
  Check(OpenDocument(ReadPdfFile(data / L"bookmarks.pdf"))->Pages().size() == 5, "bookmarks.pdf should have 5 pages");
  Check(ReadOutline(data / L"pages.pdf").empty(), "pages.pdf has bookmarks");
  Check(ReadOutline(data / L"damaged.pdf").empty(), "damaged.pdf has bookmarks");
  Check(ReadOutline(data / L"missing.pdf").empty(), "a missing file has bookmarks");
}

void Run() {
  const fs::path data = fs::path(WINMR_TEST_DATA);

  Check(HasPdfExtension(L"a.PDF") && HasPdfExtension(L"b.pdf") && !HasPdfExtension(L"c.md"), "extension check");
  Check(HasPdfSignature("%PDF-1.7\n") && HasPdfSignature("junk\r\n%PDF-1.4") && !HasPdfSignature("# Title"), "signature check");
  Check(!HasPdfSignature("# Notes\n\nFiles starting with `%PDF-` open as PDF.\n") && !HasPdfSignature("%PDF-\n"), "signature mentioned in text accepted");
  Check(!HasPdfSignature(std::string(1100, ' ') + "%PDF-1.4"), "signature beyond 1024 bytes accepted");

  // A Unicode name, and a PDF without the extension, are both found.
  const fs::path folder = fs::temp_directory_path() / L"winmr-pdf-test-\u00e9\u4e2d";
  fs::create_directories(folder);
  const fs::path unicode = folder / L"\u0420\u0443\u0441\u0441\u043a\u0438\u0439 \u6587\u6863.pdf";
  const fs::path bare = folder / L"no-extension";
  fs::copy_file(data / L"pages.pdf", unicode, fs::copy_options::overwrite_existing);
  fs::copy_file(data / L"pages.pdf", bare, fs::copy_options::overwrite_existing);
  const fs::path marked = folder / L"\u0417\u0430\u043a\u043b\u0430\u0434\u043a\u0438 \u4e66\u7b7e.pdf";
  fs::copy_file(data / L"bookmarks.pdf", marked, fs::copy_options::overwrite_existing);
  const bool found = IsPdfFile(unicode) && IsPdfFile(bare) && !IsPdfFile(data / L"make_test_pdfs.py");
  const auto bytes = ReadPdfFile(unicode);
  const auto unicodeOutline = ReadOutline(marked);
  fs::remove_all(folder);
  CheckOutline(unicodeOutline, "ReadOutline on a Unicode path");
  Check(found, "IsPdfFile");
  Check(bytes.size() == fs::file_size(data / L"pages.pdf"), "ReadPdfFile on a Unicode path");
  try {
    ReadPdfFile(data / L"missing.pdf");
    Check(false, "a missing file was read");
  } catch (const Error& error) {
    Check(error.problem == Problem::Unreadable, "missing file not reported as unreadable");
  }

  CheckDocuments(data);
  CheckOutlines(data);
}

} // namespace

int main() {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  int result = 0;
  try {
    Run();
    std::cout << "PDF tests passed\n";
  } catch (const std::exception& error) {
    std::cerr << "FAILED: " << error.what() << "\n";
    result = 1;
  }
  winrt::uninit_apartment();
  return result;
}