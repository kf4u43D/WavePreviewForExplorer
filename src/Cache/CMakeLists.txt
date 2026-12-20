add_library(WavePreviewCache STATIC
  WaveformStore/WaveformStore.h
  WaveformStore/WaveformStore.cpp
)
target_include_directories(WavePreviewCache PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(WavePreviewCache PUBLIC WavePreviewCommon WavePreviewAudioEngine)
