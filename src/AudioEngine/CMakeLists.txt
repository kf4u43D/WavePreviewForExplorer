add_library(WavePreviewAudioEngine STATIC
  AudioMetadata.h
  WaveformData.h
  Waveform/WaveformBuilder.h
  Waveform/WaveformGenerator.h
  Waveform/WaveformGenerator.cpp
  Render/WaveformBitmapRenderer.h
  Render/WaveformBitmapRenderer.cpp
  Decoders/WavDecoder.h
  Decoders/WavDecoder.cpp
  Metadata/MetadataReader.h
  Metadata/MetadataReader.cpp
)

target_include_directories(WavePreviewAudioEngine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(WavePreviewAudioEngine PUBLIC WavePreviewCommon)
