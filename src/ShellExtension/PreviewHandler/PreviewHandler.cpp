#include "PreviewHandler.h"
#include "ComModule.h"
#include "ShellCacheUtils.h"
#include "WaveformStore/WaveformStore.h"
#include "StreamSource.h"
#include <algorithm>
#include <chrono>
#include <commctrl.h>
#include <condition_variable>
#include <mutex>
#include <semaphore>
#include <set>
#include <stop_token>
#include <utility>
#include "PlaybackSession.h"
#include <wrl/client.h>

namespace wpv::shell {
// Workers own this state, never a PreviewHandler or an HWND. Unload cancels and
// drops its reference without waiting for disk/network IO or COM stream reads.
struct PreviewWork {
  std::stop_source cancellation;
  std::filesystem::path path;
  std::shared_ptr<std::vector<unsigned char>> bufferedStream;
  std::atomic<bool> ready{false};
  bool success = false;
  audio::AudioMetadata metadata;
  audio::WaveformData waveform;
  std::shared_ptr<const audio::Pcm16Audio> playback;
  std::wstring name;
  std::string error;
};
namespace {
constexpr wchar_t kPreviewWindowClass[] = L"AudioPreviewPreviewWindow";
constexpr wchar_t kPreviewSettingsKey[] = L"Software\\AudioPreviewForExplorer\\Preview";
constexpr wchar_t kLegacyPreviewSettingsKey[] = L"Software\\WavePreviewForExplorer\\Preview";
constexpr unsigned kPreviewPoints = 768;
constexpr UINT_PTR kPlaybackTimerId = 1;
constexpr UINT_PTR kLoadTimerId = 2;
constexpr ULONGLONG kLoadTimeoutMs = 30000;
constexpr ULONGLONG kDeviceTimeoutMs = 8000;
std::mutex windowClassMutex;
unsigned windowClassUsers = 0;
bool windowClassRegistered = false;
std::counting_semaphore<2> decodeSlots(2);
// Only serialize cursors belonging to the same COM object in the worker MTA.
// A stuck provider must not monopolize all stream previews.
std::mutex cursorMutex;
std::condition_variable_any cursorAvailable;
std::set<IUnknown*> activeCursors;

struct CursorLease {
  Microsoft::WRL::ComPtr<IUnknown> identity;
  bool acquired = false;
  bool acquire(IStream* stream, std::stop_token stop) {
    if (FAILED(stream->QueryInterface(IID_PPV_ARGS(&identity)))) return false;
    std::unique_lock lock(cursorMutex);
    if (!cursorAvailable.wait(lock, stop, [&] { return !activeCursors.contains(identity.Get()); })) return false;
    activeCursors.insert(identity.Get());
    acquired = true;
    return true;
  }
  ~CursorLease() {
    if (acquired) {
      { std::lock_guard lock(cursorMutex); activeCursors.erase(identity.Get()); }
      cursorAvailable.notify_all();
    }
  }
};

LONG extent(LONG start, LONG end) noexcept {
  return static_cast<LONG>(std::clamp<long long>(static_cast<long long>(end) - start, 1, 32767));
}
HRESULT lastFailure() noexcept {
  const auto error = GetLastError();
  return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

std::wstring widenAscii(const std::string& text) { return {text.begin(), text.end()}; }
std::wstring displayNameFromPath(const std::filesystem::path& path) {
  const auto name = path.filename().wstring();
  return name.empty() ? path.wstring() : name;
}
bool readSettingsDword(const wchar_t* name, DWORD fallback) {
  DWORD value = fallback, size = sizeof(value);
  auto status = RegGetValueW(HKEY_CURRENT_USER, kPreviewSettingsKey, name,
                            RRF_RT_REG_DWORD, nullptr, &value, &size);
  if (status != ERROR_SUCCESS) {
    size = sizeof(value);
    status = RegGetValueW(HKEY_CURRENT_USER, kLegacyPreviewSettingsKey, name,
                         RRF_RT_REG_DWORD, nullptr, &value, &size);
  }
  return status == ERROR_SUCCESS ? value != 0 : fallback != 0;
}
HMODULE previewModule() noexcept {
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&previewModule), &module);
  return module;
}
template<class Source>
bool decode(Source& source, bool audioOnly, PreviewWork& work) {
  const auto stop = work.cancellation.get_token();
  audio::WavDecoder decoder;
  if (audioOnly) {
    auto pcm = decoder.ReadPcm16(source, stop);
    if (!pcm) { work.error = pcm.error(); return false; }
    if (pcm.value().samples.empty()) { work.error = "No audio samples"; return false; }
    work.playback = std::make_shared<audio::Pcm16Audio>(std::move(pcm.value()));
    return true;
  }
  auto metadata = decoder.ReadMetadata(source, stop);
  if (!metadata) { work.error = metadata.error(); return false; }
  work.metadata = std::move(metadata.value());
  if (!work.metadata.frameCount) { work.error = "This file contains no samples."; return false; }
  if (stop.stop_requested()) return false;
  cache::WaveformStore store(work.path.empty() ? std::filesystem::path{} : WaveformCacheDirectory());
  if (!work.path.empty()) {
    if (auto cached = store.Load(work.path, kPreviewPoints); cached && !cached->points.empty()) {
      work.waveform = std::move(*cached);
      return true;
    }
  }
  auto waveform = decoder.ReadWaveformPreview(source, kPreviewPoints, stop);
  if (!waveform) { work.error = waveform.error(); return false; }
  if (stop.stop_requested()) return false;
  work.waveform = std::move(waveform.value());
  if (!work.path.empty()) store.Save(work.path, kPreviewPoints, work.waveform);
  return true;
}

bool decodeStream(IStream* stream, bool audioOnly, PreviewWork& work) {
  const auto stop = work.cancellation.get_token();
  STATSTG stat{};
  const bool haveStat = SUCCEEDED(stream->Stat(&stat, STATFLAG_DEFAULT));
  if (haveStat) {
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> name(stat.pwcsName, CoTaskMemFree);
    if (name) work.name = displayNameFromPath(name.get());
    if (stat.cbSize.QuadPart > kMaxStreamBytes) {
      work.error = "Audio stream exceeds the 256 MiB preview limit";
      return false;
    }
  }
  if (stop.stop_requested()) return false;
  const auto seek = stream->Seek({}, STREAM_SEEK_SET, nullptr);
  if (haveStat && stat.cbSize.QuadPart && SUCCEEDED(seek)) {
    StreamSource source(*stream, stat.cbSize.QuadPart, stop);
    return decode(source, audioOnly, work);
  }
  // Forward-only streams need a replay buffer for the deferred conversion.
  if (FAILED(seek) && seek != STG_E_INVALIDFUNCTION && seek != E_NOTIMPL) {
    work.error = "Cannot seek to the start of the audio stream";
    return false;
  }
  work.bufferedStream = std::make_shared<std::vector<unsigned char>>();
  const auto hr = ReadSequentialStream(*stream, *work.bufferedStream, stop);
  if (FAILED(hr)) {
    work.error = hr == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE)
        ? "Audio stream exceeds the 256 MiB preview limit" : "Cannot read the audio stream";
    return false;
  }
  return decode(*work.bufferedStream, audioOnly, work);
}

