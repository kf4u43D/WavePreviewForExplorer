#pragma once
#include <filesystem>
#include <memory>
#include <shlobj.h>

namespace wpv::shell {
inline std::filesystem::path WaveformCacheDirectory() noexcept {
  PWSTR raw = nullptr;
  // Preview handlers may run at low integrity; LocalAppData is not writable there.
  const auto hr = SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, KF_FLAG_DONT_VERIFY, nullptr, &raw);
  std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(raw, CoTaskMemFree);
  if (FAILED(hr) || !folder || !*folder) return {};
  try {
    return std::filesystem::path(folder.get()) / L"AudioPreviewForExplorer" / L"Waveforms";
  } catch (...) {
    // The persistent cache is optional even if the folder path is unusable.
    return {};
  }
}
}
