#include "WavDecoder.h"
#include "../Waveform/WaveformBuilder.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <type_traits>
#include <vector>

namespace wpv::audio {
namespace {
constexpr std::uint64_t kMaxPlaybackBytes = 256ull * 1024 * 1024;
constexpr unsigned kMaxRiffChunks = 65536;
constexpr std::size_t kReadBufferBytes = 64 * 1024;
static_assert(kReadBufferBytes >= std::numeric_limits<std::uint16_t>::max()); // One complete frame always fits.

struct DecodeControl {
  std::stop_token stop;
  WavDecoder::Deadline deadline = WavDecoder::Deadline::max();

  const char* interruption() const {
    if (stop.stop_requested()) return "Cancelled";
    if (deadline != WavDecoder::Deadline::max() && std::chrono::steady_clock::now() >= deadline) return "Deadline exceeded";
    return nullptr;
  }
};

struct RiffInfo {
  std::uint16_t audioFormat = 0;
  std::uint16_t channels = 0;
  std::uint16_t bitsPerSample = 0;
  std::uint16_t blockAlign = 0;
  std::uint32_t sampleRate = 0;
  std::uint64_t dataBytes = 0;
  std::uint64_t dataOffset = 0;
};

// All entry points use the same parser and bounds checks. File input keeps a
// single handle open from validation through decoding and reads audio in blocks.
class FileSource {
public:
  explicit FileSource(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::ate) {
    const auto end = file_.tellg();
    valid_ = static_cast<bool>(file_) && end >= 0;
    if (valid_) position_ = size_ = static_cast<std::uint64_t>(end);
  }
  bool valid() const { return valid_; }
  std::uint64_t size() const { return size_; }
  bool read(std::uint64_t offset, std::span<unsigned char> destination) {
    if (offset > size_ || destination.size() > size_ - offset) return false;
    // Keep the stream's read-ahead buffer intact for adjacent chunks and
    // sequential blocks of audio, especially on network drives.
    if (offset != position_) file_.seekg(static_cast<std::streamoff>(offset));
    file_.read(reinterpret_cast<char*>(destination.data()), static_cast<std::streamsize>(destination.size()));
    if (!file_) return false;
    position_ = offset + destination.size();
    return true;
  }
private:
  std::ifstream file_;
  std::uint64_t size_ = 0;
  std::uint64_t position_ = 0;
  bool valid_ = false;
};

class MemorySource {
public:
  explicit MemorySource(std::span<const unsigned char> bytes) : bytes_(bytes) {}
  bool valid() const { return true; }
  std::uint64_t size() const { return bytes_.size(); }
  std::span<const unsigned char> audio(std::uint64_t offset, std::size_t count) const {
    // The parser already checked the complete data chunk against this span.
    return bytes_.subspan(static_cast<std::size_t>(offset), count);
  }
  bool read(std::uint64_t offset, std::span<unsigned char> destination) {
    if (offset > bytes_.size() || destination.size() > bytes_.size() - offset) return false;
    if (!destination.empty()) std::memcpy(destination.data(), bytes_.data() + offset, destination.size());
    return true;
  }
private:
  std::span<const unsigned char> bytes_;
};

std::uint16_t read16(const unsigned char* bytes) {
  return static_cast<std::uint16_t>(bytes[0] | (static_cast<unsigned>(bytes[1]) << 8));
}

std::uint32_t read32(const unsigned char* bytes) {
  return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
         (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

template <typename Source>
Result<RiffInfo> parseRiff(Source& source, const DecodeControl& control) {
  if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
  if (!source.valid()) return Result<RiffInfo>::Error("Cannot open file");
  std::array<unsigned char, 12> header{};
  if (!source.read(0, header)) return Result<RiffInfo>::Error("Truncated RIFF header");
  if (std::memcmp(header.data(), "RIFF", 4) != 0 || std::memcmp(header.data() + 8, "WAVE", 4) != 0) {
    return Result<RiffInfo>::Error("Not a RIFF WAVE file");
  }
  const auto riffEnd = 8ull + read32(header.data() + 4);
  if (riffEnd < header.size() || riffEnd > source.size()) return Result<RiffInfo>::Error("Invalid RIFF size");

  RiffInfo info;
  bool haveFmt = false;
  bool haveData = false;
  unsigned chunkCount = 0;
  for (std::uint64_t offset = header.size(); offset < riffEnd;) {
    if (++chunkCount > kMaxRiffChunks) return Result<RiffInfo>::Error("Too many RIFF chunks");
    if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
    std::array<unsigned char, 8> chunk{};
    if (riffEnd - offset < chunk.size() || !source.read(offset, chunk)) {
      return Result<RiffInfo>::Error("Truncated chunk header");
    }
    const std::uint64_t chunkBytes = read32(chunk.data() + 4);
    const auto dataStart = offset + chunk.size();
    const auto paddedBytes = chunkBytes + (chunkBytes & 1u);
    if (paddedBytes > riffEnd - dataStart) {
      // Some sample writers physically pad odd audio but omit that byte from
      // the RIFF size. Only a complete, final metadata payload can cross the
      // declared boundary by one byte. Never extend the bounds for audio.
      const bool metadata = (chunkBytes >= 4 && std::memcmp(chunk.data(), "LIST", 4) == 0) ||
                            (chunkBytes >= 602 && std::memcmp(chunk.data(), "bext", 4) == 0);
      if (!metadata || !haveFmt || !haveData || !(info.dataBytes & 1u) || (chunkBytes & 1u) ||
          source.size() != riffEnd + 1 || dataStart + chunkBytes != riffEnd + 1) {
        return Result<RiffInfo>::Error("Chunk exceeds RIFF bounds or lacks padding");
      }
      std::array<unsigned char, 1> byte{};
      if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
      if (!source.read(info.dataOffset + info.dataBytes, byte) || byte[0] != 0) {
        return Result<RiffInfo>::Error("Missing WAV data padding");
      }
      if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
      if (!source.read(riffEnd, byte)) return Result<RiffInfo>::Error("Truncated WAV metadata");
      break;
    }

    if (std::memcmp(chunk.data(), "fmt ", 4) == 0) {
      if (haveFmt) return Result<RiffInfo>::Error("Duplicate fmt chunk");
      if (chunkBytes < 16) return Result<RiffInfo>::Error("Truncated fmt chunk");
      std::array<unsigned char, 40> fmt{};
      const auto bytesToRead = static_cast<std::size_t>(std::min<std::uint64_t>(fmt.size(), chunkBytes));
      if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
      if (!source.read(dataStart, std::span(fmt).first(bytesToRead))) return Result<RiffInfo>::Error("Truncated fmt chunk");
      info.audioFormat = read16(fmt.data());
      info.channels = read16(fmt.data() + 2);
      info.sampleRate = read32(fmt.data() + 4);
      const auto byteRate = read32(fmt.data() + 8);
      info.blockAlign = read16(fmt.data() + 12);
      info.bitsPerSample = read16(fmt.data() + 14);
      if (chunkBytes == 17 || (chunkBytes >= 18 && read16(fmt.data() + 16) > chunkBytes - 18)) {
        return Result<RiffInfo>::Error("Invalid fmt extension size");
      }
      if (info.audioFormat == 0xFFFE) {
        if (chunkBytes < 40 || read16(fmt.data() + 16) < 22) return Result<RiffInfo>::Error("Truncated extensible fmt chunk");
        constexpr unsigned char expectedGuidTail[12] = {0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
        const auto subFormat = read32(fmt.data() + 24);
        if ((subFormat != 1 && subFormat != 3) || std::memcmp(fmt.data() + 28, expectedGuidTail, sizeof(expectedGuidTail)) != 0) {
          return Result<RiffInfo>::Error("Unsupported extensible WAV subformat");
        }
        info.audioFormat = static_cast<std::uint16_t>(subFormat);
        const auto validBits = read16(fmt.data() + 18);
        if (validBits == 0 || validBits > info.bitsPerSample || (info.audioFormat == 3 && validBits != info.bitsPerSample)) {
          return Result<RiffInfo>::Error("Invalid WAV valid bits per sample");
        }
        const auto channelMask = read32(fmt.data() + 20);
        if (channelMask != 0 && std::popcount(channelMask) != info.channels) return Result<RiffInfo>::Error("Invalid WAV channel mask");
      }
      if (info.audioFormat != 1 && info.audioFormat != 3) return Result<RiffInfo>::Error("Unsupported WAV encoding");
      if ((info.audioFormat == 1 && info.bitsPerSample != 8 && info.bitsPerSample != 16 && info.bitsPerSample != 24 && info.bitsPerSample != 32) ||
          (info.audioFormat == 3 && info.bitsPerSample != 32 && info.bitsPerSample != 64)) {
        return Result<RiffInfo>::Error("Unsupported WAV bit depth");
      }
      // Never narrow this product before validation: a wrapped alignment can be
      // zero or shorter than a complete frame, causing division by zero or OOB.
      const auto expectedAlign = static_cast<std::uint32_t>(info.channels) * (info.bitsPerSample / 8u);
      const auto expectedByteRate = static_cast<std::uint64_t>(info.sampleRate) * expectedAlign;
      if (info.channels == 0 || info.sampleRate == 0 || expectedAlign == 0 ||
          expectedAlign > std::numeric_limits<std::uint16_t>::max() || info.blockAlign != expectedAlign ||
          expectedByteRate > std::numeric_limits<std::uint32_t>::max() || byteRate != expectedByteRate) {
        return Result<RiffInfo>::Error("Invalid WAV format or block alignment");
      }
      haveFmt = true;
    } else if (std::memcmp(chunk.data(), "data", 4) == 0) {
      if (haveData) return Result<RiffInfo>::Error("Duplicate data chunk");
      info.dataOffset = dataStart;
      info.dataBytes = chunkBytes;
      haveData = true;
    }
    offset = dataStart + paddedBytes;
  }
  if (const auto* error = control.interruption()) return Result<RiffInfo>::Error(error);
  if (!haveFmt || !haveData) return Result<RiffInfo>::Error("Missing fmt or data chunk");
  if (info.dataBytes % info.blockAlign != 0) return Result<RiffInfo>::Error("Incomplete WAV frame");
  return Result<RiffInfo>::Ok(info);
}

// Return the signed integer value without rounding or unaligned loads.
std::int32_t pcmValue(const unsigned char* bytes, unsigned bits) {
  switch (bits) {
  case 8: return static_cast<int>(bytes[0]) - 128;
  case 16: return std::bit_cast<std::int16_t>(read16(bytes));
  case 24: {
    const auto value = read16(bytes) | (static_cast<std::uint32_t>(bytes[2]) << 16);
    return static_cast<std::int32_t>(value ^ 0x00800000u) - 0x00800000;
  }
  case 32: return std::bit_cast<std::int32_t>(read32(bytes));
  default: return 0; // Unreachable after format validation.
  }
}

double decodeSample(const unsigned char* bytes, const RiffInfo& info) {
  if (info.audioFormat == 3) {
    const auto low = read32(bytes);
    const auto sample = info.bitsPerSample == 32
        ? static_cast<double>(std::bit_cast<float>(low))
        : std::bit_cast<double>(low | (static_cast<std::uint64_t>(read32(bytes + 4)) << 32));
    return std::isfinite(sample) ? std::clamp(sample, -1.0, 1.0) : 0.0;
  }
  return static_cast<double>(pcmValue(bytes, info.bitsPerSample)) / (1u << (info.bitsPerSample - 1));
}

template <unsigned Bits>
void addPcmBlock(detail::WaveformBuilder& builder, const unsigned char* frames, std::size_t count, unsigned channels) {
  constexpr auto stride = Bits / 8;
  constexpr auto scale = 1.0 / (1u << (Bits - 1));
  if (channels == 1) {
    builder.addBlock(count, [=](std::size_t i) { return pcmValue(frames + i * stride, Bits); }, scale);
  } else {
    builder.addBlock(count, [=](std::size_t i) {
      const auto* left = frames + i * 2 * stride;
      using Sum = std::conditional_t<Bits == 32, std::int64_t, std::int32_t>;
      return static_cast<Sum>(pcmValue(left, Bits)) + pcmValue(left + stride, Bits);
    }, scale * 0.5);
  }
}

template <typename Source, typename Consumer>
Result<bool> visitBlocks(Source& source, const RiffInfo& info, const DecodeControl& control, Consumer&& consume) {
  const auto frameCount = info.dataBytes / info.blockAlign;
  const auto framesPerRead = std::min<std::size_t>(static_cast<std::size_t>(frameCount), kReadBufferBytes / info.blockAlign);
  std::vector<unsigned char> buffer;
  if constexpr (!std::is_same_v<Source, MemorySource>) buffer.resize(framesPerRead * info.blockAlign);
  for (std::uint64_t firstFrame = 0; firstFrame < frameCount;) {
    if (const auto* error = control.interruption()) return Result<bool>::Error(error);
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(framesPerRead, frameCount - firstFrame));
    const auto offset = info.dataOffset + firstFrame * info.blockAlign;
    const auto bytes = count * info.blockAlign;
    if constexpr (std::is_same_v<Source, MemorySource>) {
      consume(source.audio(offset, bytes).data(), count);
    } else {
      const bool read = source.read(offset, std::span(buffer).first(bytes));
      if (const auto* error = control.interruption()) return Result<bool>::Error(error);
      if (!read) return Result<bool>::Error("Truncated WAV data");
      consume(buffer.data(), count);
    }
    firstFrame += count;
  }
  if (const auto* error = control.interruption()) return Result<bool>::Error(error);
  return Result<bool>::Ok(true);
}

template <typename Source>
Result<AudioMetadata> readMetadata(Source& source, std::stop_token stop) {
  const auto parsed = parseRiff(source, {stop});
  if (!parsed) return Result<AudioMetadata>::Error(parsed.error());
  const auto& info = parsed.value();
  AudioMetadata metadata;
  metadata.codec = info.audioFormat == 3 ? "WAV float" : "WAV PCM";
  metadata.sampleRate = info.sampleRate;
  metadata.bitDepth = info.bitsPerSample;
  metadata.channels = info.channels;
  metadata.frameCount = info.dataBytes / info.blockAlign;
  metadata.durationSeconds = static_cast<double>(metadata.frameCount) / info.sampleRate;
  return Result<AudioMetadata>::Ok(std::move(metadata));
}

template <typename Source>
Result<WaveformData> readWaveform(Source& source, unsigned targetPoints, const DecodeControl& control) {
  if (const auto* error = control.interruption()) return Result<WaveformData>::Error(error);
  if (targetPoints > detail::WaveformBuilder::maxPoints) return Result<WaveformData>::Error("Too many waveform points");
  const auto parsed = parseRiff(source, control);
  if (!parsed) return Result<WaveformData>::Error(parsed.error());
  const auto& info = parsed.value();
  const auto frameCount = info.dataBytes / info.blockAlign;
  if (targetPoints == 0 || frameCount == 0) return Result<WaveformData>::Ok({1, {}});
  detail::WaveformBuilder builder(frameCount, targetPoints);
  const auto bytesPerSample = info.bitsPerSample / 8u;
  const auto decoded = visitBlocks(source, info, control, [&](const unsigned char* frames, std::size_t count) {
    if (info.audioFormat == 1 && info.channels <= 2) {
      switch (info.bitsPerSample) {
      case 8: return addPcmBlock<8>(builder, frames, count, info.channels);
      case 16: return addPcmBlock<16>(builder, frames, count, info.channels);
      case 24: return addPcmBlock<24>(builder, frames, count, info.channels);
      case 32: return addPcmBlock<32>(builder, frames, count, info.channels);
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto* frame = frames + i * info.blockAlign;
      double mixed = 0.0;
      for (unsigned channel = 0; channel < info.channels; ++channel) mixed += decodeSample(frame + channel * bytesPerSample, info);
      builder.add(static_cast<float>(mixed / info.channels));
    }
  });
  if (!decoded) return Result<WaveformData>::Error(decoded.error());
  return Result<WaveformData>::Ok(builder.take());
}

void writeSample(unsigned char* output, std::int16_t sample) {
  const auto bits = std::bit_cast<std::uint16_t>(sample);
  output[0] = static_cast<unsigned char>(bits & 0xFFu);
  output[1] = static_cast<unsigned char>(bits >> 8);
}

template <unsigned Bits>
void convertPcmBlock(unsigned char* output, const unsigned char* input, std::size_t samples) {
  for (std::size_t i = 0; i < samples; ++i) {
    const auto value = pcmValue(input + i * (Bits / 8), Bits);
    if constexpr (Bits == 8) {
      writeSample(output + i * 2, static_cast<std::int16_t>(value * 256));
    } else {
      // Round halfway cases away from zero like lround(). Widen before
      // adding the bias so that +INT32_MAX can saturate instead of wrapping.
      constexpr auto shift = Bits - 16;
      constexpr auto half = std::int64_t{1} << (shift - 1);
      const auto rounded = (value + half - (value < 0)) >> shift;
      writeSample(output + i * 2, static_cast<std::int16_t>(std::min<std::int64_t>(rounded, 32767)));
    }
  }
}

template <typename Source>
Result<Pcm16Audio> readPcm16(Source& source, std::stop_token stop) {
  if (stop.stop_requested()) return Result<Pcm16Audio>::Error("Cancelled");
  if (source.size() > kMaxPlaybackBytes) return Result<Pcm16Audio>::Error("WAV is too large for buffered playback");
  const auto parsed = parseRiff(source, {stop});
  if (!parsed) return Result<Pcm16Audio>::Error(parsed.error());
  const auto& info = parsed.value();
  Pcm16Audio audio;
  audio.sampleRate = info.sampleRate;
  audio.channels = info.channels <= 2 ? info.channels : 1;
  const auto frameCount = info.dataBytes / info.blockAlign;
  const auto outputBytes = frameCount * audio.channels * 2u;
  if (outputBytes > kMaxPlaybackBytes || static_cast<std::uint64_t>(audio.sampleRate) * audio.channels * 2u > std::numeric_limits<std::uint32_t>::max()) {
    return Result<Pcm16Audio>::Error("PCM playback buffer or byte rate is too large");
  }
  if (stop.stop_requested()) return Result<Pcm16Audio>::Error("Cancelled");
  // Reserve once, then grow by block so a cancelled request doesn't first
  // have to initialize the entire playback buffer.
  audio.samples.reserve(static_cast<std::size_t>(outputBytes));
  if (info.bitsPerSample == 16 && info.channels <= 2) {
    // Validated mono/stereo PCM16 is already in the playback byte format.
    // Read straight into the result, keeping cancellation granular.
    for (std::size_t offset = 0; offset < outputBytes; offset += kReadBufferBytes) {
      if (stop.stop_requested()) return Result<Pcm16Audio>::Error("Cancelled");
      const auto count = std::min(kReadBufferBytes, static_cast<std::size_t>(outputBytes) - offset);
      if constexpr (std::is_same_v<Source, MemorySource>) {
        const auto block = source.audio(info.dataOffset + offset, count);
        audio.samples.insert(audio.samples.end(), block.begin(), block.end());
      } else {
        audio.samples.resize(offset + count);
        if (!source.read(info.dataOffset + offset, std::span(audio.samples).subspan(offset, count))) {
          return Result<Pcm16Audio>::Error(stop.stop_requested() ? "Cancelled" : "Truncated WAV data");
        }
      }
    }
    if (stop.stop_requested()) return Result<Pcm16Audio>::Error("Cancelled");
    return Result<Pcm16Audio>::Ok(std::move(audio));
  }
  const auto bytesPerSample = info.bitsPerSample / 8u;
  const auto decoded = visitBlocks(source, info, {stop}, [&](const unsigned char* frames, std::size_t count) {
    const auto offset = audio.samples.size();
    const auto samples = count * audio.channels;
    audio.samples.resize(offset + samples * 2);
    auto* output = audio.samples.data() + offset;
    if (info.audioFormat == 1 && info.channels <= 2) {
      switch (info.bitsPerSample) {
      case 8: return convertPcmBlock<8>(output, frames, samples);
      case 24: return convertPcmBlock<24>(output, frames, samples);
      case 32: return convertPcmBlock<32>(output, frames, samples);
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto* frame = frames + i * info.blockAlign;
      for (unsigned channel = 0; channel < audio.channels; ++channel) {
        double sample = 0.0;
        if (info.channels <= 2) {
          sample = decodeSample(frame + channel * bytesPerSample, info);
        } else {
          for (unsigned sourceChannel = 0; sourceChannel < info.channels; ++sourceChannel) sample += decodeSample(frame + sourceChannel * bytesPerSample, info);
          sample /= info.channels;
        }
        writeSample(output, static_cast<std::int16_t>(std::clamp(std::lround(sample * 32768.0), -32768l, 32767l)));
        output += 2;
      }
    }
  });
  if (!decoded) return Result<Pcm16Audio>::Error(decoded.error());
  return Result<Pcm16Audio>::Ok(std::move(audio));
}
} // namespace

Result<AudioMetadata> WavDecoder::ReadMetadata(const std::filesystem::path& path, std::stop_token stop) const {
  if (stop.stop_requested()) return Result<AudioMetadata>::Error("Cancelled");
  FileSource source(path);
  return readMetadata(source, stop);
}
Result<AudioMetadata> WavDecoder::ReadMetadata(std::span<const unsigned char> bytes, std::stop_token stop) const {
  MemorySource source(bytes);
  return readMetadata(source, stop);
}
Result<AudioMetadata> WavDecoder::ReadMetadata(WaveformSource& source, std::stop_token stop) const {
  return readMetadata(source, stop);
}
Result<WaveformData> WavDecoder::ReadWaveformPreview(const std::filesystem::path& path, unsigned targetPoints,
                                                    std::stop_token stop, Deadline deadline) const {
  const DecodeControl control{stop, deadline};
  if (const auto* error = control.interruption()) return Result<WaveformData>::Error(error);
  FileSource source(path);
  return readWaveform(source, targetPoints, control);
}
Result<WaveformData> WavDecoder::ReadWaveformPreview(std::span<const unsigned char> bytes, unsigned targetPoints,
                                                    std::stop_token stop, Deadline deadline) const {
  MemorySource source(bytes);
  return readWaveform(source, targetPoints, {stop, deadline});
}
Result<WaveformData> WavDecoder::ReadWaveformPreview(WaveformSource& source, unsigned targetPoints,
                                                    std::stop_token stop, Deadline deadline) const {
  return readWaveform(source, targetPoints, {stop, deadline});
}
Result<Pcm16Audio> WavDecoder::ReadPcm16(const std::filesystem::path& path, std::stop_token stop) const {
  if (stop.stop_requested()) return Result<Pcm16Audio>::Error("Cancelled");
  FileSource source(path);
  return readPcm16(source, stop);
}
Result<Pcm16Audio> WavDecoder::ReadPcm16(std::span<const unsigned char> bytes, std::stop_token stop) const {
  MemorySource source(bytes);
  return readPcm16(source, stop);
}
Result<Pcm16Audio> WavDecoder::ReadPcm16(WaveformSource& source, std::stop_token stop) const {
  return readPcm16(source, stop);
}
} // namespace wpv::audio
