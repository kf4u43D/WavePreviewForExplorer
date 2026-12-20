#pragma once
#include "../WaveformData.h"
#include <span>

namespace wpv::audio {
class WaveformGenerator {
public:
  // Returns an empty mono waveform for empty input or a point count outside [1, 1048576].
  static WaveformData FromMonoSamples(std::span<const float> samples, unsigned targetPoints);
};
}