struct WorkRequest {
  std::shared_ptr<PreviewWork> work;
  bool audio = false;
  IStream* marshaled = nullptr;
  HMODULE module = nullptr;
};
void CALLBACK loadPreview(PTP_CALLBACK_INSTANCE callback, void* context) noexcept {
  std::unique_ptr<WorkRequest> request(static_cast<WorkRequest*>(context));
  // Keep the DLL mapped until after the callback has returned, including all
  // destructors; the COM object may already have been released by Explorer.
  FreeLibraryWhenCallbackReturns(callback, request->module);
  CallbackMayRunLong(callback);
  auto& work = *request->work;
  const auto stop = work.cancellation.get_token();
  const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    Microsoft::WRL::ComPtr<IStream> stream;
    bool inputReady = SUCCEEDED(com);
    if (request->marshaled) {
      const auto hr = CoGetInterfaceAndReleaseStream(request->marshaled, IID_PPV_ARGS(&stream));
      request->marshaled = nullptr;
      inputReady = inputReady && SUCCEEDED(hr);
    }
    try {
      CursorLease cursor;
      if (stream && inputReady && !stop.stop_requested()) inputReady = cursor.acquire(stream.Get(), stop);
      if (inputReady) {
        while (!stop.stop_requested()) {
          if (!decodeSlots.try_acquire_for(std::chrono::milliseconds(20))) continue;
          struct DecodeSlot { ~DecodeSlot() { decodeSlots.release(); } } slot;
          if (!stop.stop_requested()) {
            if (stream) work.success = decodeStream(stream.Get(), request->audio, work);
            else if (work.bufferedStream) work.success = decode(*work.bufferedStream, request->audio, work);
            else work.success = decode(work.path, request->audio, work);
          }
          break;
        }
      } else work.error = "Cannot access the audio stream";
    } catch (...) {
      work.success = false;
    }
    // A work item is never reused. Publish once, after its last write.
    work.ready.store(true, std::memory_order_release);
  }
  if (SUCCEEDED(com)) CoUninitialize();
  ComModuleUnlock();
}
HRESULT queueLoad(const std::shared_ptr<PreviewWork>& work, bool audio, IStream* stream) {
  auto request = std::make_unique<WorkRequest>();
  request->work = work;
  request->audio = audio;
  if (stream) {
    const auto hr = CoMarshalInterThreadInterfaceInStream(IID_IStream, stream, &request->marshaled);
    if (FAILED(hr)) return hr;
  }
  const auto releasePacket = [&] {
    if (request->marshaled) {
      LARGE_INTEGER zero{};
      request->marshaled->Seek(zero, STREAM_SEEK_SET, nullptr);
      CoReleaseMarshalData(request->marshaled);
      request->marshaled->Release();
    }
  };
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                         reinterpret_cast<LPCWSTR>(&loadPreview), &request->module)) {
    const auto error = lastFailure();
    releasePacket();
    return error;
  }
  ComModuleLock();
  if (!TrySubmitThreadpoolCallback(loadPreview, request.get(), nullptr)) {
    const auto error = lastFailure();
    ComModuleUnlock();
    FreeLibrary(request->module);
    releasePacket();
    return error;
  }
  request.release();
  return S_OK;
}
} // namespace

