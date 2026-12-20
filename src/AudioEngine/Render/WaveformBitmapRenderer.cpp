#include "WaveformBitmapRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

namespace wpv::audio {
namespace {
constexpr std::uint64_t kBmpHeaderBytes = 14u + 40u;
constexpr std::uint64_t kMaxPixelBufferBytes = 256ull * 1024ull * 1024ull;
constexpr std::uint32_t kBackground = 0xfff8f8f8;
constexpr std::uint32_t kAxis = 0xffbebebe;
constexpr std::uint32_t kWaveformBlue = 0xff0078d4;

float normalizedAmplitude(float value) noexcept {
  return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0.0f;
}

unsigned amplitudeToY(float amplitude, unsigned height) {
  const auto normalized = (amplitude + 1.0f) * 0.5f;
  const auto y = static_cast<unsigned>((1.0f - normalized) * static_cast<float>(height - 1) + 0.5f);
  return std::min(y, height - 1);
}

template <typename PaintPixel>
void drawColumns(const WaveformData& waveform, unsigned width, unsigned height, PaintPixel paint) noexcept {
  for (unsigned x = 0; x < width; ++x) {
    paint((height / 2) * width + x, kAxis);
    const auto point = WaveformBitmapRenderer::Column(waveform, x, width);
    const auto yTop = amplitudeToY(point.max, height);
    const auto yBottom = amplitudeToY(point.min, height);
    for (auto y = yTop; y <= yBottom; ++y) paint(y * width + x, kWaveformBlue);
  }
}

template <typename T>
void writeLE(std::ofstream& out, T value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof(T));
}

Result<bool> validateBitmapShape(unsigned width, unsigned height) {
  if (width == 0 || height == 0) return Result<bool>::Error("Invalid bitmap dimensions");
  if (width > static_cast<unsigned>(std::numeric_limits<std::int32_t>::max()) ||
      height > static_cast<unsigned>(std::numeric_limits<std::int32_t>::max())) {
    return Result<bool>::Error("Bitmap dimensions exceed BMP limits");
  }

  const auto pixelBufferBytes = static_cast<std::uint64_t>(width) * height * 3u;
  if (pixelBufferBytes > kMaxPixelBufferBytes) {
    return Result<bool>::Error("Bitmap dimensions require too much memory");
  }

  const auto rowBytes = static_cast<std::uint64_t>(width) * 3u;
  const auto rowPadding = (4u - (rowBytes % 4u)) % 4u;
  const auto pixelDataBytes = (rowBytes + rowPadding) * height;
  if (pixelDataBytes > std::numeric_limits<std::uint32_t>::max() ||
      kBmpHeaderBytes + pixelDataBytes > std::numeric_limits<std::uint32_t>::max()) {
    return Result<bool>::Error("Bitmap file would exceed BMP size limits");
  }

  return Result<bool>::Ok(true);
}
}

WaveformPoint WaveformBitmapRenderer::Column(const WaveformData& waveform, unsigned x, unsigned width) noexcept {
  const auto count = waveform.points.size();
  if (x >= width || !count) return {};
  std::size_t begin, end;
  if (count <= width) {
    begin = static_cast<std::size_t>(static_cast<std::uint64_t>(x) * count / width);
    end = begin + 1;
  } else {
    // Include each point in exactly one column. Split the product to avoid
    // overflow in ceil(column * count / width) even for a large input vector.
    const auto whole = count / width;
    const std::uint64_t remainder = count % width;
    const auto boundary = [=](unsigned column) {
      return column * whole + static_cast<std::size_t>((column * remainder + width - 1) / width);
    };
    begin = boundary(x);
    end = boundary(x + 1);
  }
  WaveformPoint result{1.0f, -1.0f};
  for (auto i = begin; i < end; ++i) {
    const auto low = normalizedAmplitude(waveform.points[i].min);
    const auto high = normalizedAmplitude(waveform.points[i].max);
    result.min = std::min(result.min, std::min(low, high));
    result.max = std::max(result.max, std::max(low, high));
  }
  return result;
}

