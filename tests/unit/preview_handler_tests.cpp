#include "PreviewHandler/PreviewHandler.h"
#include "ComModule.h"
#include "TestCase.h"
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#include <shlobj.h>
#include <wrl/client.h>

namespace wpv::shell {
struct PreviewHandlerTestAccess {
  static bool Loading(const PreviewHandler& p) { return p.loading_ || p.audioLoading_; }
  static void ExpireLoad(PreviewHandler& p) { p.loadStarted_ -= 30001; p.PollLoad(); }
  static bool Loaded(const PreviewHandler& p) { return p.hasMetadata_; }
  static bool AudioEmpty(const PreviewHandler& p) { return !p.pcm_; }
  static const auto& Pcm(const PreviewHandler& p) { ASSERT_TRUE(p.pcm_); return *p.pcm_; }
  static bool Buffered(const PreviewHandler& p) { return p.bufferedStream_ != nullptr; }
  static HBITMAP Surface(const PreviewHandler& p) { return p.surface_.image; }
  static HRESULT CreateWithTheme(PreviewHandler& p, PreviewTheme (*reader)() noexcept) {
    p.readTheme_ = reader;
    return p.CreatePreviewWindow();
  }
  static const PreviewTheme& Theme(const PreviewHandler& p) { return p.theme_; }
  static void TickTheme(HWND window) { SendMessageW(window, WM_TIMER, PreviewHandler::kThemeTimerId, 0); }
  static void SimulatePlayback(PreviewHandler& p, double elapsed) {
    p.isPlaying_ = true;
    p.elapsed_ = elapsed;
  }
  static void Stop(PreviewHandler& p) { p.StopPlayback(); }
  static HWND Button(const PreviewHandler& p) { return p.playButton_; }
  static void EnableKeys(PreviewHandler& p, bool space) { p.spaceToPlay_ = space; p.enableAudio_ = true; p.Refresh(); }
  static const std::filesystem::path& Path(const PreviewHandler& p) { return p.filePath_; }
  static unsigned SampleRate(const PreviewHandler& p) { return p.metadata_.sampleRate; }
  static void DisableAutoplay(PreviewHandler& p) { p.autoPlay_ = false; }
  static HRESULT PrepareAudio(PreviewHandler& p) {
    const auto hr = p.BeginLoad(true);
    p.playWhenReady_ = false; // Test conversion without playing audio on the user's device.
    return hr;
  }
};
}
namespace {
using wpv::shell::PreviewHandler;
using wpv::shell::PreviewTheme;
using Access = wpv::shell::PreviewHandlerTestAccess;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

bool pumpUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 5s) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (!condition() && std::chrono::steady_clock::now() < end) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    std::this_thread::sleep_for(1ms);
  }
  return condition();
}
std::vector<unsigned char> wavBytes() {
  std::vector<unsigned char> bytes(52);
  const auto put = [&](std::size_t offset, unsigned value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes[offset + i] = static_cast<unsigned char>(value >> (i * 8));
  };
  std::memcpy(bytes.data(), "RIFF", 4); put(4, 44, 4);
  std::memcpy(bytes.data() + 8, "WAVEfmt ", 8); put(16, 16, 4);
  put(20, 1, 2); put(22, 1, 2); put(24, 44100, 4); put(28, 88200, 4);
  put(32, 2, 2); put(34, 16, 2); std::memcpy(bytes.data() + 36, "data", 4); put(40, 8, 4);
  put(44, 0x8000, 2); put(46, 0x7fff, 2);
  return bytes;
}
ComPtr<IStream> memoryStream() {
  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return {};
  const auto bytes = wavBytes();
  ULONG written = 0;
  if (FAILED(stream->Write(bytes.data(), static_cast<ULONG>(bytes.size()), &written))) return {};
  LARGE_INTEGER zero{};
  stream->Seek(zero, STREAM_SEEK_SET, nullptr);
  return stream;
}
class PreviewTest : public ::wpv::test::Fixture {
protected:
  HWND host = nullptr;
  std::filesystem::path root, path;
  HRESULT com = E_FAIL;
  void SetUp() override {
    com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ASSERT_TRUE(SUCCEEDED(com));
    GUID guid{};
    ASSERT_EQ(CoCreateGuid(&guid), S_OK);
    wchar_t id[40]{};
    StringFromGUID2(guid, id, 40);
    root = std::filesystem::temp_directory_path() / (std::wstring(L"wpv-preview-") + id);
    std::filesystem::create_directories(root);
    path = root / L"sample.wav";
    const auto bytes = wavBytes();
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    file.close();
    host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 400, 300,
                          nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(host, nullptr);
  }
  void TearDown() override {
    if (host) DestroyWindow(host);
    // Let canceled workers release their marshaled interfaces in this apartment.
    EXPECT_TRUE(pumpUntil([] { return wpv::shell::ComModuleCanUnload(); }));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    if (SUCCEEDED(com)) CoUninitialize();
  }
  void show(PreviewHandler& preview) {
    Access::DisableAutoplay(preview);
    RECT rect{0, 0, 360, 240};
    ASSERT_EQ(preview.SetWindow(host, &rect), S_OK);
    ASSERT_EQ(preview.DoPreview(), S_OK);
  }
};
TEST_F(PreviewTest, FileAndStreamUseSharedDecoderAndDeferAudioConversion) {
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  EXPECT_FALSE(Access::Loaded(preview));
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  ASSERT_TRUE(Access::Loaded(preview));
  EXPECT_EQ(Access::SampleRate(preview), 44100u);
  EXPECT_TRUE(Access::AudioEmpty(preview));
  ASSERT_EQ(Access::PrepareAudio(preview), S_OK);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_FALSE(Access::AudioEmpty(preview));
  const auto& pcm = Access::Pcm(preview);
  EXPECT_EQ(pcm.channels, 1u);
  EXPECT_EQ(pcm.sampleRate, 44100u);
  EXPECT_EQ(pcm.samples, (std::vector<unsigned char>{0, 128, 255, 127, 0, 0, 0, 0}));
  ASSERT_EQ(preview.Unload(), S_OK);

  auto stream = memoryStream();
  ASSERT_NE(stream.Get(), nullptr);
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_FALSE(Access::Buffered(preview));
  EXPECT_TRUE(Access::Loaded(preview));
  EXPECT_EQ(Access::SampleRate(preview), 44100u);
  EXPECT_TRUE(Access::AudioEmpty(preview));
  ASSERT_EQ(Access::PrepareAudio(preview), S_OK);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_FALSE(Access::AudioEmpty(preview));
}
TEST_F(PreviewTest, ShellItemRetainsAbsolutePathOutsideWorkingDirectory) {
  ComPtr<IShellItem> item;
  ASSERT_EQ(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)), S_OK);
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(item.Get(), STGM_READ), S_OK);
  EXPECT_TRUE(Access::Path(preview).is_absolute());
  EXPECT_TRUE(std::filesystem::equivalent(Access::Path(preview), path));
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_TRUE(Access::Loaded(preview));
}
TEST_F(PreviewTest, MissingFileFailsAsynchronously) {
  PreviewHandler preview;
  const auto missing = root / L"missing.wav";
  ASSERT_EQ(preview.Initialize(missing.c_str(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_FALSE(Access::Loaded(preview));
}
TEST_F(PreviewTest, LateInitializationCreatesTheRequestedPreview) {
  PreviewHandler preview;
  RECT rect{5, 6, 285, 226};
  EXPECT_EQ(preview.SetWindow(nullptr, &rect), E_INVALIDARG);
  ASSERT_EQ(preview.SetWindow(host, &rect), S_OK);
  ASSERT_EQ(preview.DoPreview(), S_OK);
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  Access::DisableAutoplay(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  HWND child = nullptr;
  EXPECT_EQ(preview.GetWindow(&child), S_OK);
  EXPECT_EQ(GetParent(child), host);
  EXPECT_EQ(preview.Unload(), S_OK);
  EXPECT_EQ(preview.Unload(), S_OK);
}
TEST_F(PreviewTest, WindowClassRemovedAfterLastPreviewCloses) {
  PreviewHandler first, second;
  ASSERT_EQ(first.Initialize(path.c_str(), STGM_READ), S_OK);
  ASSERT_EQ(second.Initialize(path.c_str(), STGM_READ), S_OK);
  show(first); show(second);
  WNDCLASSEXW info{};
  info.cbSize = sizeof(info);
  EXPECT_TRUE(GetClassInfoExW(GetModuleHandleW(nullptr), L"AudioPreviewPreviewWindow", &info));
  ASSERT_EQ(first.Unload(), S_OK);
  EXPECT_TRUE(GetClassInfoExW(GetModuleHandleW(nullptr), L"AudioPreviewPreviewWindow", &info));
  ASSERT_EQ(second.Unload(), S_OK);
  EXPECT_FALSE(GetClassInfoExW(GetModuleHandleW(nullptr), L"AudioPreviewPreviewWindow", &info));
  ASSERT_EQ(first.Initialize(path.c_str(), STGM_READ), S_OK);
  show(first);
  EXPECT_TRUE(GetClassInfoExW(GetModuleHandleW(nullptr), L"AudioPreviewPreviewWindow", &info));
}
TEST_F(PreviewTest, RapidSelectionAndParentDestructionReleaseAllWorkers) {
  PreviewHandler preview;
  for (unsigned i = 0; i != 25; ++i) {
    ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
    show(preview);
  }
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_TRUE(Access::Loaded(preview));
  DestroyWindow(host);
  host = nullptr;
  HWND child = nullptr;
  EXPECT_EQ(preview.GetWindow(&child), E_FAIL);
  host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 400, 300,
                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  ASSERT_NE(host, nullptr);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_TRUE(Access::Loaded(preview));
  EXPECT_EQ(preview.Unload(), S_OK);
}

// A free-threaded stream with a controlled slow Read. No disk/network delay and
// no installed COM registration are needed to exercise Unload while IO is busy.
class SlowStream final : public IStream {
public:
  std::atomic<ULONG> refs{1};
  HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ComPtr<IUnknown> marshaler;
  std::vector<unsigned char> bytes = wavBytes();
  std::size_t position = 0;
  bool seekable = true;
  std::uint64_t reportedSize = 0;
  SlowStream() { CoCreateFreeThreadedMarshaler(static_cast<IStream*>(this), &marshaler); }
  ~SlowStream() { CloseHandle(entered); CloseHandle(resume); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (iid == IID_IUnknown || iid == IID_IStream || iid == IID_ISequentialStream) {
      *object = static_cast<IStream*>(this); AddRef(); return S_OK;
    }
    if (iid == IID_IMarshal && marshaler) return marshaler->QueryInterface(iid, object);
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override { const auto n = --refs; if (!n) delete this; return n; }
  HRESULT STDMETHODCALLTYPE Read(void* data, ULONG count, ULONG* read) override {
    SetEvent(entered);
    if (WaitForSingleObject(resume, 5000) != WAIT_OBJECT_0) return STG_E_READFAULT;
    const auto size = static_cast<ULONG>(std::min<std::size_t>(count, bytes.size() - position));
    std::memcpy(data, bytes.data() + position, size); position += size;
    if (read) *read = size;
    return size == count ? S_OK : S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* result) override {
    if (!seekable || origin != STREAM_SEEK_SET || offset.QuadPart != 0) return STG_E_INVALIDFUNCTION;
    position = 0; if (result) result->QuadPart = 0; return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override {
    if (!stat) return E_POINTER;
    *stat = {}; stat->type = STGTY_STREAM;
    stat->cbSize.QuadPart = reportedSize ? reportedSize : bytes.size();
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
TEST_F(PreviewTest, ExpiredReadDoesNotBlockOrReplaceTheNextSelection) {
  ComPtr<SlowStream> blocked;
  blocked.Attach(new SlowStream());
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(blocked.Get(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return WaitForSingleObject(blocked->entered, 0) == WAIT_OBJECT_0; }));
  Access::ExpireLoad(preview);
  EXPECT_FALSE(Access::Loading(preview));
  EXPECT_FALSE(Access::Loaded(preview));
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  Access::DisableAutoplay(preview);
  EXPECT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }, 2s));
  SetEvent(blocked->resume);
  EXPECT_EQ(Access::Path(preview), path);
}

TEST_F(PreviewTest, UnloadDoesNotWaitForSlowStreamAndDiscardsOldResult) {
  ComPtr<SlowStream> stream;
  stream.Attach(new SlowStream());
  ASSERT_NE(stream->marshaler.Get(), nullptr);
  stream->bytes[24] = 0x22; stream->bytes[25] = 0x56; // Old preview: 22050 Hz.
  stream->bytes[28] = 0x44; stream->bytes[29] = 0xac;
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  EXPECT_EQ(WaitForSingleObject(stream->entered, 0), static_cast<DWORD>(WAIT_TIMEOUT));
  show(preview);
  const bool entered = pumpUntil([&] { return WaitForSingleObject(stream->entered, 0) == WAIT_OBJECT_0; });
  if (!entered) SetEvent(stream->resume);
  ASSERT_TRUE(entered);
  const auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(preview.Unload(), S_OK);
  EXPECT_LT(std::chrono::steady_clock::now() - start, 250ms);
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  show(preview);
  SetEvent(stream->resume);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview) && stream->refs.load() == 1; }));
  EXPECT_TRUE(Access::Loaded(preview));
  EXPECT_EQ(Access::SampleRate(preview), 44100u);
  EXPECT_TRUE(Access::Path(preview).is_absolute());
  EXPECT_TRUE(std::filesystem::equivalent(Access::Path(preview), path));
}

