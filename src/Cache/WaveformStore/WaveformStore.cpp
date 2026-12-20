#include "WaveformStore.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <limits>
#include <sstream>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace wpv::cache {
namespace {
constexpr std::uintmax_t kMaxCacheBytes = 64ull * 1024 * 1024;
constexpr std::size_t kMaxCacheEntries = 512;
constexpr std::size_t kMaxDirectoryEntries = 4096;
constexpr unsigned kMaxPoints = 1024 * 1024;
constexpr std::size_t kMaxSignatureBytes = 128 * 1024;
constexpr std::size_t kStampBytes = 2 * sizeof(std::uint64_t);
constexpr bool kNativePointLayout = std::endian::native == std::endian::little &&
    sizeof(audio::WaveformPoint) == 8 && std::is_trivially_copyable_v<audio::WaveformPoint>;
// Version 2 invalidates old envelopes with gaps on very short clips.
constexpr std::array<char, 8> kMagic{'W', 'P', 'V', 'C', '0', '0', '0', '2'};

void append32(std::string& bytes, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFFu));
}
void append64(std::string& bytes, std::uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFFu));
}
std::uint32_t read32(const char* bytes) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
  return value;
}

std::optional<std::string> signature(const std::filesystem::path& source, unsigned targetPoints) {
  if (targetPoints > kMaxPoints) return std::nullopt;
  std::error_code error;
  const auto path = std::filesystem::canonical(source, error);
  if (error) return std::nullopt;
  // MSVC captures the type, size and timestamp in one metadata query.
  const std::filesystem::directory_entry entry(path, error);
  if (error || !entry.is_regular_file(error) || error) return std::nullopt;
  const auto size = entry.file_size(error);
  if (error) return std::nullopt;
  const auto modified = entry.last_write_time(error);
  if (error) return std::nullopt;
  const auto utf8 = path.generic_u8string();
  const auto length = utf8.size() + 1 + sizeof(std::uint32_t) + kStampBytes;
  if (length > kMaxSignatureBytes) return std::nullopt;
  std::string result;
  result.reserve(length);
  result.append(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  result.push_back('\0');
  append32(result, targetPoints);
  append64(result, size);
  append64(result, static_cast<std::uint64_t>(modified.time_since_epoch().count()));
  return result;
}

template <typename String>
std::uint64_t cacheHash(const String& bytes) {
  std::uint64_t hash = 14695981039346656037ull;
  for (const auto byte : bytes) {
    hash ^= static_cast<unsigned char>(byte);
    hash *= 1099511628211ull;
  }
  return hash;
}

std::filesystem::path cachePath(const std::filesystem::path& root, std::uint64_t hash) {
  // The complete signature is also stored and checked inside the file, so a hash
  // collision produces a cache miss instead of returning another source's data.
  char name[] = "wpv-0000000000000000.wpc";
  for (int i = 19; i >= 4; --i) {
    name[i] = "0123456789abcdef"[hash & 15u];
    hash >>= 4;
  }
  return root / name;
}

bool validWaveform(const audio::WaveformData& waveform, unsigned targetPoints) {
  if (waveform.channels != 1 || waveform.points.size() > kMaxPoints ||
      (!waveform.points.empty() && waveform.points.size() != targetPoints)) return false;
  return std::all_of(waveform.points.begin(), waveform.points.end(), [](const auto& point) {
    return std::isfinite(point.min) && std::isfinite(point.max) && point.min >= -1.0f &&
           point.max <= 1.0f && point.min <= point.max;
  });
}

std::optional<audio::WaveformData> readCache(const std::filesystem::path& path, const std::string& expectedSignature, unsigned targetPoints) {
  std::error_code error;
  const std::filesystem::directory_entry entry(path, error);
  if (error || !std::filesystem::is_regular_file(entry.symlink_status(error)) || error) return std::nullopt;
  // LRU updates must not touch the timestamp of a linked external file.
  if (entry.hard_link_count(error) != 1 || error) return std::nullopt;
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return std::nullopt;
  const auto length = input.tellg();
  if (length < 20 || static_cast<std::uint64_t>(length) > kMaxCacheBytes) return std::nullopt;
  input.seekg(0);
  std::array<char, 20> header{};
  input.read(header.data(), header.size());
  if (!input || !std::equal(kMagic.begin(), kMagic.end(), header.begin())) return std::nullopt;
  const auto keyBytes = read32(header.data() + 8);
  const auto count = read32(header.data() + 12);
  const auto channels = read32(header.data() + 16);
  if (keyBytes != expectedSignature.size() || count > kMaxPoints || (count != 0 && count != targetPoints) || channels != 1 ||
      20ull + keyBytes + 8ull * count != static_cast<std::uint64_t>(length)) return std::nullopt;
  std::string key(keyBytes, '\0');
  input.read(key.data(), static_cast<std::streamsize>(key.size()));
  if (!input || key != expectedSignature) return std::nullopt;
  audio::WaveformData result;
  result.channels = channels;
  result.points.resize(count);
  // On Windows the on-disk samples already have WaveformPoint's layout.
  // Avoid allocating a second copy of the complete payload on a cache hit.
  if constexpr (kNativePointLayout) {
    if (count) input.read(reinterpret_cast<char*>(result.points.data()), static_cast<std::streamsize>(count) * 8);
    if (!input) return std::nullopt;
  } else {
    std::array<char, 8> bytes{};
    for (auto& point : result.points) {
      input.read(bytes.data(), bytes.size());
      if (!input) return std::nullopt;
      point.min = std::bit_cast<float>(read32(bytes.data()));
      point.max = std::bit_cast<float>(read32(bytes.data() + 4));
    }
  }
  if (!validWaveform(result, targetPoints)) return std::nullopt;
  return result;
}

// Preview and thumbnail handlers use separate stores, often in separate
// processes. Never queue Explorer behind another optional cache write.
class CacheWriteLock {
public:
#ifdef _WIN32
  explicit CacheWriteLock(const std::filesystem::path& root) {
    const auto key = cacheHash(std::filesystem::canonical(root).generic_u8string());
    const auto name = L"Local\\AudioPreview.Waveforms." + std::to_wstring(key);
    handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
    if (handle_) {
      const auto result = WaitForSingleObject(handle_, 0);
      acquired_ = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
  }
  ~CacheWriteLock() {
    if (acquired_) ReleaseMutex(handle_);
    if (handle_) CloseHandle(handle_);
  }
  explicit operator bool() const { return acquired_; }
private:
  HANDLE handle_ = nullptr;
  bool acquired_ = false;
#else
  explicit CacheWriteLock(const std::filesystem::path&) : lock_(writers_, std::try_to_lock) {}
  explicit operator bool() const { return lock_.owns_lock(); }
private:
  inline static std::mutex writers_;
  std::unique_lock<std::mutex> lock_;
#endif
  CacheWriteLock(const CacheWriteLock&) = delete;
  CacheWriteLock& operator=(const CacheWriteLock&) = delete;
};

std::optional<std::uint64_t> cacheFileHash(const std::filesystem::path& filename) {
  static const std::filesystem::path prefix("wpv-"), suffix(".wpc");
  const auto& name = filename.native();
  if (name.size() != 24 || !name.starts_with(prefix.native()) || !name.ends_with(suffix.native())) return std::nullopt;
  std::uint64_t hash = 0;
  for (unsigned i = 4; i < 20; ++i) {
    const auto ch = name[i];
    hash <<= 4;
    if (ch >= '0' && ch <= '9') hash |= ch - '0';
    else if (ch >= 'a' && ch <= 'f') hash |= ch - 'a' + 10;
    else return std::nullopt;
  }
  return hash;
}

// Keep only the 64-bit filename component while scanning. Construct full
// paths only for entries that must actually be evicted.
struct Entry { std::uint64_t hash; std::filesystem::file_time_type modified; std::uintmax_t bytes; };
bool makeRoom(const std::filesystem::path& root, const std::filesystem::path& destination, std::uintmax_t reserveBytes) {
  std::error_code error;
  std::vector<Entry> entries;
  std::uintmax_t total = 0;
  std::filesystem::directory_iterator iterator(root, error), end;
  if (error) return false;
  std::size_t scanned = 0;
  for (; iterator != end; iterator.increment(error)) {
    if (error || ++scanned > kMaxDirectoryEntries) return false;
    const auto& entry = *iterator;
    const auto hash = cacheFileHash(entry.path().filename());
    if (!hash) continue;
    const auto status = entry.symlink_status(error);
    if (error) return false;
    if (!std::filesystem::is_regular_file(status)) {
      if (entry.path() == destination) return false;
      continue;
    }
    // A replacement consumes one slot, not two. Preserve the old entry
    // until the new contents are ready for atomic publication.
    if (entry.path() == destination) continue;
    const auto size = entry.file_size(error);
    if (error || size > std::numeric_limits<std::uintmax_t>::max() - total) return false;
    const auto modified = entry.last_write_time(error);
    if (error) return false;
    entries.push_back({*hash, modified, size});
    total += size;
  }
  if (error) return false;
  const auto fits = [&] { return entries.size() < kMaxCacheEntries && total <= kMaxCacheBytes - reserveBytes; };
  if (fits()) return true;
  // Usually only the oldest file is needed. Avoid ordering every entry.
  const auto newer = [](const Entry& a, const Entry& b) { return a.modified > b.modified; };
  std::make_heap(entries.begin(), entries.end(), newer);
  while (!entries.empty()) {
    std::pop_heap(entries.begin(), entries.end(), newer);
    const auto& entry = entries.back();
    if (!std::filesystem::remove(cachePath(root, entry.hash), error) || error) return false;
    total -= entry.bytes;
    entries.pop_back();
    if (fits()) return true;
  }
  return false;
}

std::filesystem::path temporaryPath(const std::filesystem::path& destination) {
  static std::atomic<std::uint64_t> sequence{0};
  std::ostringstream suffix;
#ifdef _WIN32
  suffix << '.' << GetCurrentProcessId();
#endif
  suffix << '.' << std::chrono::steady_clock::now().time_since_epoch().count() << '.' << sequence.fetch_add(1) << ".tmp";
  auto path = destination;
  path += suffix.str();
  return path;
}
class TemporaryFile {
public:
  explicit TemporaryFile(std::filesystem::path path) : path_(std::move(path)) {}
  TemporaryFile(const TemporaryFile&) = delete;
  TemporaryFile& operator=(const TemporaryFile&) = delete;
  ~TemporaryFile() {
    std::error_code ignored;
    if (owned_) std::filesystem::remove(path_, ignored);
  }
  bool write(const std::string& bytes) {
#ifdef _WIN32
    const auto file = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    owned_ = true;
    DWORD written = 0;
    const auto ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    return CloseHandle(file) && ok && written == bytes.size();
#else
    auto* file = std::fopen(path_.c_str(), "wbx");
    if (!file) return false;
    owned_ = true;
    const auto written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    return std::fclose(file) == 0 && written == bytes.size();
#endif
  }
  bool publish(const std::filesystem::path& destination) {
#ifdef _WIN32
    if (!MoveFileExW(path_.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return false;
#else
    std::error_code error;
    std::filesystem::rename(path_, destination, error);
    if (error) return false;
#endif
    owned_ = false;
    return true;
  }
private:
  std::filesystem::path path_;
  bool owned_ = false;
};
} // namespace

std::optional<audio::WaveformData> WaveformStore::Load(const std::filesystem::path& source, unsigned targetPoints) {
  if (root_.empty()) return std::nullopt;
  try {
    std::lock_guard lock(mutex_);
    auto captured = signature(source, targetPoints);
    if (!captured) return std::nullopt;
    const std::string_view identity(captured->data(), captured->size() - kStampBytes);
    auto snapshot = std::find_if(capturedSignatures_.begin(), capturedSignatures_.end(), [&](const auto& bytes) {
      return bytes.size() == captured->size() && bytes.starts_with(identity);
    });
    if (snapshot == capturedSignatures_.end()) {
      if (capturedSignatures_.size() >= 128) capturedSignatures_.erase(capturedSignatures_.begin());
      capturedSignatures_.push_back(std::move(*captured));
      snapshot = capturedSignatures_.end() - 1;
    } else {
      *snapshot = std::move(*captured);
    }
    const auto path = cachePath(root_, cacheHash(*snapshot));
    auto waveform = readCache(path, *snapshot, targetPoints);
    if (!waveform) return std::nullopt;
    const auto current = signature(source, targetPoints);
    if (!current || *current != *snapshot) return std::nullopt;
    // Updating the entry timestamp provides inexpensive least-recently-used eviction.
    std::error_code ignored;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ignored);
    return waveform;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

bool WaveformStore::Save(const std::filesystem::path& source, unsigned targetPoints, const audio::WaveformData& waveform) {
  if (root_.empty()) return false;
  try {
    std::lock_guard lock(mutex_);
    if (!validWaveform(waveform, targetPoints)) return false;
    const auto captured = signature(source, targetPoints);
    if (!captured) return false;
    if (std::find(capturedSignatures_.begin(), capturedSignatures_.end(), *captured) == capturedSignatures_.end()) return false;
    std::error_code error;
    std::filesystem::create_directories(root_, error);
    if (error) return false;
    const auto destination = cachePath(root_, cacheHash(*captured));
    const auto serializedBytes = 20ull + captured->size() + waveform.points.size() * 8ull;
    if (serializedBytes > kMaxCacheBytes) return false;
    std::string serialized(kMagic.begin(), kMagic.end());
    serialized.reserve(static_cast<std::size_t>(serializedBytes));
    append32(serialized, static_cast<std::uint32_t>(captured->size()));
    append32(serialized, static_cast<std::uint32_t>(waveform.points.size()));
    append32(serialized, waveform.channels);
    serialized += *captured;
    if constexpr (kNativePointLayout) {
      if (!waveform.points.empty()) {
        serialized.append(reinterpret_cast<const char*>(waveform.points.data()), waveform.points.size() * 8);
      }
    } else {
      for (const auto& point : waveform.points) {
        append32(serialized, std::bit_cast<std::uint32_t>(point.min));
        append32(serialized, std::bit_cast<std::uint32_t>(point.max));
      }
    }
    CacheWriteLock writer(root_);
    if (!writer) return false;
    TemporaryFile temporary(temporaryPath(destination));
    if (!temporary.write(serialized) || !makeRoom(root_, destination, serializedBytes)) return false;
    const auto current = signature(source, targetPoints);
    if (!current || *current != *captured) return false;
    return temporary.publish(destination);
  } catch (const std::exception&) {
    return false;
  }
}
} // namespace wpv::cache
