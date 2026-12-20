#include "WaveformGenerator.h"
#include "WaveformBuilder.h"
#include <algorithm>
#include <cmath>

namespace wpv::audio {
WaveformData WaveformGenerator::FromMonoSamples(std::span<const float> samples, unsigned targetPoints) {
  if (samples.empty() || targetPoints == 0 || targetPoints > detail::WaveformBuilder::maxPoints) return {1, {}};
  detail::WaveformBuilder builder(samples.size(), targetPoints);
  for (const float sample : samples) {
    builder.add(std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f);
  }
  return builder.take();
}
}
