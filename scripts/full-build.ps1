param(
  [string]$BuildDir = "build",
  [string]$Configuration = "Debug",
  [string]$Generator = "Visual Studio 17 2022",
  [string]$Architecture = "x64",
  [switch]$Clean,
  [switch]$NoTests
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$repoRootFull = [System.IO.Path]::GetFullPath($repoRoot)
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRootFull $BuildDir }
$buildPathFull = [System.IO.Path]::GetFullPath($buildPath)

if ($Clean -and (Test-Path $buildPathFull)) {
  $repoPrefix = $repoRootFull.TrimEnd('\') + '\'
  if (!$buildPathFull.StartsWith($repoPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to clean build directory outside the repository: $buildPathFull"
  }

  # Never recursively delete an arbitrary directory passed as -BuildDir.
  $cacheFile = Join-Path $buildPathFull "CMakeCache.txt"
  if (!(Test-Path -LiteralPath $cacheFile -PathType Leaf)) {
    throw "Not a CMake build directory: $buildPathFull"
  }
  $source = (Get-Content -LiteralPath $cacheFile | Where-Object { $_ -like "CMAKE_HOME_DIRECTORY:INTERNAL=*" }) -replace '^CMAKE_HOME_DIRECTORY:INTERNAL=', ''
  if (!$source -or [System.IO.Path]::GetFullPath($source) -ne $repoRootFull) {
    throw "The CMake build directory belongs to another project: $buildPathFull"
  }
  Write-Host "Cleaning generated targets in $buildPathFull"
  cmake --build $buildPathFull --config $Configuration --target clean
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "Configuring $buildPathFull"
& (Join-Path $PSScriptRoot 'configure.ps1') -BuildDir $buildPathFull -Generator $Generator `
    -Architecture $Architecture -Configuration $Configuration -Fresh:$Clean -NoTests:$NoTests
if ($LASTEXITCODE -ne 0) {
  exit $LASTEXITCODE
}

Write-Host "Building $Configuration"
cmake --build $buildPathFull --config $Configuration
if ($LASTEXITCODE -ne 0) {
  Write-Warning "Build failed. If the error is LNK1168 on AudioPreviewShellExtension.dll, Explorer or prevhost still has the shell extension loaded."
  Write-Warning "For the development shell extension cycle, run scripts\rebuild-register-dev.ps1 -IncludePreviewHandler so shell hosts are stopped before build."
  exit $LASTEXITCODE
}

if (!$NoTests) {
  Write-Host "Running tests"
  ctest --test-dir $buildPathFull -C $Configuration --output-on-failure --no-tests=error
  if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
  }
}

Write-Host "Full build completed successfully."
