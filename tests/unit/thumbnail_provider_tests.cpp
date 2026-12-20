#include "ThumbnailProvider/ThumbnailProvider.h"
#include "ThumbnailProvider/BitmapConversion.h"
#include "Render/WaveformBitmapRenderer.h"
#include "StreamSource.h"
#include <algorithm>
#include <array>
#include <cstring>
#include "TestCase.h"
#include <limits>

namespace {
using wpv::shell::ThumbnailProvider;

// Mono PCM16 at 8 kHz, with two frames and a 4-byte metadata chunk.
constexpr unsigned char wav[] = {
    'R','I','F','F', 52,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0,
    1,0,1,0, 0x40,0x1f,0,0, 0x80,0x3e,0,0, 2,0,16,0,
    'J','U','N','K', 4,0,0,0, 0,0,0,0, 'd','a','t','a', 4,0,0,0, 0,128,255,127};

class ThumbnailStream final : public IStream {
public:
  ULONG refs = 1;
  ULONG reads = 0;
  ULONG bytesRead = 0;
  ULONG position = 0;
  bool seekable = true;
  bool supportsStat = true;
  bool badCount = false;
  std::uint64_t size = sizeof(wav);
  std::stop_source* cancelOnRead = nullptr;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (iid != IID_IUnknown && iid != IID_IStream && iid != IID_ISequentialStream) return E_NOINTERFACE;
    *object = static_cast<IStream*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override { return --refs; } // The test owns this stack object.
  HRESULT STDMETHODCALLTYPE Read(void* data, ULONG count, ULONG* read) override {
    ++reads;
    if (cancelOnRead) cancelOnRead->request_stop();
    if (badCount) {
      *read = count + 1;
      return S_OK;
    }
    // Deliberately return partial reads even for small requests.
    *read = std::min({count, 3ul, static_cast<ULONG>(sizeof(wav)) - position});
    std::memcpy(data, wav + position, *read);
    position += *read;
    bytesRead += *read;
    return *read == count ? S_OK : S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* result) override {
    if (seekable && origin == STREAM_SEEK_END && offset.QuadPart == 0) {
      position = sizeof(wav);
      if (result) result->QuadPart = position;
      return S_OK;
    }
    if (!seekable || origin != STREAM_SEEK_SET || offset.QuadPart < 0 ||
        offset.QuadPart > static_cast<LONGLONG>(sizeof(wav))) return STG_E_INVALIDFUNCTION;
    position = static_cast<ULONG>(offset.QuadPart);
    if (result) result->QuadPart = position;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override {
    if (!seekable || !supportsStat) return E_NOTIMPL;
    *stat = {};
    stat->type = STGTY_STREAM;
    stat->cbSize.QuadPart = size;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }
};

void checkBitmap(ThumbnailProvider& provider, UINT requested, LONG width, LONG height) {
  HBITMAP bitmap = nullptr;
  WTS_ALPHATYPE alpha = WTSAT_UNKNOWN;
  ASSERT_EQ(provider.GetThumbnail(requested, &bitmap, &alpha), S_OK);
  ASSERT_NE(bitmap, nullptr);
  BITMAP info{};
  EXPECT_NE(GetObjectW(bitmap, sizeof(info), &info), 0);
  EXPECT_TRUE(DeleteObject(bitmap));
  EXPECT_EQ(alpha, WTSAT_ARGB);
  EXPECT_EQ(info.bmWidth, width);
  EXPECT_EQ(info.bmHeight, height);
  EXPECT_EQ(info.bmBitsPixel, 32u);
}

TEST(Thumbnail, DefersStreamReadsSkipsMetadataAndBoundsDimensions) {
  ThumbnailStream stream;
  stream.position = 10;
  {
    ThumbnailProvider provider;
    ASSERT_EQ(provider.Initialize(&stream, STGM_READ), S_OK);
    EXPECT_EQ(provider.Initialize(L"another.wav", STGM_READ), HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED));
    EXPECT_EQ(stream.refs, 2u);
    EXPECT_EQ(stream.reads, 0u);
    checkBitmap(provider, 16, 16, 16);
    EXPECT_EQ(stream.bytesRead, sizeof(wav) - 4);
    checkBitmap(provider, std::numeric_limits<UINT>::max(), 256, 256);
  }
  EXPECT_EQ(stream.refs, 1u);
}

TEST(Thumbnail, ReusesForwardOnlyStreamForAnotherSize) {
  ThumbnailStream stream;
  stream.seekable = false;
  ThumbnailProvider provider;
  ASSERT_EQ(provider.Initialize(&stream, STGM_READ), S_OK);
  checkBitmap(provider, 256, 256, 256);
  EXPECT_EQ(stream.bytesRead, sizeof(wav));
  const auto reads = stream.reads;
  checkBitmap(provider, 32, 32, 32);
  checkBitmap(provider, 96, 96, 96);
  checkBitmap(provider, 48, 48, 48);
  checkBitmap(provider, 256, 256, 256);
  EXPECT_EQ(stream.reads, reads);
}

TEST(Thumbnail, SkipsMetadataEvenWhenStatIsUnavailable) {
  ThumbnailStream stream;
  stream.supportsStat = false;
  ThumbnailProvider provider;
  ASSERT_EQ(provider.Initialize(&stream, STGM_READ), S_OK);
  checkBitmap(provider, 256, 256, 256);
  EXPECT_EQ(stream.bytesRead, sizeof(wav) - 4);
}

TEST(Thumbnail, ExpiredBudgetSkipsBothStreamPaths) {
  ThumbnailStream stream;
  const auto expired = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
  wpv::shell::StreamSource source(stream, stream.size, {}, expired);
  std::array<unsigned char, 12> buffer{};
  EXPECT_FALSE(source.read(0, buffer));
  std::vector<unsigned char> bytes;
  EXPECT_EQ(wpv::shell::ReadSequentialStream(stream, bytes, {}, expired), HRESULT_FROM_WIN32(ERROR_TIMEOUT));
  EXPECT_EQ(stream.reads, 0u);
  EXPECT_TRUE(bytes.empty());
}

TEST(Thumbnail, SquareIconKeepsPeaksAndSilenceCentredAcrossExplorerSizes) {
  for (const auto width : {1u, 2u, 3u, 16u, 32u, 48u, 95u, 96u, 256u}) {
    for (const auto peak : {0.0f, 1.0f}) {
      const wpv::audio::WaveformData wave{1, {{-peak, peak}}};
      const auto bitmap = wpv::shell::CreateWaveformBitmap(wave, width);
      ASSERT_TRUE(bitmap);
      BITMAP info{};
      ASSERT_NE(GetObjectW(bitmap.value(), sizeof(info), &info), 0);
      EXPECT_EQ(info.bmWidth, static_cast<LONG>(width));
      EXPECT_EQ(info.bmHeight, info.bmWidth);
      const auto* pixels = static_cast<const std::uint32_t*>(info.bmBits);
      ASSERT_TRUE(pixels);
      const auto inset = (width + 2) / 5;
      for (UINT y = 0; y < width; ++y) {
        const bool active = peak == 0 ? y == width / 2 : y >= inset && y < width - inset;
        EXPECT_EQ(pixels[y * width], active ? 0xff0078d4u : 0u);
        EXPECT_EQ(pixels[y * width + width - 1], pixels[y * width]);
      }
      EXPECT_TRUE(DeleteObject(bitmap.value()));
    }
  }
}

TEST(Thumbnail, TransparentDibBackgroundLeavesTheWaveformVisibleAcrossThemes) {
  const wpv::audio::WaveformData wave{1, {{-0.25f, 0.25f}}};
  auto bitmap = wpv::shell::CreateWaveformBitmap(wave, 64);
  ASSERT_TRUE(bitmap);
  BITMAP info{};
  ASSERT_NE(GetObjectW(bitmap.value(), sizeof(info), &info), 0);
  const auto* pixels = static_cast<const std::uint32_t*>(info.bmBits);
  ASSERT_TRUE(pixels);
  EXPECT_EQ(pixels[0], 0u);
  EXPECT_EQ(pixels[info.bmWidth * info.bmHeight - 1], 0u);
  EXPECT_EQ(pixels[info.bmWidth * (info.bmHeight / 2)], 0xff0078d4u);
  EXPECT_TRUE(DeleteObject(bitmap.value()));
}

TEST(Thumbnail, DirectDibPixelsMatchRgbAndRejectMismatchedDimensions) {
  using wpv::audio::WaveformBitmapRenderer;
  const wpv::audio::WaveformData waveform{1, {{-1.0f, 0.75f}, {0.0f, 0.0f}, {0.25f, 1.0f}}};
  for (const auto width : {1u, 2u, 3u, 9u, 128u}) {
    const wpv::audio::WaveformBitmapOptions shape{width, 17};
    const auto rgb = WaveformBitmapRenderer::RenderToRgb(waveform, shape);
    ASSERT_TRUE(rgb);
    std::vector<std::uint32_t> bgra(width * shape.height);
    ASSERT_TRUE(WaveformBitmapRenderer::RenderToBgra(waveform, shape, bgra));
    for (std::size_t i = 0; i < bgra.size(); ++i) {
      const auto* pixel = rgb.value().pixels.data() + i * 3;
      const auto expected = 0xff000000u | (pixel[0] << 16) | (pixel[1] << 8) | pixel[2];
      EXPECT_EQ(bgra[i], expected);
    }
    bgra.pop_back();
    EXPECT_FALSE(WaveformBitmapRenderer::RenderToBgra(waveform, shape, bgra));
  }
}

TEST(Thumbnail, RejectsInvalidRequestsAndOversizeStreamWithoutReading) {
  ThumbnailStream stream;
  stream.size = wpv::shell::kMaxStreamBytes + 1;
  ThumbnailProvider provider;
  HBITMAP bitmap = nullptr;
  WTS_ALPHATYPE alpha = WTSAT_ARGB;
  EXPECT_EQ(provider.GetThumbnail(256, nullptr, &alpha), E_POINTER);
  EXPECT_EQ(alpha, WTSAT_UNKNOWN);
  EXPECT_EQ(provider.GetThumbnail(256, &bitmap, &alpha), E_UNEXPECTED);
  ASSERT_EQ(provider.Initialize(&stream, STGM_READ), S_OK);
  EXPECT_EQ(provider.GetThumbnail(0, &bitmap, &alpha), E_INVALIDARG);
  EXPECT_TRUE(FAILED(provider.GetThumbnail(32, &bitmap, &alpha)));
  EXPECT_EQ(stream.reads, 0u);
  EXPECT_EQ(bitmap, nullptr);
}

TEST(Thumbnail, RejectsInvalidReadCountsOnBothStreamPaths) {
  for (const bool seekable : {true, false}) {
    ThumbnailStream stream;
    stream.badCount = true;
    stream.seekable = seekable;
    ThumbnailProvider provider;
    ASSERT_EQ(provider.Initialize(&stream, STGM_READ), S_OK);
    HBITMAP bitmap = nullptr;
    WTS_ALPHATYPE alpha = WTSAT_ARGB;
    EXPECT_TRUE(FAILED(provider.GetThumbnail(64, &bitmap, &alpha)));
    EXPECT_EQ(stream.reads, 1u);
    EXPECT_EQ(bitmap, nullptr);
    EXPECT_EQ(alpha, WTSAT_UNKNOWN);
  }
}

TEST(Thumbnail, CancelsBetweenPartialStreamReads) {
  ThumbnailStream stream;
  std::stop_source stop;
  stream.cancelOnRead = &stop;
  wpv::shell::StreamSource source(stream, stream.size, stop.get_token());
  std::array<unsigned char, 12> buffer{};
  EXPECT_FALSE(source.read(0, buffer));
  EXPECT_EQ(stream.reads, 1u);
}

TEST(Thumbnail, SequentialCancellationDoesNotPublishPartialBytes) {
  ThumbnailStream stream;
  stream.seekable = false;
  std::stop_source stop;
  stream.cancelOnRead = &stop;
  std::vector<unsigned char> bytes;
  EXPECT_EQ(wpv::shell::ReadSequentialStream(stream, bytes, stop.get_token()), E_ABORT);
  EXPECT_EQ(stream.reads, 1u);
  EXPECT_TRUE(bytes.empty());
}
} // namespace
