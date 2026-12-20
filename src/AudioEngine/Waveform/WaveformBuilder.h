#pragma once
#include "../WaveformData.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <utility>

namespace wpv::audio::detail {
// Common binning for streamed frames and in-memory samples. Call add() once
// per frame with a finite, normalized sample, in playback order.
class WaveformBuilder {
public:
  static constexpr unsigned maxPoints = 1024 * 1024;

  WaveformBuilder(std::uint64_t frameCount, unsigned targetPoints)
      : frameCount_(frameCount), points_(targetPoints, {1.0f, -1.0f}) {
    assert(frameCount && targetPoints && targetPoints <= maxPoints);
  }

  void add(float sample) {
    if (points_.size() > frameCount_) {
      // Short clips: hold each sample until the next starts. Injecting zeroes
      // between real samples creates false gaps and spikes in the thumbnail.
      while (phase_ < points_.size()) {
        points_[index_++] = {sample, sample};
        phase_ += frameCount_;
      }
      phase_ -= points_.size();
      return;
    }

    merge(sample, sample, 1);
  }

  // For long PCM clips reduce each contiguous part of a bin in integer
  // precision. Only its extrema need converting to a normalized amplitude.
  template <typename SampleAt>
  void addBlock(std::size_t count, SampleAt sampleAt, double scale) {
    if (frameCount_ < 8ull * points_.size()) {
      for (std::size_t i = 0; i < count; ++i) add(static_cast<float>(sampleAt(i) * scale));
      return;
    }
    for (std::size_t i = 0; i < count;) {
      const auto remaining = (frameCount_ - phase_ + points_.size() - 1) / points_.size();
      const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, count - i));
      const auto end = i + length;
      auto low = sampleAt(i++);
      auto high = low;
      for (; i < end; ++i) {
        const auto sample = sampleAt(i);
        low = std::min(low, sample);
        high = std::max(high, sample);
      }
      merge(static_cast<float>(low * scale), static_cast<float>(high * scale), length);
    }
  }

  WaveformData take() {
    assert(index_ == points_.size());
    return {1, std::move(points_)};
  }

private:
  void merge(float low, float high, std::uint64_t frames) {
    // Same bin as floor(frameIndex * targetPoints / frameCount), without
    // floating point drift or overlapping extrema across read boundaries.
    auto& point = points_[index_];
    point.min = std::min(point.min, low);
    point.max = std::max(point.max, high);
    phase_ += frames * points_.size();
    if (phase_ >= frameCount_) {
      phase_ -= frameCount_;
      ++index_;
    }
  }

  const std::uint64_t frameCount_;
  std::vector<WaveformPoint> points_;
  std::uint64_t phase_ = 0;
  std::size_t index_ = 0;
};
} // namespace wpv::audio::detail
