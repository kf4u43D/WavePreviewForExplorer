param(
  [string]$BuildDir = "build",
  [string]$Configuration = "Release",
  [string]$OutputDir,
  [switch]$NoBuild,
  [string]$DllPath,
  [string]$InstallerPath,
  [string]$InstallerGuiPath
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$repoRootFull = [System.IO.Path]::GetFullPath($repoRoot)
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRootFull $BuildDir }
$buildPathFull = [System.IO.Path]::GetFullPath($buildPath)

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
  $OutputDir = Join-Path $repoRootFull "dist\AudioPreviewForExplorer-$Configuration"
}
$outputPathFull = [System.IO.Path]::GetFullPath($OutputDir)

function Resolve-PackageInput([string]$Path, [string]$DefaultPath) {
  if ([string]::IsNullOrWhiteSpace($Path)) {
    return [System.IO.Path]::GetFullPath($DefaultPath)
  }
  if ([System.IO.Path]::IsPathRooted($Path)) {
    return [System.IO.Path]::GetFullPath($Path)
  }
  return [System.IO.Path]::GetFullPath((Join-Path $repoRootFull $Path))
}

$hasExplicitInputs = (-not [string]::IsNullOrWhiteSpace($DllPath)) -or
  (-not [string]::IsNullOrWhiteSpace($InstallerPath)) -or
  (-not [string]::IsNullOrWhiteSpace($InstallerGuiPath))
if ($hasExplicitInputs -and
    ([string]::IsNullOrWhiteSpace($DllPath) -or
     [string]::IsNullOrWhiteSpace($InstallerPath) -or
     [string]::IsNullOrWhiteSpace($InstallerGuiPath))) {
  throw "When using explicit package inputs, set -DllPath, -InstallerPath, and -InstallerGuiPath."
}

if (!$NoBuild -and !$hasExplicitInputs) {
  Write-Host "Building installer package inputs ($Configuration)"
  cmake --build $buildPathFull --config $Configuration --target WavePreviewShellExtension WavePreviewInstaller WavePreviewInstallerGui
  if ($LASTEXITCODE -ne 0) {
    Write-Warning "Build failed. If AudioPreviewShellExtension.dll is locked, close Explorer/prevhost or use scripts\rebuild-register-dev.ps1 for the dev cycle."
    exit $LASTEXITCODE
  }
}

$dllPath = Resolve-PackageInput $DllPath (Join-Path $buildPathFull "src\ShellExtension\$Configuration\AudioPreviewShellExtension.dll")
$installerPath = Resolve-PackageInput $InstallerPath (Join-Path $buildPathFull "installer\native\$Configuration\AudioPreviewInstaller.exe")
$installerGuiPath = Resolve-PackageInput $InstallerGuiPath (Join-Path $buildPathFull "installer\native\$Configuration\AudioPreviewInstallerGui.exe")

if (!(Test-Path -LiteralPath $dllPath -PathType Leaf)) {
  throw "Shell extension DLL not found: $dllPath"
}
if (!(Test-Path -LiteralPath $installerPath -PathType Leaf)) {
  throw "Installer executable not found: $installerPath"
}
if (!(Test-Path -LiteralPath $installerGuiPath -PathType Leaf)) {
  throw "Installer GUI executable not found: $installerGuiPath"
}

New-Item -ItemType Directory -Force -Path $outputPathFull | Out-Null
Copy-Item -LiteralPath $dllPath -Destination (Join-Path $outputPathFull "AudioPreviewShellExtension.dll") -Force
Copy-Item -LiteralPath $installerPath -Destination (Join-Path $outputPathFull "AudioPreviewInstaller.exe") -Force
Copy-Item -LiteralPath $installerGuiPath -Destination (Join-Path $outputPathFull "AudioPreviewInstallerGui.exe") -Force

$readme = @"
AudioPreview for Explorer installer package

Windows x64. Requires the Microsoft Visual C++ x64 runtime.
Supported WAV/WAVE audio: PCM 8, 16, 24 and 32-bit, IEEE float 32 and 64-bit.
Space toggles playback when enabled. Escape cancels preparation or stops playback.
For playback, select a WAV and open File Explorer's Preview pane (Alt+P).
The Details pane only displays a static thumbnail, even after restarting Explorer.
The preview follows Windows app colors. No theme setting is required.
For old white backgrounds or misaligned thumbnails, install the update with
Restart Explorer enabled, then click "Refresh thumbnails..." and select the
affected local folder. Subfolders are optional. Audio files stay unchanged.
Optional: "Use general columns for music folders" keeps general-purpose columns
in the Music template. Explorer can still use previously saved folder layouts.

Graphical installer:
  .\AudioPreviewInstallerGui.exe
  .\AudioPreviewInstaller.exe

Install for current user:
  .\AudioPreviewInstaller.exe install --restart-explorer

Install with preview options:
  .\AudioPreviewInstaller.exe install --audio on --autoplay off --space-to-play on --restart-explorer

Change options after install:
  .\AudioPreviewInstaller.exe configure --autoplay on
  .\AudioPreviewInstaller.exe configure --autoplay off
  .\AudioPreviewInstaller.exe configure --music-columns on
  .\AudioPreviewInstaller.exe configure --music-columns off
  .\AudioPreviewInstaller.exe configure --reset-options

Check status:
  .\AudioPreviewInstaller.exe status

Refresh cached WAV thumbnails in a local folder (omit --recursive for one folder):
  .\AudioPreviewInstaller.exe refresh-thumbnails "D:\Audio\Samples" --recursive

Uninstall:
  .\AudioPreviewInstaller.exe uninstall --restart-explorer

This package registers HKCU per-user shell extension entries and installs files under:
  %LOCALAPPDATA%\AudioPreviewForExplorer
"@

Set-Content -Path (Join-Path $outputPathFull "README-install.txt") -Value $readme -Encoding ASCII
Copy-Item -LiteralPath (Join-Path $repoRootFull "docs\installer.md") -Destination (Join-Path $outputPathFull "installer.md") -Force

Copy-Item -LiteralPath (Join-Path $repoRootFull "LICENSE") -Destination (Join-Path $outputPathFull "LICENSE") -Force

Write-Host "Installer package created: $outputPathFull"
