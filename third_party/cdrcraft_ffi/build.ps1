$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $Root
try {
    cargo build --release
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $LibDir = Join-Path $Root "lib"
    New-Item -ItemType Directory -Force -Path $LibDir | Out-Null
    Copy-Item -Force (Join-Path $Root "target\release\cdrcraft_ffi.dll") (Join-Path $LibDir "cdrcraft_ffi.dll")
    Copy-Item -Force (Join-Path $Root "target\release\cdrcraft_ffi.dll.lib") (Join-Path $LibDir "cdrcraft_ffi.dll.lib")
    Write-Host "Built cdrcraft_ffi.dll and import lib successfully."
} finally {
    Pop-Location
}
