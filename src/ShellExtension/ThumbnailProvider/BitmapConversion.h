#pragma once

#include "Render/WaveformBitmapRenderer.h"
#include "Result.h"
#include "ThumbnailLimits.h"
#include <windows.h>

namespace wpv::shell {

// The caller owns the returned HBITMAP and must release it with DeleteObject.
Result<HBITMAP> CreateWaveformBitmap(const audio::WaveformData& waveform, unsigned width);

} // namespace wpv::shell