bool WaveformBitmapRenderer::RenderToBgra(const WaveformData& waveform, const WaveformBitmapOptions& options,
                                          std::span<std::uint32_t> pixels, Background background) noexcept {
  if (waveform.points.empty() || pixels.empty() || pixels.size_bytes() > kMaxPixelBufferBytes ||
      static_cast<std::uint64_t>(options.width) * options.height != pixels.size()) return false;
  std::fill(pixels.begin(), pixels.end(), background == Background::Transparent ? 0u : kBackground);
  drawColumns(waveform, options.width, options.height,
              [pixels](unsigned index, std::uint32_t color) { pixels[index] = color; });
  return true;
}

Result<RgbBitmap> WaveformBitmapRenderer::RenderToRgb(const WaveformData& waveform,
                                                      const WaveformBitmapOptions& options) {
  const auto width = options.width;
  const auto height = options.height;
  const auto shape = validateBitmapShape(width, height);
  if (!shape) return Result<RgbBitmap>::Error(shape.error());
  if (waveform.points.empty()) return Result<RgbBitmap>::Error("Waveform has no points");

  RgbBitmap bitmap;
  bitmap.width = width;
  bitmap.height = height;
  bitmap.pixels.assign(static_cast<std::size_t>(width) * height * 3, static_cast<std::uint8_t>(kBackground));
  drawColumns(waveform, width, height, [&](unsigned index, std::uint32_t color) {
    bitmap.pixels[index * 3] = static_cast<std::uint8_t>(color >> 16);
    bitmap.pixels[index * 3 + 1] = static_cast<std::uint8_t>(color >> 8);
    bitmap.pixels[index * 3 + 2] = static_cast<std::uint8_t>(color);
  });

  return Result<RgbBitmap>::Ok(std::move(bitmap));
}

Result<bool> WaveformBitmapRenderer::WriteBmp(const std::filesystem::path& outputPath,
                                              const WaveformData& waveform,
                                              const WaveformBitmapOptions& options) {
  auto bitmap = RenderToRgb(waveform, options);
  if (!bitmap) return Result<bool>::Error(bitmap.error());

  const auto width = bitmap.value().width;
  const auto height = bitmap.value().height;
  const auto rowBytes = static_cast<std::uint64_t>(width) * 3u;
  const auto rowPadding = static_cast<std::uint32_t>((4u - (rowBytes % 4u)) % 4u);
  const auto pixelDataBytes = static_cast<std::uint32_t>((rowBytes + rowPadding) * height);
  const auto fileBytes = static_cast<std::uint32_t>(kBmpHeaderBytes + pixelDataBytes);

  std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
  if (!out) return Result<bool>::Error("Cannot open output bitmap");

  out.write("BM", 2);
  writeLE<std::uint32_t>(out, fileBytes);
  writeLE<std::uint16_t>(out, 0);
  writeLE<std::uint16_t>(out, 0);
  writeLE<std::uint32_t>(out, static_cast<std::uint32_t>(kBmpHeaderBytes));
  writeLE<std::uint32_t>(out, 40u);
  writeLE<std::int32_t>(out, static_cast<std::int32_t>(width));
  writeLE<std::int32_t>(out, static_cast<std::int32_t>(height));
  writeLE<std::uint16_t>(out, 1);
  writeLE<std::uint16_t>(out, 24);
  writeLE<std::uint32_t>(out, 0);
  writeLE<std::uint32_t>(out, pixelDataBytes);
  writeLE<std::int32_t>(out, 2835);
  writeLE<std::int32_t>(out, 2835);
  writeLE<std::uint32_t>(out, 0);
  writeLE<std::uint32_t>(out, 0);

  const std::uint8_t padding[3] = {0, 0, 0};
  // The bitmap is local. Convert RGB to bottom-up BGR in place to keep
  // memory bounded and avoid a stream write for every pixel.
  auto& pixels = bitmap.value().pixels;
  for (unsigned y = height; y > 0 && out; --y) {
    auto* row = pixels.data() + (y - 1) * rowBytes;
    for (std::size_t i = 0; i < rowBytes; i += 3) std::swap(row[i], row[i + 2]);
    out.write(reinterpret_cast<const char*>(row), static_cast<std::streamsize>(rowBytes));
    if (rowPadding) out.write(reinterpret_cast<const char*>(padding), rowPadding);
  }

  out.close();
  if (!out) return Result<bool>::Error("Failed to write bitmap");
  return Result<bool>::Ok(true);
}

} // namespace wpv::audio
