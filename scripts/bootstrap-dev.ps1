$ErrorActionPreference = "Stop"
foreach ($tool in @("cmake", "ctest", "git")) {
  & $tool --version
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
Write-Host "No dependency downloads required. Configure with ./scripts/configure.ps1"
