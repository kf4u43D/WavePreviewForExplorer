# Validation

Build and run all automated tests on Windows:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure --no-tests=error
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure --no-tests=error
```

CTest discovers each native C++20 executable with `--list` and runs each case
in a separate process with a 30-second timeout. Exit 77 indicates an unavailable
test prerequisite. Unknown cases, duplicate names and empty suites fail.
A test can also be run directly, e.g.
`build\tests\unit\Release\wpv-preview-tests.exe PreviewTest.MissingFileFailsAsynchronously`.
MSVC builds check the direct PE imports of the three product binaries and test
executables against the Windows and Microsoft runtime DLLs used by this project.

For Ninja with localized MSVC output, run `chcp.com 65001` in the same x64
developer shell before configuring and building. Check `ninja -C build -t deps`
after a build. The object for `DllMain.cpp` must list `PreviewHandler.h` and
`ThumbnailProvider.h`. If the list is empty, configure a fresh build directory
and rebuild every target. Stale objects can disagree about COM object sizes.

## Automated coverage

- Shared file/memory WAV validation, PCM, float32/64 and extensible formats, truncated and
  inconsistent RIFF chunks, arithmetic limits, cancellation and PCM output limits.
- Waveform rendering, persistent cache invalidation/corruption handling, optional
  cache failures, entry/byte limits and bounded directory enumeration.
- Preservation of short sounds and transients, concurrent cache writers,
  thumbnail dimensions, partial reads and sequential stream replay.
- Preview layout, GDI resource usage during resizing, keyboard settings,
  cancellation during conversion and independent progress of two stream previews.
- COM previews from file, stream and IShellItem; full paths outside the working
  directory; deferred audio conversion; selection changes and stale results;
  Unload during slow IO; external parent destruction and recreation.
- Simulated WinMM open, failure, cancellation, delayed header release, position
  and playback completion. Tests exercise blocked read timeouts and the bounded
  drawing surface, including replacement on theme change and release on stop.
- Window class lifetime, including actual DLL load/unload cycles. These tests use
  hidden test windows and never register the DLL in Explorer or play sound.
- Installer association backup/restore, third-party replacement, custom extensions
  and directories, changed ProgIDs, rollback, locked files, deferred cleanup
  and a hidden form with a simulated pending operation.
  Registry writes use dedicated disposable HKCU test roots. Explorer is not stopped.
  Deferred cleanup script generation is tested; the production cleanup helper is
  not launched against an existing installation.

## Manual validation still required

Use a disposable Windows account or VM for installation and Explorer tests:

- Install, update and uninstall with another audio preview provider present.
- Exercise the installed uninstaller, including deferred removal of its own EXE.
- Play/stop, auto-play, multiple Explorer windows and audio device changes.
- Rapidly select large WAV files on a slow/network drive; close/reopen the preview pane.
- Check DPI scaling, keyboard behavior and Windows themes.
- Compare first extraction in Large icons with Details followed by Large icons.
  Use the same WAV at different paths. Check the centre line and transparency.
- Refresh a test folder with old cached thumbnails and one uncached WAV.
  Verify the counts, file hashes, last-write times and non-WAV thumbnails.
  Repeat with a subfolder, then cancel a recursive refresh.
- Compare a trusted local WAV with a downloaded copy carrying Zone.Identifier.
  The application does not change Windows Internet-zone policies or automatically
  remove the file's origin marker.

A worker can cancel between reads; an IO operation already blocked in Windows or
a third-party IStream may finish later. The preview object and its window can be
released immediately while the worker safely retains its own state and module.
