param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Path
)
$ErrorActionPreference = "Stop"
$env:QV_NAV_DEBUG = "1"
Start-Process -FilePath $Exe -ArgumentList @("`"$Path`"")
Start-Sleep -Seconds 2
$p = Get-Process QuickView -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if ($null -eq $p) { Write-Output "NO_WINDOW"; exit 1 }
Write-Output ("PID=" + $p.Id + " HWND=" + $p.MainWindowHandle + " PATH=" + $p.Path)