PreviewHandler::PreviewHandler() { ComModuleAddObject(); }
PreviewHandler::~PreviewHandler() {
  Unload();
  if (site_) site_->Release();
  ComModuleReleaseObject();
}
HRESULT PreviewHandler::QueryInterface(REFIID riid, void** object) {
  if (!object) return E_POINTER;
  *object = nullptr;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IPreviewHandler)) *object = static_cast<IPreviewHandler*>(this);
  else if (IsEqualIID(riid, IID_IPreviewHandlerVisuals)) *object = static_cast<IPreviewHandlerVisuals*>(this);
  else if (IsEqualIID(riid, IID_IInitializeWithStream)) *object = static_cast<IInitializeWithStream*>(this);
  else if (IsEqualIID(riid, IID_IInitializeWithFile)) *object = static_cast<IInitializeWithFile*>(this);
  else if (IsEqualIID(riid, IID_IInitializeWithItem)) *object = static_cast<IInitializeWithItem*>(this);
  else if (IsEqualIID(riid, IID_IObjectWithSite)) *object = static_cast<IObjectWithSite*>(this);
  else if (IsEqualIID(riid, IID_IOleWindow)) *object = static_cast<IOleWindow*>(this);
  else return E_NOINTERFACE;
  AddRef();
  return S_OK;
}
ULONG PreviewHandler::AddRef() { return refCount_.fetch_add(1, std::memory_order_relaxed) + 1; }
ULONG PreviewHandler::Release() {
  const auto count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
  if (!count) delete this;
  return count;
}
HRESULT PreviewHandler::Initialize(IStream* stream, DWORD) {
  if (!stream) return E_POINTER;
  stream->AddRef();
  const bool requested = previewRequested_;
  ResetContentState();
  previewRequested_ = requested;
  LoadPreviewOptions();
  sourceStream_ = stream;
  initialized_ = true;
  return previewRequested_ ? DoPreview() : S_OK;
}
HRESULT PreviewHandler::Initialize(LPCWSTR path, DWORD) {
  if (!path || !*path) return E_INVALIDARG;
  const bool requested = previewRequested_;
  ResetContentState();
  previewRequested_ = requested;
  try {
    filePath_ = std::filesystem::absolute(path);
    displayName_ = displayNameFromPath(filePath_);
    LoadPreviewOptions();
    initialized_ = true;
    return previewRequested_ ? DoPreview() : S_OK;
  } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
  catch (...) { return E_FAIL; }
}
HRESULT PreviewHandler::Initialize(IShellItem* item, DWORD mode) {
  if (!item) return E_POINTER;
  PWSTR raw = nullptr;
  const auto hr = item->GetDisplayName(SIGDN_FILESYSPATH, &raw);
  if (FAILED(hr)) return hr;
  std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
  // SIGDN_FILESYSPATH is a full path, never an abbreviated display name.
  return Initialize(path.get(), mode);
}
HRESULT PreviewHandler::SetWindow(HWND parent, const RECT* rect) {
  if (!rect || !IsWindow(parent)) return E_INVALIDARG;
  if (previewWindow_ && parentWindow_ != parent && !SetParent(previewWindow_, parent)) return lastFailure();
  parentWindow_ = parent;
  const auto hr = SetRect(rect);
  if (SUCCEEDED(hr) && !previewWindow_ && previewRequested_ && initialized_) return DoPreview();
  return hr;
}
HRESULT PreviewHandler::SetRect(const RECT* rect) {
  if (!rect) return E_POINTER;
  rect_ = *rect;
  if (previewWindow_ && !SetWindowPos(previewWindow_, nullptr, rect_.left, rect_.top,
      extent(rect_.left, rect_.right), extent(rect_.top, rect_.bottom),
      SWP_NOZORDER | SWP_NOACTIVATE)) return lastFailure();
  return S_OK;
}
HRESULT PreviewHandler::DoPreview() {
  previewRequested_ = true;
  if (!initialized_ || !parentWindow_) return S_OK;
  const auto hr = CreatePreviewWindow();
  if (FAILED(hr)) return hr;
  ShowWindow(previewWindow_, SW_SHOW);
  if (!work_ && !hasMetadata_) return BeginLoad();
  MaybeAutoPlay();
  return S_OK;
}
HRESULT PreviewHandler::Unload() {
  ResetContentState();
  DestroyPreviewWindow();
  parentWindow_ = nullptr;
  return S_OK;
}
HRESULT PreviewHandler::SetFocus() {
  if (!previewWindow_) return S_FALSE;
  ::SetFocus(CanPlayAudio() && playButton_ ? playButton_ : previewWindow_);
  return S_OK;
}
HRESULT PreviewHandler::QueryFocus(HWND* focus) {
  if (!focus) return E_POINTER;
  *focus = ::GetFocus();
  return *focus ? S_OK : S_FALSE;
}
HRESULT PreviewHandler::TranslateAccelerator(MSG* message) {
  if (!message) return E_POINTER;
  if (message->message == WM_KEYDOWN && HandleKey(message->wParam, message->lParam)) return S_OK;
  return S_FALSE;
}
HRESULT PreviewHandler::SetSite(IUnknown* site) {
  if (site) site->AddRef();
  if (site_) site_->Release();
  site_ = site;
  return S_OK;
}
HRESULT PreviewHandler::GetSite(REFIID riid, void** site) {
  if (!site) return E_POINTER;
  *site = nullptr;
  return site_ ? site_->QueryInterface(riid, site) : E_FAIL;
}
HRESULT PreviewHandler::GetWindow(HWND* window) {
  if (!window) return E_POINTER;
  *window = previewWindow_;
  return *window ? S_OK : E_FAIL;
}
HRESULT PreviewHandler::ContextSensitiveHelp(BOOL) { return E_NOTIMPL; }

