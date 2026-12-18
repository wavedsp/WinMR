/************************************************************************
 *
 *  WinMR - Book Converter
 *
 *  FILE:      convert.cpp
 *
 *  PURPOSE:   WinMR-convert.exe, a console tool that converts the .txt
 *             and .epub books in a folder to Markdown (.md) files beside
 *             them, for WinMR or any other Markdown viewer.
 *
 *             Text is decoded as WinMR reads it (UTF-8, UTF-16, GB18030)
 *             and its chapters are found from the whole book: chapter
 *             lines, the titles of a contents list where they come again,
 *             and series of lines numbered 1, 2, 3 (PlainTextToMarkdown).
 *             EPUB books are converted as WinMR shows them; their pictures
 *             go to a "<name>.images" folder, links within the book lead
 *             to anchors, and the table of contents becomes headings.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "document.h"
#include "epub.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

constexpr UINT ConvertedMaxPixels = 1600;

bool PngResolution(const std::vector<unsigned char>& bytes, double& dpiX, double& dpiY) {
  if (bytes.size() < 33 || bytes[0] != 0x89 || bytes[1] != 'P' || bytes[2] != 'N' || bytes[3] != 'G')
    return false;
  for (size_t at = 8; at + 12 <= bytes.size();) {
    uint32_t length = (static_cast<uint32_t>(bytes[at]) << 24) |
      (static_cast<uint32_t>(bytes[at + 1]) << 16) |
      (static_cast<uint32_t>(bytes[at + 2]) << 8) | bytes[at + 3];
    if (at + 12 + length > bytes.size()) return false;
    if (bytes[at + 4] == 'p' && bytes[at + 5] == 'H' && bytes[at + 6] == 'Y' &&
        bytes[at + 7] == 's' && length >= 9 && bytes[at + 16] == 1) {
      const uint32_t ppmX = (static_cast<uint32_t>(bytes[at + 8]) << 24) |
        (static_cast<uint32_t>(bytes[at + 9]) << 16) |
        (static_cast<uint32_t>(bytes[at + 10]) << 8) | bytes[at + 11];
      const uint32_t ppmY = (static_cast<uint32_t>(bytes[at + 12]) << 24) |
        (static_cast<uint32_t>(bytes[at + 13]) << 16) |
        (static_cast<uint32_t>(bytes[at + 14]) << 8) | bytes[at + 15];
      if (ppmX && ppmY) {
        dpiX = ppmX * 0.0254;
        dpiY = ppmY * 0.0254;
        return true;
      }
    }
    at += 12 + length;
  }
  return false;
}

std::vector<BYTE> ScalePicture(const std::vector<unsigned char>& original) {
  if (original.empty()) return {};
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory)))) return {};
  ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(original.data()),
                                          static_cast<DWORD>(original.size())))) return {};
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
    return {};
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return {};
  UINT width = 0, height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || !width || !height) return {};

  double dpiX = 96, dpiY = 96;
  if (FAILED(frame->GetResolution(&dpiX, &dpiY)) || dpiX <= 0 || dpiY <= 0) dpiX = dpiY = 96;
  PngResolution(original, dpiX, dpiY);
  UINT targetWidth = width, targetHeight = height;
  // Keep small inline glyph pictures (gaiji) at their source resolution.
  // DPI-normalizing them before em-title sizing makes them unnecessarily blurry.
  if (std::max(width, height) >= 512) {
    targetWidth = dpiX > 96 ? std::max(1u, static_cast<UINT>(std::lround(width * 96 / dpiX))) : width;
    targetHeight = dpiY > 96 ? std::max(1u, static_cast<UINT>(std::lround(height * 96 / dpiY))) : height;
  }
  const UINT limit = std::max(targetWidth, targetHeight);
  if (limit > ConvertedMaxPixels) {
    const double ratio = static_cast<double>(ConvertedMaxPixels) / limit;
    targetWidth = std::max(1u, static_cast<UINT>(targetWidth * ratio));
    targetHeight = std::max(1u, static_cast<UINT>(targetHeight * ratio));
  }
  if (targetWidth >= width && targetHeight >= height) return {};

  GUID container{};
  decoder->GetContainerFormat(&container);
  const bool jpeg = container == GUID_ContainerFormatJpeg;
  ComPtr<IWICBitmapSource> source = frame;
  if (targetWidth != width || targetHeight != height) {
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), targetWidth, targetHeight, WICBitmapInterpolationModeHighQualityCubic)))
      return {};
    source = scaler;
  }

  ComPtr<IStream> output;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &output))) return {};
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng,
                                    nullptr, &encoder)) ||
      FAILED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache))) return {};
  ComPtr<IWICBitmapFrameEncode> encoded;
  ComPtr<IPropertyBag2> properties;
  if (FAILED(encoder->CreateNewFrame(&encoded, &properties)) ||
      FAILED(encoded->Initialize(properties.Get())) ||
      FAILED(encoded->SetSize(targetWidth, targetHeight)) ||
      FAILED(encoded->SetResolution(96, 96))) return {};
  const GUID pixelFormat = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
  GUID selected = pixelFormat;
  if (FAILED(encoded->SetPixelFormat(&selected))) return {};
  if (selected != pixelFormat) return {};

  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(source.Get(), pixelFormat, WICBitmapDitherTypeNone,
                                    nullptr, 0, WICBitmapPaletteTypeCustom)) ||
      FAILED(encoded->WriteSource(converter.Get(), nullptr)) ||
      FAILED(encoded->Commit()) ||
      FAILED(encoder->Commit())) return {};

  HGLOBAL memory = nullptr;
  if (FAILED(GetHGlobalFromStream(output.Get(), &memory)) || !memory) return {};
  const auto* data = static_cast<const BYTE*>(GlobalLock(memory));
  if (!data) return {};
  const SIZE_T size = GlobalSize(memory);
  std::vector<BYTE> result(data, data + size);
  GlobalUnlock(memory);
  return result;
}

void Print(const std::wstring& text) {
  const auto bytes = winmr::ToUtf8(text + L"\n");
  fwrite(bytes.data(), 1, bytes.size(), stdout);
  fflush(stdout);
}

std::wstring Lower(std::wstring text) {
  for (auto& ch : text) ch = static_cast<wchar_t>(std::towlower(ch));
  return text;
}

bool IsBook(const fs::path& path) {
  const auto extension = Lower(path.extension().wstring());
  return extension == L".txt" || extension == L".epub";
}

void WriteFile(const fs::path& path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  file.close();
  if (!file) throw std::runtime_error("Cannot write " + winmr::ToUtf8(path.wstring()) + ".");
}

std::string Escape(std::string_view text) {
  std::string result;
  for (const char ch : text) {
    if (std::string_view("\\`*_[]<>|~&#").find(ch) != std::string_view::npos) result += '\\';
    result += ch;
  }
  return result;
}

size_t Headings(std::string_view markdown) {
  size_t count = 0;
  for (size_t at = 0; at < markdown.size();) {
    if (markdown[at] == '#') {
      size_t hashes = 0;
      while (at + hashes < markdown.size() && markdown[at + hashes] == '#') ++hashes;
      if (hashes <= 6 && at + hashes < markdown.size() && markdown[at + hashes] == ' ') ++count;
    }
    const auto end = markdown.find('\n', at);
    if (end == std::string_view::npos) break;
    at = end + 1;
  }
  return count;
}

std::string ConvertText(const fs::path& path) {
  auto encoding = winmr::Encoding::Unknown;
  return winmr::PlainTextToMarkdown(winmr::ReadMarkdown(path, encoding), path.stem().wstring());
}

std::string ConvertEpub(const fs::path& path, const fs::path& target, size_t& pictures) {
  auto book = winmr::epub::Read(path);
  auto& markdown = book.markdown;
  const auto lineStart = [&](size_t offset) {
    offset = std::min(offset, markdown.size());
    while (offset && markdown[offset - 1] != '\n') --offset;
    return offset;
  };

  // Headings for the entries of its table of contents that do not lead to
  // one. Raw HTML anchors are omitted: WinMR's Markdown reader disables HTML.
  std::vector<std::pair<size_t, std::string>> inserts;
  std::set<size_t> headed;
  for (const auto& entry : book.contents) {
    const size_t at = lineStart(entry.offset);
    if (at >= markdown.size() || markdown[at] == '#' || !headed.insert(at).second) continue;
    const auto title = winmr::ToUtf8(entry.title);
    if (title.empty()) continue;
    const std::string hashes(std::min(entry.level, 6u), '#');
    const auto end = markdown.find('\n', at);
    if (markdown.substr(at, end == std::string::npos ? std::string::npos : end - at) == Escape(title))
      inserts.emplace_back(at, hashes + " ");
    else
      inserts.emplace_back(at, hashes + " " + Escape(title) + "\n\n");
  }
  std::stable_sort(inserts.begin(), inserts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (auto it = inserts.rbegin(); it != inserts.rend(); ++it) markdown.insert(it->first, it->second);

  // Pictures go to "<name>.images\N-file.ext"; the size a picture standing
  // for a character is drawn at ("em:WxH") is WinMR's own and goes.
  const auto folderName = target.stem().wstring() + L".images";
  const auto folder = target.parent_path() / folderName;
  std::vector<std::wstring> files(book.pictures.size());
  pictures = 0;
  for (size_t i = 0; i < book.pictures.size(); ++i) {
    auto bytes = book.Picture(i);
    if (bytes.empty()) continue;
    const auto scaled = ScalePicture(bytes);
    if (!scaled.empty()) bytes = scaled;
    std::wstring name;
    try { name = fs::path(winmr::FromUtf8(book.pictures[i])).filename().wstring(); } catch (const std::exception&) {}
    if (name.empty()) name = L"picture";
    if (!scaled.empty()) {
      const bool jpeg = [&] {
        const auto lower = Lower(name);
        return lower.ends_with(L".jpg") || lower.ends_with(L".jpeg");
      }();
      name = fs::path(name).replace_extension(jpeg ? L".jpg" : L".png").wstring();
    }
    files[i] = std::to_wstring(i) + L"-" + name;
    fs::create_directories(folder);
    WriteFile(folder / files[i],
              std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    ++pictures;
  }
  const auto pictureTag = "<" + winmr::ToUtf8(winmr::epub::PicturePrefix);
  std::string result;
  size_t copied = 0;
  for (size_t at = markdown.find(pictureTag); at != std::string::npos; at = markdown.find(pictureTag, at + 1)) {
    const auto close = markdown.find('>', at);
    if (close == std::string::npos) break;
    const auto index = static_cast<size_t>(atoll(markdown.c_str() + at + pictureTag.size()));
    result.append(markdown, copied, at - copied);
    const auto& file = index < files.size() ? files[index] : std::wstring();
    result += "<" + winmr::ToUtf8(file.empty() ? L"missing" : folderName + L"/" + file) + ">";
    copied = close + 1;
  }
  result.append(markdown, copied, std::string::npos);

  // A book made from plain text may have chapter lines that are no headings.
  result = winmr::AddParagraphChapters(std::move(result));
  if (!result.ends_with('\n')) result += '\n';
  return result;
}

constexpr const wchar_t* Usage =
  L"WinMR-convert - converts the .txt and .epub books in a folder to Markdown.\n"
  L"\n"
  L"Usage: WinMR-convert [-r] [-f] [folder or file ...]\n"
  L"\n"
  L"  Each book gets a <name>.md beside it (and a <name>.images folder for the\n"
  L"  pictures of an EPUB). The current folder is converted by default.\n"
  L"  -r  also the folders below\n"
  L"  -f  convert again, replacing an existing .md\n";

} // namespace

int wmain(int argc, wchar_t** argv) {
  SetConsoleOutputCP(CP_UTF8);
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  bool recurse = false, force = false;
  std::vector<fs::path> inputs;
  for (int i = 1; i < argc; ++i) {
    const auto arg = Lower(argv[i]);
    if (arg == L"-r" || arg == L"/r" || arg == L"--recurse") recurse = true;
    else if (arg == L"-f" || arg == L"/f" || arg == L"--force") force = true;
    else if (arg == L"-h" || arg == L"/?" || arg == L"--help" || arg == L"-?") { Print(Usage); return 0; }
    else if (arg.starts_with(L"-")) { Print(L"Unknown option " + std::wstring(argv[i]) + L".\n\n" + Usage); return 2; }
    else inputs.emplace_back(argv[i]);
  }
  if (inputs.empty()) inputs.emplace_back(L".");

  std::vector<fs::path> books;
  for (const auto& input : inputs) {
    std::error_code error;
    if (fs::is_directory(input, error)) {
      const auto add = [&](const fs::directory_entry& entry) {
        if (entry.is_regular_file(error) && IsBook(entry.path())) books.push_back(entry.path());
      };
      if (recurse) for (const auto& entry : fs::recursive_directory_iterator(input, error)) add(entry);
      else for (const auto& entry : fs::directory_iterator(input, error)) add(entry);
    } else if (fs::is_regular_file(input, error) && IsBook(input)) {
      books.push_back(input);
    } else {
      Print(L"Not a folder, .txt or .epub file: " + input.wstring());
      return 2;
    }
  }
  std::sort(books.begin(), books.end());
  if (books.empty()) { if (SUCCEEDED(com)) CoUninitialize(); Print(L"No .txt or .epub books found."); return 0; }

  size_t converted = 0, skipped = 0, failed = 0;
  std::set<fs::path> written;
  for (const auto& book : books) {
    const auto target = fs::path(book).replace_extension(L".md");
    if (written.contains(target)) {
      Print(L"Skipped " + book.wstring() + L": " + target.filename().wstring() + L" was just written from another book.");
      ++skipped;
      continue;
    }
    std::error_code error;
    if (!force && fs::exists(target, error)) {
      Print(L"Skipped " + book.wstring() + L": " + target.filename().wstring() + L" exists (-f converts again).");
      ++skipped;
      continue;
    }
    try {
      size_t pictures = 0;
      const bool epub = Lower(book.extension().wstring()) == L".epub";
      const auto markdown = epub ? ConvertEpub(book, target, pictures) : ConvertText(book);
      WriteFile(target, markdown);
      written.insert(target);
      auto line = L"Converted " + book.wstring() + L" to " + target.filename().wstring() + L" (" +
        std::to_wstring(Headings(markdown)) + L" headings";
      if (pictures) line += L", " + std::to_wstring(pictures) + L" pictures";
      Print(line + L").");
      ++converted;
    } catch (const std::exception& error) {
      std::wstring message;
      try { message = winmr::FromUtf8(error.what()); } catch (const std::exception&) { message = L"conversion failed"; }
      Print(L"Failed " + book.wstring() + L": " + message);
      ++failed;
    }
  }
  Print(std::to_wstring(converted) + L" converted, " + std::to_wstring(skipped) + L" skipped, " +
    std::to_wstring(failed) + L" failed.");
  if (SUCCEEDED(com)) CoUninitialize();
  return failed ? 1 : 0;
}
