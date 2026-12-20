add_executable(thumbnail-smoke-cli main.cpp)
target_link_libraries(thumbnail-smoke-cli PRIVATE WavePreviewShellCommon shlwapi)
