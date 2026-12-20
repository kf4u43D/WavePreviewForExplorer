#pragma once
#include <atomic>
#include <filesystem>
#include <memory>
#include <objidl.h>
#include <ocidl.h>
#include <shobjidl.h>
#include <string>
#include <vector>
#include "WaveformData.h"
#include "Decoders/WavDecoder.h"
#include "AudioMetadata.h"
#include "PreviewTheme.h"
#include <windows.h>

namespace wpv::shell {
struct PreviewWork;
class PlaybackSession;
struct PreviewHandlerTestAccess;

class PreviewHandler final : public IPreviewHandler,
                             public IPreviewHandlerVisuals,
                             public IInitializeWithStream,
                             public IInitializeWithFile,
                             public IInitializeWithItem,
                             public IObjectWithSite,
                             public IOleWindow {
public:
  PreviewHandler();
  ~PreviewHandler();
  IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override;
  IFACEMETHODIMP_(ULONG) AddRef() override;
  IFACEMETHODIMP_(ULONG) Release() override;
  IFACEMETHODIMP Initialize(IStream* stream, DWORD mode) override;
  IFACEMETHODIMP Initialize(LPCWSTR filePath, DWORD mode) override;
  IFACEMETHODIMP Initialize(IShellItem* shellItem, DWORD mode) override;
  IFACEMETHODIMP SetWindow(HWND parentWindow, const RECT* rect) override;
  IFACEMETHODIMP SetRect(const RECT* rect) override;
  IFACEMETHODIMP DoPreview() override;
  IFACEMETHODIMP Unload() override;
  IFACEMETHODIMP SetBackgroundColor(COLORREF color) override;
  IFACEMETHODIMP SetTextColor(COLORREF color) override;
  IFACEMETHODIMP SetFont(const LOGFONTW* font) override;
  IFACEMETHODIMP SetFocus() override;
  IFACEMETHODIMP QueryFocus(HWND* focusedWindow) override;
  IFACEMETHODIMP TranslateAccelerator(MSG* message) override;
  IFACEMETHODIMP SetSite(IUnknown* site) override;
  IFACEMETHODIMP GetSite(REFIID riid, void** site) override;
  IFACEMETHODIMP GetWindow(HWND* window) override;
  IFACEMETHODIMP ContextSensitiveHelp(BOOL enterMode) override;

private:
  friend struct PreviewHandlerTestAccess;
  static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
  bool AcquireWindowClass();
  void ReleaseWindowClass() noexcept;
  HRESULT CreatePreviewWindow();
  void DestroyPreviewWindow() noexcept;
  void ResetContentState() noexcept;
  HRESULT BeginLoad(bool audio = false) noexcept;
  void PollLoad();
  void LoadPreviewOptions() noexcept;
  bool CanPlayAudio() const noexcept;
  void MaybeAutoPlay() noexcept;
  bool HandleKey(WPARAM key, LPARAM flags) noexcept;
  void TogglePlayback() noexcept;
  void StopPlayback() noexcept;
  static LRESULT CALLBACK ButtonProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
  void Refresh() noexcept;
  void Paint(HDC);
  void PaintStatic(HDC);
  void InvalidateProgress(double previous) noexcept;
  struct Surface {
    HDC dc = nullptr;
    HBITMAP image = nullptr;
    HGDIOBJ original = nullptr;
    RECT bounds{};
    bool create(HDC output, RECT rect) noexcept;
    void reset() noexcept;
    ~Surface() { reset(); }
  } surface_;
  void PaintTransport(const DRAWITEMSTRUCT&) noexcept;

  std::atomic<ULONG> refCount_{1};
  std::filesystem::path filePath_;
  std::wstring displayName_;
  std::wstring displayText_;
  audio::AudioMetadata metadata_;
  bool hasMetadata_ = false;
  audio::WaveformData waveform_;
  std::shared_ptr<const audio::Pcm16Audio> pcm_;
  std::shared_ptr<PlaybackSession> playback_;
  ULONGLONG loadStarted_ = 0;
  ULONGLONG lastProgress_ = 0;
  std::shared_ptr<std::vector<unsigned char>> bufferedStream_;
  std::shared_ptr<PreviewWork> work_;
  IStream* sourceStream_ = nullptr; // Only accessed/released in the host apartment.
  IUnknown* site_ = nullptr;
  HWND parentWindow_ = nullptr;
  HWND previewWindow_ = nullptr;
  RECT rect_{};
  HWND playButton_ = nullptr;
  static constexpr UINT_PTR kThemeTimerId = 3;
  PreviewTheme (*readTheme_)() noexcept = PreviewTheme::Read;
  PreviewTheme theme_;
  COLORREF background_ = CLR_INVALID;
  COLORREF textColor_ = CLR_INVALID;
  LOGFONTW font_{};
  double elapsed_ = 0;
  bool deviceError_ = false;
  bool classAcquired_ = false;
  bool initialized_ = false;
  bool previewRequested_ = false;
  bool loading_ = false;
  bool audioLoading_ = false;
  bool audioUnavailable_ = false;
  bool playWhenReady_ = false;
  bool autoPlayAttempted_ = false;
  bool enableAudio_ = true;
  bool autoPlay_ = false;
  bool spaceToPlay_ = true;
  bool isPlaying_ = false;
};
} // namespace wpv::shell
