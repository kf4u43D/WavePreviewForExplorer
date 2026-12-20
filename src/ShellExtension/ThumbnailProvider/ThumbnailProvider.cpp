#include "ThumbnailProvider.h"
#include "BitmapConversion.h"
#include "ComModule.h"
#include "Decoders/WavDecoder.h"
#include "ShellLogging.h"
#include "ShellCacheUtils.h"
#include "StreamSource.h"
#include "WaveformStore/WaveformStore.h"
#include <algorithm>
#include <chrono>
#include <new>
#include <utility>

namespace wpv::shell {
namespace {
// Explorer requests thumbnails synchronously. Bound decoding work, while a
// completed cache hit and the asynchronous preview remain available regardless
// of the size of the original file. A blocked OS read cannot be preempted.
constexpr auto kDecodeBudget = std::chrono::seconds(1);
using Clock = std::chrono::steady_clock;

Result<audio::WaveformData> decodeStream(IStream& stream, unsigned width,
                                          std::vector<unsigned char>& sequentialBytes,
                                          Clock::time_point deadline) {
  using Waveform = Result<audio::WaveformData>;
  audio::WavDecoder decoder;
  if (!sequentialBytes.empty()) return decoder.ReadWaveformPreview(sequentialBytes, width, {}, deadline);

  STATSTG stat{};
  auto size = SUCCEEDED(stream.Stat(&stat, STATFLAG_NONAME)) ? stat.cbSize.QuadPart : 0;
  if (size > kMaxStreamBytes) return Waveform::Error("Stream too large");
  if (StreamDeadlineReached(deadline)) return Waveform::Error("Deadline exceeded");
  const auto seek = stream.Seek({}, STREAM_SEEK_SET, nullptr);
  if (SUCCEEDED(seek) && !size && !StreamDeadlineReached(deadline)) {
    // Some virtual folders support positioning but not Stat. Avoid buffering
    // the whole audio stream if the end cursor provides its length.
    ULARGE_INTEGER end{};
    if (SUCCEEDED(stream.Seek({}, STREAM_SEEK_END, &end))) size = end.QuadPart;
    if (size > kMaxStreamBytes) return Waveform::Error("Stream too large");
    if (StreamDeadlineReached(deadline)) return Waveform::Error("Deadline exceeded");
    if (FAILED(stream.Seek({}, STREAM_SEEK_SET, nullptr))) return Waveform::Error("Cannot rewind audio stream");
  }
  if (size && SUCCEEDED(seek)) {
    StreamSource source(stream, size, {}, deadline);
    return decoder.ReadWaveformPreview(source, width, {}, deadline);
  }
  if (FAILED(seek) && seek != STG_E_INVALIDFUNCTION && seek != E_NOTIMPL) {
    return Waveform::Error("Cannot seek to the start of the audio stream");
  }
  if (FAILED(ReadSequentialStream(stream, sequentialBytes, {}, deadline))) return Waveform::Error("Stream read failed");
  return decoder.ReadWaveformPreview(sequentialBytes, width, {}, deadline);
}

Result<HBITMAP> render(const Result<audio::WaveformData>& waveform, unsigned width) {
  if (!waveform) return Result<HBITMAP>::Error(waveform.error());
  return CreateWaveformBitmap(waveform.value(), width);
}
} // namespace

ThumbnailProvider::ThumbnailProvider() {
  LogShellDebug(L"ThumbnailProvider created");
  ComModuleAddObject();
}

ThumbnailProvider::~ThumbnailProvider() {
  LogShellDebug(L"ThumbnailProvider destroyed");
  stream_.Reset();
  ComModuleReleaseObject();
}

HRESULT ThumbnailProvider::QueryInterface(REFIID riid, void** object) {
  if (object == nullptr) return E_POINTER;
  *object = nullptr;

  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IThumbnailProvider)) {
    *object = static_cast<IThumbnailProvider*>(this);
  } else if (IsEqualIID(riid, IID_IInitializeWithFile)) {
    *object = static_cast<IInitializeWithFile*>(this);
  } else if (IsEqualIID(riid, IID_IInitializeWithStream)) {
    *object = static_cast<IInitializeWithStream*>(this);
  } else {
    LogShellDebug(L"ThumbnailProvider QueryInterface no interface");
    return E_NOINTERFACE;
  }

  AddRef();
  return S_OK;
}

ULONG ThumbnailProvider::AddRef() {
  return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG ThumbnailProvider::Release() {
  const auto count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
  if (count == 0) {
    delete this;
  }
  return count;
}

HRESULT ThumbnailProvider::Initialize(LPCWSTR filePath, DWORD mode) {
  UNREFERENCED_PARAMETER(mode);
  LogShellDebug(L"ThumbnailProvider Initialize(file)");
  if (filePath == nullptr || filePath[0] == L'\0') return E_INVALIDARG;
  if (initialized_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);

  try {
    filePath_ = std::filesystem::absolute(filePath);
    initialized_ = true;
    return S_OK;
  } catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
  } catch (...) {
    return E_FAIL;
  }
}

HRESULT ThumbnailProvider::Initialize(IStream* stream, DWORD mode) {
  UNREFERENCED_PARAMETER(mode);
  LogShellDebug(L"ThumbnailProvider Initialize(stream)");
  if (stream == nullptr) return E_POINTER;
  if (initialized_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);

  try {
    stream_ = stream;
    initialized_ = true;
    return S_OK;
  } catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
  } catch (...) {
    return E_FAIL;
  }
}

HRESULT ThumbnailProvider::GetThumbnail(UINT sizePixels, HBITMAP* bitmap, WTS_ALPHATYPE* alphaType) {
  LogShellDebug(L"ThumbnailProvider GetThumbnail");
  if (bitmap) *bitmap = nullptr;
  if (alphaType) *alphaType = WTSAT_UNKNOWN;
  if (!bitmap || !alphaType) return E_POINTER;
  if (!sizePixels) return E_INVALIDARG;
  if (!initialized_) return E_UNEXPECTED;

  try {
    const auto width = std::min(sizePixels, kMaxThumbnailWidth);
    const auto deadline = Clock::now() + kDecodeBudget;
    auto rendered = stream_ ? render(decodeStream(*stream_.Get(), width, sequentialBytes_, deadline), width)
                            : RenderThumbnailForFile(filePath_, width);
    if (!rendered) {
      LogShellDebug(L"ThumbnailProvider rendering failed");
      return StreamDeadlineReached(deadline) ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : E_FAIL;
    }

    *bitmap = rendered.value();
    *alphaType = WTSAT_ARGB;
    return S_OK;
  } catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
  } catch (...) {
    return E_FAIL;
  }
}

Result<HBITMAP> ThumbnailProvider::RenderThumbnailForFile(const std::filesystem::path& path,
                                                          unsigned sizePixels) const {
  if (sizePixels == 0) return Result<HBITMAP>::Error("Invalid thumbnail size");

  const auto width = std::min(sizePixels, kMaxThumbnailWidth);
  const auto deadline = Clock::now() + kDecodeBudget;
  cache::WaveformStore store(WaveformCacheDirectory());
  auto cached = store.Load(path, width);
  if (cached) return CreateWaveformBitmap(*cached, width);
  const auto waveform = audio::WavDecoder{}.ReadWaveformPreview(path, width, {}, deadline);
  if (waveform && !StreamDeadlineReached(deadline)) store.Save(path, width, waveform.value());
  return render(waveform, width);
}

} // namespace wpv::shell
