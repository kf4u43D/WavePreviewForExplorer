#pragma once

#include <windows.h>
#include <strsafe.h>

namespace wpv::shell {

inline void LogShellDebug(const wchar_t* message) noexcept {
#ifdef _DEBUG
  wchar_t line[512]{};
  if (SUCCEEDED(StringCchPrintfW(line, ARRAYSIZE(line), L"[AudioPreview] %s\n", message)))
    OutputDebugStringW(line);
#else
  (void)message;
#endif
}

} // namespace wpv::shell
