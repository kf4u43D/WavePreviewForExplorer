# AudioPreview for Explorer

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

AudioPreview for Explorer is a native Windows Explorer extension for browsing audio samples faster.

It adds waveform thumbnails and a preview pane with playback, metadata, and a larger waveform, without opening a DAW or media player.

| Light preview | Dark preview |
| --- | --- |
| ![WAV preview in a light Windows host](docs/assets/preview-light.png) | ![WAV preview in a dark Windows host](docs/assets/preview-dark.png) |

## Features

- Waveform thumbnails in Windows Explorer.
- Preview pane with file name, codec, duration, sample rate, bit depth, channels, and frame count.
- Keyboard-accessible Play, Stop and Cancel button, time ruler and playback cursor. Escape cancels preparation or stops playback.
- DPI-aware preview that follows Windows app mode, with high contrast support.
- Optional general-purpose columns for folders Explorer identifies as Music.
- Background preview loading with cancellation when selection changes.
- Optional persistent waveform cache, bounded to 512 entries and 64 MiB.
- Optional Space key playback.
- Optional auto-play when a file is selected.
- Per-user installer. No administrator rights required.

## Supported audio

[Version 0.2.0](docs/releases/v0.2.0.md) supports WAV and WAVE files with
8/16/24/32-bit PCM or 32/64-bit IEEE float audio, including compatible
WAVE_FORMAT_EXTENSIBLE streams.

## Install

Windows 10 or 11 x64 and the Microsoft Visual C++ x64 runtime are required.

1. Download the Windows x64 ZIP and its matching `.sha256` file from [Releases](https://github.com/kf4u43D/WavePreviewForExplorer/releases/latest).
2. Verify the SHA-256 digest and extract the ZIP to a new folder.
3. Run `AudioPreviewInstallerGui.exe` from the extracted folder. If upgrading, review your existing options, finish file transfers and select **Restart Explorer**.
4. Click **Install**. You can update an existing installation in place.
5. Select a WAV file in File Explorer. If the preview pane is closed, press **Alt+P**.

The **Details** pane shows a static waveform thumbnail and file properties.
The **Preview** pane displays the interactive waveform and Play button, and
starts playback if auto-play is enabled. Restarting Explorer keeps the current
pane selection.

The preview follows changes to the Windows app theme, including while idle.
Waveforms are centred in transparent square icons up to 256 px. The interactive
preview uses its own higher resolution. If you see white backgrounds
or older proportions after updating, choose **Refresh thumbnails...** in the
installer and select the affected local folder. Including subfolders is optional.

To keep **Name**, **Date modified**, **Type** and **Size** in newly detected
music folders, select **Use general columns for music folders** in the
[installer](docs/installer.md#music-folder-columns). Existing saved views are preserved.

The installer writes only per-user registry entries under `HKCU` and installs files under:

```text
%LOCALAPPDATA%\AudioPreviewForExplorer
```

Command line install is also available:

```powershell
.\AudioPreviewInstaller.exe install --audio on --autoplay off --space-to-play on --restart-explorer
```

See [docs/installer.md](docs/installer.md) for all installer options.

## Build From Source

Requirements:

- Windows 10 or 11
- Visual Studio 2022 Build Tools with C++
- CMake 3.26 or newer
- Windows SDK and the Microsoft Visual C++ x64 runtime

The binaries and tests use Microsoft libraries only. CTest runs the native C++20
test cases. There are no package downloads during configuration.

Build and test:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\bootstrap-dev.ps1
powershell -ExecutionPolicy Bypass -File scripts\full-build.ps1 -Configuration Release
```

For a smaller developer build, omit the test targets. Building alone does not
register anything in Explorer. For a toolchain configured in a developer shell,
see [alternative build instructions](docs/dependency-setup.md).

```powershell
cmake -S . -B build-native -G "Visual Studio 17 2022" -A x64 -DWPV_BUILD_TESTS=OFF
cmake --build build-native --config Release
```

Create an installer package:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\package-installer.ps1 -Configuration Release
```

Development smoke test:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\verify-cli-render.ps1
```

## Useful Links

- [Releases](https://github.com/kf4u43D/WavePreviewForExplorer/releases)
- [Issues](https://github.com/kf4u43D/WavePreviewForExplorer/issues)
- [Installer guide](docs/installer.md)
- [Earlier audit, benchmarks and screenshots from a development build](docs/audit-strict-2026-12-20.md)
- [Architecture notes](docs/architecture.md)
- [Build workflow](.github/workflows/build.yml)

## Troubleshooting

If Explorer does not update immediately, restart Explorer or sign out and back in.

If a build cannot overwrite `AudioPreviewShellExtension.dll`, Explorer or `prevhost.exe` is still using it. Close Explorer windows or run:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\rebuild-register-dev.ps1 -IncludePreviewHandler
```

If thumbnails do not appear, check that the thumbnail provider is registered,
switch to Large icons and refresh the view. See [the installer guide](docs/installer.md#refresh-cached-wav-thumbnails)
for repairing old images without clearing the entire Windows thumbnail cache.

## License

AudioPreview for Explorer is released under the [MIT License](LICENSE).


## Preview limits and validation

For some PCM24 samples, the RIFF size omits a single zero padding byte after
odd-length audio. The decoder accepts this discrepancy only if the byte is
present and a complete final LIST or bext chunk ends at the physical file end.
It does not rewrite the WAV.

File and stream previews share the same WAV validation and decoder. Unsupported
encodings, inconsistent headers, truncated chunks and excessive resource requests
produce an unavailable preview instead of being decoded.

Stream input, buffered playback input and PCM16 output each have a 256 MiB limit.
Seekable streams with a known length are read in blocks. Forward-only or unknown-length
streams use a bounded replay buffer. Playback is prepared on demand or on auto-play.
File-based waveform analysis uses bounded buffers and supports cancellation.
At most two preview jobs decode simultaneously. The preview stops waiting
after 30 seconds. Thumbnails check a one-second budget between reads.
The driver runs on background workers with up to two concurrent playback sessions.
The pane reports an audio error after eight seconds without progress. A blocked
external read or driver call can outlive cancellation.

The optional waveform cache lives under
`%USERPROFILE%\AppData\LocalLow\AudioPreviewForExplorer\Waveforms`.
Entries are invalidated by canonical source path, size, modification time,
resolution and cache version. Cache failures never prevent decoding.

The CI runs decoder, cache, COM preview and isolated installer regression tests
in Debug and Release. See [the test plan](docs/testing-plan.md) for the remaining
manual Explorer checks.
