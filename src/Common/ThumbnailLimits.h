#pragma once

namespace wpv {
// On Windows 11 the disk cache can drop alpha when creating 256 px and
// smaller copies from large images. Supply the icon tier directly. This
// limit is independent of the interactive preview's waveform resolution.
inline constexpr unsigned kMaxThumbnailWidth = 256;
}
