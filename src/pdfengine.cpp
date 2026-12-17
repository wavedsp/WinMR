/************************************************************************
 *
 *  WinMR - PDF Documents
 *
 *  FILE:      pdfengine.cpp
 *
 *  PURPOSE:   Windows.Data.Pdf through C++/WinRT, and the file helpers.
 *
 *             Every function here runs on the PDF worker thread, which is
 *             in the multi-threaded apartment, so WinRT's .get() may block.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "pdfengine.h"

#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>

namespace winmr::pdf {
namespace {

namespace Pdf = winrt::Windows::Data::Pdf;
namespace Imaging = winrt::Windows::Graphics::Imaging;
namespace Streams = winrt::Windows::Storage::Streams;

class WindowsDocument final : public Document {
public:
  explicit WindowsDocument(const std::vector<uint8_t>& bytes) {
    Streams::InMemoryRandomAccessStream stream;
    Streams::DataWriter writer(stream);
    writer.WriteBytes(winrt::array_view<const uint8_t>(bytes.data(), bytes.data() + bytes.size()));
    writer.StoreAsync().get();
    writer.DetachStream();
    stream.Seek(0);
    try {
      document = Pdf::PdfDocument::LoadFromStreamAsync(stream).get();
    } catch (const winrt::hresult_error& error) {
      if (error.code() == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD)) throw Error(Problem::Password, PasswordMessage);
      throw Error(Problem::Damaged, "The file is damaged or is not a PDF.");
    }
    const auto count = document.PageCount();
    if (!count) throw Error(Problem::Damaged, "The PDF has no pages it can show.");
    pages.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      // Size is in 1/96 inch with the rotation applied; points are 1/72.
      const auto size = document.GetPage(i).Size();
      if (size.Width <= 0 || size.Height <= 0) pages.push_back({612, 792});
      else pages.push_back({size.Width * 72.0 / 96.0, size.Height * 72.0 / 96.0});
    }
  }

  Bitmap Render(int page, int width, int height) override {
    if (page < 0 || page >= static_cast<int>(pages.size()) || width <= 0 || height <= 0)
      throw std::runtime_error("Invalid page or size.");
    try {
      // The destination size is in DIPs, which Windows multiplies by the
      // display scale it assumes for this process. Ask for the size that
      // comes out right (the factor is learnt from the first render) and
      // let the decoder resize whatever rounding is left.
      Streams::InMemoryRandomAccessStream stream;
      Pdf::PdfPageRenderOptions options;
      options.DestinationWidth(static_cast<uint32_t>(std::max(1L, std::lround(width / scale))));
      options.DestinationHeight(static_cast<uint32_t>(std::max(1L, std::lround(height / scale))));
      options.BackgroundColor(winrt::Windows::UI::Color{255, 255, 255, 255});
      // BMP needs no compression, so encoding and decoding stay cheap.
      options.BitmapEncoderId(Imaging::BitmapEncoder::BmpEncoderId());
      const auto loaded = document.GetPage(static_cast<uint32_t>(page));
      loaded.RenderToStreamAsync(stream, options).get();
      loaded.Close();
      stream.Seek(0);
      const auto decoder = Imaging::BitmapDecoder::CreateAsync(Imaging::BitmapDecoder::BmpDecoderId(), stream).get();
      if (!decoder.PixelWidth() || !decoder.PixelHeight()) throw std::runtime_error("Windows rendered an empty page.");
      scale = static_cast<double>(decoder.PixelWidth()) / options.DestinationWidth();
      Imaging::BitmapTransform transform;
      if (decoder.PixelWidth() != static_cast<uint32_t>(width) || decoder.PixelHeight() != static_cast<uint32_t>(height)) {
        transform.ScaledWidth(static_cast<uint32_t>(width));
        transform.ScaledHeight(static_cast<uint32_t>(height));
        transform.InterpolationMode(Imaging::BitmapInterpolationMode::Fant);
      }
      const auto data = decoder.GetPixelDataAsync(Imaging::BitmapPixelFormat::Bgra8, Imaging::BitmapAlphaMode::Ignore,
        transform, Imaging::ExifOrientationMode::IgnoreExifOrientation,
        Imaging::ColorManagementMode::DoNotColorManage).get();
      const auto pixels = data.DetachPixelData();
      Bitmap result{width, height, std::vector<uint8_t>(pixels.begin(), pixels.end())};
      if (result.pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4)
        throw std::runtime_error("Windows returned an incomplete page bitmap.");
      return result;
    } catch (const winrt::hresult_error& error) {
      char code[16]{};
      snprintf(code, sizeof(code), "%08X", static_cast<uint32_t>(error.code().value));
      throw std::runtime_error(std::string("Windows could not render the page (HRESULT 0x") + code + ").");
    }
  }

private:
  Pdf::PdfDocument document{nullptr};
  double scale = 1.0;   // rendered pixels per requested DIP
};

} // namespace

std::unique_ptr<Document> OpenDocument(const std::vector<uint8_t>& bytes) {
  try {
    return std::make_unique<WindowsDocument>(bytes);
  } catch (const winrt::hresult_error& error) {
    if (error.code() == REGDB_E_CLASSNOTREG)
      throw Error(Problem::Unsupported, "This version of Windows cannot show PDF files.");
    throw Error(Problem::Damaged, "The file is damaged or is not a PDF.");
  }
}

bool HasPdfExtension(const std::filesystem::path& path) {
  auto extension = path.extension().wstring();
  std::transform(extension.begin(), extension.end(), extension.begin(),
    [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return extension == L".pdf";
}

bool HasPdfSignature(std::string_view head) {
  // Some writers put junk before the header, so it may start any line of the
  // first 1024 bytes; text that merely mentions it mid-line is not a PDF.
  head = head.substr(0, 1024);
  for (size_t at = head.find("%PDF-"); at != std::string_view::npos; at = head.find("%PDF-", at + 1)) {
    const bool lineStart = at == 0 || head[at - 1] == '\n' || head[at - 1] == '\r';
    if (lineStart && at + 5 < head.size() && head[at + 5] >= '0' && head[at + 5] <= '9') return true;
  }
  return false;
}

bool IsPdfFile(const std::filesystem::path& path) {
  if (HasPdfExtension(path)) return true;
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  char head[1024]{};
  DWORD read = 0;
  const BOOL ok = ReadFile(file, head, sizeof(head), &read, nullptr);
  CloseHandle(file);
  return ok && HasPdfSignature(std::string_view(head, read));
}

std::vector<uint8_t> ReadPdfFile(const std::filesystem::path& path) {
  // Other programs may keep writing or replace the file while it is open.
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (file == INVALID_HANDLE_VALUE) throw Error(Problem::Unreadable, "The file cannot be opened.");
  struct Closer {
    HANDLE handle;
    ~Closer() { CloseHandle(handle); }
  } closer{file};
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file, &size)) throw Error(Problem::Unreadable, "The file cannot be read.");
  if (static_cast<uintmax_t>(size.QuadPart) > MaxPdfBytes)
    throw Error(Problem::TooLarge, "The PDF is larger than 512 MB.");
  std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart));
  size_t done = 0;
  while (done < bytes.size()) {
    const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 16u * 1024 * 1024));
    DWORD read = 0;
    if (!ReadFile(file, bytes.data() + done, chunk, &read, nullptr) || !read)
      throw Error(Problem::Unreadable, "The file cannot be read.");
    done += read;
  }
  return bytes;
}

} // namespace winmr::pdf
