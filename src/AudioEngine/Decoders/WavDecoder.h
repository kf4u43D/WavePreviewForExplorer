#pragma once
#include "../AudioMetadata.h"
#include "../WaveformData.h"
#include "Result.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stop_token>
#include <vector>

namespace wpv::audio {
// A caller-owned, seekable source for synchronous WAV decoding. read()
// must fill the entire destination, or return false (including short reads).
class WaveformSource {
public:
  virtual ~WaveformSource() = default;
  virtual bool valid() const = 0;
  virtual std::uint64_t size() const = 0;
  virtual bool read(std::uint64_t offset, std::span<unsigned char> destination) = 0;
};

struct Pcm16Audio {
  unsigned sampleRate = 0;
  unsigned channels = 0;
  std::vector<unsigned char> samples;
};

class WavDecoder {
public:
  using Deadline = std::chrono::steady_clock::time_point;

  Result<AudioMetadata> ReadMetadata(const std::filesystem::path& path, std::stop_token stop = {}) const;
  Result<AudioMetadata> ReadMetadata(std::span<const unsigned char> bytes, std::stop_token stop = {}) const;
  Result<AudioMetadata> ReadMetadata(WaveformSource& source, std::stop_token stop = {}) const;
  // Cancellation and an optional deadline are cooperative between reads.
  Result<WaveformData> ReadWaveformPreview(const std::filesystem::path& path, unsigned targetPoints,
                                           std::stop_token stop = {}, Deadline deadline = Deadline::max()) const;
  Result<WaveformData> ReadWaveformPreview(std::span<const unsigned char> bytes, unsigned targetPoints,
                                           std::stop_token stop = {}, Deadline deadline = Deadline::max()) const;
  Result<WaveformData> ReadWaveformPreview(WaveformSource& source, unsigned targetPoints,
                                           std::stop_token stop = {}, Deadline deadline = Deadline::max()) const;
  // Buffered conversion for the preview player, capped at 256 MiB for both input
  // and output. Mono/stereo is preserved; additional channels are mixed to mono.
  Result<Pcm16Audio> ReadPcm16(const std::filesystem::path& path, std::stop_token stop = {}) const;
  Result<Pcm16Audio> ReadPcm16(std::span<const unsigned char> bytes, std::stop_token stop = {}) const;
  Result<Pcm16Audio> ReadPcm16(WaveformSource& source, std::stop_token stop = {}) const;
};
}
