#include "PreviewHandler/PreviewHandler.h"
#include <filesystem>
#include <iostream>
#include <shlwapi.h>
#include <wrl/client.h>

namespace wpv::shell {
// The smoke test is a separate executable. Keep it silent even on hosts
// where Explorer auto-play is enabled.
struct PreviewHandlerTestAccess {
  static void Silence(PreviewHandler& p) { p.autoPlay_ = p.enableAudio_ = false; }
  static bool Pending(const PreviewHandler& p) { return p.loading_; }
  static bool Loaded(const PreviewHandler& p) { return p.hasMetadata_ && !p.waveform_.points.empty(); }
};
}
namespace {
constexpr wchar_t kHostWindowClass[] = L"AudioPreviewPreviewSmokeHost";

void printUsage() {
  std::wcerr << L"Usage: preview-smoke-cli <file.wav>\n";
}

LRESULT CALLBACK HostWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  return DefWindowProcW(window, message, wparam, lparam);
}

bool registerHostWindowClass() {
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = &HostWindowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = kHostWindowClass;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);

  const auto atom = RegisterClassExW(&windowClass);
  return atom != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

HRESULT runPreview(HWND hostWindow, const std::filesystem::path& inputPath, bool fromStream) {
  using namespace wpv::shell;
  PreviewHandler preview;
  HRESULT hr;
  if (fromStream) {
    Microsoft::WRL::ComPtr<IStream> stream;
    hr = SHCreateStreamOnFileW(inputPath.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, &stream);
    if (FAILED(hr)) return hr;
    hr = preview.Initialize(stream.Get(), STGM_READ);
  } else hr = preview.Initialize(inputPath.c_str(), STGM_READ);
  if (FAILED(hr)) return hr;
  PreviewHandlerTestAccess::Silence(preview);
  RECT rect{0, 0, 360, 240};
  if (FAILED(hr = preview.SetWindow(hostWindow, &rect))) return hr;
  if (FAILED(hr = preview.DoPreview())) return hr;
  HWND child = nullptr;
  if (FAILED(hr = preview.GetWindow(&child))) return hr;

  // Allow the STA to service marshaled IStream requests and the result timer.
  const auto deadline = GetTickCount64() + 15000;
  while (PreviewHandlerTestAccess::Pending(preview)) {
    if (GetTickCount64() >= deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (PreviewHandlerTestAccess::Pending(preview)) MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
  }
  if (!PreviewHandlerTestAccess::Loaded(preview)) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
  UpdateWindow(child);
  return preview.Unload();
}

void printHr(const char* label, HRESULT hr) {
  std::cerr << label << " failed: 0x" << std::hex << static_cast<unsigned long>(hr) << "\n";
}
}

int wmain(int argc, wchar_t** argv) {
  const auto comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(comHr)) return 1;
  struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
  if (argc != 2) {
    printUsage();
    return 2;
  }

  if (!registerHostWindowClass()) {
    std::cerr << "RegisterClassExW failed\n";
    return 1;
  }

  HWND hostWindow = CreateWindowExW(
      0,
      kHostWindowClass,
      L"AudioPreview preview smoke",
      WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT,
      CW_USEDEFAULT,
      420,
      260,
      nullptr,
      nullptr,
      GetModuleHandleW(nullptr),
      nullptr);
  if (hostWindow == nullptr) {
    std::cerr << "CreateWindowExW failed\n";
    return 1;
  }

  const std::filesystem::path inputPath = argv[1];
  auto hr = runPreview(hostWindow, inputPath, false);
  if (FAILED(hr)) {
    DestroyWindow(hostWindow);
    printHr("Preview file path", hr);
    return 1;
  }

  hr = runPreview(hostWindow, inputPath, true);
  if (FAILED(hr)) {
    DestroyWindow(hostWindow);
    printHr("Preview stream", hr);
    return 1;
  }

  DestroyWindow(hostWindow);
  std::cout << "Preview smoke OK\n";
  return 0;
}
