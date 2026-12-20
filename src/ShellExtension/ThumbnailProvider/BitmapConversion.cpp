#include "BitmapConversion.h"
#include <algorithm>
#include <cstdint>

namespace wpv::shell {

Result<HBITMAP> CreateWaveformBitmap(const audio::WaveformData& waveform, unsigned width) {
  if (width == 0 || width > kMaxThumbnailWidth) {
    return Result<HBITMAP>::Error("Invalid bitmap dimensions");
  }
  if (waveform.points.empty()) return Result<HBITMAP>::Error("Waveform has no points");

  // Audio has no intrinsic page or frame dimensions. Explorer bottom-aligns
  // rectangular thumbnails on first extraction and can stretch them on reuse.
  // Use one square icon layout at every resolution, with zero at its centre.
  const auto height = width;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = static_cast<LONG>(width);
  info.bmiHeader.biHeight = -static_cast<LONG>(height);
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  void* dibBits = nullptr;
  HBITMAP hbitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &dibBits, nullptr, 0);
  if (hbitmap == nullptr || dibBits == nullptr) {
    if (hbitmap) DeleteObject(hbitmap);
    return Result<HBITMAP>::Error("CreateDIBSection failed");
  }

  const std::span pixels(static_cast<std::uint32_t*>(dibBits), width * height);
  const auto inset = (height + 2u) / 5u;
  const auto plotHeight = height - 2u * inset;
  std::fill_n(pixels.begin(), inset * width, 0u);
  std::fill_n(pixels.end() - inset * width, inset * width, 0u);
  using Renderer = audio::WaveformBitmapRenderer;
  if (!Renderer::RenderToBgra(waveform, {width, plotHeight}, pixels.subspan(inset * width, plotHeight * width),
                              Renderer::Background::Transparent)) {
    DeleteObject(hbitmap);
    return Result<HBITMAP>::Error("Cannot render waveform");
  }

  return Result<HBITMAP>::Ok(hbitmap);
}

} // namespace wpv::shell
