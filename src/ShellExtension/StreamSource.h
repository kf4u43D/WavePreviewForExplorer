#pragma once
#include "Decoders/WavDecoder.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <objidl.h>
#include <utility>

namespace wpv::shell {
inline constexpr std::size_t kMaxStreamBytes = 256u * 1024 * 1024;
inline bool StreamDeadlineReached(audio::WavDecoder::Deadline deadline) noexcept {
  return deadline != audio::WavDecoder::Deadline::max() && std::chrono::steady_clock::now() >= deadline;
}

// Only forward-only or unknown-length streams need a replay buffer. Publish
// it on EOF so failed or cancelled reads cannot be mistaken for a full WAV.
inline HRESULT ReadSequentialStream(IStream& stream, std::vector<unsigned char>& output, std::stop_token stop = {},
                                    audio::WavDecoder::Deadline deadline = audio::WavDecoder::Deadline::max()) {
  std::vector<unsigned char> bytes;
  std::array<unsigned char, 64 * 1024> buffer{};
  while (!stop.stop_requested()) {
    if (StreamDeadlineReached(deadline)) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    ULONG count = 0;
    const auto hr = stream.Read(buffer.data(), static_cast<ULONG>(buffer.size()), &count);
    if (stop.stop_requested()) return E_ABORT;
    if (StreamDeadlineReached(deadline)) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if (FAILED(hr)) return hr;
    if (count > buffer.size()) return STG_E_READFAULT;
    if (!count) {
      output = std::move(bytes);
      return S_OK;
    }
    if (bytes.size() > kMaxStreamBytes - count) return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    if (bytes.size() + count > bytes.capacity()) {
      bytes.reserve(std::min(kMaxStreamBytes, std::max(bytes.capacity() * 2, bytes.size() + count)));
    }
    bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + count);
  }
  return E_ABORT;
}

// The caller keeps the stream alive in the current apartment and seeks to
// its start before constructing this source. Sequential reads avoid seeks.
class StreamSource final : public audio::WaveformSource {
public:
  StreamSource(IStream& stream, std::uint64_t size, std::stop_token stop = {},
               audio::WavDecoder::Deadline deadline = audio::WavDecoder::Deadline::max())
      : stream_(stream), size_(size), stop_(stop), deadline_(deadline) {}
  bool valid() const override {
    return size_ <= kMaxStreamBytes && !stop_.stop_requested() && !StreamDeadlineReached(deadline_);
  }
  std::uint64_t size() const override { return size_; }
  bool read(std::uint64_t offset, std::span<unsigned char> destination) override {
    if (!valid() || offset > size_ || destination.size() > size_ - offset) return false;
    if (offset != position_) {
      LARGE_INTEGER target{};
      target.QuadPart = static_cast<LONGLONG>(offset);
      if (FAILED(stream_.Seek(target, STREAM_SEEK_SET, nullptr))) return false;
      position_ = offset;
    }
    while (!destination.empty()) {
      if (!valid()) return false;
      ULONG read = 0;
      const auto hr = stream_.Read(destination.data(), static_cast<ULONG>(destination.size()), &read);
      if (FAILED(hr) || !read || read > destination.size()) return false;
      destination = destination.subspan(read);
      position_ += read;
    }
    return valid();
  }
private:
  IStream& stream_;
  std::uint64_t size_;
  std::stop_token stop_;
  audio::WavDecoder::Deadline deadline_;
  std::uint64_t position_ = 0;
};
} // namespace wpv::shell
