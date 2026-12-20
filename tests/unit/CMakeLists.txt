add_executable(wpv-unit-tests waveform_generator_tests.cpp wav_decoder_tests.cpp waveform_cache_tests.cpp)
target_link_libraries(wpv-unit-tests PRIVATE WavePreviewAudioEngine WavePreviewCache)

add_executable(wpv-preview-tests preview_handler_tests.cpp playback_session_tests.cpp thumbnail_provider_tests.cpp)
target_link_libraries(wpv-preview-tests PRIVATE WavePreviewShellCommon)

add_executable(wpv-installer-tests installer_tests.cpp thumbnail_refresh_tests.cpp)
target_compile_definitions(wpv-installer-tests PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(wpv-installer-tests PRIVATE advapi32 shell32 ole32 user32 gdi32)
if(WPV_BUILD_SHELL_EXTENSION)
  add_dependencies(wpv-preview-tests WavePreviewShellExtension)
  target_compile_definitions(wpv-preview-tests PRIVATE WPV_SHELL_TEST_DLL=L"$<TARGET_FILE:WavePreviewShellExtension>")
endif()

foreach(target wpv-unit-tests wpv-preview-tests wpv-installer-tests)
  target_sources(${target} PRIVATE TestCase.cpp TestCase.h)
endforeach()

set(discovery "${CMAKE_CURRENT_BINARY_DIR}/DiscoverTests")
if(CMAKE_CONFIGURATION_TYPES)
  file(GENERATE OUTPUT "${discovery}-$<CONFIG>.cmake" INPUT DiscoverTests.cmake.in)
  file(WRITE "${discovery}.cmake" "include(\"${discovery}-\${CTEST_CONFIGURATION_TYPE}.cmake\")\n")
else()
  file(GENERATE OUTPUT "${discovery}.cmake" INPUT DiscoverTests.cmake.in)
endif()
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${discovery}.cmake")

if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  foreach(binary WavePreviewShellExtension WavePreviewInstaller WavePreviewInstallerGui
                 wpv-unit-tests wpv-preview-tests wpv-installer-tests)
    if(TARGET ${binary})
      add_test(NAME Imports.${binary} COMMAND "${CMAKE_COMMAND}"
        "-DLINKER=${CMAKE_LINKER}" "-DBINARY=$<TARGET_FILE:${binary}>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckImports.cmake")
    endif()
  endforeach()
endif()
