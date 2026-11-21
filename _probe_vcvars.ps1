# 诊断:vcvarsall.bat 能否产出 MSVC/SDK 环境
$bat = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat"
Write-Output ("vcvarsall exists: " + (Test-Path $bat))
if (Test-Path $bat) {
    $out = cmd /c "`"$bat`" x64 && set" 2>&1
    Write-Output "--- vcvarsall raw output (first 15 lines) ---"
    $out | Select-Object -First 15 | ForEach-Object { Write-Output $_ }
    Write-Output "--- INCLUDE/LIB ---"
    $out | Where-Object { $_ -match "^(INCLUDE|LIB)=" } | ForEach-Object { Write-Output ($_.Substring(0, [Math]::Min(200, $_.Length))) }
}
