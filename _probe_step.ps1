$ErrorActionPreference = 'Continue'
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$ps = Get-Process QuickView -ErrorAction SilentlyContinue
foreach ($p in $ps) {
  Write-Output ("pid=" + $p.Id + " before handle query elapsed=" + $sw.ElapsedMilliseconds)
  $h = $p.MainWindowHandle
  Write-Output ("pid=" + $p.Id + " hwnd=0x" + ('{0:X}' -f [long]$h) + " elapsed=" + $sw.ElapsedMilliseconds)
}
$sw.Restart()
$d = [Environment]::GetFolderPath('Desktop')
Write-Output ("desktop=" + $d)
$items = Get-ChildItem -LiteralPath $d -Force -ErrorAction SilentlyContinue
Write-Output ("desktop childitem count=" + ($items | Measure-Object).Count + " elapsed=" + $sw.ElapsedMilliseconds)