bool PreviewHandler::AcquireWindowClass() {
  std::lock_guard lock(windowClassMutex);
  if (classAcquired_) return true;
  if (!windowClassRegistered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PreviewHandler::WindowProc;
    wc.hInstance = previewModule();
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPreviewWindowClass;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    if (!RegisterClassExW(&wc)) return false;
    windowClassRegistered = true;
    ComModuleLock(); // A registered WndProc must not outlive its DLL.
  }
  ++windowClassUsers;
  classAcquired_ = true;
  return true;
}
void PreviewHandler::ReleaseWindowClass() noexcept {
  std::lock_guard lock(windowClassMutex);
  if (!classAcquired_) return;
  classAcquired_ = false;
  if (--windowClassUsers == 0 && UnregisterClassW(kPreviewWindowClass, previewModule())) {
    windowClassRegistered = false;
    ComModuleUnlock();
  }
}
HRESULT PreviewHandler::CreatePreviewWindow() {
  if (previewWindow_) return S_OK;
  if (!AcquireWindowClass()) return lastFailure();
  theme_ = readTheme_();
  previewWindow_ = CreateWindowExW(0, kPreviewWindowClass, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN,
      rect_.left, rect_.top, extent(rect_.left, rect_.right),
      extent(rect_.top, rect_.bottom), parentWindow_, nullptr, previewModule(), this);
  if (!previewWindow_) {
    const auto hr = lastFailure();
    ReleaseWindowClass();
    return hr;
  }
  playButton_ = CreateWindowExW(0, L"BUTTON", L"Play", WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
      0, 0, 1, 1, previewWindow_, nullptr, previewModule(), nullptr);
  if (!playButton_ || !SetWindowSubclass(playButton_, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
    DestroyPreviewWindow();
    return E_FAIL;
  }
  // Explorer may not forward a broadcast WM_SETTINGCHANGE to its child pane.
  // A window-owned timer also observes changes when playback is idle.
  SetTimer(previewWindow_, kThemeTimerId, 1000, nullptr);
  return S_OK;
}
void PreviewHandler::DestroyPreviewWindow() noexcept {
  if (previewWindow_) {
    DestroyWindow(previewWindow_);
    previewWindow_ = nullptr;
  }
  ReleaseWindowClass();
}
void PreviewHandler::ResetContentState() noexcept {
  if (work_) work_->cancellation.request_stop();
  work_.reset();
  auto* stream = std::exchange(sourceStream_, nullptr);
  if (previewWindow_) KillTimer(previewWindow_, kLoadTimerId);
  filePath_.clear(); displayName_.clear(); displayText_.clear();
  metadata_ = {}; hasMetadata_ = false; waveform_ = {}; pcm_ = {};
  bufferedStream_.reset();
  initialized_ = false; previewRequested_ = false;
  loading_ = false; audioLoading_ = false; audioUnavailable_ = false; deviceError_ = false;
  autoPlayAttempted_ = false;
  StopPlayback();
  if (stream) stream->Release();
}
HRESULT PreviewHandler::BeginLoad(bool audio) noexcept {
  if (!previewWindow_ || work_ || (audio && !hasMetadata_)) return E_UNEXPECTED;
  auto fail = [&](HRESULT hr) {
    if (previewWindow_) KillTimer(previewWindow_, kLoadTimerId);
    work_.reset();
    loading_ = audioLoading_ = playWhenReady_ = false;
    audioUnavailable_ = audio;
    Refresh();
    return hr;
  };
  try {
    displayText_.clear();
    audioUnavailable_ = deviceError_ = false;
    auto work = std::make_shared<PreviewWork>();
    work->path = filePath_;
    work->bufferedStream = bufferedStream_;
    work_ = work;
    loadStarted_ = GetTickCount64();
    loading_ = !audio;
    audioLoading_ = playWhenReady_ = audio;
    // Register the timer first. Workers never send messages to recycled HWNDs.
    if (!SetTimer(previewWindow_, kLoadTimerId, 30, nullptr)) return fail(lastFailure());
    const auto hr = queueLoad(work, audio, bufferedStream_ ? nullptr : sourceStream_);
    if (work != work_) return E_ABORT; // reentrant selection during COM marshaling
    if (FAILED(hr)) return fail(hr);
    Refresh();
    return S_OK;
  } catch (const std::bad_alloc&) { return fail(E_OUTOFMEMORY); }
  catch (...) { return fail(E_FAIL); }
}
void PreviewHandler::PollLoad() {
  if (!work_) return;
  if (!work_->ready.load(std::memory_order_acquire)) {
    if (GetTickCount64() - loadStarted_ < kLoadTimeoutMs) return;
    // Do not wait for an unresponsive provider or read its unpublished fields.
    KillTimer(previewWindow_, kLoadTimerId);
    work_->cancellation.request_stop();
    work_.reset();
    audioUnavailable_ = audioLoading_;
    loading_ = audioLoading_ = playWhenReady_ = false;
    displayText_ = L"Reading the audio timed out.";
    Refresh();
    return;
  }
  KillTimer(previewWindow_, kLoadTimerId);
  auto work = std::move(work_);
  const bool audio = audioLoading_;
  loading_ = audioLoading_ = false;
  if (!work->success) {
    audioUnavailable_ = audio;
    playWhenReady_ = false;
    if (!work->name.empty()) displayName_ = std::move(work->name);
    if (!work->error.empty()) displayText_ = widenAscii(work->error);
  } else if (audio) {
    pcm_ = std::move(work->playback);
    if (playWhenReady_) TogglePlayback();
  } else {
    metadata_ = std::move(work->metadata);
    hasMetadata_ = true;
    waveform_ = std::move(work->waveform);
    if (!work->name.empty()) displayName_ = std::move(work->name);
    bufferedStream_ = std::move(work->bufferedStream);
    MaybeAutoPlay();
  }
  Refresh();
}
void PreviewHandler::LoadPreviewOptions() noexcept {
  enableAudio_ = readSettingsDword(L"EnableAudio", 1);
  autoPlay_ = readSettingsDword(L"AutoPlay", 0);
  spaceToPlay_ = readSettingsDword(L"SpaceToPlay", 1);
}
bool PreviewHandler::CanPlayAudio() const noexcept {
  return enableAudio_ && hasMetadata_ && metadata_.frameCount > 0 && !audioUnavailable_;
}
void PreviewHandler::MaybeAutoPlay() noexcept {
  if (!autoPlay_ || autoPlayAttempted_ || !previewWindow_ || !CanPlayAudio()) return;
  autoPlayAttempted_ = true;
  TogglePlayback();
}
bool PreviewHandler::HandleKey(WPARAM key, LPARAM flags) noexcept {
  if (!CanPlayAudio()) return false;
  if (key == VK_ESCAPE && (audioLoading_ || isPlaying_)) {
    TogglePlayback();
    return true;
  }
  const bool enter = key == VK_RETURN && (::GetFocus() == playButton_ || ::GetFocus() == previewWindow_);
  if (!enter && (key != VK_SPACE || !spaceToPlay_)) return false;
  if (!(flags & (static_cast<LPARAM>(1) << 30))) TogglePlayback();
  return true;
}
void PreviewHandler::TogglePlayback() noexcept {
  if (isPlaying_) { StopPlayback(); return; }
  if (!CanPlayAudio()) return;
  if (audioLoading_) {
    work_->cancellation.request_stop();
    work_.reset();
    KillTimer(previewWindow_, kLoadTimerId);
    audioLoading_ = playWhenReady_ = false;
    Refresh();
    return;
  }
  if (!pcm_) { BeginLoad(true); return; }
  playWhenReady_ = deviceError_ = false;
  lastProgress_ = GetTickCount64();
  if (SetTimer(previewWindow_, kPlaybackTimerId, 50, nullptr)) playback_ = PlaybackSession::Start(pcm_);
  if (!playback_) {
    KillTimer(previewWindow_, kPlaybackTimerId);
    deviceError_ = true;
  }
  isPlaying_ = !!playback_;
  Refresh();
}
void PreviewHandler::StopPlayback() noexcept {
  playWhenReady_ = false;
  if (playback_) playback_->cancel();
  playback_.reset();
  isPlaying_ = false;
  elapsed_ = 0;
  if (previewWindow_) KillTimer(previewWindow_, kPlaybackTimerId);
  Refresh();
}

LRESULT CALLBACK PreviewHandler::ButtonProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                            UINT_PTR id, DWORD_PTR data) {
  auto* handler = reinterpret_cast<PreviewHandler*>(data);
  if (message == WM_NCDESTROY) {
    handler->playButton_ = nullptr;
    RemoveWindowSubclass(window, ButtonProc, id);
  } else if (message == WM_KEYDOWN && wparam == VK_ESCAPE && handler->HandleKey(wparam, lparam)) {
    return 0;
  } else if (message == WM_KEYDOWN && (wparam == VK_SPACE || wparam == VK_RETURN)) {
    // Suppress the native space default when the user has disabled the shortcut.
    handler->HandleKey(wparam, lparam);
    return 0;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

LRESULT CALLBACK PreviewHandler::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* handler = reinterpret_cast<PreviewHandler*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (!handler) return DefWindowProcW(window, message, wparam, lparam);
  switch (message) {
  case WM_ERASEBKGND:
    return 1;
  case WM_THEMECHANGED:
  case WM_SETTINGCHANGE:
  case WM_SYSCOLORCHANGE:
    handler->theme_ = handler->readTheme_();
    [[fallthrough]];
  case WM_SIZE:
  case WM_DPICHANGED_AFTERPARENT:
    handler->Refresh();
    break;
  case WM_COMMAND:
    if (handler->playButton_ && reinterpret_cast<HWND>(lparam) == handler->playButton_ &&
        HIWORD(wparam) == BN_CLICKED) {
      handler->TogglePlayback();
      return 0;
    }
    break;
  case WM_DRAWITEM:
    if (lparam && reinterpret_cast<DRAWITEMSTRUCT*>(lparam)->hwndItem == handler->playButton_) {
      handler->PaintTransport(*reinterpret_cast<DRAWITEMSTRUCT*>(lparam));
      return TRUE;
    }
    break;
  case WM_KEYDOWN:
    if (handler->HandleKey(wparam, lparam)) return 0;
    break;
  case WM_NCDESTROY:
    KillTimer(window, kThemeTimerId);
    SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    handler->previewWindow_ = nullptr;
    handler->parentWindow_ = nullptr;
    handler->playButton_ = nullptr;
    handler->StopPlayback();
    if (handler->work_) handler->work_->cancellation.request_stop();
    handler->work_.reset();
    handler->loading_ = handler->audioLoading_ = false;
    handler->hasMetadata_ = false;
    handler->autoPlayAttempted_ = false;
    handler->pcm_ = {};
    handler->waveform_ = {};
    break;
  case WM_TIMER:
    if (wparam == kThemeTimerId) {
      const auto theme = handler->readTheme_();
      if (theme != handler->theme_) {
        handler->theme_ = theme;
        handler->Refresh();
      }
      return 0;
    }
    if (wparam == kLoadTimerId) {
      try { handler->PollLoad(); }
      catch (...) {
        KillTimer(window, kLoadTimerId);
        handler->loading_ = handler->audioLoading_ = false;
        handler->audioUnavailable_ = true;
        handler->Refresh();
      }
      return 0;
    }
    if (wparam == kPlaybackTimerId && handler->playback_) {
      const auto& session = *handler->playback_;
      if (session.finished()) {
        handler->deviceError_ = session.failed();
        handler->StopPlayback();
      } else {
        const double previous = handler->elapsed_;
        handler->elapsed_ = std::min(session.elapsed(), handler->metadata_.durationSeconds);
        if (previous != handler->elapsed_) {
          handler->lastProgress_ = GetTickCount64();
          handler->InvalidateProgress(previous);
        } else if (GetTickCount64() - handler->lastProgress_ >= kDeviceTimeoutMs) {
          // Covers stalls during open, position polling and device cleanup.
          handler->deviceError_ = true;
          handler->StopPlayback();
        }
      }
      return 0;
    }
    break;
  case WM_PRINTCLIENT:
    try { handler->Paint(reinterpret_cast<HDC>(wparam)); } catch (...) {}
    return 0;
  case WM_PAINT: {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    try { if (dc) handler->Paint(dc); } catch (...) { /* Never unwind through Win32. */ }
    EndPaint(window, &paint);
    return 0;
  }
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace wpv::shell
