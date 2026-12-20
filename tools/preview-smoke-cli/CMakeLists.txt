add_executable(preview-smoke-cli main.cpp)
target_link_libraries(preview-smoke-cli PRIVATE WavePreviewShellCommon shlwapi)
