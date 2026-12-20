# AudioPreview Installer

AudioPreviewInstaller.exe installs AudioPreview for the current Windows user only. It does not require administrator rights because it writes HKCU registry entries and installs files under:

```text
%LOCALAPPDATA%\AudioPreviewForExplorer
```

## Graphical Install

Run:

```powershell
.\AudioPreviewInstallerGui.exe
```

The console installer can also open the same window:

```powershell
.\AudioPreviewInstaller.exe
.\AudioPreviewInstaller.exe gui
```

The installer window lets you choose:

- the shell extension DLL to install;
- the install folder;
- registered extensions, default `.wav,.wave`;
- preview handler and thumbnail provider registration;
- Explorer restart during install/uninstall;
- optional general-purpose columns for music folders;
- audio playback;
- auto-play;
- Space key Play/Stop.

Use `Install` to copy the DLL and register Explorer integration. Use `Apply options` to change audio options after install. Use `Refresh status` to inspect the active registration. Use `Uninstall...` to remove AudioPreview HKCU shell entries. The form remains responsive during operations and disables conflicting actions until completion.

## Open the interactive preview

Select a WAV file in File Explorer. If you see a static waveform with **Share**
and **Properties**, the **Details** pane is open. Press **Alt+P** to switch to
the **Preview** pane. It shows the time ruler, playback controls and audio
metadata. Restarting Explorer reloads the extension but does not select this pane.

With **Audio playback** and **Auto-play** enabled, opening the Preview pane on
a WAV starts playback. The button reads **Stop** while playing and returns to
**Play** at the end. On a short sample the change can be very brief.

The preview follows the Windows app color mode. Windows high contrast takes
priority. The pane checks for changes even if the host misses a notification.
The thumbnail provider draws a centred waveform in a square transparent icon
up to 256 px. This avoids opaque intermediate sizes observed when Windows
resamples very large thumbnails. The interactive preview is independent.

## Refresh cached WAV thumbnails

After updating, older folders can still show white rectangles or differently
sized waveforms. Windows stores these images separately from AudioPreview's
waveform data. Install the new provider with **Restart Explorer** enabled first.
Finish file transfers before restarting Explorer.

1. Select **Refresh thumbnails...** next to **Refresh status**.
2. Choose a local folder below the drive root. Choose **Yes** to include its
   subfolders, **No** for this folder only, or **Cancel** to do nothing.
3. Check the refreshed, skipped and failed counts. Press **F5** in Explorer if
   an open view still shows old images. You can cancel with **Esc** while
   processing. The current Windows operation finishes first.

For example, to include the subfolders of a sample library, run

```powershell
.\AudioPreviewInstaller.exe refresh-thumbnails "D:\Audio\Samples" --recursive
```

Only existing Windows thumbnails for `.wav` and `.wave` files are requested for
regeneration. A cache miss or unavailable cached image is skipped. Explorer
generates new thumbnails on demand. Network locations, links and offline
items are excluded. The command leaves the audio files, modification times,
folder views and unrelated thumbnails alone.

## Music folder columns

Select **Use general columns for music folders** and choose **Install** or
**Apply options**. This optional, per-user choice copies the General items
column list into the Explorer Music template. The standard list contains Name,
Date modified, Type and Size. It applies to folders classified as Music,
including folders with formats other than WAV. Picture, video and document
templates are left alone.

Explorer can reuse saved layouts for folders you have already visited. The
installer preserves those layouts, including any **Apply to Folders** defaults.
For an existing folder you want to change, open its properties, choose the
Customize tab and set **Optimize this folder for** to **General items**.
Reopen the folder. If Explorer retains its cached templates, restart Explorer
when convenient.

Clear the checkbox and choose **Apply options** to restore the earlier
template. Resetting options and uninstalling also restore it, including with
`--keep-settings`. If another program has since replaced the columns, its
choice is preserved. Refreshing this option does not erase folder history.

The installer stores a backup in `HKCU\Software\AudioPreviewForExplorer\MusicColumns`
and edits only the per-user Music detail view under
`HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\FolderTypes`.
This behavior depends on Explorer's handling of per-user templates. See
[Windows folder types](https://learn.microsoft.com/en-us/windows/win32/shell/foldertypeid)
and [how Explorer resolves saved views](https://github.com/LesFerch/WinSetView/blob/main/Manual.md#background).

## Command Line

Install:

```powershell
.\AudioPreviewInstaller.exe install --audio on --autoplay off --space-to-play on --restart-explorer
```

Configure:

```powershell
.\AudioPreviewInstaller.exe configure --autoplay on
.\AudioPreviewInstaller.exe configure --autoplay off
.\AudioPreviewInstaller.exe configure --music-columns on
.\AudioPreviewInstaller.exe configure --music-columns off
.\AudioPreviewInstaller.exe configure --reset-options
```

Status:

```powershell
.\AudioPreviewInstaller.exe status
```

Uninstall:

```powershell
.\AudioPreviewInstaller.exe uninstall --restart-explorer
```

## Notes

Explorer can keep shell extension DLLs loaded. If install or uninstall cannot replace/remove the DLL, close Explorer windows, stop `prevhost.exe`, or use the installer option to restart Explorer.

Auto-play is off by default. This is intentional because Explorer previews files as soon as selection changes.

## Association ownership and repair

The installer records the exact extension and ProgID association keys it changes, together with their previous values, under `HKCU\Software\AudioPreviewForExplorer\Associations`. Reinstalling with different extensions or provider options restores the old associations before registering the requested ones. Uninstall reads this manifest even if the default application or ProgID has changed. If another application replaced an association after AudioPreview, its replacement is preserved.

For installations created by older versions without a manifest, cleanup removes only associations whose default value is still an AudioPreview CLSID. Previously overwritten third-party values from such installations cannot be reconstructed.

A failed installation restores the registry values and files captured before the operation. If Explorer restart was requested, it is attempted on both success and failure. Process termination is restricted to the current Windows session.

## Uninstall completion

Exit code `0` means cleanup completed. Exit code `1` reports an operation that could not complete; locked files retain the installation metadata so uninstall can be retried. No administrator-only reboot deletion is scheduled.

When uninstall runs from an installed executable, Windows keeps that executable locked. Exit code `3010` here means **final cleanup is pending until the installer closes**; it does not request a reboot. The installer starts the Windows PowerShell executable in a hidden process, waits for its own process to exit, then deletes only the running installer and removes its installation metadata. Cleanup errors are written to `uninstall-error.txt` in the install folder. If PowerShell cannot be started, uninstall returns an error and can be retried from a separate copy of the installer. Directories containing unrelated files are left intact.

The GUI loads the installed directory and extensions when opened. Its Uninstall button uses the recorded installation rather than edited install fields.

Development registration scripts now call the same native registration engine, so they also preserve previous handlers and support `-WhatIf`. Build `AudioPreviewInstaller.exe` first; `-BuildDir` and `-Configuration` select its build location. Development registration does not copy or remove the DLL.

Deferred cleanup holds the same per-user installation mutex as install/uninstall and verifies its pending token, installation generation and executable path before deleting anything. A successful reinstall changes the generation and cancels any older pending cleanup.
