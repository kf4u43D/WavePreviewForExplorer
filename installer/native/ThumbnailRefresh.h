#pragma once

#include <windows.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <wrl/client.h>
#include "../../src/Common/ThumbnailLimits.h"

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <filesystem>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace wpv::installer {
struct ThumbnailRefreshResult {
  std::size_t refreshed = 0, failed = 0, skipped = 0;
  bool cancelled = false;
};

namespace thumbnail_refresh_detail {
namespace fs = std::filesystem;

inline bool excluded(DWORD attributes) noexcept {
  constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
                           FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS |
                           FILE_ATTRIBUTE_DEVICE;
  return (attributes & unsafe) != 0;
}

inline fs::path localDirectory(const fs::path& directory) {
  const auto& input = directory.native();
  if (input.empty() || input.find(L'\0') != std::wstring::npos ||
      (input.size() >= 2 && input.find_first_not_of(L"\\/") >= 2) ||
      (directory.has_root_name() && !directory.is_absolute()))
    throw std::invalid_argument("Select a local folder.");
  const auto path = fs::absolute(directory).lexically_normal();
  const auto drive = path.root_name().native();
  if (drive.size() != 2 || drive[1] != L':' || !path.has_relative_path())
    throw std::invalid_argument("Select a local folder below the drive root.");
  auto prefix = path.root_path();
  const auto type = GetDriveTypeW(prefix.c_str());
  if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK && type != DRIVE_CDROM)
    throw std::invalid_argument("Network and unavailable drives are not supported.");

  // Check each component before descending. A seemingly local path can pass
  // through a junction to a different drive or a link to a network share.
  for (const auto& part : path.relative_path()) {
    if (part.empty()) continue;
    if (part.native().find_first_of(L":*?") != std::wstring::npos ||
        part.native().back() == L'.' || part.native().back() == L' ')
      throw std::invalid_argument("Select an ordinary local folder.");
    prefix /= part;
    const DWORD attributes = GetFileAttributesW(prefix.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) || excluded(attributes))
      throw std::invalid_argument("Select an accessible local folder without links or offline locations.");
  }
  return prefix;
}

class ShellCache {
public:
  bool open(const fs::path& file) {
    if (!cache_ && FAILED(CoCreateInstance(__uuidof(LocalThumbnailCache), nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(cache_.GetAddressOf()))))
      throw std::runtime_error("Cannot access the Windows thumbnail cache.");
    item_.Reset();
    return SUCCEEDED(SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(item_.GetAddressOf())));
  }

  UINT cachedSize() const {
    Microsoft::WRL::ComPtr<ISharedBitmap> bitmap;
    // Accept smaller cached entries too. Windows flags these WTS_LOWQUALITY.
    const auto hr = cache_->GetThumbnail(item_.Get(), kMaxThumbnailWidth, WTS_INCACHEONLY,
                                         bitmap.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr) || !bitmap) return 0;
    SIZE size{};
    if (FAILED(bitmap->GetSize(&size)) || size.cx <= 0 || size.cy <= 0) return 0;
    return static_cast<UINT>((std::max)(size.cx, size.cy));
  }

  bool extract(UINT size) const {
    Microsoft::WRL::ComPtr<ISharedBitmap> bitmap;
    return SUCCEEDED(cache_->GetThumbnail(item_.Get(), size, WTS_FORCEEXTRACTION,
                                          bitmap.GetAddressOf(), nullptr, nullptr)) && bitmap;
  }

  void notify() const {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHGetIDListFromObject(item_.Get(), &pidl))) {
      SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, pidl, nullptr);
      CoTaskMemFree(pidl);
    }
  }

private:
  Microsoft::WRL::ComPtr<IThumbnailCache> cache_;
  Microsoft::WRL::ComPtr<IShellItem> item_;
};

template <class Cache>
void repairFile(Cache& cache, const fs::path& file, std::stop_token stop, ThumbnailRefreshResult& result) {
  // The enumerator can return an entry buffered before a slow extraction.
  // Check again before giving a potentially replaced item to the Shell.
  const DWORD attributes = GetFileAttributesW(file.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    ++result.failed;
    return;
  }
  if ((attributes & FILE_ATTRIBUTE_DIRECTORY) || excluded(attributes)) {
    ++result.skipped;
    return;
  }
  if (!cache.open(file)) {
    ++result.failed;
    return;
  }
  // A forced extraction can evict other sizes for this item. Regenerate
  // once, avoiding intermediate opaque copies from very large legacy images.
  if (stop.stop_requested()) return;
  const auto size = cache.cachedSize();
  if (stop.stop_requested()) return;
  if (!size) ++result.skipped;
  else if (!cache.extract((std::min)(size, kMaxThumbnailWidth))) ++result.failed;
  else {
    cache.notify();
    ++result.refreshed;
  }
}

struct Search {
  HANDLE handle;
  ~Search() { if (handle != INVALID_HANDLE_VALUE) FindClose(handle); }
};

template <class Cache>
ThumbnailRefreshResult refresh(const fs::path& directory, bool recursive, std::stop_token stop, Cache& cache) {
  ThumbnailRefreshResult result;
  std::vector<fs::path> pending{localDirectory(directory)};
  while (!pending.empty() && !stop.stop_requested()) {
    auto folder = std::move(pending.back());
    pending.pop_back();
    if (excluded(GetFileAttributesW(folder.c_str()))) continue;
    const auto pattern = folder / L"*";
    WIN32_FIND_DATAW entry{};
    Search search{FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry,
                                   FindExSearchNameMatch, nullptr, 0)};
    if (search.handle == INVALID_HANDLE_VALUE) {
      const DWORD error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND) continue;
      throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot list the selected folder");
    }
    do {
      if (stop.stop_requested()) break;
      const auto attributes = entry.dwFileAttributes;
      if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        if (recursive && !excluded(attributes) && wcscmp(entry.cFileName, L".") && wcscmp(entry.cFileName, L".."))
          pending.emplace_back(folder / entry.cFileName);
        continue;
      }
      const auto* ext = wcsrchr(entry.cFileName, L'.');
      if (!ext || (_wcsicmp(ext, L".wav") && _wcsicmp(ext, L".wave"))) continue;
      if (excluded(attributes)) ++result.skipped;
      else repairFile(cache, folder / entry.cFileName, stop, result);
    } while (FindNextFileW(search.handle, &entry));
    const DWORD error = GetLastError();
    if (!stop.stop_requested() && error != ERROR_NO_MORE_FILES)
      throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot finish listing the folder");
  }
  result.cancelled = stop.stop_requested();
  return result;
}
} // namespace thumbnail_refresh_detail

// The caller initializes COM on its worker thread. Counts are per WAV file.
inline ThumbnailRefreshResult refreshThumbnails(const std::filesystem::path& directory, bool recursive,
                                                std::stop_token stop = {}) {
  thumbnail_refresh_detail::ShellCache cache;
  return thumbnail_refresh_detail::refresh(directory, recursive, stop, cache);
}
} // namespace wpv::installer
