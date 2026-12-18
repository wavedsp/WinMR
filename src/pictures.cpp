/************************************************************************
 *
 *  WinMR - Inline Pictures
 *
 *  FILE:      pictures.cpp
 *
 *  PURPOSE:   Decodes local pictures with WIC into the PNG or JPEG bytes
 *             RichEdit embeds, hex-encoded for RTF. See pictures.h.
 *
 *  Update:    2026.11 Created for WinMR
 *
 ************************************************************************/

#include "pictures.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <cmath>
#include <vector>

namespace winmr {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uintmax_t MaxFileBytes = 32u << 20;   // bigger files are not decoded
constexpr UINT MaxPixels = 2000;                 // wider or taller pictures are shrunk
constexpr size_t MaxCacheBytes = 256u << 20;     // cached hex text before the cache is emptied

std::wstring Lower(std::wstring text) {
  for (auto& c : text) c = static_cast<wchar_t>(std::towlower(c));
  return text;
}

// The file a relative image target names, or empty for anything that is
// not a plain relative or absolute local path.
std::filesystem::path Resolve(const std::filesystem::path& folder, const std::wstring& target) {
  if (target.empty() || target.find(L"://") != std::wstring::npos) return {};
  const auto colon = target.find(L':');
  if (colon != std::wstring::npos && colon != 1) return {};   // data:, mailto:, ...
  auto path = DecodeUrl(target);
  if (const auto cut = path.find_first_of(L"?#"); cut != std::wstring::npos) path.resize(cut);
  if (path.empty()) return {};
  std::filesystem::path file(path);
  if (file.is_relative()) file = folder / file;
  return file.lexically_normal();
}

bool PictureExtension(const std::filesystem::path& file) {
  static const wchar_t* const extensions[] = {L".png", L".jpg", L".jpeg", L".jpe", L".jfif", L".gif",
    L".bmp", L".dib", L".webp", L".tif", L".tiff", L".ico", L".heic", L".heif"};
  const auto extension = Lower(file.extension().wstring());
  return std::any_of(std::begin(extensions), std::end(extensions),
    [&](const wchar_t* known) { return extension == known; });
}

std::string Hex(const BYTE* data, size_t size) {
  static const char digits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(size * 2 + size / 64 + 1);
  for (size_t i = 0; i < size; ++i) {
    hex += digits[data[i] >> 4];
    hex += digits[data[i] & 15];
    if (i % 64 == 63) hex += '\n';
  }
  return hex;
}

// Encodes `source` into an in-memory PNG or JPEG.
bool Encode(IWICImagingFactory* factory, IWICBitmapSource* source, bool jpeg, std::vector<BYTE>& bytes) {
  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> options;
  if (FAILED(encoder->CreateNewFrame(&frame, &options)) || FAILED(frame->Initialize(options.Get()))) return false;
  UINT width = 0, height = 0;
  source->GetSize(&width, &height);
  WICPixelFormatGUID format = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetSize(width, height)) || FAILED(frame->SetPixelFormat(&format))) return false;

  // The encoder may want another pixel layout than the source has.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
      FAILED(frame->WriteSource(converter.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    return false;

  HGLOBAL memory = nullptr;
  if (FAILED(GetHGlobalFromStream(stream.Get(), &memory))) return false;
  STATSTG stat{};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
  const auto* data = static_cast<const BYTE*>(GlobalLock(memory));
  if (!data) return false;
  bytes.assign(data, data + static_cast<size_t>(stat.cbSize.QuadPart));
  GlobalUnlock(memory);
  return true;
}

bool Decode(const std::vector<BYTE>& original, Picture& picture) {
  if (original.empty() || original.size() > MaxFileBytes) return false;
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
    return false;
  ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(original.data()), static_cast<DWORD>(original.size())))) return false;
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
    return false;
  GUID container{};
  decoder->GetContainerFormat(&container);
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return false;   // the first frame of a GIF or TIFF
  UINT width = 0, height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || !width || !height) return false;

  double dpiX = 96, dpiY = 96;
  if (FAILED(frame->GetResolution(&dpiX, &dpiY)) || dpiX <= 0 || dpiY <= 0) dpiX = dpiY = 96;
  UINT newWidth = width, newHeight = height;
  // Small inline glyph pictures (gaiji) are also often marked at 192 DPI.
  // Halving those source dimensions makes their fixed em-sized rendering blurry.
  if (std::max(width, height) >= 512) {
    newWidth = dpiX > 96 ? std::max(1u, static_cast<UINT>(std::lround(width * 96 / dpiX))) : width;
    newHeight = dpiY > 96 ? std::max(1u, static_cast<UINT>(std::lround(height * 96 / dpiY))) : height;
  }
  const UINT limit = std::max(newWidth, newHeight);
  if (limit > MaxPixels) {
    const double ratio = static_cast<double>(MaxPixels) / limit;
    newWidth = std::max(1u, static_cast<UINT>(newWidth * ratio));
    newHeight = std::max(1u, static_cast<UINT>(newHeight * ratio));
  }

  ComPtr<IWICBitmapSource> source = frame;
  bool scaled = false;
  if (newWidth != width || newHeight != height) {
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), newWidth, newHeight, WICBitmapInterpolationModeHighQualityCubic)))
      return false;
    source = scaler;
    width = newWidth;
    height = newHeight;
    scaled = true;
  }

  // RichEdit draws PNG and JPEG; a JPEG it can take as it is, every other
  // format is turned into PNG, which keeps transparency.
  picture.jpeg = container == GUID_ContainerFormatJpeg;
  picture.width = width;
  picture.height = height;
  if (picture.jpeg && !scaled) {
    picture.hex = Hex(original.data(), original.size());
    return true;
  }
  std::vector<BYTE> encoded;
  if (!Encode(factory.Get(), source.Get(), picture.jpeg, encoded)) return false;
  picture.hex = Hex(encoded.data(), encoded.size());
  return true;
}