TEST_F(PreviewTest, RecreatedParentDoesNotShareStreamCursorWithCanceledRead) {
  ComPtr<SlowStream> stream;
  stream.Attach(new SlowStream());
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  show(preview);
  const bool entered = pumpUntil([&] { return WaitForSingleObject(stream->entered, 0) == WAIT_OBJECT_0; });
  if (!entered) SetEvent(stream->resume);
  ASSERT_TRUE(entered);
  DestroyWindow(host);
  host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 400, 300,
                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  ASSERT_NE(host, nullptr);
  show(preview);
  SetEvent(stream->resume);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_TRUE(Access::Loaded(preview));
  EXPECT_EQ(Access::SampleRate(preview), 44100u);
}

TEST_F(PreviewTest, IndependentStreamLoadsWhileAnotherCursorIsBlocked) {
  ComPtr<SlowStream> blocked;
  blocked.Attach(new SlowStream());
  PreviewHandler first, second;
  ASSERT_EQ(first.Initialize(blocked.Get(), STGM_READ), S_OK);
  show(first);
  ASSERT_TRUE(pumpUntil([&] { return WaitForSingleObject(blocked->entered, 0) == WAIT_OBJECT_0; }));
  const auto other = memoryStream();
  ASSERT_EQ(second.Initialize(other.Get(), STGM_READ), S_OK);
  show(second);
  EXPECT_TRUE(pumpUntil([&] { return Access::Loaded(second); }, 2s));
  EXPECT_TRUE(Access::Loading(first));
  SetEvent(blocked->resume);
  EXPECT_TRUE(pumpUntil([&] { return Access::Loaded(first); }));
}
TEST_F(PreviewTest, OversizeStreamFailsBeforeReadingAndNextSelectionRecovers) {
  ComPtr<SlowStream> stream;
  stream.Attach(new SlowStream());
  stream->reportedSize = 256ull * 1024 * 1024 + 1;
  SetEvent(stream->resume);
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_FALSE(Access::Loaded(preview));
  EXPECT_EQ(WaitForSingleObject(stream->entered, 0), static_cast<DWORD>(WAIT_TIMEOUT));
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  Access::DisableAutoplay(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
}

TEST_F(PreviewTest, ForwardOnlyStreamSupportsDeferredPlaybackAndParentRecreation) {
  ComPtr<SlowStream> stream;
  stream.Attach(new SlowStream());
  stream->seekable = false;
  SetEvent(stream->resume);
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  EXPECT_TRUE(Access::Buffered(preview));
  DestroyWindow(host);
  host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 400, 300,
                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  ASSERT_NE(host, nullptr);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  ASSERT_EQ(Access::PrepareAudio(preview), S_OK);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_EQ(Access::Pcm(preview).samples.size(), 8u);
  ASSERT_EQ(preview.Unload(), S_OK);
  EXPECT_FALSE(Access::Buffered(preview));
  EXPECT_TRUE(Access::AudioEmpty(preview));
}

TEST_F(PreviewTest, SpaceRespectsSettingsAndCancelAbandonsConversion) {
  ComPtr<SlowStream> stream;
  stream.Attach(new SlowStream());
  SetEvent(stream->resume);
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(stream.Get(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  ResetEvent(stream->entered);
  ResetEvent(stream->resume);
  MSG key{};
  key.message = WM_KEYDOWN;
  key.wParam = VK_SPACE;
  Access::EnableKeys(preview, false);
  EXPECT_EQ(preview.TranslateAccelerator(&key), S_FALSE);
  SendMessageW(Access::Button(preview), WM_KEYDOWN, VK_SPACE, 0);
  EXPECT_FALSE(Access::Loading(preview));
  Access::EnableKeys(preview, true);
  ASSERT_EQ(preview.TranslateAccelerator(&key), S_OK);
  EXPECT_TRUE(pumpUntil([&] { return WaitForSingleObject(stream->entered, 0) == WAIT_OBJECT_0; }, 2s));
  key.lParam = 1LL << 30;
  EXPECT_EQ(preview.TranslateAccelerator(&key), S_OK);
  EXPECT_TRUE(Access::Loading(preview));
  SendMessageW(Access::Button(preview), BM_CLICK, 0, 0);
  EXPECT_FALSE(Access::Loading(preview));
  key.lParam = 0;
  ASSERT_EQ(preview.TranslateAccelerator(&key), S_OK);
  EXPECT_TRUE(Access::Loading(preview));
  key.wParam = VK_ESCAPE;
  EXPECT_EQ(preview.TranslateAccelerator(&key), S_OK);
  EXPECT_FALSE(Access::Loading(preview));
  EXPECT_EQ(preview.TranslateAccelerator(&key), S_FALSE);
  SetEvent(stream->resume);
  ASSERT_EQ(Access::PrepareAudio(preview), S_OK);
  ASSERT_TRUE(pumpUntil([&] { return !Access::Loading(preview); }));
  EXPECT_EQ(Access::Pcm(preview).samples.size(), 8u);
}

TEST(PreviewColors, AppPreferencePrecedesSystemAndFallsBackOnlyWhenMissingOrInvalid) {
  const auto dark = [](DWORD apps, DWORD system) {
    return PreviewTheme::PrefersDark([=](std::wstring_view name) {
      if (name == L"AppsUseLightTheme") return apps;
      if (name == L"SystemUsesLightTheme") return system;
      return static_cast<DWORD>(MAXDWORD);
    });
  };
  EXPECT_TRUE(dark(0, 1));
  EXPECT_FALSE(dark(1, 0));
  EXPECT_TRUE(dark(MAXDWORD, 0));
  EXPECT_TRUE(dark(42, 0));
  EXPECT_FALSE(dark(MAXDWORD, MAXDWORD));
}

TEST(PreviewColors, DarkExplorerOverridesLegacyWhiteAndPreservesCustomColorsAndHighContrast) {
  PreviewTheme theme;
  theme.darkApps = true;
  const auto fallback = theme.resolve(CLR_INVALID, CLR_INVALID);
  EXPECT_EQ(fallback.background, RGB(32, 32, 32));
  const auto white = theme.resolve(RGB(255, 255, 255), RGB(0, 0, 0));
  EXPECT_EQ(white.background, fallback.background);
  EXPECT_EQ(white.text, fallback.text);
  EXPECT_GT(GetRValue(white.text), 200);
  const auto custom = theme.resolve(RGB(249, 242, 225), RGB(37, 45, 80));
  EXPECT_EQ(custom.background, RGB(249, 242, 225));
  EXPECT_EQ(custom.text, RGB(37, 45, 80));
  theme.highContrast = true;
  theme.window = RGB(0, 0, 0);
  theme.windowText = RGB(255, 255, 0);
  const auto contrast = theme.resolve(custom.background, custom.text);
  EXPECT_EQ(contrast.background, theme.window);
  EXPECT_EQ(contrast.text, theme.windowText);
}

TEST_F(PreviewTest, ThemeChangesReachIdleChildAndInvalidateOnlyChangedPlaybackSurfaces) {
  static PreviewTheme simulated;
  static int reads;
  simulated = {};
  reads = 0;
  PreviewHandler preview;
  RECT rect{0, 0, 360, 240};
  ASSERT_EQ(preview.SetWindow(host, &rect), S_OK);
  ASSERT_EQ(preview.SetBackgroundColor(RGB(255, 255, 255)), S_OK);
  ASSERT_EQ(preview.SetTextColor(RGB(0, 0, 0)), S_OK);
  ASSERT_EQ(Access::CreateWithTheme(preview, []() noexcept { ++reads; return simulated; }), S_OK);
  HWND child = nullptr;
  ASSERT_EQ(preview.GetWindow(&child), S_OK);
  // No WM_SETTINGCHANGE is forwarded by the host. The child must update
  // while idle without a decoder, playback session or audio device.
  simulated.darkApps = true;
  ASSERT_TRUE(pumpUntil([&] { return Access::Theme(preview).darkApps; }, 3s));
  const auto dc = CreateCompatibleDC(nullptr);
  ASSERT_TRUE(dc);
  const auto bitmap = CreateBitmap(360, 240, 1, 32, nullptr);
  const auto old = SelectObject(dc, bitmap);
  const auto paint = [&] {
    SendMessageW(child, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
    return GetPixel(dc, 0, 0);
  };
  Access::SimulatePlayback(preview, 0);
  const int before = reads;
  for (int i = 0; i < 10; ++i) EXPECT_EQ(paint(), RGB(32, 32, 32));
  EXPECT_EQ(reads, before);
  const auto surface = Access::Surface(preview);
  EXPECT_TRUE(surface);
  Access::TickTheme(child);
  EXPECT_EQ(Access::Surface(preview), surface);
  simulated.darkApps = false;
  Access::TickTheme(child);
  EXPECT_FALSE(Access::Surface(preview));
  EXPECT_EQ(paint(), RGB(255, 255, 255));
  simulated.darkApps = true;
  SendMessageW(child, WM_THEMECHANGED, 0, 0);
  EXPECT_EQ(paint(), RGB(32, 32, 32));
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
  EXPECT_EQ(preview.Unload(), S_OK);
  EXPECT_FALSE(IsWindow(child));
}

TEST_F(PreviewTest, PlaybackReusesTheSurfaceAndDropsItOnThemeChangeAndStop) {
  PreviewHandler preview;
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  HWND child = nullptr;
  ASSERT_EQ(preview.GetWindow(&child), S_OK);
  RECT rect{0, 0, 420, 400};
  ASSERT_EQ(preview.SetRect(&rect), S_OK);
  HDC dc = CreateCompatibleDC(nullptr);
  ASSERT_TRUE(dc);
  HBITMAP bitmap = CreateBitmap(420, 400, 1, 32, nullptr);
  const auto old = SelectObject(dc, bitmap);
  const auto paint = [&] { SendMessageW(child, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT); };
  paint();
  EXPECT_FALSE(Access::Surface(preview));
  Access::SimulatePlayback(preview, 0.00001);
  paint();
  const auto surface = Access::Surface(preview);
  EXPECT_TRUE(surface);
  const auto before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  for (int i = 1; i <= 80; ++i) {
    Access::SimulatePlayback(preview, i * 0.000001);
    paint();
    EXPECT_EQ(Access::Surface(preview), surface);
  }
  EXPECT_LE(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), before + 1);
  SendMessageW(child, WM_THEMECHANGED, 0, 0);
  EXPECT_FALSE(Access::Surface(preview));
  paint();
  EXPECT_TRUE(Access::Surface(preview));
  Access::Stop(preview);
  EXPECT_FALSE(Access::Surface(preview));
  rect.right = rect.bottom = 2048;
  EXPECT_EQ(preview.SetRect(&rect), S_OK);
  Access::SimulatePlayback(preview, 0.00002);
  paint();
  EXPECT_FALSE(Access::Surface(preview));
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

TEST_F(PreviewTest, HostVisualsAndButtonSurviveRepeatedResizes) {
  PreviewHandler preview;
  ComPtr<IPreviewHandlerVisuals> visuals;
  ASSERT_EQ(preview.QueryInterface(IID_PPV_ARGS(&visuals)), S_OK);
  EXPECT_EQ(visuals->SetFont(nullptr), E_POINTER);
  LOGFONTW font{};
  wcscpy_s(font.lfFaceName, L"Segoe UI");
  EXPECT_EQ(visuals->SetFont(&font), S_OK);
  ASSERT_EQ(preview.Initialize(path.c_str(), STGM_READ), S_OK);
  show(preview);
  ASSERT_TRUE(pumpUntil([&] { return Access::Loaded(preview); }));
  Access::EnableKeys(preview, true);
  HWND child = nullptr;
  ASSERT_EQ(preview.GetWindow(&child), S_OK);
  auto button = Access::Button(preview);
  ASSERT_TRUE(IsWindow(button));
  wchar_t name[32]{};
  GetWindowTextW(button, name, 32);
  EXPECT_STREQ(name, L"Play");
  HDC dc = CreateCompatibleDC(nullptr);
  ASSERT_NE(dc, nullptr);
  const auto bitmap = CreateBitmap(500, 500, 1, 32, nullptr);
  auto old = SelectObject(dc, bitmap);
  const auto before = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  for (int i = 0; i < 32; ++i) {
    const RECT bounds{0, 0, i % 2 ? 152L : 450L, i % 2 ? 168L : 440L};
    EXPECT_EQ(preview.SetRect(&bounds), S_OK);
    EXPECT_EQ(visuals->SetBackgroundColor(i % 2 ? RGB(32,32,32) : RGB(255,255,255)), S_OK);
    EXPECT_EQ(visuals->SetTextColor(i % 2 ? RGB(245,245,245) : RGB(20,20,20)), S_OK);
    SendMessageW(child, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN);
    EXPECT_NE(GetWindowLongW(button, GWL_STYLE) & WS_VISIBLE, 0);
    RECT rect{};
    EXPECT_TRUE(GetWindowRect(button, &rect));
    MapWindowPoints(nullptr, child, reinterpret_cast<POINT*>(&rect), 2);
    EXPECT_FALSE(IsRectEmpty(&rect));
    EXPECT_LE(rect.right, bounds.right);
    EXPECT_LE(rect.bottom, bounds.bottom);
  }
  EXPECT_LE(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), before + 3);
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
}

#ifdef WPV_SHELL_TEST_DLL
TEST_F(PreviewTest, DllWindowClassDoesNotSurviveComUnload) {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    const auto module = LoadLibraryW(WPV_SHELL_TEST_DLL);
    ASSERT_NE(module, nullptr);
    const auto getClass = reinterpret_cast<HRESULT (WINAPI*)(REFCLSID, REFIID, void**)>(
        GetProcAddress(module, "DllGetClassObject"));
    const auto canUnload = reinterpret_cast<HRESULT (WINAPI*)()>(GetProcAddress(module, "DllCanUnloadNow"));
    ASSERT_NE(getClass, nullptr);
    ASSERT_NE(canUnload, nullptr);
    {
      CLSID clsid{};
      ASSERT_EQ(CLSIDFromString(L"{7E0D2E0E-11D2-4D4A-8B75-7C94D1E76A01}", &clsid), S_OK);
      ComPtr<IClassFactory> factory;
      ASSERT_EQ(getClass(clsid, IID_PPV_ARGS(&factory)), S_OK);
      ComPtr<IPreviewHandler> handler;
      ASSERT_EQ(factory->CreateInstance(nullptr, IID_PPV_ARGS(&handler)), S_OK);
      ComPtr<IInitializeWithFile> initialize;
      ASSERT_EQ(handler.As(&initialize), S_OK);
      ASSERT_EQ(initialize->Initialize(path.c_str(), STGM_READ), S_OK);
      RECT rect{0, 0, 360, 240};
      ASSERT_EQ(handler->SetWindow(host, &rect), S_OK);
      ASSERT_EQ(handler->DoPreview(), S_OK);
      WNDCLASSEXW info{};
      info.cbSize = sizeof(info);
      EXPECT_TRUE(GetClassInfoExW(module, L"AudioPreviewPreviewWindow", &info));
      EXPECT_EQ(info.hInstance, module);
      ASSERT_EQ(handler->Unload(), S_OK);
      EXPECT_FALSE(GetClassInfoExW(module, L"AudioPreviewPreviewWindow", &info));
    }
    ASSERT_TRUE(pumpUntil([&] { return canUnload() == S_OK; }));
    EXPECT_TRUE(FreeLibrary(module));
  }
}
#endif
} // namespace
