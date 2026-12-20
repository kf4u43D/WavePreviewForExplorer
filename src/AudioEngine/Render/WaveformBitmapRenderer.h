#pragma once
#include "../WaveformData.h"
#include "Result.h"
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace wpv::audio {

struct WaveformBitmapOptions {
  unsigned width = 768;
  unsigned height = 240;
};

struct RgbBitmap {
  unsigned width = 0;
  unsigned height = 0;
  std::vector<std::uint8_t> pixels;
};

class WaveformBitmapRenderer {
public:
  // Finite extrema of the samples represented by this display column.
  // Empty waveforms and out-of-range columns return silence.
  static WaveformPoint Column(const WaveformData& waveform, unsigned x, unsigned width) noexcept;
  // Fill a top-down DIB using premultiplied 0xAARRGGBB words. Explorer can
  // composite the same cached thumbnail on both light and dark backgrounds.
  enum class Background { Opaque, Transparent };
  static bool RenderToBgra(const WaveformData& waveform, const WaveformBitmapOptions& options,
                           std::span<std::uint32_t> pixels, Background background = Background::Opaque) noexcept;
  static Result<RgbBitmap> RenderToRgb(const WaveformData& waveform,
                                       const WaveformBitmapOptions& options = {});
  static Result<bool> WriteBmp(const std::filesystem::path& outputPath,
                               const WaveformData& waveform,
                               const WaveformBitmapOptions& options = {});
};

} // namespace wpv::audio
