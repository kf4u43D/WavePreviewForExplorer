param(
  [string]$BuildDir = "build",
  [string]$Generator = "Visual Studio 17 2022",
  [string]$Architecture = "x64",
  [string]$Configuration = "Debug",
  [switch]$Fresh,
  [switch]$NoTests
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot

$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }

$configureOptions = @("-DWPV_BUILD_TESTS=$(if ($NoTests) { 'OFF' } else { 'ON' })")
if ($Fresh) { $configureOptions += '--fresh' }
if ($Generator -like 'Ninja*') {
  # Keep localized /showIncludes output consistent between configuration and build.
  chcp.com 65001 | Out-Null
  if ($Generator -eq 'Ninja') { $configureOptions += "-DCMAKE_BUILD_TYPE=$Configuration" }
}
if ($Generator -like 'Visual Studio*') { $configureOptions += @('-A', $Architecture) }
cmake -S $repoRoot -B $buildPath -G $Generator @configureOptions
if ($LASTEXITCODE -ne 0) {
  exit $LASTEXITCODE
}