bool Load(const std::filesystem::path& file, uintmax_t size, Picture& picture) {
  std::ifstream input(file, std::ios::binary);
  std::vector<BYTE> original(static_cast<size_t>(size));
  if (!input.read(reinterpret_cast<char*>(original.data()), static_cast<std::streamsize>(original.size())))
    return false;
  return Decode(original, picture);
}

}

const Picture* PictureCache::Find(const std::filesystem::path& folder, const std::wstring& target) {
  const auto file = Resolve(folder, target);
  if (file.empty() || !PictureExtension(file)) return nullptr;
  std::error_code error;
  const auto size = std::filesystem::file_size(file, error);
  if (error || !size || size > MaxFileBytes) return nullptr;
  const auto modified = std::filesystem::last_write_time(file, error);
  if (error) return nullptr;

  const auto key = Lower(file.wstring());
  if (const auto found = entries.find(key);
      found != entries.end() && found->second.modified == modified && found->second.size == size)
    return found->second.valid ? &found->second.picture : nullptr;

  if (bytes > MaxCacheBytes) {
    entries.clear();
    bytes = 0;
  }
  auto& entry = entries[key];
  bytes -= std::min(bytes, entry.picture.hex.size());
  entry.modified = modified;
  entry.size = size;
  entry.picture = {};
  entry.valid = Load(file, size, entry.picture);
  bytes += entry.picture.hex.size();
  return entry.valid ? &entry.picture : nullptr;
}

const Picture* PictureCache::FindData(const std::wstring& key,
  const std::function<std::vector<unsigned char>()>& read) {
  // A character no file path holds keeps these apart from files.
  const auto name = L'\x1f' + key;
  if (const auto found = entries.find(name); found != entries.end())
    return found->second.valid ? &found->second.picture : nullptr;
  if (bytes > MaxCacheBytes) {
    entries.clear();
    bytes = 0;
  }
  auto& entry = entries[name];
  entry.valid = Decode(read(), entry.picture);
  bytes += entry.picture.hex.size();
  return entry.valid ? &entry.picture : nullptr;
}

} // namespace winmr
