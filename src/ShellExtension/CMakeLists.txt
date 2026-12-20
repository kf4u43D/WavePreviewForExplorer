add_library(WavePreviewShellCommon STATIC
  ComModule.h
  ComModule.cpp
  ShellLogging.h
  StreamSource.h
  PreviewHandler/PreviewHandler.h
  PreviewHandler/PreviewTheme.h
  PreviewHandler/PreviewHandler.cpp
  PreviewHandler/PlaybackSession.cpp
  PreviewHandler/PlaybackSession.h
  PreviewHandler/PreviewView.cpp
  ThumbnailProvider/BitmapConversion.h
  ThumbnailProvider/BitmapConversion.cpp
  ThumbnailProvider/ThumbnailProvider.h
  ThumbnailProvider/ThumbnailProvider.cpp
)

target_include_directories(WavePreviewShellCommon PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(WavePreviewShellCommon PUBLIC WavePreviewCommon WavePreviewAudioEngine WavePreviewCache comctl32 ole32 user32 gdi32 winmm advapi32 shell32)
target_compile_definitions(WavePreviewShellCommon PUBLIC UNICODE _UNICODE NOMINMAX)

if(WPV_BUILD_SHELL_EXTENSION)
  add_library(WavePreviewShellExtension SHARED WavePreviewShellExtension.def DllMain.cpp)
  target_link_libraries(WavePreviewShellExtension PRIVATE WavePreviewShellCommon)
  set_target_properties(WavePreviewShellExtension PROPERTIES OUTPUT_NAME AudioPreviewShellExtension)
endif()
