#pragma once
#include <windows.h>

namespace wpv::shell {
// A snapshot owned by the preview window. Neither waveform painting nor the
// owner-drawn button needs to query system preferences during playback.
struct PreviewTheme {
  COLORREF window = RGB(255, 255, 255);
  COLORREF windowText = RGB(0, 0, 0);
  bool darkApps = false;
  bool highContrast = false;
  bool operator==(const PreviewTheme&) const = default;

  static PreviewTheme Read() noexcept;
  template<class ReadValue>
  static bool PrefersDark(ReadValue read) noexcept {
    const DWORD apps = read(L"AppsUseLightTheme");
    if (apps <= 1) return apps == 0;
    return read(L"SystemUsesLightTheme") == 0;
  }

  struct Colors { COLORREF background, text; };
  Colors resolve(COLORREF hostBackground, COLORREF hostText) const noexcept;
};
} // namespace wpv::shell
